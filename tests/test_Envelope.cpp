#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/Envelope.h>
#include <algorithm>
#include <cstring>
#include <cmath>
#include <vector>

using Catch::Matchers::WithinAbs;

static constexpr float kSampleRate = 44100.0f;

// Threshold derivations used throughout this file
// -----------------------------------------------
// All envelope coefficients in Envelope.cpp follow the same -60 dB convention:
//     coef = exp(-6.9078 / (timeSeconds * sampleRate))
// where 6.9078 ≈ ln(1000), so level × coef^N reaches 1e-3 (-60 dB) in exactly
// (timeSeconds * sampleRate) samples. The flush-to-zero threshold is 1e-5
// (DecayEnvelope.kSilenceThreshold, ADSR release 1e-5, AR release 1e-5), so
// "10× the configured time" is sufficient for any test that needs fully
// decayed output — by then level has dropped well below the flush threshold
// and been snapped to 0.
//
// Retrigger fade coefficient is hard-coded in prepare():
//     retriggerSamples = 0.001 * sampleRate = 44.1 @ 44.1 kHz
//     retriggerCoef = exp(-6.9078 / 44.1) ≈ 0.8550
// Retrigger exit threshold is 0.001 (AdsrEnvelope::process). From starting
// level L the fade completes in ceil(ln(0.001/L) / ln(0.8550)) samples.

// ---- DecayEnvelope ----

TEST_CASE("DecayEnvelope: starts inactive", "[env]")
{
    ideath::DecayEnvelope env;
    env.prepare(kSampleRate);
    REQUIRE_FALSE(env.isActive());
    // Inactive branch returns 0.0f literal — tolerance is for floating-point
    // equality only, there is no arithmetic noise.
    REQUIRE_THAT(env.process(), WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("DecayEnvelope: trigger sets level and activates", "[env]")
{
    ideath::DecayEnvelope env;
    env.prepare(kSampleRate);
    env.setDecay(0.1f);
    env.trigger(1.0f);

    REQUIRE(env.isActive());
    // process() returns `out = level_` *before* the decay multiply, and
    // trigger() wrote level_ = 1.0 exactly. So the first sample is 1.0
    // bit-for-bit; 1e-6 is a generous numeric tolerance.
    float first = env.process();
    REQUIRE_THAT(first, WithinAbs(1.0f, 1e-6f));
}

TEST_CASE("DecayEnvelope: decays to silence", "[env]")
{
    ideath::DecayEnvelope env;
    env.prepare(kSampleRate);
    env.setDecay(0.01f); // very short — 441 samples to -60 dB

    env.trigger(1.0f);

    // Process 100 ms = 4410 samples = 10 × decay time. Level reaches the
    // 1e-5 flush-to-zero threshold at N = ln(1e-5)/ln(exp(-6.9078/441))
    // ≈ 735 samples, well before 4410. After flush, process() returns 0
    // exactly and active_ = false.
    float last = 0.0f;
    for (int i = 0; i < 4410; ++i)
        last = env.process();

    REQUIRE_THAT(last, WithinAbs(0.0f, 1e-6f));
    REQUIRE_FALSE(env.isActive());
}

TEST_CASE("DecayEnvelope: monotonically decreasing", "[env]")
{
    ideath::DecayEnvelope env;
    env.prepare(kSampleRate);
    env.setDecay(0.05f);
    env.trigger(1.0f);

    // With decay = 50 ms, coef = exp(-6.9078/2205) ≈ 0.99687. Each sample
    // multiplies level_ by coef < 1, so the sequence is strictly decreasing
    // in real arithmetic. Float rounding can occasionally produce a step
    // equal to the previous value when level × (1 − coef) falls below the
    // local ULP; 1e-7 covers that without masking any real violation.
    // 2000 samples stays above the 1e-5 flush threshold (flushes at
    // ~3680 samples from level 1.0), so the test exercises pure
    // multiplicative decay.
    float prev = env.process();
    for (int i = 1; i < 2000; ++i)
    {
        float cur = env.process();
        REQUIRE(cur <= prev + 1e-7f);
        prev = cur;
    }
}

TEST_CASE("DecayEnvelope: reset clears state", "[env]")
{
    ideath::DecayEnvelope env;
    env.prepare(kSampleRate);
    env.setDecay(0.1f);
    env.trigger(1.0f);
    for (int i = 0; i < 100; ++i)
        env.process();

    env.reset();
    REQUIRE_FALSE(env.isActive());
    // reset() assigns level_ = 0.0f literal — tolerance is for equality only.
    REQUIRE_THAT(env.getValue(), WithinAbs(0.0f, 1e-6f));
}

// ---- AdsrEnvelope ----

TEST_CASE("ADSR: starts idle", "[env][adsr]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Idle);
    // Idle branch assigns level_ = 0.0f then returns it — exact zero.
    REQUIRE_THAT(env.process(), WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("ADSR: attack rises to 1.0", "[env][adsr]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.01f);    // 10 ms = 441 samples
    env.setDecay(0.05f);
    env.setSustain(0.5f);
    env.setRelease(0.1f);
    env.noteOn();

    // Attack is a linear ramp: level_ += 1/441 per sample. When level_
    // reaches 1.0, it's clamped to 1.0 exactly and stage transitions to
    // Decay within the same process() call. The test runs 100 ms so the
    // ramp finishes well before the loop ends. Peak must equal 1.0 bit-
    // for-bit; 1e-5 is numeric tolerance on the clamp.
    float peak = 0.0f;
    for (int i = 0; i < 4410; ++i)
    {
        float v = env.process();
        if (v > peak) peak = v;
    }

    REQUIRE_THAT(peak, WithinAbs(1.0f, 1e-5f));
}

TEST_CASE("ADSR: sustain holds at set level", "[env][adsr]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.001f);   // 44 samples
    env.setDecay(0.01f);     // 441 samples → coef = exp(-6.9078/441) ≈ 0.9844
    env.setSustain(0.6f);
    env.setRelease(0.1f);
    env.noteOn();

    // Attack + decay finishes quickly:
    //   attack  = 44 samples
    //   decay converges when diff = (1 − 0.6) × coef^N < 1e-4, i.e.
    //   N = ln(1e-4/0.4) / ln(0.9844) ≈ 520 samples.
    // 4410 samples ≫ 44 + 520, so we are firmly in Sustain.
    for (int i = 0; i < 4410; ++i)
        env.process();

    // In Sustain, level_ is assigned sustainLevel_ each call — the only
    // error is the float representation of 0.6f itself (1 ULP ≈ 6e-8).
    REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Sustain);
    float v = env.process();
    REQUIRE_THAT(v, WithinAbs(0.6f, 1e-6f));
}

TEST_CASE("ADSR: release decays to zero", "[env][adsr]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.001f);
    env.setDecay(0.001f);
    env.setSustain(0.5f);
    env.setRelease(0.01f); // 441 samples to -60 dB

    env.noteOn();
    for (int i = 0; i < 2000; ++i)
        env.process();

    env.noteOff();

    // 100 ms = 10× release time. Release flushes to 0 at the 1e-5 threshold,
    // which from sustain 0.5 happens at N = ln(1e-5/0.5) / ln(0.9844) ≈ 690
    // samples — far inside the 4410-sample window. level_ = 0 exactly and
    // stage → Idle.
    float last = 0.0f;
    for (int i = 0; i < 4410; ++i)
        last = env.process();

    REQUIRE_THAT(last, WithinAbs(0.0f, 1e-6f));
    REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Idle);
}

TEST_CASE("ADSR: reset returns to idle", "[env][adsr]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.01f);
    env.noteOn();
    for (int i = 0; i < 500; ++i)
        env.process();

    env.reset();
    REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Idle);
    // reset() assigns level_ = 0.0f literal.
    REQUIRE_THAT(env.getValue(), WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("ADSR: retrigger during release fades before attack", "[env][adsr]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.005f);
    env.setDecay(0.05f);
    env.setSustain(0.5f);
    env.setRelease(0.1f);   // coef = exp(-6.9078/4410) ≈ 0.99844

    env.noteOn();
    // Advance into sustain (220 attack + ~2720 decay < 4410).
    for (int i = 0; i < 4410; ++i)
        env.process();
    REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Sustain);

    // 200 samples of release from sustain = 0.5:
    //   level = 0.5 × 0.99844^200 ≈ 0.5 × 0.7306 ≈ 0.365
    env.noteOff();
    for (int i = 0; i < 200; ++i)
        env.process();
    float levelBeforeRetrigger = env.getValue();
    REQUIRE_THAT(levelBeforeRetrigger, WithinAbs(0.365f, 0.01f));

    // Retrigger fade from 0.365 down to the 0.001 exit threshold:
    //   N = ln(0.001 / 0.365) / ln(0.8550) ≈ 38 samples.
    env.noteOn();
    REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Retrigger);

    float prev = levelBeforeRetrigger;
    bool monotonic = true;
    int samplesToAttack = 0;
    for (int i = 0; i < 200; ++i)
    {
        float v = env.process();
        // Retrigger is a pure geometric decay (× coef < 1), so strictly
        // non-increasing apart from float rounding (< 1 ULP).
        if (v > prev + 1e-7f) monotonic = false;
        prev = v;
        if (env.getStage() == ideath::AdsrEnvelope::Stage::Attack)
        {
            samplesToAttack = i;
            break;
        }
    }

    REQUIRE(monotonic);
    // Derived bound: ~38 samples; allow a ±50% window to cover the exact
    // float trajectory without admitting the pre-fix "jump to Attack"
    // regression (which would give samplesToAttack == 0).
    REQUIRE(samplesToAttack > 20);
    REQUIRE(samplesToAttack < 60);
    // Exit threshold for Retrigger is level_ < 0.001f.
    REQUIRE(env.getValue() < 0.001f);
}

TEST_CASE("ADSR: retrigger from idle skips fade", "[env][adsr]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.01f);
    env.setDecay(0.05f);
    env.setSustain(0.5f);
    env.setRelease(0.1f);

    // From Idle (level_ == 0 ≤ 0.001), noteOn takes the Attack branch
    // directly — no retrigger fade needed because there's nothing to fade.
    env.noteOn();
    REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Attack);
}

