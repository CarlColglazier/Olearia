# Olearia DSP & Porting Survey

*Date: 2026-12-23*

A survey of DSP libraries, Eurorack firmware, and audio building blocks available for the **Olearia** runtime on **Electrosmith Daisy Patch** (STM32H750, 480 MHz Cortex-M7, 48 MB shared `sdram_alloc` arena, 224 KB applet code, 256 KB `RAM_D2` data/bss, pure-C `OleariaHostApi` ABI).

---

## 1. Already in the Repository

| Source | Location | License | Status in `.olr` Applets |
|---|---|---|---|
| **DaisySP** | `lib/DaisySP/Source/` | **MIT** | Ready out of the box (`USE_DAISYSP := 1` in `sdk/applet.mk`). Covers oscillators, drums, physical modeling, noise, SVF/ladder/FIR/one-pole filters, chorus/flanger/phaser/pitch-shifter/wavefolder, envelopes, granular player, and looper. |
| **DaisySP-LGPL** | `lib/DaisySP/DaisySP-LGPL/` | **LGPL v2.1** | Prebuilt (`libdaisysp-lgpl.a`); requires adding a `USE_DAISYSP_LGPL := 1` toggle in `sdk/applet.mk`. Contains `ReverbSc`, `MoogLadder`, `Compressor`, `Biquad`, `Bitcrush`, `Fold`, `Pluck`, `PolyPluck`, `BlOsc`. **Note:** `ReverbSc` embeds ~395 KB (`aux_[98936]`), exceeding `RAM_D2` (256 KB), so it must be allocated via `host->sdram_alloc(...)`. |
| **Ringverb (`torus::Reverb`)** | `src/ringverb/` | **MIT** | Ready out of the box; Mutable Instruments Rings reverb ported by Ben Sergentanis. Used in `applets/reverb/main.cpp` with `sdram_alloc`. |
| **libDaisy (`v9.0.0`)** | `lib/libDaisy/src/` | **MIT** | Host OS only (`.olr` applets do not link `libDaisy` directly). Provides `VoctCalibration`, `WavParser`/`WavPlayer`/`WavWriter`, `WaveTableLoader`, `MidiParser`, `ringbuffer`, `FIFO`, `MappedValue`. CMSIS-DSP is not vendored in `lib/libDaisy/Drivers/CMSIS/`. |

---

## 2. External Permissive Ecosystems (MIT / BSD / ISC / Public Domain)

### A. Existing Daisy / STM32H7 Ports & Eurorack Firmware
- **DaisyExamples (`electro-smith/DaisyExamples/patch/*`)** — *MIT*
  - Official Daisy Patch examples ready to port: `PluckEcho` (polyphonic Karplus-Strong + 10 s SDRAM delay + reverb), `Nimbus` (MI Clouds), `Torus` (MI Rings), `MultiDelay`, `FilterBank`, `Compressor`, `QuadEnvelope`, `SampleAndHold`, `Sequencer`, `SequentialSwitch`, and `logic`.
- **Mutable Instruments (`pichenettes/eurorack`) & Community Ports (`Ziforge/daisy-patch-algos`, `Eight4aWish`, `tylerreckart/resonate`)** — *Mostly MIT (verify per-module headers)*
  - Bare-metal STM32 C++ `dsp/` engines for **Clouds** (*Nimbus* granular), **Plaits** (*Plaitsy* macro oscillator), **Braids**, **Marbles** (random/Turing), **Warps** (cross-mod/vocoder), **Tides**, **Stages**, and **Beads**, plus enhanced Patch ports like `tylerreckart/resonate` (MIT). Designed with zero heap and explicit buffer pointers—a natural fit for `host->sdram_alloc`.
- **4ms Company Firmware (`4ms/SMR`, `4ms/DLD`, `4ms/STS`, `4ms/catalyst-firmware`)** — *MIT (firmware/DSP; hardware is CC BY-NC-SA)*
  - Bare-metal STM32 C++ engines for the *Spectral Multiband Resonator* (6-band resonant filter bank), *Dual Looping Delay* (clocked stereo looper/delay), and *Stereo Triggered Sampler*.
- **DaisyCloudSeed / DaisyBouquet (`erwincoumans/DaisyCloudSeed`, `GuitarML/DaisyCloudSeed`)** — *MIT*
  - Direct Daisy Patch port of *CloudSeed* algorithmic spatial reverb, plus *DaisyGranular* (Instruo Arbhar-inspired SD WAV granular) and a *Sample Player* (8/16/24/32-bit SD WAV up to 48 MB).
- **GuitarML Ecosystem (`GuitarML/FunBox`, `GuitarML/NeuralSeed`, `GuitarML/Mercury`)** — *MIT*
  - *FunBox* stereo effects including *Venus* (FFT spectral reverb) and *Saturn* (STFT spectral delay), plus *NeuralSeed* (GRU + RTNeural) and *Mercury* (Neural Amp Modeler).
