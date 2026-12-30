#include <cmath>
#include <cstdint>
#include "olearia_applet.hpp"

namespace
{

constexpr float    kC1Hz      = 32.70319566f;
// 2x decimated analysis buffer @ 24 kHz: 1024 samples (~42.7 ms window)
// Covers lags 22 (~1090 Hz, > C6) to 480 (~50 Hz, ~G1; down to ~36 Hz at 660 lag).
constexpr uint32_t kDecim     = 2u;
constexpr uint32_t kBufLen    = 1024u;
constexpr uint32_t kBufMask   = kBufLen - 1u;
constexpr uint32_t kWindow    = 384u; // correlation integration length @ 24 kHz (16 ms)
constexpr uint32_t kMinLag       = 22u;  // ~1090 Hz @ 24 kHz
constexpr uint32_t kMaxLag       = 600u; // ~40 Hz @ 24 kHz
constexpr uint32_t kLagsPerBlock = 16u;  // incremental YIN: zero xrun spikes!

float    g_sr           = 48000.0f;
float    g_anal_sr      = 24000.0f;
float    g_buf[kBufLen];
uint32_t g_wr           = 0u;
uint32_t g_decim_cnt    = 0u;
uint32_t g_hop_cnt      = 0u;
float    g_aa_lp        = 0.0f; // anti-alias LPF before 2x decimation
float    g_hp_in        = 0.0f;
float    g_hp_out       = 0.0f;

float    g_voct_raw     = 0.40f;
float    g_voct_slew    = 0.40f;
float    g_env_fast     = 0.0f;
float    g_env_slow     = 0.0f;
float    g_env_out      = 0.0f;
uint32_t g_gate_samples = 0u;
uint32_t g_onset_cd     = 0u;
bool     g_schmitt_hi   = false;
bool     g_div2         = false;
bool     g_div4         = false;
float    g_sub1_lp      = 0.0f;
float    g_sub2_lp      = 0.0f;
float    g_sub_ph       = 0.0f;
float    g_last_hz      = 130.8128f;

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

// Incremental YIN state machine (computes kLagsPerBlock lags per audio block)
bool     g_yin_active   = false;
uint32_t g_yin_lag      = 1u;
uint32_t g_yin_base     = 0u;
float    g_yin_run_sum  = 0.0f;
uint32_t g_yin_best_lag = 0u;
float    g_yin_best_cm  = 10.0f;
float    g_yin_prev_cm  = 1.0f;
float    g_yin_prev2_cm = 0.0f;
bool     g_yin_found    = false;
uint32_t g_yin_dip_lag  = 0u;
float    g_yin_dip_p    = 0.0f;
float    g_yin_dip_c    = 0.0f;
float    g_yin_dip_n    = 0.0f;
float    g_yin_thresh   = 0.22f;

void StartYinPass(uint32_t wr, float yin_thresh)
{
    g_yin_active   = true;
    g_yin_lag      = 1u;
    g_yin_base     = (wr + kBufLen - kWindow) & kBufMask;
    g_yin_run_sum  = 0.0f;
    g_yin_best_lag = 0u;
    g_yin_best_cm  = 10.0f;
    g_yin_prev_cm  = 1.0f;
    g_yin_prev2_cm = 0.0f;
    g_yin_found    = false;
    g_yin_dip_lag  = 0u;
    g_yin_dip_p    = 0.0f;
    g_yin_dip_c    = 0.0f;
    g_yin_dip_n    = 0.0f;
    g_yin_thresh   = yin_thresh;
}

/** Advances incremental YIN by up to kLagsPerBlock lags. Returns Hz when finished, else 0. */
float StepYinPass()
{
    for(uint32_t step = 0u; step < kLagsPerBlock; step++)
    {
        const uint32_t lag = g_yin_lag;
        if(lag > kMaxLag)
            break;

        float d = 0.0f;
        // Stride-4 correlation cuts CPU 4x while preserving strong fundamental locking
        for(uint32_t i = 0u; i < kWindow; i += 4u)
        {
            const float a    = g_buf[(g_yin_base + i) & kBufMask];
            const float b    = g_buf[(g_yin_base + kBufLen + i - lag) & kBufMask];
            const float diff = a - b;
            d += diff * diff;
        }
        g_yin_run_sum += d;
        const float cmnd
            = (g_yin_run_sum > 1e-9f) ? (d * static_cast<float>(lag) / g_yin_run_sum) : 1.0f;

        if(lag >= kMinLag)
        {
            if(g_yin_dip_lag != 0u && lag == g_yin_dip_lag + 1u)
            {
                g_yin_dip_n = cmnd;
                g_yin_lag   = kMaxLag + 1u;
                break;
            }
            if(cmnd < g_yin_best_cm)
            {
                g_yin_best_cm  = cmnd;
                g_yin_best_lag = lag;
            }
            if(g_yin_prev_cm < g_yin_thresh && cmnd > g_yin_prev_cm && g_yin_prev_cm < 1.0f)
            {
                g_yin_dip_lag = lag - 1u;
                g_yin_dip_p   = g_yin_prev2_cm;
                g_yin_dip_c   = g_yin_prev_cm;
                g_yin_dip_n   = cmnd;
                g_yin_found   = true;
                g_yin_lag     = kMaxLag + 1u;
                break;
            }
        }

        g_yin_prev2_cm = g_yin_prev_cm;
        g_yin_prev_cm  = cmnd;
        g_yin_lag++;
    }

    if(g_yin_lag <= kMaxLag)
        return 0.0f; // still computing

    g_yin_active = false;

    const uint32_t chosen_lag = g_yin_found ? g_yin_dip_lag : g_yin_best_lag;
    if(chosen_lag < kMinLag || chosen_lag >= kMaxLag)
        return 0.0f;
    if(!g_yin_found && g_yin_best_cm > (g_yin_thresh + 0.16f))
        return 0.0f;

    float refined_lag = static_cast<float>(chosen_lag);
    if(g_yin_found)
    {
        const float denom = 2.0f * (g_yin_dip_p - 2.0f * g_yin_dip_c + g_yin_dip_n);
        if(fabsf(denom) > 1e-6f)
        {
            float shift = (g_yin_dip_p - g_yin_dip_n) / denom;
            if(shift > 1.0f)
                shift = 1.0f;
            if(shift < -1.0f)
                shift = -1.0f;
            refined_lag += shift;
        }
    }

    const float hz = g_anal_sr / refined_lag;
    return (hz >= 32.0f && hz <= 1100.0f) ? hz : 0.0f;
}

bool AppletInit(const OleariaHostApi* host)
{
    g_sr           = (host && host->sample_rate > 1000.0f) ? host->sample_rate : 48000.0f;
    g_anal_sr      = g_sr / static_cast<float>(kDecim);
    g_wr           = 0u;
    g_decim_cnt    = 0u;
    g_hop_cnt      = 0u;
    g_aa_lp        = 0.0f;
    g_hp_in        = 0.0f;
    g_hp_out       = 0.0f;
    g_voct_raw     = 0.40f;
    g_voct_slew    = 0.40f;
    g_env_fast     = 0.0f;
    g_env_slow     = 0.0f;
    g_env_out      = 0.0f;
    g_gate_samples = 0u;
    g_onset_cd     = 0u;
    g_schmitt_hi   = false;
    g_div2         = false;
    g_div4         = false;
    g_sub1_lp      = 0.0f;
    g_sub2_lp      = 0.0f;
    g_sub_ph       = 0.0f;
    g_last_hz      = 130.8128f;
    g_yin_active   = false;
    g_yin_lag      = 1u;
    g_yin_active   = false;
    g_yin_lag      = 1u;

    for(uint32_t i = 0; i < kBufLen; i++)
        g_buf[i] = 0.0f;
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
        g_div2   = false;
        g_div4   = false;
        g_sub_ph = 0.0f;
    }

