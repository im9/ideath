# iDEATH

DSP foundation library. Pure C++17, zero external runtime dependencies.

Designed to be shared across JUCE plugins (VST/AU/iOS) and potentially Emscripten targets.

Named after a place in Richard Brautigan's *In Watermelon Sugar*.

## Primitives

| Module | Description |
|--------|-------------|
| **Biquad** | Direct Form II Transposed (LP/HP/BP, RBJ cookbook) |
| **Oscillator** | Phase accumulator, saw/square/morph |
| **DecayEnvelope** | Trigger → exponential decay (drums, percussive) |
| **AdsrEnvelope** | Attack/Decay/Sustain/Release (sustained sounds, optional curve bend on attack/release, optional attack → decay loop while held) |
| **AREnvelope** | Attack/Sustain/Release (slow per-layer fades, gates) |
| **Noise** | xorshift32 white noise generator |
| **BandlimitedNoise** | xorshift32 noise + one-pole LP (Bandwidth: white → pink-ish → brown → random walk) |
| **Saturation** | tanh drive + polynomial soft clip; anti-aliased tanh (ADAA, optional 2×) |
| **Wavetable** | Chiptune wavetable oscillator (4-bit Game Boy WAV-RAM style, 256-sample max, no band-limiting — keep the lo-fi stairsteps) |
| **MultiShapeWavetable** | General-purpose multi-shape band-limited wavetable engine. 10 shapes × 9 mipmap levels × 2048-sample tables, continuous morph between shapes. Stateless `readAt` (any phase, reverse / through-zero PM), optional crossfade between mipmap levels |
| **WavetableBank** | Band-limited bank of up to 64 single-cycle frames (from samples of any length 2–2048, or harmonic amplitudes + phases), frame crossfade, stateless `readAt`, 10 octave mipmaps with level crossfade, int16 storage; rebuilt on the audio thread in bounded steps while the old bank plays, then crossfaded |
| **PolyBlep** | 2-point polyBLEP / polyBLAMP corrector for steps and slope changes between samples (hard-sync resets of `readAt` sources), one sample of latency |
| **BitCrusher** | Bit depth reduction + sample rate reduction (lo-fi digital); mid-tread quantizer — 2^bits two's-complement levels k/2^(bits−1) in [−1, 1 − 2^−(bits−1)], top level 1 above 25 bits, over-range input clipped to the end levels, silence stays exactly 0, 1 bit gives −1 and 0 |
| **DelayLine** | Circular buffer delay with linear interpolation, feedback, dry/wet mix |
| **TapeDelay** | Tape-style delay with wow/flutter, feedback tone shaping, saturation or clean repeats, in-loop diffusion, stereo (offset / ping-pong) |
| **LFO** | Low-frequency oscillator (sine/tri/square/saw/S&H, uni/bipolar, one-shot, Shape/Curve/Quantize morph) |
| **Portamento** | Exponential pitch/value glide that ends exactly on its target; the glide time survives `reset()` / `prepare()` |
| **Voice** | Single synth voice (source + ADSR + filter + LFO + effects chain); BitCrusher bypassed until engaged (bits < 32 or downsampling); portamento glides from the previous note, the first note starts on its own pitch |
| **Polyphony** | Multi-voice manager (pool allocation, voice stealing, mixing); portamento glides from the last note played, whichever voice played it; `prepare()` keeps settings and gives added voices the same ones |
| **FMSynth** | Chiptune 4-operator FM synthesizer (8 algorithms, per-op ADSR/feedback, YM2612 / Sega Mega Drive spec) |
| **DXFMSynth** | DX7-style 6-operator FM synth (32 algorithms from dexed/msfa table, per-op ratio/detune/level/ADSR/feedback/velocity/LFO sensitivities, global LFO with PMS/AMS routing). Not DX7-patch-compatible — uses ADSR envelopes and continuous-ratio parameters instead of DX7's quantized/rate-scaled originals |
| **MatrixFM** / **MatrixFM6** | 4- / 6-operator FM with free routing — modulation matrix `mod[src][dst]` in radians (any wiring, feedback and loops), per-op output amount (0 = modulator), ratio/detune/level/ADSR/velocity; click-free live rewiring (glides, 10 ms by default, settable to 30 s), opt-in ratio / frequency glides in octaves, per-sample-safe pitch, optional phase reset per hit, opt-in 2× oversampling |
| **MatrixSynth** / **MatrixSynth6** | Matrix voice on MatrixFM's machinery with operator kinds — Tone (sine → triangle → saw → square, band-limited), Noise (band around a centre), Ring, Fold (ADAA), Filter (resonant low / band / high); 0–1 edge amounts mapped per kind, per-op looping envelope and pitch envelope, values staged for the next note (`next()`); all-sine patches identical to MatrixFM |
| **Reverb** | Freeverb stereo reverb (8 comb + 4 allpass, size/damp/freeze, click-free freeze) |
| **ReverbTank** | Shared reverb core: 8-line Householder FDN, exact T60, modulated lines, decorrelated stereo out (slowly modulated decorrelators: held notes stay wide and centred at every pitch) |
| **HallReverb** | Hall reverb: pre-delay + ReverbTank (smooth, dense, modulated tail) |
| **ShimmerReverb** | Shimmer reverb: ReverbTank + two pitch-shift voices (−24…+24 st), feedback or input mode |
| **SpringReverb** | Spring reverb: four coupled dispersive springs, chirped echoes; HallReverb's setters, T60 map and level |
| **PeakLimiter** | Lookahead brickwall peak limiter (threshold/release/lookahead), attack ramped across the lookahead, linked stereo mode |
| **Compressor** | Peak envelope compressor (threshold/ratio/attack/release/makeup/knee); two-stage level detector; a step in level reaches 63 % in the set attack / release time |
| **MultibandDynamics** | Upward + downward compression per band of a 3-band Crossover: RMS detector, attack/release on the gain (onsets after silence are not boosted), ratio above an upper threshold, boost toward a lower threshold with a cap and a floor (silence stays silent); depth (dry = the crossover sum, phase-aligned), time scale, per-band output gain; mono and stereo-linked |
| **Wavefolder** | sin(input * drive) wavefolder for West Coast timbre shaping; optional ADAA / ADAA at 2× anti-aliasing |
| **Waveshaper** | Memoryless shaper family with antiderivative anti-aliasing (Off / ADAA / ADAA at 2×): HardClip (clamp) and Asymmetric (a·tanh(u/a)), both with per-side ceilings (bias −1..1 → even harmonics, 5 Hz DC blocker) and an optional dead zone. Drive 1–64; Off is bit-exact with the naive curve |
| **Distortion** | Overdrive / fuzz around a Waveshaper curve: tight emphasis pair (lows clip later, flat below clipping), bloom (operating point shifts with the playing), supply sag, fuzz starve (dead zone), tone low-pass, −18 dBFS level compensation, time-aligned dry mix |
| **Crossover** | Linkwitz–Riley 4th-order crossover, 2 or 3 bands, from TPT SVF stages (frequencies can move per block). Bands sum to an allpass (flat magnitude); the 3-band low band is phase-compensated with the upper split's allpass |
| **FeedbackBuffer** | Long circular buffer looper (record/overdub/playback) |
| **UnisonOscillator** | Stacked detuned oscillators with optional analog pitch drift (unison spread) |
| **SVFilter** | Trapezoidal integrated SVF (LP/HP/BP/Notch, modulation-safe) |
| **CombFilter** | Feedback comb filter with damping for resonator / Karplus-Strong tones |
| **AllpassFilter** | Schroeder allpass diffusor (direct-form II, integer-sample delay). Flat magnitude, phase-only reshaping — building block for diffusion networks (Freeverb tails, Gardner reverbs, sparse-impulse diffusors) |
| **FormantFilter** | 3 parallel bandpass SVF, vowel morph over 11 vowels (A E I O U, then ʊ ʌ æ ɛ ɪ ɝ from Peterson & Barney), formant shift ±12 semitones independent of the input pitch |
| **HarmonicWavetable** | 128-table morphing wavetable, additive harmonic series (1–128 harmonics, not band-limited by pitch), continuous morph (tables shared by all instances) |
| **FunctionGenerator** | West Coast rise/fall envelope (0-Coast Contour, MATHS), shared curve, cycle mode, end-of-cycle pulse |
| **KarplusStrong** | Plucked-string synthesis: noise burst into LP-filtered delay-line feedback; freq/decay/damping/exciter with filter-loss-compensated loop gain and LP-phase-compensated loop length (in tune at any damping); DC-free exciter (burst sum cancelled over one loop length, harmonics untouched); per-pluck exciter tone (soft finger LP ↔ raw burst ↔ hard pick shelf, decay untouched) |
| **ModalResonator** | Bell / chime engine: N parallel BP modes with per-partial Q derived from decay, struck by a short noise burst, piano-string inharmonicity stretch, per-partial output gain for Rings-style Position-knob amplitude shaping; a ring keeps its level and phase when retuned |
| **GranularProcessor** | Ring-buffer grain cloud — Hann window, fixed 16-grain pool, per-grain pitch spread / position scatter / freeze, sound-on-sound, reverse grains, settable RNG seed, opt-in rate changes that keep the spawn phase (`setGrainRateKeepingPhase`), double-precision read position (pitch holds anywhere in long buffers) |
| **HarmonicOscillator** | Plaits-style additive engine — up to 32 harmonically-related sines with LOW/MID/HIGH band controls and within-band taper |
| **BowedString** | Bowed-string physical model — two-segment waveguide split at the bow + bow-table friction (Helmholtz motion, in tune), Schelleng `minimumPressure()` (Pressure / Position / Damping) |
| **LowPassGate** | Buchla 292-style vactrol Low-Pass Gate — single envelope drives both VCA and VCF cutoff (Damping / Brightness); takes an external carrier |
| **LowPassGateVoice** | LowPassGate + morphing saw↔square carrier oscillator bundled behind a 3-knob Tone / Damping / Brightness interface |
| **Chorus** | Multi-voice bucket-brigade chorus — 1–8 voices at LFO-modulated fractional delays around a fixed ~12 ms base, `spread` staggers voice-to-voice LFO phase, `processStereo` pans voices across L/R for decorrelation; negative feedback + short depth yields flanger tone from the same primitive |
| **Phaser** | Serial first-order allpass phaser (2–8 stages, LFO-swept break frequency in log-Hz around a fixed centre). Feedback path is `tanh`-limited (analog-op-amp behaviour) so peaks stay ≤ ±2.0 even at max resonance |

