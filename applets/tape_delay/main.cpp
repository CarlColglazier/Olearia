#include <cmath>
#include <cstdint>
#include <cstring>
#include "olearia_applet.hpp"

namespace
{

constexpr size_t kMaxDelaySamples = 48000u * 4u; // 4 s per channel (1.5 MiB SDRAM total)
constexpr float  kTwoPi           = 6.28318530718f;

float*   g_buf_l     = nullptr;
float*   g_buf_r     = nullptr;
uint32_t g_write_idx = 0u;
float    g_sr        = 48000.0f;
float    g_lp_l      = 0.0f;
float    g_lp_r      = 0.0f;
float    g_wow_ph    = 0.0f;
float    g_delay_sm  = 12000.0f;

struct DelayState
{
    float time_norm;
    float fb_norm;
    float tone_norm;
    float mix_norm;
};
DelayState g_saved = {0.35f, 0.45f, 0.6f, 0.4f};

inline float SoftSat(float x)
{
    return x / (1.0f + 0.35f * fabsf(x));
}

inline float ReadInterp(const float* buf, uint32_t write_idx, float delay_samples)
{
    const float max_d = static_cast<float>(kMaxDelaySamples - 2u);
    if(delay_samples < 1.0f)
        delay_samples = 1.0f;
    if(delay_samples > max_d)
        delay_samples = max_d;

    const uint32_t d_int = static_cast<uint32_t>(delay_samples);
    const float    frac  = delay_samples - static_cast<float>(d_int);
    const uint32_t i0    = (write_idx + kMaxDelaySamples - d_int) % kMaxDelaySamples;
    const uint32_t i1    = (i0 == 0u) ? (kMaxDelaySamples - 1u) : (i0 - 1u);
    return buf[i0] + frac * (buf[i1] - buf[i0]);
}

bool AppletInit(const OleariaHostApi* host)
{
    g_sr = host ? host->sample_rate : 48000.0f;
    g_buf_l = static_cast<float*>(host->sdram_alloc(kMaxDelaySamples * sizeof(float), 32));
    g_buf_r = static_cast<float*>(host->sdram_alloc(kMaxDelaySamples * sizeof(float), 32));
    if(!g_buf_l || !g_buf_r)
        return false;

    g_write_idx = 0u;
    g_lp_l      = 0.0f;
    g_lp_r      = 0.0f;
    g_wow_ph    = 0.0f;
    g_delay_sm  = 12000.0f;
    return true;
}

size_t AppletSaveState(void* dst, size_t max_bytes)
{
    if(!dst || max_bytes < sizeof(DelayState))
        return 0u;
    std::memcpy(dst, &g_saved, sizeof(DelayState));
    return sizeof(DelayState);
}

bool AppletLoadState(const void* src, size_t bytes)
{
    if(!src || bytes < sizeof(DelayState))
        return false;
    std::memcpy(&g_saved, src, sizeof(DelayState));
    return true;
}

void AppletProcess(OleariaAudioFrame* frame)
{
    if(!g_buf_l || !g_buf_r)
        return;

    const float time_ms = olearia_sdk::ExpMap(frame->ctrl[0], 20.0f, 3800.0f);
    const float fb      = olearia_sdk::Clamp01(frame->ctrl[1]) * 0.92f;
    const float tone    = olearia_sdk::Lerp(0.08f, 0.85f, olearia_sdk::Clamp01(frame->ctrl[2]));
    const float mix     = olearia_sdk::Clamp01(frame->ctrl[3]);

    g_saved = {olearia_sdk::Clamp01(frame->ctrl[0]),
               olearia_sdk::Clamp01(frame->ctrl[1]),
               olearia_sdk::Clamp01(frame->ctrl[2]),
               mix};

    const float target_d = time_ms * 0.001f * g_sr;
    const float wow_inc  = 0.7f / g_sr;

    const size_t n = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;
    float        pk = 0.0f;

    for(size_t i = 0; i < n; i++)
    {
        g_delay_sm += 0.002f * (target_d - g_delay_sm);
        g_wow_ph += wow_inc;
        if(g_wow_ph >= 1.0f)
            g_wow_ph -= 1.0f;

        const float wow = sinf(kTwoPi * g_wow_ph) * 28.0f;
        const float dl  = ReadInterp(g_buf_l, g_write_idx, g_delay_sm + wow);
        const float dr  = ReadInterp(g_buf_r, g_write_idx, g_delay_sm * 1.003f - wow);

        // One-pole tape head roll-off
        g_lp_l += tone * (dl - g_lp_l);
        g_lp_r += tone * (dr - g_lp_r);

        const float in_l = frame->in[0][i];
        const float in_r = frame->in[1][i];

        g_buf_l[g_write_idx] = SoftSat(in_l + g_lp_r * fb);
        g_buf_r[g_write_idx] = SoftSat(in_r + g_lp_l * fb);
        g_write_idx++;
        if(g_write_idx >= kMaxDelaySamples)
            g_write_idx = 0u;

        const float out_l = olearia_sdk::Lerp(in_l, g_lp_l, mix);
        const float out_r = olearia_sdk::Lerp(in_r, g_lp_r, mix);

        frame->out[0][i] = out_l;
        frame->out[1][i] = out_r;
        // Dedicated wet send on OUT 3-4 for external analog feedback inserts
        frame->out[2][i] = g_lp_l;
        frame->out[3][i] = g_lp_r;

        const float a = fabsf(g_lp_l) + fabsf(g_lp_r);
        if(a > pk)
            pk = a;
    }

    frame->cv_out[0] = olearia_sdk::Clamp01(pk * 0.5f);
    frame->cv_out[1] = olearia_sdk::Clamp01(0.5f + 0.5f * sinf(kTwoPi * g_wow_ph));
    frame->gate_out  = frame->clock.tick_quarter;
}

} // namespace

OLEARIA_DEFINE_APPLET(
    olearia_sdk::MetaBuilder("TapeDelay", "Olearia")
        .Param(0, "Time", OLEARIA_CURVE_EXP, OLEARIA_UNIT_MS, 20.0f, 3800.0f, 0.35f)
        .Param(1, "Fdbk", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 92.0f, 0.45f)
        .Param(2, "Tone", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 8.0f, 85.0f, 0.6f)
        .Param(3, "Mix", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.4f)
        .Jack(OLEARIA_JACK_IN1, "In L")
        .Jack(OLEARIA_JACK_IN2, "In R")
        .Jack(OLEARIA_JACK_OUT1, "Out L")
        .Jack(OLEARIA_JACK_OUT2, "Out R")
        .Jack(OLEARIA_JACK_OUT3, "Wet L")
        .Jack(OLEARIA_JACK_OUT4, "Wet R")
        .Jack(OLEARIA_JACK_CV_OUT1, "Env")
        .Jack(OLEARIA_JACK_CV_OUT2, "Wow")
        .Jack(OLEARIA_JACK_GATE_OUT, "Clk")
        .Flags(OLEARIA_FLAG_OWNS_CV_OUT_1 | OLEARIA_FLAG_OWNS_CV_OUT_2
               | OLEARIA_FLAG_OWNS_GATE_OUT)
        .Build(),
    AppletInit,
    AppletProcess,
    nullptr,
    nullptr,
    nullptr,
    AppletSaveState,
    AppletLoadState)
