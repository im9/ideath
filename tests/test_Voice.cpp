#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/Voice.h>
#include <ideath/Oscillator.h>
#include <ideath/Envelope.h>
#include <ideath/SVFilter.h>
#include <algorithm>
#include <cstring>
#include <cmath>
#include <limits>
#include <vector>

using Catch::Matchers::WithinAbs;

static constexpr float kSampleRate = 44100.0f;

// Threshold derivations used throughout this file
// -----------------------------------------------
// Voice signal chain (src/Voice.cpp::process):
//     freq = portamento → LFO pitch-mod (if depth > 0)
//     sample = source(freq)          (Oscillator / Wavetable / Noise)
//     sample = filter(sample)        (if filterType != Off)
//     sample *= env · velocity       (VCA)
//     sample = bitCrusher(sample)    (only while engaged: bits < 32 or
//                                     downsampling; bypassed bit-exactly at
//                                     the defaults)
//
// Sources (all produce |sample| ≤ 1):
//   - Oscillator saw: 2·phase − 1 with polyBLEP correction.  Band-limited
//     saw stays in (−1, 1): near the 0/1 wrap the polyBLEP subtracts the
//     discontinuity so the corrected value ramps smoothly from +1−2dt to
//     0 to −1+2dt across a 2·dt window (computed from the formula in
//     src/Oscillator.cpp::polyblep).  Elsewhere 2·phase−1 ∈ (−1, 1).
//     Theoretical RMS of an ideal saw = 1/√3 ≈ 0.577.
//   - Wavetable::sawTable(): linear ramp −1 → +1 across the table, same
//     1/√3 RMS.
//   - Noise (xorshift32): uniform [−1, 1], σ = 1/√3, so RMS = 1/√3.
//
// AdsrEnvelope (see test_Envelope.cpp for full derivations):
//   setAttack(τ) → linear ramp 0 → 1 over τ·sr samples.
//   setSustain(L) + default decay=0 → after Attack, level snaps to L
//     (Decay branch snaps when diff < 1e−4 and decayCoef = 0 gives
//     diff·0 = 0 on first decay sample).
//   setDecay(τ_d) exponential toward sustain with coef exp(−6.9078/(τ_d·sr)).
//
// Velocity is the very last non-crusher multiplier, so two Voice
// instances that share every other parameter produce outputs that are
// exact scalar multiples of each other (bit-for-bit up to the ULP of
// the final float-multiplication step).
//
// Filter is SVFilter (TPT, Cytomic) — see src/SVFilter.cpp.  The public
// Voice::setFilter(type, fc, q) maps the Biquad-style Q input to
// SVFilter resonance via the REPL reference mapping
//     res = (1 − 0.707 / max(q, 0.707)) · 0.9
// so q = 0.707 → res = 0 (k = 2, Q_svf = 1/k = 0.5, overdamped),
// q = 2.0   → res ≈ 0.582 (k ≈ 0.836, Q_svf ≈ 1.20),
// q = 8.0   → res ≈ 0.821 (k ≈ 0.359, Q_svf ≈ 2.79),
// q → ∞     → res = 0.9  (k = 0.2, Q_svf = 5, cap).
// SVFilter LP transfer magnitude:
//     |H_LP(f/fc)|² = 1 / ((1 − (f/fc)²)² + (f/(fc·Q_svf))²)
// Used in the "filter affects timbre" derivation below.

static float rms(const float* buf, int n)
{
    double sum = 0.0;
    for (int i = 0; i < n; ++i)
        sum += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
    return static_cast<float>(std::sqrt(sum / static_cast<double>(n)));
}

TEST_CASE("Voice: output is in [-1, 1] range", "[voice]")
{
    // Default source = Oscillator saw, no filter.  Output = saw · env ·
    // velocity with |saw| ≤ 1 (polyBLEP-corrected), env ∈ [0, 1],
    // velocity = 1, BitCrusher default = passthrough.  So |output| ≤ 1
    // bit-exactly at these settings (no tolerance needed).
    ideath::Voice v;
    v.prepare(kSampleRate);
    v.setAttack(0.001f);
    v.setDecay(0.01f);
    v.setSustain(0.8f);
    v.setRelease(0.01f);

    v.noteOn(440.0f);

    constexpr int N = 4410;
    for (int i = 0; i < N; ++i)
    {
        float s = v.process();
        REQUIRE(s >= -1.0f);
        REQUIRE(s <= 1.0f);
    }
}