// ---- AREnvelope ----

TEST_CASE("AR: starts idle and outputs zero", "[env][ar]")
{
    ideath::AREnvelope env;
    env.prepare(kSampleRate);
    REQUIRE(env.getStage() == ideath::AREnvelope::Stage::Idle);
    REQUIRE_FALSE(env.isActive());
    // Idle branch assigns level_ = 0.0f literal.
    REQUIRE_THAT(env.process(), WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("AR: attack rises to 1.0 then enters sustain", "[env][ar]")
{
    ideath::AREnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.01f);   // 441 samples, attackRate = 1/441
    env.setRelease(0.05f);
    env.noteOn();

    // Same shape as ADSR attack: linear ramp clamped to 1.0 on crossing.
    // In 100 ms (4410 samples) the ramp completes and sustain holds at
    // 1.0 exactly.
    float peak = 0.0f;
    for (int i = 0; i < 4410; ++i)
    {
        float v = env.process();
        if (v > peak) peak = v;
    }

    REQUIRE_THAT(peak, WithinAbs(1.0f, 1e-5f));
    REQUIRE(env.getStage() == ideath::AREnvelope::Stage::Sustain);
}

TEST_CASE("AR: sustain holds at 1.0", "[env][ar]")
{
    ideath::AREnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.001f);
    env.setRelease(0.1f);
    env.noteOn();

    for (int i = 0; i < 4410; ++i)
        env.process();

    // Sustain branch: level_ = 1.0f literal per call → bit-exact.
    REQUIRE(env.getStage() == ideath::AREnvelope::Stage::Sustain);
    for (int i = 0; i < 1000; ++i)
        REQUIRE_THAT(env.process(), WithinAbs(1.0f, 1e-6f));
}

