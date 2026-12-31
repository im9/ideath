# Changelog

All notable changes to `ideath` should be documented in this file.

The format is based on Keep a Changelog, adapted for the project's current stage.
`ideath` follows semantic versioning as described in [VERSIONING.md](VERSIONING.md).

## [Unreleased]

### Changed

- `UnisonOscillator::setFrequency` returns at once on an unchanged value (less
  than half the cost for a caller that sets it every sample), and a
  default-constructed instance plays the default 440 Hz without `prepare()`
- `BowedString` rebuilt as a two-segment waveguide (bow splits the string into
  bridge and nut segments, Smith / STK bowed-string layout) with a bow-table
  junction. The old single loop applied the friction map once per period and
  period-doubled: at the pressures where it began to speak ≈ 100 % of the
  energy sat on (n+½)·f0 (an octave low), and it went chaotic above them. The
  new model sounds f0 in Helmholtz motion. Public setters unchanged; semantics:
  pressure is now bow force relative to bow speed, position is the bow's
  distance from the bridge (clamped to 0.02-0.45, was 0.02-0.5), damping maps
  to a 10 s → 1 s ring-out (was 10 s → 0.1 s) plus a bridge low-pass.
  Output ceiling ±3.0 (was ±2.0). `kFrictionK` / `kFrictionScale` removed;
  `setBowVelocity(0)` with pressure no longer self-excites
- `KarplusStrong` tuning: the line delay is one period minus the in-loop
  low-pass's phase delay at f0, recomputed on pitch and damping changes. The
  loop was a whole LP phase delay too long and rang flat (−10 c at C4 /
  −38 c at C6 with damping 0.5)

### Added

- `Biquad::retuneBandpass(freqHz, q, sampleRate, ringGain)`: `setBandpass` that
  carries the filter's ring over to the new tuning
- `FMSynth::setFrequency` / `DXFMSynth::setFrequency`: pitch changes on a
  sounding note with the phases running on
- REPL: `harmwt <morph> <freq>` plays `HarmonicWavetable`
- `BowedString::minimumPressure()` (and a static overload taking sample rate,
  frequency, position, damping) — the Schelleng minimum pressure, from the
  linearised loop's characteristic equation
- `KarplusStrong::getLineDelaySamples()`

- `SpringReverb` — spring reverb with `HallReverb`'s setters, T60 map and
  level: four coupled dispersive loops behind a 64-section onset chirp, exact
  T60 in every band including the transition region, click-free freeze.
  REPL: `reverb spring`
- `GranularProcessor` additions, all bit-identical to the previous behaviour
  at their defaults: `setSos(amount)` overdubs instead of overwriting (1 keeps
  the buffer and holds the write head, same as freeze);
  `setPlaybackDirection(reverse)` launches backward grains, which fade through
  the write-head seam; `setSeed(seed)` sets the RNG seed that `reset()` returns
  to. REPL: `granular sos`, `granular reverse`, `granular seed`
- CMake package export and install support for `find_package(ideath CONFIG REQUIRED)`
- Exported CMake target namespace `ideath::ideath`
- GitHub Actions CI for Linux and macOS build/test/install/package-consumer verification
- Contributor guide in [CONTRIBUTING.md](CONTRIBUTING.md)
- Versioning and release policy in [VERSIONING.md](VERSIONING.md)
- Assessment document in [ASSESSMENT.md](ASSESSMENT.md)
- Catch2 benchmark executable and `make bench` workflow for primitive and reference-chain timing
- New primitives: `TapeDelay`, `CombFilter`, and `FormantFilter`
- REPL commands for `TapeDelay` and `CombFilter`
- `AREnvelope` — attack/sustain/release envelope for slow per-layer fades
  (added alongside `DecayEnvelope` and `AdsrEnvelope` in `ideath/Envelope.h`)
- `UnisonOscillator` analog drift: `setDriftAmount(cents)` and
  `setDriftRate(hz)`. Each voice gets an independent slow sine LFO with
  per-voice rate jitter so voices wander uncorrelated. Default amount is
  `0.0` cents — pre-existing call sites are bit-identical
  (`getVoiceDriftCents()` exposed for tests/debug)
