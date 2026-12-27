#pragma once

#include <cstdint>
#include "stm32h7xx.h"
#include "stm32h7xx_hal_cortex.h"
#include "util/scopedirqblocker.h"

extern "C" {
extern uint8_t _dtcm_stack_guard[];
}

namespace olearia
{

/**
 * @brief Cortex-M7 hardware MPU isolation on top of libDaisy's Regions 0..2.
 *
 * libDaisy System::ConfigureMpu() configures:
 *   Region 0: 0x30000000,  32 KB, Non-Cacheable (Host DMA)
 *   Region 1: 0xC0000000,  64 MB, Cacheable WB  (SDRAM)
 *   Region 2: 0x38800000,   4 KB, Non-Cacheable (BACKUP_SRAM)
 *
 * Olearia adds Regions 3..7 (higher region number wins on overlap):
 *   Region 3: 0x24040000, 256 KB w/ SRD=0x80 (exact 224 KB Applet Code, excludes 32 KB Bootloader)
 *             Toggled RW during load -> RO + Executable while running.
 *   Region 4: 0x30000000, 512 KB, Cacheable WB, Full Access, XN (all RAM_D2 / APPLET_DATA XN)
 *   Region 5: 0x30000000,  32 KB, Non-Cacheable, Full Access, XN (preserves Host DMA non-cacheability)
 *   Region 6: 0xC0000000,  32 MB w/ SRD=0xC0 (exact 24 MiB Living Tape 0xC0000000..0xC17FFFFF), XN
 *             Toggled RO while applet runs -> RW only during Host Living Tape writes.
 *   Region 7: _dtcm_stack_guard, 32 B, NO_ACCESS, XN (catches DTCM stack overflow immediately).
 */
namespace detail
{
constexpr uint32_t MakeMpuRasr(uint8_t xn,
                               uint8_t ap,
                               uint8_t tex,
                               uint8_t s,
                               uint8_t c,
                               uint8_t b,
                               uint8_t srd,
                               uint8_t size)
{
    return (static_cast<uint32_t>(xn) << MPU_RASR_XN_Pos)
           | (static_cast<uint32_t>(ap) << MPU_RASR_AP_Pos)
           | (static_cast<uint32_t>(tex) << MPU_RASR_TEX_Pos)
           | (static_cast<uint32_t>(s) << MPU_RASR_S_Pos)
           | (static_cast<uint32_t>(c) << MPU_RASR_C_Pos)
           | (static_cast<uint32_t>(b) << MPU_RASR_B_Pos)
           | (static_cast<uint32_t>(srd) << MPU_RASR_SRD_Pos)
           | (static_cast<uint32_t>(size) << MPU_RASR_SIZE_Pos)
           | (1u << MPU_RASR_ENABLE_Pos);
}
} // namespace detail

class MpuGuard
{
  public:
    static constexpr uint32_t kRegionAppletCode = MPU_REGION_NUMBER3;
    static constexpr uint32_t kRegionRamD2All   = MPU_REGION_NUMBER4;
    static constexpr uint32_t kRegionRamD2Dma   = MPU_REGION_NUMBER5;
    static constexpr uint32_t kRegionLivingTape = MPU_REGION_NUMBER6;
    static constexpr uint32_t kRegionStackGuard = MPU_REGION_NUMBER7;

    static constexpr uint32_t kAppletCodeRasrRw = detail::MakeMpuRasr(MPU_INSTRUCTION_ACCESS_ENABLE,
                                                                      MPU_REGION_FULL_ACCESS,
                                                                      MPU_TEX_LEVEL0,
                                                                      MPU_ACCESS_NOT_SHAREABLE,
                                                                      MPU_ACCESS_CACHEABLE,
                                                                      MPU_ACCESS_BUFFERABLE,
                                                                      0x80u, /* disable top 32 KB bootloader */
                                                                      MPU_REGION_SIZE_256KB);

    static constexpr uint32_t kAppletCodeRasrRo = detail::MakeMpuRasr(MPU_INSTRUCTION_ACCESS_ENABLE,
                                                                      MPU_REGION_PRIV_RO,
                                                                      MPU_TEX_LEVEL0,
                                                                      MPU_ACCESS_NOT_SHAREABLE,
                                                                      MPU_ACCESS_CACHEABLE,
                                                                      MPU_ACCESS_BUFFERABLE,
                                                                      0x80u,
                                                                      MPU_REGION_SIZE_256KB);

    static constexpr uint32_t kLivingTapeRasrRw = detail::MakeMpuRasr(MPU_INSTRUCTION_ACCESS_DISABLE,
                                                                      MPU_REGION_FULL_ACCESS,
                                                                      MPU_TEX_LEVEL0,
                                                                      MPU_ACCESS_NOT_SHAREABLE,
                                                                      MPU_ACCESS_CACHEABLE,
                                                                      MPU_ACCESS_BUFFERABLE,
                                                                      0xC0u, /* disable top 8 MB -> 24 MiB */
                                                                      MPU_REGION_SIZE_32MB);

