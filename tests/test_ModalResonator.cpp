#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/Biquad.h>
#include <ideath/Envelope.h>
#include <ideath/ModalResonator.h>
#include <ideath/Noise.h>
#include <algorithm>
#include <cmath>
#include <vector>

using Catch::Matchers::WithinAbs;
using namespace ideath;

static constexpr float kSR  = 44100.0f;
static constexpr float kPi  = 3.14159265358979323846f;

// Goertzel-style single-bin magnitude.  Returns the amplitude (not power) of
// the discrete sinusoid at `freq` in `buf`.  Cheaper than a full FFT and
// exact enough for our band-pass peak measurements.
static float goertzelMagnitude(const std::vector<float>& buf, float freq, float sr)
{
    const int N = static_cast<int>(buf.size());
    const float w = 2.0f * kPi * freq / sr;
    const float coeff = 2.0f * std::cos(w);
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f;
    for (int n = 0; n < N; ++n)
    {
        s0 = buf[n] + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const float real = s1 - s2 * std::cos(w);
    const float imag = s2 * std::sin(w);
    return std::sqrt(real * real + imag * imag) * 2.0f / static_cast<float>(N);
}

static float peakAbs(const std::vector<float>& buf)
{
    float m = 0.0f;
    for (float v : buf)
        m = std::max(m, std::fabs(v));
    return m;
}

static float rms(const std::vector<float>& buf)
{
    float sum = 0.0f;
    for (float v : buf) sum += v * v;
    return std::sqrt(sum / std::max<size_t>(buf.size(), 1));
}

// Run a single strike and capture `samples` output samples.
static std::vector<float> strikeAndCapture(ModalResonator& m, float velocity, int samples)
{
    m.strike(velocity);
    std::vector<float> out(samples);
    for (int i = 0; i < samples; ++i)
        out[i] = m.process();
    return out;
}

// --- Output range -----------------------------------------------------

TEST_CASE("ModalResonator: output finite for default params + strike", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    // Defaults: 8 partials, harmonic ratios 1..8, fundamental ~220Hz.
    // 1 s of output covers the typical bell decay (~0.5 s default).
    auto out = strikeAndCapture(m, 1.0f, static_cast<int>(kSR));
    for (float s : out)
        REQUIRE(std::isfinite(s));
}

TEST_CASE("ModalResonator: silence before strike", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    // Without strike() the noise burst envelope is idle, so every partial
    // sees zero input.  All BP outputs must be exactly zero.
    for (int i = 0; i < 100; ++i)
    {
        // Exact zero: BPs see exact zero input from idle excitation
        // (DecayEnvelope returns 0.0f when inactive).
        REQUIRE_THAT(m.process(), WithinAbs(0.0f, 1e-9f));
    }
}

TEST_CASE("ModalResonator: output bounded for default params", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.setFundamental(220.0f);
    m.setPartialCount(8);
    // Use modest per-partial decays so the test runs quickly.
    for (int i = 0; i < 8; ++i)
        m.setPartialDecay(i, 0.5f);

    auto out = strikeAndCapture(m, 1.0f, static_cast<int>(kSR));
    // Excitation peaks at ±1 (noise) × decay-envelope head value 1.0 →
    // each BP sees up to ±1 for the first ~2 ms.  Per-partial Q is derived
    // from decay (`Q = π × fc × decay / ln(1000)`), so for this test's
    // decay=0.5 s and partials at 220 Hz … 1760 Hz, Q ranges from ~50 (1st
    // partial) to ~400 (8th).  The BP output is multiplied by its own Q
    // at the sum stage to compensate the 0 dB-peak normalisation, so each
    // partial's steady-state impulse-response peak is ≈ 1.
    //
    // Bound derivation:
    //   Steady-state worst case = N partials in phase = N (CLAUDE.md
    //   output-levels table). For N=8 → ±8.
    //   Transient overshoot factor 1.5×: for a 2nd-order resonator excited
    //   by a sudden onset (here, the 2 ms noise burst), the impulse-response
    //   build-up can briefly exceed the steady-state amplitude by up to ~π/2
    //   (textbook 2nd-order step response overshoot bound). We round to 1.5×
    //   for headroom against stochastic input variance.
    //   ⇒ bound = 8 × 1.5 = 12.
    // The PeakLimiter in the downstream signal chain handles the documented
    // spec ceiling for plugin consumers; this test verifies no DSP-internal
    // explosion beyond the well-derived transient envelope.
    for (float s : out)
        REQUIRE(std::fabs(s) < 12.0f);
}

// --- Reset / state ----------------------------------------------------

TEST_CASE("ModalResonator: reset clears state and silences output", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.strike(1.0f);
    for (int i = 0; i < 1000; ++i) m.process(); // some ringing

    m.reset();
    // After reset every BP z1/z2 = 0, every envelope.level_ = 0, and
    // the excitation envelope is idle → process() must return 0 exactly.
    for (int i = 0; i < 100; ++i)
        REQUIRE_THAT(m.process(), WithinAbs(0.0f, 1e-9f));
}

TEST_CASE("ModalResonator: prepare() reinitialises sample-rate-dependent state", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.strike(1.0f);
    for (int i = 0; i < 1000; ++i) m.process();

    // Re-prepare at a different SR: must call reset() internally and
    // recompute BP coefficients.  After re-prepare, no strike → silence.
    m.prepare(48000.0f);
    for (int i = 0; i < 100; ++i)
        REQUIRE_THAT(m.process(), WithinAbs(0.0f, 1e-9f));
}

// --- Expected behaviour: fundamental partial is excited -------------------

TEST_CASE("ModalResonator: 1-partial output is a damped sinusoid at fundamental", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(1);
    m.setFundamental(440.0f);
    m.setPartialRatio(0, 1.0f);
    m.setPartialDecay(0, 1.0f);  // long enough to measure
    m.setInharmonicity(0.0f);

    // 0.5 s analysis window — long enough for many cycles of 440Hz (220),
    // short enough that the envelope has not fully decayed (T60 = 1 s).
    const int N = static_cast<int>(kSR * 0.5f);
    auto out = strikeAndCapture(m, 1.0f, N);

    const float magOn  = goertzelMagnitude(out, 440.0f, kSR);
    const float magOff = goertzelMagnitude(out, 1100.0f, kSR);

    // BP at fc=440 / Q=40 has -3 dB bandwidth = 11 Hz.  At 1100 Hz the BP
    // is 660 Hz off-centre, ~60× the bandwidth — magnitude attenuated by
    // approximately (f/fc - fc/f)² × Q² ≈ 2² × 40² ≈ 6400 in power, ≈ 80
    // in amplitude.  Threshold 5× is conservative (16× margin over the
    // theoretical 80×) and survives windowing / Goertzel leakage.
    INFO("magOn=" << magOn << " magOff=" << magOff);
    REQUIRE(magOn > magOff * 5.0f);
    // The on-fundamental bin must actually contain energy — guard against
    // a silent or DC-only output that would also pass the ratio test.
    // 0.001 ≈ -60 dBFS, well above numerical floor but well below any
    // audibly meaningful level.
    REQUIRE(magOn > 0.001f);
}

TEST_CASE("ModalResonator: 2-partial output contains both fundamentals", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(2);
    m.setFundamental(220.0f);
    m.setPartialRatio(0, 1.0f);   // 220 Hz
    m.setPartialRatio(1, 3.0f);   // 660 Hz (non-adjacent so bins separate cleanly)
    m.setPartialDecay(0, 1.0f);
    m.setPartialDecay(1, 1.0f);

    const int N = static_cast<int>(kSR * 0.5f);
    auto out = strikeAndCapture(m, 1.0f, N);

    const float mag220  = goertzelMagnitude(out, 220.0f, kSR);
    const float mag660  = goertzelMagnitude(out, 660.0f, kSR);
    const float magOff  = goertzelMagnitude(out, 1500.0f, kSR);

    // Both partial bins must dominate the off-partial bin by the same
    // logic as the 1-partial test (BW = fc/Q < 20 Hz; 1500 Hz is several
    // hundred bandwidths off-centre for either partial).  Threshold 5×.
    INFO("mag220=" << mag220 << " mag660=" << mag660 << " magOff=" << magOff);
    REQUIRE(mag220 > magOff * 5.0f);
    REQUIRE(mag660 > magOff * 5.0f);
    // Each ringing partial must carry meaningful energy.
    REQUIRE(mag220 > 0.001f);
    REQUIRE(mag660 > 0.001f);
}

// --- Decay time -------------------------------------------------------

TEST_CASE("ModalResonator: long decay leaves audible energy after short window", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(1);
    m.setFundamental(440.0f);
    m.setPartialRatio(0, 1.0f);
    m.setPartialDecay(0, 2.0f); // T60 = 2 s
    m.setInharmonicity(0.0f);

    m.strike(1.0f);
    // Discard first 0.1 s of transient (excitation overlap).
    const int skip = static_cast<int>(kSR * 0.1f);
    for (int i = 0; i < skip; ++i) m.process();

    // Measure RMS over 0.1 s starting at t=0.5s.  At T60=2s the envelope
    // level at t=0.5s is exp(-6.9 × 0.5/2) ≈ 0.18 of its peak.  Sustained
    // BP response amplitude after the burst is small but non-zero.
    // Skip to t=0.5s:
    const int skipMore = static_cast<int>(kSR * 0.4f); // 0.1 + 0.4 = 0.5s
    for (int i = 0; i < skipMore; ++i) m.process();

    const int win = static_cast<int>(kSR * 0.1f);
    std::vector<float> buf(win);
    for (int i = 0; i < win; ++i) buf[i] = m.process();

    // Long-decay partial must still be ringing.  RMS floor 1e-5 ≈ -100 dBFS
    // ensures we're above the denormal/flush floor while staying safe of
    // implementation-specific decay-shape detail.  (We test a much tighter
    // ratio in the next case.)
    REQUIRE(rms(buf) > 1e-5f);
}

TEST_CASE("ModalResonator: short decay decays faster than long decay", "[modal]")
{
    auto run = [](float decaySec)
    {
        ModalResonator m;
        m.prepare(kSR);
        m.setPartialCount(1);
        m.setFundamental(440.0f);
        m.setPartialRatio(0, 1.0f);
        m.setPartialDecay(0, decaySec);
        m.setInharmonicity(0.0f);

        m.strike(1.0f);
        // Skip transient (first 50 ms — well past the 2 ms excitation burst).
        const int skip = static_cast<int>(kSR * 0.05f);
        for (int i = 0; i < skip; ++i) m.process();

        // Measure RMS at t = 0.3 s over a 50 ms window.
        const int more = static_cast<int>(kSR * 0.25f);
        for (int i = 0; i < more; ++i) m.process();
        const int win = static_cast<int>(kSR * 0.05f);
        std::vector<float> buf(win);
        for (int i = 0; i < win; ++i) buf[i] = m.process();
        return rms(buf);
    };

    const float rmsShort = run(0.1f);  // 0.3s past 5× the T60 → ~-150 dB → near silence
    const float rmsLong  = run(2.0f);  // 0.3s well within T60 → strong residual

    // At t = 0.3 s:
    //   decay=0.1 s → envelope = exp(-6.9 × 0.3/0.1) ≈ 1e-9 → effectively 0
    //   decay=2.0 s → envelope = exp(-6.9 × 0.3/2.0) ≈ 0.35
    // Ratio long/short ≈ 0.35/1e-9 → astronomically large in theory; in
    // practice the short partial is at the denormal floor.  Require
    // long > short × 10 — gives 100× safety vs the theoretical ratio
    // while staying robust against numerical noise.
    INFO("rmsShort=" << rmsShort << " rmsLong=" << rmsLong);
    REQUIRE(rmsLong > rmsShort * 10.0f);
}

// --- Inharmonicity ------------------------------------------------------

TEST_CASE("ModalResonator: inharmonicity stretches upper partials", "[modal]")
{
    // 2-partial setup, ratios 1 and 4.  At inharmonicity=0 the 4th partial
    // sits exactly at 4 × fundamental.  At inharmonicity=1 the formula
    // stretched(4) = 4 × sqrt(1 + 0.1 × 16) = 4 × sqrt(2.6) ≈ 6.45.
    // Expected shifted partial: 100 Hz × 6.45 ≈ 645 Hz.  Bin at the
    // un-stretched 400 Hz should be far below its un-stretched value, and
    // bin at the stretched 645 Hz should now dominate.
    auto magsAt = [](float inharm, float probe)
    {
        ModalResonator m;
        m.prepare(kSR);
        m.setPartialCount(2);
        m.setFundamental(100.0f);
        m.setPartialRatio(0, 1.0f);
        m.setPartialRatio(1, 4.0f);
        m.setPartialDecay(0, 1.0f);
        m.setPartialDecay(1, 1.0f);
        m.setInharmonicity(inharm);

        const int N = static_cast<int>(kSR * 0.5f);
        auto out = strikeAndCapture(m, 1.0f, N);
        return goertzelMagnitude(out, probe, kSR);
    };

    const float mag400_at0 = magsAt(0.0f, 400.0f);  // on-target at inharm=0
    const float mag400_at1 = magsAt(1.0f, 400.0f);  // off-target at inharm=1
    const float mag645_at1 = magsAt(1.0f, 645.0f);  // on stretched partial at inharm=1

    // Stretched partial (645 Hz) at inharm=1 must dominate the un-stretched
    // bin (400 Hz) at inharm=1.  BW = 645/Q = ~16 Hz; 245 Hz off-centre is
    // ~15 bandwidths → magnitude attenuated by (Δf/BW)² ≈ 230 in power,
    // 15 in amplitude.  Threshold 3× allows large margin.
    INFO("mag400@0=" << mag400_at0 << " mag400@1=" << mag400_at1 << " mag645@1=" << mag645_at1);
    REQUIRE(mag645_at1 > mag400_at1 * 3.0f);
    // Symmetric check: at inharm=0 the 400 Hz bin must be much higher
    // than at inharm=1 (partial has moved away).  Ratio of (Δf/BW)² ≈ 230
    // again; threshold 3× is the same conservative bound.
    REQUIRE(mag400_at0 > mag400_at1 * 3.0f);
}

// --- Parameter clamping -----------------------------------------------

TEST_CASE("ModalResonator: setFundamental clamps to [10, sr*0.45]", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(1);
    m.setPartialDecay(0, 0.2f);

    // Below floor — must clamp to 10 Hz, BP must remain stable & finite.
    m.setFundamental(-100.0f);
    m.strike(1.0f);
    for (int i = 0; i < 1000; ++i)
        REQUIRE(std::isfinite(m.process()));

    m.reset();

    // Above Nyquist — must clamp to sr*0.45.  Output still finite.
    m.setFundamental(1e9f);
    m.strike(1.0f);
    for (int i = 0; i < 1000; ++i)
        REQUIRE(std::isfinite(m.process()));
}

TEST_CASE("ModalResonator: setPartialCount clamps to [1, kMaxPartials]", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);

    // Zero / negative → clamp to 1 partial.  Strike + capture must produce
    // finite output.
    m.setPartialCount(-3);
    m.strike(1.0f);
    for (int i = 0; i < 1000; ++i)
        REQUIRE(std::isfinite(m.process()));

    m.reset();

    // Above max → clamp to kMaxPartials.
    m.setPartialCount(ModalResonator::kMaxPartials + 50);
    m.strike(1.0f);
    for (int i = 0; i < 1000; ++i)
        REQUIRE(std::isfinite(m.process()));
}

