#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#if !defined(OLEARIA_HOST_TEST)
#include "per/qspi.h"
#include "stm32h7xx.h"
#else
namespace daisy
{
struct QSPIHandle
{
    enum class Result
    {
        OK = 0,
        ERR,
    };
    uint8_t mem[8192];
    bool    fail_next_write = false;
    void    Clear() { std::memset(mem, 0xFF, sizeof(mem)); }
    Result  Erase(uint32_t start, uint32_t end)
    {
        if(end > sizeof(mem) || start > end)
            return Result::ERR;
        std::memset(mem + start, 0xFF, end - start);
        return Result::OK;
    }
    Result Write(uint32_t addr, uint32_t size, uint8_t* data)
    {
        if(fail_next_write)
        {
            fail_next_write = false;
            return Result::ERR;
        }
        if(addr + size > sizeof(mem))
            return Result::ERR;
        std::memcpy(mem + addr, data, size);
        return Result::OK;
    }
    void* GetData(uint32_t addr) { return addr < sizeof(mem) ? (mem + addr) : nullptr; }
};
} // namespace daisy
inline void SCB_InvalidateDCache_by_Addr(uint32_t*, int32_t) {}
#endif
#include "host/Crc32.hpp"

namespace olearia
{

/**
 * @brief Persistent host settings stored in reserved low QSPI flash (0x90000000).
 *        Explicit-save-only policy protects IS25LP064A flash endurance.
 */
struct OleariaSettingsData
{
    char     default_applet[64];
    uint32_t screensaver_timeout_ms;
    uint8_t  guardrails_enabled;
    uint8_t  tape_ch_mode;
    uint8_t  _pad[2];
    float    voct_scale[4];  // calibrated volts-per-norm (default 5.0f)
    float    voct_offset[4]; // calibrated offset in volts (default 0.0f)
    float    ctrl_min[4];    // calibrated knob/CV CCW endpoint (default 0.0f)
    float    ctrl_max[4];    // calibrated knob/CV CW endpoint (default 1.0f)

    void SetDefaults()
    {
        std::memset(this, 0, sizeof(*this));
        std::strncpy(default_applet, "builtin", sizeof(default_applet) - 1);
        screensaver_timeout_ms = 30000u;
        guardrails_enabled     = 1u;
        tape_ch_mode           = 0u;
        for(int i = 0; i < 4; i++)
        {
            voct_scale[i]  = 5.0f;
            voct_offset[i] = 0.0f;
            ctrl_min[i]    = 0.0f;
            ctrl_max[i]    = 1.0f;
        }
    }
};

/**
 * @brief Power-loss atomic 2-sector A/B ping-pong QSPI settings store.
 *
 * Uses two 4 KB sectors in the Daisy Bootloader reserved area (< 0x40000):
 *   Sector A: offset 0x0000 (0x90000000)
 *   Sector B: offset 0x1000 (0x90001000)
 *
 * Explicit D-Cache invalidation before reads, versioned header + IEEE CRC-32,
 * and alternating sector writes ensure power loss mid-erase never corrupts
 * the last valid configuration.
 */
class QspiSettingsStore
{
  public:
    static constexpr uint32_t kMagic        = 0x4F4C5354u; // 'OLST'
    static constexpr uint16_t kSchemaVer    = 2u;
    static constexpr uint32_t kSectorA      = 0x0000u;
    static constexpr uint32_t kSectorB      = 0x1000u;
    static constexpr uint32_t kSectorBytes  = 4096u;

    explicit QspiSettingsStore(daisy::QSPIHandle& qspi)
    : qspi_(qspi), active_slot_(-1), active_seq_(0u)
    {
        data_.SetDefaults();
    }

