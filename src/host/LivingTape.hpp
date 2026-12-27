#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include "olearia_sdk.h"
#if !defined(OLEARIA_HOST_TEST)
#include "host/MpuGuard.hpp"
#else
namespace olearia
{
struct MpuGuard
{
    static inline void SetLivingTapeWritable(bool) {}
    static inline void SetLivingTapeWritableIsr(bool) {}
};
} // namespace olearia
#endif
#include "host/SdramArena.hpp"

namespace olearia
{

/**
 * @brief Persistent 4-channel planar 30-second Living Tape ring buffer in SDRAM.
 *
 * Lives at 0xC0000000 (24 MiB MPU Region 6). Hardware write-protected as RO
 * whenever an applet executes, and flipped RW briefly inside the Host ISR
 * while recording incoming/outgoing audio blocks.
 */
class LivingTape
{
  public:
    static constexpr uint32_t kMagic         = 0x4F4C5450u; // 'OLTP'
    static constexpr uint32_t kChannels      = OLEARIA_LIVING_TAPE_CH;
    static constexpr uint32_t kCapacity      = OLEARIA_LIVING_TAPE_FRAMES;
    static constexpr size_t   kChannelBytes  = kCapacity * sizeof(float);

    struct alignas(32) Storage
    {
        uint32_t magic;
        uint32_t capacity;
        uint32_t valid_frames;
        uint32_t write_head;
        uint8_t  ch_mode;
        uint8_t  _pad[15];
        alignas(32) float ch[kChannels][kCapacity];
    };

    static_assert(sizeof(Storage) <= SdramMap::kLivingTapeBytes,
                  "LivingTape::Storage exceeds 24 MiB MPU Living Tape region");

    LivingTape() : storage_(nullptr), frozen_(false), menu_hold_active_(false), pre_menu_frozen_(false)
    {
        for(uint32_t c = 0; c < kChannels; c++)
            ch_ptrs_[c] = nullptr;
    }

    void Init(Storage* storage, uint8_t ch_mode)
    {
        storage_ = storage;
        MpuGuard::SetLivingTapeWritable(true);

        // Preserve buffer if magic & bounds are valid across soft reset
        const bool valid = (storage_->magic == kMagic)
                           && (storage_->capacity == kCapacity)
                           && (storage_->write_head < kCapacity)
                           && (storage_->valid_frames <= kCapacity);
        if(!valid)
        {
            storage_->magic        = kMagic;
            storage_->capacity     = kCapacity;
            storage_->valid_frames = 0u;
            storage_->write_head   = 0u;
            std::memset(storage_->_pad, 0, sizeof(storage_->_pad));
        }
        storage_->ch_mode = ch_mode;

        for(uint32_t c = 0; c < kChannels; c++)
            ch_ptrs_[c] = storage_->ch[c];

        MpuGuard::SetLivingTapeWritable(false);
    }

    void SetFrozen(bool frozen) { frozen_ = frozen; }
    bool IsFrozen() const { return frozen_; }

    /** Auto-Hold on Host Menu open: pauses recording and restores exact prior state on close. */
    void EnterMenuAutoHold()
    {
        if(!menu_hold_active_)
        {
            pre_menu_frozen_  = frozen_;
            menu_hold_active_ = true;
            frozen_           = true;
        }
    }

    void ExitMenuAutoHold()
    {
        if(menu_hold_active_)
        {
            frozen_           = pre_menu_frozen_;
            menu_hold_active_ = false;
        }
    }

    void SetChannelMode(uint8_t ch_mode)
    {
        if(!storage_)
            return;
        MpuGuard::SetLivingTapeWritable(true);
        storage_->ch_mode = ch_mode;
        MpuGuard::SetLivingTapeWritable(false);
    }

    /** Called from AudioCallback ISR (placed in ITCMRAM). */
#if !defined(OLEARIA_HOST_TEST)
    __attribute__((section(".itcmram_text")))
#endif
    void RecordBlockIsr(const float* const* in,
                        const float* const* out,
                        size_t              size)
    {
        if(!storage_ || frozen_ || size == 0u)
            return;

        MpuGuard::SetLivingTapeWritableIsr(true);

        uint32_t       wh    = storage_->write_head;
        uint32_t       valid = storage_->valid_frames;
        const uint8_t  mode  = storage_->ch_mode;

        const float* src[4];
        if(mode == OLEARIA_TAPE_MODE_QUAD_IN)
        {
            src[0] = in[0];
            src[1] = in[1];
            src[2] = in[2];
            src[3] = in[3];
        }
        else if(mode == OLEARIA_TAPE_MODE_QUAD_OUT)
        {
            src[0] = out[0];
            src[1] = out[1];
            src[2] = out[2];
            src[3] = out[3];
        }
        else
        {
            // Default: ch[0..1]=dry IN1-2, ch[2..3]=wet OUT1-2
            src[0] = in[0];
            src[1] = in[1];
            src[2] = out[0];
            src[3] = out[1];
        }

        for(size_t i = 0; i < size; i++)
        {
            storage_->ch[0][wh] = src[0][i];
            storage_->ch[1][wh] = src[1][i];
            storage_->ch[2][wh] = src[2][i];
            storage_->ch[3][wh] = src[3][i];
            wh++;
            if(wh >= kCapacity)
                wh = 0u;
        }

        storage_->write_head = wh;
        if(valid < kCapacity)
        {
            valid += static_cast<uint32_t>(size);
            if(valid > kCapacity)
                valid = kCapacity;
            storage_->valid_frames = valid;
        }

        MpuGuard::SetLivingTapeWritableIsr(false);
    }

    bool GetInfo(OleariaLivingTapeInfo* out_info) const
    {
        if(!storage_ || !out_info)
            return false;
        out_info->channels        = ch_ptrs_;
        out_info->capacity_frames = kCapacity;
        out_info->valid_frames    = storage_->valid_frames;
        out_info->write_head      = storage_->write_head;
        out_info->ch_mode         = storage_->ch_mode;
        out_info->frozen          = frozen_ ? 1u : 0u;
        out_info->_pad[0]         = 0u;
        out_info->_pad[1]         = 0u;
        return true;
    }

  private:
    Storage*     storage_;
    const float* ch_ptrs_[kChannels];
    volatile bool frozen_;
    bool          menu_hold_active_;
    bool          pre_menu_frozen_;
};

} // namespace olearia
