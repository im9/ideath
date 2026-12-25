#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/FeedbackBuffer.h>
#include <cmath>
#include <cstdint>
#include <vector>

using Catch::Matchers::WithinAbs;

static constexpr float kSampleRate = 44100.0f;

// Threshold derivations used throughout this file
// -----------------------------------------------
// FeedbackBuffer is a looper (not a delay): it uses a double-precision
// readPos_ and int write index, with linear interpolation across the
// loopLength_ via readSample/readInterpolated. Because readPos_ is
// double, its precision is unaffected by buffer-size magnitude, so
// integer read positions produce bit-exact output from the stored buffer.
//
// Stopped mode: early return of `input` → output = input bit-exact.
//
// Playing at integer positions: readInterpolated wraps readPos_ into
// [0, loopLength) and, with frac = 0, returns s0 = readSample(i0)
// bit-exact. For short loops (≤ 2·crossfadeSamples_) readSample returns
// buffer_[i0] with no crossfade blending. Output = input·(1−mix) +
// stored·mix → for mix=1 and input=0, output = stored bit-exact.
//
// Overdub write: buf[wp] = input + existing·feedback + 1e-25f. The
// anti-denormal 1e-25f is far below float ULP at any typical loop
// amplitude (ULP of 0.5 ≈ 3e-8 ≫ 1e-25), so short-loop overdubs test
// bit-exact.
//
// Linear interp at fractional readPos: r = s0 + frac·(s1 − s0) has
// float error ≤ 2·ULP at the magnitudes used here. For the test
// values (a=0.1, b=0.2, frac=0.5), observed error is 6e-9; for
// (0.3, 0.4, 0.5) it is 2.4e-8. Tolerance 1e-7 gives 4× safety margin
// on the worst case and is 100× tighter than the old 1e-5 bound.
//
// Speed clamping: setSpeed clamps to [-4, 4] exactly (float
// representable). 1.0f and its clamped multiples are bit-exact.

TEST_CASE("FeedbackBuffer: stopped mode passes input through (bit-exact)", "[feedbackbuffer]")
{
    // Stopped mode early-returns input, so output == input exactly.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);

    REQUIRE(fb.process(0.5f) == 0.5f);
    REQUIRE(fb.process(-0.3f) == -0.3f);
}

TEST_CASE("FeedbackBuffer: record then play back (bit-exact at integer positions)", "[feedbackbuffer]")
{
    // Short loop (4 samples) ≤ 2·crossfadeSamples → no crossfade active.
    // Integer readPos at 0, 1, 2, 3 → readInterpolated returns buffer[i]
    // bit-exact; mix=1 → output = stored sample bit-exact.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(1.0f);

    fb.record();
    fb.process(0.1f);
    fb.process(0.2f);
    fb.process(0.3f);
    fb.process(0.4f);
    fb.stop();

    REQUIRE(fb.getLoopLength() == 4);

    fb.play();
    REQUIRE(fb.process(0.0f) == 0.1f);
    REQUIRE(fb.process(0.0f) == 0.2f);
    REQUIRE(fb.process(0.0f) == 0.3f);
    REQUIRE(fb.process(0.0f) == 0.4f);
    REQUIRE(fb.process(0.0f) == 0.1f);  // wraps
}

TEST_CASE("FeedbackBuffer: overdub layers new content (bit-exact)", "[feedbackbuffer]")
{
    // fb = 1 → buf[wp] = input + existing·1 + 1e-25f ≈ input + existing.
    // Starting buf = {0.5, 0.5}, input = 0.1 across 2 calls: writes land
    // at pos 0, then pos 1 (speed=1). Result: buf = {0.6, 0.6} bit-exact
    // (1e-25 is below ULP of 0.6).
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setFeedback(1.0f);
    fb.setMix(1.0f);

    fb.record();
    fb.process(0.5f);
    fb.process(0.5f);
    fb.stop();

    fb.overdub();
    fb.process(0.1f);
    fb.process(0.1f);
    fb.stop();

    fb.play();
    REQUIRE(fb.process(0.0f) == 0.6f);
    REQUIRE(fb.process(0.0f) == 0.6f);
}