## Design Principles

- **JUCE-free** — no JUCE headers in the library; JUCE stays in the plugin layer
- **Real-time safe** — no allocation after construction, no exceptions, no locks
- **Mono-first** — primitives process mono (`float` in/out); stereo routing and panning are the plugin layer's responsibility. Inherently stereo algorithms (Reverb, PingPongDelay) may output L/R
- **No mod matrix** — modulation routing lives in the plugin layer; primitives expose per-sample-safe setters
- **Testable** — every primitive has Catch2 tests with absolute-level assertions
- **Non-finite safe** — NaN or ±inf arguments and samples are caller error with unspecified output, but never undefined behaviour, a crash or a hang, and the primitive is back to normal once valid values return (setters keep their value on NaN; non-finite samples entering feedback state count as 0)
- **Raw units** — parameters are Hz, seconds, dB; normalization happens in the plugin layer

## Build

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
ctest --test-dir build --output-on-failure
```

Or with the provided Makefile:

```bash
make build     # configure + build
make test      # build + run tests
make repl      # build + launch interactive REPL
make clean     # remove build directory
```

## Usage

In your plugin's `CMakeLists.txt`:

```cmake
add_subdirectory(path/to/ideath)
target_link_libraries(MyPlugin PRIVATE ideath::ideath)
```

```cpp
#include <ideath/Biquad.h>
#include <ideath/Oscillator.h>
// ...
```

Installed package usage:

```cmake
find_package(ideath CONFIG REQUIRED)
target_link_libraries(MyPlugin PRIVATE ideath::ideath)
```

## Interactive REPL

A live-coding environment for auditioning primitives in real time. Type commands to build a signal chain and hear the results immediately through your speakers.

```bash
make repl
```

```
ideath> wt square 440
ideath> filter lp 1000 0.7
ideath> crush 4 8000
ideath> delay 0.3 0.4
ideath> note C4
ideath> stop
```

See [tools/repl/COMMANDS.md](tools/repl/COMMANDS.md) for the full command reference.

## Project Structure

```
include/ideath/ — public headers (the API)
src/            — implementation files
tests/          — Catch2 v3 unit tests
tools/repl/     — interactive REPL tool (miniaudio)
```

## Assessment

See [ASSESSMENT.md](ASSESSMENT.md) for a candid evaluation of the project from technical, OSS, and product-foundation perspectives.

## Project Docs

- [CHANGELOG.md](CHANGELOG.md)
- [CONTRIBUTING.md](CONTRIBUTING.md)
- [VERSIONING.md](VERSIONING.md)
- [CLAUDE.md](CLAUDE.md)

## License

[MIT](LICENSE)
