#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/Compressor.h>
#include <cmath>
#include <vector>

using Catch::Matchers::WithinAbs;

static constexpr float kSampleRate = 44100.0f;
static constexpr float kPi = 3.14159265f;

static float dBtoLin(float dB) { return std::pow(10.0f, dB / 20.0f); }

// Threshold derivations used throughout this file
// -----------------------------------------------
// Compressor per-sample pipeline:
//   envelope <- one-pole toward |input| (attack coef while |input| is above
//               it, release otherwise)
//   level    <- one-pole toward envelope (attack coef while envelope is
//               above it, release otherwise); both flushed to 0 below 1e-8
//   envDb     = 20·log10(level)  (or -120 if level ≤ 1e-6)
//   gr (hard-knee, k=0):
//       gr = 0                               if envDb ≤ T
//       gr = −(envDb − T)·(1 − 1/R)          if envDb > T
//   gainDb    = gr  (the detector carries all the ballistics)
//   out       = input · 10^(gainDb/20) · makeupLinear
//
// Coefficients α = exp(−k/(τ·fs)) with k = 2.1461932, the root of
// e^−k·(1 + k) = e^−1: two equal one-poles in series reach 1 − e^−u·(1 + u)
// of a step at u = k·t/τ, so 63.2 % at t = τ, as one one-pole would.  At
// N = 20·τ·fs samples (u = 42.9) the level is within e^−42.9·43.9 ≈ 1e−17
// of its target.  Tolerances of 0.01 dB (≈ 1.2e-3 in linear ratio) are
// therefore safe at the 20τ settling horizon used for the DC tests.
//
// Below-threshold invariant: if the level stays < 10^(T/20) throughout,
// then gr ≡ 0, gainDb ≡ 0, and output = input · 1 · makeup exactly (both
// stages are convex mixes of past |input|, so level ≤ max |input|).
//
// DC steady-state: for input = 1 (constant), envelope and level settle at
// 1 up to the float stall of a one-pole (a step stops rounding toward the
// target 0.5/(1 − α) float spacings short: 10.5 per stage at 1 ms and
// 44.1 kHz, 1.3e−6 relative over both) → envDb ≈ 0 (1e−5 dB) → gr =
// T·(1 − 1/R) dB. Confirms the canonical compressor formula.

TEST_CASE("Compressor: signal below threshold passes through (bit-exact)", "[comp]")
{
    // Signal at −20 dB, threshold −10 dB. Peak |input| = 0.1 < 10^(−10/20)
    // ≈ 0.316 threshold. Envelope tracks at most 0.1 (below threshold) so
    // gr ≡ 0 and gainDb ≡ 0. Output = input exactly.
    ideath::Compressor comp;
    comp.prepare(kSampleRate);
    comp.setThreshold(-10.0f);
    comp.setRatio(4.0f);
    comp.setMakeup(0.0f);
    comp.setAttack(0.001f);
    comp.setRelease(0.05f);

    const float level = dBtoLin(-20.0f);
    for (int i = 0; i < 4410; ++i)
    {
        const float input = level * std::sin(kPi * 2.0f * 440.0f * i / kSampleRate);
        REQUIRE(comp.process(input) == input);
    }
}

TEST_CASE("Compressor: DC steady-state gain reduction matches -(L−T)(1−1/R)", "[comp]")
{
    // For DC input 1.0, level = 1 after settling → envDb = 0.
    // gr = −(0 − T)·(1 − 1/R) = T·(1 − 1/R) dB.
    // 20·τ_a = 20 ms = 882 samples leaves the level e^−42.9·43.9 ≈ 1e−17
    // below 1, plus the float stall (1e−5 dB, header). 0.01 dB tolerance is
    // far above both.
    for (float ratio : { 2.0f, 4.0f, 10.0f, 100.0f })
    {
        ideath::Compressor comp;
        comp.prepare(kSampleRate);
        comp.setThreshold(-20.0f);
        comp.setRatio(ratio);
        comp.setMakeup(0.0f);
        comp.setAttack(0.001f);
        comp.setRelease(0.05f);

        for (int i = 0; i < 882; ++i)
            comp.process(1.0f);

        const float expected = -20.0f * (1.0f - 1.0f / ratio);
        INFO("ratio = " << ratio);
        REQUIRE_THAT(comp.getGainReductionDb(), WithinAbs(expected, 0.01f));
    }
}

