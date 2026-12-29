# Olearia — Progress & Modular Design Notes

*Last updated: 2026-12-29*

---

## 1. Current State & Milestones

### Committed (`ccc979d` on `master`)
- Updated submodules to latest upstream Daisy libraries:
  - `lib/libDaisy` → `v9.0.0` (`08087203`)
  - `lib/DaisySP` → latest `master` (`2c72eaf`)
- Updated `.gitmodules` to `https://github.com/daisyaudio/{libDaisy,DaisySP}.git`.
- Modernized `Dockerfile`, `.vscode/c_cpp_properties.json`, `src/ringverb/`, `src/UIHardware.h`, and `src/util.{hpp,cpp}` (zero-heap `const char*`, `powf`).
- Verified native macOS Apple Silicon ARM toolchain (`/opt/homebrew/bin/arm-none-eabi-gcc` 16.2.1, `dfu-util`, `cmake`).

### Committed on `dev` (`1442bf2`, `d17cf2e`, `b256088`; `master` reset to `ccc979d`)
- **Host OS Upgrades (since `b256088`):**
  - `src/host/SceneDeck.hpp`: 4-snapshot Scene Deck (`ctrl[4]` + optional `save_state`/`load_state` blob up to `1024 B`, `GATE IN 2` mask flag) with 3% physical knob soft-takeover pickup in `src/Olearia.cpp`.
  - `src/host/HostSidecars.hpp`: Block-rate `MasterClock` (`OleariaClock`) + triangle LFO/S&H with internal bipolar attenuverter modulation onto `CTRL 1–4`.
  - `src/host/OleariaUi.hpp`: Added `SceneSidecarPage` (`[Scenes & Mod]`) for scene capture/recall, `GATE IN 2` advance toggle, `BPM`, and `LFO>C1..C4` modulation depths.
  - `src/host/Watchdog.hpp`: STM32H750 `IWDG1` independent watchdog (~2 s timeout on LSI, debugger-freeze enabled, `RCC->RSR` reset detection with `"WDT reset!"` toast).
  - `sdk/olearia_patch_compat.hpp`: Header-only `PatchCompat` shim mapping common `libDaisy` `DaisyPatch` idioms onto `OleariaAudioFrame`/`OleariaHostApi`, demonstrated by `applets/compat_trem/`.
  - `tools/host_tests/` (`make test-host`) & `tools/crash_decode.py` (`CrashRecord` → `arm-none-eabi-addr2line` decoder).
  - 3 signature `.olr` applets (`applets/chaos/`, `applets/tape_delay/`, `applets/tape_grain/`) plus `applets/compat_trem/` — 7 total `.olr` applets passing ELF gatekeeper, 6-scenario simulator, and `verify_olr`.
  - `.github/workflows/arm.yml`: runs `make test-host` and triggers on both `master` and `dev`.
- **ABI v1 Declarative Parameter & Metadata Schema (`sdk/olearia_sdk.h`, `sdk/olearia_applet.hpp`):**
  - Replaced plain parameter label strings with `OleariaParamDesc` (`28 B`: `name`, `mode`, `curve`, `unit`, `steps`, `min_val`, `max_val`, `default_val`) and Host-pre-mapped `ctrl_val[4]` in `OleariaAudioFrame`.
  - Fixed-width 388-byte ARM32 `OleariaAppletHeader` (`56 B` `OleariaBinaryPrefix` + `304 B` `OleariaAppletMeta` + 7 callbacks including `save_state`/`load_state`, zero C `enum` types across the ABI boundary, compile-time `_Static_assert` checks).
  - Added `constexpr` `olearia_sdk::MetaBuilder` + `OLEARIA_DEFINE_APPLET` (with `OLEARIA_EXPORT_APPLET` wrapper), `OleariaClock`, `OleariaMidiEvent`, seqlock `OleariaBlackboard`, `ReadTapeInterpolated()`, and `OLEARIA_FLAG_DISABLE_GUARDRAILS`.
