#pragma once

#include <cmath>
#include "Applet.hpp"
#include "daisysp.h"

namespace olearia
{

/**
 * @brief Multi-output filtered white/clocked noise generator applet.
 *
 * Controls:
 *  - CTRL 1: Filter cutoff frequency (40 Hz - 14 kHz, exponential)
 *  - CTRL 2: Filter resonance (0.0 - 0.9)
 *  - CTRL 3: Clocked noise rate (2 Hz - 20 kHz, exponential)
 *  - CTRL 4: Blend (0 = White Noise, 1 = Clocked Noise)
 *  - GATE IN 1: Sync/re-trigger clocked noise sample-and-hold
 *
 * Audio I/O:
 *  - OUT 1: Low-pass filtered noise
 *  - OUT 2: Band-pass filtered noise
 *  - OUT 3: High-pass filtered noise
 *  - OUT 4: Raw blended noise
 */
class NoiseApplet : public Applet
{
  public:
    const char* Name() const override { return "Noise"; }

    void Init(float sample_rate) override
    {
        white_.Init();
        white_.SetAmp(0.5f);
        clocked_.Init(sample_rate);
        clocked_.SetFreq(1000.0f);
        svf_.Init(sample_rate);
        svf_.SetDrive(0.25f);
    }

    void ProcessAudio(daisy::DaisyPatch&               patch,
                      daisy::AudioHandle::InputBuffer  in,
                      daisy::AudioHandle::OutputBuffer out,
                      size_t                           size) override
    {
        (void)in;

        const float cutoff_norm = Clamp01(patch.GetKnobValue(daisy::DaisyPatch::CTRL_1));
        const float res_norm    = Clamp01(patch.GetKnobValue(daisy::DaisyPatch::CTRL_2));
        const float rate_norm   = Clamp01(patch.GetKnobValue(daisy::DaisyPatch::CTRL_3));
        const float blend       = Clamp01(patch.GetKnobValue(daisy::DaisyPatch::CTRL_4));

        // Exponential frequency mapping: 40 Hz..14 kHz cutoff, 2 Hz..20 kHz clock rate
        const float cutoff_hz = 40.0f * powf(350.0f, cutoff_norm);
        const float rate_hz   = 2.0f * powf(10000.0f, rate_norm);

        svf_.SetFreq(cutoff_hz);
        svf_.SetRes(res_norm * 0.9f);
        clocked_.SetFreq(rate_hz);

        if(patch.gate_input[daisy::DaisyPatch::GATE_IN_1].Trig())
        {
            clocked_.Sync();
        }

        for(size_t i = 0; i < size; i++)
        {
            const float white_sample   = white_.Process();
            const float clocked_sample = clocked_.Process() * 0.5f;
            const float raw            = white_sample + (clocked_sample - white_sample) * blend;

            svf_.Process(raw);

            out[0][i] = svf_.Low();
            out[1][i] = svf_.Band();
            out[2][i] = svf_.High();
            out[3][i] = raw;
        }
    }

  private:
    daisysp::WhiteNoise   white_;
    daisysp::ClockedNoise clocked_;
    daisysp::Svf          svf_;
};

} // namespace olearia
