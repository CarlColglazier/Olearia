#include <cmath>
#include <cstdint>
#include "olearia_applet.hpp"

namespace
{

constexpr size_t kCaptureLen = 1024;

float    g_ring[kCaptureLen];
size_t   g_write_pos  = 0;
float    g_gain       = 1.0f;
int      g_stride     = 1;
float    g_trig_level = 0.0f;
float    g_env[2]     = {0.0f, 0.0f};
int      g_channel    = 0; // 0 = IN1, 1 = IN2
float    g_est_hz     = 0.0f;
float    g_sr         = 48000.0f;
uint32_t g_since_zc   = 0;
float    g_prev_s     = 0.0f;

bool AppletInit(const OleariaHostApi* host)
{
    g_sr        = host->sample_rate;
    g_write_pos = 0;
    g_gain      = 1.0f;
    g_stride    = 1;
    g_trig_level = 0.0f;
    g_env[0]    = 0.0f;
    g_env[1]    = 0.0f;
    g_channel   = 0;
    g_est_hz    = 0.0f;
    g_since_zc  = 0;
    g_prev_s    = 0.0f;
    for(size_t i = 0; i < kCaptureLen; i++)
        g_ring[i] = 0.0f;
    return true;
}

void AppletProcess(OleariaAudioFrame* frame)
{
    g_stride     = 1 + static_cast<int>(olearia_sdk::Clamp01(frame->ctrl[0]) * 7.0f);
    g_gain       = 0.5f + olearia_sdk::Clamp01(frame->ctrl[1]) * 3.5f;
    g_trig_level = (olearia_sdk::Clamp01(frame->ctrl[2]) - 0.5f) * 1.0f;
    g_channel    = (frame->ctrl[3] >= 0.5f) ? 1 : 0;

    float pk0 = 0.0f;
    float pk1 = 0.0f;

    const size_t n = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;
    for(size_t i = 0; i < n; i++)
    {
        // Clean 4-channel passthrough
        frame->out[0][i] = frame->in[0][i];
        frame->out[1][i] = frame->in[1][i];
        frame->out[2][i] = frame->in[2][i];
        frame->out[3][i] = frame->in[3][i];

        const float s0 = frame->in[0][i];
        const float s1 = frame->in[1][i];
        if(fabsf(s0) > pk0)
            pk0 = fabsf(s0);
        if(fabsf(s1) > pk1)
            pk1 = fabsf(s1);

        const float s = (g_channel == 0) ? s0 : s1;
        g_ring[g_write_pos] = s;
        g_write_pos         = (g_write_pos + 1) & (kCaptureLen - 1);

        // Simple rising zero-crossing pitch tracker
        g_since_zc++;
        if(g_prev_s <= 0.0f && s > 0.0f && g_since_zc >= 12)
        {
            const float hz = g_sr / static_cast<float>(g_since_zc);
            if(hz >= 20.0f && hz <= 4000.0f)
            {
                g_est_hz += 0.2f * (hz - g_est_hz);
            }
            g_since_zc = 0;
        }
        g_prev_s = s;
    }

    if(g_since_zc > static_cast<uint32_t>(g_sr * 0.25f))
    {
        g_est_hz = 0.0f;
    }

    g_env[0] += (pk0 > g_env[0] ? 0.2f : 0.02f) * (olearia_sdk::Clamp01(pk0) - g_env[0]);
    g_env[1] += (pk1 > g_env[1] ? 0.2f : 0.02f) * (olearia_sdk::Clamp01(pk1) - g_env[1]);

    frame->cv_out[0] = g_env[0];
    frame->cv_out[1] = g_env[1];
    frame->gate_out  = ((g_channel == 0 ? pk0 : pk1) > fabsf(g_trig_level) + 0.05f) ? 1u : 0u;
}

void FormatHz(char* dst, int hz)
{
    if(hz <= 0)
    {
        dst[0] = '-';
        dst[1] = '-';
        dst[2] = 'H';
        dst[3] = 'z';
        dst[4] = '\0';
        return;
    }
    char tmp[8];
    int  len = 0;
    int  v   = hz > 9999 ? 9999 : hz;
    while(v > 0 && len < 6)
    {
        tmp[len++] = static_cast<char>('0' + (v % 10));
        v /= 10;
    }
    int out = 0;
    for(int i = len - 1; i >= 0; i--)
        dst[out++] = tmp[i];
    dst[out++] = 'H';
    dst[out++] = 'z';
    dst[out]   = '\0';
}

void AppletDraw(const OleariaHostApi* host)
{
    size_t wp         = 0;
    int    stride     = 1;
    float  gain       = 1.0f;
    float  trig_level = 0.0f;
    int    channel    = 0;
    float  est_hz     = 0.0f;
    __atomic_load(&g_write_pos, &wp, __ATOMIC_RELAXED);
    __atomic_load(&g_stride, &stride, __ATOMIC_RELAXED);
    __atomic_load(&g_gain, &gain, __ATOMIC_RELAXED);
    __atomic_load(&g_trig_level, &trig_level, __ATOMIC_RELAXED);
    __atomic_load(&g_channel, &channel, __ATOMIC_RELAXED);
    __atomic_load(&g_est_hz, &est_hz, __ATOMIC_RELAXED);

    // Top inverted header bar
    host->oled_rect(0, 0, OLEARIA_OLED_WIDTH, 11, true, true);
    host->oled_text(2, 2, channel == 0 ? "SCOPE IN1" : "SCOPE IN2", OLEARIA_FONT_SMALL, false);

    char hz_buf[10];
    FormatHz(hz_buf, static_cast<int>(est_hz + 0.5f));
    host->oled_text(84, 2, hz_buf, OLEARIA_FONT_SMALL, false);

    // Center dashed axis
    const int mid_y = 37;
    for(int x = 0; x < OLEARIA_OLED_WIDTH; x += 4)
        host->oled_pixel(x, mid_y, true);

    // Find a rising trigger point in the ring buffer
    const size_t window_samples = static_cast<size_t>(OLEARIA_OLED_WIDTH) * static_cast<size_t>(stride);
    size_t       start_idx      = (wp - window_samples) & (kCaptureLen - 1);
    const size_t search_len     = kCaptureLen / 2;
    for(size_t k = 1; k < search_len; k++)
    {
        const size_t i0 = (wp - window_samples - k) & (kCaptureLen - 1);
        const size_t i1 = (i0 + 1) & (kCaptureLen - 1);
        if(g_ring[i0] <= trig_level && g_ring[i1] > trig_level)
        {
            start_idx = i1;
            break;
        }
    }

    int prev_y = mid_y;
    for(int x = 0; x < OLEARIA_OLED_WIDTH; x++)
    {
        const size_t idx = (start_idx + static_cast<size_t>(x * stride)) & (kCaptureLen - 1);
        float        val = g_ring[idx] * gain;
        if(val > 1.0f)
            val = 1.0f;
        if(val < -1.0f)
            val = -1.0f;

        const int y = mid_y - static_cast<int>(val * 24.0f);
        if(x > 0)
            host->oled_line(x - 1, prev_y, x, y, true);
        prev_y = y;
    }
}

} // namespace

