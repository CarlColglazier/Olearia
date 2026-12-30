#include <cmath>
#include <cstdint>
#include <cstring>

#include "daisy_patch.h"
#include "stm32h7xx.h"
#include "util/CpuLoadMeter.h"
#include "util/scopedirqblocker.h"

#include "olearia_sdk.h"
#include "olearia_applet.hpp"
#include "UIHardware.h"
#include "host/AppletLoader.hpp"
#include "host/BuiltinReverb.hpp"
#include "host/CascadeSense.hpp"
#include "host/CrashGuard.hpp"
#include "host/HostSidecars.hpp"
#include "host/LivingTape.hpp"
#include "host/MpuGuard.hpp"
#include "host/OleariaUi.hpp"
#include "host/QspiSettings.hpp"
#include "host/SceneDeck.hpp"
#include "host/SdramArena.hpp"
#include "host/UsbService.hpp"
#include "host/Watchdog.hpp"
#include "host/WavBounce.hpp"

// NOTE: Kept in AXI SRAM (I-Cache enabled) — placing AudioCallback in ITCMRAM
// caused UsageFault INVSTATE (PC=0x00000000) via cross-region ld veneer at GetTick.
#define OLEARIA_ITCM_TEXT

using namespace daisy;

namespace
{

constexpr size_t   kAudioBlockSize   = 16;
constexpr uint32_t kOledUpdateRateMs = 50; // 20 Hz
constexpr uint32_t kFadeBlocks       = 45; // ~15 ms @ 3 kHz block rate
constexpr uint32_t kHealthyUptimeMs  = 5000;

enum class AudioRunState : uint8_t
{
    PAUSED = 0,
    FADING_IN,
    RUNNING,
    FADING_OUT,
};

DaisyPatch         patch;
MirroredOledCanvas oledCanvas(patch.display);
UI                 ui;
UiEventQueue       eventQueue;
CpuLoadMeter       cpuLoad;

// Complete 64 MiB SDRAM map starting at 0xC0000000:
//   [0xC0000000..0xC17FFFFF] 24 MiB Living Tape (MPU RO during applet)
//   [0xC1800000..0xC1FFFFFF]  8 MiB Host Hot Bank (.olr cache)
//   [0xC2000000..0xC3FFFFFF] 32 MiB Per-Applet Scratch Arena
struct alignas(32) SdramPartition
{
    alignas(32) uint8_t living_tape_raw[olearia::SdramMap::kLivingTapeBytes];
    alignas(32) uint8_t hot_bank[olearia::SdramMap::kHotBankBytes];
    alignas(32) uint8_t scratch_arena[olearia::SdramMap::kScratchArenaBytes];
};
static_assert(sizeof(SdramPartition) == olearia::SdramMap::kTotalBytes,
              "SdramPartition must occupy exact 64 MiB");

SdramPartition DSY_SDRAM_BSS g_sdram;

olearia::LivingTape     livingTape;
olearia::CascadeSense   cascadeSense;
olearia::SceneDeck      sceneDeck;
olearia::HostSidecars   hostSidecars;
olearia::SdramArena     sdramArena(g_sdram.scratch_arena, sizeof(g_sdram.scratch_arena));
olearia::AppletLoader   appletLoader;
olearia::RuntimeUiState   uiState;
olearia::SceneSidecarPage sceneSidecarPage(uiState);
olearia::CalKnobsPage     calKnobsPage(uiState);
olearia::SettingsPage     settingsPage(uiState, calKnobsPage);
olearia::BrowserPage      browserPage(uiState, sceneSidecarPage, settingsPage);
olearia::HudPage          hudPage(uiState, browserPage);

constexpr size_t kUsbUploadStagingBytes = 512u * 1024u;
constexpr size_t kUsbRxRingBytes        = 4096u;
uint8_t          g_usb_rx_ring[kUsbRxRingBytes];
volatile size_t  g_usb_rx_head = 0u;
volatile size_t  g_usb_rx_tail = 0u;
uint8_t* const   g_usb_upload_buf
    = g_sdram.hot_bank + (olearia::SdramMap::kHotBankBytes - kUsbUploadStagingBytes);

// Lock-free SPSC ring buffer for TRS UART MIDI -> AudioCallback (power-of-2 size)
constexpr size_t kMidiRingSize    = 64u;
constexpr size_t kMaxMidiPerBlock = 16u;
OleariaMidiEvent g_midi_ring[kMidiRingSize];
volatile size_t  g_midi_head = 0u;
volatile size_t  g_midi_tail = 0u;
uint32_t          g_last_midi_clk_ms = 0u;
float             g_midi_clk_dt_ema  = 0.0f;
volatile uint32_t g_midi_rx_count    = 0u;
volatile uint8_t  g_last_midi[3]     = {0u, 0u, 0u};

struct MidiTapEntry
{
    uint32_t ms;
    uint8_t  status;
    uint8_t  d1;
    uint8_t  d2;
    uint8_t  _pad;
};
constexpr size_t kMidiTapSize = 64u;
MidiTapEntry     g_midi_tap[kMidiTapSize];
volatile size_t  g_midi_tap_head = 0u;
volatile size_t  g_midi_tap_tail = 0u;

bool PackMidiEvent(const MidiEvent& ev, OleariaMidiEvent& out)
{
    const uint8_t ch = static_cast<uint8_t>(ev.channel & 0x0F);
    out._pad         = 0u;
    switch(ev.type)
    {
        case NoteOff:
            out.status = static_cast<uint8_t>(0x80u | ch);
            out.data1  = ev.data[0];
            out.data2  = ev.data[1];
            return true;
        case NoteOn:
            out.status = static_cast<uint8_t>(0x90u | ch);
            out.data1  = ev.data[0];
            out.data2  = ev.data[1];
            return true;
        case PolyphonicKeyPressure:
            out.status = static_cast<uint8_t>(0xA0u | ch);
            out.data1  = ev.data[0];
            out.data2  = ev.data[1];
            return true;
        case ControlChange:
        case ChannelMode:
            out.status = static_cast<uint8_t>(0xB0u | ch);
            out.data1  = ev.data[0];
            out.data2  = ev.data[1];
            return true;
        case ProgramChange:
            out.status = static_cast<uint8_t>(0xC0u | ch);
            out.data1  = ev.data[0];
            out.data2  = 0u;
            return true;
        case ChannelPressure:
            out.status = static_cast<uint8_t>(0xD0u | ch);
            out.data1  = ev.data[0];
            out.data2  = 0u;
            return true;
        case PitchBend:
            out.status = static_cast<uint8_t>(0xE0u | ch);
            out.data1  = ev.data[0];
            out.data2  = ev.data[1];
            return true;
        case SystemRealTime:
            out.status = static_cast<uint8_t>(0xF8u | (ev.srt_type & 0x07u));
            out.data1  = 0u;
            out.data2  = 0u;
            return true;
        default:
            return false;
    }
}

void EnqueueRawMidi(uint8_t status, uint8_t d1, uint8_t d2)
{
    const uint32_t now_ms = System::GetNow();
    g_midi_rx_count       = g_midi_rx_count + 1u;
    if((status != 0xF8u && status != 0xFEu) || g_last_midi[0] == 0u)
    {
        g_last_midi[0] = status;
        g_last_midi[1] = d1;
        g_last_midi[2] = d2;
    }

    {
        const size_t th    = g_midi_tap_head;
        const size_t tnext = (th + 1u) & (kMidiTapSize - 1u);
        if(tnext != g_midi_tap_tail)
        {
            g_midi_tap[th] = {now_ms, status, d1, d2, 0u};
            __DMB();
            g_midi_tap_head = tnext;
        }
    }

    if(status >= 0xF8u)
    {
        if(status == 0xFAu) // Start
        {
            hostSidecars.TriggerReset();
            hostSidecars.SetRunning(true);
            g_last_midi_clk_ms = 0u;
        }
        else if(status == 0xFBu) // Continue
        {
            hostSidecars.SetRunning(true);
        }
        else if(status == 0xFCu) // Stop
        {
            hostSidecars.SetRunning(false);
            g_last_midi_clk_ms = 0u;
        }
        else if(status == 0xF8u) // TimingClock
        {
            const uint32_t now = System::GetNow();
            if(g_last_midi_clk_ms != 0u)
            {
                const uint32_t dt = now - g_last_midi_clk_ms;
                if(dt >= 8u && dt <= 130u)
                {
                    const float fdt = static_cast<float>(dt);
                    g_midi_clk_dt_ema
                        = (g_midi_clk_dt_ema <= 0.0f) ? fdt
                                                      : (g_midi_clk_dt_ema * 0.85f + fdt * 0.15f);
                    hostSidecars.SetBpm(60000.0f / (24.0f * g_midi_clk_dt_ema));
                }
            }
            g_last_midi_clk_ms = now;
        }
    }

    const size_t h    = g_midi_head;
    const size_t next = (h + 1u) & (kMidiRingSize - 1u);
    if(next == g_midi_tail)
        return;
    g_midi_ring[h] = {status, d1, d2, 0u};
    __DMB();
    g_midi_head = next;
}

void UsbMidiInjectCallback(uint8_t status, uint8_t d1, uint8_t d2, void*)
{
    EnqueueRawMidi(status, d1, d2);
}

void DrainMidiUart()
{
    patch.midi.Listen();
    while(patch.midi.HasEvents())
    {
        const MidiEvent  ev = patch.midi.PopEvent();
        OleariaMidiEvent packed{};
        if(PackMidiEvent(ev, packed))
            EnqueueRawMidi(packed.status, packed.data1, packed.data2);
    }
}

void UsbRxCallback(uint8_t* buff, uint32_t* len)
{
    if(!buff || !len)
        return;
    const uint32_t n = *len;
    size_t         h = g_usb_rx_head;
    const size_t   t = g_usb_rx_tail;
    for(uint32_t i = 0; i < n; i++)
    {
        const size_t next = (h + 1u) & (kUsbRxRingBytes - 1u);
        if(next == t)
            break; // drop on overflow rather than stalling USB IRQ
        g_usb_rx_ring[h] = buff[i];
        h                = next;
    }
    g_usb_rx_head = h;
}

void UsbTxCallback(const uint8_t* data, size_t len, void*)
{
    if(!data || len == 0u)
        return;
    for(int attempt = 0; attempt < 20; attempt++)
    {
        if(patch.seed.usb_handle.TransmitInternal(const_cast<uint8_t*>(data), len)
           == UsbHandle::Result::OK)
        {
            return;
        }
        System::Delay(1);
    }
}

olearia::UsbService usbService(g_usb_upload_buf, kUsbUploadStagingBytes, &UsbTxCallback);

// Audio-thread synchronization & fade state
volatile AudioRunState              audioState   = AudioRunState::PAUSED;
volatile const OleariaAppletHeader* activeApplet = nullptr;
volatile uint32_t                   fadeCounter  = 0;

// Per-channel CTRL conditioning (single-stage, no double-smoothing!)
float ctrlSmoothed[OLEARIA_NUM_CTRLS]    = {0.5f, 0.5f, 0.5f, 0.5f};
float lastRawAdc[OLEARIA_NUM_CTRLS]      = {0.5f, 0.5f, 0.5f, 0.5f};
bool  ctrlLatched[OLEARIA_NUM_CTRLS]     = {false, false, false, false};
float ctrlLatchVal[OLEARIA_NUM_CTRLS]    = {0.5f, 0.5f, 0.5f, 0.5f};
float ctrlLatchOrigin[OLEARIA_NUM_CTRLS] = {0.5f, 0.5f, 0.5f, 0.5f};
volatile bool pendingSceneAdvance        = false;

// USB virtual CTRL 1..4 & GATE IN 1..2 bench overrides (auto-release on >4% physical knob move)
volatile uint8_t usbCtrlOverrideMask              = 0u;
volatile float   usbCtrlVal[OLEARIA_NUM_CTRLS]    = {0.5f, 0.5f, 0.5f, 0.5f};
float            usbCtrlOrigin[OLEARIA_NUM_CTRLS] = {0.5f, 0.5f, 0.5f, 0.5f};
volatile uint8_t usbGateOverrideMask              = 0u;
volatile uint8_t usbGateStateMask                 = 0u;
volatile uint8_t usbGatePulseMask                 = 0u;
bool             prevEffGate[OLEARIA_NUM_GATES_IN] = {false, false};

// Host signal telemetry (in_env + outPeak + in_trig with hysteresis & 10 ms holdoff)
float    inEnv[OLEARIA_NUM_AUDIO_CH]         = {0.0f, 0.0f, 0.0f, 0.0f};
float    outPeak[OLEARIA_NUM_AUDIO_CH]       = {0.0f, 0.0f, 0.0f, 0.0f};
uint16_t inTrigHoldoff[OLEARIA_NUM_AUDIO_CH] = {0, 0, 0, 0};
bool     inTrigArmed[OLEARIA_NUM_AUDIO_CH]   = {true, true, true, true};

// Host output DC blocker state (~5 Hz @ 48 kHz: R = 0.999345)
float dcPrevIn[OLEARIA_NUM_AUDIO_CH]  = {0.0f, 0.0f, 0.0f, 0.0f};
float dcPrevOut[OLEARIA_NUM_AUDIO_CH] = {0.0f, 0.0f, 0.0f, 0.0f};
volatile bool hostGuardrailsEnabled   = true;

// Cross-applet seqlock blackboard
OleariaBlackboard g_blackboard = {0u, 1u, 261.6256f, 120.0f, 0u, 0u, {0, 0, 0}};

// Calibrated 1V/oct parameters (loaded from QSPI settings)
float                       voctScale[OLEARIA_NUM_CTRLS]  = {5.0f, 5.0f, 5.0f, 5.0f};
float                       voctOffset[OLEARIA_NUM_CTRLS] = {0.0f, 0.0f, 0.0f, 0.0f};
// Calibrated knob/CV endpoints (loaded from QSPI settings)
float                       ctrlMin[OLEARIA_NUM_CTRLS]    = {0.0f, 0.0f, 0.0f, 0.0f};
float                       ctrlMax[OLEARIA_NUM_CTRLS]    = {1.0f, 1.0f, 1.0f, 1.0f};
olearia::QspiSettingsStore* g_settings_ptr                = nullptr;
volatile bool               usbDacOverride                = false;
volatile uint16_t           usbDacCode[2]                 = {0u, 0u};

// USB virtual input audio stimulus for closed-loop silicon DSP benchmarking
volatile uint8_t usbStimMode           = olearia::UsbProto::STIM_OFF;
volatile uint8_t usbStimChMask         = 0x03u;
volatile float   usbStimFreqHz         = 440.0f;
volatile float   usbStimAmp            = 0.4f;
volatile bool    usbStimImpulsePending = false;
float            usbStimPhase          = 0.0f;
uint32_t         usbStimSampleCnt      = 0u;
uint32_t         usbStimRng            = 0x12345678u;
float            usbStimBuf[OLEARIA_NUM_AUDIO_CH][OLEARIA_MAX_BLOCK_SIZE];

// Host-managed OLED screensaver
volatile uint32_t screenSaverTimeOutMs = 30000;
volatile uint32_t lastUiActivityMs     = 0;
volatile bool     screenSaverActive    = false;
bool              swallowNextRelease   = false;
bool              encoderHeld          = false;
bool              encoderLongSent      = false;
uint32_t          encoderPressStartMs  = 0;
bool              safePassthroughMode  = false;

// ---- OleariaHostApi C callbacks ----

void* HostSdramAlloc(size_t bytes, size_t align)
{
    return sdramArena.Alloc(bytes, align);
}

void HostOledClear(void)
{
    oledCanvas.Fill(false);
}

void HostOledPixel(int x, int y, bool on)
{
    if(x < 0 || x >= OLEARIA_OLED_WIDTH || y < 0 || y >= OLEARIA_OLED_HEIGHT)
        return;
    oledCanvas.DrawPixel(static_cast<uint_fast8_t>(x),
                         static_cast<uint_fast8_t>(y),
                         on);
}

void HostOledLine(int x1, int y1, int x2, int y2, bool on)
{
    auto clamp_x = [](int v) -> uint_fast8_t {
        if(v < 0)
            return 0;
        if(v >= OLEARIA_OLED_WIDTH)
            return OLEARIA_OLED_WIDTH - 1;
        return static_cast<uint_fast8_t>(v);
    };
    auto clamp_y = [](int v) -> uint_fast8_t {
        if(v < 0)
            return 0;
        if(v >= OLEARIA_OLED_HEIGHT)
            return OLEARIA_OLED_HEIGHT - 1;
        return static_cast<uint_fast8_t>(v);
    };
    oledCanvas.DrawLine(clamp_x(x1), clamp_y(y1), clamp_x(x2), clamp_y(y2), on);
}

void HostOledRect(int x, int y, int w, int h, bool on, bool fill)
{
    if(w <= 0 || h <= 0)
        return;
    int x2 = x + w - 1;
    int y2 = y + h - 1;
    if(x < 0)
        x = 0;
    if(y < 0)
        y = 0;
    if(x2 >= OLEARIA_OLED_WIDTH)
        x2 = OLEARIA_OLED_WIDTH - 1;
    if(y2 >= OLEARIA_OLED_HEIGHT)
        y2 = OLEARIA_OLED_HEIGHT - 1;
    if(x > x2 || y > y2)
        return;
    oledCanvas.DrawRect(static_cast<uint_fast8_t>(x),
                        static_cast<uint_fast8_t>(y),
                        static_cast<uint_fast8_t>(x2),
                        static_cast<uint_fast8_t>(y2),
                        on,
                        fill);
}

void HostOledText(int x, int y, const char* str, int font_size, bool on)
{
    if(!str || x < 0 || y < 0 || x >= OLEARIA_OLED_WIDTH || y >= OLEARIA_OLED_HEIGHT)
        return;
    const FontDef* font = &Font_6x8;
    if(font_size == OLEARIA_FONT_MEDIUM)
        font = &Font_7x10;
    else if(font_size == OLEARIA_FONT_LARGE)
        font = &Font_11x18;
    oledCanvas.SetCursor(static_cast<uint16_t>(x), static_cast<uint16_t>(y));
    oledCanvas.WriteString(str, *font, on);
}

float HostGetCpuLoad(void)
{
    return cpuLoad.GetAvgCpuLoad();
}

uint32_t HostGetTimeMs(void)
{
    return System::GetNow();
}

bool HostGetLivingTape(OleariaLivingTapeInfo* out_info)
{
    return livingTape.GetInfo(out_info);
}

size_t HostLoadFile(const char* path, void* dst, size_t max_bytes)
{
    return appletLoader.LoadFileMainLoop(path, dst, max_bytes);
}

float HostVoctToHz(float norm01)
{
    // Default C1 (32.7032 Hz) at 0V, 5V span -> C6 (1046.50 Hz).
    // Per-channel voctScale[i]/voctOffset[i] is applied in AudioCallback on OLEARIA_CTRL_1VOCT channels.
    return 32.70319566f * powf(2.0f, norm01 * 5.0f);
}

bool HostReadBlackboard(OleariaBlackboard* out_bb)
{
    if(!out_bb)
        return false;
    for(int attempt = 0; attempt < 4; attempt++)
    {
        const uint32_t s1 = g_blackboard.seq;
        __DMB();
        if(s1 & 1u)
            continue;
        OleariaBlackboard tmp = g_blackboard;
        __DMB();
        if(g_blackboard.seq == s1)
        {
            *out_bb = tmp;
            return tmp.valid != 0u;
        }
    }
    return false;
}

void HostWriteBlackboard(const OleariaBlackboard* bb)
{
    if(!bb)
        return;
    ScopedIrqBlocker lock;
    g_blackboard.seq = (g_blackboard.seq + 1u) | 1u;
    __DMB();
    g_blackboard.schema_version = bb->schema_version;
    g_blackboard.root_hz        = bb->root_hz;
    g_blackboard.bpm            = bb->bpm;
    g_blackboard.scale_hash     = bb->scale_hash;
    g_blackboard.valid          = bb->valid;
    __DMB();
    g_blackboard.seq = g_blackboard.seq + 1u;
}

OleariaHostApi hostApi;

void InitHostApi(float sample_rate)
{
    std::memset(&hostApi, 0, sizeof(hostApi));
    hostApi.abi_version      = OLEARIA_ABI_VERSION;
    hostApi.sample_rate      = sample_rate;
    hostApi.max_block_size   = OLEARIA_MAX_BLOCK_SIZE;
    hostApi.sdram_alloc      = &HostSdramAlloc;
    hostApi.oled_clear       = &HostOledClear;
    hostApi.oled_pixel       = &HostOledPixel;
    hostApi.oled_line        = &HostOledLine;
    hostApi.oled_rect        = &HostOledRect;
    hostApi.oled_text        = &HostOledText;
    hostApi.get_cpu_load     = &HostGetCpuLoad;
    hostApi.get_time_ms      = &HostGetTimeMs;
    hostApi.get_living_tape  = &HostGetLivingTape;
    hostApi.load_file        = &HostLoadFile;
    hostApi.voct_to_hz       = &HostVoctToHz;
    hostApi.read_blackboard  = &HostReadBlackboard;
    hostApi.write_blackboard = &HostWriteBlackboard;
}

void ConfigureIrqPriorities()
{
    // Audio SAI1/SAI2 DMA streams: highest real-time priority (1, 0)
    HAL_NVIC_SetPriority(DMA1_Stream0_IRQn, 1, 0);
    HAL_NVIC_SetPriority(DMA1_Stream1_IRQn, 1, 0);
    HAL_NVIC_SetPriority(DMA1_Stream3_IRQn, 1, 0);
    HAL_NVIC_SetPriority(DMA1_Stream4_IRQn, 1, 0);

    // ADC1 DMA: (2, 0)
    HAL_NVIC_SetPriority(DMA1_Stream2_IRQn, 2, 0);

    // UART MIDI DMA / IRQ: (3, 0)
    HAL_NVIC_SetPriority(DMA1_Stream5_IRQn, 3, 0);
    HAL_NVIC_SetPriority(DMA2_Stream4_IRQn, 3, 0);
    HAL_NVIC_SetPriority(USART1_IRQn, 3, 0);

    // SPI OLED DMA / IRQ: (4, 0)
    HAL_NVIC_SetPriority(DMA2_Stream2_IRQn, 4, 0);
    HAL_NVIC_SetPriority(DMA2_Stream3_IRQn, 4, 0);
    HAL_NVIC_SetPriority(SPI1_IRQn, 4, 0);

    // SDMMC1 & USB OTG FS: (5, 0) — never preempts the 0.33 ms audio ISR
    HAL_NVIC_SetPriority(SDMMC1_IRQn, 5, 0);
#if defined(OTG_FS_IRQn)
    HAL_NVIC_SetPriority(OTG_FS_IRQn, 5, 0);
#endif
}

void InitUi()
{
    UI::SpecialControlIds specialControlIds;
    specialControlIds.okBttnId      = bttnEncoder;
    specialControlIds.menuEncoderId = encoderMain;

    UiCanvasDescriptor oledDisplayDescriptor;
    oledDisplayDescriptor.id_                = canvasOledDisplay;
    oledDisplayDescriptor.handle_            = &oledCanvas;
    oledDisplayDescriptor.updateRateMs_      = kOledUpdateRateMs;
    oledDisplayDescriptor.screenSaverOn      = false;
    oledDisplayDescriptor.screenSaverTimeOut = 0; // managed by host loop
    oledDisplayDescriptor.clearFunction_     = &ClearCanvas;
    oledDisplayDescriptor.flushFunction_     = &FlushCanvas;

    lastUiActivityMs   = System::GetNow();
    screenSaverActive  = false;
    swallowNextRelease = false;

    ui.Init(eventQueue,
            specialControlIds,
            {oledDisplayDescriptor},
            canvasOledDisplay);
}

OLEARIA_ITCM_TEXT void GenerateUiEvents()
{
    const bool    pressed    = patch.encoder.RisingEdge();
    const bool    released   = patch.encoder.FallingEdge();
    const int32_t increments = patch.encoder.Increment();

    if(pressed || increments != 0)
    {
        lastUiActivityMs = System::GetNow();
        if(screenSaverActive)
        {
            screenSaverActive = false;
            if(pressed)
                swallowNextRelease = true;
            return;
        }
    }

    if(pressed)
    {
        encoderHeld         = true;
        encoderLongSent     = false;
        encoderPressStartMs = System::GetNow();
        eventQueue.AddButtonPressed(bttnEncoder, 1, false);
    }

    if(encoderHeld && !encoderLongSent
       && static_cast<int32_t>(System::GetNow() - encoderPressStartMs) >= 600)
    {
        encoderLongSent    = true;
        swallowNextRelease = true;
        eventQueue.AddButtonPressed(bttnEncoder, 1, true);
    }

    if(released)
    {
        encoderHeld     = false;
        encoderLongSent = false;
        if(swallowNextRelease)
            swallowNextRelease = false;
        else if(!screenSaverActive)
            eventQueue.AddButtonReleased(bttnEncoder);
    }

    if(increments != 0)
        eventQueue.AddEncoderTurned(encoderMain, increments, 12);
}

OLEARIA_ITCM_TEXT inline float Clamp01(float x)
{
    if(x < 0.0f)
        return 0.0f;
    if(x > 1.0f)
        return 1.0f;
    return x;
}

/** Simultaneous dual-channel 12-bit DAC write (zero skew, single 32-bit register store). */
OLEARIA_ITCM_TEXT inline void WriteDualDacFast(float cv0, float cv1)
{
    const uint32_t d1 = static_cast<uint32_t>(Clamp01(cv0) * 4095.0f);
    const uint32_t d2 = static_cast<uint32_t>(Clamp01(cv1) * 4095.0f);
    DAC1->DHR12RD     = (d2 << 16u) | d1;
    DAC1->SWTRIGR     = DAC_SWTRIGR_SWTRIG1 | DAC_SWTRIGR_SWTRIG2;
}

void PauseAudioForSwap()
{
    bool wait_needed = false;
    {
        ScopedIrqBlocker lock;
        if(audioState == AudioRunState::RUNNING || audioState == AudioRunState::FADING_IN)
        {
            if(audioState == AudioRunState::FADING_IN)
            {
                const uint32_t c = fadeCounter;
                fadeCounter      = (c < kFadeBlocks) ? (kFadeBlocks - c) : 0;
            }
            else
            {
                fadeCounter = 0;
            }
            audioState  = AudioRunState::FADING_OUT;
            wait_needed = true;
        }
    }

    if(wait_needed)
    {
        uint32_t timeout_ms = 0;
        while(audioState != AudioRunState::PAUSED && timeout_ms < 100)
        {
            patch.DelayMs(1);
            timeout_ms++;
        }
        ScopedIrqBlocker lock;
        audioState = AudioRunState::PAUSED;
    }
}

void ResumeAudioAfterSwap()
{
    ScopedIrqBlocker lock;
    fadeCounter = 0;
    audioState  = AudioRunState::FADING_IN;
}

void ResetAudioGuardrailState()
{
    for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
    {
        dcPrevIn[ch]  = 0.0f;
        dcPrevOut[ch] = 0.0f;
    }
}

bool SwitchToApplet(size_t index, bool show_toast)
{
    PauseAudioForSwap();

    // Teardown previous applet inside CrashGuard scope
    const OleariaAppletHeader* prev = const_cast<const OleariaAppletHeader*>(activeApplet);
    if(prev && prev->deinit)
    {
        olearia::CrashGuard::AppletCallScope scope;
        prev->deinit();
    }
    activeApplet          = nullptr;
    uiState.active_header = nullptr;
    ResetAudioGuardrailState();

    const OleariaAppletHeader* loaded = nullptr;
    if(safePassthroughMode && index == 0)
    {
        loaded = olearia::SafePassthrough::GetHeader();
        loaded->init(&hostApi);
        uiState.active_index = 0;
    }
    else
    {
        char err_buf[32] = {0};
        loaded = appletLoader.Load(index, sdramArena, &hostApi, err_buf, sizeof(err_buf));
        if(!loaded)
        {
            loaded               = appletLoader.Load(0, sdramArena, &hostApi, nullptr, 0);
            uiState.active_index = 0;
            if(show_toast)
            {
                uiState.ShowToast(err_buf[0] ? err_buf : "Load failed");
            }
        }
        else
        {
            safePassthroughMode  = false;
            uiState.active_index = static_cast<int>(index);
            if(show_toast)
            {
                uiState.ShowToast(loaded->meta.name, 1500);
            }
        }
    }

    // Reset per-applet Scene Deck and soft-takeover latches on applet switch
    sceneDeck.ClearAll();
    pendingSceneAdvance = false;
    for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
        ctrlLatched[i] = false;

    activeApplet          = loaded;
    uiState.active_header = loaded;
    ResumeAudioAfterSwap();
    cpuLoad.Reset();
    return loaded != nullptr;
}

void UsbUiInputCallback(int16_t turns, uint8_t btn_action, void*)
{
    ScopedIrqBlocker lock;
    lastUiActivityMs  = System::GetNow();
    screenSaverActive = false;

    if(turns != 0)
        eventQueue.AddEncoderTurned(encoderMain, turns, 12);

    if(btn_action == olearia::UsbProto::BTN_CLICK)
    {
        eventQueue.AddButtonPressed(bttnEncoder, 1, false);
        eventQueue.AddButtonReleased(bttnEncoder);
    }
    else if(btn_action == olearia::UsbProto::BTN_LONG_PRESS)
    {
        eventQueue.AddButtonPressed(bttnEncoder, 1, true);
    }
}

void UsbSetIoCallback(uint8_t        set_mask,
                      uint8_t        clear_mask,
                      const uint16_t ctrl_u16[4],
                      uint8_t        gate_cmd,
                      void*)
{
    ScopedIrqBlocker lock;
    if((clear_mask & 0x80u) != 0u)
    {
        usbCtrlOverrideMask = 0u;
        usbGateOverrideMask = 0u;
        usbGateStateMask    = 0u;
        usbGatePulseMask    = 0u;
    }
    else
    {
        usbCtrlOverrideMask = static_cast<uint8_t>(usbCtrlOverrideMask & ~(clear_mask & 0x0Fu));
    }

    for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
    {
        const uint8_t bit = static_cast<uint8_t>(1u << i);
        if((set_mask & bit) != 0u)
        {
            usbCtrlVal[i]       = static_cast<float>(ctrl_u16[i]) / 65535.0f;
            usbCtrlOrigin[i]    = lastRawAdc[i];
            usbCtrlOverrideMask = static_cast<uint8_t>(usbCtrlOverrideMask | bit);
            ctrlLatched[i]      = false;
        }
    }

    if((gate_cmd & 0x80u) != 0u)
    {
        usbGateOverrideMask = 0u;
        usbGateStateMask    = 0u;
        usbGatePulseMask    = 0u;
    }
    else
    {
        if((gate_cmd & 0x40u) != 0u)
        {
            usbGateOverrideMask = static_cast<uint8_t>(gate_cmd & 0x03u);
            usbGateStateMask    = static_cast<uint8_t>((gate_cmd >> 2u) & 0x03u);
        }
        usbGatePulseMask
            = static_cast<uint8_t>(usbGatePulseMask | ((gate_cmd >> 4u) & 0x03u));
    }
}

bool UsbHostActionCallback(uint8_t action, uint8_t arg, void*)
{
    lastUiActivityMs  = System::GetNow();
    screenSaverActive = false;

    switch(action)
    {
        case olearia::UsbProto::ACT_SELECT_APPLET:
            if(arg >= appletLoader.GetCount())
                return false;
            uiState.requested_applet_index = static_cast<int>(arg);
            return true;
        case olearia::UsbProto::ACT_SET_JACK_MAP:
            if(arg == 0u)
            {
                uiState.show_jack_map = false;
                return true;
            }
            if(arg <= 3u)
            {
                uiState.show_jack_map = true;
                uiState.jack_map_page = static_cast<uint8_t>(arg - 1u);
                return true;
            }
            return false;
        case olearia::UsbProto::ACT_RESCAN_SD:
            uiState.requested_rescan = true;
            return true;
        case olearia::UsbProto::ACT_SET_TAPE_HOLD:
            if(arg == 0u)
                livingTape.SetFrozen(false);
            else if(arg == 1u)
                livingTape.SetFrozen(true);
            else
                livingTape.SetFrozen(!livingTape.IsFrozen());
            return true;
        case olearia::UsbProto::ACT_CAPTURE_SCENE:
            if(arg >= 4u)
                return false;
            uiState.requested_capture_scene = static_cast<int>(arg);
            return true;
        case olearia::UsbProto::ACT_RECALL_SCENE:
            if(arg >= 4u)
                return false;
            uiState.requested_recall_scene = static_cast<int>(arg);
            return true;
        case olearia::UsbProto::ACT_BOUNCE_TAPE:
            uiState.requested_bounce_tape = true;
            return true;
        case olearia::UsbProto::ACT_SET_TAPE_MODE:
            if(arg > 2u)
                return false;
            uiState.tape_ch_mode = arg;
            livingTape.SetChannelMode(arg);
            return true;
        default:
            return false;
    }
}

bool UsbListAppletsCallback(uint8_t  idx,
                            uint8_t& out_total,
                            uint8_t& out_flags,
                            char     out_name[22],
                            char     out_file[24],
                            void*)
{
    const size_t cnt = appletLoader.GetCount();
    out_total        = cnt > 255u ? 255u : static_cast<uint8_t>(cnt);
    if(idx >= cnt)
        return false;
    const auto& e = appletLoader.GetEntry(idx);
    out_flags     = (e.is_builtin ? 1u : 0u) | (e.cached_bin ? 2u : 0u)
                | ((static_cast<int>(idx) == uiState.active_index) ? 4u : 0u);
    std::memcpy(out_name, e.display_name, 21u);
    out_name[21] = '\0';
    std::memcpy(out_file, e.filename, 23u);
    out_file[23] = '\0';
    return true;
}

size_t UsbReadTapeCallback(uint32_t frames_ago,
                           uint16_t frame_count,
                           uint8_t* dst,
                           size_t   dst_cap,
                           void*)
{
    if(!dst || frame_count == 0u || static_cast<size_t>(frame_count) * 8u > dst_cap)
        return 0u;
    OleariaLivingTapeInfo info{};
    if(!livingTape.GetInfo(&info) || info.valid_frames == 0u)
        return 0u;
    if(frames_ago < frame_count || frames_ago > info.valid_frames)
        return 0u;
    const uint32_t start_frame = info.valid_frames - frames_ago;
    return olearia::WavBounce::EncodeTapeChunkPcm16(info, start_frame, frame_count, dst);
}

void UsbStimulusCallback(uint8_t mode, uint8_t ch_mask, float freq_hz, float amp, void*)
{
    ScopedIrqBlocker lock;
    usbStimMode           = mode <= olearia::UsbProto::STIM_NOISE ? mode : 0u;
    usbStimChMask         = ch_mask;
    usbStimFreqHz         = (freq_hz >= 0.0f && freq_hz <= 20000.0f) ? freq_hz : 440.0f;
    usbStimAmp            = (amp >= 0.0f && amp <= 1.0f) ? amp : 0.4f;
    usbStimPhase          = 0.0f;
    usbStimSampleCnt      = 0u;
    usbStimImpulsePending = (usbStimMode == olearia::UsbProto::STIM_IMPULSE);
    if((ch_mask & 0x80u) != 0u)
        cpuLoad.Reset();
}

size_t UsbVoctCalCallback(const uint8_t* req,
                          uint16_t       req_len,
                          uint8_t*       resp,
                          size_t         resp_cap,
                          bool&          out_ok,
                          void*)
{
    out_ok = false;
    if(!req || req_len < 1u)
        return 0u;
    const uint8_t op = req[0];
    if(op == olearia::UsbProto::VCAL_SET_DAC)
    {
        if(req_len != 6u)
            return 0u;
        ScopedIrqBlocker lock;
        usbDacOverride = (req[1] != 0u);
        usbDacCode[0]
            = static_cast<uint16_t>((static_cast<uint16_t>(req[2])
                                     | static_cast<uint16_t>(static_cast<uint16_t>(req[3]) << 8u))
                                    & 0x0FFFu);
        usbDacCode[1]
            = static_cast<uint16_t>((static_cast<uint16_t>(req[4])
                                     | static_cast<uint16_t>(static_cast<uint16_t>(req[5]) << 8u))
                                    & 0x0FFFu);
        out_ok = true;
        return 0u;
    }
    if(op == olearia::UsbProto::VCAL_SAVE)
    {
        if(req_len != 10u || !g_settings_ptr)
            return 0u;
        const uint8_t ch = req[1];
        if(ch >= OLEARIA_NUM_CTRLS)
            return 0u;
        float scale  = 5.0f;
        float offset = 0.0f;
        std::memcpy(&scale, req + 2u, 4u);
        std::memcpy(&offset, req + 6u, 4u);
        if(!std::isfinite(scale) || !std::isfinite(offset) || scale < 2.0f || scale > 12.0f
           || fabsf(offset) > 5.0f)
        {
            return 0u;
        }
        voctScale[ch]                            = scale;
        voctOffset[ch]                           = offset;
        g_settings_ptr->Data().voct_scale[ch]    = scale;
        g_settings_ptr->Data().voct_offset[ch]   = offset;
        usbDacOverride                           = false;

        PauseAudioForSwap();
        const bool saved = g_settings_ptr->Save();
        ResumeAudioAfterSwap();
        olearia::Watchdog::Pet();
        out_ok = saved;
        return 0u;
    }
    if(op == olearia::UsbProto::VCAL_GET)
    {
        if(!resp || resp_cap < 32u)
            return 0u;
        for(size_t i = 0; i < 4u; i++)
        {
            std::memcpy(resp + i * 4u, &voctScale[i], 4u);
            std::memcpy(resp + 16u + i * 4u, &voctOffset[i], 4u);
        }
        out_ok = true;
        return 32u;
    }
    return 0u;
}

size_t UsbDrainMidiCallback(uint8_t* dst, size_t dst_cap, void*)
{
    if(!dst || dst_cap < 9u)
        return 0u;
    const size_t max_entries = ((dst_cap - 1u) / 8u) < 60u ? ((dst_cap - 1u) / 8u) : 60u;
    uint8_t      count       = 0u;
    size_t       t           = g_midi_tap_tail;
    const size_t h           = g_midi_tap_head;
    __DMB();
    while(t != h && count < max_entries)
    {
        const MidiTapEntry ev  = g_midi_tap[t];
        const size_t       off = 1u + static_cast<size_t>(count) * 8u;
        std::memcpy(dst + off, &ev.ms, 4u);
        dst[off + 4u] = ev.status;
        dst[off + 5u] = ev.d1;
        dst[off + 6u] = ev.d2;
        dst[off + 7u] = 0u;
        count++;
        t = (t + 1u) & (kMidiTapSize - 1u);
    }
    g_midi_tap_tail = t;
    dst[0]          = count;
    return 1u + static_cast<size_t>(count) * 8u;
}

bool UsbSaveSdCallback(const char* filename, const uint8_t* buf, size_t size, void*)
{
    return appletLoader.SaveAppletToSd(filename, buf, size, &olearia::Watchdog::Pet);
}

bool UsbDeleteSdCallback(const char* filename, void*)
{
    return appletLoader.DeleteAppletFromSd(filename);
}

OLEARIA_ITCM_TEXT void AudioCallback(AudioHandle::InputBuffer  in,
                                     AudioHandle::OutputBuffer out,
                                     size_t                    size)
{
#if defined(__FPU_PRESENT) && (__FPU_PRESENT == 1U)
    // Ensure Flush-to-Zero (FZ) and Default-NaN (DN) are active in audio ISR
    __set_FPSCR(__get_FPSCR() | (1u << 24) | (1u << 25));
#endif
    cpuLoad.OnBlockStart();

    // Debounce encoder (we read raw ADC directly below to avoid double-smoothing!)
    patch.ProcessDigitalControls();
    GenerateUiEvents();

    const AudioRunState        st  = audioState;
    const OleariaAppletHeader* app = const_cast<const OleariaAppletHeader*>(activeApplet);

    // Advance Host Sidecars (MasterClock + internal LFO/S&H modulator)
    const OleariaClock host_clk = hostSidecars.TickBlock(size);

    // Per-channel CTRL 1..4 conditioning (eliminates libDaisy + host double-smoothing)
    float ctrl_norm[OLEARIA_NUM_CTRLS];
    float ctrl_val[OLEARIA_NUM_CTRLS];
    for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
    {
        // Daisy Patch CTRL hardware is inverted (flip = true)
        const float raw_adc = Clamp01(1.0f - patch.controls[i].GetRawFloat());
        lastRawAdc[i]       = raw_adc;
        uiState.ctrl_raw[i] = raw_adc;

        float eff_adc = raw_adc;
        const uint8_t bit = static_cast<uint8_t>(1u << i);
        if((usbCtrlOverrideMask & bit) != 0u)
        {
            if(fabsf(raw_adc - usbCtrlOrigin[i]) > 0.04f)
                usbCtrlOverrideMask = static_cast<uint8_t>(usbCtrlOverrideMask & ~bit);
            else
                eff_adc = usbCtrlVal[i];
        }
        else if(ctrlLatched[i])
        {
            // Release pickup latch once physical knob moves > 3% from recall position
            if(fabsf(raw_adc - ctrlLatchOrigin[i]) > 0.03f)
                ctrlLatched[i] = false;
            else
                eff_adc = ctrlLatchVal[i];
        }

        const uint8_t mode = app ? app->meta.params[i].mode : OLEARIA_CTRL_SMOOTH;

        if(mode == OLEARIA_CTRL_1VOCT)
        {
            const float v_cal = eff_adc * voctScale[i] + voctOffset[i];
            ctrl_norm[i]      = Clamp01(v_cal * 0.2f);
            ctrlSmoothed[i]   = ctrl_norm[i];
        }
        else
        {
            const float span    = ctrlMax[i] - ctrlMin[i];
            const float cal_adc = (span > 0.1f) ? Clamp01((eff_adc - ctrlMin[i]) / span) : eff_adc;
            if(mode == OLEARIA_CTRL_RAW_CV)
            {
                ctrl_norm[i]    = cal_adc;
                ctrlSmoothed[i] = cal_adc;
            }
            else
            {
                // Single-stage 1-pole LPF (~1.3 ms @ 3 kHz block rate)
                ctrlSmoothed[i] += 0.25f * (cal_adc - ctrlSmoothed[i]);
                ctrl_norm[i] = ctrlSmoothed[i];
            }
        }

        // Apply optional internal Host Sidecar modulation onto CTRL
        ctrl_norm[i] = hostSidecars.ApplyCtrlMod(static_cast<size_t>(i), ctrl_norm[i]);

        ctrl_val[i] = app ? olearia_sdk::MapParamValue(app->meta.params[i], ctrl_norm[i])
                          : ctrl_norm[i];

        uiState.ctrl_values[i] = ctrl_norm[i];
        uiState.ctrl_mapped[i] = ctrl_val[i];
    }

    const bool hw_g0_state = patch.gate_input[DaisyPatch::GATE_IN_1].State();
    const bool hw_g1_state = patch.gate_input[DaisyPatch::GATE_IN_2].State();
    const bool hw_g0_trig  = patch.gate_input[DaisyPatch::GATE_IN_1].Trig();
    const bool hw_g1_trig  = patch.gate_input[DaisyPatch::GATE_IN_2].Trig();

    const uint8_t g_pulse = usbGatePulseMask;
    if(g_pulse != 0u)
        usbGatePulseMask = 0u;
    const uint8_t g_ovr = usbGateOverrideMask;
    const uint8_t g_st  = usbGateStateMask;

    const bool g0_state = ((g_pulse & 1u) != 0u)
                          || (((g_ovr & 1u) != 0u) ? ((g_st & 1u) != 0u) : hw_g0_state);
    const bool g1_state = ((g_pulse & 2u) != 0u)
                          || (((g_ovr & 2u) != 0u) ? ((g_st & 2u) != 0u) : hw_g1_state);
    const bool g0_trig  = ((g_pulse & 1u) != 0u)
                         || (((g_ovr & 1u) != 0u) ? (g0_state && !prevEffGate[0]) : hw_g0_trig);
    const bool g1_trig  = ((g_pulse & 2u) != 0u)
                         || (((g_ovr & 2u) != 0u) ? (g1_state && !prevEffGate[1]) : hw_g1_trig);
    prevEffGate[0]      = g0_state;
    prevEffGate[1]      = g1_state;

    if(g1_trig && sceneDeck.IsGateAdvanceEnabled())
    {
        pendingSceneAdvance = true;
    }
    uiState.gate_in[0]  = g0_state;
    uiState.gate_in[1]  = g1_state;

    // Optional USB virtual input stimulus for closed-loop silicon DSP benchmarking
    const float*       stim_ptrs[OLEARIA_NUM_AUDIO_CH] = {usbStimBuf[0],
                                                          usbStimBuf[1],
                                                          usbStimBuf[2],
                                                          usbStimBuf[3]};
    const uint8_t      stim_mode                       = usbStimMode;
    AudioHandle::InputBuffer eff_in                    = in;
    if(stim_mode != olearia::UsbProto::STIM_OFF && size <= OLEARIA_MAX_BLOCK_SIZE)
    {
        constexpr float kTwoPi = 6.28318530717958647692f;
        const uint8_t   cmask  = usbStimChMask;
        const float     amp    = usbStimAmp;
        const float     freq   = usbStimFreqHz;
        const float     sr     = hostApi.sample_rate > 1000.0f ? hostApi.sample_rate : 48000.0f;
        const float     dph    = freq / sr;
        const uint32_t  period = (freq > 0.1f) ? static_cast<uint32_t>(sr / freq + 0.5f) : 0u;

        for(size_t i = 0; i < size; i++)
        {
            float s_main = 0.0f;
            float s_quad = 0.0f;
            if(stim_mode == olearia::UsbProto::STIM_IMPULSE)
            {
                bool fire = false;
                if(usbStimImpulsePending)
                {
                    usbStimImpulsePending = false;
                    usbStimSampleCnt      = 0u;
                    fire                  = true;
                }
                else if(period > 0u && (++usbStimSampleCnt >= period))
                {
                    usbStimSampleCnt = 0u;
                    fire             = true;
                }
                s_main = fire ? amp : 0.0f;
                s_quad = s_main;
            }
            else if(stim_mode == olearia::UsbProto::STIM_SINE)
            {
                s_main = amp * sinf(kTwoPi * usbStimPhase);
                s_quad = amp * cosf(kTwoPi * usbStimPhase);
                usbStimPhase += dph;
                if(usbStimPhase >= 1.0f)
                    usbStimPhase -= 1.0f;
            }
            else if(stim_mode == olearia::UsbProto::STIM_NOISE)
            {
                uint32_t x = usbStimRng;
                x ^= x << 13;
                x ^= x >> 17;
                x ^= x << 5;
                usbStimRng = x;
                s_main     = amp * ((static_cast<float>(x & 0xFFFFu) / 32767.5f) - 1.0f);
                s_quad     = s_main;
            }

            float prev_ch = 0.0f;
            for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
            {
                const bool active = (cmask & static_cast<uint8_t>(1u << ch)) != 0u;
                float      val    = 0.0f;
                if(active)
                    val = ((cmask & 0x40u) != 0u && (ch & 1u) != 0u) ? s_quad : s_main;
                else if(ch > 0u && (cmask & 0x20u) != 0u)
                    val = prev_ch; // simulate hardware IN 1->2->3->4 cascade normal
                usbStimBuf[ch][i] = val;
                prev_ch           = val;
            }
        }
        eff_in = stim_ptrs;
    }

    // Host signal telemetry: per-channel linear peak follower & transient trigger
    uint8_t in_trig[OLEARIA_NUM_AUDIO_CH] = {0, 0, 0, 0};
    for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
    {
        float pk = 0.0f;
        for(size_t i = 0; i < size; i++)
        {
            const float a = fabsf(eff_in[ch][i]);
            if(a > pk)
                pk = a;
        }
        const float target = Clamp01(pk);
        // ~1 ms attack (0.30 @ 3 kHz), ~50 ms release (0.0066 @ 3 kHz)
        const float coeff = (target > inEnv[ch]) ? 0.30f : 0.0066f;
        inEnv[ch] += coeff * (target - inEnv[ch]);
        uiState.in_env[ch] = inEnv[ch];

        if(inTrigHoldoff[ch] > 0)
        {
            inTrigHoldoff[ch]--;
        }
        else if(inTrigArmed[ch] && target > 0.20f)
        {
            in_trig[ch]       = 1u;
            inTrigArmed[ch]   = false;
            inTrigHoldoff[ch] = 30; // 10 ms @ 3 kHz
        }
        else if(!inTrigArmed[ch] && target < 0.08f)
        {
            inTrigArmed[ch] = true;
        }
    }

    const uint8_t patched_mask = cascadeSense.ProcessBlock(eff_in, size);
    uiState.in_patched_mask    = patched_mask;

    if(st == AudioRunState::PAUSED || !app || !app->process)
    {
        for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
        {
            for(size_t i = 0; i < size; i++)
                out[ch][i] = 0.0f;
        }
        if(usbDacOverride)
        {
            DAC1->DHR12RD
                = (static_cast<uint32_t>(usbDacCode[1] & 0x0FFFu) << 16u)
                  | static_cast<uint32_t>(usbDacCode[0] & 0x0FFFu);
            DAC1->SWTRIGR = DAC_SWTRIGR_SWTRIG1 | DAC_SWTRIGR_SWTRIG2;
            uiState.cv_out[0] = static_cast<float>(usbDacCode[0]) / 4095.0f;
            uiState.cv_out[1] = static_cast<float>(usbDacCode[1]) / 4095.0f;
        }
        else
        {
            WriteDualDacFast(0.0f, 0.0f);
            uiState.cv_out[0] = 0.0f;
            uiState.cv_out[1] = 0.0f;
        }
        patch.gate_output.Write(false);
        uiState.gate_out  = false;
        cpuLoad.OnBlockEnd();
        return;
    }

    // Pre-clear outputs so stereo/partial applets never leak stale DMA buffer audio
    for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
    {
        for(size_t i = 0; i < size; i++)
            out[ch][i] = 0.0f;
    }

    OleariaAudioFrame frame;
    frame.in           = eff_in;
    frame.out          = out;
    frame.size         = size;
    for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
    {
        frame.ctrl[i]     = ctrl_norm[i];
        frame.ctrl_val[i] = ctrl_val[i];
    }
    for(int ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
    {
        frame.in_env[ch]  = inEnv[ch];
        frame.in_trig[ch] = in_trig[ch];
    }
    // Mask GATE IN 2 when assigned to Scene Deck Advance so applet never double-triggers
    const bool mask_g1       = sceneDeck.IsGateAdvanceEnabled();
    frame.gate_in[0]         = g0_state ? 1u : 0u;
    frame.gate_in[1]         = (!mask_g1 && g1_state) ? 1u : 0u;
    frame.gate_trig[0]       = g0_trig ? 1u : 0u;
    frame.gate_trig[1]       = (!mask_g1 && g1_trig) ? 1u : 0u;
    OleariaMidiEvent block_midi[kMaxMidiPerBlock];
    uint32_t         midi_count = 0u;
    size_t           mt         = g_midi_tail;
    const size_t     mh         = g_midi_head;
    __DMB();
    while(mt != mh && midi_count < kMaxMidiPerBlock)
    {
        block_midi[midi_count++] = g_midi_ring[mt];
        mt                       = (mt + 1u) & (kMidiRingSize - 1u);
    }
    g_midi_tail = mt;

    frame.clock              = host_clk;
    frame.midi_events        = (midi_count > 0u) ? block_midi : nullptr;
    frame.midi_count         = midi_count;
    frame.cv_out[0]          = 0.0f;
    frame.cv_out[1]          = 0.0f;
    frame.gate_out           = 0u;
    frame.in_patched_mask    = patched_mask;
    frame._pad[0]            = 0u;
    frame._pad[1]            = 0u;

    {
        olearia::CrashGuard::AppletCallScope scope;
        app->process(&frame);
    }

    // Post-process audio safety guardrails (NaN scrub + ~5 Hz DC blocker + fast soft-clip)
    const bool use_guardrails
        = hostGuardrailsEnabled && ((app->meta.applet_flags & OLEARIA_FLAG_DISABLE_GUARDRAILS) == 0u);
    if(use_guardrails)
    {
        constexpr float kDcR = 0.999345f; // ~5 Hz HPF @ 48 kHz
        for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
        {
            float px = dcPrevIn[ch];
            float py = dcPrevOut[ch];
            for(size_t i = 0; i < size; i++)
            {
                float x = out[ch][i];
                if(!std::isfinite(x))
                    x = 0.0f;
                const float y = x - px + kDcR * py;
                px            = x;
                py            = y;
                // Fast rational soft-clipper (avoids tanhf in 0.33 ms ISR, unity gain near 0)
                const float ax = fabsf(y);
                out[ch][i]     = (ax > 0.75f) ? (y / (1.0f + 0.25f * (ax - 0.75f))) : y;
            }
            dcPrevIn[ch]  = px;
            dcPrevOut[ch] = py;
        }
    }
    else
    {
        // Always scrub NaN/Inf even when DC/clipper guardrails are bypassed
        for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
        {
            for(size_t i = 0; i < size; i++)
            {
                if(!std::isfinite(out[ch][i]))
                    out[ch][i] = 0.0f;
            }
        }
    }

    // Record post-guardrail, pre-fade audio into MPU-protected Living Tape & track output peak
    livingTape.RecordBlockIsr(eff_in, out, size);
    for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
    {
        float pk = 0.0f;
        for(size_t i = 0; i < size; i++)
        {
            const float a = fabsf(out[ch][i]);
            if(a > pk)
                pk = a;
        }
        const float coeff = (pk > outPeak[ch]) ? 0.50f : 0.004f;
        outPeak[ch] += coeff * (pk - outPeak[ch]);
    }

    // Apply click-free fade envelope during applet swaps
    float gain = 1.0f;
    if(st == AudioRunState::FADING_OUT)
    {
        if(fadeCounter >= kFadeBlocks)
        {
            gain       = 0.0f;
            audioState = AudioRunState::PAUSED;
        }
        else
        {
            gain = 1.0f - (static_cast<float>(fadeCounter) / static_cast<float>(kFadeBlocks));
            fadeCounter++;
        }
    }
    else if(st == AudioRunState::FADING_IN)
    {
        if(fadeCounter >= kFadeBlocks)
        {
            gain       = 1.0f;
            audioState = AudioRunState::RUNNING;
        }
        else
        {
            gain = static_cast<float>(fadeCounter) / static_cast<float>(kFadeBlocks);
            fadeCounter++;
        }
    }

    if(gain < 1.0f)
    {
        for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
        {
            for(size_t i = 0; i < size; i++)
                out[ch][i] *= gain;
        }
    }

    // Simultaneous 12-bit CV OUT 1/2 write + GATE OUT (falling back to Host Sidecars when unclaimed)
    const uint32_t jmask    = app->meta.jack_mask;
    const uint32_t aflags   = app->meta.applet_flags;
    const bool     owns_cv1 = ((aflags & OLEARIA_FLAG_OWNS_CV_OUT_1) != 0u)
                          || ((jmask & OLEARIA_JACK_BIT(OLEARIA_JACK_CV_OUT1)) != 0u);
    const bool     owns_cv2 = ((aflags & OLEARIA_FLAG_OWNS_CV_OUT_2) != 0u)
                          || ((jmask & OLEARIA_JACK_BIT(OLEARIA_JACK_CV_OUT2)) != 0u);
    const bool     owns_go  = ((aflags & OLEARIA_FLAG_OWNS_GATE_OUT) != 0u)
                         || ((jmask & OLEARIA_JACK_BIT(OLEARIA_JACK_GATE_OUT)) != 0u);

    const float cv0     = Clamp01(owns_cv1 ? frame.cv_out[0] : hostSidecars.GetLfo01());
    const float cv1     = Clamp01(owns_cv2 ? frame.cv_out[1] : hostSidecars.GetSampleAndHold01());
    const bool  gate_hi = owns_go ? (frame.gate_out != 0u)
                                  : ((host_clk.running != 0u) && (host_clk.phase < 0.5f));

    if(usbDacOverride)
    {
        DAC1->DHR12RD
            = (static_cast<uint32_t>(usbDacCode[1] & 0x0FFFu) << 16u)
              | static_cast<uint32_t>(usbDacCode[0] & 0x0FFFu);
        DAC1->SWTRIGR = DAC_SWTRIGR_SWTRIG1 | DAC_SWTRIGR_SWTRIG2;
        uiState.cv_out[0] = static_cast<float>(usbDacCode[0]) / 4095.0f;
        uiState.cv_out[1] = static_cast<float>(usbDacCode[1]) / 4095.0f;
    }
    else
    {
        WriteDualDacFast(cv0, cv1);
        uiState.cv_out[0] = cv0;
        uiState.cv_out[1] = cv1;
    }
    patch.gate_output.Write(gate_hi);
    uiState.gate_out  = gate_hi;

    cpuLoad.OnBlockEnd();
    uiState.cpu_load = cpuLoad.GetAvgCpuLoad();
}

} // namespace

extern "C" {
extern uint8_t _saxisram_bss[];
extern uint8_t _eaxisram_bss[];
extern uint8_t _siitcm[];
extern uint8_t _sitcm[];
extern uint8_t _eitcm[];
}

int main(void)
{
    // 1. Copy 0-wait-state .itcmram_text into ITCMRAM (0x00000000) before any hot-path calls
    const size_t itcm_len = static_cast<size_t>(_eitcm - _sitcm);
    if(itcm_len > 0)
    {
        std::memcpy(_sitcm, _siitcm, itcm_len);
        __DSB();
        __ISB();
    }

    // 2. Zero Host .axisram_bss (Reset_Handler only zeroes DTCM .bss)
    std::memset(_saxisram_bss, 0, static_cast<size_t>(_eaxisram_bss - _saxisram_bss));

    // 3. Boost STM32H750 to 480 MHz
    patch.Init(true);
#if defined(__FPU_PRESENT) && (__FPU_PRESENT == 1U)
    // Default exception FP context to Flush-to-Zero (FZ) and Default-NaN (DN)
    FPU->FPDSCR |= FPU_FPDSCR_FZ_Msk | FPU_FPDSCR_DN_Msk;
#endif

    // 4. Enable hardware MPU isolation (RO Applet Code, XN RAM_D2, RO Living Tape, DTCM Stack Guard)
    olearia::MpuGuard::Init();

    // 5. Explicitly initialize BACKUP_SRAM, enable Mem/Bus/UsageFault, check prior crash/IWDG
    const bool was_wdg_reset    = olearia::Watchdog::WasWatchdogReset();
    char       crashed_name[32] = {0};
    const bool did_crash        = olearia::CrashGuard::InitAndCheckCrash(
        crashed_name, sizeof(crashed_name), &safePassthroughMode) || was_wdg_reset;

    // 6. Initialize DAC channels once via HAL so ISR can update DAC1->DHR12RD atomically
    patch.seed.dac.WriteValue(DacHandle::Channel::ONE, 0);
    patch.seed.dac.WriteValue(DacHandle::Channel::TWO, 0);

    patch.SetAudioBlockSize(kAudioBlockSize);
    ConfigureIrqPriorities();

    const float sample_rate = patch.AudioSampleRate();
    cpuLoad.Init(sample_rate, kAudioBlockSize);
    hostSidecars.Init(sample_rate);
    InitHostApi(sample_rate);

    // 7. Load power-loss atomic A/B QSPI settings (with D-Cache invalidation & CRC-32)
    olearia::QspiSettingsStore settings(patch.seed.qspi);
    settings.Init();
    g_settings_ptr             = &settings;
    screenSaverTimeOutMs       = settings.Data().screensaver_timeout_ms;
    hostGuardrailsEnabled      = (settings.Data().guardrails_enabled != 0u);
    uiState.screensaver_ms     = screenSaverTimeOutMs;
    uiState.guardrails_enabled = hostGuardrailsEnabled;
    uiState.tape_ch_mode       = settings.Data().tape_ch_mode;
    for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
    {
        voctScale[i]        = settings.Data().voct_scale[i];
        voctOffset[i]       = settings.Data().voct_offset[i];
        const float lo      = settings.Data().ctrl_min[i];
        const float hi      = settings.Data().ctrl_max[i];
        if(std::isfinite(lo) && std::isfinite(hi) && lo >= 0.0f && hi <= 1.0f && (hi - lo) >= 0.40f)
        {
            ctrlMin[i] = lo;
            ctrlMax[i] = hi;
        }
        else
        {
            ctrlMin[i] = 0.0f;
            ctrlMax[i] = 1.0f;
        }
        uiState.ctrl_min[i] = ctrlMin[i];
        uiState.ctrl_max[i] = ctrlMax[i];
    }

    // 8. Initialize 24 MiB Living Tape & 8 MiB SDRAM Hot Bank (reserve top 512 KB for USB upload)
    livingTape.Init(reinterpret_cast<olearia::LivingTape::Storage*>(g_sdram.living_tape_raw),
                    settings.Data().tape_ch_mode);
    appletLoader.SetHotBank(g_sdram.hot_bank,
                            sizeof(g_sdram.hot_bank) - kUsbUploadStagingBytes);

    uiState.host_api    = &hostApi;
    uiState.loader      = &appletLoader;
    uiState.living_tape = &livingTape;
    uiState.scene_deck  = &sceneDeck;
    uiState.sidecars    = &hostSidecars;

    // 9. Mount MicroSD (if present) and scan /applets/*.olr
    appletLoader.InitAndScan();

    // 10. Decide initial applet (fall back to built-in or Safe Thru after crash)
    size_t initial_idx = 0;
    if(!did_crash)
    {
        const int saved_idx = appletLoader.FindByFilename(settings.Data().default_applet);
        if(saved_idx >= 0)
            initial_idx = static_cast<size_t>(saved_idx);
    }

    InitUi();
    ui.OpenPage(hudPage);

    patch.StartAdc();
    patch.midi.StartReceive();
    patch.StartAudio(AudioCallback);

    SwitchToApplet(initial_idx, false);
    if(did_crash)
    {
        uiState.ShowToast(was_wdg_reset        ? "WDT reset!"
                          : safePassthroughMode ? "Safe mode!"
                                                : "Crash recovered!",
                          4000);
    }

    // Start independent hardware watchdog (~2 s timeout) after first applet is running
    olearia::Watchdog::Start(1000u);

    // Initialize internal USB-CDC for .olr hot-loading, OLED capture & HIL automation
    usbService.SetOledFramebuffer(oledCanvas.GetBuffer());
    usbService.SetMidiHandler(&UsbMidiInjectCallback);
    usbService.SetUiInputHandler(&UsbUiInputCallback);
    usbService.SetIoHandler(&UsbSetIoCallback);
    usbService.SetHostActionHandler(&UsbHostActionCallback);
    usbService.SetListAppletsHandler(&UsbListAppletsCallback);
    usbService.SetReadTapeHandler(&UsbReadTapeCallback);
    usbService.SetStimulusHandler(&UsbStimulusCallback);
    usbService.SetVoctCalHandler(&UsbVoctCalCallback);
    usbService.SetDrainMidiHandler(&UsbDrainMidiCallback);
    usbService.SetSdHandlers(&UsbSaveSdCallback, &UsbDeleteSdCallback);
    patch.seed.usb_handle.Init(UsbHandle::FS_INTERNAL);
    patch.seed.usb_handle.SetReceiveCallback(&UsbRxCallback, UsbHandle::FS_INTERNAL);
#if defined(OTG_FS_IRQn)
    HAL_NVIC_SetPriority(OTG_FS_IRQn, 5, 0);
#endif

    // Expose last crash telemetry snapshot over USB CMD_GET_CRASH
    {
        const volatile olearia::CrashRecord& rec = olearia::GetCrashRecord();
        olearia::UsbService::CrashSnapshot   snap{};
        snap.cfsr        = rec.fault_cfsr;
        snap.hfsr        = rec.fault_hfsr;
        snap.mmfar       = rec.fault_mmfar;
        snap.bfar        = rec.fault_bfar;
        snap.pc          = rec.fault_pc;
        snap.lr          = rec.fault_lr;
        snap.crash_count = rec.crash_count;
        for(size_t i = 0; i < sizeof(snap.applet_name); i++)
            snap.applet_name[i] = rec.applet_name[i];
        usbService.SetCrash(snap);
    }

    const uint32_t boot_done_ms      = System::GetNow();
    bool           cleared_crash_cnt = false;

    while(true)
    {
        olearia::Watchdog::Pet();
        DrainMidiUart();

        // Drain USB-CDC RX ring buffer (keeps protocol parsing & TX out of USB IRQ)
        if(g_usb_rx_tail != g_usb_rx_head)
        {
            uint8_t      chunk[64];
            size_t       got = 0u;
            size_t       t   = g_usb_rx_tail;
            const size_t h   = g_usb_rx_head;
            while(t != h && got < sizeof(chunk))
            {
                chunk[got++] = g_usb_rx_ring[t];
                t            = (t + 1u) & (kUsbRxRingBytes - 1u);
            }
            g_usb_rx_tail = t;

            const float avg_cpu = cpuLoad.GetAvgCpuLoad();
            const float max_cpu = cpuLoad.GetMaxCpuLoad();
            const uint8_t act_idx
                = uiState.active_index >= 0 ? static_cast<uint8_t>(uiState.active_index) : 0u;
            const uint8_t base_flags = (appletLoader.IsSdMounted() ? 1u : 0u)
                                       | (safePassthroughMode ? 2u : 0u)
                                       | (livingTape.IsFrozen() ? 4u : 0u);

            olearia::UsbService::StatusSnapshot st{};
            st.cpu_pct         = static_cast<uint8_t>(avg_cpu * 100.0f + 0.5f);
            st.active_index    = act_idx;
            st.flags           = base_flags;
            st.in_patched_mask = uiState.in_patched_mask;
            usbService.SetStatus(st);

            olearia::UsbService::TelemetrySnapshot tel{};
            tel.cpu_permille     = static_cast<uint16_t>(avg_cpu * 1000.0f + 0.5f);
            tel.cpu_max_permille = static_cast<uint16_t>(max_cpu * 1000.0f + 0.5f);
            tel.active_index = act_idx;
            const size_t acnt = appletLoader.GetCount();
            tel.applet_count = acnt > 255u ? 255u : static_cast<uint8_t>(acnt);
            tel.sys_flags    = base_flags | (uiState.show_jack_map ? 8u : 0u)
                            | (screenSaverActive ? 16u : 0u)
                            | (sceneDeck.IsGateAdvanceEnabled() ? 32u : 0u);
            tel.jack_map_page   = uiState.jack_map_page;
            tel.in_patched_mask = uiState.in_patched_mask;
            tel.gate_bits       = (uiState.gate_in[0] ? 1u : 0u) | (uiState.gate_in[1] ? 2u : 0u)
                            | (uiState.gate_out ? 4u : 0u)
                            | static_cast<uint8_t>((usbCtrlOverrideMask & 0x0Fu) << 4u);
            for(int i = 0; i < 4; i++)
            {
                tel.ctrl_raw[i]    = lastRawAdc[i];
                tel.ctrl_norm[i]   = uiState.ctrl_values[i];
                tel.ctrl_mapped[i] = uiState.ctrl_mapped[i];
                tel.in_env[i]      = uiState.in_env[i];
                tel.out_peak[i]    = outPeak[i];
            }
            tel.cv_out[0]     = uiState.cv_out[0];
            tel.cv_out[1]     = uiState.cv_out[1];
            tel.bpm           = hostSidecars.GetBpm();
            tel.midi_rx_count = g_midi_rx_count;
            tel.last_midi[0]  = g_last_midi[0];
            tel.last_midi[1]  = g_last_midi[1];
            tel.last_midi[2]  = g_last_midi[2];
            tel.clock_running = hostSidecars.IsRunning() ? 1u : 0u;
            const OleariaAppletHeader* cur_hdr
                = const_cast<const OleariaAppletHeader*>(activeApplet);
            if(cur_hdr)
            {
                std::memcpy(tel.applet_name, cur_hdr->meta.name, 23u);
                tel.applet_name[23] = '\0';
            }
            usbService.SetTelemetry(tel);

            usbService.FeedBytes(chunk, got);
        }

        size_t hot_size = 0u;
        if(usbService.TakeRunHotRequest(&hot_size) && hot_size > 0u)
        {
            PauseAudioForSwap();
            const OleariaAppletHeader* prev
                = const_cast<const OleariaAppletHeader*>(activeApplet);
            if(prev && prev->deinit)
            {
                olearia::CrashGuard::AppletCallScope scope;
                prev->deinit();
            }
            activeApplet          = nullptr;
            uiState.active_header = nullptr;
            ResetAudioGuardrailState();

            char err_buf[32] = {0};
            const OleariaAppletHeader* loaded = appletLoader.LoadFromBuffer(
                g_usb_upload_buf, hot_size, sdramArena, &hostApi, err_buf, sizeof(err_buf));
            if(!loaded)
            {
                loaded               = appletLoader.Load(0, sdramArena, &hostApi, nullptr, 0);
                uiState.active_index = 0;
                uiState.ShowToast(err_buf[0] ? err_buf : "USB load fail");
            }
            else
            {
                safePassthroughMode = false;
                uiState.ShowToast(loaded->meta.name, 1500);
            }

            sceneDeck.ClearAll();
            pendingSceneAdvance = false;
            for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
                ctrlLatched[i] = false;
            activeApplet          = loaded;
            uiState.active_header = loaded;
            ResumeAudioAfterSwap();
            cpuLoad.Reset();
            olearia::Watchdog::Pet();
        }

        // Clear CrashGuard boot-loop counter after 5 s of clean uptime
        if(!cleared_crash_cnt
           && static_cast<int32_t>(System::GetNow() - boot_done_ms)
                  >= static_cast<int32_t>(kHealthyUptimeMs))
        {
            olearia::CrashGuard::NotifyHealthyUptime();
            cleared_crash_cnt = true;
        }

        if(!screenSaverActive)
        {
            bool           enter_sleep = false;
            const uint32_t timeout     = screenSaverTimeOutMs;
            if(timeout > 0)
            {
                ScopedIrqBlocker lock;
                if(!screenSaverActive
                   && static_cast<int32_t>(System::GetNow() - lastUiActivityMs)
                          >= static_cast<int32_t>(timeout))
                {
                    screenSaverActive = true;
                    enter_sleep       = true;
                }
            }

            if(enter_sleep)
            {
                oledCanvas.Fill(false);
                oledCanvas.Update();
            }
            else
            {
                ui.Process();
            }
        }

        if(uiState.requested_rescan)
        {
            uiState.requested_rescan = false;
            PauseAudioForSwap();
            appletLoader.Rescan();
            ResumeAudioAfterSwap();
            uiState.ShowToast(appletLoader.IsSdMounted() ? "SD rescanned" : "No SD card");
        }

        if(uiState.requested_bounce_tape)
        {
            uiState.requested_bounce_tape = false;
            OleariaLivingTapeInfo tape_info{};
            if(!appletLoader.IsSdMounted())
            {
                uiState.ShowToast("No SD card!");
            }
            else if(!livingTape.GetInfo(&tape_info) || tape_info.valid_frames == 0u)
            {
                uiState.ShowToast("Tape empty!");
            }
            else
            {
                const bool prev_frozen = livingTape.IsFrozen();
                livingTape.SetFrozen(true);
                uiState.ShowToast("Bouncing WAV...", 15000);
                ui.Process();

                livingTape.GetInfo(&tape_info);
                char wav_name[20] = {0};
                const bool ok     = appletLoader.BounceLivingTapeToSd(
                    tape_info,
                    static_cast<uint32_t>(sample_rate + 0.5f),
                    wav_name,
                    sizeof(wav_name),
                    &olearia::Watchdog::Pet);
                livingTape.SetFrozen(prev_frozen);

                if(ok)
                {
                    char msg[32] = "Saved ";
                    std::strncat(msg, wav_name, sizeof(msg) - std::strlen(msg) - 1u);
                    uiState.ShowToast(msg, 3000);
                }
                else
                {
                    uiState.ShowToast("Bounce failed!");
                }
            }
        }

        if(uiState.requested_save_ctrl_cal)
        {
            uiState.requested_save_ctrl_cal = false;
            for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
            {
                ctrlMin[i]                    = uiState.ctrl_min[i];
                ctrlMax[i]                    = uiState.ctrl_max[i];
                settings.Data().ctrl_min[i]   = ctrlMin[i];
                settings.Data().ctrl_max[i]   = ctrlMax[i];
            }

            PauseAudioForSwap();
            const bool saved = settings.Save();
            ResumeAudioAfterSwap();
            olearia::Watchdog::Pet();
            uiState.ShowToast(saved ? "Knobs calibrated!" : "Save failed!");
        }

        if(uiState.requested_apply_settings)
        {
            uiState.requested_apply_settings = false;
            screenSaverTimeOutMs             = uiState.screensaver_ms;
            hostGuardrailsEnabled            = uiState.guardrails_enabled;
            settings.Data().screensaver_timeout_ms = uiState.screensaver_ms;
            settings.Data().guardrails_enabled     = uiState.guardrails_enabled ? 1u : 0u;
            settings.Data().tape_ch_mode           = uiState.tape_ch_mode;
            livingTape.SetChannelMode(uiState.tape_ch_mode);
        }

        if(uiState.requested_save_default)
        {
            uiState.requested_save_default = false;
            const size_t save_idx
                = uiState.active_index >= 0 ? static_cast<size_t>(uiState.active_index) : 0;
            const auto& cur = appletLoader.GetEntry(save_idx);
            std::strncpy(settings.Data().default_applet,
                         cur.filename,
                         sizeof(settings.Data().default_applet) - 1);
            settings.Data().default_applet[sizeof(settings.Data().default_applet) - 1] = '\0';
            settings.Data().screensaver_timeout_ms = uiState.screensaver_ms;
            settings.Data().guardrails_enabled     = uiState.guardrails_enabled ? 1u : 0u;
            settings.Data().tape_ch_mode           = uiState.tape_ch_mode;

            PauseAudioForSwap();
            const bool saved = settings.Save();
            ResumeAudioAfterSwap();
            olearia::Watchdog::Pet();
            uiState.ShowToast(saved ? "Saved QSPI!" : "Save failed!");
        }

        if(uiState.requested_toggle_gate_adv)
        {
            uiState.requested_toggle_gate_adv = false;
            sceneDeck.SetGateAdvanceEnabled(!sceneDeck.IsGateAdvanceEnabled());
            uiState.ShowToast(sceneDeck.IsGateAdvanceEnabled() ? "G2 Adv ON" : "G2 Adv OFF");
        }

        if(uiState.requested_capture_scene >= 0)
        {
            const size_t slot = static_cast<size_t>(uiState.requested_capture_scene);
            uiState.requested_capture_scene = -1;
            float snap_ctrl[OLEARIA_NUM_CTRLS];
            for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
                snap_ctrl[i] = ctrlSmoothed[i];
            PauseAudioForSwap();
            const bool ok = sceneDeck.Capture(
                slot, snap_ctrl, const_cast<const OleariaAppletHeader*>(activeApplet));
            ResumeAudioAfterSwap();
            if(ok)
                uiState.ShowToast("Scene saved", 1200);
        }

        if(pendingSceneAdvance)
        {
            pendingSceneAdvance = false;
            const size_t next   = sceneDeck.NextValidScene();
            if(next != sceneDeck.GetActiveIndex() && sceneDeck.IsSlotValid(next))
            {
                uiState.requested_recall_scene = static_cast<int>(next);
            }
        }

        if(uiState.requested_recall_scene >= 0)
        {
            const size_t slot = static_cast<size_t>(uiState.requested_recall_scene);
            uiState.requested_recall_scene = -1;
            float recalled[OLEARIA_NUM_CTRLS];
            PauseAudioForSwap();
            const bool ok = sceneDeck.Recall(
                slot, recalled, const_cast<const OleariaAppletHeader*>(activeApplet));
            if(ok)
            {
                for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
                {
                    ctrlLatched[i]     = true;
                    ctrlLatchVal[i]    = recalled[i];
                    ctrlLatchOrigin[i] = lastRawAdc[i];
                    ctrlSmoothed[i]    = recalled[i];
                }
            }
            ResumeAudioAfterSwap();
            if(ok)
                uiState.ShowToast("Scene loaded", 1200);
        }

        const int req = uiState.requested_applet_index;
        if(req >= 0)
        {
            uiState.requested_applet_index = -1;
            SwitchToApplet(static_cast<size_t>(req), true);
            olearia::Watchdog::Pet();
        }
    }
}