- **Hardware Isolation, `ITCMRAM` Hot Path & 64 MiB SDRAM Partition (`host/STM32H750IB_olearia_host.lds`, `src/host/{MpuGuard,SdramArena,LivingTape,AppletLoader}.hpp`):**
  - Mapped `64 KB` `ITCMRAM` (`0x00000000`) for 0-wait-state `.itcmram_text` execution (`AudioCallback`, `GenerateUiEvents`, `WriteDualDacFast`, `LivingTape::RecordBlockIsr`).
  - Configured 5 Cortex-M7 MPU isolation regions (`MpuGuard`, Regions 3–7): RO Applet Code (`0x24040000`, `224 KB`, excluding top `32 KB` Daisy Bootloader), `XN` `RAM_D2`, preserved Non-Cacheable `32 KB` Host DMA, RO `24 MiB` Living Tape during applet `process()`, and `32 B` `NO_ACCESS` DTCM stack guard.
  - Partitioned all `64 MiB` SDRAM (`SdramMap`): `24 MiB` persistent Living Tape (`0xC0000000`), `8 MiB` `.olr` Hot Bank (`0xC1800000`) for instant cached switching, and `32 MiB` per-applet Scratch Arena (`0xC2000000`).
- **Runtime Hardening, Persistence & Shared DSP (`CrashGuard`, `QspiSettingsStore`, `OleariaUi`, `ReverbCore`, `Olearia.cpp`):**
  - `CrashGuard`: added `System::InitBackupSram()`, enabled `SCB->SHCSR` (`MEM|BUS|USGFAULTENA`), `in_applet_depth` `AppletCallScope` attribution, `SKIP_TIMEOUT` instant recovery (`~100 ms`), and `crash_count >= 2` `SafePassthrough` boot-loop protection (`5 s` healthy uptime reset).
  - `QspiSettingsStore`: power-loss atomic 2-sector A/B ping-pong QSPI store (`0x90000000` / `0x90001000`) with `SCB_InvalidateDCache_by_Addr`, `seq` counter, and CRC-32.
  - Audio ISR upgrades: single-stage `CtrlConditioner` (direct raw ADC read avoiding `libDaisy` double-smoothing), atomic `DAC1->DHR12RD` dual CV write, and explicit NVIC IRQ priority hierarchy (`Audio 1,0` > `ADC 2,0` > `MIDI 3,0` > `OLED 4,0` > `SDMMC1 5,0`).
  - Extracted shared `olearia_dsp::ReverbCore` (`src/host/ReverbCore.hpp`) used by `BuiltinReverb` (eliminating duplicate Reverb DSP between Host fallback and `reverb.olr`), and upgraded `HudPage` with formatted unit readouts, Living Tape badge, and Jack Map X-Ray.
- **ELF Static Gatekeeper & Per-Applet LGPL Support (`sdk/applet.mk`, `sdk/olearia_pack.py`):**
  - Added link-time heap trap (`--wrap=malloc/calloc/realloc/free/_sbrk`), `-fno-threadsafe-statics`, `-fstack-usage` + `--elf`/`--su-dir` static gatekeeper invocation in `sdk/applet.mk`, and `USE_DAISYSP_LGPL := 1` isolation.
- **6-Scenario Simulator Testbench (`tools/olearia_sim/`):**
  - Upgraded to an auto-discovering 6-scenario `olearia_sim` testbench with real bitmap font `.pgm` OLED renders and optional `.wav` output.