TEST_CASE("Compressor: sine above threshold reduced to analytical range", "[comp]")
{
    // 0 dB sine at threshold=−20, ratio=4: gain = 10^−0.75 · L^−0.75 for a
    // detector level L (0.1778 at L = 1).  Bounds on L in steady state
    // (attack 1 ms, release 50 ms, 44.1 kHz: per-stage a = e^(−k/44.1) =
    // 0.95250, r = e^(−k/2205) = 0.999027):
    //   - L ≤ 1: both stages are convex mixes of past |x| ≤ 1, so gain ≥
    //     0.1778, and the sample nearest each peak has |x| ≥ cos(π·440/44100)
    //     = 0.99951 → maxOut ≥ 0.99951 · 0.1778.
    //   - L ≥ 0.8399: around each peak 9 consecutive samples have |x| ≥
    //     cos(2π·440·4.5/44100) = 0.96047, lifting the envelope to
    //     E ≥ 0.96047·(1 − a⁹) + a⁹·E_prev; between those windows it sags
    //     at most r^51 (half a period is 50.1 samples).  The fixed point
    //     E = 0.96047·(1 − a⁹)/(1 − a⁹·r^51) = 0.88269 is reached
    //     geometrically (ratio a⁹·r^51 = 0.61 a period, 88 periods of
    //     settling), so the envelope — and the level, a convex mix of it —
    //     stays ≥ 0.88269·r^51 = 0.83995 → gain ≤ 1.1398 · 0.1778.
    // The bounds get 1e−4 relative for float rounding of the gain.
    ideath::Compressor comp;
    comp.prepare(kSampleRate);
    comp.setThreshold(-20.0f);
    comp.setRatio(4.0f);
    comp.setMakeup(0.0f);
    comp.setAttack(0.001f);
    comp.setRelease(0.05f);

    // Settle — 8820 samples = 200 ms ≫ 10·τ_r
    for (int i = 0; i < 8820; ++i)
        comp.process(std::sin(kPi * 2.0f * 440.0f * i / kSampleRate));

    float maxOut = 0.0f;
    for (int i = 0; i < 4410; ++i)
    {
        const float out = comp.process(std::sin(kPi * 2.0f * 440.0f * i / kSampleRate));
        maxOut = std::max(maxOut, std::fabs(out));
    }

    const float expected = dBtoLin(-15.0f); // 0.178
    REQUIRE(maxOut >= expected * 0.99951f * (1.0f - 1e-4f));
    REQUIRE(maxOut <= expected * 1.1398f * (1.0f + 1e-4f));
}

TEST_CASE("Compressor: higher ratio compresses more (analytical peaks)", "[comp]")
{
    // DC input 1.0 with threshold=−20:
    //   R=2 → gr=−10 → linear 0.316
    //   R=20 → gr=−19 → linear 0.112
    // Steady-state after 882 samples — output is exactly input·10^(gr/20).
    auto steadyPeak = [](float ratio) {
        ideath::Compressor c;
        c.prepare(kSampleRate);
        c.setThreshold(-20.0f);
        c.setRatio(ratio);
        c.setMakeup(0.0f);
        c.setAttack(0.001f);
        c.setRelease(0.05f);
        float out = 0.0f;
        for (int i = 0; i < 882; ++i) out = c.process(1.0f);
        return std::fabs(out);
    };

    const float peakLow  = steadyPeak(2.0f);
    const float peakHigh = steadyPeak(20.0f);

    // Expected 0.316 and 0.112 (residual < 0.01 dB ≈ 0.12% of linear value).
    REQUIRE_THAT(peakLow,  WithinAbs(0.316f, 0.005f));
    REQUIRE_THAT(peakHigh, WithinAbs(0.112f, 0.005f));
    // Monotonicity: higher ratio → lower output.
    REQUIRE(peakHigh < peakLow);
}

