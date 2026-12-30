#include <cmath>
#include <cstdint>
#include "olearia_applet.hpp"

namespace
{

constexpr size_t kNumModes = 32u;
constexpr float  kTwoPi    = 6.28318530718f;

// Base partial ratio tables interpolated smoothly by CTRL 2 (Struct)
// 0: Harmonic string/pipe (integer partials)
constexpr float kRatiosHarmonic[kNumModes] = {
    1.000f, 2.000f, 3.000f, 4.000f, 5.000f, 6.000f, 7.000f, 8.000f,
    9.000f, 10.000f, 11.000f, 12.000f, 13.000f, 14.000f, 15.000f, 16.000f,
    17.000f, 18.000f, 19.000f, 20.000f, 21.000f, 22.000f, 23.000f, 24.000f,
    25.000f, 26.000f, 27.000f, 28.000f, 29.000f, 30.000f, 31.000f, 32.000f,
};

// 1: Wood/marimba/bar-like modes (mildly stretched inharmonic partials)
constexpr float kRatiosBar[kNumModes] = {
    1.000f, 2.756f, 3.980f, 5.404f, 6.890f, 8.510f, 9.950f, 11.720f,
    13.380f, 15.020f, 16.950f, 18.700f, 20.420f, 22.300f, 24.180f, 26.050f,
    27.950f, 29.880f, 31.700f, 33.800f, 35.900f, 37.900f, 40.000f, 42.100f,
    44.200f, 46.400f, 48.600f, 50.900f, 53.200f, 55.600f, 58.000f, 60.500f,
};

// 2: Bell / plate modes (classic struck-metal ratios)
constexpr float kRatiosBell[kNumModes] = {
    1.000f, 1.500f, 2.000f, 2.410f, 3.000f, 3.590f, 4.000f, 4.620f,
    5.150f, 5.830f, 6.470f, 7.120f, 7.890f, 8.420f, 9.310f, 10.170f,
    11.050f, 12.140f, 13.080f, 14.220f, 15.350f, 16.400f, 17.750f, 18.900f,
    20.200f, 21.550f, 22.850f, 24.300f, 25.750f, 27.100f, 28.600f, 30.200f,
};

// 3: Clangorous gong / metallic cluster
constexpr float kRatiosGong[kNumModes] = {
    1.000f, 1.280f, 1.710f, 2.130f, 2.670f, 3.190f, 3.740f, 4.290f,
    4.910f, 5.580f, 6.230f, 6.950f, 7.720f, 8.510f, 9.380f, 10.290f,
    11.240f, 12.310f, 13.450f, 14.620f, 15.880f, 17.190f, 18.550f, 19.980f,
    21.480f, 23.020f, 24.640f, 26.310f, 28.050f, 29.880f, 31.760f, 33.720f,
};

struct ModalVoice
{
    float re;
    float im;
    float a;         // r * cos(w)
    float b;         // r * sin(w)
    float gain;      // continuous audio excitation weight (r-compensated)
    float ping_gain; // impulse/ping excitation weight (decay-independent)
    float pan;       // 0 = odd/L bias, 1 = even/R bias
};

const OleariaHostApi* g_host      = nullptr;
float                 g_sr        = 48000.0f;
ModalVoice            g_modes[kNumModes];
uint32_t              g_rng       = 0x6D2B79F5u;
float                 g_ping_env  = 0.0f;
float                 g_ping_vel  = 1.0f;
float                 g_sub_ph    = 0.0f;
float                 g_env_out   = 0.0f;
float                 g_pitch_sm  = 130.8128f;
float                 g_last_f0   = -1.0f;
float                 g_last_str  = -1.0f;
float                 g_last_dec  = -1.0f;
float                 g_last_brt  = -1.0f;
bool                  g_last_frz  = false;
bool                  g_has_midi  = false;
float                 g_midi_norm = 0.40f;
float                 g_midi_vel  = 1.0f;
bool                  g_trig_out  = false;

inline float NextNoise()
{
    // Fast xorshift32 in [-1, 1]
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return static_cast<float>(static_cast<int32_t>(x)) * (1.0f / 2147483648.0f);
}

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

inline float SampleStructRatio(size_t mode_idx, float struct01)
{
    const float s = olearia_sdk::Clamp01(struct01) * 3.0f;
    if(s < 1.0f)
        return olearia_sdk::Lerp(kRatiosHarmonic[mode_idx], kRatiosBar[mode_idx], s);
    if(s < 2.0f)
        return olearia_sdk::Lerp(kRatiosBar[mode_idx], kRatiosBell[mode_idx], s - 1.0f);
    return olearia_sdk::Lerp(kRatiosBell[mode_idx], kRatiosGong[mode_idx], s - 2.0f);
}

void UpdateModalCoeffs(float f0_hz, float struct01, float decay01, float bright01, bool freeze)
{
    const float max_freq = g_sr * 0.38f;
    const float base_tau = olearia_sdk::ExpMap(decay01, 0.06f, 4.50f);
    // Brightness shifts high-mode amplitude slope from dark (1/k^1.7) to bright (1/k^0.65)
    const float tilt_exp = olearia_sdk::Lerp(1.70f, 0.65f, bright01);
    // Damping shortens upper partials proportionally to mode index unless bright
    const float damp_k   = olearia_sdk::Lerp(0.28f, 0.045f, bright01);

    for(size_t k = 0; k < kNumModes; k++)
    {
        const float ratio = SampleStructRatio(k, struct01);
        const float freq  = f0_hz * ratio;

        if(freq >= max_freq || freq < 16.0f)
        {
            g_modes[k].a         = 0.0f;
            g_modes[k].b         = 0.0f;
            g_modes[k].gain      = 0.0f;
            g_modes[k].ping_gain = 0.0f;
            continue;
        }

        const float fk = static_cast<float>(k + 1u);
        const float w  = kTwoPi * freq / g_sr;

        float r = 0.99997f;
        if(!freeze)
        {
            const float tau_k = base_tau / (1.0f + damp_k * (fk - 1.0f));
            r                 = expf(-1.0f / (tau_k * g_sr));
            if(r > 0.99992f)
                r = 0.99992f;
        }

        g_modes[k].a = r * cosf(w);
        g_modes[k].b = r * sinf(w);

        // Smooth Nyquist fade between 0.28*sr and 0.38*sr
        float nyq_fade = 1.0f;
        if(freq > g_sr * 0.28f)
            nyq_fade = 1.0f - (freq - g_sr * 0.28f) / (g_sr * 0.10f);
        if(nyq_fade < 0.0f)
            nyq_fade = 0.0f;

        // Balance continuous audio gain across decay times so drones/sines stay clean
        // (pole steady-state gain scales as 1/(1-r), so compensate for continuous excitation).
        const float damp_norm = (1.0f - r) * 850.0f;
        const float q_comp    = 1.0f / sqrtf(damp_norm > 0.25f ? damp_norm : 0.25f);
        const float excite_w  = 0.0045f + 0.025f * (1.0f - r) * 200.0f;
        const float w_raw     = (excite_w < 0.055f ? excite_w : 0.055f) * q_comp;
        const float tilt_w    = nyq_fade / powf(fk, tilt_exp);
        g_modes[k].gain       = w_raw * tilt_w;
        // Impulse/ping excitation stays strong and consistent at EVERY decay setting
        g_modes[k].ping_gain  = 0.145f * tilt_w;
        // Alternate odd/even partials across stereo field for wide sympathetic image
        g_modes[k].pan        = (k & 1u) ? 0.78f : 0.22f;
    }
}

bool AppletInit(const OleariaHostApi* host)
{
    g_host      = host;
    g_sr        = (host && host->sample_rate > 1000.0f) ? host->sample_rate : 48000.0f;
    g_rng       = 0x6D2B79F5u;
    g_ping_env  = 0.0f;
    g_ping_vel  = 1.0f;
    g_sub_ph    = 0.0f;
    g_env_out   = 0.0f;
    g_pitch_sm  = 130.8128f;
    g_last_f0   = -1.0f;
    g_last_str  = -1.0f;
    g_last_dec  = -1.0f;
    g_last_brt  = -1.0f;
    g_last_frz  = false;
    g_has_midi  = false;
    g_midi_norm = 0.40f;
    g_midi_vel  = 1.0f;
    g_trig_out  = false;

    for(size_t k = 0; k < kNumModes; k++)
    {
        g_modes[k].re   = 0.0f;
        g_modes[k].im   = 0.0f;
        g_modes[k].a    = 0.0f;
        g_modes[k].b    = 0.0f;
        g_modes[k].gain      = 0.0f;
        g_modes[k].ping_gain = 0.0f;
        g_modes[k].pan       = (k & 1u) ? 0.78f : 0.22f;
    }

    UpdateModalCoeffs(g_pitch_sm, 0.20f, 0.58f, 0.60f, false);
    return true;
}

void AppletProcess(OleariaAudioFrame* frame)
{
    if(!g_host)
        return;

    bool trig_ping = (frame->gate_trig[0] != 0u);

    // TRS/USB MIDI Note On triggers a velocity-scaled ping and tracks 1V/Oct pitch
    for(uint32_t m = 0u; m < frame->midi_count; m++)
    {
        const OleariaMidiEvent& ev   = frame->midi_events[m];
        const uint8_t           type = ev.status & 0xF0u;
        if(type == 0x90u && ev.data2 > 0u)
        {
            // Map MIDI C1 (24) .. C6 (84) into 0..1 5-octave norm
            const float norm = olearia_sdk::Clamp01((static_cast<float>(ev.data1) - 24.0f) / 60.0f);
            g_midi_norm      = norm;
            g_midi_vel       = 0.30f + 0.70f * (static_cast<float>(ev.data2) / 127.0f);
            g_has_midi       = true;
            trig_ping        = true;
        }
    }

    // CTRL 1 uses QSPI-calibrated OLEARIA_CTRL_1VOCT (pot parked CCW when patching pitch CV)
    const float pitch_norm = g_has_midi ? g_midi_norm : olearia_sdk::Clamp01(frame->ctrl[0]);
    const float target_f0  = g_host->voct_to_hz
                                 ? g_host->voct_to_hz(pitch_norm)
                                 : (32.70319566f * powf(2.0f, pitch_norm * 5.0f));
    const float struct01   = olearia_sdk::Clamp01(frame->ctrl[1]);
    const float decay01    = olearia_sdk::Clamp01(frame->ctrl[2]);
    const float bright01   = olearia_sdk::Clamp01(frame->ctrl[3]);
    const bool  freeze     = (frame->gate_in[1] != 0u);

    // Gentle block-rate pitch slew to avoid clicks on fast knob moves; crisp on note jumps
    const float ratio_jump = target_f0 / (g_pitch_sm > 1.0f ? g_pitch_sm : 1.0f);
    if(trig_ping || ratio_jump > 1.03f || ratio_jump < 0.97f)
        g_pitch_sm = target_f0;
    else
        g_pitch_sm += 0.25f * (target_f0 - g_pitch_sm);

    if(g_pitch_sm < 27.5f)
        g_pitch_sm = 27.5f;
    if(g_pitch_sm > 2093.0f)
        g_pitch_sm = 2093.0f;

    if(trig_ping)
    {
        g_ping_env = 1.0f;
        g_ping_vel = g_has_midi ? g_midi_vel : 1.0f;
        g_trig_out = true;
    }
    else
    {
        g_trig_out = false;
    }

    // Recompute phasor coefficients only when parameters change meaningfully
    if(fabsf(g_pitch_sm - g_last_f0) > 0.05f || fabsf(struct01 - g_last_str) > 0.002f
       || fabsf(decay01 - g_last_dec) > 0.002f || fabsf(bright01 - g_last_brt) > 0.002f
       || freeze != g_last_frz)
    {
        UpdateModalCoeffs(g_pitch_sm, struct01, decay01, bright01, freeze);
        g_last_f0  = g_pitch_sm;
        g_last_str = struct01;
        g_last_dec = decay01;
        g_last_brt = bright01;
        g_last_frz = freeze;
    }

    const bool   in2_patched = (frame->in_patched_mask & 0x02u) != 0u;
    const float  sub_inc     = (0.5f * g_pitch_sm) / g_sr;
    const size_t n = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;
    float        pk = 0.0f;

    for(size_t i = 0; i < n; i++)
    {
        const float in_l = frame->in[0][i];
        const float in_r = in2_patched ? frame->in[1][i] : in_l;
        const float audio_ex = 0.5f * (in_l + in_r);

        // Velocity-scaled mallet ping burst (~2 ms body: crisp click + filtered noise)
        float ping = 0.0f;
        if(g_ping_env > 0.0005f)
        {
            const float nse = NextNoise();
            ping            = g_ping_env * g_ping_vel * (0.60f + 0.40f * nse);
            g_ping_env *= 0.985f;
        }

        const float audio_drv = SoftClip94(audio_ex * 0.85f);
        const float ping_drv  = ping * 0.75f;
        const float exciter   = SoftClip94(audio_drv + ping_drv);

        float sum_l = 0.0f;
        float sum_r = 0.0f;

        for(size_t k = 0; k < kNumModes; k++)
        {
            ModalVoice& m       = g_modes[k];
            const float ex_k    = audio_drv * m.gain + ping_drv * m.ping_gain;
            const float next_re = m.re * m.a - m.im * m.b + ex_k;
            const float next_im = m.re * m.b + m.im * m.a;
            m.re                = next_re;
            m.im                = next_im;

            sum_l += next_im * (1.0f - m.pan);
            sum_r += next_im * m.pan;
        }

        // Sub-octave fundamental drone/tap tied to tracked pitch & modal energy
        g_sub_ph += sub_inc;
        if(g_sub_ph >= 1.0f)
            g_sub_ph -= 1.0f;
        const float sub_out = sinf(kTwoPi * g_sub_ph) * g_env_out * 0.75f;

        const float out_l = SoftClip94(sum_l * 0.90f + in_l * 0.08f);
        const float out_r = SoftClip94(sum_r * 0.90f + in_r * 0.08f);

        frame->out[0][i] = out_l;
        frame->out[1][i] = out_r;
        frame->out[2][i] = SoftClip94(exciter * 0.70f + sub_out);
        frame->out[3][i] = SoftClip94(0.5f * (out_l + out_r));

        const float a = 0.5f * (fabsf(out_l) + fabsf(out_r));
        if(a > pk)
            pk = a;
    }

    const float tgt = olearia_sdk::Clamp01(pk);
    g_env_out += (tgt > g_env_out ? 0.30f : 0.025f) * (tgt - g_env_out);

    frame->cv_out[0] = g_env_out;
    frame->cv_out[1] = pitch_norm;
    frame->gate_out  = g_trig_out ? 1u : 0u;
}

} // namespace

