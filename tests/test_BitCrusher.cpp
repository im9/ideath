#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/BitCrusher.h>
#include <cmath>
#include <limits>
#include <set>

using Catch::Matchers::WithinAbs;

static constexpr float kSampleRate = 44100.0f;

// Threshold derivations used throughout this file
// -----------------------------------------------
// BitCrusher::process() applies two effects when the downsample phase wraps:
//   (1) Mid-tread quantization to 2^B levels, half = 2^(B−1):
//         out = clamp(round(x · half) / half, −1, (half − 1) / half)
//       The levels are { k / half : k = −half … half − 1 } — 2^B of them,
//       0 among them (silence stays silence), from −1 up to 1 − 1/half
//       (the two's-complement range). round() rounds half away from zero.
//       Within [−1, 1 − 1/half] the error is at most half a step, 2^−B;
//       an input below half a step in magnitude rounds to exactly 0.
//       half and 1/half are powers of two, so x·half and q/half are exact
//       in float and round() of a float is exact: every output is exactly
//       k/half and the tests below compare with ==, not a tolerance.
//       Above 25 bits the top level 1 − 2^−(B−1) is not a float (24-bit
//       significand) and rounds to 1, so at 26–32 bits ±1 pass unchanged.
//
//   (2) Zero-order hold downsampling:
//         inc   = rateHz / sampleRate
//         phase += inc each call; when phase ≥ 1 the quantiser fires and
//         phase -= floor(phase). With ratio 1/N, one in every N calls updates
//         and the remaining N−1 outputs repeat the held value.
//       float(0.1f) = 0.10000000149... so accumulated phase drift is
//       ≈1.5e-8/cycle — far below 1 sample over the 1000-sample horizon
//       used here. Expected hold count at 10× downsampling over 999
//       iterations (after one priming call) is 899 exactly (verified via
//       float32 simulation); ±3 tolerance covers compiler eval-order variance.
//
// The final clamp bounds every output to [−1, 1] whatever the input
// magnitude (±inf included).

namespace {

// half = 2^(B−1), exact in float for B ≤ 32.
float halfOf(int bits) { return std::ldexp(1.0f, bits - 1); }

} // namespace

TEST_CASE("BitCrusher: silence stays exactly 0 at every bit depth", "[bitcrusher]")
{
    // 0 is the level k = 0 of the mid-tread lattice: round(±0 · half) = ±0,
    // ±0 / half = ±0, and −0 == 0 in IEEE. The former mid-rise mapping put
    // 0 halfway between two levels and rounded it to +1/(2^B − 1).
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);

    for (int bits = 1; bits <= 32; ++bits)
    {
        bc.setBitDepth(bits);
        INFO("bits = " << bits);
        REQUIRE(bc.process(0.0f) == 0.0f);
        REQUIRE(bc.process(-0.0f) == 0.0f);
    }
}

TEST_CASE("BitCrusher: input below half a step rounds to 0", "[bitcrusher]")
{
    // Half a step is 1 / (2·half) = 2^−B. The largest float below it,
    // nextafter(2^−B, 0), times half is just below 0.5 (exact scaling by a
    // power of two; 2^−32 and its neighbour are normal floats), so round()
    // gives 0 on either sign.
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);

    for (int bits = 1; bits <= 32; ++bits)
    {
        bc.setBitDepth(bits);
        const float halfStep = std::ldexp(1.0f, -bits);
        const float below    = std::nextafter(halfStep, 0.0f);
        INFO("bits = " << bits);
        REQUIRE(bc.process( below) == 0.0f);
        REQUIRE(bc.process(-below) == 0.0f);
    }
}

TEST_CASE("BitCrusher: exactly half a step rounds away from zero", "[bitcrusher]")
{
    // x = ±2^−B gives x·half = ±0.5 exactly, and round() takes half away
    // from zero: ±1 → ±1/half. Both are levels for B ≥ 2 (1/half ≤ 1/2 ≤ the
    // ceiling (half − 1)/half). At 1 bit +0.5 → 1 is folded to the ceiling 0
    // and −0.5 → −1 (the 1-bit test below).
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);

    for (int bits = 2; bits <= 32; ++bits)
    {
        bc.setBitDepth(bits);
        const float halfStep = std::ldexp(1.0f, -bits);
        const float step     = std::ldexp(1.0f, 1 - bits);
        INFO("bits = " << bits);
        REQUIRE(bc.process( halfStep) ==  step);
        REQUIRE(bc.process(-halfStep) == -step);
    }
}