TEST_CASE("FeedbackBuffer: overdub with feedback=0 replaces content (bit-exact)", "[feedbackbuffer]")
{
    // fb = 0 → buf[wp] = input + 0 + 1e-25f. 0.1 + 1e-25 rounds to 0.1f
    // exactly in float (ULP(0.1) ≈ 7.5e-9 ≫ 1e-25).
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(1.0f);

    fb.record();
    fb.process(0.5f);
    fb.process(0.5f);
    fb.stop();

    fb.setFeedback(0.0f);
    fb.overdub();
    fb.process(0.1f);
    fb.process(0.2f);
    fb.stop();

    fb.play();
    REQUIRE(fb.process(0.0f) == 0.1f);
    REQUIRE(fb.process(0.0f) == 0.2f);
}

TEST_CASE("FeedbackBuffer: mix blends dry and wet (bit-exact)", "[feedbackbuffer]")
{
    // 1.0·(1−0.5) + 0.8·0.5 = 0.5 + 0.4 = 0.9 exactly in float.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(0.5f);

    fb.record();
    fb.process(0.8f);
    fb.stop();

    fb.play();
    REQUIRE(fb.process(1.0f) == 0.9f);
}

TEST_CASE("FeedbackBuffer: reset clears everything", "[feedbackbuffer]")
{
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);

    fb.record();
    fb.process(0.5f);
    fb.stop();

    fb.reset();
    REQUIRE(fb.getLoopLength() == 0);
    REQUIRE(fb.getMode() == ideath::FeedbackBuffer::Mode::Stopped);
}

TEST_CASE("FeedbackBuffer: play/overdub ignored when no loop recorded", "[feedbackbuffer]")
{
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);

    fb.play();
    REQUIRE(fb.getMode() == ideath::FeedbackBuffer::Mode::Stopped);

    fb.overdub();
    REQUIRE(fb.getMode() == ideath::FeedbackBuffer::Mode::Stopped);
}

TEST_CASE("FeedbackBuffer: recording auto-stops at buffer end", "[feedbackbuffer]")
{
    // maxLengthSec = 0.001 → bufferSize_ = 44 + 1 = 45 (floor · fs + 1).
    // Writing 100 samples fills the buffer and auto-transitions to Playing.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 0.001f);

    fb.record();
    for (int i = 0; i < 100; ++i)
        fb.process(0.5f);

    REQUIRE(fb.getMode() == ideath::FeedbackBuffer::Mode::Playing);
    REQUIRE(fb.getLoopLength() == 45);  // bufferSize_ exactly
}

TEST_CASE("FeedbackBuffer: crossfade smooths loop boundary (max jump bound)", "[feedbackbuffer]")
{
    // Recorded waveform: ramp 0→1 over first 10% then hold at 1.0.
    // Without crossfade, the loop-end value 1.0 jumps to the ramp start 0.0
    // → sample-to-sample discontinuity ~1.0. A 5 ms (220 sample) crossfade
    // blends loop tail and head, capping the per-sample jump. Analytical:
    // with a linear 220-sample ramp blend between 1.0 and 0.0, per-sample
    // step ≤ 1/220 ≈ 4.5e-3. Allow 0.1 for the ramp-slope region.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setCrossfade(0.005f);
    fb.setMix(1.0f);

    constexpr int loopLen = 2000;
    fb.record();
    for (int i = 0; i < loopLen; ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(loopLen);
        fb.process(t < 0.1f ? t * 10.0f : 1.0f);
    }
    fb.stop();
    REQUIRE(fb.getLoopLength() == loopLen);

    fb.play();
    float prev = fb.process(0.0f);
    float maxJump = 0.0f;
    for (int i = 1; i < loopLen * 2; ++i)
    {
        const float curr = fb.process(0.0f);
        maxJump = std::max(maxJump, std::fabs(curr - prev));
        prev = curr;
    }
    REQUIRE(maxJump < 0.1f);
}

