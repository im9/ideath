# ideath performance baseline

Recorded ns/sample numbers for every `process()` hot path exercised by
`benchmarks/bench_primitives.cpp`. Use these as the reference when evaluating
"is this a regression?" per the **>20% ns/sample** rule in `CLAUDE.md`.

## How to reproduce

```bash
make bench
```

`make bench` configures with `-DCMAKE_BUILD_TYPE=Release -DTN_DSP_BUILD_BENCH=ON`
and runs the Catch2 benchmark executable with 100 samples per case.
Bench parameters: **kSR = 48000 Hz**, **kBlock = 512 samples** per `BENCHMARK` iteration.

`ns/sample = (mean block time in µs × 1000) / 512`.

## Host machine

Absolute numbers are host-specific. The ratio between rows is what's portable,
and the ratio vs. a prior baseline on the **same host** is what the >20% rule
compares. When the host changes, re-measure the whole table in one pass rather
than comparing cross-host.

- CPU: Apple M2 Max (arm64)
- OS: macOS 26.3
- Compiler: whatever CMake picks up as the default system `CXX` (AppleClang at time of measurement)

## Baseline (2026-04-17)

| Benchmark                          | mean / 512 samples | ns / sample |
|------------------------------------|-------------------:|------------:|
| Oscillator::process (saw)          |           2.815 µs |        5.50 |
| Oscillator::process (square)       |           2.818 µs |        5.50 |
| Wavetable::process                 |           2.755 µs |        5.38 |
| MultiShapeWavetable::process (Saw) |           2.804 µs |        5.48 |
| MultiShapeWavetable::process (morph)|          3.035 µs |        5.93 |
| MultiShapeWavetable::process (Saw, crossfade) ⁵ | 2.654 µs |  5.18 |
| MultiShapeWavetable::readAt (Saw) ⁵ |          2.613 µs |        5.10 |
| WavetableBank::readAt (16 frames, pos 7.5) ⁵ |  4.793 µs |      9.36 |
| WavetableBank build (16 harmonic frames) ⁵ | 888.7 µs / build | 1.47 ns / work unit |
| PolyBlep::process (event every 64 samples) ⁵ |  1.011 µs |      1.97 |
| UnisonOscillator::process          |           9.179 µs |       17.93 |
| UnisonOscillator::process (7 v drift, setDetune/sample) ³ | 19.449 µs | 37.99 |
| UnisonOscillator::process (7 v, setFrequency/sample) ¹⁴ | 13.786 µs | 26.93 |
| Noise::process                     |           1.610 µs |        3.14 |
| LFO::process                       |           3.005 µs |        5.87 |
| Portamento::process ¹¹             |           0.625 µs |        1.22 |
| AdsrEnvelope::process              |           2.305 µs |        4.50 |
| DecayEnvelope::process             |           0.629 µs |        1.23 |
| FunctionGenerator::process (linear)|           2.424 µs |        4.73 |
| FunctionGenerator::process (curved)|           2.581 µs |        5.04 |
| Biquad::process                    |           4.382 µs |        8.56 |
| SVFilter::process                  |           4.328 µs |        8.45 |
| CombFilter::process                |           2.393 µs |        4.67 |
| Saturation::tanhDrive              |           2.986 µs |        5.83 |
| Saturation::AntialiasedTanh (Adaa) ³ |         9.334 µs |       18.23 |
| Saturation::AntialiasedTanh (Adaa2x) ³ |      33.917 µs |       66.25 |
| Saturation::softClip               |           1.783 µs |        3.48 |
| Wavefolder::process ³              |           3.760 µs |        7.34 |
| Wavefolder::process (mix 0) ³      |           2.346 µs |        4.58 |
| Wavefolder::process (Adaa) ³       |           5.818 µs |       11.36 |
| Wavefolder::process (Adaa2x) ³     |          22.467 µs |       43.88 |
| Waveshaper::process (HardClip) ⁷   |           3.472 µs |        6.78 |
| Waveshaper::process (HardClip, Adaa) ⁷ |       4.865 µs |        9.50 |
| Waveshaper::process (HardClip, Adaa2x) ⁷ |    20.798 µs |       40.62 |
| Waveshaper::process (Asymmetric) ⁷ |           4.608 µs |        9.00 |
| Waveshaper::process (Asymmetric, Adaa) ⁷ |    11.323 µs |       22.11 |
| Waveshaper::process (Asymmetric, Adaa2x) ⁷ |  33.329 µs |       65.10 |
| Distortion::process (defaults) ⁷   |           9.979 µs |       19.49 |
| Distortion::process (defaults, Adaa) ⁷ |      18.053 µs |       35.26 |
| Distortion::process (defaults, Adaa2x) ⁷ |    52.687 µs |      102.90 |
| Distortion::process (od voicing) ⁷ |          21.424 µs |       41.84 |
| Distortion::process (od voicing, Adaa) ⁷ |    34.082 µs |       66.57 |
| Distortion::process (od voicing, Adaa2x) ⁷ |  65.869 µs |      128.65 |
| Distortion::process (fuzz voicing) ⁷ |        9.746 µs |       19.04 |
| Distortion::process (fuzz voicing, Adaa) ⁷ |  10.001 µs |       19.53 |
| Distortion::process (fuzz voicing, Adaa2x) ⁷ | 34.926 µs |      68.21 |
| BitCrusher::process ⁸              |           2.066 µs |        4.03 |
| DelayLine::process                 |           2.091 µs |        4.08 |
| TapeDelay::process ¹ ¹⁶            |          11.752 µs |       22.95 |
| TapeDelay::processStereo (ping-pong, diffusion) ² ¹⁰ ¹³ ¹⁶ | 33.628 µs | 65.68 |
| FeedbackBuffer::process            |           5.273 µs |       10.30 |
| KarplusStrong::process             |           2.841 µs |        5.55 |
| KarplusStrong::process (tone 0)    |           4.04 µs  |        7.89 |
| ModalResonator::process (8 part.)  |           5.748 µs |       11.23 |
| ModalResonator::process (16 part.) |          11.631 µs |       22.72 |
| ModalResonator::process (16 part., retuned every 32) ¹⁵ | 19.495 µs | 38.08 |
| HarmonicOscillator::process (8 part.)  |      12.156 µs |       23.74 |
| HarmonicOscillator::process (32 part.) |     115.658 µs |      225.89 |
| BowedString::process (steady bow)  |           3.772 µs |        7.37 |
| LowPassGate::process (Decay)       |           2.246 µs |        4.39 |
| LowPassGateVoice::process (Decay)  |           2.946 µs |        5.75 |
| GranularProcessor::process         |          22.825 µs |       44.58 |
| GranularProcessor::process reverse + SOS |    25.933 µs |       50.65 |
| GranularProcessor::process + setGrainRate/sample |    26.81 µs |    52.36 |
| GranularProcessor::process + setGrainRateKeepingPhase/sample | 25.52 µs | 49.84 |
| Compressor::process                |           7.647 µs |       14.94 |
| Crossover::process (2 bands) ⁶     |           5.807 µs |       11.34 |
| Crossover::process (3 bands) ⁶     |           6.833 µs |       13.35 |
| Crossover::process (3 bands, splits moved per block) ⁶ | 6.572 µs | 12.84 |
| MultibandDynamics::process (mono) ⁶ |         18.826 µs |       36.77 |
| MultibandDynamics::process (stereo linked) ⁶ | 22.576 µs |     44.09 |
| PeakLimiter::process ³             |           5.172 µs |       10.10 |
| PeakLimiter::processStereo ³       |           5.633 µs |       11.00 |
| Reverb::process ¹⁰                 |          11.356 µs |       22.18 |
| HallReverb::process ³ ⁴            |          25.43 µs  |       49.67 |
| SpringReverb::process ¹²           |          23.82 µs  |       46.51 |
| ShimmerReverb::process ⁴           |          59.32 µs  |      115.86 |
| ShimmerReverb::process (two voices) ⁴ |        77.33 µs  |      151.03 |
| FMSynth::process                   |          19.455 µs |       38.00 |
| DXFMSynth::process (algo 1)        |          55.222 µs |      107.86 |
| DXFMSynth::process (algo 32 add)   |          29.006 µs |       56.65 |
| MatrixFM::process (drum, setFrequency/sample) | 35.0 µs |      68.36 |
| MatrixFM::process (full matrix)    |          35.5 µs   |       69.34 |
| MatrixFM::process (drum, 2x oversampling) |   67.7 µs   |      132.23 |
| MatrixFM::process (gliding every block) |     36.4 µs   |       71.09 |
| MatrixFM::process (pitch gliding every block) | 49.6 µs |      96.83 |
| MatrixFM6::process (drum, setFrequency/sample) | 64.5 µs |     126.04 |
| MatrixFM6::process (full matrix)   |          68.5 µs   |      133.69 |
| MatrixFM6::process (drum, 2x oversampling) |  130.3 µs   |      254.54 |
| MatrixFM6::process (gliding every block) |    74.2 µs   |      144.83 |
| MatrixFM6::process (pitch gliding every block) | 86.4 µs |     168.85 |
| MatrixSynth6::process (all-sine drum, setFrequency/sample) | 67.1 µs | 131.03 |
| MatrixSynth6::process (mixed kinds) |         84.2 µs   |      164.48 |
| MatrixSynth6::process (mixed kinds, 2x oversampling) | 165.5 µs |   323.14 |
| MatrixSynth6::process (mixed, restage all + noteOn per block) | 83.1 µs | 162.22 |
| Voice::process ⁹                   |           5.559 µs |       10.86 |
| Voice::process (LP filter, Q=4) ⁹  |           6.650 µs |       12.99 |
| Osc → SVFilter → ADSR → Sat → Rvb ¹⁰ |        23.429 µs |       45.76 |
| Chorus::process (3 voices)         |          11.680 µs |       22.81 |
| Chorus::process (8 voices)         |          21.641 µs |       42.27 |
| Phaser::process (4 stages)         |          13.303 µs |       25.98 |
| Phaser::process (8 stages)         |          19.956 µs |       38.98 |