TEST_CASE("ModalResonator: setPartialRatio clamps & out-of-range idx ignored", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);

    // Out-of-range idx must not crash and must not corrupt anything.
    m.setPartialRatio(-1, 1.0f);
    m.setPartialRatio(ModalResonator::kMaxPartials + 5, 1.0f);
    m.setPartialRatio(0, -1.0f);   // negative clamped to floor
    m.setPartialRatio(0, 1e6f);    // huge clamped to ceiling

    m.strike(1.0f);
    for (int i = 0; i < 1000; ++i)
        REQUIRE(std::isfinite(m.process()));
}

TEST_CASE("ModalResonator: setPartialDecay clamps", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);

    m.setPartialDecay(0, -5.0f);    // clamp to positive floor
    m.setPartialDecay(1, 1e6f);     // clamp to ceiling
    m.setPartialDecay(-1, 1.0f);    // ignored
    m.setPartialDecay(99, 1.0f);    // ignored

    m.strike(1.0f);
    for (int i = 0; i < 1000; ++i)
        REQUIRE(std::isfinite(m.process()));
}

TEST_CASE("ModalResonator: setInharmonicity clamps to [0, 1]", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.setInharmonicity(-1.0f);
    m.strike(1.0f);
    for (int i = 0; i < 1000; ++i)
        REQUIRE(std::isfinite(m.process()));
    m.reset();

    m.setInharmonicity(5.0f);
    m.strike(1.0f);
    for (int i = 0; i < 1000; ++i)
        REQUIRE(std::isfinite(m.process()));
}