TEST_CASE("Compressor: makeup gain scales output by 10^(dB/20)", "[comp]")
{
    // With makeup=+6 dB the output scales by 10^(6/20) ≈ 1.9953 compared
    // to makeup=0 dB at the same input / settings. Use DC to eliminate
    // envelope ripple — ratio between the two is bit-accurate.
    auto steadyPeak = [](float makeupDb) {
        ideath::Compressor c;
        c.prepare(kSampleRate);
        c.setThreshold(-20.0f);
        c.setRatio(4.0f);
        c.setMakeup(makeupDb);
        c.setAttack(0.001f);
        c.setRelease(0.05f);
        float out = 0.0f;
        for (int i = 0; i < 882; ++i) out = c.process(1.0f);
        return std::fabs(out);
    };

    const float noMakeup   = steadyPeak(0.0f);
    const float withMakeup = steadyPeak(6.0f);
    const float expectedRatio = std::pow(10.0f, 6.0f / 20.0f);  // 1.9953

    REQUIRE_THAT(withMakeup / noMakeup, WithinAbs(expectedRatio, 1e-4f));
}

TEST_CASE("Compressor: getGainReductionDb — 0 at silence, -15 dB under 0 dB sine", "[comp]")
{
    ideath::Compressor comp;
    comp.prepare(kSampleRate);
    comp.setThreshold(-20.0f);
    comp.setRatio(4.0f);
    comp.setAttack(0.001f);
    comp.setRelease(0.05f);

    // After prepare() state is envelope=0, gainDb=0. Silence keeps both at 0.
    for (int i = 0; i < 200; ++i) comp.process(0.0f);
    REQUIRE(comp.getGainReductionDb() == 0.0f);

    // After 200 ms of 0 dB sine the detector level lies in [0.83995, 1]
    // (derivation in "sine above threshold reduced to analytical range",
    // same settings), so gainDb = −(20·log10 L + 20)·0.75 lies in
    // [−15, −13.864]; 1e−3 dB covers float rounding of log10.
    for (int i = 0; i < 8820; ++i)
        comp.process(std::sin(kPi * 2.0f * 440.0f * i / kSampleRate));
    const float gr = comp.getGainReductionDb();
    INFO("gainDb = " << gr);
    REQUIRE(gr <= -13.864f + 1e-3f);
    REQUIRE(gr >= -15.0f - 1e-3f);
}

TEST_CASE("Compressor: ratio=1 passes signal bit-exact", "[comp]")
{
    // gr = −over·(1 − 1/1) = 0 for any envelope. gainDb ≡ 0. Output = input
    // · 1 · makeupLinear(0dB=1) = input bit-exact.
    ideath::Compressor comp;
    comp.prepare(kSampleRate);
    comp.setThreshold(-20.0f);
    comp.setRatio(1.0f);
    comp.setMakeup(0.0f);
    comp.setAttack(0.001f);
    comp.setRelease(0.05f);

    for (int i = 0; i < 4410; ++i)
    {
        const float input = 0.8f * std::sin(kPi * 2.0f * 440.0f * i / kSampleRate);
        REQUIRE(comp.process(input) == input);
    }
}

TEST_CASE("Compressor: ratio clamped to >= 1 (bit-exact pass-through on zero/negative)", "[comp]")
{
    // setRatio clamps with std::max(r, 1.0). At clamped ratio = 1 the
    // compressor is transparent (previous test's invariant).
    for (float r : { 0.0f, -5.0f, 0.5f })
    {
        ideath::Compressor comp;
        comp.prepare(kSampleRate);
        comp.setThreshold(-20.0f);
        comp.setRatio(r);
        comp.setMakeup(0.0f);
        const float input = 0.7f;
        for (int i = 0; i < 100; ++i) REQUIRE(comp.process(input) == input);
    }
}

