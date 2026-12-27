#include "host/CrashGuard.hpp"

namespace olearia
{
volatile uint32_t CrashGuard::in_applet_depth = 0u;
}

extern "C" {

extern void __real_HardFault_Handler(void);

static void HandleFatalFaultWithFrame(uint32_t* stacked_frame)
{
    volatile olearia::CrashRecord& rec = olearia::GetCrashRecord();
    if(rec.magic == olearia::CrashRecord::kMagic)
    {
        const bool in_applet
            = (olearia::CrashGuard::in_applet_depth > 0u)
              || (rec.state == olearia::CrashRecord::STATE_LOADING);

        rec.state       = in_applet ? olearia::CrashRecord::STATE_CRASHED
                                    : olearia::CrashRecord::STATE_HOST_CRASH;
        rec.crash_count = rec.crash_count + 1u;
        rec.fault_cfsr  = SCB->CFSR;
        rec.fault_hfsr  = SCB->HFSR;
        rec.fault_mmfar = SCB->MMFAR;
        rec.fault_bfar  = SCB->BFAR;
        const uintptr_t sp = reinterpret_cast<uintptr_t>(stacked_frame);
        if(stacked_frame && (sp & 3u) == 0u && sp >= 0x20000000u && sp <= (0x20020000u - 32u))
        {
            // Cortex-M exception frame: [0]=R0 [1]=R1 [2]=R2 [3]=R3 [4]=R12 [5]=LR [6]=PC [7]=xPSR
            rec.fault_lr = stacked_frame[5];
            rec.fault_pc = stacked_frame[6];
        }

        // Skip Daisy Bootloader 2-second grace timeout for instant (~100 ms) recovery
        daisy::boot_info.status = daisy::System::BootInfo::Type::SKIP_TIMEOUT;
        __DSB();
        NVIC_SystemReset();
    }
    __real_HardFault_Handler();
}

static __attribute__((naked)) void FaultTrampoline(void)
{
    __asm volatile(
        "tst lr, #4                         \n"
        "ite eq                             \n"
        "mrseq r0, msp                      \n"
        "mrsne r0, psp                      \n"
        "b %0                               \n"
        :
        : "i"(HandleFatalFaultWithFrame)
        : "r0");
}

void __attribute__((naked)) __wrap_HardFault_Handler(void)
{
    __asm volatile("b %0\n" : : "i"(FaultTrampoline));
}

void __attribute__((naked)) MemManage_Handler(void)
{
    __asm volatile("b %0\n" : : "i"(FaultTrampoline));
}

void __attribute__((naked)) BusFault_Handler(void)
{
    __asm volatile("b %0\n" : : "i"(FaultTrampoline));
}

void __attribute__((naked)) UsageFault_Handler(void)
{
    __asm volatile("b %0\n" : : "i"(FaultTrampoline));
}

} // extern "C"
