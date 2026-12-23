# Olearia

A collection of applets for the [Electrosmith Daisy Patch](https://daisy.audio/).

## Modes

Use the encoder to select the active algorithm from the OLED menu. The display automatically sleeps after 30 seconds of inactivity and wakes on the next encoder interaction.

### Reverb (Ringverb)
Stereo reverb based on Mutable Instruments Rings.

| Control / Jack | Function |
|----------------|----------|
| CTRL 1 | Dry / Wet mix |
| CTRL 2 | Decay time |
| CTRL 3 | Diffusion |
| CTRL 4 | High-frequency damping |
| GATE IN 1 | Freeze (holds tail while high) |
| IN 1 / 2 | Stereo audio input |
| OUT 1 / 2 | Stereo reverb output |
| OUT 3 / 4 | Stereo dry passthrough |

### Noise
Multi-output filtered white + clocked noise generator.

| Control / Jack | Function |
|----------------|----------|
| CTRL 1 | Filter cutoff (40 Hz – 14 kHz) |
| CTRL 2 | Filter resonance |
| CTRL 3 | Clocked noise rate (2 Hz – 20 kHz) |
| CTRL 4 | Blend (White ↔ Clocked) |
| GATE IN 1 | Sync / re-trigger clocked noise |
| OUT 1 / 2 / 3 / 4 | Low-pass / Band-pass / High-pass / Raw |

## Development

The repository includes `libDaisy` and `DaisySP` as submodules:

```sh
git clone --recurse-submodules <URL>
```

### Native Build (macOS Apple Silicon / Linux)

Install the ARM GCC toolchain and `dfu-util` (e.g. via Homebrew on macOS):

```sh
brew install arm-none-eabi-gcc dfu-util
```

Build the libraries (once, or after updating submodules) and firmware:

```sh
make libs
make -j
```

Flash to the Daisy Patch over USB (hold `BOOT`, press `RESET`, then release `BOOT`):

```sh
make program-dfu
```

### Container Build (Optional)

The included [Dockerfile](Dockerfile) builds natively on both Apple Silicon (`arm64`) and `amd64`:

```sh
docker build --tag olearia .
docker run --rm -v "$PWD:/usr/src/app" olearia sh -c "make libs && make -j"
```