- `HarmonicOscillator` — Plaits-style additive engine with up to 32
  harmonically-related sine partials. High-level Plaits-style
  `setBands(low, mid, high, shape)` mapping (LOW = partials 1..3,
  MID = partials 4..7, HIGH = partials 8..32, `shape` linearly tapers
  within each band) plus low-level `setPartialAmplitude(idx, amp)` for
  per-partial modulation. Partials above `sampleRate × 0.45` are
  silently muted to prevent aliasing fold. Phase init is deterministic
  via a fixed xorshift32 seed so renders are bit-exact reproducible
- `BowedString` — Bowed-string physical model: continuous-excitation
  sibling of `KarplusStrong`. Two-segment digital waveguide split at the
  bow (bridge segment ending in −g·LP, nut segment ending in −1, loop tuned
  to one period) with Smith's bow-table junction, so the string moves in
  Helmholtz motion at f0. Pressure (relative to bow speed), position
  (0.02-0.45 from the bridge), damping (ring-out 10 s → 1 s, darker bridge),
  bow velocity, and `minimumPressure()` for the Schelleng threshold (see
  Changed above for the rebuild from the first single-loop version)
- `LowPassGate` — Buchla 292-style vactrol Low-Pass Gate. Single
  `trigger(velocity)` fires a ~1 ms exponential attack + a damping-
  controlled exponential fall (80 ms ↔ 600 ms log-linear) that drives
  BOTH a VCA and a VCF (Biquad LP). Filter cutoff is an exponential
  interpolation in Hz between `kClosedCutoff = 50 Hz` at envelope=0 and
  a `brightness`-controlled peak (50 Hz → 6 kHz) at envelope=1. Takes
  an external `process(carrier)` — caller supplies the tonal source
- `LowPassGateVoice` — Bundles a morphing saw↔square `Oscillator`
  with a `LowPassGate`. Maps directly to a 3-knob Tone / Damping /
  Brightness UI

### Changed

- README usage examples now prefer `ideath::ideath`
- README now links to project governance and assessment docs
- REPL signal-chain documentation now reflects the current processing order
- `HallReverb::setDamp` uses the canonical Freeverb damping scale (0–0.4,
  was 0–0.12) so damp 1 audibly darkens the tail; damp 0 is bit-identical
- `ShimmerReverb::setSize` now sets the decay time (nominal T60 0.5 s →
  ≈ 30 s, exponential in size); `setShimmer` is now the equal-power blend
  of unshifted and octave-up feedback instead of a feedback-gain offset
- `ShimmerReverb::setDamp` is linear in dB of per-pass attenuation at
  4 kHz (0–12 dB), removing the cliff in the last 10 % of the range

### Fixed

- `ModalResonator`: retuning a ringing bell (`setFundamental`, partial ratio,
  partial decay, inharmonicity) keeps each partial's phase and output level.
  The filters kept their state under the new coefficients, which changed the
  ring's amplitude by an amount that depended on its phase, and on average
  added energy: a ring moved up and down an octave every 64 ms grew 40-fold in
  2.5 s, without limit. Coefficients, a strike from rest and a ring that is not
  retuned are bit-identical
- `TapeDelay`: jumping the low-pass or high-pass cutoff no longer makes the
  repeats grow. The filters in the loop kept their state under new coefficients,
  and at feedback 0.9 a low-pass switched between 200 Hz and 12 kHz every 20 ms
  held the loop at its ceiling. They are now TPT filters whose cutoffs glide over
  ≈ 10 ms (at once before the first sample). At fixed cutoffs the response is the
  same design without the coefficient rounding, which had put it up to 0.04 dB
  off with a 20 Hz high-pass and 0.18 dB with a 5 Hz one. ≈ 10 % more CPU
- `FeedbackBuffer` overdub: the loop no longer gets louder around the seam on
  every pass (the crossfaded read was written back), a layer played across the
  seam no longer drops out there with a click, and at fractional speeds the
  loop no longer gets quieter and duller pass by pass (the interpolated read
  was written back). The feedback now scales the stored samples once per pass.
  Playback, and overdub outside the seam at whole-number speeds, are unchanged
