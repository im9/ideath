# iDEATH

DSP foundation library. Pure C++17, zero external runtime dependencies.
Designed to be shared across JUCE plugins (VST/AU/iOS) and potentially Emscripten targets.

Named after a place in Richard Brautigan's *In Watermelon Sugar*.

## Setup

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
```

## Build & Test

```bash
make build     # configure + build
make test      # build + run tests
make repl      # build + launch interactive REPL
make clean     # remove build directory
```

## Architecture

```
include/ideath/ — public headers (the API)
src/            — implementation files
tests/          — Catch2 v3 unit tests
tools/repl/     — interactive REPL tool (miniaudio, real-time audio)
```

### REPL Tool
Interactive live-coding environment for auditioning primitives. 8 independent tracks,
each with its own signal chain, sequencer, and presets. Master output protected by
PeakLimiter. Commands are documented in `tools/repl/COMMANDS.md`.
Built with miniaudio (vendored in `third_party/miniaudio/`).
CMake option: `TN_DSP_BUILD_REPL=ON`.

**REPL as reference implementation:** The REPL is not just a demo — it is the reference
audio engine for the ideath ecosystem. Downstream plugin and iOS targets should
be able to use REPL output as the "correct" sound for a given set of parameters.
Therefore REPL audio quality must be production-grade: no clicks, no artifacts, no
audible glitches in any signal chain configuration. When a bug is heard in the REPL,
it must be fixed at the root — not worked around.

**Known issues (WIP):** Click noise on sequencer note retrigger with resonant
filter + saturation was fixed by reordering the signal chain to standard
subtractive routing (Osc → Filter → Envelope) and adding a ~1ms retrigger
fade to AdsrEnvelope. Monitor for regressions in extreme parameter combos.

**REPL exposure guideline:** Every primitive that produces or transforms audio should
be accessible as a REPL command. Primitives that only bundle other primitives (Voice,
Polyphony) are excluded because the REPL itself serves that role.

### Primitives (low-level, stateless or minimal state)
- **Biquad** — Direct Form II Transposed (LP/HP/BP, RBJ cookbook)
- **Oscillator** — Phase accumulator, saw/square/morph
- **DecayEnvelope** — Trigger → exponential decay (drums, percussive)
- **AdsrEnvelope** — Attack/Decay/Sustain/Release (sustained sounds, optional curve bend on attack/release). `setLoop(true)`: while the gate is held the decay runs to its −60 dB point and the attack resumes from there (an LFO between ≈ sustain and 1, period attack·(1 − level) + decay); note-off releases as usual; off is bit-identical with the plain ADSR
- **AREnvelope** — Attack/Sustain/Release (slow per-layer fades, gates)
- **Noise** — xorshift32 white noise generator
- **BandlimitedNoise** — xorshift32 noise + one-pole LP (Bandwidth: white → pink-ish → brown → random walk)
- **Saturation** — tanh drive + polynomial soft clip; `Saturation::AntialiasedTanh` adds first-order ADAA (antiderivative log cosh(d·x)/d in double, midpoint fallback below |Δx| = 1e−5; default) or ADAA at 2× (`Antialiasing::Adaa2x`), measured 9–11 / 19–20 dB less alias (saw 880–3520 Hz, drive 3–10); `Off` is bit-exact with `tanhDrive`
- **Wavetable** — Chiptune wavetable oscillator (4-bit Game Boy style, 256-sample max table, no band-limiting — keep the lo-fi stairstep character). For modern multi-shape band-limited synthesis use `MultiShapeWavetable`
- **MultiShapeWavetable** — General-purpose multi-shape band-limited wavetable engine. 10 shapes (Sine, Square, Saw, Triangle, Pulse, SuperSaw, Metallic, Spectral, FormantA, FormantO) baked into 2048-sample tables with 9 mipmap levels keyed by playback frequency → alias-free from ~10 Hz to Nyquist. Continuous morph between adjacent shapes via `setShapePosition`. Tables are shared across instances per sample rate (mutex-guarded lazy init in `prepare()`, lock-free `process()`). `readAt(phase, increment, shapePosition) const`: stateless read at any real phase (wrapped to [0, 1) in double), mipmap picked by |increment| (reverse and through-zero PM read the same tables), bit-identical with `process()` away from level edges. `setMipmapCrossfade(true)` (default off = bit-identical with the switch): inside each level's top octave the next level is blended in by t = f/(b/2) − 1, so the spectrum is continuous in the increment (no step when a modulated increment crosses an edge), alias-free, top octave darker
- **WavetableBank** — Band-limited bank of up to 64 arbitrary single-cycle frames (from 2–2048 samples of one period — radix-2 FFT for a power-of-two length, direct DFT otherwise — or from harmonic amplitudes + phases, harmonics 1–512), read statelessly by `readAt(phase, increment, framePosition) const` (frame crossfade by position). 10 octave mipmaps (level L: 512/2^L harmonics in an 8× oversampled table, nothing above the level's Nyquist), always crossfaded between levels across each octave (silence from |increment| = ½), droop of linear interpolation pre-compensated (≤ 1.053), int16 storage with a per-table scale (16 frames: 554 240 B incl. rebuild bank and workspace; 64: 2.06 MiB; all allocated in the constructor). Saw alias −47 dB below its harmonics at the worst increment (≈ 1.4 kHz at 44.1 kHz), −64…−69 dB at the ends of the range; all-equal harmonics −38 dB. Rebuild while playing on the audio thread alone: `beginBuild` / `setFrame…` / `buildStep(budget)` once per block (≤ max(budget, 2048) work units a call; a harmonic frame costs 37 824; 1.5 ns a unit for harmonic frames, 2.1–2.7 ns for sample frames on an M2 Max), the old bank plays unchanged until the build completes, then a linear swap crossfade (`setSwapTime`, default 10 ms, length taken when the swap starts; `beginBuild` is refused while it runs; a first build fades in from silence); `advance()` once per sample. `readAt` is lock- and allocation-free throughout
- **PolyBlep** — 2-point polyBLEP / polyBLAMP corrector for discontinuities between samples (hard-sync resets of a `readAt` source, wraps, breakpoints): `addStep(delay, height)` / `addRamp(delay, slopeChange)` before `process(naive)`, one sample of latency. The correction is the triangle (linear B-spline) filter of the jump, so piecewise-linear waveforms come out exactly triangle-filtered; corrections are linear and add. Hard-synced naive saw / triangle: 11.5–18.6 dB less alias than uncorrected; synced band-limited tables 0–19 dB (master 100 Hz–2 kHz × ratio 1.27–4.9; the cut-off table content is not corrected, so higher pitches gain least)
- **BitCrusher** — Bit depth reduction + sample rate reduction (lo-fi digital). Mid-tread quantizer: with half = 2^(bits − 1), out = round(x·half)/half clamped to [−1, (half − 1)/half] — the 2^bits two's-complement levels k/half, k = −half … half − 1, so 0 is a level and silence (or anything under half a step, 2^−bits) stays exactly 0. 1 bit gives −1 and 0 (x ≤ −0.5 → −1, else 0). A signal reaching the top level clips on that side only and carries DC (full-scale sine: −1/3 at 1 bit, −0.115 at 2, −0.040 at 3, −0.014 at 4). Exact in float (power-of-two scaling); above 25 bits the top level rounds to 1. Over-range input is clipped to the end levels, like an ADC at full scale (the clamp is why Voice bypasses its crusher until it is engaged); NaN passes through. The downsample rate is kept in Hz across `prepare()` (default off)
- **DelayLine** — Circular buffer delay with linear interpolation, feedback, dry/wet mix
- **TapeDelay** — Tape-style delay with wow/flutter modulation, feedback LP/HP coloring, saturation (or clean digital repeats via `setSaturation(false)`), 4-point Hermite reads (repeats keep their top end at fractional delays, and wow/flutter reads stay smooth), wow/flutter as renormalised rotating phasors, in-loop diffusion (`setDiffusion`, four allpasses whose length is taken out of the read so the echo time holds; they run only while diffusion is above 0, changes glide over ≈ 10 ms, and below ≈ 10.4 ms the undiffused copy is read — all switching is crossfaded, never clicked), and `processStereo` (Offset: right side read later; PingPong: two cross-fed loops; wow/flutter in quadrature on the right)
- **LFO** — Low-frequency oscillator (sine/tri/square/saw/S&H, uni/bipolar, one-shot, Shape/Curve/Quantize morph)
- **Portamento** — Exponential pitch/value glide
- **Voice** — Single synth voice (source + ADSR + filter + LFO + effects chain). Its BitCrusher is heard only while engaged (bit depth < 32 or downsampling, as the REPL's `crush`); at the defaults the output bypasses it bit-exactly, peaks above ±1 included, and the crusher keeps running so engaging it mid-note holds the previous sample
- **Polyphony** — Multi-voice manager (pool allocation, voice stealing, mixing)
- **FMSynth** — Chiptune 4-operator FM synthesizer (8 algorithms, per-op ADSR/feedback, YM2612 spec — Sega Mega Drive sound). Algorithm 0-7 maps directly to YM2612 hardware. For general-purpose / DX7-class FM use `DXFMSynth`
- **DXFMSynth** — General-purpose DX7-style FM synthesizer: 6 operators × 32 algorithms (DX7 wiring table sourced from dexed/msfa). Per-op continuous ratio + fine detune (cents) + ADSR + feedback + velocity sensitivity, plus per-op PMS/AMS for the global LFO (sine/tri/sq/saw/S&H). NOT DX7-patch-compatible (no rate scaling, no key scaling level, uses ADSR instead of DX7's 4-stage rate/level envelope); just borrows the algorithm topology. Operator indexing `op[0]` = DX7 OP6, `op[5]` = DX7 OP1 (matches dexed storage order)
- **MatrixFM** / **MatrixFM6** — 4- / 6-operator FM with free routing (`BasicMatrixFM<N>`, built for N = 4 and 6; the operator count is a template parameter so loops and the N² matrix have compile-time bounds, and a MatrixFM6 patch that leaves operators 4–5 unrouted plays bit-identically to MatrixFM): `mod[src][dst]` is the peak phase deviation (FM index, radians, ≤ 4π) one operator puts on another, the diagonal is self-feedback (two-sample mean, as DXFMSynth), and `output[i]` (0 = modulator only) says what is heard, normalised by max(1, Σ outputs). Operators run in index order: lower-numbered sources modulate in the same sample, higher-numbered ones one sample late, so any wiring computes, loops included; the fixed order means rewiring never re-orders. Per op: ratio 0.5–32 + detune ±100 c, level, ADSR (stage times ≤ 30 s, where float stepping still holds them within 5 %), velocity sensitivity. Matrix, outputs and levels glide linearly over the glide time while sounding (`setGlideTime`, 0–30 s, default 10 ms; each glided value adds ≤ |Δ|/N per sample where it acts, scaled downstream by the indices and feedback it passes through; applied at once when idle; a new target mid-glide glides on from the current value; values computed in double as target − step·left, so neither long glides nor a target set every sample (a one-pole lag) stall on float resolution). Opt-in pitch glides at a constant rate in octaves: `setRatioGlide(true)` (ratio and detune over the glide time) and `setFrequencyGlideTime` (default 0 = `setFrequency` at once); a note start takes every target with no glide. The voice is active while a carrier sounds (live envelope, level > 0, output > 0; a modulator is heard only through one), so unrouted operators or modulators of a decayed carrier do not hold a percussive patch; then the note ends for every operator (at 2× after 23 more samples while the decimator rings out); `setFrequency` is per-sample safe with continuous phase (double-precision accumulators, so stacked/feedback timbres do not drift over long notes). `noteOn` on a sounding voice fades out over 1 ms (half-cosine) then restarts envelopes from 0 (a noteOff during the fade keeps its gate length; `isRestarting()` is true while the fade runs, and live changes made then are the new note's start values, so a change that should glide from the note's start is set once it is false); `setPhaseReset` (default on) zeroes phases and feedback history so every hit has the same attack. At 1× the alias is exactly the folded Bessel energy above Nyquist (tested to ±0.1 dB); opt-in `setOversampling(true)` runs at 2× into the 47-tap halfband (9–34 dB less alias for high-index, high-ratio patches, 11-sample latency, taken when silent). The note / glide / oversampling machinery lives in `detail::MatrixVoiceCore<N, Derived>` (CRTP), shared with MatrixSynth
- **MatrixSynth** / **MatrixSynth6** — 4- / 6-operator matrix voice on MatrixFM's machinery whose operators have a kind: Tone (shape morph sine → triangle → saw → square, band-limited tables crossfaded by instantaneous frequency; inputs phase-modulate), Noise (sine × random ±1 drawn at width × centre with constant-variance interpolation, so the level (RMS 0.5) does not depend on width; inputs deviate the centre linearly), Ring (wave · Π(1 − d + d·x̂), each input clamped to ±1 so the Ring stays within ±1 whatever feeds it), Fold (sin fold of wave + Σ d·x with gain / bias, first-order ADAA, 10 Hz DC blocker), Filter (TPT SVF low / band / high on Σ d·x, cutoff = ratio × base, Q 0.5–20, unity peak gain, input clamped to ±2(N − 1) so Filter loops stay finite). Edge amounts are 0–1 for every kind (Tone: × 4π rad); amount 0 is exactly no edge. Self-feedback on Tone / Ring / Fold only. Per op: looping envelope, pitch envelope (start ratio, 60 dB fall). A kind change on a sounding voice waits for the next note start (the latest call decides; kinds clamp to the enum); `next()` stages any values for the next note start (applied with no glide — pitch glides included —, the retrigger fade's tail keeps the live values; at 2× the first 23 output samples still carry the faded tail through the decimator). Shape tables are built once per process by the first constructor (5–8 ms: construct off the audio thread). All-Tone shape-0 patches are sample-identical to MatrixFM / MatrixFM6
- **Reverb** — Freeverb (8 comb + 4 allpass, size/damp/freeze, stereo out)
- **ReverbTank** — Shared reverb core: 8-line Householder FDN with Jot per-line absorption (low-frequency T60 exact), 2nd-order Butterworth damping per line (DC gain 1; TPT state-variable form, never bypassed — corner at 0.49·sr for no damping — so damp / size changes do not click), allpass-interpolated modulated lines (two quadrature LFOs as renormalised rotating phasors, no sin/cos per sample), Dattorro input diffuser behind a 20 Hz DC blocker, one all-line output tap split into L/R by two equal-length allpass decorrelators (L and R carry equal energy at every frequency, decorrelated diffuse tail) whose eight stage delays are slowly modulated (±2 ms, allpass-interpolated, eight rates 0.057–0.153 Hz) so a sustained partial's L/R phase difference keeps rotating: held notes are decorrelated at every pitch (time-averaged |ρ| ≤ 0.3, C2–C6) instead of ρ = cos Δφ(f) swinging from −0.94 to +1 with the note. Steady-state RMS gain √(T60 / 3.87 s). Freeze (lossless lines, input muted) glides in and out over 30 ms (`kFreezeRampSec`): input gain, line gains and a blend from damped to undamped line output move together, the damping filters keep running, so pressing or releasing does not click. Exposed in the REPL through HallReverb (tank + pre-delay)
- **HallReverb** — Pre-delay (0–120 ms) + ReverbTank. Size → T60 = 0.5 s · 60^size (size/damp/preDelay/modDepth/modRate/freeze, stereo out; freeze is click-free, 30 ms glide)
- **ShimmerReverb** — Pre-delay + ReverbTank + two pitch-shift voices (each −24…+24 st with its own level; 4-grain 100 ms overlap-add, each grain spliced in where it best matches the grains already playing, scaled by how coherently the grains add — unity-power for tones, diffuse material and short notes). Feedback mode (shift inside the tank, climbs every pass) or Input mode (shift once before the tank). Shimmer amount is an energy ratio per generation, independent of the T60; wet level matches HallReverb (pink noise, ±1 dB). Freeze holds in the same tank and stops injecting shifted sound, so the pitch never climbs while frozen; it glides in and out over the tank's 30 ms freeze ramp (no click)
- **PeakLimiter** — Lookahead brickwall limiter (threshold/release/lookahead). Attack ramps across the lookahead (min-hold of the per-sample target gain, running mean over N, release one-pole, final min with the outgoing sample's own target): the gain reaches its target as the peak arrives, ≤ (1 − g)/N per sample, |out| ≤ threshold exactly. `processStereo` links both channels (one gain from the louder side)
- **Compressor** — Peak envelope compressor (threshold/ratio/attack/release/makeup/knee)
- **Wavefolder** — sin(input * drive) wavefolder (West Coast timbre shaping, drive/mix). `setAntialiasing`: `Off` (default, plain 1× fold; mix 0 returns the input without calling sin), `Adaa` (first-order ADAA as sin(d·m)·sin(u)/u — no ill-conditioned difference; measured 8–12 dB less alias at saw 880–3520 Hz, drive 2–10; half-sample delay, cos(πf/sr) roll-off, −11.7 dB at 20 kHz), `Adaa2x` (ADAA at 2× between 47-tap halfband FIRs, `Antialiasing.h`; 15–22 dB less alias than Off, −2.2 dB at 20 kHz, 22.75-sample delay). Dry is routed through the same mean / filters, so dry and wet stay aligned at every mix
- **Waveshaper** — Memoryless shaper family beside AntialiasedTanh and Wavefolder, u = drive·x (drive 1–64; 64 = +36 dB brings −36 dBFS to the knee). Each side has its own ceiling: bias b ∈ [−1, 1] cuts one by 12·|b| dB (a₊ = 2^(−2·max(b, 0)), a₋ likewise for −b). `HardClip`: clamp(u, −a₋, a₊). `Asymmetric`: a·tanh(u/a) with a = a₊ for u ≥ 0, a₋ below — slope 1 at 0 on both sides, each side bends into its own ceiling; b = 0 is plain tanh (odd harmonics only) and b ≠ 0 adds even harmonics and DC. Dead zone w ∈ [0, 1] (`setDeadZone`, units of u; the unbiased knee is 1): curve(\|u\| − w) per side, 0 inside — small signals drop out (starved gating). The DC goes through a 5 Hz TPT one-pole high-pass with double state (`detail::DcBlocker`: two octaves under 20 Hz, where it costs 0.26 dB / 14°; τ = 32 ms clears an onset's DC step to −40 dB in 0.15 s; a float state would leave ≈ 1e−4 of DC at that corner): always in Asymmetric, in HardClip once biased since the last reset / mode change (an unbiased HardClip stays the bare clamp); `setDcBlocking(false)` removes it (Distortion runs its own). `setAntialiasing`: `Off` (default) evaluates `curve()` itself, bit-exact; `Adaa` / `Adaa2x` as Wavefolder, with antiderivatives G(u)/d in double that are continuous with continuous slope at every join (knees, dead-zone edges, 0) — per side with v = \|u\| − w: HardClip v²/2 then a·v − a²/2, Asymmetric a²·log cosh(v/a); even only at bias 0 — midpoint fallback below \|Δx\| = 1e−7. Measured at a 4567 Hz sine, drive 16–64: Adaa 11–12 dB, Adaa2x 24–26 dB less alias than Off
- **Distortion** — Overdrive (Waveshaper Asymmetric) / Fuzz (HardClip) with the circuit around the curve: x → tight pre-shelf → × sag → − bloom shift → curve → tight post-shelf → 5 Hz DC blocker → tone LP → × level compensation → mix with time-aligned dry → × level. Tight (corner 20–1000 Hz, 0–24 dB, default off): first-order low shelf (s + gω)/(s + ω) before the curve and its exact inverse after (the same TPT one-pole solved for its input) — flat below clipping, the lows reach the knee `amount` dB later (frequency-dependent clipping). Bloom (0–1, recovery 10 ms–1 s, default 0 / 100 ms): the operating point drops by o, which charges (1 ms) on bloom·max(u − clip point, 0) of the already-shifted u (clip point a₊, + the dead zone in Fuzz) — a grid-leak-biased stage — and recovers through the leak; capped at one knee width; loud notes go lopsided (even harmonics), then clean up. Sag (0–12 dB): an envelope of min(\|curve output\|, 1) (10 ms / 100 ms) lowers the drive by sag·envelope dB. Starve (Fuzz only): the Waveshaper dead zone. Tone: first-order LP 1 kHz–0.45·sr (default the top, ≤ 0.09 dB below 10 kHz). Level compensation comp(d) = r/curve(r) at r = −18 dBFS (EBU R68): a −18 dBFS input stays −18 dBFS at any drive (sine fundamental 0 to +2.1 dB). Dry path matches the curve's latency (x / two-point mean / own halfband pair with the mean at 2×). Drive 0–36 dB, bias, level ±24 dB, mix, Off / Adaa / Adaa2x (default Off)
- **Crossover** — Linkwitz–Riley 4th-order crossover, 2 or 3 bands (`setBandCount`), split frequencies 20 Hz … 0.45·sr (default 200 Hz / 2 kHz; the upper is raised to the lower if set below). Each split is two Butterworth TPT SVF sections (k = √2) per side, low = LP², high = HP²; LP² + HP² is the 2nd-order allpass, preserved exactly by the prewarped bilinear transform, so the bands sum to flat magnitude (each −6.02 dB at its split, 24 dB/oct slopes). 3 bands: split at f₁, split the high side at f₂, and pass the low band through the f₂ allpass (one SVF, x − 2k·BP) so low + mid + high = AP₂·AP₁·x. Seven SVF stages a sample (two bands: three); setters return early on unchanged values, otherwise two tan() — frequencies can move every block or sample (TPT)
- **MultibandDynamics** — Upward + downward compression per band of a 3-band Crossover. Per band: mean square through a 10 ms one-pole (× time scale) read in dB (floor −150 dB), the static curve on that level, then attack / release ballistics on the gain in dB (attack while the gain falls, release while it rises; it snaps to its target within 1e−6 dB, so it never decays into denormals). Smoothing the level instead would leave it climbing from the −150 dB floor through the boost range for milliseconds and lift every onset after silence by up to the cap; on the gain, a full-scale onset crosses the boost range within ≈ 10 samples and moves the gain < 0.1 dB. The window's ripple biases a steady gain by at most its own amplitude (±0.035 dB at 1 kHz), so the ratio holds (an asymmetric one-pole on x² would settle above the true mean square). The curve: above the upper threshold −(L − T_u)(1 − 1/R_down); below the lower threshold min((T_l − L)(1 − 1/R_up), cap, L − floor), so the boost is withdrawn 1 dB per dB toward the floor (output level continuous and monotonic) and nothing at or under the floor is boosted. Defaults T_u −12 dBFS 4:1, T_l −40 dBFS 4:1, attack 10 ms, release 100 ms, floor −90 dBFS (16-bit TPDF-dithered silence is −96.3 dBFS, + 6 dB), cap 21.43 dB = the default curve's own largest boost, (T_l − floor)·r/(1 + r) with r = 0.75 (so the default curve is uncapped and the cap holds that maximum when the curve is widened). Band factor 1 + depth·(g·o − 1): the dry is the crossover's band sum (phase-aligned with the bands — the raw input added to the allpass-shifted bands would notch where the allpass product passes an odd multiple of −180°: at the split itself for one split, beside the two splits for three, 183 Hz / 2.19 kHz with the defaults), and depth 0 is that sum bit for bit; latency 0. Global time scale 0.1–10 (RMS window, attack, release; the scaled attack / release stay ≥ 0.1 ms / 1 ms); per-band output gain ±40 dB; `process(x)` and stereo-linked `process(l, r)` (one gain per band from the louder channel's mean square)
- **FeedbackBuffer** — Long circular buffer looper (record/overdub/playback, feedback/mix)
- **UnisonOscillator** — Stacked detuned oscillators (voice count, detune spread in cents; `setDetune` returns early on an unchanged value). Analog drift LFO evaluated every 32 samples with the frequency ratio interpolated linearly (≤ 8e−5·amount cents of error at 6 Hz); `setDriftAmount(0)` restores the undrifted frequencies
- **SVFilter** — Trapezoidal integrated SVF (LP/HP/BP/Notch, modulation-safe, Cytomic TPT)
- **CombFilter** — Feedback comb filter with damping (Karplus-Strong / metallic textures)
- **AllpassFilter** — Schroeder allpass diffusor (direct-form II, integer-sample delay). Flat magnitude response (|H(e^jω)| = 1); reshapes phase / spreads impulses in time. Building block for diffusion networks (Freeverb-style tails, Gardner reverbs, sparse-impulse diffusors). `g` clamped to `[-0.99, 0.99]` to keep the pole inside the unit circle
- **FormantFilter** — 3 parallel bandpass SVF, vowel morph over 11 vowels (vocal character shaping): `setMorph` 0–10 = A, E, I, O, U (unchanged), then ʊ, ʌ, æ, ɛ, ɪ, ɝ — back to front across the F1/F2 plane, r-coloured ɝ last, so neighbours interpolate through plausible vowels. The added vowels are Peterson & Barney (1952) adult male averages × 1.16 (their reported female/male ratio, the voice range of A–U) with the per-formant mean gains of A–U (1 / 0.52 / 0.23). `setShift(semitones)` multiplies every formant by 2^(s/12), independent of the input pitch, clamped to ±12 (adult male → child is ≈ ×1.35 ≈ +5 st); 0 is bit-identical with no shift; shifted cutoffs clamp at 0.45·sr. `kNumVowels`, `kMaxMorph`, `kMaxShiftSemitones` are public
- **HarmonicWavetable** — 128-table morphing wavetable (additive harmonic series, band-limited, continuous morph). The tables are sample-rate independent (≤ 128 harmonics in 256 samples), built once per process in a function-local static and shared by every instance (`prepare` ≈ 10 ms the first time, free after)
- **FunctionGenerator** — West Coast rise/fall envelope (Make Noise 0-Coast Contour, MATHS rise/fall), shared curve, one-shot or self-cycling LFO, end-of-cycle pulse for inter-module routing
- **KarplusStrong** — Plucked-string synthesis (noise burst → LP-filtered delay-line feedback), freq / decay / damping / exciter; loop gain compensates for filter loss so the -60 dB tail length matches `setDecay` even under heavy damping; the line delay is one period minus the LP's phase delay at f0 (fraction solved through the linear interpolator's phase), so the loop rings at the set pitch for any damping (the one-pole's dispersion still sharpens partials 2-3 at high pitch × heavy damping: median of partials 1-3 within ±10 cents up to damping ≈ 0.65 at C6); the exciter puts no DC into the loop (which passes DC at gain g): the burst stays as drawn — at low pitch its sum is also what drives the low partials — and the opposite of its sum is spread as a constant over one loop length, which has no component at the harmonics, so < 1 % of a pluck's energy sits below 30 Hz; the exciter level is taken at `pluck()`; exciter tone (`setExciterTone`, taken at `pluck()`, each pluck rings out with its own brightness, decay untouched): 0.5 = the raw burst (bit-exact, no filter arithmetic), below = unity-DC one-pole LP on the burst with release time 0.5 ms · (1 − 2·tone) (soft finger, ≈ 318 Hz corner at 0), above = first-order high shelf around 2 kHz, at 1 +3.5 dB at 2 kHz rising to +5.4 dB at Nyquist (hard pick); the filter starts from 0 each pluck and its tail runs on with zero input to the end of the correction window, and the sum cancellation and ±1 scaling are computed on the filtered exciter (so a hard pick at full level has its low partials ≈ 5 dB lower)
- **ModalResonator** — Bell engine (`setFundamental` / `setPartialRatio` / `setPartialDecay` / `setInharmonicity` return early on unchanged values): N parallel BPs (modes) with per-partial Q derived from decay (`Q = π × fc × decay / ln(1000)`), struck by a short noise burst; piano-string inharmonicity stretch (`f_i = fundamental × ratio_i × sqrt(1 + B × ratio_i²)`); Nyquist-muted partials; per-partial output gain (`setPartialGain`, default 1.0, clamped `[0, 4]`) for Rings-style Position-knob amplitude shaping — `gain=0` mutes audibly but preserves BP state for reintroduction
- **GranularProcessor** — Granular cloud (ring buffer + Hann-windowed grain pool), grain rate / size / pitch spread / pitch offset (bipolar transposition centre, `[-24, +24]` st, default 0 = unity — combined semis window is `pitchOffset ± pitchSpread`) / position scatter / freeze / sound-on-sound (`setSos`, write `input·(1−a) + existing·a`; 0 = overwrite, 1 = freeze) / reverse grains (`setPlaybackDirection`, latched per grain; they fade through the write-head seam, ≈ 2 ms each way) / RNG seed (`setSeed`, survives `reset()`; seed 0 is remapped because xorshift32 cannot leave state 0) / opt-in phase-keeping rate changes (`setGrainRateKeepingPhase`: the time to the next spawn is scaled by oldRate / newRate so a rate rise is heard at once; same as `setGrainRate` when either rate is 0, a no-op at the current rate, and near-zero rates hold the timer at FLT_MAX so a later rise spawns again — `setGrainRate` alone is unchanged); grain length is independent of speed and direction; pool-exhaustion graceful; deterministic given a fixed RNG seed
- **HarmonicOscillator** — Plaits-style additive engine: sum of up to 32 harmonically-related sines, Plaits-style LOW/MID/HIGH band amplitudes with within-band taper (`shape`), per-partial amplitude override; partials above Nyquist silently muted; deterministic phase init
- **BowedString** — Bowed-string physical model (sustained sibling of `KarplusStrong`). Two-segment digital waveguide split at the bow (Smith / STK `Bowed` layout): bridge segment ending in −g·LP, nut segment ending in −1, loop tuned to exactly one period; bow junction is Smith's bow table `φ(Δ) = Δ·min(1, (|Δ|/w + 0.75)^−4)` with stick width `w = pressure × 6 × |v_bow|` (pressure is force relative to bow speed — speed only scales the level), so the string moves in Helmholtz motion at f0 (no period doubling). `minimumPressure()` returns the Schelleng threshold from the linearised loop's characteristic equation (depends on pitch / position / damping, not on bow speed). Position 0.02-0.45 (bridge segment ≥ 2 samples); damping sets ring-out 10 s → 1 s and the bridge LP (coefficient ≤ 0.35); bow speed is smoothed (5 ms)
- **LowPassGate** — Vactrol / Buchla-292-style Low-Pass Gate: single `trigger(velocity)` fires a ~1 ms exponential attack + `damping`-controlled exponential fall (80 ms → 600 ms log-linear) that drives BOTH a VCA and a VCF (Biquad LP, cutoff exponentially mapped from 50 Hz at envelope=0 to `brightness`-controlled peak at envelope=1). `process(carrier)` takes an external tonal source
- **LowPassGateVoice** — Carrier-bundled LPG: morphing saw↔square `Oscillator` through `LowPassGate`. Matches a 3-knob Tone / Damping / Brightness UI directly
- **Chorus** — Multi-voice bucket-brigade chorus (fixed ~12 ms base delay + LFO-modulated fractional taps, 1–8 voices). Voice-to-voice LFO phase `spread` gives stereo decorrelation via equal-power pan-per-voice; negative feedback + short depth yields flanger tone from the same primitive. `processMono` / `processStereo` share one write buffer; the stereo tap uses an equal-power pan-per-voice law so the mono sum stays energy-consistent regardless of voice count. Denormal-guarded feedback path
- **Phaser** — Serial first-order allpass phaser (2–8 stages), LFO-swept break frequency in log-Hz around a fixed centre (depth = 1 → ±2 octaves). Notches sit at frequencies where cumulative cascade phase = ±π (≈ 0.414·centre and 2.414·centre for a 4-stage cascade); AT the centre itself cumulative phase is a full turn back to 0 → dry + wet in phase → a peak, not a notch. Feedback tap is `tanh`-limited (analog-op-amp behaviour by design) so the loop stays bounded even at the ±0.95 clamp edge. Denormal-guarded per-stage state

### Design Principles
- **JUCE-free** — no JUCE headers in the library; JUCE stays in the plugin layer
- **Real-time safe** — no allocation after construction, no exceptions, no locks
- **Mono-first** — primitives process mono (`float` in/out); stereo routing, panning, and M/S are the plugin layer's responsibility. Exception: algorithms that are inherently stereo (e.g. Reverb, PingPongDelay) may output L/R
- **No mod matrix** — modulation routing is the plugin layer's responsibility. Primitives just expose per-sample-safe setters; the plugin calls `set<Param>()` each sample with base + mod values
- **Testable** — every primitive has Catch2 tests with absolute-level assertions
- **Namespace** — everything lives under `ideath::`
- **Output levels** — most primitives output ±1.0 for ±1.0 input, but resonant filters and reverbs can exceed this significantly. The plugin layer MUST place a PeakLimiter after the signal chain. Per-primitive output ceilings for ±1.0 input:

  | Primitive | Max output | Cause |
  |-----------|-----------|-------|
  | Reverb | ±1.5 | kWetScale=3, multi-comb sum |
  | HallReverb / ShimmerReverb | ±35 | steady sine parked on the strongest tank mode at size 1 (T60 30 s): peak/mean modal power 2·T60 / (6.908·ΣL) = 16.9 × broadband power gain 30 / 3.87 = 7.75 → amplitude 11.4, × 3.03 for the strongest of ≈ 10⁴ Rayleigh-distributed modes (paper worst case with modulation off; modulation smears the modes and program material sits far below). Shimmer's wet output is RMS-normalised to the Hall level |
  | FormantFilter | ±10.2 (steady sine) | 3 parallel BPs, each peaking at Q = 1/k (10 at resonance 1), weighted by gains ≤ 1 and summed: the largest steady sine gain max_f \|Σ gᵢ·BPᵢ(f)\| over morph 0–10 (step 0.05), shift ±12 st and 22.05–96 kHz is 10.14, vowel A (F2's skirt adds to F1's peak). Onset transients can ring above the steady gain |
  | SVFilter | ±Q (up to ±50) | resonant peak at cutoff, Q=1/(2−2×resonance); resonance is clamped to 0.99 → Q = 50 |
  | Biquad | ±Q | resonant peak, Q passed directly |
  | UnisonOscillator | ±√N (up to ±4) | N voices in-phase, gain comp ÷√N |
  | ModalResonator | ±N × max(gain) (up to ±64) | N parallel BPs with per-partial Q derived from decay; BP output multiplied by Q to compensate 0 dB-peak normalisation → per-partial peak ≈ 1, then × per-partial gain (default 1, `[0, 4]`) → N partials sum to ≈ ±N × max(gain) in worst-case phase alignment (paper worst case only — typical strike output stays well below because per-partial impulse responses don't peak simultaneously and Position-style weightings redistribute rather than uniformly amplify) |
  | HarmonicOscillator | ±N (up to ±32) | N partials at amp 1.0 sum to ±N in worst-case phase alignment; typical observed peak ≈ √(N/2)·√(2 ln M) ≈ ±18 over a 1 s window of random-phase init |
  | BowedString | ±3.0 | output is 0.25 × the velocity wave arriving at the bridge. No closed-form bound: the ideal Helmholtz bridge wave peaks at v/(2β), growing toward the bridge, and Raman ripple rides on top. Measured envelope over every pitch (30 Hz-19.8 kHz) × position × damping × pressure corner at full bow speed, with a bow reversal and release: 2.8 → ±3.0 contract |
  | LowPassGate / LowPassGateVoice | ±1.3 | LP DC gain = 1, RBJ LP Q=0.707 peaks at ≈ +1 dB ≈ ×1.12; envelope ∈ [0, velocity], velocity ≤ 1, carrier ∈ [−1, 1] → `LP-peak × envelope × carrier` ≤ 1.12 with brief cutoff-sweep transients up to ~1.2 |
  | Chorus | ±1.3 | wet bus is mean of N voices, each a fractional read from a delay buffer written with `in + wet·fb` and `fb ∈ [-0.9, +0.9]` → wet ∈ [−1/(1−fb), 1/(1−fb)] steady state → clamps loop peak to ±10 but musical input keeps typical peak ≈ ±1; ±1.3 covers the transient overshoot from mix + feedback interference under sinusoidal input |
  | Phaser | ±1.0 | first-order allpass has unit magnitude, cascade of N stages is also unit magnitude; feedback tap runs through `tanh` so `x = in + tanh(fb·last)` bounds the loop input to ±(1 + 1) = ±2 → after unit-magnitude cascade and mix ≤ 1 → output stays within ±1.0 in steady state (measured peak 0.71 for 6-stage fb=0.9 silent-decay test) |
  | Wavefolder (Adaa2x) / Saturation::AntialiasedTanh (Adaa2x) | ±1.59 (Wavefolder below mix 1: ±3.46) | paper bounds from the halfband FIR L1 norms: downsampler Σ|h| = 1.59 on a ±1 2× signal; below mix 1 the upsampled dry can itself overshoot by the upsampler's 2Σ|g| = 2.18 → 1.59 × 2.18 = 3.46. Needs sign-alternating content at the filter edges to approach either; Off / Adaa stay within ±1 |
  | MultiShapeWavetable | ±1.05 | every table (each shape at each mipmap level) is peak-normalised to 1.0; linear sample interpolation, the shape morph and the mipmap crossfade are convex mixes of table values, so \|out\| ≤ 1 up to float rounding for `process()` and `readAt()`; 0.05 of headroom in the contract |
  | WavetableBank | ≤ the largest built table: harmonic frames ≤ 1.053·Σ\|aₕ\|; sample frames of peak P: a square ±1.21·P (level 0) to ±1.274·P (fundamental-only levels), ±4.39·P paper bound | int16 values stay within their table's peak and every blend (interpolation, frame, level, swap fade) is convex. Harmonic frames: droop pre-compensation ≤ 1/sinc²(1/8) = 1.053 × the in-phase sum. Sample frames: band-limiting overshoots — a square's Gibbs overshoot 1.18 at level 0 (1.21 with the droop pre-compensation), 4/π / sinc²(1/64) = 1.274 where only the fundamental is left; any source is bounded by the band-limiting kernel's L1 norm per level, 4.39 at level 0 (512 harmonics of a 2048-sample source) down to 1.27 at level 9 |
  | PolyBlep | within the levels around each step; a slope change of s per sample moves the two corrected samples by ≤ \|s\|/6 | the step correction is the jump convolved with a non-negative unit-area triangle, so corrected samples lie between the levels before and after; the polyBLAMP residual peaks at 1/6 |
  | MatrixFM / MatrixFM6 | ±1.0 (±1.59 at 2×) | out = Σ outputᵢ·yᵢ / max(1, Σ outputᵢ) with outputᵢ ≥ 0 is a convex combination (weights sum ≤ 1) of operator outputs yᵢ = sin × envelope × level × velocity factor, each factor ≤ 1 → \|out\| ≤ 1 for any wiring, feedback or loop. With `setOversampling(true)` the halfband decimator's L1 norm Σ\|h\| = 1.59 applies to the ±1 2× signal (paper bound, as Wavefolder Adaa2x) |
  | MatrixSynth / MatrixSynth6 | ±1 (Tone / Noise / Ring only), ±2 with Fold, ±2.5·2(N − 1) = ±15 / ±25 for any patch (±1.59× that at 2×) | outputs are a convex combination of operator outputs. Tone and Noise ≤ 1 by construction; Ring ≤ 1 for any inputs (each clamped to ±1, so every factor is within ±1); Fold's DC blocker has Σ\|h\| = 2; a Filter is normalised to unity peak gain and its transient Σ\|h\| is ≤ 2.5 over the cutoff × Q range (fixed cutoff and Q; the TPT form stays stable while they move), on an input sum clamped to ±2(N − 1), the most N − 1 non-Filter sources reach — so Filter chains and loops stay within the same bound |
  | DXFMSynth | ±1.5 | output is `Σ carriers / carrierCount × 0.85`; each carrier saturates at ±1 (sin × env × level × velFactor ≤ 1 × 1 × 1 × 1), so the worst-case in-phase sum equals `numCarriers × 1 ÷ numCarriers × 0.85 = 0.85`. Headroom up to ±1.5 covers transient overshoot from heavy feedback (op feedback × 2π can push the operator output above 1 briefly before the 2-sample averaging tail damps it) |
  | KarplusStrong | ±1.0 per pluck, ±5 with re-plucks | one pluck: its exciter writes within ±1 and never overlaps itself in the line, loop gain < 1 → ±1.0. Plucks on a still-ringing string add on purpose (linear loop, like a real string): independent noise bursts sum in power, ≈ √N for N plucks still ringing, no closed-form peak bound. Measured envelope with re-plucks every 25 ms (a 40 Hz retrigger of a held note) over pitch 30 Hz-5 kHz × damping 0 / 0.5 × decay 1 / 5 s × tone 0 / 0.5 / 1, 20 s each: 4.8 (30 Hz, damping 0, decay 5 s — every 4th pluck lands at nearly the same place in the loop, 4 × 1103 ≈ 3 × 1470); 4.0 at 10 Hz re-plucks, 1.7 at 2 Hz → ±5 contract for re-plucks ≥ 25 ms apart |
  | Waveshaper | unbiased HardClip ±1; with the DC blocker (Asymmetric, biased HardClip) ±2 paper (±1.59× both at Adaa2x) | Unbiased HardClip: clamp, and ADAA is a mean of clamped values. With the blocker: the curve lies in [−a₋, a₊]; the blocker subtracts a one-pole low-pass of it whose impulse response is non-negative, so \|y\| ≤ a₊ + a₋ ≤ 2 (a signal held at one ceiling that jumps to the other); DC-free program stays near ±1. Adaa2x: downsampler Σ\|h\| = 1.59 |
  | Crossover | per band 2.74 (low) / 4.15 (mid) / 3.64 (high); 2 bands 2.25 / 2.96 (44.1–192 kHz) | the bands sum to an allpass (input magnitude); a band alone is bounded by its impulse response's L1 norm, computed over split frequencies 20 Hz–0.45·sr (25 log steps each); the norms rise slightly with the sample rate toward the analog filters', so the 192 kHz figures bound every rate from 44.1 kHz (48 kHz: mid 4.02, high 3.63) — the high-pass impulse's leading spike and the Butterworth² overshoot. Program material stays near ±1 per band |
  | Distortion | ±0.94 at defaults; paper ±1387 | level·(mix·2·L·comp(d)·k/g + (1 − mix)·k_dry·max\|x\|): the curve within ±1, the tight post-shelf 1 + ((1 − g)/g)·LP with L1 ≤ 1/g (g = 10^(−tight/20), ×15.85 at 24 dB), the DC blocker ≤ 2 (a signal held at one side that jumps), the tone LP's L1 L = max(1, 2G), G = tan(πf/sr)/(1 + tan(πf/sr)) — its pole goes negative above sr/4, so the impulse alternates: 1.727 at the default 0.45·sr top, comp ≤ 1.006 (0.272 at the default 12 dB); k = 1.59 at Adaa2x (downsampler Σ\|h\|), k_dry 1 / 3.46. Paper worst case: drive 0 dB, tight 24 dB, level +24 dB, Adaa2x — a low square lifted by both 24 dB stages. Program at defaults stays near its input level (−18 dBFS in → −18 dBFS out) |
  | MultibandDynamics | ±81 at defaults (paper; ±77 at 48 kHz) | Σ band L1 norms ≤ 6.84 (6.55 at 48 kHz) × the largest band factor max(1, 10^((cap + output gain)/20)) (the 1: the dry part at depth < 1; cap 21.43 dB → ×11.8): on a jump from a quiet passage the boost still in force multiplies the onset until the attack withdraws it (an onset after silence is not boosted: the gain, not the level, carries the ballistics). Steady tones come out per the curve |
  | All others | ±1.0 | oscillators, envelopes, noise, saturation, delay, etc. |

## Conventions

- C++17 (matches JUCE plugin projects)
- TDD: write failing tests first, then implement
- All DSP parameters are raw physical units (Hz, seconds, dB) — normalization happens in the plugin layer
- Header in `include/ideath/`, implementation in `src/`, test in `tests/test_<Name>.cpp`
- No `using namespace` in headers
- **Denormal protection** — every primitive with feedback state must guard against denormalized floats. Two patterns:
  - **DC offset** (`+ 1e-25f`): for linear feedback state (filters, delay buffers). Applied to: SVFilter, Biquad, MatrixSynth (Filter state, Fold DC blocker), Reverb combs/allpasses, ReverbTank (lines, damping, diffusers, decorrelators, DC blockers) and through it HallReverb / ShimmerReverb, DelayLine, FeedbackBuffer, GranularProcessor (SOS path only), BowedString (both segment buffers, bridge low-pass), Crossover (SVF states) and through it MultibandDynamics, Waveshaper (DC blocker), Distortion (tight pair, tone, DC blocker).
  - **Flush-to-zero threshold**: for exponential decays (envelopes, compressor). Applied to: DecayEnvelope, AdsrEnvelope, PeakLimiter, Compressor, Portamento, BowedString (bow-speed smoother), MatrixFM / MatrixFM6 (through their AdsrEnvelopes: the feedback history is sine × envelope gain, exactly 0 once an envelope flushes; the 2× decimator is an FIR), MultibandDynamics (mean squares flushed below 1e−20, 50 dB under the detector floor; band samples below 1e−15 squared as 0; the smoothed gain snaps to its target within 1e−6 dB), Distortion (bloom shift and sag envelope flushed below 1e−12).
  - New primitives with feedback MUST use one of these patterns. See `eede258` for the original reference.
- **Parameter clamping** — setters must clamp to valid ranges (`std::clamp`, `std::max`) before storing or computing coefficients. Frequencies to `[minHz, sampleRate * 0.45]`, Q/resonance to `[floor, ceiling]`, time values to `[small positive, max]`. Never trust caller input in `set<Param>()`.
- **Phase wrapping** — phase accumulators must wrap via `phase -= std::floor(phase)` every sample to stay in `[0, 1)`. Prevents float precision loss over long playback. See `bd500ec` for a case where missing wrap caused drift.
- **Crossfades between decorrelated signals** — use equal-power (`cos²+sin²=1`), not linear. A linear crossfade between two uncorrelated signals produces a ~3 dB RMS dip at the midpoint; equal-power keeps the summed RMS constant. Applies to FeedbackBuffer loop-seam (`src/FeedbackBuffer.cpp`) and applied to the former ShimmerReverb freeze blend (since replaced by freezing in the tank); a lookup table is OK for real-time paths that can't afford `cos` / `sin` per sample. See commits `c924a7f`, `87d001c`.

## Adding or Changing a Primitive

1. Create `include/ideath/Foo.h` with the interface
2. Create `tests/test_Foo.cpp` with tests (must fail initially)
3. Create `src/Foo.cpp` with the implementation
4. Add source files to `CMakeLists.txt` (`target_sources` for lib, `add_executable` for tests)
5. `make test` — all green
6. Update Primitives list in `CLAUDE.md` and `README.md`
7. **Wire the primitive into the REPL** — required for any primitive that produces or transforms audio (the "REPL exposure guideline" above is not optional, it's part of the definition of "done"). For a source: add to `SourceType` in `tools/repl/SharedState.h`, add `VoiceParams` fields for its setters, add a member + `prepare()` call in `tools/repl/AudioEngine.{h,cpp}`, switch case in the source-dispatch in `AudioEngine::process()`, command parser entry in `tools/repl/CommandParser.cpp`, help-text line, and `tools/repl/COMMANDS.md` row. For an effect: same minus the source dispatch. Primitives that only bundle other primitives (Voice, Polyphony) are exempt because the REPL itself is that role. Skipping this step means downstream plugin work can't audition the primitive against the reference engine.
8. **Run `/audit` (the audit skill)** — required for any new primitive or non-trivial change to an existing one.  History has shown narrow per-file review misses entire bug classes (canonical-reference omissions, reversed signs that match a correct comment, switch/case copy-paste, fixes that were applied to the REPL but not the library).  The audit skill at `.claude/skills/audit.md` is structured around the bug families that have actually shown up here.
9. **Run `make bench`** — required for any new primitive or change that touches a hot loop / `process()` body.  The bench suite at `benchmarks/bench_primitives.cpp` exists to catch performance regressions before they reach the downstream plugin / iOS targets where headroom is tight.

Steps 7–9 are not optional polish — they are part of the definition of "done" for primitive work.  Skipping them is how we got the bugs that prompted this checklist.  When in doubt about whether a change qualifies as "non-trivial", run them anyway; they're cheap compared to debugging a regression in the plugin layer.

## Testing Conventions

- Every primitive must have corresponding tests in `tests/test_<Name>.cpp`
- Tests must verify at minimum:
  - **Output range** — bounds checks (e.g., `[-1, 1]`)
  - **Expected behavior** — correct frequency, waveform shape, timing, etc.
  - **Reset/state** — `reset()` returns to initial state
  - **Edge cases** — parameter clamping, zero/extreme values
- Use absolute assertions: `REQUIRE`, `REQUIRE_THAT(x, WithinAbs(y, tol))`
- Tag all tests with the primitive name: `[osc]`, `[wavetable]`, `[delay]`, etc.
- No allocation in test loops (mirrors real-time constraint)
- **Threshold justification** — every numeric threshold (tolerance, bounds, RMS, timing) must have a derivation in the adjacent comment: physics formula, mathematical identity, or spec value. "Allow ±5%" requires stating what the 5% is relative to and why 5% and not 1% or 20%. Setting a threshold by running the implementation and using the observed value is prohibited — that is fitting the test to the code, not specifying behavior.
- **Parameter boundary behavior** — test that clamped extremes produce musically/physically correct results, not just "no crash". Examples: cutoff at 0 Hz → near-silence, cutoff at Nyquist → near-passthrough, feedback at 0.0 → no recirculation, Q at minimum → flat response.
- **Long-run stability** — primitives with feedback or phase accumulators must be tested for at least 10 seconds of continuous processing to catch precision drift and denormal accumulation that 1-second tests miss.
- **Extreme parameter combinations** — test pairs or triples of extreme parameters together (high Q × high cutoff × hot input, max feedback × max delay × max drive, etc.). Individual-parameter edge cases are necessary but not sufficient for a shared DSP library.

## Primitive API Conventions

Every primitive follows the same interface pattern:

- `prepare(float sampleRate)` — initialize with sample rate, call `reset()`
- `reset()` — return to initial state (zero phase, clear buffers)
- `set<Param>(...)` — parameter setters, precompute coefficients
- `process(...)` — per-sample processing, returns `float`
- Parameters are raw physical units (Hz, seconds, dB)
- No allocation in `process()` — real-time safe
- Default-constructible with sensible defaults (44100 Hz sample rate)

## Integration with Plugin Projects

In the plugin's `CMakeLists.txt`:

```cmake
add_subdirectory(path/to/ideath)
target_link_libraries(MyPlugin PRIVATE ideath)
```

Then `#include <ideath/Biquad.h>` etc. in plugin code.