TEST_CASE("AR: release decays to zero and returns to idle", "[env][ar]")
{
    ideath::AREnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.001f);
    env.setRelease(0.01f);  // 441 samples to -60 dB

    env.noteOn();
    for (int i = 0; i < 2000; ++i)
        env.process();
    REQUIRE(env.getStage() == ideath::AREnvelope::Stage::Sustain);

    env.noteOff();
    REQUIRE(env.getStage() == ideath::AREnvelope::Stage::Release);

    // 4410 samples = 10× release. Flush-to-zero at 1e-5 from level 1.0
    // hits at ~735 samples; stage transitions to Idle and level = 0.
    float last = 0.0f;
    for (int i = 0; i < 4410; ++i)
        last = env.process();

    REQUIRE_THAT(last, WithinAbs(0.0f, 1e-6f));
    REQUIRE(env.getStage() == ideath::AREnvelope::Stage::Idle);
    REQUIRE_FALSE(env.isActive());
}

TEST_CASE("AR: isActive tracks stage transitions", "[env][ar]")
{
    ideath::AREnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.005f);
    env.setRelease(0.005f);

    REQUIRE_FALSE(env.isActive());
    env.noteOn();
    REQUIRE(env.isActive());

    for (int i = 0; i < 1000; ++i)
        env.process();
    REQUIRE(env.isActive());

    env.noteOff();
    REQUIRE(env.isActive());

    // 4410 samples ≫ 10× release time (2205 samples to -60 dB) — fully
    // decayed, back to Idle.
    for (int i = 0; i < 4410; ++i)
        env.process();
    REQUIRE_FALSE(env.isActive());
}

TEST_CASE("AR: reset returns to idle", "[env][ar]")
{
    ideath::AREnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.05f);
    env.setRelease(0.05f);
    env.noteOn();
    for (int i = 0; i < 500; ++i)
        env.process();

    env.reset();
    REQUIRE(env.getStage() == ideath::AREnvelope::Stage::Idle);
    REQUIRE_THAT(env.getValue(), WithinAbs(0.0f, 1e-6f));
}

// ---------------------------------------------------------------------------
// AdsrEnvelope curve shaping
// ---------------------------------------------------------------------------

namespace {

// Run an ADSR with the given curve and capture the level at sample i=2200
// of the attack segment.
//
// Attack is 100 ms = 4410 samples, attackRate = 1/4410. After 2200 process()
// calls, internal level_ = 2200/4410 ≈ 0.49887 (linear ramp). The curve
// shaper returns pow(level_, curveExponent), where curveExponent = 2^curve:
//   curve=0   → exponent=1.0  → 0.49887
//   curve=-1  → exponent=0.5  → sqrt(0.49887)  ≈ 0.70631
//   curve=+1  → exponent=2.0  → 0.49887^2      ≈ 0.24887
float midAttackLevel(float curve)
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.1f);    // 100 ms — 4410 samples
    env.setDecay(0.5f);
    env.setSustain(0.5f);
    env.setRelease(0.1f);
    env.setCurve(curve);
    env.noteOn();

    float v = 0.0f;
    for (int i = 0; i < 2200; ++i)
        v = env.process();
    return v;
}

} // namespace

TEST_CASE("ADSR: Curve=0 preserves linear attack midpoint", "[env][adsr][adr009]")
{
    // Expected: 2200/4410 = 0.49887. Tolerance 1e-4 accommodates float
    // accumulation over 2200 additions of 1/4410.
    REQUIRE_THAT(midAttackLevel(0.0f), WithinAbs(0.4989f, 1e-4f));
}

TEST_CASE("ADSR: Curve=-1 raises attack midpoint", "[env][adsr][adr009]")
{
    // Logarithmic shape (exponent 0.5) → sqrt(0.49887) ≈ 0.70631.
    // Difference from linear: 0.70631 − 0.49887 ≈ 0.207. Threshold 0.15
    // keeps a safety margin while still forbidding the pre-curve linear
    // behaviour (which would give difference ≈ 0).
    const float linear = midAttackLevel(0.0f);
    const float log = midAttackLevel(-1.0f);
    REQUIRE(log > linear + 0.15f);
}

TEST_CASE("ADSR: Curve=+1 lowers attack midpoint", "[env][adsr][adr009]")
{
    // Exponential shape (exponent 2.0) → 0.49887^2 ≈ 0.24887.
    // Difference: 0.49887 − 0.24887 = 0.25. Threshold 0.15 leaves margin.
    const float linear = midAttackLevel(0.0f);
    const float exp = midAttackLevel(1.0f);
    REQUIRE(exp < linear - 0.15f);
}

TEST_CASE("ADSR: Curve clamps out-of-range input", "[env][adsr][adr009]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.01f);
    env.setDecay(0.05f);
    env.setSustain(0.5f);
    env.setRelease(0.05f);

    env.setCurve(-99.0f);  // clamped to -1 by std::clamp
    env.noteOn();
    for (int i = 0; i < 4410; ++i)
        REQUIRE(std::isfinite(env.process()));

    env.reset();
    env.setCurve(99.0f);   // clamped to +1
    env.noteOn();
    for (int i = 0; i < 4410; ++i)
        REQUIRE(std::isfinite(env.process()));
}

TEST_CASE("ADSR: Curve still reaches peak and zero", "[env][adsr][adr009]")
{
    for (float curve : { -1.0f, -0.5f, 0.0f, 0.5f, 1.0f })
    {
        ideath::AdsrEnvelope env;
        env.prepare(kSampleRate);
        env.setAttack(0.01f);
        env.setDecay(0.001f);
        env.setSustain(0.6f);
        env.setRelease(0.02f);
        env.setCurve(curve);

        env.noteOn();
        float peak = 0.0f;
        for (int i = 0; i < 4410; ++i)
        {
            float v = env.process();
            if (v > peak) peak = v;
        }
        // At the sample where level_ crosses 1.0, the Attack case clamps
        // level_ = 1.0 and transitions to stage_ = Decay before the curve
        // shaper runs. Curve shaping only rewrites the output when
        // stage_ == Attack (or Release/Retrigger), so on the transition
        // sample the fallback `return level_` fires and output = 1.0
        // regardless of curve. Peak must equal 1.0 bit-exact.
        REQUIRE_THAT(peak, WithinAbs(1.0f, 1e-5f));

        env.noteOff();
        // 8820 samples = 441× release time (20 ms) — fully decayed.
        float last = 0.0f;
        for (int i = 0; i < 8820; ++i)
            last = env.process();
        REQUIRE_THAT(last, WithinAbs(0.0f, 1e-6f));
    }
}

