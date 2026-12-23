#pragma once

#include <cstdint>
#include "Applet.hpp"
#include "ringverb/reverb.h"

namespace olearia
{

/**
 * @brief Stereo reverb applet based on Mutable Instruments Rings (Ringverb).
 *
 * Controls:
 *  - CTRL 1: Dry/Wet amount
 *  - CTRL 2: Decay time
 *  - CTRL 3: Diffusion
 *  - CTRL 4: High-frequency damping (low-pass)
 *  - GATE IN 1: Freeze (holds tail indefinitely while high)
 *
 * Audio I/O:
 *  - IN 1/2: Stereo input
 *  - OUT 1/2: Stereo reverb output
 *  - OUT 3/4: Stereo dry passthrough
 */
class ReverbApplet : public Applet
{
  public:
    explicit ReverbApplet(uint16_t* buffer) : buffer_(buffer) {}

    const char* Name() const override { return "Reverb"; }

    void Init(float sample_rate) override
    {
        reverb_.Init(buffer_, sample_rate);
        reverb_.set_amount(0.5f);
        reverb_.set_time(0.5f);
        reverb_.set_diffusion(0.625f);
        reverb_.set_lp(0.7f);
        reverb_.set_input_gain(0.5f);
    }

    void OnSelect() override { reverb_.Clear(); }

    void ProcessAudio(daisy::DaisyPatch&               patch,
                      daisy::AudioHandle::InputBuffer  in,
                      daisy::AudioHandle::OutputBuffer out,
                      size_t                           size) override
    {
        const float amount    = Clamp01(patch.GetKnobValue(daisy::DaisyPatch::CTRL_1));
        const float time      = 0.05f + 0.93f * Clamp01(patch.GetKnobValue(daisy::DaisyPatch::CTRL_2));
        const float diffusion = 0.25f + 0.60f * Clamp01(patch.GetKnobValue(daisy::DaisyPatch::CTRL_3));
        const float lp        = 0.05f + 0.90f * Clamp01(patch.GetKnobValue(daisy::DaisyPatch::CTRL_4));
        const bool  freeze    = patch.gate_input[daisy::DaisyPatch::GATE_IN_1].State();

        reverb_.set_amount(amount);
        reverb_.set_diffusion(diffusion);
        reverb_.set_lp(lp);
        if(freeze)
        {
            reverb_.set_time(1.0f);
            reverb_.set_input_gain(0.0f);
        }
        else
        {
            reverb_.set_time(time);
            reverb_.set_input_gain(0.5f);
        }

        const size_t n = size > kMaxBlockSize ? kMaxBlockSize : size;
        for(size_t i = 0; i < n; i++)
        {
            wet_left_[i]  = in[0][i];
            wet_right_[i] = in[1][i];
        }

        reverb_.Process(wet_left_, wet_right_, n);

        for(size_t i = 0; i < n; i++)
        {
            out[0][i] = wet_left_[i];
            out[1][i] = wet_right_[i];
            out[2][i] = in[0][i];
            out[3][i] = in[1][i];
        }
    }

  private:
    uint16_t*     buffer_;
    torus::Reverb reverb_;
    float         wet_left_[kMaxBlockSize];
    float         wet_right_[kMaxBlockSize];
};

} // namespace olearia
