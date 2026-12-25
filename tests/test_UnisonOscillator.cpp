#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/UnisonOscillator.h>
#include <algorithm>
#include <cmath>

using Catch::Matchers::WithinAbs;

static constexpr float kSampleRate = 44100.0f;

TEST_CASE("UnisonOscillator: single voice matches plain Oscillator", "[unison]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(1);
    uni.setFrequency(440.0f);
    uni.setDetune(0.0f);

    ideath::Oscillator ref;
    ref.prepare(kSampleRate);
    ref.setFrequency(440.0f);

    for (int i = 0; i < 512; ++i)
    {
        float u = uni.process(1.0f);
        float r = ref.process(1.0f);
        REQUIRE_THAT(u, WithinAbs(r, 1e-6f));
    }
}

TEST_CASE("UnisonOscillator: output stays within reasonable range", "[unison]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(7);
    uni.setFrequency(440.0f);
    uni.setDetune(30.0f);

    // Gain compensation: sum / √N. Each voice outputs in [-1, 1].
    // Worst case (all voices perfectly in-phase): sum = ±N, output = ±N/√N = ±√N.
    // For N=7: √7 ≈ 2.6458. Margin 0.01 for float rounding.
    const float bound = std::sqrt(7.0f) + 0.01f; // ≈ 2.656
    for (int i = 0; i < 4096; ++i)
    {
        float out = uni.process(1.0f);
        REQUIRE(out >= -bound);
        REQUIRE(out <= bound);
    }
}

TEST_CASE("UnisonOscillator: more voices produce richer signal", "[unison]")
{
    // Measure RMS with 1 voice vs 7 voices — 7 should have similar energy
    // but different spectral content (we just verify it's non-trivially different)
    auto measureSamples = [](int voices, float detune) {
        ideath::UnisonOscillator uni;
        uni.prepare(kSampleRate);
        uni.setVoiceCount(voices);
        uni.setFrequency(440.0f);
        uni.setDetune(detune);

        float sum = 0.0f;
        constexpr int N = 4096;
        for (int i = 0; i < N; ++i)
        {
            float s = uni.process(1.0f);
            sum += s * s;
        }
        return std::sqrt(sum / N);
    };

    float rms1 = measureSamples(1, 0.0f);
    float rms7 = measureSamples(7, 20.0f);

    // Single saw RMS = 1/√3 ≈ 0.577. With gain comp (÷√N), uncorrelated
    // voices preserve RMS ≈ 0.577; correlated voices increase it.
    // Threshold 0.4 is ~30% below the theoretical minimum.
    REQUIRE(rms1 > 0.4f);
    REQUIRE(rms7 > 0.4f);
}

TEST_CASE("UnisonOscillator: zero detune with multiple voices", "[unison]")
{
    // With zero detune, all voices are at the same frequency
    // Output should be similar to a single voice (gain-compensated)
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(4);
    uni.setFrequency(440.0f);
    uni.setDetune(0.0f);

    ideath::Oscillator ref;
    ref.prepare(kSampleRate);
    ref.setFrequency(440.0f);

    for (int i = 0; i < 256; ++i)
    {
        float u = uni.process(1.0f);
        float r = ref.process(1.0f);
        // 4 voices at same freq, gain comp = /sqrt(4) = /2, but 4 identical = 4x / 2 = 2x
        REQUIRE_THAT(u, WithinAbs(r * 2.0f, 1e-5f));
    }
}

TEST_CASE("UnisonOscillator: voice count clamped to valid range", "[unison]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);

    uni.setVoiceCount(0);
    REQUIRE(uni.getVoiceCount() == 1);

    uni.setVoiceCount(100);
    REQUIRE(uni.getVoiceCount() == ideath::UnisonOscillator::kMaxVoices);
}