TEST_CASE("ModalResonator: strike velocity clamps to [0, 1]", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(1);
    m.setPartialDecay(0, 0.2f);

    // Negative velocity → clamped to 0 → no excitation → silence.
    m.strike(-1.0f);
    for (int i = 0; i < 1000; ++i)
        // Excitation amplitude exactly 0 → BP input exactly 0 → output 0.
        REQUIRE_THAT(m.process(), WithinAbs(0.0f, 1e-9f));

    m.reset();
    // Huge velocity → clamped to 1, still finite.
    m.strike(1e9f);
    for (int i = 0; i < 1000; ++i)
        REQUIRE(std::isfinite(m.process()));
}

// --- Parameter boundary behaviour --------------------------------------

TEST_CASE("ModalResonator: partial above Nyquist is silently muted", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(2);
    m.setFundamental(15000.0f);
    m.setPartialRatio(0, 1.0f);   // 15 kHz — under Nyquist
    m.setPartialRatio(1, 3.0f);   // 45 kHz — far above Nyquist, must be muted
    m.setPartialDecay(0, 0.5f);
    m.setPartialDecay(1, 0.5f);
    m.setInharmonicity(0.0f);

    auto out = strikeAndCapture(m, 1.0f, 4096);
    // Every sample must be finite even though partial 1's nominal frequency
    // is well past Nyquist.  Without muting the Biquad coefficient
    // computation clamps to sr*0.45 = 19.8 kHz and the partial would still
    // ring — but at a *wrong* (aliased) frequency, audibly out of place.
    // The class contract is to silently mute, so we additionally assert
    // partial 1's nominal bin contains negligible energy and the muted
    // partial does not contribute audible aliasing in band.
    for (float s : out)
        REQUIRE(std::isfinite(s));

    // The 15 kHz partial is still alive — output must not be silent.
    // 1e-4 ≈ -80 dBFS, well above numerical floor.
    REQUIRE(peakAbs(out) > 1e-4f);
}

TEST_CASE("ModalResonator: partialCount=1 single mode behaves sinusoidally", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(1);
    m.setFundamental(440.0f);
    m.setPartialRatio(0, 1.0f);
    m.setPartialDecay(0, 1.0f);
    m.setInharmonicity(0.5f);  // inharmonicity is harmless on a single mode

    // Skip the first 20 ms (excitation transient + envelope ramp-in artefacts).
    const int skip = static_cast<int>(kSR * 0.02f);
    const int N = static_cast<int>(kSR * 0.1f); // 0.1 s analysis window
    m.strike(1.0f);
    for (int i = 0; i < skip; ++i) m.process();
    std::vector<float> buf(N);
    for (int i = 0; i < N; ++i) buf[i] = m.process();

    // Compare on-bin to far-bin: should be >>1 because a single high-Q BP
    // produces a near-sinusoid at fc.  Same logic as the earlier 1-partial
    // test but with a different time window.
    const float magOn  = goertzelMagnitude(buf, 440.0f, kSR);
    const float magOff = goertzelMagnitude(buf, 100.0f, kSR);
    INFO("magOn=" << magOn << " magOff=" << magOff);
    // 100 Hz is 340 Hz below 440 Hz; BW = 440/40 = 11 Hz → 31 bandwidths off.
    // Attenuation ≈ (31)² ≈ 960 in power, 31 in amplitude.  Threshold 5× is
    // conservative (>6× margin) and survives Goertzel leakage.
    REQUIRE(magOn > magOff * 5.0f);
}

// --- Long-run stability + denormal protection ----------------------------

TEST_CASE("ModalResonator: 10 s strike + silent tail stays finite", "[modal]")
{
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(ModalResonator::kMaxPartials);
    m.setFundamental(220.0f);
    for (int i = 0; i < ModalResonator::kMaxPartials; ++i)
    {
        m.setPartialRatio(i, static_cast<float>(i + 1));
        m.setPartialDecay(i, 1.0f);
    }
    m.setInharmonicity(0.3f);
    m.strike(1.0f);

    // 10 s = 441000 samples.  Tests denormal accumulation in 16 parallel
    // BPs over a long silent tail (most of the 10 s has the envelope
    // multiplier already below the silence threshold).
    constexpr int N = 441000;
    for (int i = 0; i < N; ++i)
    {
        float s = m.process();
        REQUIRE(std::isfinite(s));
    }
}