TEST_CASE("Voice: produces sound after noteOn", "[voice]")
{
    // Default source = saw (RMS = 1/√3 ≈ 0.577), velocity = 1.
    // Envelope: attack 1 ms = 44 samples linear ramp, then decay with
    // τ = 0.1 s toward sustain = 0.8.  Over N = 4410 samples (0.1 s =
    // 10× attack + 1× decay time):
    //   <env²>_attack ≈ (1/3)·(44/4410) ≈ 3.3e−3            (linear 0→1)
    //   <env²>_decay  ≈ 0.64 + 0.32·<e^(−6.9·n/4410)> + 0.04·<e^(−13.8·n/4410)>
    //                 ≈ 0.64 + 0.32·0.146 + 0.04·0.073
    //                 ≈ 0.69      over 4366 / 4410 of the window
    //   <env²>        ≈ 0.686    ⇒ RMS_env ≈ 0.828
    //   RMS_output    ≈ 1/√3 · 0.828 ≈ 0.478
    // Threshold > 0.4 leaves ~15 % headroom; < 0.55 rejects a regression
    // that stops filtering/shaping the source.
    ideath::Voice v;
    v.prepare(kSampleRate);
    v.setAttack(0.001f);
    v.setDecay(0.1f);
    v.setSustain(0.8f);
    v.setRelease(0.1f);

    v.noteOn(440.0f);

    constexpr int N = 4410;
    std::vector<float> buf(N);
    for (int i = 0; i < N; ++i)
        buf[static_cast<size_t>(i)] = v.process();

    const float r = rms(buf.data(), N);
    REQUIRE(r > 0.4f);
    REQUIRE(r < 0.55f);
}

TEST_CASE("Voice: silent when idle (no noteOn)", "[voice]")
{
    // Derivation: env_.isActive() == false (Stage::Idle) → Voice::process
    // returns literal 0.0f on the early-out branch.  Bit-exact; the 1e−9
    // tolerance is a no-op for the float-matcher API.
    ideath::Voice v;
    v.prepare(kSampleRate);

    constexpr int N = 1000;
    for (int i = 0; i < N; ++i)
        REQUIRE_THAT(v.process(), WithinAbs(0.0f, 1e-9f));
}

TEST_CASE("Voice: isActive reflects envelope state", "[voice]")
{
    // Binary behaviour check.  Release = 5 ms → envelope reaches the
    // 1e−5 flush-to-zero threshold after ~10× τ = 50 ms = 2205 samples,
    // so 44100 samples (1 s, 20× margin) is more than enough for the
    // AdsrEnvelope to return to Idle.
    ideath::Voice v;
    v.prepare(kSampleRate);
    v.setAttack(0.001f);
    v.setDecay(0.01f);
    v.setSustain(0.8f);
    v.setRelease(0.005f);

    REQUIRE_FALSE(v.isActive());

    v.noteOn(440.0f);
    REQUIRE(v.isActive());

    for (int i = 0; i < 1000; ++i)
        v.process();
    REQUIRE(v.isActive());

    v.noteOff();
    REQUIRE(v.isActive());

    for (int i = 0; i < 44100; ++i)
        v.process();
    REQUIRE_FALSE(v.isActive());
}

TEST_CASE("Voice: velocity scales output", "[voice]")
{
    // Velocity is a post-mixing scalar multiplier applied in
    //     sample *= envVal * velocity_
    // so two Voice instances that share every other parameter (source,
    // oscillator phase after reset() = 0, envelope trajectory, default
    // filter off, default BitCrusher passthrough) produce
    //     sample_loud[i] = (1.0/0.3) · sample_quiet[i]
    // bit-for-bit up to one float-multiplication ULP per sample.  The
    // RMS integration accumulates √N · ULP ≈ 7e−6 relative; tolerance
    // 1e−4 covers that with ~15× margin.
    ideath::Voice loud;
    loud.prepare(kSampleRate);
    loud.setAttack(0.001f);
    loud.setSustain(1.0f);
    loud.noteOn(440.0f, 1.0f);

    ideath::Voice quiet;
    quiet.prepare(kSampleRate);
    quiet.setAttack(0.001f);
    quiet.setSustain(1.0f);
    quiet.noteOn(440.0f, 0.3f);

    constexpr int N = 4410;
    std::vector<float> bufLoud(N), bufQuiet(N);
    for (int i = 0; i < N; ++i)
    {
        bufLoud[static_cast<size_t>(i)] = loud.process();
        bufQuiet[static_cast<size_t>(i)] = quiet.process();
    }

    const float rL = rms(bufLoud.data(), N);
    const float rQ = rms(bufQuiet.data(), N);
    REQUIRE(rQ > 0.0f);
    REQUIRE_THAT(rL / rQ, WithinAbs(10.0f / 3.0f, 1e-4f));
}