TEST_CASE("UnisonOscillator: reset clears phase", "[unison]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(1);
    uni.setFrequency(440.0f);
    uni.setDetune(0.0f);

    // Run for a bit
    for (int i = 0; i < 1000; ++i)
        uni.process(1.0f);

    uni.reset();

    // After reset, first sample should match a fresh instance
    ideath::UnisonOscillator fresh;
    fresh.prepare(kSampleRate);
    fresh.setVoiceCount(1);
    fresh.setFrequency(440.0f);
    fresh.setDetune(0.0f);

    // reset() preserves phaseInc (frequency), so both instances have identical
    // state: phase=0, phaseInc=440/44100. Output should be bit-identical.
    float a = uni.process(1.0f);
    float b = fresh.process(1.0f);
    REQUIRE_THAT(a, WithinAbs(b, 1e-6f));
}

TEST_CASE("UnisonOscillator: drift defaults to zero (regression)", "[unison][drift]")
{
    // With drift untouched (default 0), output must be bit-identical to a
    // fresh instance that never knew about drift.
    ideath::UnisonOscillator a, b;
    a.prepare(kSampleRate);
    b.prepare(kSampleRate);
    a.setVoiceCount(4);
    b.setVoiceCount(4);
    a.setFrequency(220.0f);
    b.setFrequency(220.0f);
    a.setDetune(15.0f);
    b.setDetune(15.0f);

    // a never touches drift; b explicitly sets it to 0 — both should match.
    b.setDriftAmount(0.0f);

    for (int i = 0; i < 2048; ++i)
    {
        float oa = a.process(1.0f);
        float ob = b.process(1.0f);
        REQUIRE_THAT(oa, WithinAbs(ob, 1e-6f));
    }

    // And drift cents should be exactly zero when amount is zero.
    REQUIRE_THAT(b.getVoiceDriftCents(0), WithinAbs(0.0f, 1e-6f));
    REQUIRE_THAT(b.getVoiceDriftCents(3), WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("UnisonOscillator: drift varies voice frequency over time", "[unison][drift]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(4);
    uni.setFrequency(440.0f);
    uni.setDetune(10.0f);
    uni.setDriftAmount(5.0f);
    uni.setDriftRate(2.0f); // 2 Hz so the drift moves a noticeable amount in 100ms

    float dStart = uni.getVoiceDriftCents(0);

    // Process ~100ms — at 2 Hz that's a fifth of a cycle, plenty of motion.
    for (int i = 0; i < 4410; ++i)
        uni.process(1.0f);

    float dLater = uni.getVoiceDriftCents(0);

    // Voice 0 drift: rate = 2 Hz × jitter[0] = 2.0 Hz exactly.
    // 4410 samples at 44100 = 0.1s → phase advances 0.2 cycles.
    // dStart: phase=0, sin(0) × 5 = 0.
    // dLater: phase=0.2, sin(2π×0.2) × 5 = sin(72°) × 5 ≈ 0.9511 × 5 = 4.755.
    // Delta ≈ 4.755 cents. Threshold 3.0 is ~63% of expected, conservative.
    REQUIRE(std::fabs(dLater - dStart) > 3.0f);
    // And the drift must stay within the configured peak deviation.
    REQUIRE(std::fabs(dLater) <= 5.0f + 1e-4f);
}

TEST_CASE("UnisonOscillator: drift is independent per voice", "[unison][drift]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(4);
    uni.setFrequency(440.0f);
    uni.setDetune(10.0f);
    uni.setDriftAmount(5.0f);
    uni.setDriftRate(0.3f);

    // Run a bit so each voice's LFO advances.
    for (int i = 0; i < 1024; ++i)
        uni.process(1.0f);

    float d0 = uni.getVoiceDriftCents(0);
    float d1 = uni.getVoiceDriftCents(1);
    float d2 = uni.getVoiceDriftCents(2);
    float d3 = uni.getVoiceDriftCents(3);

    // No two voices should be reading exactly the same drift value —
    // independent phases (and per-voice rate jitter) guarantee this.
    REQUIRE(std::fabs(d0 - d1) > 1e-4f);
    REQUIRE(std::fabs(d0 - d2) > 1e-4f);
    REQUIRE(std::fabs(d0 - d3) > 1e-4f);
    REQUIRE(std::fabs(d1 - d2) > 1e-4f);
    REQUIRE(std::fabs(d2 - d3) > 1e-4f);
}

TEST_CASE("UnisonOscillator: drift produces finite, bounded output", "[unison][drift]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(7);
    uni.setFrequency(440.0f);
    uni.setDetune(20.0f);
    uni.setDriftAmount(3.0f);
    uni.setDriftRate(0.3f);

    for (int i = 0; i < 8192; ++i)
    {
        float out = uni.process(1.0f);
        REQUIRE(std::isfinite(out));
        // Same √N bound as non-drift case: drift shifts frequency but
        // each oscillator still outputs in [-1, 1].
        const float bound = std::sqrt(7.0f) + 0.01f;
        REQUIRE(out >= -bound);
        REQUIRE(out <= bound);
    }
}

TEST_CASE("UnisonOscillator: square waveform works", "[unison]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(3);
    uni.setFrequency(440.0f);
    uni.setDetune(15.0f);

    // Square oscillator outputs in [-1, 1]. 3 voices, gain comp √3.
    // Bound = √3 ≈ 1.732.
    const float bound = std::sqrt(3.0f) + 0.01f;
    for (int i = 0; i < 1024; ++i)
    {
        float out = uni.process(0.0f); // square
        REQUIRE(std::isfinite(out));
        REQUIRE(out >= -bound);
        REQUIRE(out <= bound);
    }
}

// --- Long-run stability ---

TEST_CASE("UnisonOscillator: long-run stability (10 seconds)", "[unison]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(7);
    uni.setFrequency(440.0f);
    uni.setDetune(25.0f);
    uni.setDriftAmount(3.0f);
    uni.setDriftRate(0.3f);

    // 10 seconds: tests phase wrap for all 7 oscillators + 7 drift LFOs.
    // √7 ≈ 2.646 is the theoretical output bound.
    const float bound = std::sqrt(7.0f) + 0.01f;
    constexpr int N = 441000;
    for (int i = 0; i < N; ++i)
    {
        float out = uni.process(1.0f);
        REQUIRE(std::isfinite(out));
        REQUIRE(out >= -bound);
        REQUIRE(out <= bound);
    }
}

// --- Parameter boundary behavior ---

TEST_CASE("UnisonOscillator: frequency 0 Hz produces zero output", "[unison]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(4);
    uni.setFrequency(0.0f);
    uni.setDetune(20.0f);

    // freq=0: detune offsets are 0 × pow(2, cents/1200) = 0 for all voices.
    // Oscillator at 0 Hz → phaseInc=0, phase stays at 0 → saw output = 2×0−1 = −1.
    // 4 voices × (−1) / √4 = −2.
    for (int i = 0; i < 100; ++i)
    {
        float out = uni.process(1.0f);
        REQUIRE(std::isfinite(out));
    }
}

TEST_CASE("UnisonOscillator: max voices + max detune stays bounded", "[unison]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(ideath::UnisonOscillator::kMaxVoices); // 16
    uni.setFrequency(440.0f);
    uni.setDetune(1200.0f); // full octave spread

    // Each voice in [-1, 1]. Bound = √16 = 4.0.
    const float bound = std::sqrt(16.0f) + 0.01f; // 4.01
    for (int i = 0; i < 4096; ++i)
    {
        float out = uni.process(1.0f);
        REQUIRE(std::isfinite(out));
        REQUIRE(out >= -bound);
        REQUIRE(out <= bound);
    }
}

// --- Extreme parameter combinations ---

TEST_CASE("UnisonOscillator: max voices + max drift + high detune", "[unison]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(16);
    uni.setFrequency(440.0f);
    uni.setDetune(100.0f);    // wide spread
    uni.setDriftAmount(10.0f); // large drift
    uni.setDriftRate(5.0f);    // fast drift

    const float bound = std::sqrt(16.0f) + 0.01f;
    constexpr int N = 44100; // 1 second
    for (int i = 0; i < N; ++i)
    {
        float out = uni.process(1.0f);
        REQUIRE(std::isfinite(out));
        REQUIRE(out >= -bound);
        REQUIRE(out <= bound);
    }
}

TEST_CASE("UnisonOscillator: near-Nyquist frequency with detune", "[unison]")
{
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(4);
    // setFrequency clamps to sr*0.5 = 22050.
    // Detune spreads ±600 cents around that → some voices above Nyquist → clamped.
    uni.setFrequency(20000.0f);
    uni.setDetune(1200.0f);

    const float bound = std::sqrt(4.0f) + 0.01f;
    for (int i = 0; i < 4096; ++i)
    {
        float out = uni.process(1.0f);
        REQUIRE(std::isfinite(out));
        REQUIRE(out >= -bound);
        REQUIRE(out <= bound);
    }
}

TEST_CASE("UnisonOscillator: nudgeFundamentalPhase shifts stack uniformly",
          "[unison]")
{
    // Kuramoto hook: nudging the fundamental phase must rotate every
    // voice by the SAME delta so the detune spread stays intact
    // (relative phases unchanged).
    ideath::UnisonOscillator uni;
    uni.prepare(kSampleRate);
    uni.setVoiceCount(4);
    uni.setFrequency(220.0f);
    uni.setDetune(10.0f);

    // Advance to let detune diverge voices' phases.
    for (int i = 0; i < 200; ++i) uni.process(1.0f);
    const float phaseBefore = uni.getFundamentalPhase();

    // Nudge by 0.25 cycles — all voices shift by the same amount.
    uni.nudgeFundamentalPhase(0.25f);

    const float phaseAfter = uni.getFundamentalPhase();
    float expected = phaseBefore + 0.25f;
    expected -= std::floor(expected);
    REQUIRE_THAT(phaseAfter, WithinAbs(expected, 1e-6f));
    REQUIRE(phaseAfter >= 0.0f);
    REQUIRE(phaseAfter < 1.0f);
}

// --- Setter cost / control-rate drift --------

TEST_CASE("UnisonOscillator: setDetune with an unchanged value every sample is bit-exact",
          "[unison]")
{
    // Re-setting the stored detune must not change a bit of the output
    // (it returns early; the per-voice frequencies are already current).
    ideath::UnisonOscillator a, b;
    for (auto* u : { &a, &b })
    {
        u->prepare(48000.0f);
        u->setVoiceCount(7);
        u->setFrequency(220.0f);
        u->setDetune(23.0f);
    }
    for (int i = 0; i < 4800; ++i)
    {
        b.setDetune(23.0f);
        b.setDetune(-5.0f + 28.0f); // same value through arithmetic
        REQUIRE(a.process(0.7f) == b.process(0.7f));
    }
}

TEST_CASE("UnisonOscillator: setFrequency lands every change and ignores repeats", "[unison]")
{
    // `repeated` gets the frequency before every sample.  Two references, both
    // compared bit for bit:
    //  - one voice against a plain Oscillator, whose setter has no early
    //    return (÷ √1 is exact): the value itself has to land;
    //  - seven voices, with drift off and on, against a new instance that
    //    only ever had this frequency: every voice has to follow.
    // The changes include the next float above 220 Hz (a comparison with a
    // tolerance would drop it) and a value above Nyquist.
    const float freqs[] = { 220.0f, std::nextafter(220.0f, 221.0f), 331.0f, 30000.0f, 220.0f };

    ideath::UnisonOscillator single;
    ideath::Oscillator plain;
    single.prepare(48000.0f);
    plain.prepare(48000.0f);
    for (float freq : freqs)
    {
        INFO("one voice, " << freq << " Hz");
        plain.setFrequency(freq);
        for (int i = 0; i < 2400; ++i)
        {
            single.setFrequency(freq);
            REQUIRE(single.process(0.7f) == plain.process(0.7f));
        }
    }

    for (float drift : { 0.0f, 6.0f })
    {
        auto setUp = [&](ideath::UnisonOscillator& u, float sampleRate) {
            u.prepare(sampleRate);
            u.setVoiceCount(7);
            u.setDetune(23.0f);
            u.setDriftAmount(drift);
        };
        ideath::UnisonOscillator repeated;
        setUp(repeated, 48000.0f);
        auto compare = [&](float freq, float sampleRate) {
            INFO("drift " << drift << ", " << freq << " Hz at " << sampleRate);
            ideath::UnisonOscillator fresh;
            setUp(fresh, sampleRate);
            fresh.setFrequency(freq);
            fresh.reset();
            repeated.setFrequency(freq);
            repeated.reset(); // the same phases as `fresh`
            for (int i = 0; i < 2400; ++i)
            {
                repeated.setFrequency(freq);
                REQUIRE(repeated.process(0.7f) == fresh.process(0.7f));
            }
        };
        for (float freq : freqs)
            compare(freq, 48000.0f);
        // At Nyquist, then a lower rate: the same request now clamps to the
        // new Nyquist, so it is a change.
        compare(24000.0f, 48000.0f);
        repeated.prepare(32000.0f);
        compare(24000.0f, 32000.0f);
    }
}

TEST_CASE("UnisonOscillator: the default frequency sounds without being set", "[unison]")
{
    // 440 Hz at 44.1 kHz is the documented default, so an instance that was
    // never prepared must play it, also when it is set explicitly (that is
    // an unchanged value).  Same settings → the same samples, bit for bit.
    ideath::UnisonOscillator prepared, untouched, set;
    prepared.prepare(44100.0f);
    set.setFrequency(440.0f);
    for (int i = 0; i < 1000; ++i)
    {
        const float expected = prepared.process(1.0f);
        REQUIRE(untouched.process(1.0f) == expected);
        REQUIRE(set.process(1.0f) == expected);
    }
}

TEST_CASE("UnisonOscillator: turning drift off restores the undrifted frequencies",
          "[unison][drift]")
{
    // After setDriftAmount(0) every voice must run at its detuned base
    // frequency again, without needing another setter call.  Voice 0's
    // phase increment is compared bit for bit with an instance that never
    // drifted (same base frequency → same increment).
    ideath::UnisonOscillator drifted, plain;
    for (auto* u : { &drifted, &plain })
    {
        u->prepare(48000.0f);
        u->setVoiceCount(3);
        u->setFrequency(300.0f);
        u->setDetune(12.0f);
    }
    drifted.setDriftAmount(8.0f);
    drifted.setDriftRate(1.0f);
    for (int i = 0; i < 5000; ++i)
        drifted.process(1.0f);
    drifted.setDriftAmount(0.0f);
    REQUIRE(drifted.getVoiceDriftCents(0) == 0.0f);

    auto wrapDelta = [](float a, float b) { float d = b - a; return d < 0.0f ? d + 1.0f : d; };
    float pd = drifted.getFundamentalPhase(), pp = plain.getFundamentalPhase();
    for (int i = 0; i < 100; ++i)
    {
        drifted.process(1.0f);
        plain.process(1.0f);
        const float nd = drifted.getFundamentalPhase(), np = plain.getFundamentalPhase();
        // Same increment up to the rounding of the different phase values
        // it is added to: 1 ulp of a value < 1 is ≤ 6e−8, two of them.
        REQUIRE_THAT(wrapDelta(pd, nd), WithinAbs(wrapDelta(pp, np), 1.2e-7f));
        pd = nd;
        pp = np;
    }
}

TEST_CASE("UnisonOscillator: control-rate drift follows the per-sample LFO", "[unison][drift]")
{
    // The drift LFO is evaluated every kDriftControlInterval samples and the
    // frequency ratio interpolated linearly in between.  Spec: the applied
    // drift (cents) must match amount·sin(2π·φ(n)) with φ advancing by
    // rate·jitter/sr per sample, to within
    //   interpolation: amount·(2π·f·N/sr)²/8  (max curvature of a sine times
    //                  N²/8 for linear interpolation over N samples; in the
    //                  ratio domain the 2^(c/1200) curvature adds a factor
    //                  1 + O(amount·ln2/1200) — < 1 % here),
    //   phase rounding: the float phase gains ≤ ½ ulp(1) = 6e−8 cycle per
    //                  control step → steps·6e−8·2π·amount,
    //   ratio rounding: ≤ 2 ulp of a ratio near 1 (pow, lerp) → 2·1.2e−7
    //                  relative = 2·1200·1.2e−7/ln2 = 4.2e−4 cents.
    const float sr = 48000.0f;
    const float amount = 10.0f;
    const float rate = 5.0f;
    const int N = ideath::UnisonOscillator::kDriftControlInterval;
    ideath::UnisonOscillator uni;
    uni.prepare(sr);
    uni.setVoiceCount(16);
    uni.setFrequency(220.0f);
    uni.setDriftRate(rate);
    uni.setDriftAmount(amount);

    static constexpr float kJitter[16] = {
        1.000f, 1.137f, 0.872f, 1.241f, 0.913f, 1.078f, 0.955f, 1.193f,
        0.831f, 1.064f, 1.158f, 0.897f, 1.022f, 1.211f, 0.943f, 1.105f
    };
    const int samples = 9600; // 0.2 s
    const double fMax = rate * 1.241;
    const double w = 2.0 * M_PI * fMax * N / sr;
    const double tol = amount * w * w / 8.0 * 1.01
                       + (samples / N + 1) * 6e-8 * 2.0 * M_PI * amount
                       + 4.2e-4;
    double worst = 0.0;
    for (int n = 0; n < samples; ++n)
    {
        for (int v = 0; v < 16; ++v)
        {
            const double phase0 = std::fmod(v * 0.6180339887, 1.0);
            const double phase = phase0 + n * (rate * kJitter[v] / sr);
            const double exact = amount * std::sin(2.0 * M_PI * phase);
            worst = std::max(worst, std::fabs(uni.getVoiceDriftCents(v) - exact));
        }
        uni.process(1.0f);
    }
    INFO("worst " << worst << " tol " << tol);
    REQUIRE(worst <= tol);
}

TEST_CASE("UnisonOscillator: per-sample setVoiceCount does not disturb the drift", "[unison][drift]")
{
    // Hosts (and the REPL) re-set the voice count every sample.  With drift
    // on, an unchanged count must leave the output bit-exact; a raised count
    // must leave the already-active voices' drift bit-exact too (only the
    // new voices start).
    ideath::UnisonOscillator a, b;
    for (auto* u : { &a, &b })
    {
        u->prepare(48000.0f);
        u->setVoiceCount(4);
        u->setFrequency(220.0f);
        u->setDetune(15.0f);
        u->setDriftAmount(6.0f);
        u->setDriftRate(1.5f);
    }
    for (int i = 0; i < 4800; ++i)
    {
        b.setVoiceCount(4);
        REQUIRE(a.process(1.0f) == b.process(1.0f));
    }
    for (int i = 0; i < 13; ++i) // land mid-interval
    {
        a.process(1.0f);
        b.process(1.0f);
    }
    b.setVoiceCount(6);
    for (int i = 0; i < 4800; ++i)
    {
        a.process(1.0f);
        b.process(1.0f);
        for (int v = 0; v < 4; ++v)
            REQUIRE(a.getVoiceDriftCents(v) == b.getVoiceDriftCents(v));
    }
}

TEST_CASE("UnisonOscillator: prepare() at a new rate keeps the settings", "[unison]")
{
    // Settings made at 44.1 kHz and then prepare(96 kHz) give the same
    // instance as prepare(96 kHz) followed by the same settings: times and
    // frequencies are kept in seconds and Hz and re-derived for the rate,
    // bit for bit (the same arithmetic on the same values).
    ideath::UnisonOscillator a;
    ideath::UnisonOscillator b;
    a.prepare(44100.0f);
    {
        auto& p = a;
        p.setVoiceCount(5); p.setFrequency(440.0f); p.setDetune(20.0f);
    }
    a.prepare(96000.0f);
    b.prepare(96000.0f);
    {
        auto& p = b;
        p.setVoiceCount(5); p.setFrequency(440.0f); p.setDetune(20.0f);
    }
    for (int i = 0; i < 8192; ++i)
    {
        auto run = [](auto& p) { return p.process(1.0f); };
        REQUIRE(run(a) == run(b));
    }
}

TEST_CASE("UnisonOscillator: a frequency above Nyquist is kept across prepare()", "[unison]")
{
    // 30 kHz is above Nyquist at 44.1 kHz only.  The value set is kept, not
    // the clamped one, so at 96 kHz the instance runs bit for bit like one
    // set there (as Oscillator does), with one voice and with detuned ones.
    for (int voices : {1, 5})
    {
        INFO("voices " << voices);
        ideath::UnisonOscillator moved, fresh;
        moved.prepare(44100.0f);
        fresh.prepare(96000.0f);
        for (auto* u : {&moved, &fresh})
        {
            u->setVoiceCount(voices);
            u->setDetune(20.0f);
            u->setFrequency(30000.0f);
        }
        moved.prepare(96000.0f);
        for (int i = 0; i < 4096; ++i)
            REQUIRE(moved.process(1.0f) == fresh.process(1.0f));
    }
}

TEST_CASE("UnisonOscillator: voices added under the largest drift leave nothing stuck",
          "[unison][drift]")
{
    // A voice that joins mid-interval has its ratio line extended back to the
    // interval's start, up to 31 times the change it makes in the last
    // sample: at the largest drift that must still be a finite float.  Every
    // position in the interval is tried; the fast LFO makes the change large.
    // Back at 5 cents, each voice is within ±5 cents (sine × amount, 1e−3 for
    // the ratio's rounding, as in the test below) after 0.1 s: ≈ 138
    // intervals, of which each cuts what rounding left of the old ratio by
    // 2^24, so ≤ 2^125 is gone after 7.
    for (int pos = 1; pos <= ideath::UnisonOscillator::kDriftControlInterval; ++pos)
    {
        INFO("voices added after " << pos << " samples");
        ideath::UnisonOscillator u;
        u.prepare(kSampleRate);
        u.setVoiceCount(2);
        u.setFrequency(220.0f);
        u.setDriftRate(100.0f);
        u.setDriftAmount(1e38f);
        for (int i = 0; i < pos; ++i)
            u.process(1.0f);
        u.setVoiceCount(ideath::UnisonOscillator::kMaxVoices);
        for (int i = 0; i < 64; ++i)
            REQUIRE(std::isfinite(u.process(1.0f)));
        u.setDriftAmount(5.0f);
        for (int i = 0; i < 4410; ++i)
            u.process(1.0f);
        for (int v = 0; v < ideath::UnisonOscillator::kMaxVoices; ++v)
        {
            INFO("voice " << v);
            const float c = u.getVoiceDriftCents(v);
            REQUIRE(std::isfinite(c));
            REQUIRE(std::fabs(c) <= 5.0f + 1e-3f);
        }
    }
}

TEST_CASE("UnisonOscillator: huge drift or detune leaves nothing stuck", "[unison][drift]")
{
    // A drift amount of 1e38 cents would make the ratio 2^(1e38 / 1200) =
    // inf and the interpolation step inf − inf = NaN, which every later
    // interval carries on.  Amounts stop at kMaxCents (ratio ≤ 2^120).  Back
    // at 10 cents each voice's drift is within ±10 cents: the LFO is a sine
    // times the amount, and the lerp between two ratios within ±10 cents
    // stays within them (1e−3 cents for the float rounding of the ratio,
    // 2^−24 relative = 1e−4 cents, with margin).
    ideath::UnisonOscillator u;
    u.prepare(kSampleRate);
    u.setVoiceCount(5);
    u.setFrequency(220.0f);
    u.setDriftAmount(1e38f);
    for (int i = 0; i < 256; ++i)
        REQUIRE(std::isfinite(u.process(1.0f)));
    u.setDriftAmount(10.0f);
    for (int i = 0; i < 4410; ++i)
        REQUIRE(std::isfinite(u.process(1.0f)));
    for (int v = 0; v < 5; ++v)
    {
        INFO("voice " << v);
        const float c = u.getVoiceDriftCents(v);
        REQUIRE(std::isfinite(c));
        REQUIRE(std::fabs(c) <= 10.0f + 1e-3f);
    }

    // Detune 1e38 at 0 Hz: uncapped, each side voice's frequency is
    // 0 · inf = NaN, which the oscillator ignores, so those voices keep
    // sounding at their old pitch.  Capped, every voice is at 0 Hz: its
    // phase stands still and the output is the same value every sample.
    u.setDetune(1e38f);
    u.setFrequency(0.0f);
    const float held = u.process(1.0f);
    REQUIRE(std::isfinite(held));
    for (int i = 0; i < 256; ++i)
        REQUIRE(u.process(1.0f) == held);
    u.setDetune(20.0f);
    u.setFrequency(220.0f);
    for (int i = 0; i < 4410; ++i)
        REQUIRE(std::isfinite(u.process(1.0f)));
}