### Verified on Hardware (`2026-12-29`, `dev`)
- Flashed Daisy Bootloader (`v6.4`, 2000 ms) and Olearia Host OS (`BOOT_SRAM` @ `0x90040000`) to physical Daisy Patch.
- **Fixed `ITCMRAM` `INVSTATE` UsageFault crash (`PC=0x00000000`, `LR=0x00000AB3`, `CFSR=0x00020000`):** moved `AudioCallback` and `LivingTape::RecordBlockIsr` back to AXI SRAM (I-Cache enabled) in `src/Olearia.cpp` and `src/host/LivingTape.hpp`, eliminating the cross-region `ld` veneer fault at `System::GetTick()`.
- **Fixed MicroSD mounting (`NO SD`):** switched `SdmmcHandler::Config::width` to `BusWidth::BITS_1` in `src/host/AppletLoader.cpp`.
- **Fixed applet encoder escape trap:** added a 600 ms long-press detector in `GenerateUiEvents()` (`src/Olearia.cpp`) emitting `isRetriggering = true` so holding the encoder cleanly exits applets like `turing_euclid` back to the **OLEARIA** menu.
- **Wired USB-CDC hot-loading:** connected `usbService` to `patch.seed.usb_handle` (`FS_INTERNAL`, `OTG_FS_IRQn` priority `5,0`, 4 KB main-loop RX ring buffer) and added `AppletLoader::LoadFromBuffer()` sharing `LoadValidatedImage()`.