TEST_CASE("ADSR: Curve does not introduce a release jump", "[env][adsr][adr009]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.005f);
    env.setDecay(0.005f);
    env.setSustain(0.4f);
    env.setRelease(0.1f);
    env.setCurve(1.0f);

    env.noteOn();
    for (int i = 0; i < 4410; ++i)
        env.process();

    // At noteOff, releaseStartLevel_ = level_ = 0.4. First release sample:
    //   level_ *= exp(-6.9078/4410) ≈ 0.99844
    //   output  = 0.4 × (0.99844)^curveExponent = 0.4 × 0.99844^2
    //           ≈ 0.4 × 0.99688 ≈ 0.39875
    // Previous sustain sample output = 0.4. Delta ≈ 0.00125.
    // Tolerance 0.01 is 8× that — generous but forbids the pre-fix
    // discontinuity (which jumped to ~0.16 at curve=+1, delta ≈ 0.24).
    REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Sustain);
    float prev = env.process();
    env.noteOff();
    float first = env.process();
    REQUIRE_THAT(first, WithinAbs(prev, 0.01f));
}

TEST_CASE("ADSR: retrigger during curved release stays continuous", "[env][adsr][adr009]")
{
    // Regression: curve shaping originally only applied to Attack and
    // Release. During Retrigger the raw `level_` was returned, so a noteOn
    // during a curved release jumped from
    //     releaseStartLevel × pow(level / releaseStartLevel, exponent)
    // back up to bare level. At curve=+1, sustain=0.6 this produced a
    // step of ~0.2.
    //
    // Per-sample delta at curve=+1, release=0.2s, after 800 release samples:
    //   level_before = 0.6 × 0.99922^800 ≈ 0.3207
    //   out_before   = 0.6 × (0.3207/0.6)^2 ≈ 0.1714
    //   level_after  = 0.3207 × 0.8550 (retriggerCoef) ≈ 0.2742
    //   out_after    = 0.6 × (0.2742/0.6)^2 ≈ 0.1253
    //   delta ≈ 0.046
    // For |curve| < 1 the exponent is closer to 1 and delta is smaller.
    // Threshold 0.05 is the computed worst case + ~10% float headroom;
    // the regression would produce delta > 0.2, so the gap is clean.
    for (float curve : { -1.0f, -0.5f, 0.5f, 1.0f })
    {
        ideath::AdsrEnvelope env;
        env.prepare(kSampleRate);
        env.setAttack(0.005f);
        env.setDecay(0.05f);
        env.setSustain(0.6f);
        env.setRelease(0.20f);
        env.setCurve(curve);

        env.noteOn();
        for (int i = 0; i < 4410; ++i)
            env.process();
        REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Sustain);

        env.noteOff();
        for (int i = 0; i < 800; ++i)
            env.process();

        float beforeRetrigger = env.process();
        env.noteOn();
        REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Retrigger);
        float afterRetrigger = env.process();

        INFO("curve=" << curve
             << " before=" << beforeRetrigger
             << " after=" << afterRetrigger);
        REQUIRE_THAT(afterRetrigger, WithinAbs(beforeRetrigger, 0.05f));
    }
}

TEST_CASE("ADSR: retrigger output is continuous (no jumps)", "[env][adsr]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.005f);
    env.setDecay(0.10f);
    env.setSustain(0.3f);
    env.setRelease(0.05f);

    env.noteOn();
    for (int i = 0; i < 4410; ++i)
        env.process();

    env.noteOff();
    for (int i = 0; i < 100; ++i)
        env.process();

    // At the retrigger boundary (no curve, so curveExponent=1, shaper is
    // short-circuited), the first retrigger sample multiplies level_ by
    // retriggerCoef ≈ 0.8550. The largest per-sample delta over the
    // 500-sample window is this first step. Derivation:
    //   Decay has not finished at 4410 samples (decay=100ms ≈ 5674 samples
    //   to converge to sustain), so level at noteOff is slightly above 0.3.
    //   After 100 release samples (coef ≈ 0.99687) level ≈ 0.220.
    //   First retrigger delta ≈ 0.220 × (1 − 0.8550) ≈ 0.032.
    // Threshold 0.04 is the derived peak + 25% float headroom. A true
    // step discontinuity (the bug this test guards) would exceed 0.1.
    float prev = env.process();
    env.noteOn();

    float maxDelta = 0.0f;
    for (int i = 0; i < 500; ++i)
    {
        float v = env.process();
        float delta = std::fabs(v - prev);
        maxDelta = std::max(maxDelta, delta);
        prev = v;
    }

    INFO("Max sample-to-sample delta during retrigger: " << maxDelta);
    REQUIRE(maxDelta < 0.04f);
}

// ---------------------------------------------------------------------------
// Long-run stability and extreme parameter coverage
// ---------------------------------------------------------------------------

TEST_CASE("Envelope: 10-second stability across gate cycles", "[env][stability]")
{
    // ADSR and AR lack recirculating state, but we still run 10 s of
    // repeated gate cycles to catch any pathological flush/re-activation
    // bug (level not returning to zero, stage stuck, etc.).
    ideath::AdsrEnvelope adsr;
    ideath::AREnvelope ar;
    ideath::DecayEnvelope dec;
    adsr.prepare(kSampleRate);
    adsr.setAttack(0.005f); adsr.setDecay(0.02f);
    adsr.setSustain(0.5f);  adsr.setRelease(0.01f);
    ar.prepare(kSampleRate);
    ar.setAttack(0.005f); ar.setRelease(0.01f);
    dec.prepare(kSampleRate);
    dec.setDecay(0.05f);

    constexpr int N = 441000;       // 10 s
    constexpr int kNoteSamples = 4410; // 100 ms on, 100 ms off → 50 gate cycles

    for (int i = 0; i < N; ++i)
    {
        if (i % (2 * kNoteSamples) == 0)
        {
            adsr.noteOn();
            ar.noteOn();
            dec.trigger(1.0f);
        }
        else if (i % (2 * kNoteSamples) == kNoteSamples)
        {
            adsr.noteOff();
            ar.noteOff();
        }
        float a = adsr.process();
        float b = ar.process();
        float c = dec.process();
        REQUIRE(std::isfinite(a));
        REQUIRE(std::isfinite(b));
        // Linear attack / geometric decay are bounded by [0, 1] for ADSR
        // (sustain ≤ 1) and AR (sustain = 1). Decay ≤ trigger level = 1.
        REQUIRE(a >= 0.0f);
        REQUIRE(a <= 1.0f);
        REQUIRE(b >= 0.0f);
        REQUIRE(b <= 1.0f);
        REQUIRE(c >= 0.0f);
        REQUIRE(c <= 1.0f);
        REQUIRE(std::isfinite(c));
    }
}