    static constexpr uint32_t kLivingTapeRasrRo = detail::MakeMpuRasr(MPU_INSTRUCTION_ACCESS_DISABLE,
                                                                      MPU_REGION_PRIV_RO,
                                                                      MPU_TEX_LEVEL0,
                                                                      MPU_ACCESS_NOT_SHAREABLE,
                                                                      MPU_ACCESS_CACHEABLE,
                                                                      MPU_ACCESS_BUFFERABLE,
                                                                      0xC0u,
                                                                      MPU_REGION_SIZE_32MB);

    static void Init()
    {
        daisy::ScopedIrqBlocker lock;
        __DSB();
        HAL_MPU_Disable();

        // Region 3: Applet code (0x24040000..0x24077FFF), initially RO until loader unlocks
        MPU->RNR  = kRegionAppletCode;
        MPU->RBAR = 0x24040000u;
        MPU->RASR = kAppletCodeRasrRo;

        // Region 4: RAM_D2 full range (512 KB covering 288 KB RAM_D2) as Cacheable WB + XN
        MPU->RNR  = kRegionRamD2All;
        MPU->RBAR = 0x30000000u;
        MPU->RASR = detail::MakeMpuRasr(MPU_INSTRUCTION_ACCESS_DISABLE,
                                        MPU_REGION_FULL_ACCESS,
                                        MPU_TEX_LEVEL0,
                                        MPU_ACCESS_NOT_SHAREABLE,
                                        MPU_ACCESS_CACHEABLE,
                                        MPU_ACCESS_BUFFERABLE,
                                        0x00u,
                                        MPU_REGION_SIZE_512KB);

        // Region 5: Host DMA buffers (0x30000000..0x30007FFF, 32 KB) Non-Cacheable + XN
        MPU->RNR  = kRegionRamD2Dma;
        MPU->RBAR = 0x30000000u;
        MPU->RASR = detail::MakeMpuRasr(MPU_INSTRUCTION_ACCESS_DISABLE,
                                        MPU_REGION_FULL_ACCESS,
                                        MPU_TEX_LEVEL1,
                                        MPU_ACCESS_SHAREABLE,
                                        MPU_ACCESS_NOT_CACHEABLE,
                                        MPU_ACCESS_NOT_BUFFERABLE,
                                        0x00u,
                                        MPU_REGION_SIZE_32KB);

        // Region 6: Living Tape (0xC0000000..0xC17FFFFF, 24 MiB) initially RO + XN
        MPU->RNR  = kRegionLivingTape;
        MPU->RBAR = 0xC0000000u;
        MPU->RASR = kLivingTapeRasrRo;

        // Region 7: DTCM Stack Guard (32 B NO_ACCESS right above Host DTCM .bss)
        const uint32_t guard_addr = reinterpret_cast<uintptr_t>(_dtcm_stack_guard) & ~31u;
        MPU->RNR                  = kRegionStackGuard;
        MPU->RBAR                 = guard_addr;
        MPU->RASR                 = detail::MakeMpuRasr(MPU_INSTRUCTION_ACCESS_DISABLE,
                                        MPU_REGION_NO_ACCESS,
                                        MPU_TEX_LEVEL0,
                                        MPU_ACCESS_NOT_SHAREABLE,
                                        MPU_ACCESS_NOT_CACHEABLE,
                                        MPU_ACCESS_NOT_BUFFERABLE,
                                        0x00u,
                                        MPU_REGION_SIZE_32B);

        HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);
        __DSB();
        __ISB();
    }

    /** Toggle 0x24040000..0x24077FFF writable (main loop only, IRQ-safe). */
    static void SetAppletCodeWritable(bool writable)
    {
        daisy::ScopedIrqBlocker lock;
        MPU->RNR  = kRegionAppletCode;
        MPU->RASR = writable ? kAppletCodeRasrRw : kAppletCodeRasrRo;
        __DSB();
        __ISB();
    }

    /**
     * @brief Toggle 0xC0000000..0xC17FFFFF writable (~20 ns).
     *        Safe inside Audio ISR (not preempted by main loop).
     */
    static inline void SetLivingTapeWritableIsr(bool writable)
    {
        MPU->RNR  = kRegionLivingTape;
        MPU->RASR = writable ? kLivingTapeRasrRw : kLivingTapeRasrRo;
        __DSB();
        __ISB();
    }

    /** IRQ-safe version for main-loop init/clear of Living Tape. */
    static void SetLivingTapeWritable(bool writable)
    {
        daisy::ScopedIrqBlocker lock;
        SetLivingTapeWritableIsr(writable);
    }
};

} // namespace olearia