TEST_CASE("FeedbackBuffer: loop-seam crossfade preserves RMS (no midpoint dip)", "[feedbackbuffer]")
{
    // The per-sample-jump test above only checks that the seam is SMOOTH.
    // It does not verify that the blend preserves energy. A linear blend
    // `head·fade + tail·(1−fade)` between decorrelated head/tail segments
    // drops ~3 dB at fade = 0.5 (RMS = √(0.25σ² + 0.25σ²) = σ/√2 for
    // independent head/tail of equal RMS σ). Audible as a momentary
    // "thinning" at each loop repeat when the recorded material has
    // stochastic content (noise, dense textures, music) whose loop-end
    // and loop-start are not phase-aligned.
    //
    // Equal-power crossfade (cos/sin) keeps RMS ≈ σ across the whole seam
    // (cos²(πx/2)·σ² + sin²(πx/2)·σ² = σ²). We exploit this: record
    // deterministic white noise so head and tail are strongly decorrelated,
    // then compare RMS at mid-seam (fade ≈ 0.5) to RMS deep inside the
    // loop (no crossfade, pure playback). Linear fails, equal-power passes.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setCrossfade(0.01f); // 10 ms = 441 samples
    fb.setMix(1.0f);

    // xorshift32 PRNG — reproducible across runs, no std::random dependency.
    uint32_t state = 0x9E3779B9u;
    auto noise = [&]() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        // Map to [-1, 1) and halve to stay well below loud limits.
        return (static_cast<float>(state) / 2147483648.0f - 1.0f) * 0.5f;
    };

    constexpr int loopLen = 10000; // > 2 × crossfadeSamples, so blend active
    fb.record();
    for (int i = 0; i < loopLen; ++i)
        fb.process(noise());
    fb.stop();
    REQUIRE(fb.getLoopLength() == loopLen);

    // Capture the full first playback pass so we can slice it into windows.
    std::vector<float> out(loopLen);
    fb.play();
    for (int i = 0; i < loopLen; ++i)
        out[i] = fb.process(0.0f);

    // Seam window: centred on fade = 0.5 (pos ≈ 220). Width 100 samples
    // covers fade ∈ [0.385, 0.612], close to midpoint throughout. For
    // uncorrelated head/tail of RMS σ the window-averaged RMS under
    // equal-power is ~σ; under linear it integrates to ~0.71σ.
    const int cf = 441;
    const int seamMid = cf / 2;
    const int seamWin = 100;

    auto rmsOver = [&](int start, int n) {
        float s = 0.0f;
        for (int i = 0; i < n; ++i)
            s += out[start + i] * out[start + i];
        return std::sqrt(s / static_cast<float>(n));
    };

    const float rmsSeam = rmsOver(seamMid - seamWin / 2, seamWin);

    // Pure window: deep inside the loop, far from any crossfade region.
    // readSample returns buffer_[pos] unblended for pos ∈ [cf, effLen−1].
    const int pureStart = loopLen / 2;
    const int pureWin = 400;
    const float rmsPure = rmsOver(pureStart, pureWin);

    INFO("rmsSeam=" << rmsSeam << " rmsPure=" << rmsPure
         << " ratio=" << rmsSeam / rmsPure);

    // Equal-power at fade 0.5 of decorrelated equal-σ inputs yields
    // RMS = σ (same as pure playback). Linear yields σ/√2 ≈ 0.707σ — a
    // clean 30 % deficit. Threshold 0.85 cleanly separates the two. The
    // 15 % margin absorbs: (a) the 100-sample RMS-estimator noise of
    // σ·√(1/(2·100)) ≈ 7 %, (b) fade excursion from 0.5 across the
    // window, and (c) any partial head/tail correlation from the finite
    // loop length.
    REQUIRE(rmsSeam > rmsPure * 0.85f);
}

TEST_CASE("FeedbackBuffer: setCrossfade=0 reveals boundary jump", "[feedbackbuffer]")
{
    // With crossfade=0, ramp loop has boundary jump ≈ 1.0 (loop-end = 1.0,
    // loop-start = 0.0). With 10 ms crossfade, jump drops to the per-sample
    // slope of the blend. New test requires cf >> 0 → strictly smaller jump.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(1.0f);

    constexpr int loopLen = 4000;
    fb.record();
    for (int i = 0; i < loopLen; ++i)
        fb.process(static_cast<float>(i) / static_cast<float>(loopLen));
    fb.stop();

    auto measureMaxJump = [&]() {
        fb.play();
        float prev = fb.process(0.0f);
        float maxJump = 0.0f;
        for (int i = 1; i < loopLen * 2; ++i)
        {
            const float curr = fb.process(0.0f);
            maxJump = std::max(maxJump, std::fabs(curr - prev));
            prev = curr;
        }
        return maxJump;
    };

    fb.setCrossfade(0.0f);
    const float maxJump0 = measureMaxJump();

    fb.setCrossfade(0.01f);
    const float maxJumpCF = measureMaxJump();

    REQUIRE(maxJumpCF < maxJump0);
    REQUIRE(maxJump0 > 0.5f);    // boundary jump at 0 crossfade is large
    REQUIRE(maxJumpCF < 0.1f);   // 10 ms crossfade drops jump sharply
}