TEST_CASE("Envelope: extreme parameter combinations stay bounded", "[env][stability]")
{
    // Minimum times: attack = decay = release = 0. setXxx clamps
    // (timeSeconds * sampleRate) to >= 1, giving a 1-sample ramp/decay.
    // Maximum sustain = 1.0 (clamped). This produces the fastest and
    // most numerically stressful transitions — verify finite output.
    {
        ideath::AdsrEnvelope env;
        env.prepare(kSampleRate);
        env.setAttack(0.0f);
        env.setDecay(0.0f);
        env.setSustain(2.0f);    // clamped to 1.0
        env.setRelease(0.0f);
        env.setCurve(1.0f);

        env.noteOn();
        for (int i = 0; i < 44100; ++i)
        {
            float v = env.process();
            REQUIRE(std::isfinite(v));
            REQUIRE(v >= 0.0f);
            REQUIRE(v <= 1.0f);
        }
        env.noteOff();
        for (int i = 0; i < 44100; ++i)
        {
            float v = env.process();
            REQUIRE(std::isfinite(v));
            REQUIRE(v >= 0.0f);
            REQUIRE(v <= 1.0f);
        }
    }

    // Very long times: 10 s attack/release. attackRate ≈ 1/441000,
    // releaseCoef ≈ exp(-6.9078/441000) ≈ 0.99998436. Over 44100 samples
    // (= 1 s) we exercise only ~10% of each segment. Level must stay
    // inside [0, 1] with no overflow/denormal issues.
    {
        ideath::AREnvelope env;
        env.prepare(kSampleRate);
        env.setAttack(10.0f);
        env.setRelease(10.0f);
        env.noteOn();
        for (int i = 0; i < 44100; ++i)
        {
            float v = env.process();
            REQUIRE(std::isfinite(v));
            REQUIRE(v >= 0.0f);
            REQUIRE(v <= 1.0f);
        }
    }

    // Negative inputs should be clamped. setSustain(-1) → 0; setCurve(-99)
    // → -1. Envelope must behave sensibly (non-negative output, bounded).
    {
        ideath::AdsrEnvelope env;
        env.prepare(kSampleRate);
        env.setAttack(0.01f);
        env.setDecay(0.01f);
        env.setSustain(-1.0f);   // clamped to 0
        env.setRelease(0.01f);
        env.setCurve(-99.0f);    // clamped to -1 (exponent 0.5)

        env.noteOn();
        for (int i = 0; i < 4410; ++i)
        {
            float v = env.process();
            REQUIRE(std::isfinite(v));
            REQUIRE(v >= 0.0f);
            // Curve=-1 is sqrt shape: sqrt(x) ≤ 1 for x ∈ [0,1].
            REQUIRE(v <= 1.0f);
        }
    }
}

// ---- AdsrEnvelope loop ----
//
// Loop timing (Envelope.h, setLoop): from a peak (level 1, the sample the
// attack ends) the decay runs until diff = (1 − S)·c^k ≤ 0.001·(1 − S),
// c = exp(−6.9078 / D) with D = decay·sr samples, i.e. k ≥ D·ln(1000)/6.9078;
// the attack then resumes from L = S + 0.001·(1 − S) in that same sample and
// reaches 1 after ceil((1 − L)·A) samples (A = attack·sr, rate 1/A per
// sample).  Period = ceil(D·ln(1000)/6.9078) + ceil((1 − L)·A).  Each ceil
// can land one sample either way through float rounding: c^k carries a
// relative error ≤ k·2^-24 (1.3e-4 at k = 2205), i.e. ≤ 1.3e-4 / |ln c|
// = 0.04 samples of crossing time, and the attack sums ≈ 350 float steps;
// either can cross an integer when the exact value sits that close to one,
// so periods are held to ±2 samples.

namespace {

int loopPeriodSamples(float attackSec, float decaySec, float sustain)
{
    const double A = attackSec * kSampleRate;
    const double D = decaySec * kSampleRate;
    const double L = sustain + 0.001 * (1.0 - sustain);
    return static_cast<int>(std::ceil(D * std::log(1000.0) / 6.9078)
                            + std::ceil((1.0 - L) * A));
}

} // namespace

TEST_CASE("ADSR loop: cycles attack → decay with the predicted period", "[env][adsr][loop]")
{
    const float attack = 0.01f, decay = 0.05f, sustain = 0.2f;
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(attack);
    env.setDecay(decay);
    env.setSustain(sustain);
    env.setRelease(0.05f);
    env.setLoop(true);
    env.noteOn();

    std::vector<int> peaks;
    float minLevel = 1.0f;
    for (int n = 0; n < 5 * static_cast<int>(kSampleRate); ++n)
    {
        const float v = env.process();
        if (v == 1.0f) peaks.push_back(n);
        if (peaks.size() >= 2) minLevel = std::min(minLevel, v);
        REQUIRE(env.getStage() != ideath::AdsrEnvelope::Stage::Sustain);
    }
    const int expected = loopPeriodSamples(attack, decay, sustain);
    REQUIRE(peaks.size() > 10);
    for (size_t i = 1; i < peaks.size(); ++i)
        REQUIRE(std::abs((peaks[i] - peaks[i - 1]) - expected) <= 2);
    // The floor is L = S + 0.001·(1 − S): the turn happens at the first
    // decay value at or below it, one decay step past the crossing at most,
    // and a decay step there is ≤ 0.001·(1 − S)·(1 − c) — below 1e-5.
    const float L = sustain + 0.001f * (1.0f - sustain);
    REQUIRE_THAT(minLevel, WithinAbs(L, 1e-5));
}

