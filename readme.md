# Mercury (`mercury`)

![Mercury plugin preview](./assets/image.png)

Mercury is a VST3 / Standalone amp plugin built on one neural amp model that
can become hundreds of amps and pedals. Put four of them on the corners of a 2D
pad and morph between them in real time, or push past the corners to
extrapolate beyond any real amp.

## Highlights

- One model, up to 760 built-in amp and pedal profiles
- Four-corner morphing on an XY pad, linear or spherical (SLERP), with
  extrapolation past the corners
- **Core** knobs (Drive, Bass, Mid, Treble) that reshape the amp model itself,
  not just its output; they follow the morph, and RESET returns to the blend's
  own sound
- Or a classic post-amp EQ (Bass, Mid, Treble, Presence), switchable with the
  core knobs
- Searchable profile library and pasteable profile slots
- Cabinet IR loader (WAV / AIFF), zero-latency FFT convolution
- JUCE + CMake project; Windows, macOS (Apple Silicon) and Linux builds

## Build

```sh
cmake -S . -B build
cmake --build build --target mercury_VST3
```

## How it works

- A NAM (Neural Amp Modeler) network, trained in junction with an embedding table for each .nam capture produces a general purpose NAM network that can emulate different amp profile by selecting the right embedding.
- The network can produce hundreds of audio profiles (up to 760 in the newest model) solely by changing the embedding—a 128/256/512-dimension array of fp32 numbers.
- Morphing blends those embeddings, and the core knobs move the blended embedding toward "more gain", "more bass" and so on, so every change happens inside the amp model rather than after it.


For the full design and implementation notes, see
[projects/Mercury/README.md](projects/Mercury/README.md).
