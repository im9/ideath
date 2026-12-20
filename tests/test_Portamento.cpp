#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/Portamento.h>
#include <algorithm>
#include <cmath>
#include <limits>

using Catch::Matchers::WithinAbs;

static constexpr float kSampleRate = 44100.0f;

// Threshold derivations used throughout this file
// -----------------------------------------------
// Portamento is a one-pole IIR: current += coef · (target − current).
// setTime(t) sets coef = 1 − exp(−5 / (t · sampleRate)), so after N samples
//     distance_N = target − current_N = distance_0 · (1 − coef)^N
//                 = distance_0 · exp(−5 · N / samples)
// where samples = t · sampleRate. Consequently:
//   * At N = samples (one "glide time"): distance/distance_0 = exp(−5) ≈ 0.0067
//     — i.e. 99.33% of the way to target.
//   * At N = samples (first glide time), current reaches target (within the
//     snap-to-target guard below) when distance < 1e−5.
//
// The value glides in double (relative spacing 2^−52, so coef · distance
// stays far above half a spacing at every audio value), and the output is
// its float.  Snap guards (process()):
//     if (|target − current| < 1e-5) current = target;
//     if (float(current) == target) current = target;
// The first fires near 0 (no denormals); the second once the output already
// rounds to the target, a jump of under half a float spacing.  Every glide
// therefore ends exactly on its target and moves smoothly until then.
//
// These derivations determine the tolerance used in each assertion below.

TEST_CASE("Portamento: instant glide when time is 0", "[portamento]")
{
    ideath::Portamento port;
    port.prepare(kSampleRate);
    port.setTime(0.0f);       // coef_ = 1.0 (instant path)
    port.setValue(0.0f);
    port.setTarget(1.0f);

    // coef=1 ⇒ update is current += 1·(1−0) = 1.0 exactly.
    float out = port.process();
    REQUIRE_THAT(out, WithinAbs(1.0f, 1e-6f));
}

TEST_CASE("Portamento: reaches target eventually", "[portamento]")
{
    ideath::Portamento port;
    port.prepare(kSampleRate);
    port.setTime(0.1f); // 100 ms = 4410 samples per glide time
    port.setValue(0.0f);
    port.setTarget(1.0f);

    // 500 ms = 5× glide time. Analytical distance = exp(−25) ≈ 1.4e−11;
    // in float the step stops moving the value ≈ 2.6e−5 short of 1.0
    // (ULP 1.19e−7 near 1) — well within 22050 samples — and snaps to it.
    for (int i = 0; i < 22050; ++i)
        port.process();

    REQUIRE(port.getValue() == 1.0f);
}

TEST_CASE("Portamento: glide is gradual", "[portamento]")
{
    ideath::Portamento port;
    port.prepare(kSampleRate);
    port.setTime(0.1f);       // samples = 4410
    port.setValue(0.0f);
    port.setTarget(1.0f);

    // After N=100 samples: distance = exp(−5·100/4410) = exp(−0.1134)
    //                              ≈ 0.8928.
    // ⇒ current ≈ 1 − 0.8928 = 0.1072.
    // Tolerance 1e−3 captures float accumulation error over 100 IIR steps
    // (each step introduces ~1 ULP rounding on a value near 0.1, summing
    // to ~5e−6 worst case — 200× under the tolerance).
    for (int i = 0; i < 100; ++i)
        port.process();

    REQUIRE_THAT(port.getValue(), WithinAbs(0.1072f, 1e-3f));
}