TEST_CASE("ADSR loop: note-off stops the loop and the envelope goes idle", "[env][adsr][loop]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.005f);
    env.setDecay(0.02f);
    env.setSustain(0.0f);
    env.setRelease(0.05f);
    env.setLoop(true);
    env.noteOn();
    // Gate off mid-way through the second decay: attack 5 ms, decay to its
    // −60 dB turn 20 ms (→ 25 ms), second attack from 0.001 ≈ 5 ms (→ 30 ms
    // peak), then 7 ms of decay: level ≈ e^(−6.9078·7/20) ≈ 0.09 at 37 ms.
    float last = 0.0f;
    for (int n = 0; n < static_cast<int>(0.037f * kSampleRate); ++n) last = env.process();
    REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Decay);
    env.noteOff();
    const float first = env.process();
    // Release starts from the current level: the first release sample is
    // last·releaseCoef, releaseCoef = exp(−6.9078 / (0.05·sr)) ≥ 0.9968, so
    // it moves by at most (1 − 0.9968)·last.
    REQUIRE(first <= last);
    REQUIRE(last - first <= (1.0f - std::exp(-6.9078f / (0.05f * kSampleRate))) * last + 1e-7f);
    // Idle within 10× the release time (file header: by then the level is
    // far below the 1e-5 flush threshold); the loop never re-enters attack.
    bool idle = false;
    float prev = first;
    for (int n = 0; n < static_cast<int>(0.5f * kSampleRate); ++n)
    {
        const float v = env.process();
        REQUIRE(v <= prev); // monotonic release, no loop turn
        prev = v;
        if (!env.isActive()) { idle = true; break; }
    }
    REQUIRE(idle);
}

TEST_CASE("ADSR loop: off restores the held sustain; sustain 1 holds 1", "[env][adsr][loop]")
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.0f);
    env.setDecay(0.01f);
    env.setSustain(0.5f);
    env.setLoop(true);
    env.noteOn();
    for (int n = 0; n < 2000; ++n) env.process();
    env.setLoop(false);
    // Decay to sustain: 1e-4 floor at (1 − S)·c^k < 1e-4 → k = D·ln(5000)/6.9078
    // = 541 samples at D = 441; 2000 samples cover any position in a cycle.
    for (int n = 0; n < 2000; ++n) env.process();
    REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Sustain);
    REQUIRE(env.process() == 0.5f);

    ideath::AdsrEnvelope full;
    full.prepare(kSampleRate);
    full.setAttack(0.001f);
    full.setDecay(0.01f);
    full.setSustain(1.0f);
    full.setLoop(true);
    full.noteOn();
    for (int n = 0; n < 200; ++n) full.process(); // past the 44-sample attack
    for (int n = 0; n < 2000; ++n) REQUIRE(full.process() == 1.0f);
}

TEST_CASE("ADSR loop: a curved loop is continuous at the turn", "[env][adsr][loop]")
{
    // Curve +1 → exponent 2.  The looped attack's output is
    // L + (1 − L)·u², u = (level − L)/(1 − L) rising by r/(1 − L) per sample
    // (r = 1/A), so its slope is ≤ 2·r per sample; the decay step is
    // (1 − S)·(1 − c) ≤ (1 − S)·6.9078/D.  A turn without normalisation
    // would jump from L to L² (0.2 → 0.04 here).
    const float attackSec = 0.01f, decaySec = 0.05f, sustain = 0.2f;
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(attackSec);
    env.setDecay(decaySec);
    env.setSustain(sustain);
    env.setCurve(1.0f);
    env.setLoop(true);
    env.noteOn();
    const float r = 1.0f / (attackSec * kSampleRate);
    const float decayStep = (1.0f - sustain) * 6.9078f / (decaySec * kSampleRate);
    const float bound = std::max(2.0f * r, decayStep) + 1e-6f; // + float rounding of the formula
    float prev = env.process();
    for (int n = 0; n < static_cast<int>(kSampleRate); ++n)
    {
        const float v = env.process();
        REQUIRE(std::abs(v - prev) <= bound);
        prev = v;
    }
}

namespace {

/// The plain ADSR as it was before the loop option, transcribed (state
/// machine, retrigger fade, curve shaping) so "loop off" is checked against
/// the old arithmetic rather than against the new code.  One change since:
/// at curve < 0 a fade ends on its output, not on the level behind it.
struct PlainAdsr
{
    enum class Stage { Idle, Retrigger, Attack, Decay, Sustain, Release };
    float level = 0.0f, attackRate = 0.0f, decayCoef = 0.0f, sustain = 1.0f;
    float releaseCoef = 0.0f, retriggerCoef = 0.0f, exponent = 1.0f, curve = 0.0f;
    float releaseStart = 0.0f;
    Stage stage = Stage::Idle;

    static float coef(float t, float sr) { return std::exp(-6.9078f / std::max(1.0f, t * sr)); }
    PlainAdsr(float sr, float a, float d, float s, float r, float c)
    {
        retriggerCoef = std::exp(-6.9078f / std::max(1.0f, 0.001f * sr));
        attackRate = 1.0f / std::max(1.0f, a * sr);
        decayCoef = coef(d, sr);
        sustain = s;
        releaseCoef = coef(r, sr);
        curve = c;
        exponent = std::pow(2.0f, c);
    }
    void noteOn()
    {
        if (stage != Stage::Idle && level > 0.001f)
        {
            if (stage != Stage::Release) releaseStart = level;
            stage = Stage::Retrigger;
        }
        else
            stage = Stage::Attack;
    }
    void noteOff()
    {
        if (stage != Stage::Idle)
        {
            releaseStart = level;
            stage = Stage::Release;
        }
    }
    float process()
    {
        switch (stage)
        {
            case Stage::Retrigger:
                level *= retriggerCoef;
                if ((curve < 0.0f ? bentFall() : level) < 0.001f) { level = 0.0f; stage = Stage::Attack; }
                break;
            case Stage::Attack:
                level += attackRate;
                if (level >= 1.0f) { level = 1.0f; stage = Stage::Decay; }
                break;
            case Stage::Decay:
            {
                const float diff = level - sustain;
                if (diff < 1e-4f) { level = sustain; stage = Stage::Sustain; }
                else level = sustain + diff * decayCoef;
                break;
            }
            case Stage::Sustain: level = sustain; break;
            case Stage::Release:
                if ((curve < 0.0f ? bentFall() : level) < 1e-5f) { level = 0.0f; stage = Stage::Idle; }
                else level *= releaseCoef;
                break;
            case Stage::Idle: level = 0.0f; break;
        }
        if (curve == 0.0f) return level;
        if (stage == Stage::Attack) return std::pow(level, exponent);
        if ((stage == Stage::Release || stage == Stage::Retrigger) && releaseStart > 0.0f)
            return bentFall();
        return level;
    }
    float bentFall() const { return releaseStart * std::pow(level / releaseStart, exponent); }
};

} // namespace