TEST_CASE("Voice: reset returns to idle", "[voice]")
{
    // Binary + bit-exact: reset() clears env_ to Stage::Idle, so the
    // next process() takes the early-out branch and returns literal
    // 0.0f.
    ideath::Voice v;
    v.prepare(kSampleRate);
    v.noteOn(440.0f);
    for (int i = 0; i < 100; ++i)
        v.process();

    REQUIRE(v.isActive());
    v.reset();
    REQUIRE_FALSE(v.isActive());
    REQUIRE_THAT(v.process(), WithinAbs(0.0f, 1e-9f));
}

TEST_CASE("Voice: different sources produce output", "[voice]")
{
    // All three sources have theoretical RMS = 1/√3 ≈ 0.577:
    //   Oscillator saw  — band-limited 2·phase − 1
    //   Wavetable saw   — linear ramp table, same waveshape
    //   Noise           — uniform [−1, 1], σ = 1/√3
    // Envelope reaches level 1 after 44-sample attack (default decay=0
    // snaps Decay→Sustain immediately when sustain = 1.0), so at N =
    // 4410 samples <env²> ≈ 0.993 (see derivation header) and RMS_env
    // ≈ 0.997.  Expected RMS ≈ 0.577 · 0.997 ≈ 0.575 per source.
    // Threshold > 0.4 leaves ~30 % margin and rejects a regression that
    // silences a source.
    for (auto src : {ideath::Voice::Source::Oscillator,
                     ideath::Voice::Source::Wavetable,
                     ideath::Voice::Source::Noise})
    {
        ideath::Voice v;
        v.prepare(kSampleRate);
        v.setSource(src);
        v.setAttack(0.001f);
        v.setSustain(1.0f);
        v.noteOn(440.0f);

        constexpr int N = 4410;
        std::vector<float> buf(N);
        for (int i = 0; i < N; ++i)
            buf[static_cast<size_t>(i)] = v.process();

        INFO("source = " << static_cast<int>(src));
        REQUIRE(rms(buf.data(), N) > 0.4f);
    }
}

TEST_CASE("Voice: filter affects timbre", "[voice]")
{
    // Saw at f₀ = 440 Hz through SVFilter LP at fc = 200 Hz, q = 0.707.
    // The Q→resonance mapping at q = 0.707 gives res = 0, so k = 2 and
    // Q_svf = 0.5 (overdamped — more attenuation than RBJ Butterworth).
    //
    // SVFilter LP: |H(f/fc)|² = 1 / ((1 − (f/fc)²)² + (f/(fc·Q_svf))²).
    // Saw harmonic amplitudes: a_n = 2/(nπ), harmonic RMS² = a_n²/2.
    // Per-harmonic response at f_n = n·440, f/fc = 2.2·n:
    //   n=1 (440 Hz, f/fc = 2.2): |H|² = 1/(14.75 + 19.36) = 0.0293
    //   n=2 (880 Hz, f/fc = 4.4): |H|² = 1/(336.8 + 77.4) = 0.00241
    //   n=3 (1320 Hz, f/fc = 6.6): |H|² = 1/(1811 + 174) ≈ 5.0e−4
    // Filtered RMS² = 0.2026·0.0293 + 0.0507·0.00241 + 0.0225·5e−4 + …
    //              ≈ 0.00594 + 1.22e−4 + 1.13e−5 + … ≈ 6.07e−3
    //              ⇒ RMS_filt ≈ 0.078
    // Unfiltered RMS² = 1/3 ⇒ RMS_unfilt ≈ 0.577.
    //
    // Expected ratio RMS_filt / RMS_unfilt ≈ 0.135 (~ −17.4 dB).
    // Threshold < 0.5 gives 3.7× headroom above the expected ratio and
    // catches any regression that leaves the filter bypassed.
    ideath::Voice unfiltered;
    unfiltered.prepare(kSampleRate);
    unfiltered.setAttack(0.001f);
    unfiltered.setSustain(1.0f);
    unfiltered.noteOn(440.0f);

    ideath::Voice filtered;
    filtered.prepare(kSampleRate);
    filtered.setAttack(0.001f);
    filtered.setSustain(1.0f);
    filtered.setFilter(ideath::Voice::FilterType::Lowpass, 200.0f, 0.707f);
    filtered.noteOn(440.0f);

    constexpr int N = 4410;
    std::vector<float> bufU(N), bufF(N);
    for (int i = 0; i < N; ++i)
    {
        bufU[static_cast<size_t>(i)] = unfiltered.process();
        bufF[static_cast<size_t>(i)] = filtered.process();
    }

    const float rU = rms(bufU.data(), N);
    const float rF = rms(bufF.data(), N);
    REQUIRE(rU > 0.4f);          // sanity: unfiltered saw is loud
    REQUIRE(rF < rU * 0.5f);     // -6 dB lower bound, expected ~ -16 dB
}

