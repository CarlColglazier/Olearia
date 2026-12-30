#include <cmath>
#include <cstdint>
#include "olearia_applet.hpp"

namespace
{

constexpr float kC1Hz = 32.70319566f;

float    g_sr           = 48000.0f;
float    g_lp_pre       = 0.0f;
float    g_hp_in        = 0.0f;
float    g_hp_out       = 0.0f;
bool     g_schmitt_hi   = false;
uint32_t g_period_cnt   = 0u;
float    g_est_period   = 366.9f; // ~130.8 Hz (C3)
float    g_voct_raw     = 0.40f;
float    g_voct_slew    = 0.40f;
float    g_env_fast     = 0.0f;
float    g_env_slow     = 0.0f;
float    g_env_out      = 0.0f;
uint32_t g_gate_samples = 0u;
uint32_t g_onset_cd     = 0u;
bool     g_div2         = false;
bool     g_div4         = false;
float    g_sub1_lp      = 0.0f;
float    g_sub2_lp      = 0.0f;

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

bool AppletInit(const OleariaHostApi* host)
{
    g_sr           = (host && host->sample_rate > 1000.0f) ? host->sample_rate : 48000.0f;
    g_lp_pre       = 0.0f;
    g_hp_in        = 0.0f;
    g_hp_out       = 0.0f;
    g_schmitt_hi   = false;
    g_period_cnt   = 0u;
    g_est_period   = g_sr / 130.8128f;
    g_voct_raw     = 0.40f;
    g_voct_slew    = 0.40f;
    g_env_fast     = 0.0f;
    g_env_slow     = 0.0f;
    g_env_out      = 0.0f;
    g_gate_samples = 0u;
    g_onset_cd     = 0u;
    g_div2         = false;
    g_div4         = false;
    g_sub1_lp      = 0.0f;
    g_sub2_lp      = 0.0f;
    return true;
}

void AppletProcess(OleariaAudioFrame* frame)
{
    const float sens_norm = olearia_sdk::Clamp01(frame->ctrl[0]);
    const float glide     = olearia_sdk::Clamp01(frame->ctrl[1]);
    const float rel_norm  = olearia_sdk::Clamp01(frame->ctrl[2]);
    const float sub_mix   = olearia_sdk::Clamp01(frame->ctrl[3]);

    const bool hold_pitch = (frame->gate_in[0] != 0u);
    if(frame->gate_trig[1] != 0u)
    {
        g_div2 = false;
        g_div4 = false;
    }

    // Thresholds driven by Sens knob (higher Sens = lower threshold = catches softer transients)
    const float hyst       = olearia_sdk::Lerp(0.055f, 0.008f, sens_norm);
    const float gate_floor = olearia_sdk::Lerp(0.050f, 0.006f, sens_norm);
    const float onset_jump = olearia_sdk::Lerp(0.240f, 0.035f, sens_norm);

    // Block-rate pitch slew and envelope follower release
    const float voct_alpha = olearia_sdk::ExpMap(1.0f - glide, 0.02f, 0.85f);
    const float env_rel    = olearia_sdk::ExpMap(1.0f - rel_norm, 0.00018f, 0.0085f);
    const float gate_len   = g_sr * 0.012f; // 12 ms transient trigger pulse
    const float onset_hold = g_sr * 0.045f; // 45 ms retrigger cooldown

    const float min_period = g_sr / 1100.0f; // slightly above C6
    const float max_period = g_sr / 30.0f;   // slightly below C1

    const size_t n = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;

    for(size_t i = 0; i < n; i++)
    {
        const float x  = frame->in[0][i];
        const float ax = fabsf(x);

        // Dual-rate envelope follower for both CV OUT 2 and onset detection
        g_env_fast += (ax > g_env_fast ? 0.060f : 0.0025f) * (ax - g_env_fast);
        g_env_slow += (ax > g_env_slow ? 0.0018f : 0.0006f) * (ax - g_env_slow);
        g_env_out += (ax > g_env_out ? 0.035f : env_rel) * (ax - g_env_out);

        if(g_onset_cd > 0u)
            g_onset_cd--;
        if(g_gate_samples > 0u)
            g_gate_samples--;

        if(g_onset_cd == 0u && g_env_fast > gate_floor && (g_env_fast - g_env_slow) > onset_jump)
        {
            g_gate_samples = static_cast<uint32_t>(gate_len);
            g_onset_cd     = static_cast<uint32_t>(onset_hold);
        }

        // Pre-condition audio for pitch tracking: ~30 Hz HPF + ~900 Hz LPF to suppress upper partials
        g_hp_out = x - g_hp_in + 0.9960f * g_hp_out;
        g_hp_in  = x;
        g_lp_pre += 0.11f * (g_hp_out - g_lp_pre);

        g_period_cnt++;

        // Schmitt-trigger rising zero-crossing detector
        if(!g_schmitt_hi && g_lp_pre > hyst)
        {
            g_schmitt_hi = true;
            g_div2       = !g_div2;
            if(g_div2)
                g_div4 = !g_div4;

            const float p = static_cast<float>(g_period_cnt);
            if(g_env_out > gate_floor && p >= min_period && p <= max_period)
            {
                // Smooth period tracker (ignores wild single-cycle glitches)
                g_est_period += 0.35f * (p - g_est_period);
                const float hz = g_sr / g_est_period;
                if(hz > 1.0f && !hold_pitch)
                {
                    const float norm = log2f(hz / kC1Hz) * 0.2f; // 5-octave 0..1 (C1..C6)
                    g_voct_raw       = olearia_sdk::Clamp01(norm);
                }
            }
            g_period_cnt = 0u;
        }
        else if(g_schmitt_hi && g_lp_pre < -hyst)
        {
            g_schmitt_hi = false;
        }

        if(g_period_cnt > static_cast<uint32_t>(max_period * 2.0f))
            g_period_cnt = static_cast<uint32_t>(max_period);

        // Softened square sub-octave generators gated smoothly by input envelope
        const float sub_env = olearia_sdk::Clamp01(g_env_out * 2.2f);
        const float s1_raw  = (g_div2 ? 0.65f : -0.65f) * sub_env;
        const float s2_raw  = (g_div4 ? 0.65f : -0.65f) * sub_env;
        g_sub1_lp += 0.14f * (s1_raw - g_sub1_lp);
        g_sub2_lp += 0.09f * (s2_raw - g_sub2_lp);

        frame->out[0][i] = SoftClip94(olearia_sdk::Lerp(x, g_sub1_lp, sub_mix));
        frame->out[1][i] = SoftClip94(olearia_sdk::Lerp(x, g_sub2_lp, sub_mix));
        frame->out[2][i] = SoftClip94(g_sub1_lp);
        frame->out[3][i] = SoftClip94(g_sub2_lp);
    }

    if(!hold_pitch)
        g_voct_slew += voct_alpha * (g_voct_raw - g_voct_slew);

    frame->cv_out[0] = olearia_sdk::Clamp01(g_voct_slew);
    frame->cv_out[1] = olearia_sdk::Clamp01(g_env_out * 1.4f);
    frame->gate_out  = (g_gate_samples > 0u) ? 1u : 0u;
}

} // namespace