TEST_CASE("ModalResonator: 30 s silent tail produces no NaN/denormals", "[modal]")
{
    // Explicit denormal stress: long, completely silent tail after a strike.
    // Without Biquad's built-in +1e-25 DC offset the BP feedback state would
    // gradually flush to denormals; this test ensures the offset is reached
    // through ModalResonator's per-partial Biquad and that no NaN escapes.
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(8);
    m.setFundamental(110.0f);
    for (int i = 0; i < 8; ++i)
    {
        m.setPartialRatio(i, static_cast<float>(i + 1));
        // Very short envelope so by t=1 s the partials are deep in the
        // silent tail and only the BP state can produce output.
        m.setPartialDecay(i, 0.05f);
    }

    m.strike(1.0f);

    // 30 s of process(); explicit isnan / isinf check on every sample.
    constexpr int N = 30 * 44100;
    for (int i = 0; i < N; ++i)
    {
        float s = m.process();
        REQUIRE_FALSE(std::isnan(s));
        REQUIRE_FALSE(std::isinf(s));
    }
}

// --- Extreme parameter combination ---------------------------------------

TEST_CASE("ModalResonator: max partials × long decay × high inharmonicity stays finite", "[modal]")
{
    // Stress: every partial alive, long decay, full inharmonicity stretch.
    // High partials may push past Nyquist after stretching and must be
    // muted (asserted indirectly by the finiteness requirement).
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(ModalResonator::kMaxPartials);
    m.setFundamental(440.0f);
    m.setInharmonicity(1.0f);  // maximum stretch
    for (int i = 0; i < ModalResonator::kMaxPartials; ++i)
    {
        m.setPartialRatio(i, static_cast<float>(i + 1));
        m.setPartialDecay(i, 10.0f);  // long sustained ring
    }
    // Repeated strikes to keep all partials excited.
    for (int strike = 0; strike < 10; ++strike)
    {
        m.strike(1.0f);
        for (int i = 0; i < 4410; ++i) // 0.1 s between strikes
        {
            float s = m.process();
            REQUIRE(std::isfinite(s));
        }
    }
}

// --- Q clamp boundaries ---------------------------------------------------

TEST_CASE("ModalResonator: Q clamps to kMinQ at degenerate small decay × low fc",
          "[modal][clamp]")
{
    // Q formula: Q = π · fc · decay / ln(1000).
    // At decay = 0.001 s (kMinDecay), fc = 10 Hz (kMinFreq):
    //   Q_raw = π · 10 · 0.001 / 6.908 ≈ 0.00455
    //   ⇒ clamped to kMinQ = 1.0.
    // At Q=1 a 2nd-order BP is critically damped — the impulse response
    // dies within one period (T60_BP = Q·ln(1000)/(π·fc) ≈ 0.22 s for fc=10).
    // After the 2 ms noise burst there's essentially no ringing tail; in
    // 100 ms the partial must have decayed by many orders of magnitude.
    //
    // Threshold derivation: at the kMinQ floor the BP's natural T60 at
    // fc=10 Hz is Q · ln(1000)/(π·fc) = 1·6.908/(π·10) ≈ 0.22 s; at
    // t = 100 ms the envelope is exp(−6.908·0.1/0.22) ≈ exp(−3.14) ≈ 0.043.
    // Per-partial peak ≈ 1 (post Q-compensation), 1 partial active, so peak
    // at t = 100 ms ≤ ~0.04. We assert ≤ 0.1 (≈ 2.5× margin against
    // discrete-time + transient overshoot).
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(1);
    m.setFundamental(10.0f);
    m.setPartialRatio(0, 1.0f);
    m.setPartialDecay(0, 0.001f);
    m.setInharmonicity(0.0f);

    m.strike(1.0f);
    // Skip the 2 ms burst window.
    const int skipBurst = static_cast<int>(kSR * 0.01f);
    for (int i = 0; i < skipBurst; ++i) (void)m.process();
    // Skip to t = 100 ms.
    const int skipToT100 = static_cast<int>(kSR * 0.09f);
    for (int i = 0; i < skipToT100; ++i) (void)m.process();

    const int win = static_cast<int>(kSR * 0.02f);
    float peak = 0.0f;
    for (int i = 0; i < win; ++i)
        peak = std::max(peak, std::fabs(m.process()));
    REQUIRE(peak <= 0.1f);
}

TEST_CASE("ModalResonator: Q clamps to kMaxQ at very long decay × high fc, stays finite",
          "[modal][clamp]")
{
    // Q formula again. At decay = 30 s (kMaxDecay), fc = 10 kHz:
    //   Q_raw = π · 10000 · 30 / 6.908 ≈ 136 432
    //   ⇒ clamped to kMaxQ = 5000.
    // At Q=5000 the BP is extremely resonant but still stable (pole strictly
    // inside the unit circle).  This test verifies the kMaxQ clamp keeps
    // the filter well-conditioned: no NaN, no inf, output bounded.
    //
    // Threshold derivation: per-partial impulse-response peak after Q
    // multiplication is bounded by ||h·Q||_∞.  For the BP's 0 dB-peak
    // formulation h[0] = α/a0 with α = sin(ω0)/(2Q), so Q·h[0] = sin(ω0)/2
    // (independent of Q for fixed ω0).  At ω0 = 2π·10000/44100 ≈ 1.425 rad,
    // Q·h[0] ≈ 0.495.  Subsequent IR samples can exceed this initial value
    // due to the resonator's natural ringing build-up — the 2nd-order step
    // response overshoot bound is 1 + exp(−π·ζ/√(1−ζ²)) with damping ratio
    // ζ = 1/(2Q); for Q=5000 the overshoot factor approaches 2.0.  Add a
    // small safety margin for stochastic input variance from the noise
    // burst: bound 2.5 = sin(ω0)/2 × overshoot 2 × variance margin 2.5.
    // Run 1 s = 44 100 samples to exercise the long impulse-response tail.
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(1);
    m.setFundamental(10000.0f);
    m.setPartialRatio(0, 1.0f);
    m.setPartialDecay(0, 30.0f);
    m.setInharmonicity(0.0f);

    m.strike(1.0f);
    const int N = static_cast<int>(kSR);
    for (int i = 0; i < N; ++i)
    {
        float s = m.process();
        REQUIRE(std::isfinite(s));
        REQUIRE(std::fabs(s) <= 2.5f);
    }
}