TEST_CASE("Voice: portamento glides frequency", "[voice]")
{
    // Smoke test: a retrigger with an active portamento must not
    // deactivate the voice.  Per-sample portamento behaviour is covered
    // in test_Portamento.cpp; here we only verify Voice wiring — that
    // noteOn(newFreq) during an active note calls porta_.setTarget and
    // env_.noteOn (which enters Retrigger → Attack) rather than
    // producing a hard jump or killing the envelope.
    ideath::Voice v;
    v.prepare(kSampleRate);
    v.setAttack(0.001f);
    v.setSustain(1.0f);
    v.setPortamento(0.1f);

    v.noteOn(220.0f);
    for (int i = 0; i < 2205; ++i)
        v.process();

    v.noteOn(880.0f);
    REQUIRE(v.isActive());

    // After processing a short window the voice must still be active —
    // env is in Attack or Retrigger, not Idle.
    for (int i = 0; i < 100; ++i)
    {
        const float s = v.process();
        REQUIRE(std::isfinite(s));
    }
    REQUIRE(v.isActive());
}

// Rising zero crossings of the saw (2·phase − 1 rises through 0 at phase
// 0.5 of each cycle), counted between consecutive samples: n samples span
// n − 1 phase steps.  From phase 0, a window of C cycles holds
// floor(C + 0.5) of them; from any phase floor(C) or ceil(C).
static int risingCrossings(ideath::Voice& v, int n)
{
    int count = 0;
    float prev = v.process();
    for (int i = 1; i < n; ++i)
    {
        const float s = v.process();
        // An exact 0 (the envelope at 0, e.g. the retrigger fade's end)
        // is not a crossing: compare against the last non-zero sample.
        if (s == 0.0f) continue;
        if (prev < 0.0f && s > 0.0f) ++count;
        prev = s;
    }
    return count;
}

TEST_CASE("Voice: the first note starts on its pitch with portamento set", "[voice]")
{
    // With no earlier note there is nothing to glide from: the first note
    // after prepare() or reset() starts on its own pitch.  At 440 Hz the
    // first 441 samples (440 steps) hold 440·440/44 100 = 4.39 cycles from
    // phase 0 → 4 rising crossings.  Gliding up from 0 Hz over 0.1 s would
    // cover only
    // Σ f/sr = (440·441 − 440·(1 − e^−0.5)/coef)/44 100 ≈ 0.94 cycles
    // (coef = 5/4410) → 1 crossing.
    ideath::Voice v;
    v.prepare(kSampleRate);
    v.setAttack(0.001f);
    v.setSustain(1.0f);
    v.setPortamento(0.1f);

    v.noteOn(440.0f);
    REQUIRE(risingCrossings(v, 441) == 4);

    // reset() forgets the pitch too (but keeps the glide time, below).
    v.noteOn(110.0f);
    for (int i = 0; i < 8820; ++i) v.process();
    v.reset();
    v.noteOn(440.0f);
    REQUIRE(risingCrossings(v, 441) == 4);
}

TEST_CASE("Voice: reset keeps the portamento time", "[voice]")
{
    // reset() clears the note state, not the settings: after it, a second
    // note still glides from the first.  220 → 880 Hz over 0.1 s covers
    // (880·441 − 660·(1 − e^−0.5)/coef)/44 100 ≈ 3.61 cycles in the first
    // 441 samples; an instant jump to 880 Hz covers 8.8.  The retrigger
    // keeps the phase where the first note left it, so the window starts at
    // any phase: 3.61 cycles hold 3 or 4 rising crossings, 8.8 hold 8 or 9.
    ideath::Voice v;
    v.prepare(kSampleRate);
    v.setAttack(0.001f);
    v.setSustain(1.0f);
    v.setPortamento(0.1f);
    v.reset();

    v.noteOn(220.0f);
    for (int i = 0; i < 8820; ++i) v.process();
    v.noteOn(880.0f);
    const int c = risingCrossings(v, 441);
    REQUIRE(c >= 3);
    REQUIRE(c <= 4);
}