- **Community Daisy Patch Modules (`Ziforge/daisy-patch-algos` Catalog)** — *Verify per-repo licenses*
  - Patch-specific firmware & utilities worth studying/porting: `amcerbu/DaisySTFT` & `Farmer2K5/daisy-fast-stft` (STFT frameworks), `stablum/AdditiveVoice` (XAOC Odessa-inspired additive synth), `1202-comstock-miles/Daisy-Patch-H910` (H-910 harmonizer/delay), `doctea/dptlooper` (Patch looper), `EvansUniverse/daisy-projects` (*Jellybeans* quantizing arp, *Musubi*, *Omakase* 4-ch stereo mixer), and `nnirror/daisy_patches` (*Skipmin* gate skipper, 4-ch *Clock Modulator*).
  - Multi-applet Patch precedents: `AquaMorph/Droplets` and `tfroehlich82/DaisySphere` (monolithic static frameworks—contrast with Olearia's dynamic `.olr` loader, which avoids DaisySP `V1.0.0` API-drift bitrot).
- **Daisy Frameworks (`hermetic-modular/alchemy-sdk`, `gritwave/eurorack`, `bkshepherd/DaisySeedProjects`)** — *MIT*
  - Reference Daisy Eurorack/pedal projects with CV conditioning, OLED UIs, MIDI, and Airwindows-on-Daisy examples.
- **Music Thing Modular (`Utility-Pair` / Workshop Computer software)** — *MIT (newer C++ software cards; older hardware is CC-BY-SA)*
  - Compact Eurorack CV/Turing/clock utility algorithms.

### B. Portable C/C++ DSP & Synth Libraries
- **Airwindows (`airwindows/airwindows`)** — *MIT*
  - Hundreds of single-file, zero-dependency C++ effects (tape saturation, console summing, reverbs, compressors, EQ, delays). Very easy to wrap in `AppletProcess`; convert `double` state to `float` for Cortex-M7 FPU speed.
- **Signalsmith DSP (`signalsmith-dsp`)** — *MIT*
  - Header-only C++11 library with real/complex FFTs, spectral processing, oversampling/resampling, biquads, delay lines, and envelopes. Avoid `std::vector` allocations in the audio path (pre-size at `Init()` or back with `sdram_alloc`).
- **Cycfi Q (`cycfi/q`)** — *MIT*
  - Header-only C++20 library explicitly targeting STM32 Cortex-M microcontrollers (biquads, delays, envelopes, pitch/zero-crossing helpers). Requires `-std=gnu++20` per-applet.
- **Surge Synth Team `tuning-library` (`surge-synthesizer/tuning-library`)** — *MIT*
  - Standalone header-only C++ Scala (`.scl` / `.kbm`) microtonal tuning parser and frequency mapper extracted from Surge XT.
- **Teensy Audio Library (`PaulStoffregen/Audio`)** — *MIT*
  - Embedded C++ DSP blocks (FFT1024, granular, wavetables, filters) using Q15 fixed-point; portable with `int16_t <-> float` conversion at block boundaries.
- **Orastron Brickworks (`Orastron/brickworks`) & `DAFX_2_Daisy_lib` (`Denys/DAFX_2_Daisy_lib`)** — *Verify per-repo licenses*
  - `brickworks` is a lightweight cross-platform music DSP toolkit; `DAFX_2_Daisy_lib` ports DAFX textbook algorithms to DaisySP.
- **STK / Maximilian** — *MIT / MIT-style*
  - Physical modeling waveguides, modal synthesis, and lightweight synth/FX blocks (extract pure DSP classes, avoiding file/heap helpers).

### C. Specialized Building Blocks (FFT, Oversampling, WAV)
- **`pffft` (BSD-style) & `kissfft` (BSD 3-Clause) & `AudioFFT` (MIT):** Fast, small-footprint C/C++ FFTs suitable for spectral FX, tuners, and partitioned convolution.
- **ARM `CMSIS-DSP` (Apache-2.0):** Cortex-M7 hardware-tuned FFT/FIR/biquad routines (can be vendored if maximum spectral throughput is needed).
- **`hiir` (WTFPL):** Ultra-lightweight half-band IIR up/downsamplers for anti-aliased distortion and wavefolding.
- **`dr_wav` (`mackron/dr_libs`, Public Domain / MIT-0):** Single-header WAV parser/writer, ideal once `OleariaHostApi` exposes SD asset reads.

### D. Patch-to-C/C++ Compilers
- **Heavy (`hvcc`):** Compiles Pure Data (`.pd`) patches into allocation-free C for embedded targets.
- **Faust (`faust2daisy`) & Max/MSP `gen~` (`daisyaudio/oopsy`):** Compiles `.dsp` / `gen~` graphs into C++ `compute()` classes (verify license of any included Faust runtime headers).

---

## 3. Licensing Strategy (Copyleft vs. Permissive)

1. **Keep the Host OS (`olearia.bin`) and `sdk/` strictly ISC/MIT:** Leave `USE_DAISYSP_LGPL` disabled in the root `Makefile`.
2. **Isolate Copyleft at the `.olr` Boundary:** Because `.olr` applets are statically linked standalone binaries loaded from SD at runtime, linking `libdaisysp-lgpl.a` (LGPL v2.1) or GPL code (`ChowDSP`, `Surge XT`, `Vital`, `Odin2`, `Dexed`, `KFR`, `OWL/OpenWare`, `Befaco`, `4ms MetaModule`) only affects **that specific `.olr` binary**, not the Host OS or MIT/ISC applets.
3. **LGPL v2.1 Distribution Rule:** Any `.olr` statically linked against `DaisySP-LGPL` must be distributed with the LGPL v2.1 text and source code (or relinkable `.o`/`.a` files). When trivial, prefer MIT equivalents (`torus::Reverb` over `ReverbSc`, `LadderFilter` over `MoogLadder`, `Decimator` over `Bitcrush`, `Wavefolder` over `Fold`).