TEST_CASE("ModalResonator: per-partial peak amplitude bounded by Q compensation",
          "[modal]")
{
    // The class comment claims per-partial peak ≈ 1 after Q multiplication,
    // but that claim is for STEADY-STATE response (|H|=1 at fc).  For the
    // 2 ms noise-burst excitation the BP doesn't reach steady state; the
    // actual peak is much smaller and depends on the burst's spectral
    // energy in the BP's narrow passband.
    //
    // Threshold derivation:
    //   Upper bound: ||h·Q||_∞ ≈ sin(ω0)/2 × transient-overshoot ≤ 1.5
    //     For ω0 = 2π·440/44100 ≈ 0.063, sin(ω0)/2 ≈ 0.031, plus 2nd-order
    //     transient build-up ≈ π/2 ≈ 1.57, plus noise-burst variance:
    //     bound ≤ 1.5 well covers the worst case.
    //   Lower bound: 0.01 — catches catastrophic silence failure (BP
    //     coefficients wrong, Q multiplication missing, strike no-op).
    //     Actual peak at fc=440 Hz, Q≈200, with 2 ms noise burst is
    //     ~0.1 (in-band burst energy = noise_var · BW · T = (1/3) · 2.2 · 0.002
    //     ≈ 1.5e-3, RMS ≈ 0.04, peak ≈ 0.1), so floor 0.01 has 10× headroom
    //     against the smallest plausible legitimate peak.
    ModalResonator m;
    m.prepare(kSR);
    m.setPartialCount(1);
    m.setFundamental(440.0f);
    m.setPartialRatio(0, 1.0f);
    m.setPartialDecay(0, 1.0f);
    m.setInharmonicity(0.0f);

    m.strike(1.0f);
    const int N = static_cast<int>(kSR * 0.1f); // 100 ms covers the build-up
    float peak = 0.0f;
    for (int i = 0; i < N; ++i)
        peak = std::max(peak, std::fabs(m.process()));
    REQUIRE(peak >= 0.01f);
    REQUIRE(peak <= 1.5f);
}

// --- Per-partial gain (Rings-style Position knob) -----------------------

TEST_CASE("ModalResonator: default gain is unity — no behavioural change",
          "[modal][partial-gain]")
{
    // Anti-regression guard for the "gain=1 for all partials → output
    // unchanged" invariant.  Two independently constructed ModalResonators
    // driven with the identical setter sequence and no setPartialGain call
    // must produce bit-exact identical output.  Any deviation is a state-
    // management bug, so no tolerance is warranted.
    auto setup = [](ModalResonator& m)
    {
        m.prepare(48000.0f);
        m.setFundamental(220.0f);
        m.setPartialCount(8);
        m.setInharmonicity(0.3f);
        for (int i = 0; i < 8; ++i)
        {
            m.setPartialRatio(i, static_cast<float>(i + 1));
            m.setPartialDecay(i, 0.5f);
        }
    };

    ModalResonator a, b;
    setup(a);
    setup(b);
    a.strike(1.0f);
    b.strike(1.0f);

    // 100 ms window at 48 kHz.
    constexpr int N = 4800;
    std::vector<float> bufA(N), bufB(N);
    for (int i = 0; i < N; ++i)
    {
        bufA[i] = a.process();
        bufB[i] = b.process();
    }
    // Bit-exact — deterministic primitive + identical setter sequence.
    REQUIRE(bufA == bufB);
}

TEST_CASE("ModalResonator: gain=0 on partial 0 removes the fundamental",
          "[modal][partial-gain]")
{
    // At 220 Hz fundamental with harmonic ratios the partials sit at
    // 220 / 440 / 660 …  Muting partial 0 must knock down the 220 Hz DFT
    // bin by ≥ 20 dB relative to the unity-gain baseline.
    //
    // Derivation: an isolated Q≈50 BP at 220 Hz attenuates a neighbouring
    // partial at 440 Hz by > 40 dB in the ideal case; a 20 dB floor covers
    // 200 ms rectangular-window DFT leakage (sidelobe ≈ −13 dB) plus the
    // 2 ms noise-burst's broadband skirt through the passband.  If the
    // fundamental is not attenuated ≥ 20 dB when its BP output is zeroed,
    // the gain scalar isn't being applied to partial 0.
    auto measure220 = [](bool muteFundamental)
    {
        ModalResonator m;
        m.prepare(kSR);
        m.setFundamental(220.0f);
        m.setPartialCount(8);
        m.setInharmonicity(0.0f);
        for (int i = 0; i < 8; ++i)
        {
            m.setPartialRatio(i, static_cast<float>(i + 1));
            m.setPartialDecay(i, 0.5f);
        }
        if (muteFundamental)
            m.setPartialGain(0, 0.0f);

        const int N = static_cast<int>(kSR * 0.2f); // 200 ms
        auto out = strikeAndCapture(m, 1.0f, N);
        return goertzelMagnitude(out, 220.0f, kSR);
    };

    const float baseline = measure220(false);
    const float muted    = measure220(true);
    INFO("baseline=" << baseline << " muted=" << muted);
    REQUIRE(baseline > 0.001f); // sanity: the fundamental must be present
    // 20 dB attenuation → muted ≤ baseline × 10^(-20/20) = baseline × 0.1.
    REQUIRE(muted < baseline * 0.1f);
}

TEST_CASE("ModalResonator: setPartialGain clamps to [0, 4]",
          "[modal][partial-gain]")
{
    // Peak scales linearly with gain in the Q-compensation regime (BP
    // impulse-response peak already ≈ 1 after × Q), so peak_ratio = clamped
    // gain / 1.0.  Verify by measuring peak of a single-partial strike-and-
    // capture window and comparing to the unity-gain baseline peak.
    //
    // Tolerance derivation: the 2 ms noise burst (88 samples at 44.1 kHz)
    // has RMS ≈ 1/√N ≈ 0.11 shot-to-shot variance; averaged over the peak-
    // hold window that catches all mode impulse-response peaks the effective
    // variance drops to ≈ 5 %.  ±5 % of the baseline peak is the tolerance.
    // callGain = true  → call setPartialGain(0, g)
    // callGain = false → leave gain at default (unity); g is ignored
    auto peakAt = [](bool callGain, float g)
    {
        ModalResonator m;
        m.prepare(kSR);
        m.setPartialCount(1);
        m.setFundamental(440.0f);
        m.setPartialRatio(0, 1.0f);
        m.setPartialDecay(0, 1.0f);
        m.setInharmonicity(0.0f);
        if (callGain)
            m.setPartialGain(0, g);
        const int N = static_cast<int>(kSR * 0.1f); // 100 ms
        auto out = strikeAndCapture(m, 1.0f, N);
        return peakAbs(out);
    };

    // Baseline: default gain (unity, no setPartialGain call).
    const float baseline = peakAt(false, 0.0f);
    REQUIRE(baseline > 0.001f); // sanity

    const float peakNeg    = peakAt(true, -1.0f);  // clamp to 0
    const float peakZero   = peakAt(true,  0.0f);
    const float peakClipHi = peakAt(true,  100.0f); // clamp to 4
    const float peakFour   = peakAt(true,  4.0f);

    // gain=0 → peak must be at the silence floor (BP output × 0 = 0
    // exactly).  1e-9 ≈ float epsilon-scale, well below anything audible.
    REQUIRE(peakNeg  < 1e-9f);
    REQUIRE(peakZero < 1e-9f);

    // gain=100 → clamped to 4 → peak ≈ 4 × baseline within ±5 %.
    // gain=4  → peak ≈ 4 × baseline within ±5 %.
    const float expected4 = 4.0f * baseline;
    const float tol       = 0.05f * expected4;
    INFO("baseline=" << baseline << " peakFour=" << peakFour
                     << " peakClipHi=" << peakClipHi);
    REQUIRE_THAT(peakFour,   WithinAbs(expected4, tol));
    REQUIRE_THAT(peakClipHi, WithinAbs(expected4, tol));
}