## Next Steps

### Primitives — Effects (outstanding ports)
Shipped primitives are listed in the **Primitives** section at the top of this
file. Outstanding ports:
- [ ] StutterBuffer — slice repeat glitch, crossfade boundaries

### Robustness / Refactoring
- [ ] UnisonOscillator — improve gain compensation (account for waveform harmonic richness)
- [ ] Library-wide NaN hardening of setters — every primitive's `set<Param>` uses `std::clamp` / `std::max` for finite-range enforcement, but all of these propagate NaN per IEEE 754 (`std::max(NaN, x)` → NaN, `std::clamp(NaN, …)` → NaN). A single NaN from an upstream modulation source corrupts filter coefficients / delay indices / envelope state permanently. Decide policy: (a) add an `isfinite`-guarded front door at each setter, (b) rely on the plugin layer to sanitise, or (c) treat NaN as user error and document it. Current behaviour matches Biquad's pre-migration behaviour (not a regression), but worth a deliberate decision

### Performance baseline
Minimum target: **iPhone 14 (A15), 128 samples @ 44.1kHz** (≈2.9ms buffer).
ideath must deliver performance that fits this budget. The ns/sample baseline
for each primitive is measured by `make bench` and recorded in
`benchmarks/BASELINE.md`. The actual ns/sample ceiling per primitive will be
established from A15 real-device profiling (TODO) and becomes a fixed library
constraint once set.