TEST_CASE("FeedbackBuffer: setSpeed default is 1.0 bit-exact", "[feedbackbuffer]")
{
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    REQUIRE(fb.getSpeed() == 1.0f);
}

TEST_CASE("FeedbackBuffer: half speed interpolates between samples", "[feedbackbuffer]")
{
    // Loop {0.1, 0.2, 0.3, 0.4}, speed=0.5 → readPos = 0, 0.5, 1, 1.5.
    // Linear interp at fractional positions. Worst ULP observed over
    // these interpolations is ≈ 2e-8 → tolerance 1e-7 with 5× margin.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(1.0f);

    fb.record();
    fb.process(0.1f); fb.process(0.2f); fb.process(0.3f); fb.process(0.4f);
    fb.stop();

    fb.setSpeed(0.5f);
    fb.play();
    REQUIRE(fb.process(0.0f) == 0.1f);                           // pos=0 exact
    REQUIRE_THAT(fb.process(0.0f), WithinAbs(0.15f, 1e-7f));     // pos=0.5 lerp
    REQUIRE(fb.process(0.0f) == 0.2f);                           // pos=1 exact
    REQUIRE_THAT(fb.process(0.0f), WithinAbs(0.25f, 1e-7f));     // pos=1.5 lerp
}

TEST_CASE("FeedbackBuffer: double speed skips samples", "[feedbackbuffer]")
{
    // speed=2 → integer positions 0, 2 → bit-exact samples.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(1.0f);

    fb.record();
    fb.process(0.1f); fb.process(0.2f); fb.process(0.3f); fb.process(0.4f);
    fb.stop();

    fb.setSpeed(2.0f);
    fb.play();
    REQUIRE(fb.process(0.0f) == 0.1f);
    REQUIRE(fb.process(0.0f) == 0.3f);
}

TEST_CASE("FeedbackBuffer: negative speed plays reverse (bit-exact)", "[feedbackbuffer]")
{
    // speed=-1 → starts at loopLength-1 and decrements. Integer positions,
    // bit-exact.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(1.0f);

    fb.record();
    fb.process(0.1f); fb.process(0.2f); fb.process(0.3f); fb.process(0.4f);
    fb.stop();

    fb.setSpeed(-1.0f);
    fb.play();
    REQUIRE(fb.process(0.0f) == 0.4f);
    REQUIRE(fb.process(0.0f) == 0.3f);
    REQUIRE(fb.process(0.0f) == 0.2f);
    REQUIRE(fb.process(0.0f) == 0.1f);
    REQUIRE(fb.process(0.0f) == 0.4f);  // wraps back to end
}

TEST_CASE("FeedbackBuffer: speed=0 freezes playback (bit-exact)", "[feedbackbuffer]")
{
    // readPos never advances → always returns sample at pos 0.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(1.0f);

    fb.record();
    fb.process(0.5f); fb.process(0.9f);
    fb.stop();

    fb.setSpeed(0.0f);
    fb.play();
    REQUIRE(fb.process(0.0f) == 0.5f);
    REQUIRE(fb.process(0.0f) == 0.5f);
    REQUIRE(fb.process(0.0f) == 0.5f);
}

TEST_CASE("FeedbackBuffer: speed clamps to [-4, 4] bit-exact", "[feedbackbuffer]")
{
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);

    fb.setSpeed(10.0f);
    REQUIRE(fb.getSpeed() == 4.0f);

    fb.setSpeed(-10.0f);
    REQUIRE(fb.getSpeed() == -4.0f);
}