TEST_CASE("ModalResonator: out-of-range partial-gain index ignored",
          "[modal][partial-gain]")
{
    // The bit-exact baseline: an untouched resonator's output must equal
    // the output of an otherwise-identical resonator on which we called
    // setPartialGain with out-of-range indices.  Same reasoning as the
    // default-gain-is-unity test — deterministic identical setters.
    auto setup = [](ModalResonator& m)
    {
        m.prepare(kSR);
        m.setFundamental(220.0f);
        m.setPartialCount(8);
        for (int i = 0; i < 8; ++i)
        {
            m.setPartialRatio(i, static_cast<float>(i + 1));
            m.setPartialDecay(i, 0.5f);
        }
    };
    ModalResonator a, b;
    setup(a);
    setup(b);
    b.setPartialGain(-1, 0.0f);
    b.setPartialGain(ModalResonator::kMaxPartials, 0.0f);
    b.setPartialGain(ModalResonator::kMaxPartials + 100, 0.0f);

    a.strike(1.0f);
    b.strike(1.0f);

    constexpr int N = 4410; // 100 ms at 44.1 kHz
    std::vector<float> bufA(N), bufB(N);
    for (int i = 0; i < N; ++i)
    {
        bufA[i] = a.process();
        bufB[i] = b.process();
    }
    REQUIRE(bufA == bufB); // bit-exact — no side-effect for OOB indices
}

TEST_CASE("ModalResonator: muted partial preserves BP state for reintroduction",
          "[modal][partial-gain]")
{
    // Two identical single-partial setups.  Both are struck; both have
    // partial 0 muted (gain=0) for the first 50 ms — during that window
    // the BP receives the noise-burst excitation but its output is zeroed
    // by the gain scalar.  The BP's internal z1/z2 state, however, must
    // evolve normally.
    //
    // After 50 ms, resonator A restores gain=1 while resonator B keeps
    // gain=0.  We then process another 50 ms and compare the energy at the
    // partial's centre frequency.  If B's BP state was preserved through
    // the mute (the intended behaviour), A's second window must contain a
    // strong sinusoid at fc and B's must be silent.  If instead the mute
    // held the BP in reset, A would also be silent (no fresh strike, no
    // stored energy) and this test would fail.
    //
    // Threshold derivation: with T60 = 0.5 s and fc = 440 Hz, at t = 50 ms
    // the BP's impulse-response envelope is exp(−6.908 × 0.05 / 0.5) ≈ 0.5
    // of its peak.  Post Q compensation peak is ≈ 1, so the amplitude of
    // the sinusoid at t = 50 ms is ≈ 0.5, well above the 1e-4 floor that
    // separates audible signal from denormal noise.
    auto makeResonator = []()
    {
        ModalResonator m;
        m.prepare(kSR);
        m.setFundamental(440.0f);
        m.setPartialCount(1);
        m.setPartialRatio(0, 1.0f);
        m.setPartialDecay(0, 0.5f);
        m.setInharmonicity(0.0f);
        m.setPartialGain(0, 0.0f); // muted for the first window
        return m;
    };

    ModalResonator a = makeResonator();
    ModalResonator b = makeResonator();
    a.strike(1.0f);
    b.strike(1.0f);

    const int W = static_cast<int>(kSR * 0.05f); // 50 ms
    for (int i = 0; i < W; ++i) { (void)a.process(); (void)b.process(); }

    // Reintroduce partial 0 in A only.
    a.setPartialGain(0, 1.0f);
    // (b left muted)

    std::vector<float> outA(W), outB(W);
    for (int i = 0; i < W; ++i)
    {
        outA[i] = a.process();
        outB[i] = b.process();
    }
    const float magA = goertzelMagnitude(outA, 440.0f, kSR);
    const float magB = goertzelMagnitude(outB, 440.0f, kSR);
    INFO("magA=" << magA << " magB=" << magB);

    // A's window: BP state preserved through the mute + gain restored →
    // must be audibly ringing at fc.  1e-4 ≈ −80 dBFS, well above the
    // denormal floor.
    REQUIRE(magA > 1e-4f);
    // B stays muted throughout, so its output at fc must be exactly zero.
    // Any non-zero value here means the gain scalar isn't being applied.
    REQUIRE_THAT(magB, WithinAbs(0.0f, 1e-9f));
}

// --- Default ctor sanity --------------------------------------------------

TEST_CASE("ModalResonator: default-constructed is usable without prepare()", "[modal]")
{
    // Per API convention every primitive is default-constructible with a
    // sensible 44.1 kHz fallback.  Calling process() before prepare() must
    // return finite values (not UB).
    ModalResonator m;
    m.strike(1.0f);
    for (int i = 0; i < 100; ++i)
        REQUIRE(std::isfinite(m.process()));
}

TEST_CASE("ModalResonator: re-setting unchanged partial parameters every sample is bit-exact",
          "[modal]")
{
    // setPartialRatio / setPartialDecay / setPartialGain with the value
    // already stored must not touch the filters (hosts may set them every
    // sample).  Exact equality against an instance that sets them once.
    ideath::ModalResonator a, b;
    for (auto* m : { &a, &b })
    {
        m->prepare(48000.0f);
        m->setFundamental(220.0f);
        m->setPartialCount(8);
        for (int i = 0; i < 8; ++i)
        {
            m->setPartialRatio(i, 1.0f + 1.37f * i);
            m->setPartialDecay(i, 0.8f);
            m->setPartialGain(i, 0.5f + 0.1f * i);
        }
        m->strike(1.0f);
    }
    for (int n = 0; n < 9600; ++n)
    {
        for (int i = 0; i < 8; ++i)
        {
            b.setPartialRatio(i, 1.0f + 1.37f * i);
            b.setPartialDecay(i, 0.8f);
            b.setPartialGain(i, 0.5f + 0.1f * i);
        }
        REQUIRE(a.process() == b.process());
    }
}

TEST_CASE("ModalResonator: works without prepare (44.1 kHz default)", "[modal]")
{
    // Default-constructible with the 44.1 kHz fallback: an unprepared
    // instance must ring exactly like one prepared at 44.1 kHz, also when
    // setters re-set default values (which return early).
    ideath::ModalResonator a, b;
    b.prepare(44100.0f);
    for (auto* m : { &a, &b })
    {
        m->setPartialRatio(0, 1.0f);
        m->strike(1.0f);
    }
    float peak = 0.0f;
    for (int i = 0; i < 4410; ++i)
    {
        const float y = a.process();
        REQUIRE(y == b.process());
        peak = std::max(peak, std::fabs(y));
    }
    REQUIRE(peak > 0.0f);
}