// Uses default 4-bar Host HUD; CTRL 1 is QSPI-calibrated 1V/Oct (shown as "V" in Jack Map).
OLEARIA_DEFINE_APPLET(
    olearia_sdk::MetaBuilder("Resonator", "Olearia")
        .Param(0,
               "Pitch",
               OLEARIA_CURVE_EXP,
               OLEARIA_UNIT_HZ,
               32.7032f,
               1046.50f,
               0.40f,
               OLEARIA_CTRL_1VOCT)
        .Param(1, "Struct", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.22f)
        .Param(2, "Decay", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.58f)
        .Param(3, "Bright", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.60f)
        .Jack(OLEARIA_JACK_IN1, "Excite")
        .Jack(OLEARIA_JACK_IN2, "Exc R")
        .Jack(OLEARIA_JACK_OUT1, "Odd L")
        .Jack(OLEARIA_JACK_OUT2, "Even R")
        .Jack(OLEARIA_JACK_OUT3, "ExcSub")
        .Jack(OLEARIA_JACK_OUT4, "Mono")
        .Jack(OLEARIA_JACK_GATE_IN1, "Ping")
        .Jack(OLEARIA_JACK_GATE_IN2, "Freeze")
        .Jack(OLEARIA_JACK_CV_OUT1, "Env")
        .Jack(OLEARIA_JACK_CV_OUT2, "1VOut")
        .Jack(OLEARIA_JACK_GATE_OUT, "Ping")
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
