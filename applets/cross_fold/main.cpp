#include <cmath>
#include <cstdint>
#include "olearia_applet.hpp"

namespace
{

constexpr float kHalfPi = 1.57079632679f;

float g_sr          = 48000.0f;
float g_mod_blend   = 0.0f; // 0 = self-FM (unpatched IN 2), 1 = external IN 2 cross-mod
float g_prev_car    = 0.0f;
float g_prev_mod    = 0.0f;
float g_self_z1     = 0.0f;
float g_self_z2     = 0.0f;
float g_dc_in       = 0.0f;
float g_dc_out      = 0.0f;
float g_dc_in_r     = 0.0f;
float g_dc_out_r    = 0.0f;
float g_env_out     = 0.0f;
float g_mod_env     = 0.0f;
bool  g_sub_state   = false;
bool  g_car_pos     = false;

/** C1-continuous soft-clipper: exact unity below 0.60, strictly < 0.94 on (-inf, +inf). */
inline float SoftClip94(float x)
{
    const float ax = fabsf(x);
    if(ax <= 0.60f)
        return x;
    const float ex = ax - 0.60f;
    const float y  = 0.60f + 0.34f * (ex / (0.34f + ex));
    return x >= 0.0f ? y : -y;
}

/** Smooth West-Coast multi-stage sine wavefolder. */
inline float WaveFold(float x, float drive)
{
    const float d = x * drive;
    // Continuous fold: sinf gives silky peaks, SoftClip94 guards extreme input spikes
    const float f1 = sinf(kHalfPi * d);
    const float f2 = sinf(kHalfPi * (d * 0.50f + 0.35f * f1));
    return 0.65f * f1 + 0.35f * f2;
}

/** One 2x oversampled cross-mod / wavefold processing step. */
inline void StepDsp(float  car,
                    float  mod,
                    float  drive,
                    float  sym,
                    float  xmod,
                    float  morph,
                    float  flip_sign,
                    float& out_main,
                    float& out_alt,
                    float& out_ring)
{
    const float m_signed = mod * flip_sign;

    // 1) Ring-modulator tap (balanced carrier * modulator)
    const float ring = car * m_signed;

    // 2) Through-zero cross-mod / phase-shaper term
    //    Modulates carrier gain smoothly across zero and injects asymmetric harmonic edge
    const float tz_mod = car * (1.0f - xmod + xmod * (m_signed * 1.45f));

    // 3) Formant-like rectified / Chebyshev-ish upper harmonic shaper
    const float rect_m  = fabsf(m_signed);
    const float formant = sinf(kHalfPi * (car * (1.0f + 3.2f * xmod * rect_m) + sym));

    // Morph smoothly across topologies:
    //   0.00..0.33: Wavefold (with symmetry bias + subtle cross-mod injection)
    //   0.33..0.67: Ring-Mod / Through-Zero blend
    //   0.67..1.00: Formant / Harmonic multiplier
    const float fold_in = (car + sym * 0.55f) + m_signed * (xmod * 0.90f);
    const float folded  = WaveFold(fold_in, drive);
    const float folded_tz = WaveFold(tz_mod + sym * 0.45f, 1.0f + (drive - 1.0f) * 0.75f);

    float main_s = folded;
    float alt_s  = folded_tz;

    if(morph < 0.333f)
    {
        const float t = morph * 3.0f;
        main_s        = olearia_sdk::Lerp(folded, folded_tz, t);
        alt_s         = olearia_sdk::Lerp(folded - 0.5f * car, ring * 1.15f, t);
    }
    else if(morph < 0.667f)
    {
        const float t = (morph - 0.333f) * 3.0f;
        main_s        = olearia_sdk::Lerp(folded_tz, olearia_sdk::Lerp(tz_mod, ring, 0.55f), t);
        alt_s         = olearia_sdk::Lerp(ring * 1.15f, formant, t);
    }
    else
    {
        const float t = (morph - 0.667f) * 3.0f;
        main_s        = olearia_sdk::Lerp(olearia_sdk::Lerp(tz_mod, ring, 0.55f), formant, t);
        alt_s         = olearia_sdk::Lerp(formant, WaveFold(formant, 1.0f + 0.5f * drive), t);
    }

    out_main = main_s;
    out_alt  = alt_s;
    out_ring = ring;
}

bool AppletInit(const OleariaHostApi* host)
{
    g_sr        = (host && host->sample_rate > 1000.0f) ? host->sample_rate : 48000.0f;
    g_mod_blend = 0.0f;
    g_prev_car  = 0.0f;
    g_prev_mod  = 0.0f;
    g_self_z1   = 0.0f;
    g_self_z2   = 0.0f;
    g_dc_in     = 0.0f;
    g_dc_out    = 0.0f;
    g_dc_in_r   = 0.0f;
    g_dc_out_r  = 0.0f;
    g_env_out   = 0.0f;
    g_mod_env   = 0.0f;
    g_sub_state = false;
    g_car_pos   = false;
    return true;
}

void AppletProcess(OleariaAudioFrame* frame)
{
    const float fold_norm = olearia_sdk::Clamp01(frame->ctrl[0]);
    const float sym_norm  = olearia_sdk::Clamp01(frame->ctrl[1]);
    const float xmod_norm = olearia_sdk::Clamp01(frame->ctrl[2]);
    const float morph     = olearia_sdk::Clamp01(frame->ctrl[3]);

    const float drive     = olearia_sdk::ExpMap(fold_norm, 1.0f, 8.5f);
    const float sym       = (sym_norm * 2.0f - 1.0f) * 0.85f;
    const float flip_sign = (frame->gate_in[0] != 0u) ? -1.0f : 1.0f;
    const bool  hold_env  = (frame->gate_in[1] != 0u);

    // Cascade Jack-Sense: auto-switch from internal self-FM to external IN 2 modulator
    const bool  in2_patched = (frame->in_patched_mask & 0x02u) != 0u;
    const float mod_target  = in2_patched ? 1.0f : 0.0f;

    const size_t n   = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;
    float        pk  = 0.0f;
    float        mpk = 0.0f;

    for(size_t i = 0; i < n; i++)
    {
        g_mod_blend += 0.004f * (mod_target - g_mod_blend);

        const float car = frame->in[0][i];

        // Internal self-FM / phase-shifted modulator when IN 2 is unpatched
        const float self_raw = sinf(kHalfPi * (g_self_z2 * 1.85f + car * 0.65f));
        g_self_z2            = g_self_z1;
        g_self_z1            = 0.72f * g_self_z1 + 0.28f * car;

        const float mod = olearia_sdk::Lerp(self_raw, frame->in[1][i], g_mod_blend);

        // Rising zero-crossing detector for sub-octave divider & gate out
        const bool pos = (car >= 0.0f);
        if(pos && !g_car_pos)
            g_sub_state = !g_sub_state;
        g_car_pos = pos;

        // 2x oversampled processing for cleaner folds and reduced aliasing
        const float car_mid = 0.5f * (g_prev_car + car);
        const float mod_mid = 0.5f * (g_prev_mod + mod);
        g_prev_car          = car;
        g_prev_mod          = mod;

        float m0 = 0.0f, a0 = 0.0f, r0 = 0.0f;
        float m1 = 0.0f, a1 = 0.0f, r1 = 0.0f;
        StepDsp(car_mid, mod_mid, drive, sym, xmod_norm, morph, flip_sign, m0, a0, r0);
        StepDsp(car, mod, drive, sym, xmod_norm, morph, flip_sign, m1, a1, r1);

        const float main_raw = 0.5f * (m0 + m1);
        const float alt_raw  = 0.5f * (a0 + a1);
        const float ring_out = 0.5f * (r0 + r1);

        // Gentle ~20 Hz DC blocker (symmetry bias introduces deliberate pre-fold DC)
        constexpr float kDcR = 0.9974f;
        g_dc_out             = main_raw - g_dc_in + kDcR * g_dc_out;
        g_dc_in              = main_raw;
        g_dc_out_r           = alt_raw - g_dc_in_r + kDcR * g_dc_out_r;
        g_dc_in_r            = alt_raw;

        const float out_l = SoftClip94(g_dc_out * 0.78f);
        const float out_r = SoftClip94(g_dc_out_r * 0.78f);
        const float sub_v = g_sub_state ? 0.55f : -0.55f;

        frame->out[0][i] = out_l;
        frame->out[1][i] = out_r;
        frame->out[2][i] = SoftClip94(ring_out * 0.95f);
        frame->out[3][i] = SoftClip94(sub_v * (0.35f + 0.65f * g_env_out));

        const float a = 0.5f * (fabsf(out_l) + fabsf(out_r));
        if(a > pk)
            pk = a;
        const float ma = fabsf(mod);
        if(ma > mpk)
            mpk = ma;
    }

    if(!hold_env)
    {
        const float tgt = olearia_sdk::Clamp01(pk);
        g_env_out += (tgt > g_env_out ? 0.25f : 0.03f) * (tgt - g_env_out);

        const float mtgt = olearia_sdk::Clamp01(mpk);
        g_mod_env += (mtgt > g_mod_env ? 0.25f : 0.03f) * (mtgt - g_mod_env);
    }

    frame->cv_out[0] = g_env_out;
    frame->cv_out[1] = g_mod_env;
    frame->gate_out  = g_sub_state ? 1u : 0u;
}

} // namespace

