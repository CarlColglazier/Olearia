# Olearia — Progress & Strategic Roadmap

*Last updated: 2026-12-30*

---

## 1. Strategic Direction (2026-12-29 Pivot)

### Core Thesis
The bare-metal Host OS infrastructure (MPU isolation, 64 MiB SDRAM split, A/B QSPI settings, `CrashGuard` instant recovery, ELF static gatekeeper, USB-CDC hot-loader, 6-scenario desktop simulator) is complete. Continuing to add speculative OS/SDK middleware or menu-driven internal modulation fights the single-encoder Daisy Patch form factor while leaving ~90% of the 480 MHz Cortex-M7 idle.

**Strategic rules going forward:**
1. **Freeze OS/ABI middleware & prune dead weight:** Cut unused/speculative surface (`src/util.*`, `tools/webserial_uploader.html`, `sdk/olearia_patch_compat.hpp`, `applets/compat_trem/`). Do not add new Host submenus, internal mod-matrix options, or SDK abstractions unless a real musical applet hits a hard wall.
2. **Treat USB-CDC as an unbeatable bench dev/test port, MicroSD as the rack port:** Once mounted in a Eurorack skiff, Daisy Seed's micro-USB is inside the case. Use USB-CDC for `<1 s` `make run-usb` iteration, synthetic MIDI/clock injection (`--midi`, `--midi-clock`), and live `128×64` `.pgm` OLED screenshot capture (`--oled`).
3. **Exploit Daisy Patch's unfair hardware advantages over stereo pedals/DAWs:**
   - **24 MiB Persistent Living Tape:** 30-second 4-channel (`Dry 1–2 + Wet 1–2`) rolling history that survives `<1 ms` applet swaps, paired with **1-click retroactive 4-channel WAV bounce to MicroSD (`0:/captures/take_NNN.wav`)** and deep multi-voice tape/granular applets.
   - **Software Cascade Jack-Sense (`in_patched_mask`):** Use 0-sample-lag ADC correlation across `IN 1 → IN 2 → IN 3 → IN 4` to detect physical cables on `IN 2–4` in software—unlocking **zero-menu `OUT 3–4 → analog rack → IN 3–4` external feedback/insert loops**.
   - **Full `4×4` Audio (`0.33 ms` latency) + DC CV/Gate Outs + Heavy-Hitting DSP:** Spend the 480 MHz Cortex-M7 budget on deep, modular-native DSP engines rather than placeholder stereo pedal effects.

---

## 2. Current State & Verified Milestones (`dev`)

### Verified on Physical Daisy Patch (`2026-12-29`)
- Flashed Daisy Bootloader (`v6.4`) and Olearia Host OS (`BOOT_SRAM` @ `0x90040000`).
- Fixed `ITCMRAM` `INVSTATE` cross-region veneer fault by keeping `AudioCallback` and `LivingTape::RecordBlockIsr` in I-Cached AXI SRAM.
- Fixed MicroSD mounting (`SdmmcHandler::Config::width = BusWidth::BITS_1`) and verified `/applets/*.olr` scanning and SDRAM Hot Bank caching.
- Added 600 ms encoder long-press escape out of applets and submenus, and split `[Applets (N)]` into `AppletListPage`.
- Verified end-to-end USB-CDC hot-loading (`make run-usb`) and telemetry (`--ping --status --crash`), Jack Map X-Ray, 30 s screensaver, `SceneDeck`, `[Save Default]` A/B QSPI persistence, and `CrashGuard` recovery.
- Wired TRS UART MIDI input (`OleariaMidiEvent` lock-free SPSC ring buffer + 24 PPQN MIDI Clock / Start / Stop sync).
- Upgraded `[Jack Map]` to a 3-page encoder-scrollable X-Ray covering all 17 faceplate jacks (`AUDIO 1/3`, `CV IN 2/3`, `GT/CV 3/3` with live voltmeters and Host Sidecar fallback routing).
- Verified full USB-CDC remote control & automated Hardware-In-The-Loop suite (`make hil-test`), over-the-wire MicroSD `.olr` sync (`make sync-sd`), closed-loop silicon DSP benchmarking (`--bench`), 1-cable `1V/Oct` auto-calibration (`--calibrate-voct`), and live TRS MIDI sniffing (`--midi-monitor`).

