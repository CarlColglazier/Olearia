#pragma once

#include <cstddef>
#include <cstdint>
#include "stm32h7xx.h"
#include "sys/system.h"

namespace olearia
{

/**
 * @brief Crash-recovery state stored in non-cacheable BACKUP_SRAM (survives soft reset).
 *        Placed at 0x38800100 so 0x38800000 remains reserved for libDaisy's boot_info.
 */
struct CrashRecord
{
    static constexpr uint32_t kMagic = 0x4F4C4352u; // 'OLCR'

    enum State : uint32_t
    {
        STATE_IDLE        = 0,
        STATE_LOADING     = 1,
        STATE_RUNNING     = 2,
        STATE_CRASHED     = 3,
        STATE_HOST_CRASH  = 4,
    };

    uint32_t magic;
    uint32_t state;
    uint32_t crash_count; // consecutive crashes before healthy uptime -> triggers safe mode
    uint32_t fault_cfsr;
    uint32_t fault_hfsr;
    uint32_t fault_mmfar;
    uint32_t fault_bfar;
    uint32_t fault_pc;
    uint32_t fault_lr;
    char     applet_name[32];
};

static constexpr uintptr_t kCrashRecordAddr = 0x38800100u;

inline volatile CrashRecord& GetCrashRecord()
{
    return *reinterpret_cast<volatile CrashRecord*>(kCrashRecordAddr);
}

/**
 * @brief Fault isolation & crash telemetry guard for dynamically loaded applets.
 */
class CrashGuard
{
  public:
    static volatile uint32_t in_applet_depth;

    struct AppletCallScope
    {
        AppletCallScope()
        {
            in_applet_depth = in_applet_depth + 1u;
            __DMB();
        }
        ~AppletCallScope()
        {
            __DMB();
            if(in_applet_depth > 0u)
                in_applet_depth = in_applet_depth - 1u;
        }
    };

    /**
     * @brief Explicitly initialize BACKUP_SRAM, enable specific Cortex-M7 fault
     *        exceptions (MemManage, BusFault, UsageFault), and inspect prior crash.
     *
     * @param out_crashed_name  Buffer receiving offending applet name (if any).
     * @param out_len           Size of out_crashed_name.
     * @param out_safe_mode     Set true if crash_count >= 2 (boot-loop protection).
     * @return true if recovering from a prior fault.
     */
    static bool InitAndCheckCrash(char* out_crashed_name, size_t out_len, bool* out_safe_mode)
    {
        // Always explicitly enable BACKUP_SRAM clock & backup domain write access
        daisy::System::InitBackupSram();

        // Enable MemManage, BusFault, and UsageFault handlers so faults do not escalate blindly
        SCB->SHCSR |= SCB_SHCSR_MEMFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk
                      | SCB_SHCSR_USGFAULTENA_Msk;
        __DSB();
        __ISB();

        in_applet_depth = 0u;
        if(out_safe_mode)
            *out_safe_mode = false;

        volatile CrashRecord& rec = GetCrashRecord();
        if(rec.magic == CrashRecord::kMagic
           && (rec.state == CrashRecord::STATE_CRASHED
               || rec.state == CrashRecord::STATE_HOST_CRASH
               || rec.state == CrashRecord::STATE_LOADING))
        {
            if(out_crashed_name && out_len > 0)
            {
                size_t i = 0;
                while(i + 1 < out_len && i < sizeof(rec.applet_name)
                      && rec.applet_name[i] != '\0')
                {
                    out_crashed_name[i] = rec.applet_name[i];
                    i++;
                }
                out_crashed_name[i] = '\0';
            }

            if(out_safe_mode && rec.crash_count >= 2u)
            {
                *out_safe_mode = true;
            }

            // Preserve crash_count across the recovery boot until NotifyHealthyUptime() clears it
            rec.state = CrashRecord::STATE_IDLE;
            __DSB();
            return true;
        }

        ClearAll();
        return false;
    }

    static void BeginLoad(const char* name)
    {
        volatile CrashRecord& rec = GetCrashRecord();
        rec.magic                 = CrashRecord::kMagic;
        rec.state                 = CrashRecord::STATE_LOADING;
        rec.fault_cfsr            = 0u;
        rec.fault_hfsr            = 0u;
        rec.fault_mmfar           = 0u;
        rec.fault_bfar            = 0u;
        rec.fault_pc              = 0u;
        rec.fault_lr              = 0u;
        const char* src           = name ? name : "unknown";
        size_t      i             = 0;
        while(i + 1 < sizeof(rec.applet_name) && src[i] != '\0')
        {
            rec.applet_name[i] = src[i];
            i++;
        }
        rec.applet_name[i] = '\0';
        __DSB();
    }

    static void MarkRunning()
    {
        volatile CrashRecord& rec = GetCrashRecord();
        rec.magic                 = CrashRecord::kMagic;
        rec.state                 = CrashRecord::STATE_RUNNING;
        __DSB();
    }

    static void Clear()
    {
        volatile CrashRecord& rec = GetCrashRecord();
        rec.magic                 = CrashRecord::kMagic;
        rec.state                 = CrashRecord::STATE_IDLE;
        rec.applet_name[0]        = '\0';
        __DSB();
    }

    /** Called after ~5 seconds of clean audio uptime to reset boot-loop counter. */
    static void NotifyHealthyUptime()
    {
        volatile CrashRecord& rec = GetCrashRecord();
        if(rec.magic == CrashRecord::kMagic && rec.crash_count != 0u)
        {
            rec.crash_count = 0u;
            __DSB();
        }
    }

    static void ClearAll()
    {
        volatile CrashRecord& rec = GetCrashRecord();
        rec.magic                 = CrashRecord::kMagic;
        rec.state                 = CrashRecord::STATE_IDLE;
        rec.crash_count           = 0u;
        rec.fault_cfsr            = 0u;
        rec.fault_hfsr            = 0u;
        rec.fault_mmfar           = 0u;
        rec.fault_bfar            = 0u;
        rec.fault_pc              = 0u;
        rec.fault_lr              = 0u;
        rec.applet_name[0]        = '\0';
        __DSB();
    }
};

} // namespace olearia