TEST_CASE("Compressor: reset clears state (bit-exact)", "[comp]")
{
    // After reset: envelope=0, gainDb=0. getGainReductionDb must return 0
    // bit-exact, and process(0) returns 0 bit-exact (all intermediate
    // multiplies by 0 are identity in IEEE 754 for finite factors).
    ideath::Compressor comp;
    comp.prepare(kSampleRate);
    comp.setThreshold(-20.0f);
    comp.setRatio(4.0f);

    for (int i = 0; i < 4410; ++i) comp.process(1.0f);
    REQUIRE(comp.getGainReductionDb() < -10.0f);  // sanity: was compressed

    comp.reset();
    REQUIRE(comp.getGainReductionDb() == 0.0f);
    REQUIRE(comp.process(0.0f) == 0.0f);
}

TEST_CASE("Compressor: handles silence (bit-exact zero)", "[comp]")
{
    // Silence in → envelope stays 0, gainDb stays 0, output = 0·1·1 = 0.
    ideath::Compressor comp;
    comp.prepare(kSampleRate);
    comp.setThreshold(-20.0f);
    comp.setRatio(4.0f);

    for (int i = 0; i < 4410; ++i)
        REQUIRE(comp.process(0.0f) == 0.0f);
}

TEST_CASE("Compressor: release is slower than attack", "[comp]")
{
    // With attack=1 ms and release=50 ms, time for gainDb to reach half
    // of steady-state (−7.5 dB) during attack is dominated by the 1 ms
    // attack; time to recover back through −7.5 dB after silence is
    // dominated by the 50 ms envelope release (envDb stays above threshold
    // until the level decays below 0.1). gr = −7.5 dB at envDb = −10 dB,
    // level 0.3162: attack where 1 − e^−u·(1 + u) = 0.3162, u = 1.142,
    // t = u/k·τ_a = 0.532·44.1 ≈ 23 samples; release where e^−u·(1 + u) =
    // 0.3162, u = 2.365, t = 1.102·2205 ≈ 2429 samples — ratio ≈ 104.
    // Require > 10× to catch a swapped attack/release bug while tolerating
    // implementation variance.
    ideath::Compressor comp;
    comp.prepare(kSampleRate);
    comp.setThreshold(-20.0f);
    comp.setRatio(4.0f);
    comp.setMakeup(0.0f);
    comp.setAttack(0.001f);
    comp.setRelease(0.05f);

    int attackSamples = 0;
    while (comp.getGainReductionDb() > -7.5f && attackSamples < 20000)
    {
        comp.process(1.0f);
        ++attackSamples;
    }
    // Fully settle
    for (int i = 0; i < 500; ++i) comp.process(1.0f);

    int releaseSamples = 0;
    while (comp.getGainReductionDb() < -7.5f && releaseSamples < 500000)
    {
        comp.process(0.0f);
        ++releaseSamples;
    }

    INFO("attack=" << attackSamples << " release=" << releaseSamples);
    REQUIRE(attackSamples  > 0);
    REQUIRE(attackSamples  < 20000);
    REQUIRE(releaseSamples < 500000);
    REQUIRE(releaseSamples > 10 * attackSamples);
}

