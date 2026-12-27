#include <cmath>
#include <cstdint>
#include "olearia_applet.hpp"
#include "olearia_patch_compat.hpp"

namespace
{

constexpr float kTwoPi = 6.28318530717958647692f;

olearia_sdk::PatchCompat g_patch;
float                    g_phase     = 0.0f;
float                    g_rate_hz   = 2.0f;
float                    g_depth     = 0.5f;
bool                     g_stereo_ph = false;

bool AppInit(const OleariaHostApi* api)
{
    g_patch.Init(api);
    g_phase     = 0.0f;
    g_stereo_ph = false;
    return true;
}

void AppProcess(OleariaAudioFrame* frame)
{
    g_patch.BeginBlock(frame);
    g_patch.ProcessAllControls();

    const float sr = g_patch.AudioSampleRate();
    g_rate_hz      = 0.2f + g_patch.GetKnobValue(olearia_sdk::PatchCompat::CTRL_1) * 14.0f;
    g_depth        = g_patch.GetKnobValue(olearia_sdk::PatchCompat::CTRL_2);
    const float drive
        = 1.0f + g_patch.GetKnobValue(olearia_sdk::PatchCompat::CTRL_3) * 2.5f;
    const float mix = g_patch.GetKnobValue(olearia_sdk::PatchCompat::CTRL_4);

    if(g_patch.gate_input[olearia_sdk::PatchCompat::GATE_IN_1].Trig())
        g_phase = 0.0f;
    if(g_patch.encoder.RisingEdge())
        g_stereo_ph = !g_stereo_ph;

    const float inc = g_rate_hz / sr;
    float       lfo_l = 0.5f;
    float       lfo_r = 0.5f;

    for(size_t i = 0; i < frame->size; i++)
    {
        g_phase += inc;
        if(g_phase >= 1.0f)
            g_phase -= 1.0f;

        lfo_l = 0.5f + 0.5f * sinf(kTwoPi * g_phase);
        lfo_r = g_stereo_ph ? (1.0f - lfo_l) : lfo_l;

        const float mod_l = 1.0f - g_depth * (1.0f - lfo_l);
        const float mod_r = 1.0f - g_depth * (1.0f - lfo_r);

        const float dry_l = frame->in[0][i];
        const float dry_r = frame->in[1][i];

        const float wet_l = tanhf(dry_l * drive) * mod_l;
        const float wet_r = tanhf(dry_r * drive) * mod_r;

        frame->out[0][i] = dry_l + (wet_l - dry_l) * mix;
        frame->out[1][i] = dry_r + (wet_r - dry_r) * mix;
        frame->out[2][i] = wet_l;
        frame->out[3][i] = wet_r;
    }

    g_patch.seed.dac.WriteValue(olearia_sdk::PatchCompat::DacProxy::Channel::ONE,
                                static_cast<uint16_t>(lfo_l * 4095.0f));
    g_patch.seed.dac.WriteValue(olearia_sdk::PatchCompat::DacProxy::Channel::TWO,
                                static_cast<uint16_t>(lfo_r * 4095.0f));
    g_patch.gate_output.Write(lfo_l > 0.5f);
}

void AppEncoder(int16_t delta, bool button_pressed)
{
    g_patch.OnEncoder(delta, button_pressed);
}

void AppDeinit(void) {}

constexpr OleariaAppletMeta kMeta
    = olearia_sdk::MetaBuilder("CompatTrem", "Olearia")
          .Param(0, "Rate", OLEARIA_CURVE_EXP, OLEARIA_UNIT_HZ, 0.2f, 14.2f, 0.3f)
          .Param(1, "Depth", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.6f)
          .Param(2, "Drive", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.2f)
          .Param(3, "Mix", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.8f)
          .Jack(OLEARIA_JACK_IN1, "InL")
          .Jack(OLEARIA_JACK_IN2, "InR")
          .Jack(OLEARIA_JACK_OUT1, "OutL")
          .Jack(OLEARIA_JACK_OUT2, "OutR")
          .Jack(OLEARIA_JACK_OUT3, "WetL")
          .Jack(OLEARIA_JACK_OUT4, "WetR")
          .Jack(OLEARIA_JACK_GATE_IN1, "Sync")
          .Jack(OLEARIA_JACK_CV_OUT1, "LfoL")
          .Jack(OLEARIA_JACK_CV_OUT2, "LfoR")
          .Jack(OLEARIA_JACK_GATE_OUT, "Clk")
          .Flags(OLEARIA_FLAG_ALLOW_HOST_BAR)
          .Build();

} // namespace

OLEARIA_DEFINE_APPLET(kMeta,
                      AppInit,
                      AppProcess,
                      nullptr,
                      AppEncoder,
                      AppDeinit,
                      nullptr,
                      nullptr)
