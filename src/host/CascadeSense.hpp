#pragma once

#include <cstddef>
#include <cstdint>
#include "olearia_sdk.h"

namespace olearia
{

/**
 * @brief Software "Cascade Jack-Sense" for Daisy Patch audio inputs IN 1..4.
 *
 * Daisy Patch hardware-normals IN 1 -> IN 2 -> IN 3 -> IN 4 on the PCB ahead
 * of 4 synchronous AK4556 ADC channels, with no physical jack-sense GPIO pins.
 *
 * Because the PCB normal is a 0-sample-lag analog trace, an unpatched IN(k+1)
 * matches IN(k) sample-for-sample within resistor tolerance (residual < 1%).
 * Plugging ANY cable into IN(k+1) — an independent source, a silent/dummy plug,
 * or even an external Eurorack feedback loop from OUT 3-4 (which has ~35 samples
 * of codec DAC+ADC group delay) — breaks 0-lag identity immediately.
 *
 * Returned bitmask:
 *   bit 0 (0x01): IN 1 carries active signal above ADC noise floor
 *   bit 1 (0x02): IN 2 is physically patched (un-normalled from IN 1)
 *   bit 2 (0x04): IN 3 is physically patched (un-normalled from IN 2)
 *   bit 3 (0x08): IN 4 is physically patched (un-normalled from IN 3)
 */
class CascadeSense
{
  public:
    static constexpr float kEnergyFloor = 1.0e-6f; // ~ -60 dBFS
    static constexpr float kEmaAlpha    = 0.12f;
    static constexpr float kSetThresh   = 0.12f;   // flip -> patched (~0.7 ms)
    static constexpr float kClearThresh = 0.03f;   // flip -> normalled (~9 ms, tolerates 10% gain delta)

    CascadeSense() { Reset(); }

    void Reset()
    {
        e0_ema_     = 0.0f;
        in1_active_ = false;
        for(size_t k = 0; k < OLEARIA_NUM_AUDIO_CH; k++)
        {
            err_ema_[k] = 0.0f;
            patched_[k] = false;
        }
    }

    uint8_t ProcessBlock(const float* const* in, size_t size)
    {
        if(!in || size == 0u)
            return GetMask();

        const float inv_n = 1.0f / static_cast<float>(size);
        float       energy[OLEARIA_NUM_AUDIO_CH];
        for(size_t c = 0; c < OLEARIA_NUM_AUDIO_CH; c++)
        {
            float acc = 0.0f;
            if(in[c])
            {
                for(size_t i = 0; i < size; i++)
                {
                    const float x = in[c][i];
                    acc += x * x;
                }
            }
            energy[c] = acc * inv_n;
        }

        e0_ema_     = (1.0f - kEmaAlpha) * e0_ema_ + kEmaAlpha * energy[0];
        in1_active_ = (e0_ema_ > kEnergyFloor);

        for(size_t k = 1; k < OLEARIA_NUM_AUDIO_CH; k++)
        {
            const float e_prev = energy[k - 1u];
            const float e_cur  = energy[k];

            if(e_prev > kEnergyFloor && in[k] && in[k - 1u])
            {
                float diff_acc = 0.0f;
                for(size_t i = 0; i < size; i++)
                {
                    const float d = in[k][i] - in[k - 1u][i];
                    diff_acc += d * d;
                }
                float ratio = (diff_acc * inv_n) / (e_prev + 1.0e-12f);
                if(ratio > 2.0f)
                    ratio = 2.0f;

                err_ema_[k] = (1.0f - kEmaAlpha) * err_ema_[k] + kEmaAlpha * ratio;
                if(err_ema_[k] > kSetThresh)
                    patched_[k] = true;
                else if(err_ema_[k] < kClearThresh)
                    patched_[k] = false;
            }
            else if(e_cur > 4.0f * kEnergyFloor)
            {
                // Upstream jack is silent while IN(k+1) has signal -> definitely patched
                err_ema_[k] = (1.0f - kEmaAlpha) * err_ema_[k] + kEmaAlpha * 1.0f;
                if(err_ema_[k] > kSetThresh)
                    patched_[k] = true;
            }
            // If both upstream and current are silent, hold latched state without chatter.
        }

        return GetMask();
    }

    uint8_t GetMask() const
    {
        uint8_t m = in1_active_ ? 0x01u : 0x00u;
        for(size_t k = 1; k < OLEARIA_NUM_AUDIO_CH; k++)
        {
            if(patched_[k])
                m |= static_cast<uint8_t>(1u << k);
        }
        return m;
    }

    bool IsPatched(size_t ch_idx) const
    {
        if(ch_idx == 0u)
            return in1_active_;
        return ch_idx < OLEARIA_NUM_AUDIO_CH ? patched_[ch_idx] : false;
    }

  private:
    float e0_ema_;
    bool  in1_active_;
    float err_ema_[OLEARIA_NUM_AUDIO_CH];
    bool  patched_[OLEARIA_NUM_AUDIO_CH];
};

} // namespace olearia