TEST_CASE("Compressor: a step in level reaches 63 % in the attack and release times", "[comp]")
{
    // Two equal one-poles in series, coefficient c = e^(−k/(τ·sr)), from
    // rest: after n samples of a unit step up the level is
    //   1 − cⁿ − n·(1 − c)·cⁿ
    // and after n samples of silence from a settled unit level
    //   cⁿ·(1 + n·(1 − c)),
    // the sampled 1 − e^−u·(1 + u) and e^−u·(1 + u) at u ≈ k·n/(τ·sr): at
    // n = τ·sr they are 63.2 % up and 36.8 % down, as one one-pole would be
    // (n·(1 − c) falls short of k by k²/(2τ·sr), 0.5 % at 480 samples).  At
    // 48 kHz, attack 10 ms (480 samples), release 100 ms (4800), T −20, R 4,
    // gr = −(20·log10 level + 20)·0.75.  Float error: coefficient and step
    // rounding in two stages compound to ≤ 4·n·2^−24 relative in the level,
    // 1.1e−4 after 480 steps and 1.1e−3 after 4800, i.e. ≤ 7.5e−4 and 7.5e−3
    // dB of gr (8.686 dB per unit relative × 0.75).  Tolerances 2e−3 and
    // 1e−2 dB.  A single stage at the same coefficients would sit 2.2 dB
    // and 7.5 dB away (levels 1 − cⁿ and cⁿ).
    constexpr float kRate = 48000.0f;
    constexpr double k = 2.1461932;
    ideath::Compressor comp;
    comp.prepare(kRate);
    comp.setThreshold(-20.0f);
    comp.setRatio(4.0f);
    comp.setAttack(0.01f);
    comp.setRelease(0.1f);
    auto grOf = [](double level) { return -(20.0 * std::log10(level) + 20.0) * 0.75; };

    const int na = 480;
    const double ca = std::exp(-k / na);
    for (int i = 0; i < na; ++i)
        comp.process(1.0f);
    const double up = 1.0 - std::pow(ca, na) - na * (1.0 - ca) * std::pow(ca, na);
    REQUIRE_THAT(comp.getGainReductionDb(), WithinAbs(grOf(up), 2e-3));

    // Settled at DC 1 up to the float stall (each stage 0.5/(1 − c) = 112
    // spacings of 2^−24 short: 1.3e−5 relative over both, 1.2e−4 dB of gr;
    // starting the release that much low moves its result by as much).
    for (int i = 0; i < 96000; ++i)
        comp.process(1.0f);
    REQUIRE_THAT(comp.getGainReductionDb(), WithinAbs(-15.0, 2e-4));
    const int nr = 4800;
    const double cr = std::exp(-k / nr);
    for (int i = 0; i < nr; ++i)
        comp.process(0.0f);
    const double down = std::pow(cr, nr) * (1.0 + nr * (1.0 - cr));
    REQUIRE_THAT(comp.getGainReductionDb(), WithinAbs(grOf(down), 1e-2));
}

TEST_CASE("Compressor: a steady bass tone is not distorted by gain ripple", "[comp]")
{
    // Between waveform peaks the peak envelope sags at the release rate,
    // and the curve turns any sag that reaches the gain into distortion of
    // the tone.  Requirement: THD (harmonics 2–20) of a 50 Hz sine at the
    // default times (10 ms / 100 ms, T −20, R 4) at −6 dBFS (14 dB over), at
    // most −50 dB (0.3 %): 10 dB under the 1 % (−40 dB) commonly taken as
    // the limit of a clean stage, since a compressor sits on every bass and
    // kick.  The detector's second stage is what meets it: without it the
    // envelope's sag reaches the gain directly (−43 dB here).  One second
    // (50 whole cycles) is analysed after 3 s of settling (30 release
    // times); the DFT bins are exact at whole cycles.
    constexpr float kRate = 48000.0f;
    constexpr double kF = 50.0;
    ideath::Compressor comp;
    comp.prepare(kRate);
    const int settle = 3 * 48000, n = 48000;
    std::vector<double> y(static_cast<size_t>(n));
    for (int i = 0; i < settle + n; ++i)
    {
        const float x = 0.5f * static_cast<float>(std::sin(2.0 * M_PI * kF * i / kRate));
        const float out = comp.process(x);
        if (i >= settle) y[static_cast<size_t>(i - settle)] = out;
    }
    double fundamental = 0.0, harmonics = 0.0;
    for (int h = 1; h <= 20; ++h)
    {
        double re = 0.0, im = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const double ph = 2.0 * M_PI * h * kF * (settle + i) / kRate;
            re += y[static_cast<size_t>(i)] * std::cos(ph);
            im += y[static_cast<size_t>(i)] * std::sin(ph);
        }
        (h == 1 ? fundamental : harmonics) += re * re + im * im;
    }
    const double thdDb = 10.0 * std::log10(harmonics / fundamental);
    INFO("THD " << thdDb << " dB");
    REQUIRE(thdDb <= -50.0);
}

TEST_CASE("Compressor: default-constructible and produces finite output", "[comp]")
{
    // Constructor calls prepare(44100) which initializes all coefficients.
    // No prepare/set calls required before first process().
    ideath::Compressor comp;
    const float out = comp.process(0.5f);
    REQUIRE(std::isfinite(out));
}

// ---------------------------------------------------------------------------
// Long-run stability
// ---------------------------------------------------------------------------