TEST_CASE("FeedbackBuffer: half-speed reverse with interpolation", "[feedbackbuffer]")
{
    // speed=-0.5 from readPos = loopLength-1 = 3 → positions 3, 2.5, 2, 1.5.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(1.0f);

    fb.record();
    fb.process(0.1f); fb.process(0.2f); fb.process(0.3f); fb.process(0.4f);
    fb.stop();

    fb.setSpeed(-0.5f);
    fb.play();
    REQUIRE(fb.process(0.0f) == 0.4f);                           // pos=3 exact
    REQUIRE_THAT(fb.process(0.0f), WithinAbs(0.35f, 1e-7f));     // pos=2.5 lerp
    REQUIRE(fb.process(0.0f) == 0.3f);                           // pos=2 exact
    REQUIRE_THAT(fb.process(0.0f), WithinAbs(0.25f, 1e-7f));     // pos=1.5 lerp
}

TEST_CASE("FeedbackBuffer: speed change during playback", "[feedbackbuffer]")
{
    // Speed switch mid-stream: readPos continues from its current value.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(1.0f);

    fb.record();
    fb.process(0.1f); fb.process(0.2f); fb.process(0.3f); fb.process(0.4f);
    fb.stop();

    fb.play();
    REQUIRE(fb.process(0.0f) == 0.1f);  // pos=0 → 0.1
    fb.setSpeed(0.5f);
    REQUIRE(fb.process(0.0f) == 0.2f);  // pos=1 → 0.2 (from previous step)
    REQUIRE_THAT(fb.process(0.0f), WithinAbs(0.25f, 1e-7f));  // pos=1.5 lerp
}

TEST_CASE("FeedbackBuffer: overdub works with non-unity speed", "[feedbackbuffer]")
{
    // Overdub at half speed: first read is pos=0 → buf[0] = 0.5 bit-exact.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setFeedback(1.0f);
    fb.setMix(1.0f);

    fb.record();
    for (int i = 0; i < 4; ++i) fb.process(0.5f);
    fb.stop();

    fb.setSpeed(0.5f);
    fb.overdub();
    REQUIRE(fb.process(0.1f) == 0.5f);  // existing (first sample read), bit-exact
}

TEST_CASE("FeedbackBuffer: overdub write position follows speed (tape-style)", "[feedbackbuffer]")
{
    // speed=0.5 → writes land at (int)0.0, (int)0.5, (int)1.0, (int)1.5
    // = 0, 0, 1, 1. So positions 2, 3 remain silent (originally 0).
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setFeedback(0.0f);
    fb.setMix(1.0f);

    fb.record();
    for (int i = 0; i < 4; ++i) fb.process(0.0f);
    fb.stop();

    fb.setSpeed(0.5f);
    fb.overdub();
    for (int i = 0; i < 4; ++i) fb.process(0.9f);
    fb.stop();

    fb.setSpeed(1.0f);
    fb.play();
    const float s0 = fb.process(0.0f);
    const float s1 = fb.process(0.0f);
    const float s2 = fb.process(0.0f);
    const float s3 = fb.process(0.0f);

    REQUIRE(s0 > 0.5f);
    REQUIRE(s1 > 0.5f);
    REQUIRE(s2 == 0.0f);  // untouched by overdub, bit-exact
    REQUIRE(s3 == 0.0f);
}

TEST_CASE("FeedbackBuffer: overdub reverse writes at reverse positions", "[feedbackbuffer]")
{
    // speed=-1 starts at pos=3 and decrements. First two writes at pos 3, 2.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setFeedback(0.0f);
    fb.setMix(1.0f);

    fb.record();
    for (int i = 0; i < 4; ++i) fb.process(0.0f);
    fb.stop();

    fb.setSpeed(-1.0f);
    fb.overdub();
    fb.process(0.7f);  // writes at pos 3
    fb.process(0.7f);  // writes at pos 2
    fb.stop();

    fb.setSpeed(1.0f);
    fb.play();
    const float s0 = fb.process(0.0f);
    const float s1 = fb.process(0.0f);
    const float s2 = fb.process(0.0f);
    const float s3 = fb.process(0.0f);

    REQUIRE(s0 == 0.0f);  // untouched
    REQUIRE(s1 == 0.0f);  // untouched
    REQUIRE(s2 > 0.5f);
    REQUIRE(s3 > 0.5f);
}