TEST_CASE("ADSR loop: loop off is bit-identical to the plain envelope", "[env][adsr][loop]")
{
    // Against the transcribed pre-loop envelope, with and without a curve,
    // over note-off, release retrigger, sustain retrigger and idle restart;
    // one copy toggles the loop on and off first (it must leave no trace).
    for (float curve : { 0.0f, 0.5f, -0.7f })
        for (bool toggled : { false, true })
        {
            ideath::AdsrEnvelope env;
            env.prepare(kSampleRate);
            env.setAttack(0.003f);
            env.setDecay(0.02f);
            env.setSustain(0.4f);
            env.setRelease(0.03f);
            env.setCurve(curve);
            if (toggled)
            {
                env.setLoop(true);
                env.setLoop(false);
            }
            PlainAdsr ref(kSampleRate, 0.003f, 0.02f, 0.4f, 0.03f, curve);
            env.noteOn();
            ref.noteOn();
            for (int n = 0; n < 40000; ++n)
            {
                if (n == 9000) { env.noteOff(); ref.noteOff(); }
                if (n == 9100 || n == 14000) { env.noteOn(); ref.noteOn(); }
                if (n == 20000) { env.noteOff(); ref.noteOff(); }
                if (n == 35000) { env.noteOn(); ref.noteOn(); }
                REQUIRE(env.process() == ref.process());
            }
        }
}

// ---------------------------------------------------------------------------
// Times are kept in seconds across prepare()
// ---------------------------------------------------------------------------
// A time set before prepare() at another rate must give the same envelope
// as the same time set after it: prepare() re-derives the per-sample
// coefficients from the stored seconds with the setter's own arithmetic, so
// the twins agree bit for bit (any coefficient kept from 44.1 kHz would
// stretch every segment by 48 000 / 44 100).

static bool sameBits(float a, float b) { return std::memcmp(&a, &b, sizeof a) == 0; }

TEST_CASE("DecayEnvelope: decay time survives prepare at a new rate", "[env]")
{
    ideath::DecayEnvelope a, b;
    a.prepare(kSampleRate);
    a.setDecay(0.3f);
    a.prepare(48000.0f);
    b.prepare(48000.0f);
    b.setDecay(0.3f);
    a.trigger(1.0f);
    b.trigger(1.0f);
    for (int i = 0; i < 48000; ++i)
        REQUIRE(sameBits(a.process(), b.process()));
}

TEST_CASE("AdsrEnvelope: times survive prepare at a new rate", "[env]")
{
    ideath::AdsrEnvelope a, b;
    auto configure = [](ideath::AdsrEnvelope& e) {
        e.setAttack(0.05f); e.setDecay(0.2f); e.setSustain(0.4f); e.setRelease(0.3f);
    };
    a.prepare(kSampleRate);
    configure(a);
    a.prepare(48000.0f);
    b.prepare(48000.0f);
    configure(b);
    a.noteOn();
    b.noteOn();
    for (int i = 0; i < 48000; ++i)
    {
        if (i == 24000) { a.noteOff(); b.noteOff(); }
        REQUIRE(sameBits(a.process(), b.process()));
    }
}

TEST_CASE("AREnvelope: times survive prepare at a new rate", "[env]")
{
    ideath::AREnvelope a, b;
    a.prepare(kSampleRate);
    a.setAttack(0.05f); a.setRelease(0.3f);
    a.prepare(48000.0f);
    b.prepare(48000.0f);
    b.setAttack(0.05f); b.setRelease(0.3f);
    a.noteOn();
    b.noteOn();
    for (int i = 0; i < 48000; ++i)
    {
        if (i == 24000) { a.noteOff(); b.noteOff(); }
        REQUIRE(sameBits(a.process(), b.process()));
    }
}

TEST_CASE("AdsrEnvelope: defaults are unchanged by prepare", "[env]")
{
    // With no time set, the default coefficients stay as they were (no
    // setter arithmetic is applied): a twin prepared twice matches one
    // prepared once, bit for bit.
    ideath::AdsrEnvelope a, b;
    a.prepare(kSampleRate);
    a.prepare(48000.0f);
    b.prepare(48000.0f);
    a.noteOn();
    b.noteOn();
    for (int i = 0; i < 4800; ++i)
        REQUIRE(sameBits(a.process(), b.process()));
}

// ---------------------------------------------------------------------------
// Curved segments left before they end
// ---------------------------------------------------------------------------

namespace {

ideath::AdsrEnvelope curvedEnvelope(float curve)
{
    ideath::AdsrEnvelope env;
    env.prepare(kSampleRate);
    env.setAttack(0.1f);
    env.setDecay(0.05f);
    env.setSustain(0.6f);
    env.setRelease(0.1f);
    env.setCurve(curve);
    return env;
}

// A segment that starts from the output `v` falls by coef^exponent a sample,
// exponent = 2^curve, coef = exp(−6.9078 / samples) (see the top of the file).
float firstFallingSample(float v, float curve, float samples)
{
    return v * std::exp(-6.9078f / samples * std::pow(2.0f, curve));
}

// The level, the ratio to the start level, its pow() and the product round
// once each, and so do exp() and pow() here: about 8 × 2^-24 on values ≤ 1.
constexpr float kFallTol = 8.0f * 5.97e-8f;

constexpr float kCurves[] = { -1.0f, -0.5f, 0.0f, 0.5f, 1.0f };

} // namespace