TEST_CASE("Voice: glideFrom starts the next note's glide there", "[voice]")
{
    // glideFrom(220) on a fresh voice, then noteOn(880): the same glide as
    // a 220 → 880 retrigger, from phase 0 → 3.61 cycles → 4 crossings
    // (derivation above); without glideFrom the note starts on 880 Hz → 9.
    ideath::Voice v;
    v.prepare(kSampleRate);
    v.setAttack(0.001f);
    v.setSustain(1.0f);
    v.setPortamento(0.1f);

    v.glideFrom(220.0f);
    v.noteOn(880.0f);
    REQUIRE(risingCrossings(v, 441) == 4);

    // At portamento 0 the glide is instant: 8.8 cycles → 9 crossings.
    v.setPortamento(0.0f);
    v.reset();
    v.glideFrom(220.0f);
    v.noteOn(880.0f);
    REQUIRE(risingCrossings(v, 441) == 9);
}

TEST_CASE("Voice: glideFrom leaves a sounding note on its pitch", "[voice]")
{
    // glideFrom() only names where the next note starts.  A 440 Hz note
    // keeps sounding at 440 Hz: 441 samples from any phase hold 4.39 cycles
    // → 4 or 5 rising crossings; retuned to 220 Hz they would hold 2.19 →
    // 2 or 3.  The next note then glides from 220 Hz: 220 → 880 over 0.1 s
    // ≈ 3.61 cycles → 3 or 4 from the phase the 440 Hz note left (an instant
    // 880 Hz: 8.8 → 8 or 9).
    ideath::Voice v;
    v.prepare(kSampleRate);
    v.setAttack(0.001f);
    v.setSustain(1.0f);
    v.setPortamento(0.1f);

    v.noteOn(440.0f);
    for (int i = 0; i < 4410; ++i) v.process();
    v.glideFrom(220.0f);
    const int held = risingCrossings(v, 441);
    REQUIRE(held >= 4);
    REQUIRE(held <= 5);

    v.noteOn(880.0f);
    const int glided = risingCrossings(v, 441);
    REQUIRE(glided >= 3);
    REQUIRE(glided <= 4);
}

TEST_CASE("Voice: 10-second stability across sources and filter types", "[voice]")
{
    // CLAUDE.md testing convention: "primitives with feedback or phase
    // accumulators must be tested for at least 10 seconds of continuous
    // processing to catch precision drift and denormal accumulation".
    // Voice contains: oscillator phase accumulator, SVFilter integrator
    // state (ic1eq_, ic2eq_), LFO phase, Portamento exp state, envelope
    // state.
    //
    // Drive each source × a non-trivial filter configuration for 10 s
    // and verify output stays finite and bounded within a primitive-
    // appropriate range.  q = 2 maps to res ≈ 0.582 → Q_svf ≈ 1.20.
    // Per the SVFilter ceiling table (|s| ≤ Q_svf steady-state, up to
    // ~2·Q_svf during modulation transients), the 10-s bound |s| ≤ 2.5
    // sits just above that (2.5 / 1.20 ≈ 2.08×).  Bound survives both
    // Biquad (pre-migration, ±q = ±2) and SVFilter topologies.
    struct Config {
        ideath::Voice::Source src;
        ideath::Voice::FilterType filterType;
        float fc;
    };
    const Config configs[] = {
        { ideath::Voice::Source::Oscillator, ideath::Voice::FilterType::Lowpass,  800.0f },
        { ideath::Voice::Source::Wavetable,  ideath::Voice::FilterType::Highpass, 200.0f },
        { ideath::Voice::Source::Noise,      ideath::Voice::FilterType::Bandpass, 1000.0f },
    };

    for (const auto& cfg : configs)
    {
        ideath::Voice v;
        v.prepare(kSampleRate);
        v.setSource(cfg.src);
        v.setAttack(0.001f);
        v.setDecay(0.5f);
        v.setSustain(0.8f);
        v.setRelease(0.1f);
        v.setFilter(cfg.filterType, cfg.fc, 2.0f);
        v.noteOn(440.0f);

        constexpr int N = 441000; // 10 s
        bool allFinite = true;
        bool allBounded = true;
        for (int i = 0; i < N; ++i)
        {
            const float s = v.process();
            if (!std::isfinite(s)) { allFinite = false; break; }
            if (s < -2.5f || s > 2.5f) { allBounded = false; break; }
        }
        INFO("source=" << static_cast<int>(cfg.src)
             << " filter=" << static_cast<int>(cfg.filterType));
        REQUIRE(allFinite);
        REQUIRE(allBounded);
    }
}