- `Reverb`: switching freeze on or off no longer clicks (30 ms glide, as in the
  tank reverbs). The input is muted over the same 30 ms
- `ModalResonator`: partials dropped with `setPartialCount` no longer come back
  still ringing, and `reset()` restarts the excitation noise, so output repeats
- `DelayLine`, `CombFilter`, `AllpassFilter`: `prepare()` at a new sample rate
  keeps the delay time in seconds (10 ms became 4.6 ms from 44.1 to 96 kHz)
- `DelayLine` header: the feedback range is ±0.999, as the code clamps it
- `MultiShapeWavetable`: FormantA and FormantO were silent above 2048 Hz (no
  harmonic near a formant was left in the table); they now go on as the sine
  they already are at 2048 Hz. With the mipmap crossfade on they faded out
  from 1024 Hz up (FormantA 5.4 dB louder now at 1500 Hz). Metallic was also
  silent in the levels above Nyquist at sample rates below 16384 Hz. The
  documentation no longer claims alias-free output and states the measured
  limits
- `Oscillator`, `Wavetable`, `HarmonicWavetable`, `MultiShapeWavetable` (and
  `LowPassGateVoice` through its carrier): the frequency is kept in Hz across
  `prepare()`; 440 Hz set at 44.1 kHz played at 958 Hz after a prepare at 96 kHz.
  `UnisonOscillator` keeps the value set, not the one clamped to Nyquist
- `AdsrEnvelope` with a curve: a `noteOff` or `noteOn` during the attack, and a
  second one during a release or retrigger fade, no longer jump the output (by
  up to 0.25 at curve ±1). At curve < 0 releases and fades run down to
  their thresholds instead of being cut off above them (by up to 0.003 and
  0.03), so `isActive()` holds up to twice as long there. Curve 0 is
  bit-identical
- `FunctionGenerator`: a cycling generator starts again after `reset()` and
  `prepare()`; it stayed at 0 for good. Cycle switched on and off again before
  a sample is processed no longer plays one cycle
- `LFO`: the phase runs in double. In float it stalled at 0.001 Hz, ran
  3.5 % fast at 0.01 Hz and drifted by 0.02 cycles a minute at 5 Hz.
  Quantize no longer samples twice when the phase wraps to exactly 0
- `BandlimitedNoise`: seed 0 no longer sticks at −1; it plays as `Noise(0)`
- `DXFMSynth`: `prepare()` keeps the LFO shape and rate (it went back to a 5 Hz
  sine), and `isCarrier` no longer counts 20 modulators as carriers.
  Documentation corrected: ratio 0–32, PM sensitivity ±0.5 rad of phase (not
  ±100 cents), output ±0.85, ±1.7 with full LFO AM (not ±1.5)
- REPL servers: an idle TCP client no longer blocks the other clients or
  `quit`, nor does a viewer that never finishes its WebSocket handshake. A slow
  viewer misses whole frames instead of getting a cut one and being
  disconnected, and one that leaves during its handshake no longer ends the
  REPL (SIGPIPE). The handshake's SHA-1 no longer needs macOS's CommonCrypto,
  and the start-up text names a port only if it could be opened
- REPL viewer server: the origin check compares the whole host name. It took any
  origin that began like a local one, so a page on `localhost.example.com` could
  read the audio stream
- `FMSynth`: `noteOn` on a sounding voice no longer clicks. Phases and velocity
  jumped at full level (a step of up to 0.84); now the old note fades out over
  1 ms and the new one starts like any other. Notes from silence are unchanged
- `DXFMSynth`: the same fade, for a `noteOn` that changes the velocity of a
  sounding voice (a step of up to 0.77)
- REPL: `fm` and `dxfm` were silent (their operator envelopes were never set),
  and the sequencer ignored a new `fm` patch until the next `note`
- REPL: a `loop` action ran again with every later command (a playing loop
  jumped to its start, a recording started over), and of several sent together
  only the last one ran