    bool Init()
    {
        data_.SetDefaults();
        active_slot_ = -1;
        active_seq_  = 0u;

        Record rec_a{};
        Record rec_b{};
        const bool ok_a = ReadAndValidate(kSectorA, rec_a);
        const bool ok_b = ReadAndValidate(kSectorB, rec_b);

        if(ok_a && (!ok_b || rec_a.seq >= rec_b.seq))
        {
            data_        = rec_a.payload;
            active_slot_ = 0;
            active_seq_  = rec_a.seq;
            return true;
        }
        if(ok_b)
        {
            data_        = rec_b.payload;
            active_slot_ = 1;
            active_seq_  = rec_b.seq;
            return true;
        }
        return false;
    }

    OleariaSettingsData&       Data() { return data_; }
    const OleariaSettingsData& Data() const { return data_; }

    /** Must be called from main() while audio is paused (QSPI erase takes 70..400 ms). */
    bool Save()
    {
        const int      next_slot   = (active_slot_ == 0) ? 1 : 0;
        const uint32_t next_offset = (next_slot == 0) ? kSectorA : kSectorB;
        const uint32_t next_seq    = active_seq_ + 1u;

        Record rec{};
        rec.magic   = kMagic;
        rec.version = kSchemaVer;
        rec.size    = static_cast<uint16_t>(sizeof(OleariaSettingsData));
        rec.seq     = next_seq;
        rec.payload = data_;
        rec.crc32   = ComputeRecordCrc(rec);

        if(qspi_.Erase(next_offset, next_offset + sizeof(Record))
           != daisy::QSPIHandle::Result::OK)
        {
            return false;
        }
        if(qspi_.Write(next_offset, sizeof(Record), reinterpret_cast<uint8_t*>(&rec))
           != daisy::QSPIHandle::Result::OK)
        {
            return false;
        }

        // Invalidate D-Cache for written memory-mapped QSPI region
        InvalidateQspiCache(next_offset, sizeof(Record));

        active_slot_ = next_slot;
        active_seq_  = next_seq;
        return true;
    }

  private:
    struct Record
    {
        uint32_t            magic;
        uint16_t            version;
        uint16_t            size;
        uint32_t            seq;
        uint32_t            crc32;
        OleariaSettingsData payload;
    };

    static uint32_t ComputeRecordCrc(const Record& rec)
    {
        // Cover header fields (excluding crc32 at offset 12..15) + payload
        uint32_t crc = ComputeCrc32(reinterpret_cast<const uint8_t*>(&rec), 12u);
        // Combine deterministically with payload CRC
        const uint32_t payload_crc
            = ComputeCrc32(reinterpret_cast<const uint8_t*>(&rec.payload), sizeof(rec.payload));
        return crc ^ ((payload_crc << 1) | (payload_crc >> 31));
    }

    void InvalidateQspiCache(uint32_t offset, size_t len)
    {
        const uintptr_t raw_addr     = reinterpret_cast<uintptr_t>(qspi_.GetData(offset));
        const uintptr_t aligned_addr = raw_addr & ~static_cast<uintptr_t>(31u);
        const size_t    aligned_len  = ((raw_addr - aligned_addr) + len + 31u) & ~static_cast<size_t>(31u);
        SCB_InvalidateDCache_by_Addr(reinterpret_cast<uint32_t*>(aligned_addr),
                                     static_cast<int32_t>(aligned_len));
    }

    bool ReadAndValidate(uint32_t offset, Record& out)
    {
        InvalidateQspiCache(offset, sizeof(Record));
        const void* ptr = qspi_.GetData(offset);
        if(!ptr)
            return false;
        std::memcpy(&out, ptr, sizeof(Record));
        if(out.magic != kMagic || out.version != kSchemaVer
           || out.size != static_cast<uint16_t>(sizeof(OleariaSettingsData)))
        {
            return false;
        }
        return out.crc32 == ComputeRecordCrc(out);
    }

    daisy::QSPIHandle&  qspi_;
    int                 active_slot_;
    uint32_t            active_seq_;
    OleariaSettingsData data_;
};

} // namespace olearia