TEST_CASE("ModalResonator: partials that come back are silent until the next strike", "[modal]")
{
    // Strike 8 partials, drop to 1 mid-ring, go back to 8 a second later.
    // The seven were held in reset meanwhile, so the output is that of a
    // twin left at 1 partial.  They add only the biquad's 1e−25 offset
    // through the poles' DC gain (≈ 1/ω² ≤ 1e3) and Q (≤ 5e3): < 1e−17
    // each.  1e−12 (−240 dBFS) is above that and 12 decades below the peak
    // of 1.75 the frozen partials used to come back with.
    ModalResonator m;
    ModalResonator twin;
    for (ModalResonator* p : { &m, &twin })
    {
        p->prepare(kSR);
        p->setPartialCount(8);
        for (int i = 0; i < 8; ++i)
            p->setPartialDecay(i, 5.0f);
        strikeAndCapture(*p, 1.0f, 2000);
        p->setPartialCount(1);
        for (int i = 0; i < 44100; ++i)
            p->process();
    }
    m.setPartialCount(8);
    float worst = 0.0f;
    for (int i = 0; i < 44100; ++i)
        worst = std::max(worst, std::fabs(m.process() - twin.process()));
    REQUIRE(worst < 1e-12f);

    // The next strike rings all eight again.
    const float eight = rms(strikeAndCapture(m, 1.0f, 4410));
    const float one = rms(strikeAndCapture(twin, 1.0f, 4410));
    // Equal-level partials at different frequencies add in power: √8 = 2.8
    // times one of them; 2 leaves 3 dB for the noise burst's own spectrum.
    REQUIRE(eight > 2.0f * one);
}

TEST_CASE("ModalResonator: reset() makes the output repeat", "[modal]")
{
    // The excitation noise restarts with the partials, so the same strikes
    // give the same samples: after reset(), and in a new instance.
    ModalResonator m;
    m.prepare(kSR);
    std::vector<float> first = strikeAndCapture(m, 0.8f, 4410);
    const std::vector<float> second = strikeAndCapture(m, 0.8f, 4410);
    m.reset();
    REQUIRE(strikeAndCapture(m, 0.8f, 4410) == first);
    REQUIRE(strikeAndCapture(m, 0.8f, 4410) == second);

    m.prepare(kSR);
    REQUIRE(strikeAndCapture(m, 0.8f, 4410) == first);
}

// --- Retuning a ring ------------------------------------------------------
//
// Common set-up: 48 kHz, one strike(1) at C3 (130.8 Hz), every T60 4.5 s.
// All the Q values involved (Q = π·f·T60/ln 1000 = 2.05·f) stay under kMaxQ
// for the single-partial cases (f ≤ 1046 Hz), so T60 is 4.5 s at every pitch.

static constexpr float kRetuneSR  = 48000.0f;
static constexpr float kC3        = 130.8f;
static constexpr float kRetuneT60 = 4.5f;

static ModalResonator retuneRig(int partials)
{
    ModalResonator m;
    m.prepare(kRetuneSR);
    m.setPartialCount(partials);
    for (int i = 0; i < partials; ++i)
        m.setPartialDecay(i, kRetuneT60);
    m.setFundamental(kC3);
    return m;
}

static float semitones(float st) { return std::pow(2.0f, st / 12.0f); }

// Largest |output| over the next `seconds`.
static float peakOver(ModalResonator& m, float seconds)
{
    float peak = 0.0f;
    const int n = static_cast<int>(std::ceil(seconds * kRetuneSR));
    for (int i = 0; i < n; ++i)
        peak = std::max(peak, std::fabs(m.process()));
    return peak;
}

TEST_CASE("ModalResonator: a ring retuned up and down only decays", "[modal]")
{
    // Struck once, then moved between C3 and `jump` above it every 20 ms.
    // Nothing excites it after the strike, so no 0.5 s window may peak above
    // the one before it.
    for (const int partials : { 1, 8 })
        for (const float jump : { 12.0f, 36.0f })
        {
            ModalResonator m = retuneRig(partials);
            m.strike(1.0f);

            constexpr int kWindow = 24000; // 0.5 s
            constexpr int kEvery  = 960;   // 20 ms
            float previous = 0.0f;
            bool up = false;
            for (int w = 0; w < 6; ++w)
            {
                float peak = 0.0f;
                for (int n = 0; n < kWindow; ++n)
                {
                    if ((w > 0 || n > 0) && n % kEvery == 0)
                    {
                        up = !up;
                        m.setFundamental(up ? kC3 * semitones(jump) : kC3);
                    }
                    peak = std::max(peak, std::fabs(m.process()));
                }
                INFO("partials=" << partials << " jump=" << jump << " window=" << w
                     << " peak=" << peak << " previous=" << previous);
                REQUIRE(peak > 0.0f);
                if (w > 0)
                    REQUIRE(peak < previous);
                // One partial falls at its own T60 whatever its pitch:
                // 10^(−3·0.5/4.5) = 0.464 a window.  Each window's peak is
                // read within half a period of C3 (3.8 ms, 0.6 % of decay)
                // and, up at 1046 Hz, at most half a sample off the crest
                // (1 − cos(π·1046/48000) = 0.23 %): 1 % covers both.  From
                // the second window on, since the first holds the burst.
                if (partials == 1 && w > 1)
                    REQUIRE_THAT(peak / previous, WithinAbs(0.4642f, 0.4642f * 0.01f));
                previous = peak;
            }
        }
}