TEST_CASE("BitCrusher: decaying sound settles on exactly 0", "[bitcrusher]")
{
    // 440 Hz sine × exp(−t / 50 ms), 1 s, at 6 and 8 bits with an 8 kHz
    // sample hold. The envelope falls below half a step 2^−B at
    // t = 0.05 · B · ln 2 = 0.21 s (B = 6) / 0.28 s (B = 8); a held value
    // is at most one hold period (1/8000 s) older than the current sample.
    // The last 0.1 s (t ≥ 0.9 s, envelope ≤ e^−18 = 1.5e−8 ≪ 2^−8) must
    // therefore be exactly 0 — the old quantizer left +1/63 / +1/255 there.
    for (int bits : { 6, 8 })
    {
        ideath::BitCrusher bc;
        bc.prepare(kSampleRate);
        bc.setBitDepth(bits);
        bc.setDownsampleRate(8000.0f);

        const int n    = static_cast<int>(kSampleRate);
        const int tail = n - static_cast<int>(0.1f * kSampleRate);
        for (int i = 0; i < n; ++i)
        {
            const float t     = static_cast<float>(i) / kSampleRate;
            const float input = std::exp(-t / 0.05f)
                              * std::sin(2.0f * 3.14159265f * 440.0f * t);
            const float output = bc.process(input);
            if (i >= tail)
            {
                INFO("bits = " << bits << ", sample " << i);
                REQUIRE(output == 0.0f);
            }
        }
    }
}

TEST_CASE("BitCrusher: passthrough at 32-bit within half a step", "[bitcrusher]")
{
    // At B = 32 the step is 1/half = 2^−31; the error is at most half of it,
    // 2^−32 (and exactly 0 for |x| ≥ 2^−8, where float spacing is already
    // ≥ 2^−31). The top level rounds to 1 in float (header, (1)), so +1
    // passes unchanged too.
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);
    bc.setBitDepth(32);
    const float halfStep = std::ldexp(1.0f, -32);

    for (int i = 0; i <= 100; ++i)
    {
        const float input  = static_cast<float>(i) / 100.0f * 2.0f - 1.0f;
        const float output = bc.process(input);
        REQUIRE_THAT(output, WithinAbs(input, halfStep));
    }
}

TEST_CASE("BitCrusher: 1-bit output is exactly {−1, 0}", "[bitcrusher]")
{
    // B = 1 → half = 1: round(x) ∈ {−1, 0, +1} on [−1, 1], and the ceiling
    // (half − 1)/half = 0 folds +1 into 0. round(x) = −1 iff x ≤ −0.5
    // (half away from zero), so x ≤ −0.5 → −1, anything else → 0. This is
    // a 1-bit two's-complement sample: silence is 0, any signal reaching
    // −0.5 carries DC.
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);
    bc.setBitDepth(1);

    std::set<float> uniqueValues;
    for (int i = 0; i <= 1000; ++i)
    {
        const float input    = static_cast<float>(i) / 500.0f - 1.0f; // [−1, +1]; ends and −0.5 exact
        const float output   = bc.process(input);
        const float expected = input <= -0.5f ? -1.0f : 0.0f;
        INFO("input = " << input);
        REQUIRE(output == expected);
        uniqueValues.insert(output);
    }
    REQUIRE(uniqueValues.size() == 2);
}