### Core Architecture Baseline
- **Submodules & Toolchain:** `libDaisy v9.0.0`, latest `DaisySP`, ARM GCC 16.2.1 (`-fno-exceptions -fno-rtti`, link-time `--wrap=malloc` heap trap, `.su` stack gatekeeper).
- **64 MiB SDRAM Map:** `24 MiB` MPU-protected Living Tape (`0xC0000000`), `8 MiB` `.olr` Hot Bank + USB staging (`0xC1800000`), `32 MiB` per-applet Scratch Arena (`0xC2000000`).
- **Safety & Verification:** 5 Cortex-M7 MPU isolation regions (`MpuGuard`), `IWDG1` hardware watchdog (~2 s), 6-scenario `olearia_sim` + `sim_wav_audit.py` audio health CI, and `make test-host` desktop unit test suite.

---

## 3. Active Execution Plan

### Phase 1 — Prune & Bench Instrumentation (`dev`)
- [x] Prune YAGNI dead weight (`src/util.{hpp,cpp}`, `tools/webserial_uploader.html`, `sdk/olearia_patch_compat.hpp`, `applets/compat_trem/`).
- [x] Add `MirroredOledCanvas` + `CMD_GET_OLED` (`--oled snap.pgm`) and `CMD_INJECT_MIDI` (`--midi`, `--midi-clock BPM`) to `UsbService` and `tools/olearia_usb.py` for hardware-in-the-loop bench testing without external gear.

### Phase 2 — Signature Modular Differentiators
- [x] **Software Cascade Jack-Sense (`src/host/CascadeSense.hpp`):** 0-lag sample correlation detector across `IN 1→2→3→4`, exposing `frame->in_patched_mask` (ABI-compatible in `OleariaAudioFrame`) and live `[PAT]`/`[NRM]` status in Jack Map X-Ray.
- [x] **Retroactive Living Tape WAV Bounce (`src/host/WavBounce.hpp`):** 1-click `[Bounce Tape]` in `BrowserPage` writing chronological 4-channel 16-bit PCM WAV (`0:/captures/take_NNN.wav`) via IDMA-safe `.axisram_bss` chunked writes while petting `IWDG1`.

### Phase 3 — Flagship DSP Engines
- [x] **Flagship `TapeGrain` (`applets/tape_grain/`):** Upgrade from 2 linear grains to a **16-voice Hann-windowed stereo grain cloud** reading the 24 MiB Living Tape, with transient auto-slicing, harmonic pitch steps (`-12, -7, 0, +7, +12` + fine detune), stereo pan spread, and dual allpass smear.
- [x] **Open-Loop `TapeDelay` (`applets/tape_delay/`):** Upgrade to a **16-second stereo varispeed tape delay** (`3 MiB` SDRAM) with `OleariaClock` sync / free time, wow & flutter, soft tape saturation + head bump, and **automatic `OUT 3–4 → external Eurorack → IN 3–4` analog feedback insert** switched seamlessly via `frame->in_patched_mask`.
- [x] **Modal / Sympathetic Resonator (`applets/resonator/`):** 24–48 mode stereo modal bank excited by `IN 1` audio/pings; `OUT 1–2` odd/even stereo modes, `OUT 3` exciter/sub, `CV 1` decay envelope.
- [x] **Cascade Cross-Mod & Wavefolder (`applets/cross_fold/`):** `IN 1` carrier × `IN 2` modulator — self-FM / wavefolder when unpatched, automatic through-zero cross-mod / ring-mod / formant modulator when `IN 2` is patched (`in_patched_mask & 0x02`).
- [ ] **Audio → CV "Rack Conductor" (`applets/conductor/`):** `IN 1` pitch tracker (`CV 1` `1V/oct`), envelope follower (`CV 2`), onset transient detector (`GATE OUT`), and sub-octave / clock-divided audio (`OUT 1–4`).

### Phase 4 — Physical Rack Shakeout
- [ ] Audio/CV patch shakeout on Daisy Patch across all applets (`IN 1–2 → OUT 1–2`, `OUT 3 → VCF → IN 3` analog insert auto-detect, `GATE IN 1` Freeze, Living Tape `[Bounce Tape]` WAV export).
- [ ] Upstream `daisyaudio/libDaisy` bug report for `Stack<T, capacity>(std::initializer_list<T>)` base-before-member UB zeroing `screenSaverTimeOut`.