TEST_CASE("ADSR: a note-off or note-on during a curved attack does not jump", "[env][adsr][curve]")
{
    // The attack puts out pow(level, exponent); the release (4410 samples)
    // and the retrigger fade (44.1 samples) must start from that output, not
    // from the linear level behind it (0.25 apart at curve ±1).
    for (float curve : kCurves)
        for (int samples : { 100, 1100, 2200, 4000 })
            for (bool off : { true, false })
            {
                auto env = curvedEnvelope(curve);
                env.noteOn();
                float before = 0.0f;
                for (int i = 0; i < samples; ++i) before = env.process();
                REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Attack);
                if (off) env.noteOff(); else env.noteOn();
                const float after = env.process();
                INFO("curve " << curve << ", sample " << samples << ", off " << off);
                if (!off && before <= 0.001f)
                {
                    // Already under the fade's floor (curve 1 at sample 100):
                    // the attack starts over from 0, a step of at most 0.001.
                    CHECK(std::fabs(after - before) <= 0.001f);
                    continue;
                }
                CHECK_THAT(after, WithinAbs(
                    firstFallingSample(before, curve, off ? 4410.0f : 44.1f), kFallTol));
            }
}

TEST_CASE("ADSR: a note-off during a curved looped attack does not jump", "[env][adsr][curve][loop]")
{
    for (float curve : kCurves)
    {
        auto env = curvedEnvelope(curve);
        env.setLoop(true);
        env.noteOn();
        // First cycle: 4410 attack + 2205 decay samples; 800 more are about
        // half way up the second attack, (1 − 0.6)·4410 = 1764 samples long.
        float before = 0.0f;
        for (int i = 0; i < 4410 + 2205 + 800; ++i) before = env.process();
        REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Attack);
        env.noteOff();
        INFO("curve " << curve);
        CHECK_THAT(env.process(), WithinAbs(firstFallingSample(before, curve, 4410.0f), kFallTol));
    }
}

TEST_CASE("ADSR: a note-off during a curved retrigger fade does not jump", "[env][adsr][curve]")
{
    for (float curve : kCurves)
    {
        auto env = curvedEnvelope(curve);
        env.noteOn();
        for (int i = 0; i < 8820; ++i) env.process();
        env.noteOn();
        float before = 0.0f;
        for (int i = 0; i < 10; ++i) before = env.process();
        REQUIRE(env.getStage() == ideath::AdsrEnvelope::Stage::Retrigger);
        env.noteOff();
        INFO("curve " << curve);
        CHECK_THAT(env.process(), WithinAbs(firstFallingSample(before, curve, 4410.0f), kFallTol));
    }
}

TEST_CASE("ADSR: a repeated note-off or note-on leaves the fade in progress alone", "[env][adsr][curve]")
{
    // The second event asks for what is already happening, so the output is
    // the one without it, bit for bit.
    for (float curve : kCurves)
        for (bool off : { true, false })
        {
            auto once = curvedEnvelope(curve), twice = curvedEnvelope(curve);
            const auto event = [off](ideath::AdsrEnvelope& e) { if (off) e.noteOff(); else e.noteOn(); };
            for (auto* e : { &once, &twice })
            {
                e->noteOn();
                for (int i = 0; i < 8820; ++i) e->process();
                event(*e);
                for (int i = 0; i < 10; ++i) e->process();
            }
            event(twice);
            INFO("curve " << curve << ", off " << off);
            bool same = true;
            for (int i = 0; i < 20000; ++i)
                same = same && once.process() == twice.process();
            CHECK(same);
        }
}

TEST_CASE("ADSR: curved fades run down to their thresholds", "[env][adsr][curve]")
{
    // The output, not only the level behind it, has to be below 1e-5 when a
    // release ends and below 0.001 when a retrigger fade does: at curve −1
    // the output is ≈ the square root of the level, which leaves steps of
    // 0.6^½·(1e-5)^½ = 0.0024 and 0.6^½·0.001^½ = 0.024 to 0.
    for (float curve : kCurves)
    {
        auto env = curvedEnvelope(curve);
        env.noteOn();
        for (int i = 0; i < 8820; ++i) env.process();

        // The fade's last sample above 0 is at most one step of its fall
        // above the threshold.
        env.noteOn();
        float last = 1.0f, x = 1.0f;
        while ((x = env.process()) > 0.0f && env.getStage() == ideath::AdsrEnvelope::Stage::Retrigger) last = x;
        INFO("curve " << curve);
        CHECK(last <= 0.001f * std::exp(6.9078f / 44.1f * std::pow(2.0f, curve)) + kFallTol);

        for (int i = 0; i < 8820; ++i) env.process();
        env.noteOff();
        last = 1.0f;
        // −100 dB at half the exponent: 2 · (5/3) · 4410 = 14700 samples.
        for (int i = 0; i < 15000 && (x = env.process()) > 0.0f; ++i) last = x;
        CHECK(x == 0.0f);
        CHECK(last < 1e-5f);
        CHECK_FALSE(env.isActive());
    }
}

TEST_CASE("ADSR: a note-on at the end of a curved release does not jump", "[env][adsr][curve]")
{
    // Every point of the last stretch of a release, from both sides of the
    // 0.001 where a note-on stops fading: from there the attack goes on from
    // the output.  Largest steps: the fade's first sample from ≤ 0.002
    // (0.002·(1 − 0.8550^2) = 5.4e-4), its end (≤ 0.001/0.8550^2 = 0.00137
    // to 0), and an attack of 1 s from an output v at curve −1:
    // √(v² + 1/44100) − v ≤ 0.0048 at v = 0.
    for (float curve : kCurves)
        for (int extra = 0; extra < 3000; extra += 50)
        {
            auto env = curvedEnvelope(curve);
            env.setSustain(0.01f);
            env.setAttack(0.01f);
            env.noteOn();
            for (int i = 0; i < 8820; ++i) env.process();
            env.noteOff();
            float prev = 1.0f;
            while (prev > 0.002f) prev = env.process();
            for (int i = 0; i < extra; ++i) prev = env.process();
            env.setAttack(1.0f);
            env.noteOn();
            float maxStep = 0.0f;
            for (int i = 0; i < 200; ++i)
            {
                const float x = env.process();
                maxStep = std::max(maxStep, std::fabs(x - prev));
                prev = x;
            }
            INFO("curve " << curve << ", extra " << extra);
            CHECK(maxStep <= 0.0048f);
        }
}