TEST_CASE("BitCrusher: full-scale ramp gives exactly 2^bits levels on the k/half lattice", "[bitcrusher]")
{
    // Ramp x = j / 2^17, j = −2^17 … 2^17 (exact floats, spacing 2^−17).
    // For B ≤ 16 the step 1/half = 2^−(B−1) ≥ 2^−15 exceeds the spacing,
    // so round(x·half) takes every integer from round(−half) = −half to
    // round(half) = half, and the ceiling folds half into half − 1:
    // exactly 2·half = 2^B levels, each k/half with k ∈ [−half, half − 1]
    // (outputs are exact, header (1), so out·half must be an integer).
    constexpr int kRampHalf = 1 << 17;
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);

    for (int bits = 1; bits <= 16; ++bits)
    {
        bc.setBitDepth(bits);
        const float half = halfOf(bits);
        INFO("bits = " << bits);

        std::set<float> uniqueValues;
        for (int j = -kRampHalf; j <= kRampHalf; ++j)
        {
            const float input = static_cast<float>(j) / static_cast<float>(kRampHalf);
            uniqueValues.insert(bc.process(input));
        }
        REQUIRE(uniqueValues.size() == (static_cast<size_t>(1) << bits));
        REQUIRE(*uniqueValues.begin()  == -1.0f);
        REQUIRE(*uniqueValues.rbegin() == (half - 1.0f) / half);

        for (float v : uniqueValues)
        {
            const float k = v * half;
            INFO("observed level = " << v);
            REQUIRE(k == std::round(k));
            REQUIRE(k >= -half);
            REQUIRE(k <= half - 1.0f);
        }
    }
}

TEST_CASE("BitCrusher: output never leaves [-1, 1], over-range input included", "[bitcrusher]")
{
    // The final clamp is [−1, (half − 1)/half] ⊂ [−1, 1] at every depth; the
    // top bound is the lattice's highest level (exact up to 25 bits, header
    // (1)). Over-range inputs (±1.5, ±1e6, ±FLT_MAX whose x·half overflows
    // to inf, ±inf) must land on the end levels, not beyond.
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);
    const float inf  = std::numeric_limits<float>::infinity();
    const float fmax = std::numeric_limits<float>::max();
    const float inputs[] = { -inf, -fmax, -1e6f, -1.5f, -1.0f, -0.3f, 0.0f,
                              0.3f, 1.0f, 1.5f, 1e6f, fmax, inf };

    for (int bits = 1; bits <= 32; ++bits)
    {
        bc.setBitDepth(bits);
        const float half = halfOf(bits);
        const float top  = bits <= 25 ? (half - 1.0f) / half : 1.0f;
        for (float input : inputs)
        {
            const float output = bc.process(input);
            INFO("bits = " << bits << ", input = " << input);
            REQUIRE(output >= -1.0f);
            REQUIRE(output <= top);
            if (input <= -1.0f) REQUIRE(output == -1.0f);
            if (input >= 1.0f)  REQUIRE(output == top);
        }
    }
}

TEST_CASE("BitCrusher: output stays in [-1, 1] and finite", "[bitcrusher]")
{
    // [−1, 1] is a hard invariant of the clamp. 44 100 samples of 440 Hz
    // sine at B=4 + 8 kHz downsample covers every phase region of the
    // staircase / quantiser interaction.
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);
    bc.setBitDepth(4);
    bc.setDownsampleRate(8000.0f);

    for (int i = 0; i < 44100; ++i)
    {
        const float input  = std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / kSampleRate);
        const float output = bc.process(input);
        REQUIRE(std::isfinite(output));
        REQUIRE(output >= -1.0f);
        REQUIRE(output <=  1.0f);
    }
}

TEST_CASE("BitCrusher: 10× downsample holds exactly 9 of every 10 calls", "[bitcrusher]")
{
    // inc = 4410/44100 = 0.1. Float32 sim (verified): for 999 loop iterations
    // after one priming call, hold count = 899 (100 updates, 899 repeats).
    //   initial block i=1..9 → 8 holds + 1 update (phase seeds at 0.1)
    //   99 full cycles i=10..999 → 99·9 = 891 holds + 99 updates
    //   total → 8 + 891 = 899 holds
    // Float drift ≈1.5e-8/cycle → negligible at horizon=100 cycles. Allow
    // ±3 for compiler eval-order variance.
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);
    bc.setBitDepth(32);
    bc.setDownsampleRate(4410.0f);

    int holdCount = 0;
    float prev = bc.process(0.0f);
    for (int i = 1; i < 1000; ++i)
    {
        const float input  = static_cast<float>(i) / 1000.0f;
        const float output = bc.process(input);
        if (output == prev) ++holdCount;
        prev = output;
    }
    REQUIRE(holdCount >= 896);
    REQUIRE(holdCount <= 902);
}