TEST_CASE("FeedbackBuffer: overdub at speed=0 does not write (freeze)", "[feedbackbuffer]")
{
    // Explicit `if (speed_ != 0.0f)` guard in overdub — no writes at freeze.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setFeedback(1.0f);
    fb.setMix(1.0f);

    fb.record();
    fb.process(0.5f); fb.process(0.5f);
    fb.stop();

    fb.setSpeed(0.0f);
    fb.overdub();
    for (int i = 0; i < 100; ++i) fb.process(1.0f);
    fb.stop();

    fb.setSpeed(1.0f);
    fb.play();
    REQUIRE(fb.process(0.0f) == 0.5f);
    REQUIRE(fb.process(0.0f) == 0.5f);
}

TEST_CASE("FeedbackBuffer: feedback clamped to [0, 1] (bit-exact replace on negative)", "[feedbackbuffer]")
{
    // setFeedback(-0.5) clamps to 0 → overdub replaces: buf[0] = 0.1 bit-exact.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(1.0f);

    fb.setFeedback(-0.5f);

    fb.record();
    fb.process(1.0f);
    fb.stop();

    fb.overdub();
    fb.process(0.1f);
    fb.stop();

    fb.play();
    REQUIRE(fb.process(0.0f) == 0.1f);
}

// ---------------------------------------------------------------------------
// Long-run stability
// ---------------------------------------------------------------------------

TEST_CASE("FeedbackBuffer: 10-second overdub stability at feedback=1", "[feedbackbuffer][stability]")
{
    // 10 s of continuous overdub at feedback=1 (full layering). The 1e-25
    // anti-denormal guard accumulates by ~(loop_passes · 1e-25), which
    // for 10 s / 0.1 s loop = 100 passes stays below 1e-22 — far below
    // float precision. Buffer content must stay finite and bounded.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setFeedback(1.0f);
    fb.setMix(1.0f);

    fb.record();
    for (int i = 0; i < 4410; ++i)  // 100 ms loop
        fb.process(0.1f * std::sin(2.0f * 3.14159265f * 440.0f * i / kSampleRate));
    fb.stop();

    fb.overdub();
    for (int i = 0; i < 441000; ++i)  // 10 s
    {
        const float t = static_cast<float>(i) / kSampleRate;
        const float input = 0.05f * std::sin(2.0f * 3.14159265f * 220.0f * t);
        const float out = fb.process(input);
        REQUIRE(std::isfinite(out));
        REQUIRE(std::fabs(out) <= 100.0f);  // loose — just checking no blow-up
    }
}

TEST_CASE("FeedbackBuffer: a default-constructed instance runs as one prepared at 44.1 kHz", "[feedbackbuffer]")
{
    // The constructor prepares at 44.1 kHz with the default sizes, so an
    // instance used before its own prepare() is bit-identical to one
    // prepared there (before, its buffers were empty and the first
    // process() read out of bounds or stayed silent).
    ideath::FeedbackBuffer a;
    ideath::FeedbackBuffer b;
    b.prepare(kSampleRate);
    for (ideath::FeedbackBuffer* q : { &a, &b })
    {
        auto& p = *q;
        p.record();
    }
    for (int i = 0; i < 4096; ++i)
    {
        const float x = std::sin(0.05f * static_cast<float>(i));
        auto run = [x](auto& p) { return p.process(x); };
        REQUIRE(run(a) == run(b));
    }
}

TEST_CASE("FeedbackBuffer: prepare() at a new rate keeps the settings", "[feedbackbuffer]")
{
    // Settings made at 44.1 kHz and then prepare(96 kHz) give the same
    // instance as prepare(96 kHz) followed by the same settings: times and
    // frequencies are kept in seconds and Hz and re-derived for the rate,
    // bit for bit (the same arithmetic on the same values).
    ideath::FeedbackBuffer a;
    ideath::FeedbackBuffer b;
    a.prepare(44100.0f, 0.5f);
    {
        auto& p = a;
        p.setCrossfade(0.02f); p.setFeedback(0.6f);
    }
    a.prepare(96000.0f, 0.5f);
    b.prepare(96000.0f, 0.5f);
    {
        auto& p = b;
        p.setCrossfade(0.02f); p.setFeedback(0.6f);
    }
    a.record(); // recording starts after both prepares
    b.record();
    for (int i = 0; i < 8192; ++i)
    {
        const float x = 0.5f * std::sin(0.03f * static_cast<float>(i));
        auto run = [x](auto& p) { return p.process(x); };
        REQUIRE(run(a) == run(b));
    }
}

