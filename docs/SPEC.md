# Olearia Host OS & Applet ABI Specification (Draft)

*Status: Working Draft (ABI v1 — `dev` branch)*  
*Target Hardware: Electro-Smith Daisy Patch (STM32H750IB @ 480 MHz, 64 MB SDRAM, 128×64 OLED, MicroSD, QSPI Flash)*  
*Related Docs:* [PROGRESS.md](file:///Users/carlcolglazier/Documents/programs/Olearia/docs/PROGRESS.md) · [DSP_SURVEY.md](file:///Users/carlcolglazier/Documents/programs/Olearia/docs/DSP_SURVEY.md) · [olearia_sdk.h](file:///Users/carlcolglazier/Documents/programs/Olearia/sdk/olearia_sdk.h)

---

## 1. System Overview & Design Principles

Olearia is a bare-metal Eurorack operating system for the Daisy Patch that loads standalone `.olr` DSP applets from MicroSD into isolated SRAM while providing shared real-time infrastructure, persistent audio memory, and hardware ergonomics.

*(Note: This specification supersedes the earlier Dual-Bay `Bay A | Bay B` exploration in [PROGRESS.md](file:///Users/carlcolglazier/Documents/programs/Olearia/docs/PROGRESS.md) in favor of **1 Main `.olr` Applet + Built-In Host Sidecars**.)*

### Core Principles
1. **Fast Boot-to-Sound (< 1 s post-bootloader):** After Daisy Bootloader v6.4 handoff, Olearia restores the last active Rig/Applet and parameters from QSPI immediately, using an `8 MiB` SDRAM Hot Bank for `< 1 ms` applet switches after initial SD scan.
2. **Zero-Menu-Panic Ergonomics:** Daisy Patch has **4 pots + CV (`CTRL 1–4`)**, **1 clickable encoder**, and **17 patch jacks** (`4 IN`, `4 OUT`, `4 CTRL`, `2 GATE IN`, `2 CV OUT`, `1 GATE OUT`, plus TRS MIDI In/Out). Core performance actions must never require deep menus or multi-button chords.
3. **Hardware-Honest `CTRL 1–4` Semantics:** On Daisy Patch, each `CTRL` pot and its CV jack are **analog-summed before a single ADC channel** with no jack-sense pins and no separate pot wiper tap. The Host OS cannot physically distinguish pot movement from external CV motion; features like pickup/toasts and `1V/oct` calibration are designed explicitly around this constraint.
4. **Embrace `IN 1 → IN 2 → IN 3 → IN 4` Cascade Normaling & AC-Coupled Audio I/O:** Audio inputs are hardware-normalled in cascade with no jack-sense pins, and `IN 1–4` / `OUT 1–4` are AC-coupled through the AK4556 codec. Sustained DC CV inputs belong on `CTRL 1–4` (`0–5V`) and `GATE IN 1–2`; true DC CV outputs belong on `CV OUT 1–2` (12-bit DAC, `0–5V`). Applets and Host UI must treat unpatched `IN 3` as an intentional signal mirror of `IN 1` rather than assuming `0 V`.
5. **Strict Licensing & Hardware Fault Isolation:** Host OS (`olearia.bin`) and `sdk/` remain strictly permissive (ISC/MIT). `.olr` applets are standalone statically linked binaries isolated by the Cortex-M7 MPU (`MpuGuard`) and monitored by `CrashGuard` (`InitBackupSram()`, `SCB->SHCSR`, `in_applet_depth` scoping, `SKIP_TIMEOUT` instant reset, and `crash_count >= 2` Safe Passthrough).

---

## 2. Memory & Execution Architecture

### 2.1 TCM, SRAM & Flash Partitioning (`host/STM32H750IB_olearia_host.lds`)
| Region | Base | Size | Owner & Attributes |
| :--- | :--- | :--- | :--- |
| `ITCMRAM` | `0x00000000` | `64 KB` | Host `.itcmram_text` — 0-wait-state Audio ISR hot path (`AudioCallback`, `GenerateUiEvents`, `Clamp01`, `WriteDualDacFast`, `LivingTape::RecordBlockIsr`), copied at boot before `StartAudio()` |
| `DTCMRAM` | `0x20000000` | `128 KB` | Host `.data`, `.bss`, `.dtcmram_bss`, `32 B` MPU `.dtcm_stack_guard`, downward stack (`_estack = 0x20020000`) |
| `SRAM` (AXI SRAM Low) | `0x24000000` | `256 KB` | Host `.isr_vector`, `.text`, `.rodata`, `.axisram_bss` (32 B aligned; SDMMC1 IDMA safe for FatFS/staging) |
| `APPLET_CODE` (AXI SRAM High) | `0x24040000` | `224 KB` | Active `.olr` `.olearia_header`, `.text`, `.rodata`, `.init_array` (MPU `PRIV_RO` + Executable while running) |
| Bootloader Reserved | `0x24078000` | `32 KB` | Reserved for Daisy Bootloader (`0x24078000..0x2407FFFF`, excluded from Applet MPU region via `SRD=0x80`) |
| `RAM_D2_DMA` | `0x30000000` | `32 KB` | Host `.sram1_bss` DMA buffers (MPU Non-Cacheable + `XN`) |
| `APPLET_DATA` (`RAM_D2` High) | `0x30008000` | `256 KB` | Active `.olr` `.data` / `.bss` (MPU Cacheable WB + `XN`) |
| `RAM_D3` | `0x38000000` | `64 KB` | Host `.heap` (physically isolated from `APPLET_DATA`) |
| `BACKUP_SRAM` | `0x38800000` | `4 KB` | Non-cacheable; `daisy::boot_info` (`0x38800000`) & `CrashRecord` (`0x38800100`) |
| `QSPIFLASH` | `0x90000000` | `8 MB` | Low `2 x 4 KB` (`0x90000000` / `0x90001000`): A/B `QspiSettingsStore`; `0x90040000+` (`7936 KB`): Host firmware |

### 2.2 Cortex-M7 Hardware MPU Isolation (`src/host/MpuGuard.hpp`)
`MpuGuard::Init()` layers 5 Olearia regions (Regions 3–7; higher region number wins on overlap) on top of `libDaisy` `System::ConfigureMpu()` Regions 0–2 (`0x30000000` 32 KB Non-Cacheable Host DMA, `0xC0000000` 64 MB Cacheable WB SDRAM, `0x38800000` 4 KB Non-Cacheable `BACKUP_SRAM`):

| MPU Region | Base | Size & Subregion Mask | Access / Cacheability | Purpose |
| :--- | :--- | :--- | :--- | :--- |
| **Region 3** (`kRegionAppletCode`) | `0x24040000` | `256 KB`, `SRD=0x80` (`224 KB` active) | Cacheable WB, Executable; `FULL_ACCESS` during load → `PRIV_RO` when running | Protects loaded `.olr` code & excludes top `32 KB` Daisy Bootloader |
| **Region 4** (`kRegionRamD2All`) | `0x30000000` | `512 KB` | Cacheable WB, `FULL_ACCESS`, **`XN`** | Marks all `RAM_D2` / `APPLET_DATA` non-executable |
| **Region 5** (`kRegionRamD2Dma`) | `0x30000000` | `32 KB` | Non-Cacheable (`TEX=1, S=1`), `FULL_ACCESS`, **`XN`** | Preserves Host DMA buffer non-cacheability over Region 4 |
| **Region 6** (`kRegionLivingTape`) | `0xC0000000` | `32 MB`, `SRD=0xC0` (`24 MiB` active) | Cacheable WB, **`XN`**; `PRIV_RO` during applet `process()`, flipped `FULL_ACCESS` inside Host ISR writes | Prevents runaway applets from corrupting the 24 MiB Living Tape |
| **Region 7** (`kRegionStackGuard`) | `_dtcm_stack_guard` | `32 B` (32-byte aligned) | **`NO_ACCESS`**, **`XN`** | Placed above Host DTCM `.bss` to trap DTCM stack overflows immediately |

### 2.3 Full MPU-Aligned 64 MiB SDRAM Partition (`src/host/SdramArena.hpp`, `src/Olearia.cpp`)
All `64 MiB` (`0xC0000000..0xC3FFFFFF`) of external SDRAM is partitioned at power-of-two/subregion-aligned boundaries:

1. **Living Tape (`0xC0000000..0xC17FFFFF`, `24 MiB`):**
   - **Layout & Capacity:** `LivingTape::Storage` (magic `'OLTP'`) holding **planar** `float ch[4][30 * 48000]` (`1,440,000` frames × 4 channels = `23,040,000 bytes`, 32-byte aligned per channel). Planar layout maximizes cache locality for single-channel scrubbing and chunked SD export.
   - **Channel Assignment (Default):** `OLEARIA_TAPE_MODE_DRY_WET` (`ch[0..1]` = dry `IN 1–2`, `ch[2..3]` = post-guardrail, pre-fade wet `OUT 1–2`), or configurable per-rig to `OLEARIA_TAPE_MODE_QUAD_IN` (`IN 1–4`) or `OLEARIA_TAPE_MODE_QUAD_OUT` (`OUT 1–4`).
   - **Hardware Write-Protection:** Locked `PRIV_RO` via MPU Region 6 whenever an applet runs; `LivingTape::RecordBlockIsr()` (in `ITCMRAM`) briefly toggles `SetLivingTapeWritableIsr(true)` (~20 ns) to record each block and locks RO immediately afterward.
   - **Lifecycle & Auto-Hold:**
     - **Never wiped** across normal `.olr` switches. Note: `CrashGuard` resets (`NVIC_SystemReset()`) halt SDRAM refresh, so `LivingTape::Init()` validates the `'OLTP'` magic and bounds on boot before preserving or clearing.
     - **Auto-Hold on Menu Open:** `BrowserPage` calls `EnterMenuAutoHold()` on open and `ExitMenuAutoHold()` on close, restoring the prior frozen/recording state.
     - **Host Bounce to SD:** Exports to FAT32 `0:/captures/take_NNN.wav` via chunked main-loop writes while forcing `frozen = true` to avoid write-head tearing. *(Requires FAT32 MicroSD; `_FS_EXFAT = 0`.)*
2. **Host `.olr` Hot Bank (`0xC1800000..0xC1FFFFFF`, `8 MiB`):**
   - `AppletLoader::SetHotBank()` caches validated `.olr` binaries (32-byte aligned) in SDRAM after first read so subsequent switches load in `< 1 ms` (`~100 us` memcpy + cache clean/invalidate) without SD I/O. Also serves as bounce staging memory, and its top `512 KB` stages incoming USB-CDC `.olr` hot-uploads for `UsbService` (**0 extra bytes** of DTCM/SRAM/ITCMRAM).
3. **Per-Applet Scratch Arena (`0xC2000000..0xC3FFFFFF`, `32 MiB`):**
   - Exposed via `host->sdram_alloc(bytes, align)` (`SdramArena`).
   - Bump allocator reset before every `init()`, zeroing allocated blocks and enforcing minimum 32-byte alignment for Cortex-M7 D-Cache line safety.

### 2.4 IRQ Priorities & Threading Contract
- **Interrupt Priority Hierarchy (`ConfigureIrqPriorities()`):**
  - Audio SAI1/SAI2 DMA (`DMA1_Stream0/1/3/4_IRQn`): `(1, 0)` (highest real-time priority)
  - `ADC1` DMA (`DMA1_Stream2_IRQn`): `(2, 0)`
  - UART MIDI DMA / IRQ (`DMA1_Stream5_IRQn`, `DMA2_Stream4_IRQn`, `USART1_IRQn`): `(3, 0)`
  - SPI OLED DMA / IRQ (`DMA2_Stream2_IRQn`, `DMA2_Stream3_IRQn`, `SPI1_IRQn`): `(4, 0)`
  - `SDMMC1_IRQn`: `(5, 0)` (explicitly lowered below `libDaisy`'s `(0, 0)` default so SD transfers never preempt the `0.333 ms` audio ISR).
- **Execution Contexts:**
  - `process(OleariaAudioFrame*)`: **Audio ISR** (`16` samples / `0.333 ms` @ 48 kHz; `size <= OLEARIA_MAX_BLOCK_SIZE (48)`). Must be deterministic, lock-free, zero-heap, with no SD/QSPI/OLED calls.
  - `init()`, `deinit()`, `draw()`, `on_encoder()`, `save_state()`, `load_state()`: **Main Loop** only. Never races with `process()` during applet swaps.

---

## 3. Real-Time & Audio Safety Guarantees

1. **Cortex-M7 FPU Denormal Protection:** Host sets `FPU->FPDSCR` (`FZ | DN`) at boot **and** enforces `FPSCR` (`FZ | DN`) on entry to `AudioCallback()`, preventing subnormal CPU spikes in IIR/reverb tails.
2. **Zero-Heap Runtime & ELF Static Gatekeeper (`sdk/applet.mk`, `sdk/olearia_pack.py`):**
   - `sdk/olearia_applet_rt.c` provides ISR-safe `rand()`/`srand()` (preventing newlib `malloc(24)` on first call).
   - `sdk/applet.mk` builds with `-fno-exceptions -fno-rtti -fno-unwind-tables -fno-threadsafe-statics -fno-use-cxa-atexit`, `-fstack-usage`, and link-time heap trapping (`-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free -Wl,--wrap=_sbrk` with no `__wrap_*` implementations, causing a link error on any heap reference).
   - `sdk/applet.mk` invokes `olearia_pack.py` with `--elf ... --su-dir ...` as an ELF static gatekeeper to inspect `.su` stack-usage budgets and verify forbidden symbols/bounds before emitting the final CRC-protected `.olr`.
   - `USE_DAISYSP_LGPL := 1` in `sdk/applet.mk` opts an individual `.olr` applet into `libdaisysp-lgpl.a` (`MoogLadder`, `ReverbSc`, etc.) while keeping the Host OS and `sdk/` strictly ISC/MIT.
3. **Single-Stage `CtrlConditioner` (`AudioCallback()`):** Host calls `patch.ProcessDigitalControls()` (not `ProcessAllControls()`) and reads raw ADC directly (`1.0f - patch.controls[i].GetRawFloat()`), eliminating double-smoothing between `libDaisy` and the Host OS:
   - `OLEARIA_CTRL_SMOOTH`: single-stage 1-pole LPF (`coeff = 0.25f`, ~1.3 ms @ 3 kHz block rate).
   - `OLEARIA_CTRL_RAW_CV` / `OLEARIA_CTRL_1VOCT`: unsmoothed block-rate ADC.
   - Host pre-computes `ctrl_val[4]` via `olearia_sdk::MapParamValue(meta.params[i], ctrl_norm[i])`.
4. **Atomic Dual 12-bit DAC CV Output:** `main()` initializes DAC channels ONE & TWO once via HAL; the Audio ISR updates both channels simultaneously with zero skew via a single 32-bit register write `DAC1->DHR12RD = (d2 << 16u) | d1` (`WriteDualDacFast()`).
5. **Host Output Guardrails & `OLEARIA_FLAG_DISABLE_GUARDRAILS`:**
   - **Pre-Clear Outputs:** Host zeroes `out[0..3]` before every `app->process(&frame)` call so stereo applets never leak stale DMA buffer audio onto `OUT 3–4`.
   - **Post-Process Safety:** By default, Host scrubs `NaN`/`Inf` to `0.0f`, applies a `~5 Hz` DC blocker (`kDcR = 0.999345f`), and applies a fast rational soft-clipper (`ax > 0.75f ? y / (1.0f + 0.25f * (ax - 0.75f)) : y`). Applets that emit precision DC/CV-coupled audio signals can set `OLEARIA_FLAG_DISABLE_GUARDRAILS` (or the user can toggle Host guardrails globally in QSPI settings) to bypass DC blocking and soft-clipping while keeping `NaN`/`Inf` scrubbing active.
6. **Click-Free Transitions (`fade-out → silent gap → fade-in`):** Because `.olr` applets share SRAM (`0x24040000` / `0x30008000`), applet switches perform a `15 ms` (`45` blocks @ 3 kHz) fade-out, pause audio during load/`init()`/QSPI save, reset guardrail state, and perform a `15 ms` fade-in.
7. **D-Cache / I-Cache Coherency:** `AppletLoader::Load()` cleans D-Cache for `0x24040000` (`code_size`) and `0x30008000` (`data+bss`) and invalidates I-Cache before unlocking execution via `MpuGuard::SetAppletCodeWritable(false)`.

---

## 4. C ABI Specification (`OLEARIA_ABI_VERSION = 1`)

All ABI types in [olearia_sdk.h](file:///Users/carlcolglazier/Documents/programs/Olearia/sdk/olearia_sdk.h) use fixed-width integers and explicitly avoid C `enum` types across the binary boundary, guaranteeing identical struct layout on 32-bit ARM and 64-bit desktop tools.

### 4.1 Declarative Parameter & Control Schema (`OleariaParamDesc`)
Each `CTRL 1–4` channel is described by a `28-byte` (4-byte aligned) `OleariaParamDesc` struct:
```c
typedef struct {
    char    name[12];
    uint8_t mode;        /* OLEARIA_CTRL_SMOOTH (0), OLEARIA_CTRL_RAW_CV (1), OLEARIA_CTRL_1VOCT (2) */
    uint8_t curve;       /* OLEARIA_CURVE_LINEAR (0), EXP (1), BIPOLAR (2), STEPPED (3) */
    uint8_t unit;        /* OLEARIA_UNIT_NONE (0), PCT (1), HZ (2), MS (3), SEC (4), DB (5), SEMI (6), STEP (7) */
    uint8_t steps;       /* Used when curve == OLEARIA_CURVE_STEPPED */
    float   min_val;
    float   max_val;
    float   default_val; /* Normalized 0..1 default */
} OleariaParamDesc;
```
- `OLEARIA_CTRL_RAW_CV` is **block-rate** (`3 kHz` @ 16 samples), not audio-rate.
- `OLEARIA_CTRL_1VOCT` requires the physical pot to be parked CCW (0%) because pot+CV are analog-summed.

### 4.2 Audio Frame, Telemetry, Clock & MIDI (`OleariaAudioFrame`)
- `in[4][size]` and `out[4][size]` **do not alias** (`out` is pre-zeroed).
- `ctrl[4]`: conditioned normalized `0..1` control values per `param.mode`.
- `ctrl_val[4]`: pre-mapped values computed by the Host via `param.curve`, `min_val`, `max_val`, and `steps`.
- `in_env[4]`: Host linear peak follower (`~1 ms` attack / `~50 ms` release, clamped `0..1`).
- `in_trig[4]`: Rising transient trigger (`> 0.20f` armed, `< 0.08f` re-arm, `10 ms` holdoff; reflects `IN 1→2→3→4` cascade when unpatched).
- `OleariaClock`: `{ float bpm; float phase; uint8_t running; uint8_t tick_quarter; uint8_t tick_16th; uint8_t reset_trig; }` (block-level accuracy).
- `OleariaMidiEvent`: `{ uint8_t status; uint8_t data1; uint8_t data2; uint8_t _pad; }` (3-byte unpacked short messages from TRS UART MIDI or USB-CDC test injection, SysEx excluded, valid only during `process()`).
- Outputs & Jack-Sense: `float cv_out[2]` (`0..1` → `0..5V` via atomic `DAC1->DHR12RD`), `uint8_t gate_out`, and Host-populated `uint8_t in_patched_mask` (bit `k` = 1 when `IN k+1` carries a signal independent of `IN k` rather than the PCB 0-lag cascade normal).

### 4.3 Host Services (`OleariaHostApi`)
- **Allocator:** `void* (*sdram_alloc)(size_t bytes, size_t align);` (32 MiB scratch arena, 32-byte minimum alignment, reset per `init()`).
- **OLED Primitives (`draw()` only):** `oled_clear`, `oled_pixel`, `oled_line`, `oled_rect`, `oled_text` (font passed as `int`: `OLEARIA_FONT_SMALL=0`, `MEDIUM=1`, `LARGE=2`).
- **Telemetry:** `float (*get_cpu_load)(void);`, `uint32_t (*get_time_ms)(void);`.
- **Living Tape:** `bool (*get_living_tape)(OleariaLivingTapeInfo* out_info);` (read-only `const float* const* channels`, `capacity_frames`, `valid_frames`, `write_head`, `ch_mode`, `frozen`).
- **SD Asset Loader (Main-Loop Only — returns `0` if called from ISR or path contains `..`):**
  - `size_t (*load_file)(const char* path, void* dst, size_t max_bytes);` (normalizes paths to `0:/...`).
- **Pitch Helper:** `float (*voct_to_hz)(float norm01);` (uses QSPI-calibrated `voct_scale` / `voct_offset` with C1 = `32.7032 Hz` at 0V).
- **Versioned Blackboard (Seqlock):** `bool (*read_blackboard)(OleariaBlackboard* out_bb);` / `void (*write_blackboard)(const OleariaBlackboard* bb);` (`seq`, `schema_version`, `root_hz`, `bpm`, `scale_hash`, `valid`).
- **ABI Extension Slots:** `void* reserved[4];` reserved for v1.1+ (`load_wav_sdram`, `load_scale`, `quantize_norm_voct`).

### 4.4 Binary Prefix, Metadata & `MetaBuilder` (`OleariaAppletHeader`)
Every `.olr` binary starts at byte 0 with `OleariaAppletHeader` (**388 bytes** on ARM32, compile-time verified by `_Static_assert` / `static_assert`):
- **`OleariaBinaryPrefix` (`56 bytes`):** `magic` (`0x41524C4F` `'OLRA'`), `abi_version` (`1`), `header_size` (`388`), `payload_size`, `crc32` (covering offset `20` onward), `code_base`, `code_size`, `data_load_offset`, `data_start`, `data_end`, `bss_start`, `bss_end`, `init_array_start`, `init_array_end`.
- **`OleariaAppletMeta` (`304 bytes`):** `char name[24]`, `char author[24]`, `OleariaParamDesc params[4]`, `uint32_t jack_mask`, `uint32_t applet_flags`, `char jack_labels[17][8]` (indexed `0..3` IN, `4..7` OUT, `8..11` CTRL, `12..13` GATE IN, `14..15` CV OUT, `16` GATE OUT).
  - Capability flags: `OLEARIA_FLAG_OWNS_CV_OUT_1`, `OLEARIA_FLAG_OWNS_CV_OUT_2`, `OLEARIA_FLAG_OWNS_GATE_OUT`, `OLEARIA_FLAG_USES_LIVING_TAPE`, `OLEARIA_FLAG_ALLOW_HOST_BAR`, `OLEARIA_FLAG_CASCADE_AWARE`, `OLEARIA_FLAG_DISABLE_GUARDRAILS`.
- **7 Callbacks (`28 bytes` on ARM32):** `init`, `process`, `draw`, `on_encoder`, `deinit`, `save_state`, `load_state`.
- **C++ Ergonomics (`sdk/olearia_applet.hpp`):** `olearia_sdk::MetaBuilder` constructs `OleariaAppletMeta` at compile time (`constexpr`) with zero runtime init, and `OLEARIA_DEFINE_APPLET(META_EXPR, INIT, PROC, DRAW, ENC, DEINIT, SAVE, LOAD)` emits `.olearia_header` (bare-metal) or `olearia_get_applet_header()` (`OLEARIA_SIM_HOST`). `OLEARIA_EXPORT_APPLET(...)` remains available as a minimal shorthand wrapper.

---

## 5. Execution Topologies

### 5.1 Main `.olr` Applet + Built-In Host Sidecars (`src/host/HostSidecars.hpp`)
1 Main `.olr` applet owns `IN/OUT 1–4` and `CTRL 1–4`, paired with built-in **Host Sidecars**:
- **Implemented Sidecars (`HostSidecars`):** Block-rate `MasterClock` (`20–300 BPM`, generating `OleariaClock` quarter/16th/reset ticks) plus a triangle LFO (`0.01–20 Hz`) and stepped LFSR S&H (clocked on 16th-note ticks) with internal bipolar attenuverter modulation (`[-1..+1]`) onto `CTRL 1–4`.
- **Planned / Future Sidecars:** 1V/oct Quantizer and Background Chromatic Tuner (main-loop decimated).
- **Jack & Internal CTRL Routing:** `OLEARIA_FLAG_OWNS_CV_OUT_1`, `OLEARIA_FLAG_OWNS_CV_OUT_2`, and `OLEARIA_FLAG_OWNS_GATE_OUT` grant default hardware jack ownership to the applet; users can override per-jack to a Sidecar or route the Host Sidecar LFO internally to modulate `CTRL 1–4` without external patch cables (via `SceneSidecarPage`).
- **OLED Bar Contract:** Custom `draw()` applets own all `128×64` pixels by default; applets setting `OLEARIA_FLAG_ALLOW_HOST_BAR` reserve the top `11 px` (`DrawHostTopBar`) for Host title/CPU/status overlays.

### 5.2 Same-Applet Scene Deck (`src/host/SceneDeck.hpp`)
- Stores up to **4 snapshots** (`ctrl[4]` + optional `save_state()` / `load_state()` blob up to `kMaxStateSize = 1024 B`).
- When `GATE IN 2` is assigned to Scene Advance, the Host **masks** `frame->gate_in[1]` and `frame->gate_trig[1]` to `0` so the applet never double-triggers.

---

## 6. Hardware UX, Persistence & Crash Recovery

### 6.1 Single-Encoder State Machine (`HudPage`, `BrowserPage`)
| Gesture | Owner | Behavior |
| :--- | :--- | :--- |
| **Long-Press (Retrigger)** | **Host OS (Always)** | Opens Host Browser (`BrowserPage`); auto-holds Living Tape while open. |
| **Short-Click** | **Applet** (if `on_encoder != NULL`) | Sends `on_encoder(0, true)`. If `on_encoder == NULL`, opens Host Browser (Jack Map X-Ray is selectable at the top of the menu). |
| **Turn** | **Applet** (if `on_encoder != NULL`) | Sends `on_encoder(delta, false)`. If `on_encoder == NULL`, opens Host Browser. |

- **Default HUD (`HudPage`):** Displays applet name + CPU% top bar, 4 parameter bars (`x=44..93`) with formatted unit readouts (`%`, `Hz`/`k`, `ms`, `s`, `dB`, `st`, `#`), gate indicators (`G1`, `G2`, `GO`), Living Tape status (`TP:R` / `TP:H`), and `[INT]`/`[SD]` badge.
- **Host Menu Sub-Pages (`src/host/OleariaUi.hpp`):**
  - `SceneSidecarPage` (`[Scenes & Mod]`): Capture/recall Scenes 1–4, toggle `GATE IN 2` Scene Advance, and edit `BPM` and `LFO>C1..C4` bipolar attenuverter depths inline.
  - `SettingsPage` (`[Settings]`): Configure screensaver timeout (`OFF / 15s / 30s / 60s / 5m`), output guardrails toggle, Living Tape channel mode (`DRY+WET` / `QUAD IN`), and `[Save to QSPI]`.
- **Jack Map X-Ray (3-Page Encoder-Scrollable View across all 17 Jacks):**
  - **Page `1/3` (`AUDIO`):** `IN 1–4` and `OUT 1–4` labels alongside live cascade jack-sense tags (`*` = `IN 1` active, `P` = independent patched cable, `=` = hardware cascade normal).
  - **Page `2/3` (`CV IN`):** `CTRL 1–4` CV inputs (auto-derived from `OLEARIA_JACK_CTRL1..4` or `params[0..3].name`), conditioning badges (`V` = `1V/Oct`, `R` = `Raw CV`, `~` = active Host LFO attenuverter), live knob+CV sum bars, and formatted parameter readouts.
  - **Page `3/3` (`GT/CV`):** `GATE IN 1–2` (showing `"SceneAdv"` when Host `G2 Adv` is active), `CV OUT 1–2` (with live `0.0V–5.0V` voltmeter readouts and `"HostLFO"` / `"HostS&H"` fallbacks when unclaimed), and `GATE OUT` (`"HostClk"` fallback when unclaimed). Turning the encoder cycles pages `1/3 ↔ 2/3 ↔ 3/3`; short-click returns directly to the HUD.

### 6.2 Soft-Takeover (Pickup) & Toasts
- Pickup mode and parameter toasts apply **only** to `OLEARIA_CTRL_SMOOTH` channels when a Rig/Scene loads (disabled on `RAW_CV` and `1VOCT` channels so external CV never triggers false pickup unlocks or toast spam).
- On scene recall, `src/Olearia.cpp` latches a **3%** physical knob soft-takeover pickup window before physical movement overrides the recalled scene value.
- Un-picked-up channels show `▲`/`▼` arrows on the Host HUD.

### 6.3 Power-Loss Atomic 2-Sector A/B QSPI Store (`src/host/QspiSettings.hpp`)
- `QspiSettingsStore` alternates writes between two `4 KB` sectors in the reserved low QSPI area (`< 0x40000`):
  - **Sector A:** offset `0x0000` (`0x90000000`)
  - **Sector B:** offset `0x1000` (`0x90001000`)
- Each `Record` contains `{ magic = 'OLST', version = 1, size, seq, crc32, OleariaSettingsData payload }` (`default_applet`, `screensaver_timeout_ms`, `guardrails_enabled`, `tape_ch_mode`, `voct_scale[4]`, `voct_offset[4]`).
- `ReadAndValidate()` explicitly invalidates the Cortex-M7 D-Cache (`SCB_InvalidateDCache_by_Addr`) before reading memory-mapped QSPI and selects the valid sector with the highest `seq`.
- `Save()` erases and programs only the **inactive** sector with `active_seq_ + 1` while audio is paused, ensuring power loss mid-erase never corrupts the previous valid configuration. Explicit-save-only policy protects `IS25LP064A` flash endurance.
- Compiled under `#if defined(OLEARIA_HOST_TEST)` with a fake-flash backend for desktop A/B ping-pong & CRC-32 failover unit testing (`make test-host`).

### 6.4 `CrashGuard` Instant Recovery & Boot-Loop Protection (`src/host/CrashGuard.{hpp,cpp}`)
- `CrashGuard::InitAndCheckCrash()` explicitly calls `daisy::System::InitBackupSram()` and enables `SCB->SHCSR` (`MEMFAULTENA | BUSFAULTENA | USGFAULTENA`).
- Wraps `HardFault_Handler` (`-Wl,--wrap=HardFault_Handler`) plus `MemManage_Handler`, `BusFault_Handler`, and `UsageFault_Handler` through `FaultTrampoline` (MSP/PSP stack-frame extraction of `LR`/`PC` + `CFSR`/`HFSR`/`MMFAR`/`BFAR`) into `CrashRecord` at `0x38800100`.
- `CrashGuard::AppletCallScope` increments/decrements `in_applet_depth` around `.init_array`, `init()`, `process()`, `draw()`, `on_encoder()`, and `deinit()` so faults inside an applet record `STATE_CRASHED` while Host faults record `STATE_HOST_CRASH`.
- Sets `daisy::boot_info.status = daisy::System::BootInfo::Type::SKIP_TIMEOUT` before `NVIC_SystemReset()`, bypassing the 2-second Daisy Bootloader grace delay for **instant (`~100 ms`) recovery**.
- `crash_count` persists across recovery reboots until `NotifyHealthyUptime()` clears it after `5 s` (`kHealthyUptimeMs = 5000`) of clean audio uptime; if `crash_count >= 2`, `main()` boots into `SafePassthrough` (`Safe Thru` zero-DSP passthrough) to break boot loops.
- **Offline Fault Decoder (`tools/crash_decode.py`):** Decodes `CrashRecord` `CFSR`/`HFSR` bits, classifies `HOST` vs `APPLET` faults, and symbolizes `PC`/`LR` via `arm-none-eabi-addr2line`.

### 6.5 Independent Hardware Watchdog (`src/host/Watchdog.hpp`)
- Uses STM32H750 **`IWDG1`** (~`2 s` timeout on `~32 kHz` LSI / 64 prescaler, `RLR = 1000`), automatically frozen while halted under SWD/JTAG (`DBGMCU_APB4FZ1_DBG_IWDG1`).
- Forces a clean hardware reset if an MPU Region 7 DTCM stack overflow escalates to a lockup or an applet hangs the audio/main loop.
- `WasWatchdogReset()` checks and clears `RCC_RSR_IWDG1RSTF` on boot so the Host can surface a `"WDT reset!"` toast.

---

## 7. Desktop Simulator (`tools/olearia_sim`) Parity

- **Auto-Discovering 6-Scenario Testbench:** Automatically discovers all `applets/*` (`chaos`, `noise`, `reverb`, `scope`, `tape_delay`, `tape_grain`, `turing_euclid`) and exercises 6 verification scenarios per applet (validating `OLEARIA_DEFINE_APPLET` metadata, `ctrl` / `ctrl_val` mapping, `IN 1→2→3→4` cascade normaling, variable block sizes `1..48`, gate/encoder interaction, and `NaN`/denormal/`±5.0` stress resilience).
- **Real Bitmap Font `.pgm` OLED Renders:** Renders `oled_text()` using real bitmap font glyphs into `128×64` `.pgm` image snapshots for visual inspection alongside pixel-count assertions.
- **Optional `.wav` Audio Output & Health Audit (`make sim-wav`):** Supports exporting processed test audio to `.wav` files; `tools/sim_wav_audit.py` renders all `build/sim/sim_*` targets in CI and fails on silence, high DC (`> 0.08`), or clipping.
- **Host Unit Tests (`make test-host`):** Runs desktop unit tests (`tools/host_tests/`) covering `SceneDeck`, `HostSidecars`, `QspiSettingsStore` A/B failover, `CascadeSense`, `WavBounce`, `UsbProtocol`, and `UsbService`.
- **Hardware Memory & Timing Parity:** Models the `32 MiB` scratch arena + persistent `24 MiB` Living Tape across reloads, `0.333 ms` fractional time accumulation per 16-sample block @ 48 kHz, and `verify_olr` wire-header (`388 B`) + Thumb-bit + CRC-32 checks.

---

## 8. Porting & Ecosystem Tooling

- **Per-Applet `USE_DAISYSP_LGPL := 1`:** Supported in `sdk/applet.mk` to opt individual `.olr` applets into `libdaisysp-lgpl.a` (`MoogLadder`, `ReverbSc`, etc.) while keeping the Host OS and `sdk/` strictly ISC/MIT.
- **DSP Scope Boundary:** Keep specialized engines (STFT/FFT, modal banks, granular) inside individual `.olr` applets rather than `OleariaHostApi`.
- **Distribution:** Ship a ready-to-copy `/applets/*.olr` pack alongside `olearia.bin` in releases.

---

## 9. USB-CDC Protocol & Bench Instrumentation (`UsbService`)

To enable `< 1 s` `.olr` hot-uploading, live `128×64` OLED screenshot capture, synthetic MIDI bench testing, and fault/status inspection over USB without entering DFU, Olearia defines a zero-heap, little-endian framed binary protocol (`src/host/UsbProtocol.hpp`, `src/host/UsbService.hpp`):

- **Wire Frame:** `['O', 'U', cmd(u8), seq(u8), len(u16), payload[0..512], crc32(u32)]`, where `crc32` is IEEE CRC-32 (reusing `Crc32.hpp`) over `[cmd..payload]`.
- **Commands (`UsbProto::Cmd`):**
  - `CMD_PING (0x01)` → protocol version
  - `CMD_STATUS (0x02)` → `cpu_pct`, `active_index`, flags (`sd_mounted`, `safe_mode`, `tape_frozen`), `in_patched_mask`
  - `CMD_GET_CRASH (0x03)` → `CrashRecord` snapshot (`CFSR`, `HFSR`, `MMFAR`, `BFAR`, `PC`, `LR`, `crash_count`, `applet_name[32]`)
  - `CMD_GET_OLED (0x04)` → returns 512-byte half (`0` = top `y=0..31`, `1` = bottom `y=32..63`) of the live `128×64` 1-bit `MirroredOledCanvas` framebuffer
  - `CMD_INJECT_MIDI (0x05)` → injects 1..N 3-byte MIDI messages directly into the Host MIDI SPSC queue & `HostSidecars` clock sync
  - `CMD_UI_INPUT (0x06)` → injects virtual encoder turns, short click, and 600 ms long-press events (waking screensaver)
  - `CMD_SET_IO (0x07)` → overrides/pulses virtual `CTRL 1–4` (`0..1`) and `GATE IN 1–2`, with automatic physical-pot takeover (`>4%` movement)
  - `CMD_HOST_ACTION (0x08)` / `CMD_LIST_APPLETS (0x09)` → enumerates installed built-in/SD applets and executes direct applet switches, Jack Map page selection, SD rescans, scene capture/recall, and Living Tape freeze/mode control
  - `CMD_TELEMETRY (0x0A)` → returns 134-byte real-time telemetry (`avg` + worst-case `max` block CPU permille, `CTRL` raw/conditioned/mapped floats, `IN 1–4` envelopes, `OUT 1–4` peaks, `CV OUT 1–2` volts, gate states, `in_patched_mask`, `BPM`, MIDI RX count + last event)
  - `CMD_READ_TAPE (0x0B)` → streams chronological 4-channel 48 kHz 16-bit PCM chunks directly from Living Tape SDRAM
  - `CMD_SET_STIMULUS (0x0C)` → injects deterministic input audio (`SILENCE`, `IMPULSE`, `SINE`, `NOISE` + cascade/quadrature modes) for closed-loop silicon DSP benchmarking (`--bench`)
  - `CMD_VOCT_CAL (0x0D)` → drives exact 12-bit `CV OUT 1` test voltages and commits per-channel `voct_scale[4]` / `voct_offset[4]` to atomic A/B QSPI for 1-cable `1V/Oct` self-calibration (`--calibrate-voct`)
  - `CMD_DRAIN_MIDI (0x0E)` → drains timestamped TRS/USB MIDI tap ring buffer for live message sniffing and 24-PPQN clock jitter analysis (`--midi-monitor`)
  - `CMD_UPLOAD_BEGIN (0x10)` / `CMD_UPLOAD_CHUNK (0x11)` / `CMD_UPLOAD_END (0x12)` → chunked transfer with full-image CRC-32 check into the top `512 KB` of the SDRAM Hot Bank
  - `CMD_RUN_HOT (0x13)` → flags `main()` to load and run the staged `.olr`
  - `CMD_SAVE_SD (0x14)` / `CMD_DELETE_SD (0x15)` → validates and writes/prunes `.olr` files directly on `0:/applets/` via IDMA-safe AXI SRAM chunks (`make sync-sd` / `--sync-sd`)
  - Responses: `RESP_OK (0x80)` / `RESP_ERR (0x81)` (`BAD_CMD`, `BAD_STATE`, `TOO_LARGE`, `BAD_CRC`, `BAD_LEN`)
- **Desktop CLI & HIL Runner (`tools/olearia_usb.py`):** Supports `--ping`, `--status`, `--telemetry`, `--list`, `--select`, `--jack-map`, `--enc`/`--click`/`--long-press`, `--set-ctrl`/`--gate`/`--clear-io`, `--sync-sd` (`make sync-sd`), `--bench`, `--calibrate-voct`/`--get-voct-cal`, `--midi-monitor`, `--crash`, `--oled snap.pgm`, `--oled-ascii`, `--midi`, `--midi-clock BPM`, `--capture-wav out.wav`, `--upload`, `--hil-test` (`make hil-test`), and stdlib-only `--loopback`.