Rules:
- Any new primitive or change to a `process()` hot path must update the baseline.
- A regression of **>20% ns/sample** vs baseline is a blocking issue — investigate before merging. (20% is a provisional threshold before A15 profiling; revisit once the per-primitive ceiling is established.)
- The baseline is measured on the development machine; absolute values are not portable, but relative changes are meaningful.

### Performance / SIMD (future)
Identified candidates, ordered by expected ROI:
- [ ] Reverb comb banks — 8 independent filters, process 4 in parallel (SSE) → 3-6x
- [ ] ReverbTank lines — 8 independent reads / damping filters per sample, process 4 in parallel → 2-4x
- [ ] UnisonOscillator voice loop — up to 16 oscillators, independent phases → 3-4x
- [ ] Polyphony voice mix — process 4 voices in parallel with active mask → 2-4x
- [ ] ShimmerReverb voices — splice-search correlation (5 ms window × 12 ms span every 25 ms per voice) is a dot product → 4x with SIMD
- [ ] Wavetable sine generation — one-time init loop, trivially vectorizable → 4-8x

Prerequisites: benchmark suite (Catch2 BENCHMARK) to measure before/after.
Approach: start with `-march=native` compiler flag + `#pragma omp simd` for
low-hanging fruit. SoA refactoring for Polyphony/Reverb only if benchmarks justify.

### Test threshold audit
Every numeric threshold (tolerances, bounds, RMS, timing) in the test suite
must have a physical or mathematical justification. A threshold without a
reason is a threshold that might have been fitted to a broken implementation.

Audit cadence: review one file at a time. A file is marked audited only after
every threshold in it has a stated derivation. Per-file audit status and a
compressed summary of each file's key derivations live in
[tests/AUDIT.md](tests/AUDIT.md) — consult that index when a test fails with
an unexpected delta and you need to know where a bound came from.

When a new test file is committed, add it to the **Unaudited** section of
`tests/AUDIT.md` and graduate it to the main table once its derivations are
documented.

### Other
- [ ] Plugin project — JUCE VST3/AU or iOS AUv3

## Docs, Code, and Commits

- All in English
- Commit messages: imperative mood, concise
