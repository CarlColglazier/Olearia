#pragma once

#include <cmath>
#include <cstdint>
#include "olearia_applet.hpp"
#include "ringverb/reverb.h"

namespace olearia_dsp
{

/**
 * @brief Shared Stereo Rings Reverb DSP core used by both BuiltinReverb (Host fallback)
 *        and applets/reverb/main.cpp (standalone reverb.olr) — zero code duplication.
 */
struct ReverbCore
{
    torus::Reverb reverb;
    float         wet_left[OLEARIA_MAX_BLOCK_SIZE];
    float         wet_right[OLEARIA_MAX_BLOCK_SIZE];
    float         env_follower;

    static constexpr OleariaAppletMeta MakeMeta(const char* name)
    {
        return olearia_sdk::MetaBuilder(name, "Olearia")
            .Param(0, "Mix", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.5f)
            .Param(1, "Decay", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 5.0f, 98.0f, 0.5f)
            .Param(2, "Diff", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 25.0f, 85.0f, 0.625f)
            .Param(3, "Damp", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 5.0f, 95.0f, 0.7f)
            .Jack(OLEARIA_JACK_IN1, "In L")
            .Jack(OLEARIA_JACK_IN2, "In R")
            .Jack(OLEARIA_JACK_OUT1, "Wet L")
            .Jack(OLEARIA_JACK_OUT2, "Wet R")
            .Jack(OLEARIA_JACK_OUT3, "Dry L")
            .Jack(OLEARIA_JACK_OUT4, "Dry R")
            .Jack(OLEARIA_JACK_GATE_IN1, "Freeze")
            .Jack(OLEARIA_JACK_CV_OUT1, "TailEnv")
            .Jack(OLEARIA_JACK_CV_OUT2, "FrzCV")
            .Jack(OLEARIA_JACK_GATE_OUT, "FrzGt")
            .Flags(OLEARIA_FLAG_OWNS_CV_OUT_1 | OLEARIA_FLAG_OWNS_CV_OUT_2
                   | OLEARIA_FLAG_OWNS_GATE_OUT)
            .Build();
    }

    bool Init(const OleariaHostApi* host)
    {
        auto* mem = static_cast<uint16_t*>(
            host->sdram_alloc(torus::Reverb::kBufferSize * sizeof(uint16_t), 32));
        if(!mem)
            return false;

        reverb.Init(mem, host->sample_rate);
        reverb.set_amount(0.5f);
        reverb.set_time(0.5f);
        reverb.set_diffusion(0.625f);
        reverb.set_lp(0.7f);
        reverb.set_input_gain(0.5f);
        env_follower = 0.0f;
        return true;
    }

    void Process(OleariaAudioFrame* frame)
    {
        const float amount    = olearia_sdk::Clamp01(frame->ctrl[0]);
        const float time      = 0.05f + 0.93f * olearia_sdk::Clamp01(frame->ctrl[1]);
        const float diffusion = 0.25f + 0.60f * olearia_sdk::Clamp01(frame->ctrl[2]);
        const float lp        = 0.05f + 0.90f * olearia_sdk::Clamp01(frame->ctrl[3]);
        const bool  freeze    = (frame->gate_in[0] != 0u);

        reverb.set_amount(amount);
        reverb.set_diffusion(diffusion);
        reverb.set_lp(lp);
        if(freeze)
        {
            reverb.set_time(1.0f);
            reverb.set_input_gain(0.0f);
        }
        else
        {
            reverb.set_time(time);
            reverb.set_input_gain(0.5f);
        }

        const size_t n = frame->size > OLEARIA_MAX_BLOCK_SIZE
                             ? OLEARIA_MAX_BLOCK_SIZE
                             : frame->size;
        for(size_t i = 0; i < n; i++)
        {
            wet_left[i]  = frame->in[0][i];
            wet_right[i] = frame->in[1][i];
        }

        reverb.Process(wet_left, wet_right, n);

        float block_peak = 0.0f;
        for(size_t i = 0; i < n; i++)
        {
            frame->out[0][i] = wet_left[i];
            frame->out[1][i] = wet_right[i];
            frame->out[2][i] = frame->in[0][i];
            frame->out[3][i] = frame->in[1][i];

            const float mag = fabsf(wet_left[i]) + fabsf(wet_right[i]);
            if(mag > block_peak)
                block_peak = mag;
        }

        const float target = olearia_sdk::Clamp01(block_peak);
        const float coeff  = target > env_follower ? 0.15f : 0.015f;
        env_follower += coeff * (target - env_follower);

        frame->cv_out[0] = env_follower;
        frame->cv_out[1] = freeze ? 1.0f : 0.0f;
        frame->gate_out  = freeze ? 1u : 0u;
    }

    void Deinit() { reverb.Clear(); }
};

} // namespace olearia_dsp
