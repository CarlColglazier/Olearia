#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include "olearia_sdk.h"

namespace olearia
{

/**
 * @brief 4-snapshot Scene Deck for the active applet.
 *
 * Stores normalized CTRL 1..4 values plus an optional opaque state blob
 * captured via applet->save_state() and restored via applet->load_state().
 * When gate_advance_enabled is true, Host masks frame->gate_in[1] and
 * frame->gate_trig[1] so the applet never double-triggers on Scene Advance.
 */
class SceneDeck
{
  public:
    static constexpr size_t kNumScenes    = 4u;
    static constexpr size_t kMaxStateSize = 1024u;

    struct Scene
    {
        bool    valid;
        float   ctrl[OLEARIA_NUM_CTRLS];
        size_t  state_size;
        uint8_t state[kMaxStateSize];
    };

    SceneDeck() : active_idx_(0u), gate_advance_enabled_(false) { ClearAll(); }

    void ClearAll()
    {
        active_idx_ = 0u;
        for(size_t i = 0; i < kNumScenes; i++)
        {
            scenes_[i].valid      = false;
            scenes_[i].state_size = 0u;
            for(size_t c = 0; c < OLEARIA_NUM_CTRLS; c++)
                scenes_[i].ctrl[c] = 0.5f;
        }
    }

    size_t GetActiveIndex() const { return active_idx_; }
    bool   IsSlotValid(size_t idx) const { return idx < kNumScenes && scenes_[idx].valid; }
    bool   IsGateAdvanceEnabled() const { return gate_advance_enabled_; }
    void   SetGateAdvanceEnabled(bool enabled) { gate_advance_enabled_ = enabled; }

    /** Main-loop only: capture current CTRL values and optional applet state blob. */
    bool Capture(size_t idx, const float ctrl[OLEARIA_NUM_CTRLS], const OleariaAppletHeader* app)
    {
        if(idx >= kNumScenes)
            return false;

        Scene& s = scenes_[idx];
        for(size_t c = 0; c < OLEARIA_NUM_CTRLS; c++)
            s.ctrl[c] = ctrl ? ctrl[c] : 0.5f;

        s.state_size = 0u;
        if(app && app->save_state)
        {
            const size_t n = app->save_state(s.state, kMaxStateSize);
            s.state_size   = (n <= kMaxStateSize) ? n : 0u;
        }
        s.valid     = true;
        active_idx_ = idx;
        return true;
    }

    /** Main-loop only: recall CTRL values and optional applet state blob. */
    bool Recall(size_t idx, float out_ctrl[OLEARIA_NUM_CTRLS], const OleariaAppletHeader* app)
    {
        if(idx >= kNumScenes || !scenes_[idx].valid)
            return false;

        const Scene& s = scenes_[idx];
        if(out_ctrl)
        {
            for(size_t c = 0; c < OLEARIA_NUM_CTRLS; c++)
                out_ctrl[c] = s.ctrl[c];
        }
        if(app && app->load_state && s.state_size > 0u)
        {
            app->load_state(s.state, s.state_size);
        }
        active_idx_ = idx;
        return true;
    }

    /** Advance to the next valid scene (or wrap to active if none valid). */
    size_t NextValidScene() const
    {
        for(size_t step = 1; step <= kNumScenes; step++)
        {
            const size_t cand = (active_idx_ + step) % kNumScenes;
            if(scenes_[cand].valid)
                return cand;
        }
        return active_idx_;
    }

    const Scene& GetScene(size_t idx) const { return scenes_[idx < kNumScenes ? idx : 0u]; }

  private:
    size_t active_idx_;
    bool   gate_advance_enabled_;
    Scene  scenes_[kNumScenes];
};

} // namespace olearia
