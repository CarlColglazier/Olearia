#include <cmath>
#include <cstdint>
#include "olearia_applet.hpp"
#include "daisysp.h"

namespace
{

daisysp::WhiteNoise   g_white;
daisysp::ClockedNoise g_clocked;
daisysp::Svf          g_svf;
float                 g_stepped_cv = 0.5f;
float                 g_slewed_cv  = 0.5f;
float                 g_prev_clk   = 0.0f;
uint32_t              g_pulse_cnt  = 0;

bool AppletInit(const OleariaHostApi* host)
{
    g_white.Init();
    g_white.SetAmp(0.5f);
    g_clocked.Init(host->sample_rate);
    g_clocked.SetFreq(1000.0f);
    g_svf.Init(host->sample_rate);
    g_svf.SetDrive(0.25f);

    g_stepped_cv = 0.5f;
    g_slewed_cv  = 0.5f;
    g_prev_clk   = 0.0f;
    g_pulse_cnt  = 0;
    return true;
}

void AppletProcess(OleariaAudioFrame* frame)
{
    const float cutoff_hz = olearia_sdk::ExpMap(frame->ctrl[0], 40.0f, 14000.0f);
    const float res       = olearia_sdk::Clamp01(frame->ctrl[1]) * 0.9f;
    const float rate_hz   = olearia_sdk::ExpMap(frame->ctrl[2], 2.0f, 20000.0f);
    const float blend     = olearia_sdk::Clamp01(frame->ctrl[3]);

    g_svf.SetFreq(cutoff_hz);
    g_svf.SetRes(res);
    g_clocked.SetFreq(rate_hz);

    if(frame->gate_trig[0] != 0u)
    {
        g_clocked.Sync();
        g_pulse_cnt = 15u; // ~5 ms gate pulse
    }

    float last_clk = g_prev_clk;
    const size_t n = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;
    for(size_t i = 0; i < n; i++)
    {
        const float w   = g_white.Process();
        const float c   = g_clocked.Process() * 0.5f;
        const float raw = olearia_sdk::Lerp(w, c, blend);

        g_svf.Process(raw);

        frame->out[0][i] = g_svf.Low();
        frame->out[1][i] = g_svf.Band();
        frame->out[2][i] = g_svf.High();
        frame->out[3][i] = raw;

        last_clk = c;
    }

    // Detect stepped changes for S&H CV outputs & Gate Out pulse
    if(fabsf(last_clk - g_prev_clk) > 0.02f)
    {
        g_stepped_cv = olearia_sdk::Clamp01(last_clk + 0.5f);
        g_prev_clk   = last_clk;
        if(rate_hz < 40.0f)
            g_pulse_cnt = 15u;
    }

    g_slewed_cv += 0.02f * (g_stepped_cv - g_slewed_cv);

    frame->cv_out[0] = g_stepped_cv;
    frame->cv_out[1] = g_slewed_cv;
    if(g_pulse_cnt > 0u)
    {
        frame->gate_out = 1u;
        g_pulse_cnt--;
    }
    else
    {
        frame->gate_out = 0u;
    }
}

} // namespace

OLEARIA_DEFINE_APPLET(
    olearia_sdk::MetaBuilder("Noise+", "Olearia")
        .Param(0, "Cutoff", OLEARIA_CURVE_EXP, OLEARIA_UNIT_HZ, 40.0f, 14000.0f, 0.5f)
        .Param(1, "Res", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 90.0f, 0.3f)
        .Param(2, "Rate", OLEARIA_CURVE_EXP, OLEARIA_UNIT_HZ, 2.0f, 20000.0f, 0.5f)
        .Param(3, "Blend", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.4f)
        .Jack(OLEARIA_JACK_OUT1, "LP")
        .Jack(OLEARIA_JACK_OUT2, "BP")
        .Jack(OLEARIA_JACK_OUT3, "HP")
        .Jack(OLEARIA_JACK_OUT4, "Raw")
        .Jack(OLEARIA_JACK_GATE_IN1, "Sync")
        .Jack(OLEARIA_JACK_CV_OUT1, "S&H")
        .Jack(OLEARIA_JACK_CV_OUT2, "Slew")
        .Jack(OLEARIA_JACK_GATE_OUT, "Clk")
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