// Uses default 4-bar Host HUD; IN 2 auto-switches self-FM -> external cross-mod via Cascade Sense.
OLEARIA_DEFINE_APPLET(
    olearia_sdk::MetaBuilder("CrossFold", "Olearia")
        .Param(0, "Fold", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.45f)
        .Param(1, "Sym", OLEARIA_CURVE_BIPOLAR, OLEARIA_UNIT_PCT, -100.0f, 100.0f, 0.50f)
        .Param(2, "XMod", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.40f)
        .Param(3, "Morph", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.25f)
        .Jack(OLEARIA_JACK_IN1, "Carry")
        .Jack(OLEARIA_JACK_IN2, "Mod")
        .Jack(OLEARIA_JACK_OUT1, "Fold L")
        .Jack(OLEARIA_JACK_OUT2, "Alt R")
        .Jack(OLEARIA_JACK_OUT3, "Ring")
        .Jack(OLEARIA_JACK_OUT4, "Sub")
        .Jack(OLEARIA_JACK_GATE_IN1, "Flip")
        .Jack(OLEARIA_JACK_GATE_IN2, "Hold")
        .Jack(OLEARIA_JACK_CV_OUT1, "Env")
        .Jack(OLEARIA_JACK_CV_OUT2, "ModEnv")
        .Jack(OLEARIA_JACK_GATE_OUT, "Sync")
        .Flags(OLEARIA_FLAG_CASCADE_AWARE | OLEARIA_FLAG_OWNS_CV_OUT_1
               | OLEARIA_FLAG_OWNS_CV_OUT_2 | OLEARIA_FLAG_OWNS_GATE_OUT)
        .Build(),
    AppletInit,
    AppletProcess,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr)