## Notes

- ³ Re-measured 2026-11-13 for the audio-path audit fixes, same Apple M2 Max
  host, but under heavy unrelated load (load average 100–300).  Method:
  `ideath_bench` built from main and from the branch, run alternately five
  times each (100 samples per case); the table gives the branch's median
  of the five means.  Main's medians in the same runs: tanhDrive 7.56
  (unchanged code), Wavefolder 6.90, PeakLimiter 6.58, HallReverb 54.67,
  ShimmerReverb 125.2 (branch 113.4), UnisonOscillator 19.60 (branch 20.47,
  unchanged path), ModalResonator 8/16 13.59/25.93 (branch 13.38/24.85).
  - `Wavefolder::process` (Off, mix 1): +6 % — the mode check.  The
    anti-aliased paths sit in a separate non-inlined function; inlined,
    the Off path measured +18 %.  `(mix 0)` skips the sin: −34 %.
  - `PeakLimiter::process`: **+53 %**, over the 20 % rule — reviewed and
    accepted (2026-11-13) as the cost of the ramped attack, not a
    regression; this row is the new baseline.  The attack now ramps across the
    lookahead: a monotonic-deque min-hold (≈ 2 ns/sample) and a running
    mean over N (≈ 1 ns/sample) replace the instant attack.  Removing the
    deque's modulo arithmetic changed nothing measurable.  The intended
    stereo use is cheaper than before: one linked `processStereo` (11.0)
    vs two mono instances (2 × 6.58 = 13.2), −17 %.
  - `HallReverb::process`: −21 % — the tank's two quadrature LFOs are
    rotating phasors instead of 2 × sin + 2 × cos per sample.
    `ShimmerReverb` (same tank) −9 % in these runs, within its noise.
  - `UnisonOscillator (7 v drift, setDetune/sample)`: a host modulating detune every sample.
    Not in main's bench; an interleaved A/B harness (min of 30 × 200
    blocks) gave main 86.7–88.3 → branch 37.7–37.9 ns/sample (−57 %):
    setDetune returns early on an unchanged value, the drift LFO runs every
    32 samples.  Without drift and setters the path is unchanged.
  - New rows (`AntialiasedTanh`, `Wavefolder` Adaa / Adaa2x,
    `processStereo`) have no predecessor.  Adaa2x costs ≈ 6× the plain
    function: two halfband FIRs (24 MACs each per base sample) and two
    ADAA steps.