// ---------------------------------------------------------------------------
// Overdub writes back the stored samples, not the read signal
// ---------------------------------------------------------------------------

namespace {
// Loop and crossfade used below: 5 ms = 220 samples at 44.1 kHz, so the
// playable length is 10000 − 220 = 9780, a whole number of steps at every
// speed tested (9780 / 1.5 = 6520): each pass reads the same positions.
constexpr int kSeamLoop = 10000;
constexpr int kSeamLen = 220;
constexpr int kSeamPlayable = kSeamLoop - kSeamLen;

// Reading back x written through the seam gains gives x·(sin² + cos²).
// Each gain is within 2^−24 relative (so the sum of squares within 2^−23)
// and the products and sums round three more times: 5·2^−24 of |x| ≤ 1.
constexpr float kSeamRounding = 5.0f / 16777216.0f;

// White noise, so head and tail of the seam are unrelated.
void recordNoise(ideath::FeedbackBuffer& fb, int n)
{
    uint32_t state = 0x9E3779B9u;
    fb.record();
    for (int i = 0; i < n; ++i)
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        fb.process(0.25f * (static_cast<float>(state) / 2147483648.0f - 1.0f));
    }
    fb.stop();
}

// One pass of playback at speed 1.
std::vector<float> playPass(ideath::FeedbackBuffer& fb)
{
    fb.setSpeed(1.0f);
    fb.play();
    std::vector<float> out(static_cast<size_t>(kSeamPlayable));
    for (float& v : out)
        v = fb.process(0.0f);
    fb.stop();
    return out;
}
} // namespace

TEST_CASE("FeedbackBuffer: overdub at feedback 1 without input holds the loop for 10 s", "[feedbackbuffer][stability]")
{
    // Nothing is added and nothing is taken away, so every pass reads what
    // the first one read, bit for bit, in the seam as elsewhere (the 1e−25
    // anti-denormal offset is below half an ULP of any noise sample here:
    // the smallest non-zero |x| is 0.25 · 2^−24).  Writing the crossfaded
    // read back took the seam from RMS 0.14 to 0.37 in 20 passes, and the
    // interpolated read at speed 0.5 took the loop from 0.12 to 0.06.
    for (float speed : { 1.0f, -1.0f, 2.0f, 0.5f, 1.5f })
    {
        ideath::FeedbackBuffer fb;
        fb.prepare(kSampleRate, 1.0f);
        fb.setFeedback(1.0f);
        fb.setMix(1.0f);
        recordNoise(fb, kSeamLoop);

        fb.setSpeed(speed);
        fb.overdub();
        const int pass = static_cast<int>(kSeamPlayable / std::fabs(speed));
        std::vector<float> first(static_cast<size_t>(pass));
        for (float& v : first)
            v = fb.process(0.0f);

        int mismatches = 0;
        for (int i = 0; i < 441000; ++i)
            if (fb.process(0.0f) != first[static_cast<size_t>(i % pass)])
                ++mismatches;
        INFO("speed " << speed);
        REQUIRE(mismatches == 0);
    }
}

TEST_CASE("FeedbackBuffer: overdub feedback scales the whole loop once per pass", "[feedbackbuffer]")
{
    // Feedback 0.5 and no input: after one overdub pass the loop plays at
    // exactly half its level at every position (halving is exact in float).
    // At speed 0.5 the head is on each cell twice and still scales it once.
    for (float speed : { 1.0f, -1.0f, 0.5f })
    {
        ideath::FeedbackBuffer fb;
        fb.prepare(kSampleRate, 1.0f);
        fb.setFeedback(0.5f);
        fb.setMix(1.0f);
        recordNoise(fb, kSeamLoop);
        const std::vector<float> before = playPass(fb);

        fb.setSpeed(speed);
        fb.overdub();
        for (int i = 0; i < static_cast<int>(kSeamPlayable / std::fabs(speed)); ++i)
            fb.process(0.0f);
        fb.stop();
        const std::vector<float> after = playPass(fb);

        int mismatches = 0;
        for (size_t i = 0; i < before.size(); ++i)
            if (after[i] != 0.5f * before[i])
                ++mismatches;
        INFO("speed " << speed);
        REQUIRE(mismatches == 0);
    }
}