TEST_CASE("Voice: stable under per-sample cutoff modulation at high Q", "[voice]")
{
    // Regression guard for filter modulation stability.  SVFilter (TPT /
    // Cytomic) is modulation-safe by construction: rapid per-sample
    // coefficient changes do not inject state transients beyond the
    // steady-state resonant peak, because the trapezoidal integration
    // updates state consistently with the new coefficients each sample.
    // Biquad DF-II-Transposed is not formally modulation-safe, though at
    // moderate mod rates (20 Hz here) and q = 8 it happens to stay
    // bounded — so this test passes under both topologies.  It fails if
    // a future refactor replaces the filter with something genuinely
    // unsafe (e.g. Direct Form I at high Q) or loses the q clamping.
    //
    // Sweeps cutoff sinusoidally at 20 Hz across 200 Hz – 4 kHz
    // (per-sample setFilter() calls) on a saw source, q = 8 → Q_svf ≈
    // 2.79 via the REPL reference mapping.
    //
    // Rationale for the ±6 bound: Q_svf = 2.79 is the steady-state
    // resonant peak.  Cytomic TPT's state-update invariant bounds
    // modulation transients at ~2·Q_svf ≈ 5.58 (see the SVFilter test
    // "stable under fast cutoff modulation", which uses Q_svf = 2.5 and
    // a 2·Q bound).  ±6 adds 0.42 margin on top.
    ideath::Voice v;
    v.prepare(kSampleRate);
    v.setAttack(0.001f);
    v.setSustain(1.0f);
    v.setRelease(0.1f);
    v.noteOn(440.0f, 1.0f);

    constexpr int N = 44100; // 1 s
    bool allFinite = true;
    bool allBounded = true;
    for (int i = 0; i < N; ++i)
    {
        // 20 Hz cutoff LFO between 200 Hz and 4000 Hz.
        const float phase = 2.0f * static_cast<float>(M_PI) * 20.0f
                          * static_cast<float>(i) / kSampleRate;
        const float fc = 200.0f + 3800.0f * (0.5f + 0.5f * std::sin(phase));
        v.setFilter(ideath::Voice::FilterType::Lowpass, fc, 8.0f);

        const float s = v.process();
        if (!std::isfinite(s)) { allFinite = false; break; }
        if (s < -6.0f || s > 6.0f) { allBounded = false; break; }
    }
    REQUIRE(allFinite);
    REQUIRE(allBounded);
}

TEST_CASE("Voice: extreme parameter combination stays finite", "[voice]")
{
    // CLAUDE.md: "test pairs or triples of extreme parameters together".
    // Combine high-Q resonant filter × saw (harmonic-rich source) × LFO
    // pitch modulation × full velocity, once with the BitCrusher bypassed
    // and once engaged at 6 bits.  q = 8 maps to res ≈ 0.821 → Q_svf ≈
    // 2.79, so SVFilter steady-state peak is ~2.79 on a tone at resonance,
    // with transients up to ~2× that under LFO pitch modulation.
    //   Bypassed: Voice does not clamp (the plugin layer places a
    //   PeakLimiter downstream); ±10 is the finite-signal sanity bound
    //   that catches a runaway filter.  Bound survives both Biquad
    //   (Q_biquad = 8) and SVFilter topologies.
    //   Engaged: the crusher clamps to its 6-bit range [−1, 31/32]
    //   (half = 32), which would hide a runaway, hence the bypassed run;
    //   here the check is that the clamp holds and nothing is NaN.
    for (const int bits : { 32, 6 })
    {
        ideath::Voice v;
        v.prepare(kSampleRate);
        v.setAttack(0.001f);
        v.setDecay(0.1f);
        v.setSustain(1.0f);
        v.setRelease(0.1f);
        v.setFilter(ideath::Voice::FilterType::Lowpass, 440.0f, 8.0f); // cutoff = fundamental
        v.setLfoRate(4.0f);
        v.setLfoPitchDepth(2.0f); // ±2 semitones
        v.setBitDepth(bits);
        v.noteOn(440.0f, 1.0f);

        const float lo = bits == 32 ? -10.0f : -1.0f;
        const float hi = bits == 32 ?  10.0f : 31.0f / 32.0f;
        constexpr int N = 44100; // 1 s
        bool allFinite = true;
        bool allBounded = true;
        for (int i = 0; i < N; ++i)
        {
            const float s = v.process();
            if (!std::isfinite(s)) { allFinite = false; break; }
            if (s < lo || s > hi) { allBounded = false; break; }
        }
        INFO("bits = " << bits);
        REQUIRE(allFinite);
        REQUIRE(allBounded);
    }
}

