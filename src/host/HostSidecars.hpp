#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include "olearia_sdk.h"

namespace olearia
{

/**
 * @brief Lightweight built-in Host Sidecars:
 *   1. MasterClock: block-rate BPM clock generating OleariaClock (quarter/16th/reset ticks)
 *   2. ModSidecar:  triangle LFO + stepped LFSR S&H that can drive CV OUT / GATE OUT
 *                   and optionally attenuvert internally onto CTRL 1..4.
 *
 * Pure C++14, zero-heap, zero-HAL — fully unit-testable on desktop and ISR-safe on STM32.
 */
class HostSidecars
{
  public:
    static constexpr float kPi = 3.14159265358979323846f;

    HostSidecars()
    : sample_rate_(48000.0f),
      bpm_(120.0f),
      running_(true),
      quarter_phase_(0.0f),
      last_16th_(0),
      pending_reset_(false),
      lfo_phase_(0.0f),
      lfo_rate_hz_(0.5f),
      sh_val_(0.5f),
      rng_(0xACE1u)
    {
        for(size_t i = 0; i < OLEARIA_NUM_CTRLS; i++)
            ctrl_mod_depth_[i] = 0.0f;
    }

    void Init(float sample_rate)
    {
        sample_rate_   = sample_rate > 1000.0f ? sample_rate : 48000.0f;
        quarter_phase_ = 0.0f;
        last_16th_     = 0;
        pending_reset_ = false;
        lfo_phase_     = 0.0f;
        sh_val_        = 0.5f;
    }

    void  SetBpm(float bpm)
    {
        if(bpm < 20.0f)
            bpm = 20.0f;
        if(bpm > 300.0f)
            bpm = 300.0f;
        bpm_ = bpm;
    }
    float GetBpm() const { return bpm_; }
    void  SetRunning(bool running) { running_ = running; }
    bool  IsRunning() const { return running_; }
    void  TriggerReset() { pending_reset_ = true; }

    void SetLfoRateHz(float hz)
    {
        if(hz < 0.01f)
            hz = 0.01f;
        if(hz > 20.0f)
            hz = 20.0f;
        lfo_rate_hz_ = hz;
    }

    /** Bipolar attenuverter depth [-1..+1] routing LFO onto CTRL i internally. */
    void SetCtrlModDepth(size_t idx, float depth)
    {
        if(idx >= OLEARIA_NUM_CTRLS)
            return;
        if(depth < -1.0f)
            depth = -1.0f;
        if(depth > 1.0f)
            depth = 1.0f;
        ctrl_mod_depth_[idx] = depth;
    }

    float GetCtrlModDepth(size_t idx) const
    {
        return idx < OLEARIA_NUM_CTRLS ? ctrl_mod_depth_[idx] : 0.0f;
    }

    /** Advance clock & LFO by one audio block and return updated OleariaClock. */
    OleariaClock TickBlock(size_t block_size)
    {
        OleariaClock clk{};
        clk.bpm     = bpm_;
        clk.running = running_ ? 1u : 0u;

        const float dt = static_cast<float>(block_size) / sample_rate_;

        if(pending_reset_)
        {
            pending_reset_ = false;
            quarter_phase_ = 0.0f;
            last_16th_     = 0;
            clk.reset_trig = 1u;
            clk.tick_quarter = 1u;
            clk.tick_16th    = 1u;
            sh_val_          = NextRand01();
        }
        else if(running_)
        {
            const float beats_per_sec = bpm_ / 60.0f;
            quarter_phase_ += beats_per_sec * dt;
            if(quarter_phase_ >= 1.0f)
            {
                quarter_phase_ -= floorf(quarter_phase_);
                clk.tick_quarter = 1u;
            }
            const int cur_16th = static_cast<int>(quarter_phase_ * 4.0f) & 3;
            if(cur_16th != last_16th_)
            {
                last_16th_    = cur_16th;
                clk.tick_16th = 1u;
                sh_val_       = NextRand01();
            }
        }

        clk.phase = quarter_phase_;

        lfo_phase_ += lfo_rate_hz_ * dt;
        if(lfo_phase_ >= 1.0f)
            lfo_phase_ -= floorf(lfo_phase_);

        return clk;
    }

    /** Unipolar [0..1] triangle LFO output. */
    float GetLfo01() const
    {
        return (lfo_phase_ < 0.5f) ? (lfo_phase_ * 2.0f) : (2.0f - lfo_phase_ * 2.0f);
    }

    /** Bipolar [-1..+1] triangle LFO output. */
    float GetLfoBipolar() const { return GetLfo01() * 2.0f - 1.0f; }

    /** Stepped [0..1] S&H output updated on every 16th-note tick. */
    float GetSampleAndHold01() const { return sh_val_; }

    /** Apply internal Sidecar attenuverter modulation onto a normalized CTRL [0..1] value. */
    float ApplyCtrlMod(size_t idx, float base_norm01) const
    {
        if(idx >= OLEARIA_NUM_CTRLS || ctrl_mod_depth_[idx] == 0.0f)
            return base_norm01;
        float v = base_norm01 + ctrl_mod_depth_[idx] * (GetLfoBipolar() * 0.5f);
        if(v < 0.0f)
            v = 0.0f;
        if(v > 1.0f)
            v = 1.0f;
        return v;
    }

  private:
    float NextRand01()
    {
        uint32_t x = rng_;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rng_ = x;
        return static_cast<float>(x & 0xFFFFu) / 65535.0f;
    }

    float    sample_rate_;
    float    bpm_;
    bool     running_;
    float    quarter_phase_;
    int      last_16th_;
    bool     pending_reset_;
    float    lfo_phase_;
    float    lfo_rate_hz_;
    float    sh_val_;
    uint32_t rng_;
    float    ctrl_mod_depth_[OLEARIA_NUM_CTRLS];
};

} // namespace olearia