// Uses default 4-bar Host HUD; live CV meters appear on Jack Map page 3/3.
OLEARIA_DEFINE_APPLET(
    olearia_sdk::MetaBuilder("Conductor", "Olearia")
        .Param(0, "Sens", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.55f)
        .Param(1, "Glide", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.25f)
        .Param(2, "EnvRel", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.50f)
        .Param(3, "SubMix", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.55f)
        .Jack(OLEARIA_JACK_IN1, "AudioIn")
        .Jack(OLEARIA_JACK_OUT1, "DrySub1")
        .Jack(OLEARIA_JACK_OUT2, "DrySub2")
        .Jack(OLEARIA_JACK_OUT3, "Sub /2")
        .Jack(OLEARIA_JACK_OUT4, "Sub /4")
        .Jack(OLEARIA_JACK_GATE_IN1, "Hold")
        .Jack(OLEARIA_JACK_GATE_IN2, "Reset")
        .Jack(OLEARIA_JACK_CV_OUT1, "1V/Oct")
        .Jack(OLEARIA_JACK_CV_OUT2, "Env")
        .Jack(OLEARIA_JACK_GATE_OUT, "Onset")
        .Flags(OLEARIA_FLAG_OWNS_CV_OUT_1 | OLEARIA_FLAG_OWNS_CV_OUT_2
               | OLEARIA_FLAG_OWNS_GATE_OUT)
        .Build(),
    AppletInit,
    AppletProcess,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr)