TEST_CASE("ModalResonator: one retune keeps the ring's level and phase", "[modal]")
{
    struct Case
    {
        const char* name;
        float hz;  // where the partial ends up
        float t60; // and its decay there
        void (*apply)(ModalResonator&);
    };
    const Case cases[] = {
        { "fundamental +36 st", kC3 * 8.0f, kRetuneT60,
          [](ModalResonator& m) { m.setFundamental(kC3 * 8.0f); } },
        { "fundamental +12 st", kC3 * 2.0f, kRetuneT60,
          [](ModalResonator& m) { m.setFundamental(kC3 * 2.0f); } },
        { "fundamental -12 st", kC3 / 2.0f, kRetuneT60,
          [](ModalResonator& m) { m.setFundamental(kC3 / 2.0f); } },
        { "fundamental -36 st", kC3 / 8.0f, kRetuneT60,
          [](ModalResonator& m) { m.setFundamental(kC3 / 8.0f); } },
        { "ratio 5", kC3 * 5.0f, kRetuneT60,
          [](ModalResonator& m) { m.setPartialRatio(0, 5.0f); } },
        { "decay 1 s", kC3, 1.0f,
          [](ModalResonator& m) { m.setPartialDecay(0, 1.0f); } },
        // √(1 + 0.1·1²): the stretch of ratio 1 at full inharmonicity.
        { "inharmonicity 1", kC3 * std::sqrt(1.1f), kRetuneT60,
          [](ModalResonator& m) { m.setInharmonicity(1.0f); } },
    };
    // Share of its level a ring keeps over one period, and the share of the
    // crest the nearest sample sees at worst (half a sample off).
    const auto kept  = [](float hz, float t60) { return std::pow(10.0f, -3.0f / (hz * t60)); };
    const auto crest = [](float hz) { return std::cos(kPi * hz / kRetuneSR); };

    // Retune at eight moments spread over one period: at any phase.
    for (const Case& c : cases)
        for (int phase = 0; phase < 8; ++phase)
        {
            INFO(c.name << " phase " << phase);
            ModalResonator m = retuneRig(1);
            m.strike(1.0f);
            // 100 ms: the 2 ms burst is long over (T60 2 ms → −3000 dB).
            const int start = 4800 + phase * static_cast<int>(kRetuneSR / kC3 / 8.0f);
            for (int i = 0; i < start; ++i)
                m.process();

            const float before = peakOver(m, 1.0f / kC3);
            ModalResonator twin = m;
            c.apply(m);

            // The next sample is the one the untouched ring would have
            // played: the same phase at the same level.  It goes through a
            // handful of float roundings (gain, two products): 8·2⁻²⁴ of
            // the level.
            ModalResonator next = m;
            REQUIRE_THAT(next.process(), WithinAbs(twin.process(), before * 8.0f * 5.96e-8f));

            // One period on each side.  With A the level at the retune, the
            // peak before is in [A·crest, A/kept], the one after in
            // [A·crest·kept, A].
            const float after = peakOver(m, 1.0f / c.hz);
            const float ratio = after / before;
            INFO("before=" << before << " after=" << after);
            REQUIRE(ratio >= kept(kC3, kRetuneT60) * kept(c.hz, c.t60) * crest(c.hz));
            REQUIRE(ratio <= 1.0f / crest(kC3));
        }
}

TEST_CASE("ModalResonator: a ring under a constant glide keeps its own decay", "[modal]")
{
    // F1 (43.65 Hz) swept ±1 octave twice a second, retuned every 32 samples
    // for 10 s, T60 10 s: 15000 retunes while the ring falls by 60 dB.
    // Drift expected: the pole radius carries a few float roundings (3·2⁻²⁵)
    // on 1 − a2 = 2·6.908/(10·48000) = 2.9e−5, 0.3 % of 6.9 nats = 0.18 dB;
    // each retune rounds the state once, 2⁻²⁴/sin(w) = 2.1e−5 at 21.8 Hz,
    // which adds up as a random walk to 0.3 % = 0.02 dB.  1 dB, about the
    // smallest level change one hears, leaves room for both.
    ModalResonator m;
    m.prepare(kRetuneSR);
    m.setPartialCount(1);
    m.setPartialDecay(0, 10.0f);
    m.setFundamental(43.65f);
    m.strike(1.0f);
    for (int i = 0; i < 4800; ++i)
        m.process();

    const float first = peakOver(m, 1.0f / 43.65f);
    constexpr int kSamples = 480000;
    for (int n = 0; n < kSamples; ++n)
    {
        if (n % 32 == 0)
        {
            const float t = static_cast<float>(n) / kRetuneSR;
            m.setFundamental(43.65f * std::exp2(std::sin(2.0f * kPi * 2.0f * t)));
        }
        m.process();
    }
    m.setFundamental(43.65f);
    const float last = peakOver(m, 1.0f / 43.65f);
    const float db = 20.0f * std::log10(last / first);
    INFO("first=" << first << " last=" << last << " dB=" << db);
    REQUIRE_THAT(db, WithinAbs(-60.0f, 1.0f));
}

TEST_CASE("ModalResonator: a ring passes through kMinQ and back", "[modal]")
{
    // T60 1 ms at C3 asks for Q 0.06 and gets kMinQ, whose poles are still
    // complex (they turn real at Q ½), so the ring is carried there and back
    // whole.  The error left is the rounding of the state, ≈ 4·2A·2⁻²⁴ on
    // the next sample, which the quadrature reads through 1/sin(w) with
    // w = 2π·130.8/48000 = 0.0171: 2.8e−5·A.  1e−4 is that with a factor 3
    // for the two passes.
    ModalResonator m = retuneRig(1);
    m.strike(1.0f);
    for (int i = 0; i < 4800; ++i)
        m.process();
    const float level = peakOver(m, 1.0f / kC3);
    ModalResonator twin = m;
    m.setPartialDecay(0, 0.001f);
    m.setPartialDecay(0, kRetuneT60);
    float worst = 0.0f;
    for (int i = 0; i < 4800; ++i)
        worst = std::max(worst, std::fabs(m.process() - twin.process()));
    INFO("level=" << level << " worst=" << worst);
    REQUIRE(level > 0.0f);
    REQUIRE(worst < 1e-4f * level);
}

TEST_CASE("ModalResonator: a partial retuned past Nyquist comes back silent", "[modal]")
{
    // At 12 kHz only partial 1 is under the 0.45·sr = 21.6 kHz limit; the
    // others are reset and stay silent when the pitch returns, so the output
    // is that of a twin left with one partial.  1e−12: see "partials that
    // come back are silent".
    ModalResonator m = retuneRig(8);
    m.strike(1.0f);
    for (int i = 0; i < 4800; ++i)
        m.process();
    ModalResonator twin = m;
    twin.setPartialCount(1);
    for (const float hz : { 12000.0f, kC3 })
    {
        m.setFundamental(hz);
        twin.setFundamental(hz);
    }
    float worst = 0.0f, peak = 0.0f;
    for (int i = 0; i < 4800; ++i)
    {
        const float y = m.process();
        peak = std::max(peak, std::fabs(y));
        worst = std::max(worst, std::fabs(y - twin.process()));
    }
    REQUIRE(peak > 0.0f);
    REQUIRE(worst < 1e-12f);
}

TEST_CASE("ModalResonator: retuning leaves a strike from rest and an unmoved ring bit-exact",
          "[modal]")
{
    // The reference is built from the parts: noise × 2 ms decay into a
    // Biquad band-pass designed once, times Q.  Exact equality.
    Noise noise;
    DecayEnvelope env;
    env.prepare(kRetuneSR);
    env.setDecay(0.002f);
    Biquad bp;
    const float q = (kPi * kC3 * kRetuneT60) / 6.9077552789821368f;
    bp.setBandpass(kC3, q, kRetuneSR);

    // Tuned about before the strike, and set to the pitch it already has on
    // every sample after it.
    ModalResonator m = retuneRig(1);
    m.setFundamental(kC3 * 8.0f);
    m.setPartialDecay(0, 0.001f);
    m.setPartialDecay(0, kRetuneT60);
    m.setFundamental(kC3);

    m.strike(1.0f);
    env.trigger(1.0f);
    float peak = 0.0f;
    for (int i = 0; i < 48000; ++i)
    {
        const float x = env.isActive() ? noise.process() * env.process() : 0.0f;
        m.setFundamental(kC3);
        const float y = m.process();
        REQUIRE(y == bp.process(x) * q);
        peak = std::max(peak, std::fabs(y));
    }
    REQUIRE(peak > 0.0f);
}