### Previous Baseline (`2026-12-25`)
- Built standalone `.olr` applets (`reverb.olr`, `noise.olr`, `scope.olr`), `OLEARIA_MAGIC = 'OLRA'` packer/verifier, FPU `FZ | DN` denormal protection, and initial [SPEC.md](file:///Users/carlcolglazier/Documents/programs/Olearia/docs/SPEC.md) + [DSP_SURVEY.md](file:///Users/carlcolglazier/Documents/programs/Olearia/docs/DSP_SURVEY.md).
- Verified physical Daisy Patch bring-up (`make program-boot` @ `0x08000000`, `make program-dfu` @ `0x90040000`).

---

## 2. Pending Verification & Next Immediate Tasks

1. **Hardware Bring-Up Checklist (on Daisy Patch):**
   - [x] Flash bootloader & Host OS, boot into built-in Reverb cleanly.
   - [x] Mount FAT32 MicroSD (`BusWidth::BITS_1`), scan and load `.olr` applets from `/applets/`.
   - [x] Verify 600 ms encoder long-press exits applets that claim `on_encoder` (e.g. `turing_euclid`) and submenus (`[Scenes & Mod]`, `[Settings]`).
   - [x] Test USB-CDC hot-load end-to-end (`make run-usb APPLET=tape_delay`, `--ping --status --crash` → `cpu=9%`, `sd_mounted=True`, `count=0`).
   - [x] Verify Jack Map X-Ray, 30 s screensaver sleep/wake.
   - [x] Test `SceneDeck` capture/recall, 3% knob pickup, `GATE IN 2` Scene Advance, and `SceneSidecarPage` (`BPM` / `LFO>C1..C4`).
   - [x] Test `[Save Default]` across a power cycle (A/B QSPI sectors `0x90000000`/`0x90001000`).
   - [x] Verify `CrashGuard` instant recovery & `Safe Thru` boot-loop fallback.
   - [ ] Audio/CV patch shakeout across all 8 applets (`IN 1–2 → OUT 1–2`, `GATE IN 1` Freeze, Living Tape `TP:R`/`TP:H`, `IWDG1` watchdog reset).
2. **Merge `dev` → `master` when hardware-verified:**
   - Once hardware verification looks solid, push/merge `dev` into `master` and confirm GitHub Actions CI passes.
3. **Upstream `daisyaudio/libDaisy` Bug Report (Pinned for later):**
   - `Stack<T, capacity>(std::initializer_list<T>)` in `lib/libDaisy/src/util/Stack.h` passes `buffer_` to `StackBase` before `buffer_` is default-initialized (C++ base-before-member UB), silently zeroing `UiCanvasDescriptor::screenSaverTimeOut` since PR `#445` (`da2df485`). Also `UI::Process()` re-flushes the blank screen every loop once `screenSaverOn == true`. Worked around cleanly in `src/Olearia.cpp`.

---

## 3. Modular-First Design Philosophy & Hardware Constraints

### Core Insight
A 480 MHz Eurorack module won't beat a DAW on raw plugin count. Its real advantages are:
- **Sub-millisecond round-trip latency** (16 samples = `0.33 ms`, potentially 8 samples = `0.17 ms`) enabling phase-tight external analog feedback loops.
- **17 patchable jacks** (`4 IN`, `4 OUT`, `4 CTRL+CV`, `2 GATE IN`, `2 CV OUT`, `1 GATE OUT`, plus TRS MIDI) where audio and control signals can cross-patch freely.
- **Tactile, zero-menu immediacy** and **patch-programmability** (wiring changes behavior).

### Critical Daisy Patch Hardware Fact: `IN 1 → IN 2 → IN 3 → IN 4` Cascade Normaling
- Daisy Patch audio inputs are **hardware-normalled in cascade** (`IN 1 → 2 → 3 → 4`) with **no jack-sense pins** exposed to the STM32.
- **Gotcha to avoid:** Never assume an unpatched `IN 3` is `0V` (e.g., blindly summing `IN 3` into a high-gain feedback return will feed `IN 1` back into the loop unless gated or designed for it).
- **Superpower to embrace:** Design applets and routing *with* the cascade so plugging/unplugging a single cable physically reconfigures the patch (zero-cable mults, external sidechain/keying, self-FM vs external ring-mod).

---

## 4. Candidate Features & Future Roadmap

### A. Developer Workflow & Host OS Upgrades
1. **`make run-usb` (USB-CDC `.olr` Hot-Loader & Telemetry):**
   - Stream `.olr` binaries directly from desktop `make run-usb` over USB-CDC into the `8 MiB` SDRAM Hot Bank for instant edit-compile-run iteration without swapping MicroSD cards, paired with live `CrashGuard` fault telemetry and OLED framebuffer streaming.
2. **Internal Sidecar-to-CTRL Modulation:**
   - Route built-in Host Sidecars (Chaos/LFO/S&H, Sequencer, Envelope Follower) internally into `CTRL 1–4` (`ctrl[4]` / `ctrl_val[4]`) in addition to `CV OUT 1–2` and `GATE OUT`.
3. **Host Sidecars, Scene Deck & QSPI Calibration UI:**
   - Expose Master Clock / TRS MIDI, 4-snapshot Scene Deck (`save_state`/`load_state` + `GATE IN 2` mask), guided `1V/oct` QSPI calibration, Living Tape WAV bounce (`0:/captures/take_NNN.wav`), and `OleariaHostApi` v1.1 SD asset helpers (`load_wav_sdram`, `load_scale`, `quantize_norm_voct`).
4. **Configurable Screensaver & UI Settings:**
   - Expose screensaver timeout (`Off / 15s / 30s / 60s / 5m`), guardrail toggle, and Living Tape channel mode in the Host UI.

### B. Modular-Native Applet Ideas
- **Rack Brains & Analog Conductors:**
  - *Audio → CV Extractor:* `IN 1` → calibrated `1V/oct` pitch (`CV 1`), envelope follower (`CV 2`), onset triggers (`GATE OUT`).
  - *Evolving Pattern / Scale Engine:* Clocked Turing/Markov/Euclidean sequencer reading `.scl` scales off SD (`CV 1` pitch, `CV 2` accent, `GATE OUT` trig, `OUT 1–4` clock divisions/pings).
  - *Chaos / Lorenz Attractor Modulator:* Coupled slow CV (`CV 1–2`), threshold gates (`GATE OUT`), audio-rate chaos (`OUT 1–4`).
- **SDRAM Time, Texture & Hybrid Feedback:**
  - *Open-Loop Stereo Tape Delay:* Minutes of `32 MiB` SDRAM buffer, wow/flutter/saturation, clock sync, optional `OUT 3` Feedback Send / `IN 3` Feedback Return.
  - *Transient-Sliced Granular / Micro-Looper:* Reads directly from the persistent `24 MiB` Living Tape (`ReadTapeInterpolated`), auto-slices on `IN 3` transients, emits grain triggers on `GATE OUT`.
  - *Real-Time Convolution / Resonant Body:* Loads short `.wav` IRs off SD into SDRAM.
- **Patch-Programmable `IN 1→2→3→4` Processors:**
  - *Self-Ducking / Sidechain Reverb*, *4-Band Spectral Resonator / Quad Delay*, *Self-FM / External Ring-Mod & Wavefolder*.