TEST_CASE("Portamento: glides downward too", "[portamento]")
{
    ideath::Portamento port;
    port.prepare(kSampleRate);
    port.setTime(0.05f);      // samples = 2205
    port.setValue(1.0f);
    port.setTarget(0.0f);

    // After N=100 samples: distance_0 = −1, distance = (−1)·exp(−5·100/2205)
    // = −1 · exp(−0.2268) ≈ −0.7980. current = target − distance = 0.798.
    for (int i = 0; i < 100; ++i)
        port.process();

    REQUIRE_THAT(port.getValue(), WithinAbs(0.7980f, 1e-3f));

    // After 22050 more samples (= 10× glide time). Because the target is 0,
    // the 1e−5 snap guard *does* fire (ULP near 0 is << 1e-5), giving
    // current = 0.0 bit-exact.
    for (int i = 0; i < 22050; ++i)
        port.process();

    REQUIRE_THAT(port.getValue(), WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("Portamento: setValue jumps immediately", "[portamento]")
{
    ideath::Portamento port;
    port.prepare(kSampleRate);
    port.setTime(1.0f);
    // setValue assigns current_ = target_ = value literal → bit-exact.
    port.setValue(0.5f);

    REQUIRE_THAT(port.getValue(), WithinAbs(0.5f, 1e-6f));
    REQUIRE_THAT(port.getTarget(), WithinAbs(0.5f, 1e-6f));
}

TEST_CASE("Portamento: changing target mid-glide", "[portamento]")
{
    ideath::Portamento port;
    port.prepare(kSampleRate);
    port.setTime(0.1f);       // samples = 4410
    port.setValue(0.0f);
    port.setTarget(1.0f);

    // After 1000 samples: distance = exp(−5·1000/4410) = exp(−1.134)
    //                               ≈ 0.3219 ⇒ current ≈ 0.6781.
    for (int i = 0; i < 1000; ++i)
        port.process();

    float midValue = port.getValue();
    REQUIRE_THAT(midValue, WithinAbs(0.6781f, 1e-3f));

    // Change target to −1. New distance_0 = −1 − 0.6781 = −1.6781.
    // After 44100 samples (= 10× glide time) distance shrinks by factor
    // exp(−50) ≈ 2e−22 analytically; the float step stalls ≈ 2.6e−5 short
    // of −1 and snaps to it (see the file header).
    port.setTarget(-1.0f);

    for (int i = 0; i < 44100; ++i)
        port.process();

    REQUIRE(port.getValue() == -1.0f);
}

TEST_CASE("Portamento: reset clears state", "[portamento]")
{
    ideath::Portamento port;
    port.prepare(kSampleRate);
    port.setTime(0.1f);
    port.setValue(0.8f);
    port.setTarget(0.8f);

    // reset() assigns current_ = target_ = coef_ = 0/0/1 literals.
    port.reset();

    REQUIRE_THAT(port.getValue(), WithinAbs(0.0f, 1e-6f));
    REQUIRE_THAT(port.getTarget(), WithinAbs(0.0f, 1e-6f));
}

// ---------------------------------------------------------------------------
// Long-run stability and extreme parameter coverage
// ---------------------------------------------------------------------------

TEST_CASE("Portamento: monotonic convergence from both sides", "[portamento]")
{
    // The IIR is strictly convergent: sign(distance_{n+1}) == sign(distance_n)
    // and |distance_{n+1}| ≤ |distance_n| (the float output may repeat while
    // the double value moves less than a float spacing). Verify this holds
    // for 10 s of process across a broad amplitude range.
    for (float target : { -5.0f, -1.0f, 0.5f, 3.0f, 100.0f })
    {
        ideath::Portamento port;
        port.prepare(kSampleRate);
        port.setTime(0.25f);
        port.setValue(0.0f);
        port.setTarget(target);

        float prevDist = std::fabs(target);
        for (int i = 0; i < 441000; ++i)
        {
            port.process();
            float dist = std::fabs(target - port.getValue());
            REQUIRE(std::isfinite(port.getValue()));
            REQUIRE(dist <= prevDist + 1e-6f);   // never overshoots
            prevDist = dist;
        }
        // 10 s = 40 glide times: either snap guard has fired, so the value
        // is the target exactly at every magnitude.
        REQUIRE(port.getValue() == target);
    }
}

TEST_CASE("Portamento: extreme parameter combinations stay bounded", "[portamento]")
{
    // Negative glide time → setTime early-returns with coef_=1 (instant),
    // same as time=0.
    {
        ideath::Portamento port;
        port.prepare(kSampleRate);
        port.setTime(-0.5f);
        port.setValue(0.0f);
        port.setTarget(2.0f);
        REQUIRE_THAT(port.process(), WithinAbs(2.0f, 1e-6f));
    }

    // Very long glide (1000 s). coef = 1 − exp(−5/(1000·44100)) ≈ 1.13e−7.
    // Per-sample step is tiny but still moves current in the right
    // direction without NaN/inf.
    {
        ideath::Portamento port;
        port.prepare(kSampleRate);
        port.setTime(1000.0f);
        port.setValue(0.0f);
        port.setTarget(1.0f);

        for (int i = 0; i < 44100; ++i)
        {
            float v = port.process();
            REQUIRE(std::isfinite(v));
            REQUIRE(v >= 0.0f);
            REQUIRE(v <= 1.0f);
        }
    }

    // Large target magnitude. Per-sample step = coef · distance is
    // proportional to distance, so it scales linearly with target. No
    // absolute bound exists, just verify finiteness and monotonicity.
    {
        ideath::Portamento port;
        port.prepare(kSampleRate);
        port.setTime(0.01f);
        port.setValue(0.0f);
        port.setTarget(1e6f);

        float prev = 0.0f;
        for (int i = 0; i < 10000; ++i)
        {
            float v = port.process();
            REQUIRE(std::isfinite(v));
            REQUIRE(v >= prev - 1e-3f);        // non-decreasing
            REQUIRE(v <= 1e6f + 1.0f);         // never overshoots target
            prev = v;
        }
    }

    // Rapid target flips: setTarget changes on every sample. No allocation,
    // no divergence, output stays inside [−1, 1] envelope.
    {
        ideath::Portamento port;
        port.prepare(kSampleRate);
        port.setTime(0.01f);
        port.setValue(0.0f);

        for (int i = 0; i < 44100; ++i)
        {
            port.setTarget((i & 1) ? 1.0f : -1.0f);
            float v = port.process();
            REQUIRE(std::isfinite(v));
            REQUIRE(v >= -1.0f - 1e-5f);
            REQUIRE(v <= 1.0f + 1e-5f);
        }
    }
}

TEST_CASE("Portamento: targets at the ends of the float range stay finite", "[portamento]")
{
    // +3e38 then −3e38: their difference (6e38) is beyond FLT_MAX (3.4e38)
    // but a finite double, so every step lands between current and target.
    // After that a 10 ms glide to 440 has 1 s = 100 glide times (each
    // exp(−5) of the distance left, from 3e38: below half a float spacing
    // at 440 after ≈ 20) and snaps to the target exactly.
    ideath::Portamento p;
    p.prepare(kSampleRate);
    p.setTime(0.0f);
    p.setTarget(3e38f);
    REQUIRE(std::isfinite(p.process()));
    p.setTarget(-3e38f);
    for (int i = 0; i < 4; ++i)
        REQUIRE(std::isfinite(p.process()));
    p.setTime(0.01f);
    p.setTarget(440.0f);
    float v = 0.0f;
    for (int i = 0; i < static_cast<int>(kSampleRate); ++i)
        v = p.process();
    REQUIRE(v == 440.0f);
}

TEST_CASE("Portamento: long and small glides move every sample until the end", "[portamento]")
{
    // A glide is distance_0 · exp(−5n / samples) from its target.  In double
    // the step coef · distance never rounds away, so (1) the value at half
    // the glide time is target − distance_0 · exp(−2.5), within the float
    // output's rounding (half a spacing: 3.1e−5 at 440–880) plus the double
    // recursion's rounding (2^−53 relative per step × 1.44 M steps =
    // 1.6e−10 of distance_0; 1e−9 allowed), and (2) no
    // sample moves by more than the first step, coef · |distance_0|, plus
    // one float spacing of output rounding (6.1e−5 below 1024).  A float
    // glide fails both: it stalls short of the target and then jumps (a
    // 60 s 440 → 880 glide 35 cents at 0.62 of its time), or never moves.
    struct Case { float from, to, seconds; };
    for (const Case c : { Case{ 440.0f, 880.0f, 60.0f }, Case{ 440.0f, 445.0f, 30.0f },
                          Case{ 440.0f, 440.25f, 2.0f } })
    {
        INFO(c.from << " -> " << c.to << " over " << c.seconds << " s");
        constexpr float kRate = 48000.0f;
        ideath::Portamento p;
        p.prepare(kRate);
        p.setValue(c.from);
        p.setTime(c.seconds);
        p.setTarget(c.to);
        const double d0 = static_cast<double>(c.to) - c.from;
        const double coef = -std::expm1(-5.0 / (static_cast<double>(c.seconds) * kRate));
        const long half = static_cast<long>(c.seconds * kRate / 2.0f);
        float prev = c.from, v = c.from;
        double maxStep = 0.0;
        for (long n = 0; n < half; ++n)
        {
            v = p.process();
            maxStep = std::max(maxStep, std::fabs(static_cast<double>(v) - prev));
            prev = v;
        }
        const double expected = c.to - d0 * std::exp(-5.0 * half / (c.seconds * kRate));
        REQUIRE(std::fabs(v - expected) <= 3.1e-5 + 1e-9 * std::fabs(d0));
        REQUIRE(maxStep <= coef * std::fabs(d0) + 6.1e-5);
    }
}

TEST_CASE("Portamento: an infinite glide time holds the value", "[portamento]")
{
    // coef = 1 − exp(−5 / inf) = 0: the value stays where it is.
    ideath::Portamento p;
    p.prepare(kSampleRate);
    p.setValue(440.0f);
    p.setTime(std::numeric_limits<float>::infinity());
    p.setTarget(880.0f);
    for (int i = 0; i < 44100; ++i)
        REQUIRE(p.process() == 440.0f);
}