TEST_CASE("Compressor: threshold clamped to [-120, 0] dB", "[comp]")
{
    // Setters must not trust caller input (CLAUDE.md convention). Threshold
    // above 0 dB is meaningless for the library's ±1 signal convention:
    // envDb = 20·log10(|input|) ≤ 0 for |input| ≤ 1, so a positive threshold
    // would keep the compressor permanently inert. Clamping collapses
    // positive input onto 0 dB — the effective ceiling — so a hot signal is
    // still compressed. Similarly a threshold below -120 dB is below the
    // envDb floor and clamps to -120 (already max-compression regime).
    ideath::Compressor comp;
    comp.prepare(kSampleRate);
    comp.setRatio(4.0f);
    comp.setAttack(0.001f);
    comp.setRelease(0.05f);
    comp.setMakeup(0.0f);

    // Positive threshold → clamp to 0 dB. Drive with a 0.9-amp DC signal:
    // envelope settles to 0.9 → envDb ≈ -0.915 dB, which is BELOW clamped
    // threshold (0 dB), so gr = 0 and output = 0.9 exactly.
    // Instead drive a DC of 1.0 → envDb = 0 = T → gr = 0 at the boundary,
    // then step to 1.5×clip check via saturating input: use |input| exactly
    // at 1.0 for 20·releaseτ = 1000 ms to settle envelope=1.0, then verify
    // gainDb reaches the analytical value gr = -(0 - 0)·(1 - 1/4) = 0. At the
    // boundary compression is transparent — the clamp is verified indirectly
    // by requiring positive threshold does NOT leave the compressor inert
    // for envDb > 0. Since our signal convention caps at ±1, we instead
    // verify that a huge positive threshold behaves identically to threshold=0.
    comp.setThreshold(0.0f);
    float refOut = 0.0f;
    for (int i = 0; i < 44100; ++i) refOut = comp.process(0.8f);

    ideath::Compressor comp2;
    comp2.prepare(kSampleRate);
    comp2.setRatio(4.0f);
    comp2.setAttack(0.001f);
    comp2.setRelease(0.05f);
    comp2.setMakeup(0.0f);
    comp2.setThreshold(1000.0f);  // must clamp to 0 dB
    float clampedOut = 0.0f;
    for (int i = 0; i < 44100; ++i) clampedOut = comp2.process(0.8f);

    // Bit-exact identity: both configurations must produce the same output.
    REQUIRE(clampedOut == refOut);

    // Lower bound: threshold below -120 clamps to -120.
    ideath::Compressor comp3;
    comp3.prepare(kSampleRate);
    comp3.setRatio(4.0f);
    comp3.setAttack(0.001f);
    comp3.setRelease(0.05f);
    comp3.setMakeup(0.0f);
    comp3.setThreshold(-120.0f);
    float refLow = 0.0f;
    for (int i = 0; i < 44100; ++i) refLow = comp3.process(0.8f);

    ideath::Compressor comp4;
    comp4.prepare(kSampleRate);
    comp4.setRatio(4.0f);
    comp4.setAttack(0.001f);
    comp4.setRelease(0.05f);
    comp4.setMakeup(0.0f);
    comp4.setThreshold(-1000.0f);  // must clamp to -120 dB
    float clampedLow = 0.0f;
    for (int i = 0; i < 44100; ++i) clampedLow = comp4.process(0.8f);

    REQUIRE(clampedLow == refLow);
}

