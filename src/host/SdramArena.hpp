#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace olearia
{

/**
 * @brief Clean MPU-aligned 64 MiB SDRAM partition map (0xC0000000..0xC3FFFFFF):
 *   0xC0000000 (24 MiB): Living Tape persistent 4-ch audio ring buffer (MPU RO during applet)
 *   0xC1800000 ( 8 MiB): Host Hot Bank (.olr binary cache + bounce staging)
 *   0xC2000000 (32 MiB): Per-Applet Scratch Arena (host->sdram_alloc, reset per init)
 */
namespace SdramMap
{
static constexpr uintptr_t kBaseAddr          = 0xC0000000u;
static constexpr size_t    kLivingTapeBytes   = 24u * 1024u * 1024u;
static constexpr size_t    kHotBankBytes      = 8u * 1024u * 1024u;
static constexpr size_t    kScratchArenaBytes = 32u * 1024u * 1024u;
static constexpr size_t    kTotalBytes        = kLivingTapeBytes + kHotBankBytes + kScratchArenaBytes;

static constexpr uintptr_t kLivingTapeAddr    = kBaseAddr;
static constexpr uintptr_t kHotBankAddr       = kLivingTapeAddr + kLivingTapeBytes;
static constexpr uintptr_t kScratchArenaAddr  = kHotBankAddr + kHotBankBytes;
} // namespace SdramMap

/**
 * @brief Shared 32 MiB per-applet SDRAM bump allocator reset before every applet init.
 *        Enforces >= 32-byte alignment for Cortex-M7 L1 D-Cache line safety.
 */
class SdramArena
{
  public:
    static constexpr size_t kCapacityBytes = SdramMap::kScratchArenaBytes;

    SdramArena(uint8_t* base, size_t capacity)
    : base_(base), capacity_(capacity), offset_(0)
    {
    }

    void Reset() { offset_ = 0; }

    size_t Mark() const { return offset_; }
    void   Rollback(size_t mark)
    {
        if(mark <= offset_)
            offset_ = mark;
    }

    void* Alloc(size_t bytes, size_t align = 32)
    {
        if(bytes == 0)
            return nullptr;
        // Minimum 32-byte alignment for Cortex-M7 D-Cache line safety
        if(align < 32u)
            align = 32u;
        // Round align up to next power of two if needed
        if((align & (align - 1u)) != 0u)
        {
            size_t p = 32u;
            while(p < align && p < (1u << 20))
                p <<= 1u;
            align = p;
        }
        const uintptr_t base_addr = reinterpret_cast<uintptr_t>(base_);
        const uintptr_t cur_addr  = base_addr + offset_;
        const uintptr_t mask      = align - 1u;
        const uintptr_t aligned_a = (cur_addr + mask) & ~mask;
        const size_t    aligned   = static_cast<size_t>(aligned_a - base_addr);
        if(aligned > capacity_ || bytes > (capacity_ - aligned))
            return nullptr;

        uint8_t* ptr = base_ + aligned;
        std::memset(ptr, 0, bytes);
        offset_ = aligned + bytes;
        return ptr;
    }

    size_t UsedBytes() const { return offset_; }
    size_t CapacityBytes() const { return capacity_; }

  private:
    uint8_t* base_;
    size_t   capacity_;
    size_t   offset_;
};

} // namespace olearia