- ⁵ Measured 2026-12-18 on the same Apple M2 Max host (load average ≈ 2).
  The two existing `MultiShapeWavetable::process` rows were A/B'd against
  main (both bench builds run alternately five times, 100 samples each):
  medians Saw 2.582 → 2.589 µs (+0.3 %), morph 2.634 → 2.675 µs (+1.6 %),
  within run-to-run spread — `process()` now goes through the shared
  read path with a double phase index, no measurable cost; the rows keep
  their 2026-04-17 values.  The crossfade row reads two levels (440 Hz in
  the 256–512 Hz blend octave): +4.7 % over the Saw row in the same run (2.654 vs 2.535 µs).
  `WavetableBank::readAt` at a fractional frame position always reads four
  tables (two frames × two levels) and includes `advance()`.  The build
  row is a whole 16-frame rebuild of harmonic frames, 605 184 work units:
  1.47 ns per unit, so the default `buildStep` budget (32 768 units) costs
  ≈ 48 µs per call on this host — 1.7 % of a 128-sample block at 44.1 kHz
  (2.9 ms).  Sample frames cost more per unit (a separate timing harness,
  best of five 16-frame builds at the default budget: 2.71 ns/unit for
  2048-sample frames, 2.08 for 2047 and 1000 samples, the direct-DFT path;
  worst single call 88–104 µs, ≈ 3.5 % of the block).  A non-power-of-two
  source is expensive in total: 16 frames of 2047 samples are 17.4 M units,
  532 calls, ≈ 1.5 s of 128-sample blocks.
- The three "big" primitives — **HallReverb**, **ShimmerReverb**, **FMSynth** —
  dominate the budget. Any SIMD or structural work should target these first
  (see "Performance / SIMD (future)" in `CLAUDE.md`).
- **Voice (LP filter, Q=4)** is the filter-on variant introduced alongside the
  Voice SVFilter migration. It costs ≈ +3.2 ns/sample over the filter-off path,
  which is the marginal cost of SVFilter's trapezoidal integrator in the Voice
  signal chain. Future filter changes to Voice should be judged against this
  row, not the filter-off row.
- Apple M2 Max numbers are **not** a stand-in for the A15 ceiling declared in
  `CLAUDE.md`. Once A15 on-device numbers are recorded, add a separate column
  here and carry the per-primitive ceiling forward to plugin integration.
- The two `FunctionGenerator` rows were measured 2026-05-25 on the same Apple
  M2 Max host alongside the rest of the table. The curved variant exercises
  `std::pow` per sample (curve = 0.7); the linear variant short-circuits the
  shaper and is one branch + one float add in the hot path.
- The two `HarmonicOscillator` rows were measured 2026-06-12 on the same
  Apple M2 Max host. The 8-partial config (LOW + MID bands) is the
  expected common case; the 32-partial config is the
  worst-case ceiling. Inner loop is dominated by `std::sin` (one call per
  alive non-zero-amp partial). At 32 partials this is ~10× the
  ModalResonator-16 cost — the cost is real and well-attributed to `sin`,
  not algorithmic. A sine LUT / polynomial approx is the obvious future
  optimisation (per the SIMD candidates list in `CLAUDE.md`); not landed
  in v1 to keep the implementation auditable.
- `BowedString` re-measured 2026-11-05 after the rebuild as a two-segment
  waveguide (was 16.90 ns/sample with the single-loop friction model).
  Steady-state bow is the realistic workload. Inner loop: two masked
  buffer reads (one linearly interpolated), the bridge one-pole, the bow
  table (one divide, no `exp` / `tanh`) and the bow-speed smoother with
  its flush-to-zero check. Median of three 200-sample runs.
- `KarplusStrong` re-measured 2026-11-12 after the exciter tone
  (`setExciterTone`). Default tone (0.5) takes the original exciter path:
  median of five 500-sample runs interleaved with main on the same host,
  2.95 (main) → 2.92 µs, no change; the 2.841 µs row stands. New row
  `(tone 0)`: the burst and its LP tail run through the tone one-pole for
  the whole correction window (≈ 85 % of samples in this bench), and each
  pluck's read-ahead runs the burst through it too: 4.04 µs median
  (+37 % over the raw path, a different workload, not a regression).