TEST_CASE("BitCrusher: no downsampling when rate == sampleRate", "[bitcrusher]")
{
    // inc = 1.0 exactly → phase ≥ 1 every call → every sample updates. At
    // B=32 each of a 100-step ramp (Δ = 0.01 ≫ step 2^−31) produces a
    // distinct output, giving exactly 99 transitions over 99 loop iterations.
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);
    bc.setBitDepth(32);
    bc.setDownsampleRate(kSampleRate);

    int changeCount = 0;
    float prev = bc.process(0.0f);
    for (int i = 1; i < 100; ++i)
    {
        const float input  = static_cast<float>(i) / 100.0f;
        const float output = bc.process(input);
        if (output != prev) ++changeCount;
        prev = output;
    }
    REQUIRE(changeCount == 99);
}

TEST_CASE("BitCrusher: downsample rate is kept in Hz across prepare()", "[bitcrusher]")
{
    // setDownsampleRate(4410) at 44.1 kHz, then prepare(88 200): the rate is
    // a frequency, so the increment becomes 4410 / 88 200 = 0.05 — one
    // update every 20 calls, 100 over 2000 calls. Float accumulation of
    // 0.05f can land a wrap one call late (each add rounds by ≤ 2^−25,
    // 20 adds ≤ 6e−7 ≪ 0.05), which can push the last update past the
    // window: 99 or 100. Keeping the old increment 0.1 would give 200.
    // Ramp inputs i/2000 are 5e−4 apart ≫ the 32-bit step 2^−31, so every
    // update changes the output.
    ideath::BitCrusher bc;
    bc.prepare(44100.0f);
    bc.setBitDepth(32);
    bc.setDownsampleRate(4410.0f);
    bc.prepare(88200.0f);

    int updates = 0;
    float prev = bc.process(0.0f);
    for (int i = 1; i <= 2000; ++i)
    {
        const float output = bc.process(static_cast<float>(i) / 2000.0f);
        if (output != prev) ++updates;
        prev = output;
    }
    REQUIRE(updates >= 99);
    REQUIRE(updates <= 100);
}

TEST_CASE("BitCrusher: no downsampling stays off after prepare() at a higher rate", "[bitcrusher]")
{
    // Never set, the downsample rate means "off" at any sample rate: after
    // prepare(96 000) the increment is 1 and every call updates — 99 changes
    // over a 100-step ramp (Δ = 0.01 ≫ step 2^−31), as in the test above at
    // 44.1 kHz. Storing the default as 44 100 Hz would hold every other call.
    ideath::BitCrusher bc;
    bc.prepare(96000.0f);
    bc.setBitDepth(32);

    int changeCount = 0;
    float prev = bc.process(0.0f);
    for (int i = 1; i < 100; ++i)
    {
        const float output = bc.process(static_cast<float>(i) / 100.0f);
        if (output != prev) ++changeCount;
        prev = output;
    }
    REQUIRE(changeCount == 99);
}

TEST_CASE("BitCrusher: isEngaged below 32 bits or below the sample rate", "[bitcrusher]")
{
    // Engaged ⇔ bits < 32 or rate < sample rate (header). The rate is kept
    // in Hz, so 44 100 Hz is "off" at 44.1 kHz and a 44.1 kHz hold after
    // prepare(88 200).
    ideath::BitCrusher bc;
    bc.prepare(44100.0f);
    REQUIRE_FALSE(bc.isEngaged());              // defaults: 32 bits, no downsampling

    bc.setBitDepth(31);
    REQUIRE(bc.isEngaged());
    bc.setBitDepth(64);                          // clamps to 32
    REQUIRE_FALSE(bc.isEngaged());

    bc.setDownsampleRate(44099.0f);
    REQUIRE(bc.isEngaged());
    bc.setDownsampleRate(44100.0f);
    REQUIRE_FALSE(bc.isEngaged());
    bc.prepare(88200.0f);
    REQUIRE(bc.isEngaged());
}