// ---------------------------------------------------------------------------
// BitCrusher gating: bypassed at its defaults, engaged otherwise
// ---------------------------------------------------------------------------
//
// Voice runs its BitCrusher only while it is engaged (bit depth < 32 or a
// downsample rate below the sample rate), as the REPL runs it only while
// `crush` is on. At the defaults the chain is Osc → SVFilter → Env, the
// same float operations as the offline chain below, so the outputs match
// bit for bit — including resonant peaks above ±1, which the crusher's
// [−1, 1] clamp would cut. The crusher keeps processing while bypassed
// (with downsample increment 1 it re-takes every sample), so when it is
// engaged mid-note its hold starts from the previous sample, not from 0 or
// a stale value.

namespace {

void setUpResonantVoice(ideath::Voice& v)
{
    v.prepare(kSampleRate);
    v.setSource(ideath::Voice::Source::Oscillator);
    v.setOscWaveform(1.0f);
    v.setAttack(0.005f);
    v.setDecay(0.05f);
    v.setSustain(0.5f);
    v.setRelease(0.1f);
    v.setFilter(ideath::Voice::FilterType::Lowpass, 1000.0f, 4.0f);
}

} // namespace

TEST_CASE("Voice: default BitCrusher is bypassed (bit-exact, peaks above 1 kept)", "[voice]")
{
    // Offline chain with the same parameters and the Q → resonance mapping
    // of Voice::setFilter (header). q = 4 → res ≈ 0.741, Q_svf = 1/(2 − 2·res)
    // ≈ 1.93: the saw's 220 Hz edges ring through the 1 kHz low-pass above 1,
    // so the run must contain |sample| > 1 for the clamp to be tested at all.
    ideath::Voice v;
    setUpResonantVoice(v);

    ideath::Oscillator osc;
    osc.prepare(kSampleRate);
    osc.setFrequency(220.0f);
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.005f);
    env.setDecay(0.05f);
    env.setSustain(0.5f);
    env.setRelease(0.1f);
    ideath::SVFilter filter;
    filter.prepare(kSampleRate);
    filter.setCutoff(1000.0f);
    filter.setResonance((1.0f - (0.707f / 4.0f)) * 0.9f);
    filter.setMode(ideath::SVFilter::Mode::Lowpass);

    v.noteOn(220.0f, 1.0f);
    env.noteOn();

    float peak = 0.0f;
    for (int i = 0; i < 4096; ++i)
    {
        const float ref = filter.process(osc.process(1.0f)) * env.process();
        const float out = v.process();
        INFO("sample " << i);
        REQUIRE(out == ref);
        peak = std::max(peak, std::fabs(ref));
    }
    REQUIRE(peak > 1.0f);
}

TEST_CASE("Voice: BitCrusher engages below 32 bits and bypasses again at 32", "[voice]")
{
    // At 4 bits (half = 8) every output is k/8 with k ∈ [−8, 7] (BitCrusher
    // header), so out·8 is an integer in that range — exact, since scaling
    // by 8 is exact. Back at 32 bits (downsample still off) the crusher is
    // bypassed, and the voice must match bit for bit a twin that never
    // left the defaults: the crusher feeds nothing back into the chain.
    ideath::Voice v;
    ideath::Voice twin;
    setUpResonantVoice(v);
    setUpResonantVoice(twin);
    v.setBitDepth(4);
    v.noteOn(220.0f, 1.0f);
    twin.noteOn(220.0f, 1.0f);

    for (int i = 0; i < 2048; ++i)
    {
        const float out = v.process();
        twin.process();
        const float k = out * 8.0f;
        INFO("sample " << i << ", out = " << out);
        REQUIRE(k == std::round(k));
        REQUIRE(k >= -8.0f);
        REQUIRE(k <= 7.0f);
    }

    v.setBitDepth(32);
    for (int i = 0; i < 2048; ++i)
    {
        INFO("sample " << i);
        REQUIRE(v.process() == twin.process());
    }
}