- `KarplusStrong` re-measured 2026-11-06 after the DC-free exciter (pluck
  reads its ~1 ms burst ahead once to cancel its sum; the exciter adds one
  constant per sample for one loop length). Median of five 500-sample runs
  interleaved with main on the same host: 2.578 → 2.841 µs (+10 %, under
  the 20 % rule). The bench re-plucks every 256 samples at 220 Hz, so the
  correction runs on ≈ 85 % of samples — far denser than a played part.
- `KarplusStrong` re-measured 2026-11-05 after the LP-phase tuning fix
  (+2 % vs 5.15, within run-to-run noise: three runs gave 2.47-2.80 µs;
  `process()` is unchanged — the delay is recomputed in the setters, which
  now return early when the value is unchanged).
- `LowPassGate` / `LowPassGateVoice` measured 2026-06-12 on the same
  host. Decay-stage workload is the dominant runtime (attack is sub-ms);
  inner loop is one `std::exp` (cutoff) + Biquad LP coefficient recompute
  (`setLowpass`) + one Biquad sample step + one multiply. `LowPassGateVoice`
  adds the Oscillator hot path (saw↔square morph, ~1.3 ns over the bare
  oscillator bench) on top.
- `DXFMSynth` measured 2026-06-30 on the same Apple M2 Max host.
  Algorithm 1 (2 carriers + 4 modulators in two stacks) is the realistic
  "DX7 brass" workload: 108 ns/sample, ~2.8× FMSynth's 38 ns/sample at
  1.5× the operator count plus modulator-modulator `sin()` calls. Algorithm
  32 (additive, 6 parallel carriers, no inter-op modulation) measures 57
  ns/sample — ~10 ns per operator, matching the per-operator `sin + env +
  level mult` cost. At 16-voice polyphony this is ~1700 ns/sample for the
  worst-case algo 1, still <4% of a 44.1 kHz audio thread's budget. SIMD
  on the operator loop (4-op parallel sine + envelope tick) is the natural
  optimisation when the iOS A15 ceiling tightens. Not landed in v1 — the
  data-driven `kAlgorithms[32][6]` dispatch is what keeps the code
  auditable against dexed and would need careful refactoring for SIMD.
- `MatrixFM` measured 2026-12-15 on the same Apple M2 Max host: median of
  six 100-sample runs, with FMSynth (16.9 µs) and DXFMSynth algo 1
  (49.5 µs) measured in the same runs — 13 % / 10 % under their rows above,
  so the host was quieter than when those were recorded; compare MatrixFM
  against those two figures, not the older rows.  Four operators cost
  ≈ 68 ns/sample whatever the wiring (the full 16-entry matrix is within
  2 % of the drum patch: the modulation sums are always computed), about
  17 ns per operator — `sinf` + envelope + the double-precision phase
  step, plus the per-sample activity check (which operators are heard,
  from cached routing bits) and output normalisation.  Per-sample
  `setFrequency` (four multiplies) is included in the drum row.  The
  gliding row changes one matrix entry per 512-sample block, so its 24
  linear ramps tick for 480 of every 512 samples; it adds ≈ 3 ns (that
  row has no per-sample `setFrequency`, so slightly more).  2×
  oversampling is two renders plus the 47-tap decimator (24 non-zero
  off-centre taps): 132 ns/sample, 1.93×.  An earlier same-day run without
  the routing-aware activity check read 3–5 % lower on all four rows,
  while FMSynth / DXFMSynth read 3–6 % lower too: the difference is
  within the host's drift.  Re-run after the note-end / 2× ring-out
  change (median of three): drum, full matrix and 2x within 1 % of the
  rows, gliding +5 %, with FMSynth −4 % and DXFMSynth +6 % in the same
  runs — within the drift, so the rows stand.
- `MatrixFM6` (and `MatrixFM` after the operator count became a template
  parameter) measured 2026-12-15 on the same host: median of five
  100-sample runs, alternating with the previous `MatrixFM` build in the
  same session.  The 4-operator rows moved −1.7 % to +1.7 % against that
  build (FMSynth −3 %, DXFMSynth −3.5 % in the same runs): no change, so
  the `MatrixFM` rows stand.  Six operators run the same drum patch with
  operators 4 and 5 sounding but unrouted: 126 ns/sample, 1.84× the
  4-operator row for 1.5× the operators and 2.25× the matrix entries
  (36 vs 16).  Split with a stand-alone timing (median of 15 runs of
  480 000 samples): with operators 4 and 5 at level 0 (no `sinf` for
  them, the 36-entry sums and their envelopes still run) MatrixFM6 costs
  83 ns, +14 ns over MatrixFM; letting them sound adds the other 44 ns,
  ≈ 22 ns per operator against ≈ 17 ns per operator on average at N = 4
  (not investigated further).  The full matrix is +6 % over the
  drum patch, again because the sums always run; gliding ticks
  N² + 2N = 48 ramps (+15 % over drum); 2× is 2.02×.  An operator left
  unrouted still computes its sine while its envelope is live — the cost
  above — so a 4-operator patch is cheaper on `MatrixFM`.