OLEARIA_DEFINE_APPLET(
    olearia_sdk::MetaBuilder("Scope", "Olearia")
        .Param(0, "Time", OLEARIA_CURVE_STEPPED, OLEARIA_UNIT_STEP, 1.0f, 8.0f, 0.2f, OLEARIA_CTRL_SMOOTH, 8)
        .Param(1, "Gain", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 50.0f, 400.0f, 0.3f)
        .Param(2, "Trig", OLEARIA_CURVE_BIPOLAR, OLEARIA_UNIT_PCT, -50.0f, 50.0f, 0.5f)
        .Param(3, "Ch1/2", OLEARIA_CURVE_STEPPED, OLEARIA_UNIT_STEP, 1.0f, 2.0f, 0.0f, OLEARIA_CTRL_SMOOTH, 2)
        .Jack(OLEARIA_JACK_IN1, "Ch1")
        .Jack(OLEARIA_JACK_IN2, "Ch2")
        .Jack(OLEARIA_JACK_IN3, "Thru3")
        .Jack(OLEARIA_JACK_IN4, "Thru4")
        .Jack(OLEARIA_JACK_OUT1, "Thru1")
        .Jack(OLEARIA_JACK_OUT2, "Thru2")
        .Jack(OLEARIA_JACK_OUT3, "Thru3")
        .Jack(OLEARIA_JACK_OUT4, "Thru4")
        .Jack(OLEARIA_JACK_CV_OUT1, "Env1")
        .Jack(OLEARIA_JACK_CV_OUT2, "Env2")
        .Jack(OLEARIA_JACK_GATE_OUT, "Trig")
        .Flags(OLEARIA_FLAG_OWNS_CV_OUT_1 | OLEARIA_FLAG_OWNS_CV_OUT_2
               | OLEARIA_FLAG_OWNS_GATE_OUT | OLEARIA_FLAG_CASCADE_AWARE
               | OLEARIA_FLAG_DISABLE_GUARDRAILS)
        .Build(),
    AppletInit,
    AppletProcess,
    AppletDraw,
    nullptr,
    nullptr,
    nullptr,
    nullptr)