    // Sens controls noise gate, onset sensitivity, and YIN confidence threshold
    const float gate_floor = olearia_sdk::Lerp(0.040f, 0.004f, sens_norm);
    const float onset_jump = olearia_sdk::Lerp(0.240f, 0.035f, sens_norm);
    const float yin_thresh = olearia_sdk::Lerp(0.12f, 0.34f, sens_norm);

    const float voct_alpha = olearia_sdk::ExpMap(1.0f - glide, 0.02f, 0.85f);
    const float env_rel    = olearia_sdk::ExpMap(1.0f - rel_norm, 0.00018f, 0.0085f);
    const float gate_len   = g_sr * 0.012f; // 12 ms transient trigger pulse
    const float onset_hold = g_sr * 0.045f; // 45 ms retrigger cooldown

    const size_t n = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;

    for(size_t i = 0; i < n; i++)
    {
        const float x  = frame->in[0][i];
        const float ax = fabsf(x);

        // Dual-rate envelope follower for CV OUT 2 & onset detection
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

        // Gentle DC blocker (~25 Hz HPF) + anti-alias LPF (~2.4 kHz) before 2x decimation
        g_hp_out = x - g_hp_in + 0.9967f * g_hp_out;
        g_hp_in  = x;
        g_aa_lp += 0.28f * (g_hp_out - g_aa_lp);

        g_decim_cnt++;
        if(g_decim_cnt >= kDecim)
        {
            g_decim_cnt    = 0u;
            g_buf[g_wr]    = g_aa_lp;
            g_wr           = (g_wr + 1u) & kBufMask;
            g_hop_cnt++;
        }

        // Zero-latency sub-octave dividers driven by tracked fundamental phase
        const float sub_inc = g_last_hz / g_sr;
        g_sub_ph += sub_inc;
        if(g_sub_ph >= 1.0f)
        {
            g_sub_ph -= 1.0f;
            g_div2 = !g_div2;
            if(g_div2)
                g_div4 = !g_div4;
        }
        const bool hi = (g_aa_lp > 0.02f);
        if(!g_schmitt_hi && hi)
            g_schmitt_hi = true;
        else if(g_schmitt_hi && g_aa_lp < -0.02f)
            g_schmitt_hi = false;

        // Softened square sub-octave generators gated smoothly by input envelope
        const float sub_env = olearia_sdk::Clamp01(g_env_out * 1.6f);
        const float s1_raw  = (g_div2 ? 0.65f : -0.65f) * sub_env;
        const float s2_raw  = (g_div4 ? 0.65f : -0.65f) * sub_env;
        g_sub1_lp += 0.14f * (s1_raw - g_sub1_lp);
        g_sub2_lp += 0.09f * (s2_raw - g_sub2_lp);

        frame->out[0][i] = SoftClip94(olearia_sdk::Lerp(x, g_sub1_lp, sub_mix));
        frame->out[1][i] = SoftClip94(olearia_sdk::Lerp(x, g_sub2_lp, sub_mix));
        frame->out[2][i] = SoftClip94(g_sub1_lp);
        frame->out[3][i] = SoftClip94(g_sub2_lp);
    }

    // Run incremental YIN (16 lags/block -> ~12 ms update rate, zero xrun spikes)
    if(!hold_pitch && g_env_out > gate_floor)
    {
        if(!g_yin_active)
            StartYinPass(g_wr, yin_thresh);
        const float hz = StepYinPass();
        if(hz > 1.0f)
        {
            g_last_hz  = hz;
            g_voct_raw = olearia_sdk::Clamp01(log2f(hz / kC1Hz) * 0.2f);
        }
    }
    else
    {
        g_yin_active = false;
    }

    if(!hold_pitch)
        g_voct_slew += voct_alpha * (g_voct_raw - g_voct_slew);

    frame->cv_out[0] = olearia_sdk::Clamp01(g_voct_slew);
    frame->cv_out[1] = olearia_sdk::Clamp01(g_env_out);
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