- `MatrixSynth6` measured 2026-12-16 on the same host: median of five
  100-sample runs, alternating with the build before `MatrixVoiceCore`
  was extracted from `MatrixFM` (MatrixFM's per-sample code moved into a
  base class, its samples bit-identical).  In those runs every MatrixFM /
  MatrixFM6 row moved −6 % to +4.6 % against that build, AdsrEnvelope
  (which gained the loop branch) +0.9 %, with FMSynth 0 % and DXFMSynth
  +0.6 / +2.6 % in the same runs: within the host's drift, so the
  MatrixFM rows above stand.  One finding on the way: with the operator
  loop behind the CRTP hook, clang kept it out of line for N = 4 and the
  2× row lost ≈ 30 % (two calls per output sample, y[] through the stack);
  the hook is forced inline (`IDEATH_DETAIL_FORCE_INLINE`, which clang honours
  only on the in-class declaration: on the definition alone the 4-operator
  rows lost 14–34 % again).  The MatrixSynth6 rows above were re-measured
  after review fixes (constant-variance Noise interpolation, Ring input
  clamp), median of five runs, with main's MatrixFM binary in the same
  session for reference: every MatrixFM / MatrixFM6 row within −6 … +2.4 %
  of it.  All-sine drum is the MatrixFM6 drum patch with every operator a
  shape-0 Tone (same samples): 67.1 µs against MatrixFM6's 67.2 µs in the
  same runs — a sample where every operator is a sine with no pitch
  envelope moving takes MatrixFM's straight-line loop; through the general
  per-kind dispatch it measured 86 µs (+22 %, earlier runs).  Mixed kinds
  (shape 0.5 Tone = sine + two table levels, Noise, Ring, Fold with ADAA
  and DC blocker, resonant Filter, sine; every operator sounding) costs
  164 ns/sample, +26 % over all-sine; 2× is 2.0×.  Restaging the whole
  patch through `next()` and retriggering once per 512-sample block, with
  two patch variants alternating so every staged value differs from the
  live one (no setter returns early; one kind changes every note): staging
  writes, the apply pass at the note start and the 1 ms fade, 83.1 µs
  against the mixed row's 84.2 µs — within run-to-run noise: staging is
  not a cost.