TEST_CASE("BitCrusher: reset clears phase and hold (bit-exact)", "[bitcrusher]")
{
    // After processing, holdSample_ caches the last quantised value.
    // reset() sets holdSample_ = 0 and phase = 0. The subsequent
    // process(0.0f) advances phase 0 → inc (=0.1), no update, so returns
    // holdSample_ = 0 exactly.
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);
    bc.setBitDepth(8);
    bc.setDownsampleRate(4410.0f);

    for (int i = 0; i < 100; ++i)
        bc.process(0.5f);

    bc.reset();
    REQUIRE(bc.process(0.0f) == 0.0f);
}

TEST_CASE("BitCrusher: bit depth clamping to [1, 32]", "[bitcrusher]")
{
    // setBitDepth(0) clamps to 1 (levels {−1, 0}): 0.5 → round(0.5) = 1,
    // folded by the ceiling 0 → 0 exactly; −0.5 → −1. (At 2 bits 0.5 would
    // be a level and pass unchanged, so this tells 1 from 2.)
    // setBitDepth(64) clamps to 32: x = 2^−32 is exactly half a step there,
    // x·2^31 = 0.5 rounds to 1 → 2^−31. At 31 bits it would round to 0
    // (x·2^30 = 0.25), and an unclamped depth above 32 would pass it
    // unchanged (x·half an integer), so only 32 gives 2^−31.
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);

    bc.setBitDepth(0);
    REQUIRE(bc.process(0.5f) == 0.0f);
    REQUIRE(bc.process(-0.5f) == -1.0f);

    bc.setBitDepth(64);
    REQUIRE(bc.process(std::ldexp(1.0f, -32)) == std::ldexp(1.0f, -31));
}

// ---------------------------------------------------------------------------
// Long-run stability
// ---------------------------------------------------------------------------

TEST_CASE("BitCrusher: 10-second stability at aggressive settings", "[bitcrusher][stability]")
{
    // 10 s × 44.1 kHz = 441 000 samples. Phase is a bounded quantity —
    // wraps via subtraction of floor — so no accumulating drift can
    // unbounded the output. Output stays on the B=2 lattice
    // {−1, −0.5, 0, 0.5} (half = 2) for all input.
    ideath::BitCrusher bc;
    bc.prepare(kSampleRate);
    bc.setBitDepth(2);
    bc.setDownsampleRate(2205.0f); // 20× downsample

    for (int i = 0; i < 441000; ++i)
    {
        const float t = static_cast<float>(i) / kSampleRate;
        const float input = 0.7f * (std::sin(2.0f * 3.14159265f * 220.0f * t)
                                   + 0.3f * std::sin(2.0f * 3.14159265f * 1100.0f * t));
        const float output = bc.process(input);
        REQUIRE(std::isfinite(output));
        REQUIRE((output == -1.0f || output == -0.5f || output == 0.0f || output == 0.5f));
    }
}

TEST_CASE("BitCrusher: a NaN caught by the sample-and-hold is not held", "[bitcrusher]")
{
    // 1 kHz at 48 kHz holds each sample for 48 samples.  NaN on samples
    // 40–59 spans the capture at sample 47 or 48.  Held as captured, the
    // NaN would repeat until the next capture (36 NaN outputs after the
    // input is valid again); it is held as 0, so every output from the
    // first valid input on is finite.
    ideath::BitCrusher b;
    b.prepare(48000.0f);
    b.setBitDepth(8);
    b.setDownsampleRate(1000.0f);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (int i = 0; i < 200; ++i)
    {
        const bool bad = i >= 40 && i < 60;
        const float y = b.process(bad ? nan : 0.5f);
        if (!bad)
        {
            INFO("sample " << i);
            REQUIRE(std::isfinite(y));
        }
    }
}