- REPL: commands sent together take effect in the order typed. `stop` then a
  source, `release` then `note` or `seq stop` then `note` left the track
  silent; `mfm` with `note` then `release` droned on
- REPL: `stop` lifts the bow of a `bowed` note, which sounded on when the
  source was selected again
- REPL: `bank` sent together with a `preset` could keep the old bank
- REPL: a command that changes a setting no longer disturbs a running
  sequence (it jumped to the typed pitch and full level until the next step)
  or brings back a source the sequence had silenced (`env off` did); only a
  source command, a preset or a note does that
- REPL: `seq stop` on an open gate silences a source without `env`, as the
  gate's end does; it droned on. So does a rest at the start of a new sequence
- REPL: settings reach the audio thread through a lock-free mailbox; they were
  copied while the command thread could be writing them
- REPL: `fm` and `dxfm` follow `porta`, `penv` and `lfo` / `fg` pitch
- REPL: reverbs, echoes, chorus and phaser ring out when a sound ends. `stop`
  froze them until the next source brought the rest of the tail back, and
  without `env` the end of a sequencer gate, a rest and `seq stop` cut them
  off: the gain that ends the source now sits in front of them. Nor does the
  velocity of a step change the level of the tail it plays into
- REPL: `stop` fades the source and the loop out over 5 ms (they were cut
  off) and stops the looper, which keeps its recording; commands sent behind
  it wait for that. A ringing string or bell and a filter's or a distortion's
  remainder no longer come back with the next source. A `tape` that sustains
  itself and `granular sos` are let go, so that their tails end too
- REPL: effects start empty when they are switched on again. `reverb off`,
  another reverb type, `granular off` and `stop` end a freeze, which would
  hold the emptied reverb or grain buffer silent; one set before the effect is
  switched on is dropped for the same reason
- REPL: a `note` during a sequence keeps its pitch when a source is sent
  together with it
- REPL: a source selected after a `note` without one fades in over 5 ms like
  any other, instead of starting at full level
- REPL: muted tracks and those silenced by a solo keep their sequences in step,
  and solo overrides mute, as documented; a muted track stayed silent
- REPL: `mfm` no longer plays the rest of a stopped note when it is selected
  again
- `UnisonOscillator`: adding voices under an extreme drift (≈ 125 octaves) no
  longer leaves NaN in the drift state; drift and detune offsets now stop at
  120 octaves (was 127)
- `TapeDelay`: turning diffusion on in Offset mode no longer clicks on the
  right channel, and raising the delay or the stereo offset soon after no
  longer clicks or replays an earlier stretch on either: those reads reached a
  part of the diffused copy that had not been written since the diffuser
  started
- `TapeDelay`: diffusion works with wow or flutter at the maximum delay (it
  could stay off for good), and switches on without a click at 768 kHz
- `ShimmerReverb` modulated allpasses wrapped their read position past the
  64-sample headroom for size > 0.32 (LFO excursion reaches 147 samples)
- `ShimmerReverb` modulated allpasses used `y = w[n−D] − g·x`, which is not
  allpass (peaks ≈ +1.5 dB per stage); now the textbook Schroeder form
- `ShimmerReverb` octave-up shifter is preceded by an anti-alias lowpass
  (sr/8) so content above sr/4 cannot fold back onto itself and make the
  loop gain exceed 1
- `Reverb` / `HallReverb` freeze now mutes the comb input (canonical
  Freeverb); input during freeze previously accumulated in the lossless loop
- `ShimmerReverb::reset()` restores the allpass LFO phases, so output after
  reset matches a freshly prepared instance
- `ShimmerReverb` allpass LFO depth scales with sample rate (≈ 1.1 ms at
  modScale 1); it was fixed at 49 samples, halving the modulation at 96 kHz
  and wrapping the read pointer below ~11 kHz

## Release Notes Template

Use this structure for future releases:

```md
## [X.Y.Z] - YYYY-MM-DD

### Added
- ...

### Changed
- ...

### Fixed
- ...

### Removed
- ...
```