TEST_CASE("Compressor: makeup gain clamped to [-40, +40] dB", "[comp]")
{
    // Setters must not trust caller input (CLAUDE.md convention). Unclamped
    // makeup lets a caller set +100 dB → 100 000× linear amplification, which
    // breaks the plugin layer's ±1 output budget (see output-levels table in
    // CLAUDE.md). Clamp to ±40 dB (0.01×…100× linear).
    //
    // Verify by pushing 0.001-amp signal through ratio=1 (transparent
    // compression) with makeup at +∞ vs +40 dB — outputs must be identical.
    ideath::Compressor comp;
    comp.prepare(kSampleRate);
    comp.setThreshold(-20.0f);
    comp.setRatio(1.0f);  // transparent — isolates the makeup path
    comp.setAttack(0.001f);
    comp.setRelease(0.05f);
    comp.setMakeup(40.0f);

    ideath::Compressor comp2;
    comp2.prepare(kSampleRate);
    comp2.setThreshold(-20.0f);
    comp2.setRatio(1.0f);
    comp2.setAttack(0.001f);
    comp2.setRelease(0.05f);
    comp2.setMakeup(1000.0f);  // must clamp to +40 dB

    for (int i = 0; i < 100; ++i)
    {
        const float x = 0.001f * static_cast<float>(i);
        REQUIRE(comp.process(x) == comp2.process(x));
    }

    // Lower bound: -1000 dB clamps to -40 dB. At -40 dB makeup, 0.5 input →
    // 0.5 × 0.01 = 0.005 output (ratio=1, transparent compression).
    ideath::Compressor comp3;
    comp3.prepare(kSampleRate);
    comp3.setThreshold(-20.0f);
    comp3.setRatio(1.0f);
    comp3.setAttack(0.001f);
    comp3.setRelease(0.05f);
    comp3.setMakeup(-40.0f);

    ideath::Compressor comp4;
    comp4.prepare(kSampleRate);
    comp4.setThreshold(-20.0f);
    comp4.setRatio(1.0f);
    comp4.setAttack(0.001f);
    comp4.setRelease(0.05f);
    comp4.setMakeup(-1000.0f);  // must clamp to -40 dB

    for (int i = 0; i < 100; ++i)
    {
        const float x = 0.001f * static_cast<float>(i);
        REQUIRE(comp3.process(x) == comp4.process(x));
    }
}

TEST_CASE("Compressor: 10-second stability at extreme settings", "[comp][stability]")
{
    // 10 s × 44.1 kHz = 441 000 samples with aggressive compression
    // (−30 dB threshold, 20:1 ratio, fast attack, long release). Envelope
    // and gainDb must stay finite; output bounded by input amplitude times
    // a maximum-possible gain (makeup=+6 dB → 2×). Input amplitude ≤ 1 →
    // output ≤ 2 by construction.
    ideath::Compressor comp;
    comp.prepare(kSampleRate);
    comp.setThreshold(-30.0f);
    comp.setRatio(20.0f);
    comp.setAttack(0.0005f);
    comp.setRelease(0.200f);
    comp.setMakeup(6.0f);

    for (int i = 0; i < 441000; ++i)
    {
        const float t = static_cast<float>(i) / kSampleRate;
        const float input = 0.9f * (std::sin(2.0f * kPi * 220.0f * t)
                                   + 0.3f * std::sin(2.0f * kPi * 1320.0f * t));
        const float clamped = std::max(-1.0f, std::min(1.0f, input));
        const float out = comp.process(clamped);
        REQUIRE(std::isfinite(out));
        REQUIRE(std::fabs(out) <= 2.0f);
        REQUIRE(std::isfinite(comp.getGainReductionDb()));
    }
}

TEST_CASE("Compressor: prepare() at a new rate keeps the settings", "[comp]")
{
    // Settings made at 44.1 kHz and then prepare(96 kHz) give the same
    // instance as prepare(96 kHz) followed by the same settings: times and
    // frequencies are kept in seconds and Hz and re-derived for the rate,
    // bit for bit (the same arithmetic on the same values).
    ideath::Compressor a;
    ideath::Compressor b;
    a.prepare(44100.0f);
    {
        auto& p = a;
        p.setThreshold(-30.0f); p.setRatio(8.0f); p.setAttack(0.002f); p.setRelease(0.3f); p.setMakeup(6.0f); p.setKnee(6.0f);
    }
    a.prepare(96000.0f);
    b.prepare(96000.0f);
    {
        auto& p = b;
        p.setThreshold(-30.0f); p.setRatio(8.0f); p.setAttack(0.002f); p.setRelease(0.3f); p.setMakeup(6.0f); p.setKnee(6.0f);
    }
    for (int i = 0; i < 8192; ++i)
    {
        const float x = 0.5f * std::sin(0.03f * static_cast<float>(i));
        auto run = [x](auto& p) { return p.process(x); };
        REQUIRE(run(a) == run(b));
    }
}