- Glide time and pitch glides (2026-12-17, same Apple M2 Max host, load
  average 12–32): main and the branch built side by side, five
  alternating 100-sample runs, medians in ns/sample.  The host ran
  ≈ 8–10 % slower than when the rows above were recorded (main's
  `MatrixFM (gliding every block)` 78.0 against the row's 71.09), so
  compare within the runs: every existing MatrixFM / MatrixFM6 /
  MatrixSynth6 row of the branch within −3.5 … +2.0 % of main's, so those
  rows stand.  Values that do not move cost one more counter check per
  sample; a moving glide now keeps its position in double and computes
  it as target − step·left (a multiply and a float conversion) instead
  of accumulating a float step — the `gliding every block` rows, which
  tick N² + 2N such glides for 480 of every 512 samples, +0.5 % / +2.0 %.
  The new rows: ratio glides on and a 50 ms frequency glide, both
  retargeted every block, so every sample ticks N ratio glides (an exp2
  each) and the frequency glide; +23 % / +8 % over the branch's `gliding
  every block` in the same runs (78.42 / 156.72).
- `Chorus` and `Phaser` measured 2026-09-30 on the same Apple M2 Max host
  (cross-checked via `DelayLine::process` = 4.30 ns/sample vs. the prior
  4.08 ns/sample baseline, well within run-to-run jitter). Chorus per-sample
  cost scales linearly with voice count — dominated by one `std::sin` per
  voice inside `voiceDelay()` (fractional-delay read is cheap by comparison).
  Phaser cost is dominated by the once-per-sample `std::sin` (LFO) +
  `std::exp2` (log-freq map) + `std::tan` (coefficient) + `std::tanh`
  (feedback tap) — the per-stage inner cost (four float ops) is small, so
  4→8 stages adds only ≈ 13 ns/sample.
- `MultiShapeWavetable` measured 2026-06-30 on the same Apple M2 Max host.
  Inner loop: branchy `mipmapLevelFor` (≤8 compares) + bilinear sample
  interpolation. Snap-to-shape costs ~5.48 ns/sample, ~2% over plain `Wavetable`
  despite the larger 2048-sample tables and mipmap-level branch — the L1
  cache holds one mipmap level (8 KB at fp32) comfortably. Morph mode
  (`setShapePosition` between two shapes) doubles the table reads + adds a
  lerp, ~5.93 ns/sample (+8% vs snap). Both fit well inside any plugin's
  per-voice budget.
- `ShimmerReverb` re-measured 2026-10-27 on the same Apple M2 Max host
  (cross-checked via `HallReverb::process` = 108.9 ns/sample vs. the prior
  110.8 ns/sample, within run-to-run jitter). +9.8 % over the previous
  94.69 ns/sample, attributable to the two anti-alias Biquad LPs added in
  front of the octave-up pitch shifters (one per channel) plus the
  direct/shifted feedback blend; the true-Schroeder allpass form adds one
  multiply per stage. Within the 20 % regression threshold.
- `Reverb`, `FeedbackBuffer`, `ModalResonator`, `DelayLine`, `CombFilter`
  re-checked 2026-12-25 after the freeze glide, overdub, partial-count and
  prepare() fixes (main and branch alternated, three runs each): the table
  rows stand, all within run-to-run noise.  Not in the bench: frozen Reverb
  17.9 → 17.9 ns/sample, FeedbackBuffer overdub 9.5 → 9.7.
- `HallReverb` / `ShimmerReverb` / `TapeDelay` re-measured 2026-10-29 on the
  same Apple M2 Max host (cross-check: unchanged `Reverb::process` = 21.45
  ns/sample vs. 22.19 in the table; 20.22 on the final run). Both reverbs
  were rebuilt on the shared `ReverbTank` (8-line FDN):
  - `HallReverb` 108.9 → 52.6 ns/sample (−52 %).
  - `ShimmerReverb` (one active voice, the bench default) 109.9 → 111.5
    ns/sample (+1 %). Two active voices at ±24 st: 142.1 ns/sample. A voice
    at level 0 skips its grain reads and splice search.
  - `TapeDelay::process` ¹: faster than before the rebuild.  The final
    code could not be timed with `make bench`: the host was saturated by
    unrelated iOS-simulator test runs (load average ≈ 700; `Reverb` read
    2–841 ns).  It was timed instead with an A/B harness that runs the
    origin/main TapeDelay and the new one back to back, same settings as
    the bench case (48 kHz, 512-sample blocks, delay 0.3 s, fb 0.7, wow
    3 ms, flutter 0.8 ms, LP 6 kHz, HP 80 Hz, drive 2), minimum of 30 runs
    of 200 blocks each — the minimum is the least load-sensitive
    statistic.  Two runs: new 18.21 / 17.54 ns vs. old 19.38 / 19.28 ns
    (−6 … −9 %).  Re-measure with `make bench` on an idle host.
    How it got there: a first version ran the four-allpass diffuser on
    every sample (+59 %); it now runs only while diffusion is above 0.
    Reads are 4-point Hermite (a first-order allpass read was cheaper but
    added 16–21 dB of high-band artefacts under wow/flutter).  Wow and
    flutter are rotating phasors instead of a sin() and cos() per LFO per
    sample, which pays for the Hermite read.
  - ² Stereo ping-pong with diffusion on: 59.2 ns/sample, measured before
    the phasor LFOs and the Hermite read (official bench, idle host); not
    re-measured.
- `ReverbTank` freeze ramp (2026-11-10, same Apple M2 Max host, load
  average 8–15): origin/main and the branch built side by side and run
  alternately, three runs each, µs per 512-sample block.  `HallReverb`
  main 27.9 / 25.8 / 27.7 vs. branch 27.1 / 26.6 / 26.5; `ShimmerReverb`
  57.0 / 56.4 / 55.6 vs. 56.5 / 56.4 / 58.0; two voices 76.0 / 79.8 / 74.6
  vs. 75.8 / 75.5 / 74.8 — no change beyond run-to-run jitter, table rows
  kept.  The freeze blend runs in its own loop only while frozen or
  ramping; folding it into the line loop as a per-line select cost
  `HallReverb` ≈ +12 %.
- `ReverbTank` damping filter moved from direct form to TPT (2026-11-10, same
  host, load average ≈ 10): previous commit and this one built side by side,
  three alternating runs, µs per 512-sample block.  `HallReverb` 28.4 / 26.2 /
  26.8 vs. 27.0 / 26.9 / 27.9; `ShimmerReverb` 58.1 / 57.0 / 60.4 vs. 61.9 /
  62.2 / 58.2; two voices 76.0 / 76.5 / 74.5 vs. 78.4 / 77.9 / 80.6 — within
  run-to-run jitter (≤ +5 %), table rows kept.
- `GranularProcessor::setGrainRateKeepingPhase` (2026-11-11, same Apple M2 Max
  host, load average 14–18 at the time, other simulator test runs on the
  machine): five runs, median µs per 512-sample block.  The two new rows set
  the rate every sample (150–250 Hz) through each setter, so their difference
  is the keep-phase rescale: 26.81 (setGrainRate) vs. 25.52 (keep-phase), no
  cost beyond run-to-run jitter.  `process()` is unchanged; its rows measured
  23.34 / 26.03 vs. 22.825 / 25.933 in the table (+2 %, +0.4 %), table rows
  kept.
- ⁴ `ReverbTank` modulated output decorrelators (2026-11-17, same Apple M2
  Max host, load average 3–4): origin/main and the branch built side by
  side, three alternating runs, µs per 512-sample block.  `HallReverb` main
  21.20 / 21.59 / 20.99 vs. branch 25.68 / 24.67 / 25.93 (+19.6 % on the
  means); `ShimmerReverb` 56.22 / 54.48 / 55.82 vs. 60.57 / 58.59 / 58.80
  (+6.9 %); two voices 76.15 / 71.81 / 74.06 vs. 78.66 / 75.55 / 77.77
  (+4.5 %).  Rows replaced by the branch means.  (Measured at decorrelator
  rates 0.071–0.191 Hz; the final 0.057–0.153 Hz changes only the LFO
  step constants, not the work per sample.)  The eight decorrelator
  stages now read through allpass interpolation at a moving delay.
  Per-sample phasor LFOs cost +41 % on `HallReverb`; advancing them every
  kDecorrControlSamples = 32 samples with a linear delay ramp brought it to
  the figure above.  Replacing the interpolator's division with a series
  and running the L and R chains in one loop changed nothing beyond jitter
  (not kept).  The remaining ≈ 8 ns/sample is the eight interpolated reads
  themselves.

- ⁶ Measured 2026-12-19 on the same Apple M2 Max host (load average ≈ 4),
  100 samples per case; new rows, no predecessor.  In the same run the
  reference rows read Wavefolder 6.50 (table 7.34), Compressor 14.15
  (14.94), so this run sits ≈ 5–10 % under the table's host state.  Every
  row includes the bench's own `sineAt` input (≈ 4 ns/sample: the
  `Wavefolder (mix 0)` row is that loop alone), so `Waveshaper (HardClip)`
  is close to free.  Asymmetric adds a tanh and the double-state DC
  blocker; its ADAA steps cost a log-cosh each (HardClip's antiderivative
  is a polynomial).  Adaa2x is two ADAA steps plus the halfband pair, as
  for Wavefolder.  The 3-band Crossover runs seven SVF stages against the
  2-band's three but costs only ≈ 2 ns/sample more: the stages of a split
  are independent chains the core overlaps.  Moving both splits once per
  block (two tan()) is within run-to-run spread.  MultibandDynamics is
  the 3-band Crossover plus, per band, a log2 and an exp2 for the detector
  and gain (≈ 8 ns/band/sample); stereo adds the second crossover.
  After these rows were taken, each band sample is flushed to 0 below
  1e−15 before it is squared (no denormal square on silence at low
  splits).  A/B of that one line, same build and host state (load ≈ 7,
  three runs of 200 samples each): mono 20.80 vs 20.14 µs (+0.7 µs per
  512 samples ≈ +1.3 ns/sample, +3 %), stereo 26.57 vs 26.32 µs (within
  spread).  The attack / release then moved from the level to the gain
  (one compare and a snap test per band, same transcendental count):
  at load ≈ 7, mono 20.9 µs (20.8 before), stereo 27.4 µs (26.6), while
  Compressor read 7.80–7.96 against its 7.65 row — host drift of the
  same size.  The rows above are left as measured at load ≈ 4.
  Object sizes (no heap; the halfband taps are shared library statics):
  Waveshaper 568 B (504 B of it the halfband histories), Crossover 100 B,
  MultibandDynamics 456 B (two Crossovers + per-band state).
- ⁷ Measured 2026-12-19 on the same Apple M2 Max host (load average ≈ 2),
  100 samples per case.  Waveshaper now takes bias in HardClip and a dead
  zone: the bench sets bias 0.5 for both modes, so its HardClip rows now
  also run the DC blocker (2.05 → 3.47 µs Off — the blocker, not a
  regression of the clamp).  A/B against main on the same host, 512-sample
  loops, best of 2000: unbiased HardClip 5.29 / 7.57 / 34.59 →
  4.96 / 7.97 / 37.11 ns/sample (Off / Adaa / Adaa2x, ≤ +7 %), Asymmetric
  bias 0.5 15.05 / 54.12 → 16.28 / 57.94 (Adaa / Adaa2x, +8 % / +7 %; Off
  unchanged): the dead-zone and per-side branches in the antiderivative.
  Distortion at defaults is the Asymmetric Waveshaper plus the tight pair,
  tone and DC blocker in double (≈ 10 ns); the od voicing adds an exp2 a
  sample for the sag gain (≈ 22 ns) and the bloom follower.  The fuzz
  voicing's HardClip antiderivative is a polynomial, so its Adaa costs
  about what Off does.  Object sizes: Distortion 1 256 B (the Waveshaper
  and a second halfband pair for the dry path), Waveshaper now 576 B
  (dead zone and DC-blocker flags), no heap.
- ⁸ Measured 2026-12-20 on the same Apple M2 Max host, 100 samples per
  case, mean of three runs (2.051 / 2.132 / 2.014 µs).  BitCrusher now
  quantizes mid-tread (round(x·2^(B−1)) scaled back by a power of two,
  then a clamp) instead of the offset floor/divide.  The bench case
  downsamples by 4, so it mostly times the hold; A/B against main with a
  standalone loop (8 bits, best of 15 × 4 M samples, same build flags):
  this branch 5.753 vs main 5.747 ns/sample with no downsampling, this
  branch 3.892 vs main 3.888 at ÷4 —
  the quantizer costs the same as before; the row moved by host spread.
- ⁹ Measured 2026-12-20 on the same Apple M2 Max host, 100 samples per
  case, mean of three runs (5.351 / 5.717 / 5.610 µs; LP 6.868 / 6.111 /
  6.971 µs).  Voice now uses its BitCrusher's output only while it is
  engaged (bits < 32 or downsampling); the crusher still runs every
  sample.  The rise over the old rows is host drift, not this change: an
  A/B against main with a standalone loop (48 kHz, sustained 220 Hz note,
  best of 25 × 2 M samples, same build flags, two alternating runs) gave
  this branch 10.29 / 10.35 vs main 12.81 / 13.08 ns/sample at the
  defaults, and this branch 12.94 / 12.58 vs main 12.92 / 13.25 with the
  LP filter (Q = 4).
- ¹⁰ Measured 2026-12-20 on the same Apple M2 Max host (load average 2–6)
  for the non-finite hardening: setters return on NaN, `prepare()` clamps
  the rate, and every sample entering feedback state goes through
  `detail::finiteOrZero` (src/NonFinite.h).  Method as ³: `ideath_bench`
  from main and from the branch, run alternately five times each, 100
  samples per case; the table gives the branch's median.  Every other row
  is within ±7 % of main's median in the same runs (most within ±3 %), so
  those rows keep their values.  The three rows here, main → branch
  medians in ns/sample: ping-pong TapeDelay with diffusion 44.83 → 51.97
  (+16 %: about 14 guarded stages a sample — two loops' feedback
  biquads, eight diffuser allpasses, the input), Reverb 20.14 → 22.18
  (+10 %), the Osc → … → Rvb chain 40.27 → 45.76 (+14 %); all five runs
  of each lie on the same side.  The guard is a never-taken branch: the
  first version, a select (`isfinite(x) ? x : 0`), put the test on the
  data path of each stage and cost the ping-pong row +24 % (48.38 →
  59.96, five alternating runs); with the guard taken out of the
  biquads and allpasses alone it measured 47.2 vs main's 46.9.  The older
  rows' absolute values are from earlier dates (the ping-pong row's 59.20
  was 44.8 on main today: host drift).
- ¹¹ Measured 2026-12-20, method as ¹⁰ (main and branch alternately, five
  runs each, branch median).  Portamento 4.50 → 1.22 ns/sample: the glide
  runs in double and snaps once its float equals the target; on main the
  bench's glide stalls short of the target in float and keeps stepping
  every sample, here the rest of the run takes the snap branch.  The
  other rows touched by the same change, main → branch in the same runs,
  keep their values: Compressor 15.16 → 15.78 (+4 %; its second detector
  stage now smooths the level before the curve instead of the gain after
  it, with both stages' times scaled by 1/2.146), Voice 11.00 → 11.96 (+9 %:
  its Portamento in double, waveform clamped in its setter),
  UnisonOscillator 19.42 → 19.47 and its drift row 36.63 → 38.94 (+6 %;
  base frequency capped at Nyquist), GranularProcessor 45.74 → 47.24 and
  its three variants within +5 % (double read position and seam
  distance).  In an earlier run of the same comparison BitCrusher (NaN
  held as 0) measured 4.39 → 3.89 and HallReverb (pre-delay stores a
  non-finite sample as 0) 50.61 → 49.23.
- ¹² `SpringReverb` added 2026-12-25, same Apple M2 Max host (heavily
  loaded by other work, load average > 200, so read the ratio rather than the
  absolute times), three runs alternating with `HallReverb::process` at the
  same settings, medians: SpringReverb 24.46 / 23.82 / 23.81 µs vs HallReverb
  26.63 / 26.55 / 32.17 µs per 512-sample block → 46.5 vs 52.0 ns/sample
  (−11 %).  Not measured on an A15.
- ¹³ `TapeDelay` diffused-read fix 2026-12-25 (a second fade for the Offset
  mode's right channel, and every diffused read bounded by what has been
  written; both only run while diffusion does), same Apple M2 Max host, under
  other load (load average ≈ 11).  This bench built with the old and the new
  source, run alternately five times each, 100 samples per case, medians:
  ping-pong with diffusion 29.45 → 31.82 µs, 57.5 → 62.1 ns/sample (+8 %).
  The old source read 51.97 in the table's earlier run, so of the row's
  51.97 → 62.14 only the +8 % belongs to this change.
  - Rows without a bench case, from a separate harness at the ping-pong
    row's settings (48 kHz, 512-sample blocks, delay 0.3 s, fb 0.7, wow 3 ms,
    flutter 0.8 ms, LP 6 kHz, HP 80 Hz, diffusion 0.6; precomputed input),
    seven alternating runs, medians in ns/sample: Offset 20 ms with diffusion
    33.4 → 36.7 (+10 %), ping-pong with diffusion 40.5 → 44.6 (+10 %), Offset
    without diffusion 23.7 → 23.6.  `TapeDelay::process` without diffusion is
    unchanged in the bench (10.80 → 10.81 µs).
- ¹⁴ `UnisonOscillator` with an unchanged frequency set every sample, added
  2026-12-25 with the early return in `setFrequency`, same Apple M2 Max host.
  The bench built before and after the change, run alternately three times
  each, 100 samples per case, medians: 29.98 → 13.79 µs, 58.6 → 26.9 ns/sample
  (−54 %, one `pow` per voice skipped).  The other two rows move less than
  their spread between runs (9.87 → 10.15 µs and 19.71 → 19.91 µs) and keep
  their values.
- `AdsrEnvelope` keeping its last output and `LFO` with a double phase,
  2026-12-25, same Apple M2 Max host (load average 4–6), main and branch
  alternately, 100 samples per case, means in ns/sample: AdsrEnvelope
  4.58 → 4.54 and FMSynth 37.4 → 39.4 (+5 %, spread between runs 11 %) over
  five runs each; over two runs LFO 5.80 → 5.81, DXFMSynth algo 1
  104.5 → 105.8 and algo 32 56.9 → 57.9, MatrixFM / MatrixFM6 rows within
  5 %.  The rows keep their values.
- ¹⁵ `ModalResonator` gliding (all 16 partials retuned every 32 samples),
  added 2026-12-31 with `Biquad::retuneBandpass`, same Apple M2 Max host (load
  average ≈ 10).  This bench linked against the library with and without the
  change, three alternating runs, 100 samples per case, medians of the means:
  17.49 → 19.50 µs, 34.2 → 38.1 ns/sample (+11 %, ≈ 8 ns per partial and
  retune: one `sqrt` and one division beside the design's `sin` and `cos`).
  Without retunes nothing changes: 8 partials 7.37 → 7.45 µs, 16 partials
  14.02 → 14.11 µs.  Those two rows keep their values; the host reads 16
  partials slower than they do with either library.
- ¹⁶ `TapeDelay` tone filters from `Biquad` to TPT with gliding cutoffs,
  2026-12-31, same Apple M2 Max host (load average ≈ 10).  This bench with the
  old and the new library, three alternating runs, 60 samples per case,
  medians of the means: `process` 10.67 → 11.75 µs, 20.8 → 23.0 ns/sample
  (+10 %); ping-pong with diffusion 30.59 → 33.63 µs, 59.8 → 65.7 (+10 %, runs
  spread by ± 12 %).  Setting a new cutoff every sample is cheaper than before
  (separate harness: 54.3 → 39.5 ns/sample).
