#include <cmath>
#include <cstdint>
#include <cstring>
#include "olearia_applet.hpp"

namespace
{

constexpr int kTrailLen = 64;

float g_x = 0.1f;
float g_y = 0.0f;
float g_z = 25.0f;
float g_trail_x[kTrailLen];
float g_trail_y[kTrailLen];
int   g_trail_pos = 0;
float g_sr        = 48000.0f;
int   g_decim     = 0;

struct ChaosState
{
    float x;
    float y;
    float z;
};

bool AppletInit(const OleariaHostApi* host)
{
    g_sr        = host ? host->sample_rate : 48000.0f;
    g_x         = 0.1f;
    g_y         = 0.0f;
    g_z         = 25.0f;
    g_trail_pos = 0;
    g_decim     = 0;
    for(int i = 0; i < kTrailLen; i++)
    {
        g_trail_x[i] = 0.0f;
        g_trail_y[i] = 0.0f;
    }
    return true;
}

size_t AppletSaveState(void* dst, size_t max_bytes)
{
    if(!dst || max_bytes < sizeof(ChaosState))
        return 0u;
    const ChaosState st = {g_x, g_y, g_z};
    std::memcpy(dst, &st, sizeof(st));
    return sizeof(st);
}

bool AppletLoadState(const void* src, size_t bytes)
{
    if(!src || bytes < sizeof(ChaosState))
        return false;
    ChaosState st{};
    std::memcpy(&st, src, sizeof(st));
    if(std::isfinite(st.x) && std::isfinite(st.y) && std::isfinite(st.z))
    {
        g_x = st.x;
        g_y = st.y;
        g_z = st.z;
    }
    return true;
}

void AppletProcess(OleariaAudioFrame* frame)
{
    const float rate  = olearia_sdk::ExpMap(frame->ctrl[0], 0.5f, 300.0f);
    const float rho   = olearia_sdk::Lerp(14.0f, 36.0f, olearia_sdk::Clamp01(frame->ctrl[1]));
    const float sigma = olearia_sdk::Lerp(6.0f, 16.0f, olearia_sdk::Clamp01(frame->ctrl[2]));
    const float level = olearia_sdk::Clamp01(frame->ctrl[3]);

    if(frame->gate_trig[0] != 0u)
    {
        g_x = 0.1f + 0.05f * frame->in[0][0];
        g_y = 0.0f;
        g_z = 25.0f;
    }

    const float beta = 8.0f / 3.0f;
    const float dt   = (rate / g_sr) * 0.25f;

    const size_t n = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;
    for(size_t i = 0; i < n; i++)
    {
        // Lorenz step with gentle audio perturbation on IN 1
        const float dx = sigma * (g_y - g_x) + frame->in[0][i] * 2.0f;
        const float dy = g_x * (rho - g_z) - g_y;
        const float dz = g_x * g_y - beta * g_z;

        g_x += dx * dt;
        g_y += dy * dt;
        g_z += dz * dt;

        // Hard safety clamp against divergence at extreme knob settings
        if(!std::isfinite(g_x) || fabsf(g_x) > 60.0f || !std::isfinite(g_y) || fabsf(g_y) > 60.0f
           || !std::isfinite(g_z) || g_z < -10.0f || g_z > 80.0f)
        {
            g_x = 0.1f;
            g_y = 0.0f;
            g_z = 25.0f;
        }

        const float nx = g_x * 0.04f;
        const float ny = g_y * 0.03f;
        const float nz = (g_z - 25.0f) * 0.04f;

        frame->out[0][i] = nx * level;
        frame->out[1][i] = ny * level;
        frame->out[2][i] = nz * level;
        frame->out[3][i] = sinf((nx + ny) * 2.5f) * level;

        g_decim++;
        if(g_decim >= 64)
        {
            g_decim                 = 0;
            g_trail_x[g_trail_pos]  = nx;
            g_trail_y[g_trail_pos]  = nz;
            g_trail_pos             = (g_trail_pos + 1) & (kTrailLen - 1);
        }
    }

    frame->cv_out[0] = olearia_sdk::Clamp01(g_x * 0.025f + 0.5f);
    frame->cv_out[1] = olearia_sdk::Clamp01(g_z * 0.02f);
    frame->gate_out  = (g_x > 0.0f) ? 1u : 0u;
}

void AppletDraw(const OleariaHostApi* host)
{
    host->oled_clear();
    host->oled_rect(0, 0, OLEARIA_OLED_WIDTH, 11, true, true);
    host->oled_text(2, 2, "LORENZ CHAOS", OLEARIA_FONT_SMALL, false);

    // Phase portrait box
    host->oled_rect(8, 13, 112, 49, true, false);
    const int cx = 64;
    const int cy = 37;

    int prev_x = cx;
    int prev_y = cy;
    int tp     = 0;
    __atomic_load(&g_trail_pos, &tp, __ATOMIC_RELAXED);

    for(int i = 0; i < kTrailLen; i++)
    {
        const int idx = (tp + i) & (kTrailLen - 1);
        int       px  = cx + static_cast<int>(g_trail_x[idx] * 46.0f);
        int       py  = cy - static_cast<int>(g_trail_y[idx] * 20.0f);
        if(px < 9)
            px = 9;
        if(px > 118)
            px = 118;
        if(py < 14)
            py = 14;
        if(py > 60)
            py = 60;
        if(i > 0)
            host->oled_line(prev_x, prev_y, px, py, true);
        prev_x = px;
        prev_y = py;
    }
}

} // namespace

OLEARIA_DEFINE_APPLET(
    olearia_sdk::MetaBuilder("Chaos", "Olearia")
        .Param(0, "Rate", OLEARIA_CURVE_EXP, OLEARIA_UNIT_HZ, 0.5f, 300.0f, 0.45f)
        .Param(1, "Rho", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 14.0f, 36.0f, 0.65f)
        .Param(2, "Sigma", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 6.0f, 16.0f, 0.4f)
        .Param(3, "Level", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.8f)
        .Jack(OLEARIA_JACK_IN1, "Poke")
        .Jack(OLEARIA_JACK_OUT1, "X")
        .Jack(OLEARIA_JACK_OUT2, "Y")
        .Jack(OLEARIA_JACK_OUT3, "Z")
        .Jack(OLEARIA_JACK_OUT4, "Fold")
        .Jack(OLEARIA_JACK_GATE_IN1, "Reset")
        .Jack(OLEARIA_JACK_CV_OUT1, "X CV")
        .Jack(OLEARIA_JACK_CV_OUT2, "Z CV")
        .Jack(OLEARIA_JACK_GATE_OUT, "X>0")
        .Flags(OLEARIA_FLAG_OWNS_CV_OUT_1 | OLEARIA_FLAG_OWNS_CV_OUT_2
               | OLEARIA_FLAG_OWNS_GATE_OUT | OLEARIA_FLAG_DISABLE_GUARDRAILS)
        .Build(),
    AppletInit,
    AppletProcess,
    AppletDraw,
    nullptr,
    nullptr,
    AppletSaveState,
    AppletLoadState)
