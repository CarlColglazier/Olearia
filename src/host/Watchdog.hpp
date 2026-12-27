#pragma once

#include <cstdint>
#include "stm32h7xx.h"

namespace olearia
{

/**
 * @brief STM32H750 Independent Watchdog (IWDG1) guard.
 *
 * Runs off the ~32 kHz LSI oscillator independently of CPU clocks and interrupts.
 * If a DTCM stack overflow hits MPU Region 7 (NO_ACCESS) and escalates into a
 * hard lockup, or if an applet hangs the audio/main loop, IWDG1 forces a clean
 * hardware reset within ~2 seconds.
 */
class Watchdog
{
  public:
    static constexpr uint32_t kKeyReload = 0xAAAAu;
    static constexpr uint32_t kKeyEnable = 0xCCCCu;
    static constexpr uint32_t kKeyUnlock = 0x5555u;

    /** Check whether the previous reset was caused by IWDG1 (and clear reset flags). */
    static bool WasWatchdogReset()
    {
#if defined(RCC_RSR_IWDG1RSTF)
        const bool wdg = (RCC->RSR & RCC_RSR_IWDG1RSTF) != 0u;
        RCC->RSR |= RCC_RSR_RMVF;
        return wdg;
#else
        return false;
#endif
    }

    /** Start IWDG1 with ~2 s timeout (LSI ~32 kHz / 64 = 500 Hz, RLR = 1000). */
    static void Start(uint32_t reload_ticks = 1000u)
    {
#if defined(DBGMCU_APB4FZ1_DBG_IWDG1)
        // Freeze watchdog while halted under SWD/JTAG debugger
        DBGMCU->APB4FZ1 |= DBGMCU_APB4FZ1_DBG_IWDG1;
#endif
        if(reload_ticks > 0x0FFFu)
            reload_ticks = 0x0FFFu;

        IWDG1->KR = kKeyEnable;
        IWDG1->KR = kKeyUnlock;
        IWDG1->PR = 4u; // /64 prescaler -> ~2 ms per tick
        IWDG1->RLR = reload_ticks;

        // Bounded wait for SR update completion so boot can never hang
        for(uint32_t spin = 0; spin < 200000u; spin++)
        {
            if(IWDG1->SR == 0u)
                break;
        }
        IWDG1->KR = kKeyReload;
    }

    /** Pet the watchdog (safe from main loop). */
    static inline void Pet()
    {
        IWDG1->KR = kKeyReload;
    }
};

} // namespace olearia