TEST_CASE("Voice: engaging the downsampler mid-note holds the previous sample", "[voice]")
{
    // While bypassed the crusher runs with increment 1 and re-takes every
    // sample at 32 bits, so its hold is the previous bypassed output
    // (exact for |x| ≥ 2^−8, where x·2^31 is already an integer; the
    // REQUIRE below checks that case) and its phase is 0. Engaging at
    // rate sr/10 (increment 0.1f) the next call adds 0.1 < 1: no new
    // sample, the output is the hold. The following 8 calls bring the
    // phase to at most 9·0.1f plus 9 roundings of ≤ 2^−24 each < 1, so
    // they hold too. A crusher left idle while bypassed would output its
    // reset value 0 (or a stale hold) here instead.
    ideath::Voice v;
    ideath::Voice twin;
    setUpResonantVoice(v);
    setUpResonantVoice(twin);
    v.noteOn(220.0f, 1.0f);
    twin.noteOn(220.0f, 1.0f);

    constexpr int kEngageAt = 1000;
    float previous = 0.0f;
    for (int i = 0; i < kEngageAt; ++i)
    {
        previous = twin.process();
        REQUIRE(v.process() == previous);
    }
    // The hold equals the bypassed output only inside the crusher's range:
    // at or above 1 its clamp would store ±1 (or 1 − 2^−31 rounding to 1).
    REQUIRE(std::fabs(previous) >= 1.0f / 256.0f);
    REQUIRE(std::fabs(previous) < 1.0f);

    v.setDownsampleRate(kSampleRate / 10.0f);
    for (int i = 0; i < 9; ++i)
    {
        INFO("sample " << kEngageAt + i);
        REQUIRE(v.process() == previous);
    }
}

TEST_CASE("Voice: oscillator waveform is clamped to [0, 1]", "[voice]")
{
    // The morph mixes square and saw linearly; outside [0, 1] it would
    // extrapolate (±inf gives inf − inf).  Clamped, 5 and +inf play the saw
    // (1) and −2 and −inf the square (0), bit for bit.
    auto render = [](float wf) {
        ideath::Voice v;
        v.prepare(kSampleRate);
        v.setOscWaveform(wf);
        v.noteOn(220.0f, 1.0f);
        std::vector<float> out(2048);
        for (auto& y : out) y = v.process();
        return out;
    };
    const auto saw = render(1.0f), square = render(0.0f);
    REQUIRE(render(5.0f) == saw);
    REQUIRE(render(std::numeric_limits<float>::infinity()) == saw);
    REQUIRE(render(-2.0f) == square);
    REQUIRE(render(-std::numeric_limits<float>::infinity()) == square);
}

TEST_CASE("Voice: settings survive prepare at a new rate", "[voice]")
{
    // prepare() keeps every setting (times in seconds, rates in Hz, the
    // loaded wavetable) and re-derives what depends on the rate, so a voice
    // configured at 44.1 kHz and then prepared at 48 kHz matches one
    // configured at 48 kHz bit for bit, for every source.
    static const float table[8] = { -1.0f, -0.5f, 0.9f, 0.2f, 0.7f, -0.3f, 0.1f, -0.8f };
    auto configure = [](ideath::Voice& v, ideath::Voice::Source s) {
        v.setSource(s);
        v.setOscWaveform(0.3f);
        v.setWavetableNormalized(table, 8);
        v.setAttack(0.05f); v.setDecay(0.2f); v.setSustain(0.4f); v.setRelease(0.3f);
        v.setFilter(ideath::Voice::FilterType::Lowpass, 900.0f, 3.0f);
        v.setLfoRate(6.0f); v.setLfoPitchDepth(0.7f);
        v.setPortamento(0.05f);
        v.setBitDepth(6); v.setDownsampleRate(8000.0f);
    };
    for (auto s : { ideath::Voice::Source::Oscillator, ideath::Voice::Source::Wavetable,
                    ideath::Voice::Source::Noise })
    {
        ideath::Voice a, b;
        a.prepare(kSampleRate);
        configure(a, s);
        a.prepare(48000.0f);
        b.prepare(48000.0f);
        configure(b, s);
        a.noteOn(220.0f);
        b.noteOn(220.0f);
        for (int i = 0; i < 48000; ++i)
        {
            if (i == 30000) { a.noteOn(330.0f); b.noteOn(330.0f); }
            if (i == 40000) { a.noteOff(); b.noteOff(); }
            const float x = a.process(), y = b.process();
            REQUIRE(std::memcmp(&x, &y, sizeof x) == 0);
        }
    }
}