TEST_CASE("FeedbackBuffer: a layer overdubbed across the seam plays back as it went in", "[feedbackbuffer]")
{
    // Overdub one pass of a cosine onto a silent loop.  Its period, 978
    // samples (45 Hz), goes 10 times into the playable length, so the layer
    // itself is continuous over the wrap and the played loop must equal it
    // everywhere, up to kSeamRounding.  Written to the head alone, the layer
    // was scaled by sin in the seam and missing at position 0: a step of its
    // full 0.5 there.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setFeedback(1.0f);
    fb.setMix(1.0f);
    fb.record();
    for (int i = 0; i < kSeamLoop; ++i)
        fb.process(0.0f);
    fb.stop();

    const float w = 2.0f * 3.14159265f / 978.0f;
    std::vector<float> layer(static_cast<size_t>(kSeamPlayable));
    for (size_t i = 0; i < layer.size(); ++i)
        layer[i] = 0.5f * std::cos(w * static_cast<float>(i % 978));

    fb.overdub();
    for (float x : layer)
        fb.process(x);
    fb.stop();

    const std::vector<float> out = playPass(fb);
    float worst = 0.0f;
    for (size_t i = 0; i < out.size(); ++i)
        worst = std::max(worst, std::fabs(out[i] - layer[i]));
    REQUIRE(worst <= kSeamRounding);
}

TEST_CASE("FeedbackBuffer: overdub below unity speed adds the input once per pass", "[feedbackbuffer]")
{
    // At speed 0.5 the head writes each cell twice.  A constant input over
    // one pass onto a silent loop is one layer of it, not two, also when
    // the crossfade is set again (unchanged) every sample.
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setFeedback(1.0f);
    fb.setMix(1.0f);
    fb.record();
    for (int i = 0; i < kSeamLoop; ++i)
        fb.process(0.0f);
    fb.stop();

    fb.setSpeed(0.5f);
    fb.overdub();
    for (int i = 0; i < 2 * kSeamPlayable; ++i)
    {
        fb.setCrossfade(0.005f);
        fb.process(0.25f);
    }
    fb.stop();

    float worst = 0.0f;
    for (float v : playPass(fb))
        worst = std::max(worst, std::fabs(v - 0.25f));
    REQUIRE(worst <= kSeamRounding);
}

TEST_CASE("FeedbackBuffer: an overdub pass counts once when the head stays on or returns to a cell", "[feedbackbuffer]")
{
    ideath::FeedbackBuffer fb;
    fb.prepare(kSampleRate, 1.0f);
    fb.setMix(1.0f);
    fb.record();

    SECTION("speed raised to 1 half-way through a cell")
    {
        // Positions 0 (speed 0.5) and 0.5 (speed 1) are both cell 0: one
        // layer of the input, bit-exact on a silent loop at feedback 1.
        for (int i = 0; i < 4; ++i)
            fb.process(0.0f);
        fb.stop();
        fb.setFeedback(1.0f);
        fb.setSpeed(0.5f);
        fb.overdub();
        fb.process(0.25f);
        fb.setSpeed(1.0f);
        fb.process(0.25f);
        fb.stop();
        fb.play();
        REQUIRE(fb.process(0.0f) == 0.25f);
    }

    SECTION("one-sample loop at half speed")
    {
        // Two steps a pass, always on cell 0: two passes at feedback 0.5
        // leave 0.5² of it.
        fb.process(1.0f);
        fb.stop();
        fb.setFeedback(0.5f);
        fb.setSpeed(0.5f);
        fb.overdub();
        for (int i = 0; i < 4; ++i)
            fb.process(0.0f);
        fb.stop();
        fb.play();
        REQUIRE(fb.process(0.0f) == 0.25f);
    }
}
