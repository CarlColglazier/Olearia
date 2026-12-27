# Olearia

Extensible firmware for the [Electrosmith Daisy Patch](https://daisy.audio/).

## Highlights

- **Dynamic SD-Card Applets (`/applets/*.olr`):** Drop compiled `.olr` binaries onto a FAT32 MicroSD card and switch applets live from the OLED browser—running at full **480 MHz** native ARM Cortex-M7 speed with a `64 KB` `ITCMRAM` 0-wait-state audio ISR hot path.
- **Full 64 MB SDRAM Partition:** `24 MB` persistent **Living Tape** 4-channel ring buffer (hardware read-only to applets), `8 MB` **`.olr` Hot Bank** for `< 1 ms` cached switching, and `32 MB` per-applet **Scratch Arena** (`host->sdram_alloc`).
- **Hardware MPU Isolation & Instant Crash Recovery:** 5 Cortex-M7 MPU regions lock applet code read-only (excluding the 32 KB bootloader), mark `RAM_D2` data `XN`, protect the Living Tape, and guard the DTCM stack—paired with `BACKUP_SRAM` fault capture, `~100 ms` `SKIP_TIMEOUT` recovery, and automatic Safe Passthrough on boot loops.
- **Self-Documenting Declarative HUD:** `OleariaParamDesc` metadata drives real-unit readouts (`Hz`, `ms`, `%`, `dB`, `st`), a Jack Map X-Ray view, CPU% meter, and a 30-second encoder-woken screensaver, backed by a power-loss atomic A/B QSPI settings store.
- **Pure-C ABI SDK + 6-Scenario Desktop Simulator:** Build and test applets locally on macOS/Linux (including bitmap `.pgm` OLED snapshots and optional `.wav` output) before copying `.olr` files to your SD card.

## Included Applets

| Applet | File | CTRL 1–4 | Gates / CV Out | Audio Out |
|---|---|---|---|---|
| **Reverb+** | `reverb.olr` *(+ built-in)* | Mix, Decay, Diff, Damp | `G1` Freeze / `CV1` Tail Env, `CV2` & `GOUT` Freeze | `1–2` Wet, `3–4` Dry |
| **Noise+** | `noise.olr` | Cutoff, Res, Rate, Blend | `G1` Sync / `CV1` Stepped S&H, `CV2` Slewed, `GOUT` Clock | `1` LP, `2` BP, `3` HP, `4` Raw |
| **Scope** | `scope.olr` | Time, Gain, Trig, Ch1/2 | `CV1–2` Ch1/2 Env, `GOUT` Trig Comparator | `1–4` Passthrough + OLED Scope & Hz |

## Development

Clone with submodules:

```sh
git clone --recurse-submodules <URL>
```

### Build Host OS, Applets, and Simulator Tests (macOS / Linux)

Install the ARM GCC toolchain and `dfu-util` (e.g. via Homebrew on macOS):

```sh
brew install arm-none-eabi-gcc dfu-util
```

Build libraries (once), Host OS (`build/olearia.bin`), all `.olr` applets (`build/applets/*.olr`), and run the 6-scenario simulator testbench (producing `.pgm` OLED snapshots) + `.olr` verification suite:

```sh
make libs
make -j
make applets
make sim
```

### Flashing to Daisy Patch

Olearia uses the Daisy Bootloader (`APP_TYPE = BOOT_SRAM`) so the Host OS gets `256 KB` AXI SRAM + `64 KB` ITCMRAM while reserving `224 KB` AXI SRAM + `256 KB` RAM_D2 for dynamically loaded `.olr` applets.

1. **One-time bootloader flash** (hold `BOOT`, press `RESET`, release `BOOT`):
   ```sh
   make program-boot
   ```
2. **Flash Olearia Host OS** (press `RESET`, then press `BOOT` while the LED pulses):
   ```sh
   make program-dfu
   ```
3. **Install applets on MicroSD:** Copy `build/applets/*.olr` into `/applets/` on a FAT32 MicroSD card, insert into your Daisy Patch, and long-press/turn the encoder to browse applets.

### Writing Your Own Applet

1. Create a folder `applets/my_fx/` with a `Makefile`:
   ```make
   APPLET_NAME := my_fx
   CPP_SOURCES := main.cpp
   ROOT_DIR    := ../..
   USE_DAISYSP := 1
   include $(ROOT_DIR)/sdk/applet.mk
   ```
2. Include `olearia_applet.hpp`, implement `Init`, `Process` (and optional `Draw`, `OnEncoder`, `Deinit`, `SaveState`, `LoadState`), and declare metadata + callbacks with `MetaBuilder` and `OLEARIA_DEFINE_APPLET`:
   ```cpp
   #include "olearia_applet.hpp"

   static constexpr OleariaAppletMeta kMeta =
       olearia_sdk::MetaBuilder("My FX", "Author")
           .Param(0, "Mix",  OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.5f)
           .Param(1, "Freq", OLEARIA_CURVE_EXP,    OLEARIA_UNIT_HZ,  40.0f, 12000.0f, 0.5f)
           .Jack(OLEARIA_JACK_IN1, "In L")
           .Jack(OLEARIA_JACK_OUT1, "Out L")
           .Build();

   OLEARIA_DEFINE_APPLET(kMeta, AppletInit, AppletProcess, nullptr, nullptr, nullptr, nullptr, nullptr)
   ```
3. Run `make applets` to compile with link-time heap trapping, pack `build/applets/my_fx.olr`, and run `make sim` to test it locally before copying to `/applets/` on your SD card.

### Container Build (Optional)

```sh
docker build --tag olearia .
docker run --rm -v "$PWD:/usr/src/app" olearia sh -c "make libs && make -j && make applets && make sim"
```

## Documentation

- [docs/SPEC.md](docs/SPEC.md) — Architecture, MPU/SDRAM memory map, C ABI v1, CrashGuard, and simulator specification
- [docs/DSP_SURVEY.md](docs/DSP_SURVEY.md) — Survey of Daisy-compatible DSP libraries, ports, and licensing boundaries
- [docs/PROGRESS.md](docs/PROGRESS.md) — Bring-up status, 2026-12-26 milestones, and roadmap

## License

The Olearia Host OS and `sdk/` are licensed under the **ISC License** — see [LICENSE](LICENSE). Bundled third-party submodules (`libDaisy`, `DaisySP`) retain their own licenses (per-applet `USE_DAISYSP_LGPL := 1` applies only to that `.olr`).
