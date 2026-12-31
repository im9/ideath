#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/Biquad.h>
#include <ideath/TapeDelay.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <utility>
#include <vector>

using Catch::Matchers::WithinAbs;

static constexpr float kSampleRate = 44100.0f;

static float rms(const std::vector<float>& buf)
{
    double sum = 0.0;
    for (float s : buf)
        sum += static_cast<double>(s) * static_cast<double>(s);
    return static_cast<float>(std::sqrt(sum / static_cast<double>(buf.size())));
}

// Threshold derivations used throughout this file
// -----------------------------------------------
// TapeDelay pipeline (after Oct-2026 fix):
//   wow/flutter modulate delayTime → modulatedDelay ∈ [1, maxDelaySamples]
//   wet = readDelay(modulatedDelay)        // int-index + small-magnitude fraction
//   colored = hp(wet) → lp → tanh(·drive)  // tape coloring on PLAYBACK
//   buffer[writePos] = input + colored·fb + 1e-25f
//   return input·(1 − mix) + colored·mix
//
// Key bounds from this topology (|input| ≤ 1):
//   - tanh(·) ∈ [-1, 1], so colored ∈ [-1, 1] regardless of drive.
//   - With mix = 1 the output is `colored` → |out| ≤ 1 always.
//   - With mix = 0 the output is bit-exact `input`.
//
// Pre-delay silence (fb = 0, wow = flutter = 0): before the impulse
// emerges at call D, wet read from unwritten buffer slots returns 0.
// However, the tone filters add kAntiDenormal = 1e-25f to their states
// every sample, so HP/LP output of exact-zero input
// ramps up to ~1e-25 over a few calls. This is below float ULP of any
// audible signal but precludes bit-exact zero comparison. All "silent
// output" assertions below use 1e-20 absolute tolerance (5×10⁵ the
// anti-denormal scale, still −400 dB below audibility).
//
// Colored impulse at delay location (default HP 40 Hz, LP 8 kHz,
// Q = 0.707, drive = 1.5, fs = 44.1 kHz; the TPT filters have the RBJ
// designs' transfer functions): RBJ HP has b0 ≈ 1, RBJ LP has
// b0 = (1 − cos(2π·8000/44100))/2 ≈ 0.291. First sample of the cascade
// for input 1: tanh(0.291 · 1.5) ≈ 0.259. Filter ringing peaks on the
// second sample at ≈ 0.58 before decaying. Within the 5-sample window
// tested, max |out| ≈ 0.58 — tight lower bound 0.4 catches regressions
// that skip coloring or blow up drive/feedback.
//
// Boundedness with hot feedback + drive: the tanh on the playback path
// clamps `colored` to [-1, 1] per sample. Output = colored · mix ≤ 1
// in absolute value. ±1 + 1e-5 is a comfortable ULP bound.

TEST_CASE("TapeDelay: dry mix bypasses delay (bit-exact)", "[tapedelay]")
{
    // mix = 0 → output = input · 1 + colored · 0 = input exactly.
    ideath::TapeDelay delay;
    delay.prepare(kSampleRate, 1.0f);
    delay.setDelay(0.2f);
    delay.setMix(0.0f);

    for (int i = 0; i < 100; ++i)
    {
        const float input = static_cast<float>(i) / 100.0f;
        REQUIRE(delay.process(input) == input);
    }
}

TEST_CASE("TapeDelay: impulse emerges at base delay with expected coloring", "[tapedelay]")
{
    // fb = 0, wow = flutter = 0, mix = 1, default filters + drive.
    // Delay = 0.05 s · 44.1 kHz = 2205 samples exactly.
    // Calls 1..D-1 produce bit-exact 0 (wet = 0, filter state stays 0).
    // Call D: wet = buf[0] = 1, colored = tanh(LP(HP(1)) · drive) ≈ 0.259.
    // The filter's second sample rings to ≈ 0.58 (analytical via RBJ
    // biquad impulse response).
    ideath::TapeDelay delay;
    delay.prepare(kSampleRate, 1.0f);
    delay.setDelay(0.05f);
    delay.setFeedback(0.0f);
    delay.setMix(1.0f);
    delay.setWowDepth(0.0f);
    delay.setFlutterDepth(0.0f);

    constexpr int kDelay = 2205;
    delay.process(1.0f);  // call 0: impulse in

    for (int i = 1; i < kDelay; ++i)
    {
        INFO("i = " << i);
        REQUIRE(std::fabs(delay.process(0.0f)) < 1e-20f);
    }

    // Impulse window: 5 samples starting at kDelay. The first sample lands
    // at ≈ 0.259, the second (filter ring peak) at ≈ 0.58.
    float maxAbs = 0.0f;
    for (int i = 0; i < 5; ++i)
        maxAbs = std::max(maxAbs, std::fabs(delay.process(0.0f)));
    REQUIRE(maxAbs > 0.4f);
    REQUIRE(maxAbs <= 1.0f);
}

TEST_CASE("TapeDelay: wow/flutter modulation changes output relative to static", "[tapedelay]")
{
    // Same impulse + feedback into two instances, one static and one with
    // wow (0.5 Hz, 3 ms depth) + flutter (5 Hz, 0.8 ms depth). Buffered
    // outputs diverge because the modulated read position differs every
    // sample. Cumulative |a − b| > 0.1 over 5000 samples catches a
    // regression where modulation is silently disabled.
    ideath::TapeDelay staticDelay;
    staticDelay.prepare(kSampleRate, 1.0f);
    staticDelay.setDelay(0.03f);
    staticDelay.setFeedback(0.6f);
    staticDelay.setMix(1.0f);
    staticDelay.setWowDepth(0.0f);
    staticDelay.setFlutterDepth(0.0f);

    ideath::TapeDelay modDelay;
    modDelay.prepare(kSampleRate, 1.0f);
    modDelay.setDelay(0.03f);
    modDelay.setFeedback(0.6f);
    modDelay.setMix(1.0f);
    modDelay.setWowDepth(0.003f);
    modDelay.setWowRate(0.5f);
    modDelay.setFlutterDepth(0.0008f);
    modDelay.setFlutterRate(5.0f);

    std::vector<float> a(5000), b(5000);
    for (int i = 0; i < 5000; ++i)
    {
        const float input = (i == 0) ? 1.0f : 0.0f;
        a[static_cast<size_t>(i)] = staticDelay.process(input);
        b[static_cast<size_t>(i)] = modDelay.process(input);
    }

    float diff = 0.0f;
    for (int i = 0; i < 5000; ++i)
        diff += std::fabs(a[static_cast<size_t>(i)] - b[static_cast<size_t>(i)]);
    REQUIRE(diff > 0.1f);
}

TEST_CASE("TapeDelay: dark feedback filter has strictly less RMS than bright", "[tapedelay]")
{
    // Both instances impulsed once with fb = 0.8, mix = 1. Dark filters
    // (HP 200, LP 1500) apply per playback, so each echo loses high and
    // low content. Bright filters (HP 20, LP 18000) pass ≈ all content.
    // Analytical first-sample colored: bright ≈ 0.76, dark ≈ 0.015 —
    // two orders of magnitude apart. Test requires dark RMS < bright RMS
    // by at least 2× (conservative vs the ≈ 50× analytical ratio).
    auto runDelay = [](float hp, float lp) {
        ideath::TapeDelay d;
        d.prepare(kSampleRate, 1.0f);
        d.setDelay(0.02f);
        d.setFeedback(0.8f);
        d.setMix(1.0f);
        d.setLowpass(lp);
        d.setHighpass(hp);
        d.setWowDepth(0.0f);
        d.setFlutterDepth(0.0f);
        d.process(1.0f);
        std::vector<float> buf(6000);
        for (int i = 0; i < 6000; ++i) buf[static_cast<size_t>(i)] = d.process(0.0f);
        return rms(buf);
    };

    const float rmsBright = runDelay(20.0f, 18000.0f);
    const float rmsDark   = runDelay(200.0f, 1500.0f);
    REQUIRE(rmsDark < rmsBright);
    REQUIRE(rmsDark < rmsBright * 0.5f);
}

TEST_CASE("TapeDelay: reset clears state (bit-exact zero output)", "[tapedelay]")
{
    // reset() zeros the buffer, resets filter state, and rewinds writePos
    // and modulation phase. Subsequent 0 input yields 0 output exactly.
    ideath::TapeDelay delay;
    delay.prepare(kSampleRate, 1.0f);
    delay.setDelay(0.1f);
    delay.setFeedback(0.8f);
    delay.setMix(1.0f);

    for (int i = 0; i < 4000; ++i) delay.process(0.8f);
    delay.reset();

    for (int i = 0; i < 200; ++i)
        REQUIRE(std::fabs(delay.process(0.0f)) < 1e-20f);
}

TEST_CASE("TapeDelay: output bounded to [-1, 1] at hot feedback + drive", "[tapedelay]")
{
    // tanh clamps colored to [-1, 1] per sample; mix = 1 → output =
    // colored. Regardless of feedback amount or drive, |output| ≤ 1.
    // 1 s of modulated sine burst covers the attack and release phases.
    ideath::TapeDelay delay;
    delay.prepare(kSampleRate, 1.0f);
    delay.setDelay(0.03f);
    delay.setFeedback(0.95f);
    delay.setMix(1.0f);
    delay.setDrive(4.0f);
    delay.setWowDepth(0.002f);
    delay.setFlutterDepth(0.0005f);

    for (int i = 0; i < 44100; ++i)
    {
        const float input = (i < 128) ? std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / kSampleRate) : 0.0f;
        const float output = delay.process(input);
        REQUIRE(std::isfinite(output));
        REQUIRE(std::fabs(output) <= 1.0f + 1e-5f);
    }
}

TEST_CASE("TapeDelay: wow/flutter modulated delay stays clamped above 1 sample", "[tapedelay]")
{
    // Extreme wow depth would push delay below 1 sample; the impl clamps
    // modulatedDelay to [1, maxDelaySamples]. Test that no NaN/Inf escape
    // and output stays bounded.
    ideath::TapeDelay delay;
    delay.prepare(kSampleRate, 0.1f);
    delay.setDelay(0.0005f);    // ~22 samples — close to the lower clamp
    delay.setFeedback(0.5f);
    delay.setMix(1.0f);
    delay.setWowDepth(0.001f);  // ~44 samples, can overshoot delay
    delay.setWowRate(3.0f);
    delay.setFlutterDepth(0.0005f);
    delay.setFlutterRate(8.0f);

    for (int i = 0; i < 44100; ++i)
    {
        const float t = static_cast<float>(i) / kSampleRate;
        const float input = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * t);
        const float out = delay.process(input);
        REQUIRE(std::isfinite(out));
        REQUIRE(std::fabs(out) <= 1.0f + 1e-5f);
    }
}

// ---------------------------------------------------------------------------
// Long-run stability
// ---------------------------------------------------------------------------

TEST_CASE("TapeDelay: 10-second stability at aggressive settings", "[tapedelay][stability]")
{
    // 10 s × 44.1 kHz = 441 000 samples. High feedback + drive, full
    // modulation. Outputs must stay finite and within the tanh-bounded
    // range; buffer/filter state must not diverge.
    ideath::TapeDelay delay;
    delay.prepare(kSampleRate, 1.0f);
    delay.setDelay(0.2f);
    delay.setFeedback(0.9f);
    delay.setMix(1.0f);
    delay.setDrive(3.0f);
    delay.setWowDepth(0.003f);
    delay.setFlutterDepth(0.001f);
    delay.setLowpass(4000.0f);
    delay.setHighpass(80.0f);

    for (int i = 0; i < 441000; ++i)
    {
        const float t = static_cast<float>(i) / kSampleRate;
        const float input = 0.3f * std::sin(2.0f * 3.14159265f * 110.0f * t);
        const float out = delay.process(input);
        REQUIRE(std::isfinite(out));
        REQUIRE(std::fabs(out) <= 1.0f + 1e-5f);
    }
}

// ---------------------------------------------------------------------------
// Stereo output, clean (unsaturated) repeats, diffusion
// ---------------------------------------------------------------------------

static int argmaxAbs(const std::vector<float>& x)
{
    int best = 0;
    for (int i = 1; i < static_cast<int>(x.size()); ++i)
        if (std::fabs(x[i]) > std::fabs(x[best]))
            best = i;
    return best;
}

// Clean digital repeats: a typical DIGITAL setting (LP wide open,
// HP 20 Hz) with saturation off.
static void cleanDelay(ideath::TapeDelay& d, float delaySec, float fb)
{
    d.prepare(kSampleRate, 1.0f);
    d.setDelay(delaySec);
    d.setFeedback(fb);
    d.setMix(1.0f);
    d.setLowpass(20000.0f);
    d.setHighpass(20.0f);
    d.setSaturation(false);
}

TEST_CASE("TapeDelay: stereo Offset mode delays the right channel by the offset", "[tapedelay]")
{
    // Impulse, no feedback: L echo at D, R echo at D + offset.  ±1 sample
    // covers the HP/LP group delay (< 1 sample at 20 Hz / 20 kHz corners
    // near the echo peak).
    ideath::TapeDelay d;
    cleanDelay(d, 0.1f, 0.0f);
    d.setStereoMode(ideath::TapeDelay::StereoMode::Offset);
    d.setStereoOffset(0.02f);
    std::vector<float> l(8000), r(8000);
    for (int i = 0; i < 8000; ++i)
    {
        auto [a, b] = d.processStereo(i == 0 ? 1.0f : 0.0f);
        l[i] = a;
        r[i] = b;
    }
    REQUIRE(std::abs(argmaxAbs(l) - 4410) <= 1);
    REQUIRE(std::abs(argmaxAbs(r) - (4410 + 882)) <= 1);
}

TEST_CASE("TapeDelay: stereo Offset mode left channel equals mono process", "[tapedelay]")
{
    // The left channel is the mono loop itself, bit for bit.
    ideath::TapeDelay mono, stereo;
    for (auto* d : { &mono, &stereo })
    {
        d->prepare(kSampleRate, 1.0f);
        d->setDelay(0.05f);
        d->setFeedback(0.6f);
        d->setMix(0.5f);
        d->setWowDepth(0.002f);
        d->setFlutterDepth(0.0005f);
        d->setDiffusion(0.5f);
    }
    for (int i = 0; i < 20000; ++i)
    {
        const float x = 0.5f * std::sin(0.03f * static_cast<float>(i));
        REQUIRE(mono.process(x) == stereo.processStereo(x).first);
    }
}

TEST_CASE("TapeDelay: stereo PingPong alternates echoes L, R, L", "[tapedelay]")
{
    // Mono input enters the left loop; each loop feeds the other.  Echo k
    // (at k·D) lands in L for odd k and in R for even k.  The silent side
    // must stay 60 dB below the active side: all that crosses is the 20 Hz
    // high-pass's ring from the previous echo (τ = 1/(ζ·ω₀) ≈ 11 ms, so
    // ≈ e⁻⁹ in amplitude after D = 100 ms).
    ideath::TapeDelay d;
    cleanDelay(d, 0.1f, 0.5f);
    d.setStereoMode(ideath::TapeDelay::StereoMode::PingPong);
    const int D = 4410;
    std::vector<float> l(5 * D), r(5 * D);
    for (int i = 0; i < 5 * D; ++i)
    {
        auto [a, b] = d.processStereo(i == 0 ? 1.0f : 0.0f);
        l[i] = a;
        r[i] = b;
    }
    auto energy = [](const std::vector<float>& x, int c) {
        double e = 0.0;
        for (int i = c - 100; i <= c + 100; ++i)
            e += static_cast<double>(x[i]) * x[i];
        return e;
    };
    for (int k = 1; k <= 4; ++k)
    {
        const double el = energy(l, k * D), er = energy(r, k * D);
        INFO("echo " << k << ": L " << el << " R " << er);
        if (k % 2 == 1)
            REQUIRE(er < el * 1e-6);
        else
            REQUIRE(el < er * 1e-6);
    }
}

TEST_CASE("TapeDelay: wow/flutter run in quadrature on the right channel", "[tapedelay]")
{
    // With offset 0 and no modulation both channels read the same loop
    // point and are identical; with wow on they must differ.
    auto render = [](float wow) {
        ideath::TapeDelay d;
        d.prepare(kSampleRate, 1.0f);
        d.setDelay(0.05f);
        d.setFeedback(0.3f);
        d.setMix(1.0f);
        d.setWowDepth(wow);
        d.setFlutterDepth(0.0f);
        d.setStereoOffset(0.0f);
        double diff = 0.0;
        for (int i = 0; i < 44100; ++i)
        {
            auto [l, r] = d.processStereo(0.5f * std::sin(0.05f * static_cast<float>(i)));
            diff += std::fabs(l - r);
        }
        return diff;
    };
    REQUIRE(render(0.0f) == 0.0);
    REQUIRE(render(0.002f) > 0.0);
}

TEST_CASE("TapeDelay: saturation off keeps repeats linear", "[tapedelay]")
{
    // Below the 0.8 knee the clean path is the identity, so halving the
    // input halves every output sample (up to one float rounding step,
    // 2⁻²³ relative).  With saturation on the same check fails (tanh).
    auto maxRelErr = [](bool sat) {
        ideath::TapeDelay a, b;
        for (auto* d : { &a, &b })
        {
            d->prepare(kSampleRate, 1.0f);
            d->setDelay(0.01f);
            d->setFeedback(0.7f);
            d->setMix(1.0f);
            d->setDrive(1.0f);
            d->setSaturation(sat);
        }
        double err = 0.0;
        for (int i = 0; i < 20000; ++i)
        {
            const float x = 0.3f * std::sin(0.02f * static_cast<float>(i));
            const float ya = a.process(x);
            const float yb = b.process(0.5f * x);
            if (std::fabs(ya) > 1e-3f)
                err = std::max(err, static_cast<double>(std::fabs(yb - 0.5f * ya) / std::fabs(ya)));
        }
        return err;
    };
    REQUIRE(maxRelErr(false) < 1e-5);
    REQUIRE(maxRelErr(true) > 1e-3);
}

TEST_CASE("TapeDelay: clean repeats stay bright at a fractional delay", "[tapedelay]")
{
    // Delay of 441.5 samples (worst-case fraction 0.5).  The 8 kHz content
    // of the 4th echo, corrected for fb³, must be within 3 dB (half power)
    // of the 1st echo's.  Linear interpolation loses 1.5 dB per pass at
    // 8 kHz (|cos(πf/sr)|) → −4.5 dB after three passes; 4-point Hermite
    // loses 0.32 dB per pass.
    ideath::TapeDelay d;
    cleanDelay(d, 441.5f / kSampleRate, 0.8f);
    const int D = 442;
    std::vector<float> y(5 * D);
    for (int i = 0; i < 5 * D; ++i)
        y[i] = d.process(i == 0 ? 1.0f : 0.0f);
    auto power8k = [&](int k) {
        // Goertzel over the 128 samples centred on echo k.
        const double w = 2.0 * 3.14159265358979 * 8000.0 / kSampleRate;
        const double c = 2.0 * std::cos(w);
        double s1 = 0.0, s2 = 0.0;
        for (int i = k * D - 64; i < k * D + 64; ++i)
        {
            const double s0 = y[i] + c * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        return s1 * s1 + s2 * s2 - c * s1 * s2;
    };
    const double fb3 = 0.8 * 0.8 * 0.8;
    const double lossDb = 10.0 * std::log10(power8k(4) / (power8k(1) * fb3 * fb3));
    INFO("8 kHz loss over three passes: " << lossDb << " dB");
    REQUIRE(lossDb >= -3.0);
}

TEST_CASE("TapeDelay: shortest delay is 2 samples", "[tapedelay]")
{
    ideath::TapeDelay d;
    cleanDelay(d, 0.0f, 0.0f);
    std::vector<float> y(16);
    for (int i = 0; i < 16; ++i)
        y[i] = d.process(i == 0 ? 1.0f : 0.0f);
    REQUIRE(argmaxAbs(y) == 2);
}

TEST_CASE("TapeDelay: diffusion smears each echo without moving or losing it", "[tapedelay]")
{
    // D = 0.2 s, fb 0.7.  Echo windows span ±D/2 (the diffuser at g = 0.7
    // rings ≈ 19 × its longest stage, ≈ 80 ms, well inside D/2).
    auto render = [](float diffusion) {
        ideath::TapeDelay d;
        cleanDelay(d, 0.2f, 0.7f);
        d.setDiffusion(diffusion);
        std::vector<float> y(3 * 8820 + 4410);
        for (size_t i = 0; i < y.size(); ++i)
            y[i] = d.process(i == 0 ? 1.0f : 0.0f);
        return y;
    };
    const int D = 8820;
    auto energy = [](const std::vector<float>& y, int from, int to) {
        double e = 0.0;
        for (int i = from; i < to; ++i)
            e += static_cast<double>(y[i]) * y[i];
        return e;
    };
    auto dry = render(0.0f);
    auto wet = render(1.0f);

    // Diffusion 0: the first echo is a single click (≥ 99 % of its energy
    // within ±5 samples).  Diffusion 1: spread out (< 50 % there).
    const double dryEcho = energy(dry, D - D / 2, D + D / 2);
    const double wetEcho = energy(wet, D - D / 2, D + D / 2);
    REQUIRE(energy(dry, D - 5, D + 6) >= 0.99 * dryEcho);
    REQUIRE(energy(wet, D - 5, D + 6) < 0.5 * wetEcho);

    // Not moved: an allpass's mean group delay is its length for any g,
    // and that length is taken out of the read, so the smeared echo's
    // energy centroid sits at D.  ±1 ms is below the ≈ 2 ms temporal-order
    // threshold for clicks.
    double moment = 0.0;
    for (int i = D - D / 2; i < D + D / 2; ++i)
        moment += static_cast<double>(i) * wet[static_cast<size_t>(i)] * wet[static_cast<size_t>(i)];
    const double centroid = moment / wetEcho;
    INFO("echo centroid " << centroid << " samples, D = " << D);
    REQUIRE(std::fabs(centroid - D) <= 0.001 * kSampleRate);

    // Not lost: allpasses are lossless, so the echo-to-echo energy ratio
    // matches the undiffused loop within the 1 dB level JND.
    const double dryRatio = energy(dry, 2 * D - D / 2, 2 * D + D / 2) / dryEcho;
    const double wetRatio = energy(wet, 2 * D - D / 2, 2 * D + D / 2) / wetEcho;
    INFO("echo2/echo1: dry " << dryRatio << " wet " << wetRatio);
    REQUIRE(std::fabs(10.0 * std::log10(wetRatio / dryRatio)) <= 1.0);
}

TEST_CASE("TapeDelay: stereo 10 s stability, clean repeats at max feedback", "[tapedelay][stability]")
{
    // Saturation off keeps |out| ≤ 1 through the soft ceiling.
    for (auto mode : { ideath::TapeDelay::StereoMode::Offset, ideath::TapeDelay::StereoMode::PingPong })
    {
        ideath::TapeDelay d;
        d.prepare(kSampleRate, 1.0f);
        d.setDelay(0.13f);
        d.setFeedback(0.999f);
        d.setMix(1.0f);
        d.setSaturation(false);
        d.setDiffusion(1.0f);
        d.setStereoMode(mode);
        d.setStereoOffset(0.05f);
        d.setWowDepth(0.0003f);
        for (int i = 0; i < 441000; ++i)
        {
            auto [l, r] = d.processStereo(0.8f * std::sin(0.01f * static_cast<float>(i)));
            REQUIRE(std::isfinite(l));
            REQUIRE(std::fabs(l) <= 1.0f + 1e-5f);
            REQUIRE(std::fabs(r) <= 1.0f + 1e-5f);
        }
    }
}

TEST_CASE("TapeDelay: sweeping across the diffuser threshold does not click", "[tapedelay]")
{
    // The diffuser is bypassed below ≈ 10.4 ms (its own length).  Sweep
    // the delay 9.5 → 11.5 → 9.5 ms over 2 s on a 200 Hz sine (0.3, fb
    // 0.5, mix 1), clean repeats with the tone filters wide open so the
    // loop gain is the feedback alone.  The wet signal is then bounded by
    // 0.3 / (1 − 0.5) = 0.6, so its steepest sample step is
    // 0.6 · 2π · 200 / 44 100 = 0.0171; the 0.4 %/s delay sweep adds no
    // meaningful Doppler.  A jump of the read point (≈ 10 ms) shows up as a
    // step far above that (0.38 before the crossfade); allow twice the
    // signal's own steepest step.
    for (float diffusion : { 0.0f, 0.7f })
    {
        ideath::TapeDelay d;
        d.prepare(kSampleRate, 1.0f);
        d.setFeedback(0.5f);
        d.setMix(1.0f);
        d.setDiffusion(diffusion);
        d.setSaturation(false);
        d.setLowpass(20000.0f);
        d.setHighpass(5.0f);
        d.setDelay(0.0095f);
        float prev = 0.0f, maxStep = 0.0f;
        const int n = static_cast<int>(2.0f * kSampleRate);
        for (int i = 0; i < n; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(n); // 0 … 1
            const float tri = t < 0.5f ? 2.0f * t : 2.0f - 2.0f * t;      // 0 → 1 → 0
            d.setDelay(0.0095f + 0.002f * tri);
            const float y = d.process(0.3f * std::sin(2.0f * 3.14159265f * 200.0f
                                                      * static_cast<float>(i) / kSampleRate));
            if (i > static_cast<int>(0.05f * kSampleRate))
                maxStep = std::max(maxStep, std::fabs(y - prev));
            prev = y;
        }
        INFO("diffusion " << diffusion << ": largest step " << maxStep);
        REQUIRE(maxStep <= 2.0f * 0.0171f);
    }
}

TEST_CASE("TapeDelay: switching diffusion on and off mid-stream is seamless", "[tapedelay]")
{
    // The diffuser only runs while diffusion > 0.  Switching it on or off
    // with repeats in flight must neither click nor drop out.  Clean 200 Hz
    // sine (0.3, fb 0.5, delay 100 ms, filters wide open): the wet signal is
    // bounded by 0.6, so its steepest sample step is 0.0171 (see the
    // threshold-sweep test) — allow twice that.  A dropout shows as a 10 ms
    // window far below the steady level; the allpass chain is lossless, so
    // no window may fall below half the steady RMS (−6 dB, half amplitude).
    ideath::TapeDelay d;
    d.prepare(kSampleRate, 1.0f);
    d.setDelay(0.1f);
    d.setFeedback(0.5f);
    d.setMix(1.0f);
    d.setSaturation(false);
    d.setLowpass(20000.0f);
    d.setHighpass(5.0f);
    const int n = static_cast<int>(4.0f * kSampleRate);
    const int win = static_cast<int>(0.01f * kSampleRate);
    std::vector<float> y(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
    {
        if (i == static_cast<int>(1.0f * kSampleRate))
            d.setDiffusion(0.7f);
        if (i == static_cast<int>(2.5f * kSampleRate))
            d.setDiffusion(0.0f);
        y[static_cast<size_t>(i)] = d.process(0.3f * std::sin(2.0f * 3.14159265f * 200.0f
                                                              * static_cast<float>(i) / kSampleRate));
    }
    const int from = static_cast<int>(0.8f * kSampleRate); // after the build-up
    double steady = 0.0;
    for (int i = from - win * 10; i < from; ++i)
        steady += static_cast<double>(y[static_cast<size_t>(i)]) * y[static_cast<size_t>(i)];
    steady = std::sqrt(steady / (win * 10));
    float maxStep = 0.0f;
    double minRms = 1e9;
    for (int i = from; i + win <= n; i += win)
    {
        double e = 0.0;
        for (int j = i; j < i + win; ++j)
        {
            e += static_cast<double>(y[static_cast<size_t>(j)]) * y[static_cast<size_t>(j)];
            maxStep = std::max(maxStep, std::fabs(y[static_cast<size_t>(j)] - y[static_cast<size_t>(j - 1)]));
        }
        minRms = std::min(minRms, std::sqrt(e / win));
    }
    INFO("largest step " << maxStep << ", lowest 10 ms RMS " << minRms << " vs steady " << steady);
    REQUIRE(maxStep <= 2.0f * 0.0171f);
    REQUIRE(minRms >= 0.5 * steady);
}

// A steady 220 Hz sine (0.3) through the Offset mode, 0.3 s delay, no
// feedback: largest sample-to-sample step before the first event (`steady`,
// from 0.5 s on) and after it, and the lowest 10 ms RMS after it relative to
// the RMS before.  `event` runs before every sample from 1.5 s on with the
// time since then.  leftIsMono compares the left channel with process() of an
// instance whose offset stays 0.
struct OffsetRun
{
    float steady = 0.0f, left = 0.0f, right = 0.0f;
    double leftRms = 1e9, rightRms = 1e9;
    bool leftIsMono = true;
};

template <typename Event>
static OffsetRun offsetRun(float sr, float offsetSec, Event&& event)
{
    ideath::TapeDelay d, mono;
    for (ideath::TapeDelay* t : { &d, &mono })
    {
        t->prepare(sr, 1.0f);
        t->setMix(1.0f);
        t->setFeedback(0.0f);
        t->setDelay(0.3f);
        t->setSaturation(false);
    }
    d.setStereoOffset(offsetSec);
    OffsetRun s;
    float prevL = 0.0f, prevR = 0.0f;
    double steadyE = 0.0, winL = 0.0, winR = 0.0;
    const int start = static_cast<int>(1.5f * sr), second = static_cast<int>(sr);
    const int win = static_cast<int>(0.01f * sr);
    for (int i = 0; i < start + second; ++i)
    {
        if (i >= start)
        {
            const float t = static_cast<float>(i - start) / sr;
            event(d, t);
            event(mono, t);
            mono.setStereoOffset(0.0f);
        }
        const float x = 0.3f * static_cast<float>(std::sin(6.283185307179586 * std::fmod(220.0 * i / sr, 1.0)));
        auto [l, r] = d.processStereo(x);
        s.leftIsMono = s.leftIsMono && l == mono.process(x);
        const float stepL = std::fabs(l - prevL), stepR = std::fabs(r - prevR);
        prevL = l;
        prevR = r;
        if (i >= start)
        {
            s.left = std::max(s.left, stepL);
            s.right = std::max(s.right, stepR);
            winL += static_cast<double>(l) * l;
            winR += static_cast<double>(r) * r;
            if ((i - start) % win == win - 1)
            {
                s.leftRms = std::min(s.leftRms, winL);
                s.rightRms = std::min(s.rightRms, winR);
                winL = winR = 0.0;
            }
        }
        else if (i >= start - second)
        {
            s.steady = std::max(s.steady, std::max(stepL, stepR));
            steadyE += static_cast<double>(l) * l;
        }
    }
    const double steadyRms = std::sqrt(steadyE / second);
    s.leftRms = std::sqrt(s.leftRms / win) / steadyRms;
    s.rightRms = std::sqrt(s.rightRms / win) / steadyRms;
    return s;
}

// The straight and the diffused read of a sine of amplitude A differ by at
// most 2A, blended over kDiffuseFadeSec = 5 ms: the fade adds at most
// 2A / (0.005·sr) to a step of A·2π·220 / sr, a factor of 1.29 at any rate.
// 2 leaves room for the glide of the diffusion amount; reading a part of the
// diffused copy that was not written yet steps by up to A, a factor of 35 at
// 48 kHz.
static constexpr float kMaxFadeStep = 2.0f;

// Steps alone miss a read that waits at the edge of the copy: it is smooth,
// and silent.  The allpasses are lossless and a 5 ms fade fills at most half
// of a 10 ms window: against a silent or opposite-phase read it leaves
// √(½ + ½·⅓) = 0.82 of the RMS, and 10 ms being 2.2 cycles moves a window by
// up to 1/(4π·2.2) = 4 %.  Half, as in the on/off test, leaves room for the
// amount's glide; a read that only waits goes to about 0.
static constexpr double kMinFadeRms = 0.5;

static void checkSeamless(const OffsetRun& s)
{
    INFO("steady " << s.steady << ", left " << s.left << ", right " << s.right
                   << "; lowest RMS left " << s.leftRms << ", right " << s.rightRms);
    CHECK(s.left <= kMaxFadeStep * s.steady);
    CHECK(s.right <= kMaxFadeStep * s.steady);
    CHECK(s.leftRms >= kMinFadeRms);
    CHECK(s.rightRms >= kMinFadeRms);
    // The offset is the right channel's alone.
    CHECK(s.leftIsMono);
}

TEST_CASE("TapeDelay: raising diffusion does not click at any stereo offset", "[tapedelay]")
{
    for (float offset : { 0.0f, 0.005f, 0.01f, 0.02f, 0.05f })
    {
        INFO("offset " << offset << " s");
        checkSeamless(offsetRun(48000.0f, offset, [](ideath::TapeDelay& d, float t) {
            d.setDiffusion(std::min(1.0f, t / 0.3f));
        }));
    }
}

TEST_CASE("TapeDelay: raising the offset into a part-filled diffused copy does not click",
          "[tapedelay]")
{
    // Diffusion comes on at once; the diffused copy is read as soon as it
    // reaches back one delay (≈ 0.29 s later).  From 0.3 s on the offset
    // rises to 50 ms within 30 ms: the read runs back faster than the copy
    // fills and reaches its start.  The sweep itself adds little: the read
    // runs at 1 − 50/30 = −0.67 times the speed, a smaller step than at 1.
    checkSeamless(offsetRun(48000.0f, 0.0f, [](ideath::TapeDelay& d, float t) {
        d.setDiffusion(1.0f);
        d.setStereoOffset(0.05f * std::clamp((t - 0.3f) / 0.03f, 0.0f, 1.0f));
    }));
}

TEST_CASE("TapeDelay: raising the delay into a part-filled diffused copy does not click",
          "[tapedelay]")
{
    // The same through the delay time, on both channels: 0.1 s when diffusion
    // comes on, so the copy is read ≈ 0.09 s later; from 0.12 s on the delay
    // rises to 0.4 s within 150 ms.  The read runs at 1 − 300/150 = −1 times
    // the speed, so the sweep's own steps are as large as the steady ones.
    constexpr float sr = 48000.0f;
    for (float offset : { 0.0f, 0.02f })
    {
        ideath::TapeDelay d;
        d.prepare(sr, 1.0f);
        d.setMix(1.0f);
        d.setFeedback(0.0f);
        d.setDelay(0.1f);
        d.setSaturation(false);
        d.setStereoOffset(offset);
        const int start = static_cast<int>(sr);
        float prevL = 0.0f, prevR = 0.0f, steady = 0.0f, largest = 0.0f;
        for (int i = 0; i < 2 * start; ++i)
        {
            const float t = static_cast<float>(i - start) / sr;
            if (i == start)
                d.setDiffusion(1.0f);
            if (i >= start)
                d.setDelay(0.1f + 0.3f * std::clamp((t - 0.12f) / 0.15f, 0.0f, 1.0f));
            auto [l, r] = d.processStereo(
                0.3f * static_cast<float>(std::sin(6.283185307179586 * std::fmod(220.0 * i / sr, 1.0))));
            const float step = std::max(std::fabs(l - prevL), std::fabs(r - prevR));
            prevL = l;
            prevR = r;
            if (i >= start)
                largest = std::max(largest, step);
            else if (i >= start / 2)
                steady = std::max(steady, step);
        }
        INFO("offset " << offset << " s: steady " << steady << ", after " << largest);
        CHECK(largest <= kMaxFadeStep * steady);
    }
}

TEST_CASE("TapeDelay: raising the delay never replays an old diffused stretch", "[tapedelay]")
{
    // The diffused copy is not written while diffusion is off, so it still
    // holds what was played before.  A tone with diffusion on, diffusion off
    // and 3 s of silence, diffusion on again; once the copy is read again the
    // delay jumps past the part written since.  Everything the delay should
    // still hold is gone: with feedback 0.5 at 0.1 s the tone has passed 30
    // times, 2⁻³⁰ ≈ 1e−9 of it.  1e−6 (−120 dB) is 1000 × that and far below
    // the tone itself (0.7).
    constexpr float sr = 48000.0f;
    using Mode = ideath::TapeDelay::StereoMode;
    for (Mode mode : { Mode::Offset, Mode::PingPong })
    {
        ideath::TapeDelay d;
        d.prepare(sr, 1.0f);
        d.setMix(1.0f);
        d.setFeedback(0.5f);
        d.setDelay(0.1f);
        d.setSaturation(false); // its drive would add to the loop gain
        d.setStereoMode(mode);
        d.setStereoOffset(0.02f);
        d.setDiffusion(1.0f);
        const int second = static_cast<int>(sr);
        for (int i = 0; i < 2 * second; ++i) // longer than the 1.37 s buffer
            d.processStereo(0.7f * static_cast<float>(std::sin(6.283185307179586 * std::fmod(220.0 * i / sr, 1.0))));
        d.setDiffusion(0.0f);
        for (int i = 0; i < 3 * second; ++i)
            d.processStereo(0.0f);
        d.setDiffusion(1.0f);
        float peakL = 0.0f, peakR = 0.0f;
        for (int i = 0; i < second; ++i)
        {
            if (i == static_cast<int>(0.12f * sr))
                d.setDelay(0.4f);
            auto [l, r] = d.processStereo(0.0f);
            peakL = std::max(peakL, std::fabs(l));
            peakR = std::max(peakR, std::fabs(r));
        }
        INFO((mode == Mode::Offset ? "Offset" : "PingPong") << ": left " << peakL << ", right " << peakR);
        CHECK(peakL <= 1e-6f);
        CHECK(peakR <= 1e-6f);
    }
}

TEST_CASE("TapeDelay: diffusion switches on without a click at 768 kHz", "[tapedelay]")
{
    // The diffuser is 10.4 ms long at any rate, 7968 samples here: its warm-up
    // on the recent history has to cover at least that, or the copy starts
    // with silence and then jumps into the signal.
    checkSeamless(offsetRun(768000.0f, 0.0f, [](ideath::TapeDelay& d, float) {
        d.setDiffusion(1.0f);
    }));
}

TEST_CASE("TapeDelay: diffusion works at the longest delay with an offset or deep wow",
          "[tapedelay]")
{
    // Every read stops at the maximum delay, so the diffused copy never has
    // to reach further back than that.  With a maximum just under a power of
    // two the buffer holds only 4 samples more; asking for the full delay +
    // offset + wow depth would leave the read undiffused for good.
    const float sr = 48000.0f;
    const float maxSec = 16380.0f / sr;
    for (float wow : { 0.0f, 0.015f })
    {
        auto render = [&](float diffusion) {
            ideath::TapeDelay d;
            d.prepare(sr, maxSec);
            d.setMix(1.0f);
            d.setFeedback(0.0f);
            d.setDelay(maxSec);
            d.setSaturation(false);
            d.setStereoOffset(0.05f);
            d.setWowDepth(wow);
            for (int i = 0; i < 1000; ++i) // so the diffuser starts mid-stream
                d.processStereo(0.0f);
            d.setDiffusion(diffusion);
            std::pair<float, float> peak { 0.0f, 0.0f };
            for (int i = 0; i < 60000; ++i)
            {
                auto [l, r] = d.processStereo(i == 40000 ? 1.0f : 0.0f);
                peak.first = std::max(peak.first, std::fabs(l));
                peak.second = std::max(peak.second, std::fabs(r));
            }
            return peak;
        };
        const auto dry = render(0.0f), wet = render(1.0f);
        // Four stages at g = 0.7 leave g⁴ = 0.24 of a click in its largest
        // single arrival, the one straight through; undiffused it is 1.
        // Half is well between the two.
        INFO("wow " << wow << " s, click peak left: dry " << dry.first << ", diffused " << wet.first
                    << "; right: dry " << dry.second << ", diffused " << wet.second);
        REQUIRE(dry.first > 0.0f);
        REQUIRE(dry.second > 0.0f);
        CHECK(wet.first <= 0.5f * dry.first);
        CHECK(wet.second <= 0.5f * dry.second);
    }
}

TEST_CASE("TapeDelay: wow/flutter reads add no high-band artefacts", "[tapedelay]")
{
    // A modulated read must stay smooth: an interpolator whose state jumps
    // each time the integer part of a moving delay changes sprays energy
    // far above the tone.  Clean repeats, filters wide open, 0.3 sine,
    // delay 250 ms, wow 3 ms @ 0.6 Hz, flutter 1 ms @ 7 Hz, at 48 kHz.
    // Energy above 4·f + 4 kHz (8th-order high-pass) relative to the total
    // must stay below −80 dB: 16-bit quantisation noise relative to this
    // −10.5 dBFS tone is ≈ −87.5 dB, so −80 dB keeps the artefacts within
    // ≈ 7.5 dB of a 16-bit floor.  (A first-order allpass read measured
    // −66 dB at 3 kHz.)
    const float sr = 48000.0f;
    for (float fb : { 0.0f, 0.6f })
        for (float hz : { 1000.0f, 3000.0f })
        {
            ideath::TapeDelay d;
            d.prepare(sr, 1.0f);
            d.setDelay(0.25f);
            d.setFeedback(fb);
            d.setMix(1.0f);
            d.setSaturation(false);
            d.setLowpass(20000.0f);
            d.setHighpass(5.0f);
            d.setWowDepth(0.003f);
            d.setWowRate(0.6f);
            d.setFlutterDepth(0.001f);
            d.setFlutterRate(7.0f);
            std::vector<float> y(static_cast<size_t>(5.0f * sr));
            // Phase in double: a float argument this large (≈ 3·10⁴ rad)
            // carries its own phase noise into the measured band.
            for (size_t i = 0; i < y.size(); ++i)
                y[i] = d.process(0.3f * static_cast<float>(std::sin(
                    2.0 * 3.141592653589793 * hz * static_cast<double>(i) / sr)));
            std::vector<float> high(y.begin() + static_cast<long>(sr), y.end());
            const std::vector<float> all = high;
            for (int k = 0; k < 4; ++k)
            {
                ideath::Biquad hp;
                hp.setHighpass(4.0f * hz + 4000.0f, 0.7071f, sr);
                for (float& v : high)
                    v = hp.process(v);
            }
            double eh = 0.0, et = 0.0;
            for (size_t i = static_cast<size_t>(0.5f * sr); i < high.size(); ++i)
            {
                eh += static_cast<double>(high[i]) * high[i];
                et += static_cast<double>(all[i]) * all[i];
            }
            const double db = 10.0 * std::log10(eh / et + 1e-30);
            INFO("fb " << fb << ", " << hz << " Hz: artefacts " << db << " dB re total");
            REQUIRE(db <= -80.0);
        }
}

TEST_CASE("TapeDelay: prepare() at a new rate keeps the settings", "[tapedelay]")
{
    // Settings made at 44.1 kHz and then prepare(96 kHz) give the same
    // instance as prepare(96 kHz) followed by the same settings: times and
    // frequencies are kept in seconds and Hz and re-derived for the rate,
    // bit for bit (the same arithmetic on the same values).
    ideath::TapeDelay a;
    ideath::TapeDelay b;
    a.prepare(44100.0f);
    {
        auto& p = a;
        p.setDelay(0.05f); p.setFeedback(0.6f); p.setMix(0.5f); p.setWowDepth(0.002f); p.setWowRate(1.3f); p.setFlutterDepth(0.0005f); p.setFlutterRate(7.0f);
    }
    a.prepare(96000.0f);
    b.prepare(96000.0f);
    {
        auto& p = b;
        p.setDelay(0.05f); p.setFeedback(0.6f); p.setMix(0.5f); p.setWowDepth(0.002f); p.setWowRate(1.3f); p.setFlutterDepth(0.0005f); p.setFlutterRate(7.0f);
    }
    for (int i = 0; i < 8192; ++i)
    {
        const float x = 0.5f * std::sin(0.03f * static_cast<float>(i));
        auto run = [x](auto& p) { return p.process(x); };
        REQUIRE(run(a) == run(b));
    }
}

// --- Moving the tone filters ----------------------------------------------

TEST_CASE("TapeDelay: repeats fade while the tone filters jump", "[tapedelay]")
{
    // A 0.1 s noise burst, then silence, with a cutoff jumping between two
    // values all the while.  The feedback is below 1 and neither filter has
    // gain at any cutoff, so the echoes have to fade: no 1 s stretch may
    // peak at or above the one before it.
    struct Jump { const char* name; float hpA, lpA, hpB, lpB; };
    const Jump jumps[] = {
        { "low-pass 200 / 12 kHz", 20.0f, 12000.0f, 20.0f, 200.0f },
        { "high-pass 20 / 500 Hz", 20.0f, 12000.0f, 500.0f, 12000.0f },
        { "low-pass 50 Hz / 21 kHz", 5.0f, 21000.0f, 5.0f, 50.0f },
        { "high-pass 5 Hz / 2 kHz", 5.0f, 21000.0f, 2000.0f, 21000.0f },
    };
    constexpr float sr = 48000.0f;
    for (const Jump& j : jumps)
        for (const int every : { 1, 7, 48, 480, 960 })
            for (const float delay : { 0.05f, 0.3f })
            {
                ideath::TapeDelay d;
                d.prepare(sr, 0.5f);
                d.setDelay(delay);
                d.setFeedback(0.9f);
                d.setSaturation(false);
                float previous = 0.0f;
                uint32_t r = 1;
                for (int s = 0; s < 4; ++s)
                {
                    float peak = 0.0f;
                    for (int n = 0; n < 48000; ++n)
                    {
                        const int t = s * 48000 + n;
                        if (t % every == 0)
                        {
                            const bool b = (t / every) % 2 == 1;
                            d.setHighpass(b ? j.hpB : j.hpA);
                            d.setLowpass(b ? j.lpB : j.lpA);
                        }
                        r ^= r << 13;
                        r ^= r >> 17;
                        r ^= r << 5;
                        const float x =
                            t < 4800 ? 0.5f * (static_cast<float>(r) / 2147483648.0f - 1.0f) : 0.0f;
                        peak = std::max(peak, std::fabs(d.process(x)));
                    }
                    INFO(j.name << " every " << every << " samples, delay " << delay
                         << " s, second " << s << ": " << peak << " after " << previous);
                    REQUIRE(peak > 0.0f);
                    if (s > 0)
                        REQUIRE(peak < previous);
                    previous = peak;
                }
            }
}

TEST_CASE("TapeDelay: a moved cutoff settles on the same sound as a fixed one", "[tapedelay]")
{
    // Without feedback the output only remembers the delay line (10 ms) and
    // the filters.  The cutoffs glide with a 10 ms time constant in log
    // frequency, come within 1e-4 of the target (ln(100) = 4.6 nepers to
    // go: ln(4.6/1e-4) = 11 time constants, 0.11 s) and snap to it; then
    // the filters forget their past as e^(-2*pi*20*0.707*t), e^-34 over the
    // rest of the 0.5 s.  What can stay is rounding of the states: 2^-24 of
    // a 0.5 tone, summed at random over the 20 Hz filter's memory (540
    // samples), 7e-7 in each instance.  1e-5 is ten times that.
    ideath::TapeDelay moved, fixed;
    for (ideath::TapeDelay* d : { &moved, &fixed })
    {
        d->prepare(48000.0f, 0.5f);
        d->setDelay(0.01f);
        d->setSaturation(false);
    }
    fixed.setHighpass(20.0f);
    fixed.setLowpass(12000.0f);
    moved.setHighpass(2000.0f);
    moved.setLowpass(2100.0f);
    float worst = 0.0f, level = 0.0f;
    for (int n = 0; n < 72000; ++n)
    {
        if (n == 24000)
        {
            moved.setHighpass(20.0f);
            moved.setLowpass(12000.0f);
        }
        const float x = 0.5f * std::sin(2.0f * static_cast<float>(M_PI) * static_cast<float>(n % 160) / 160.0f);
        const float a = moved.process(x), b = fixed.process(x);
        if (n >= 48000)
        {
            worst = std::max(worst, std::fabs(a - b));
            level = std::max(level, std::fabs(b));
        }
    }
    REQUIRE(level > 0.4f); // 300 Hz is well inside 20 Hz .. 12 kHz: the 0.5 tone passes
    REQUIRE(worst < 1e-5f);
}

TEST_CASE("TapeDelay: a cutoff glide finishes on the cutoff asked for", "[tapedelay]")
{
    // Cutoffs moved after the first sample, then 1 s of silence: the glide
    // is over after 0.11 s (see above), and what it left in the filters
    // falls to their anti-denormal floor (under 1e-21), which a 0.5 square
    // wave rounds away as it arrives, 10 ms later.  From there the output
    // depends on the coefficients alone, so it is that of an instance set to
    // the cutoffs from the start, bit for bit.  A glide that stops short of
    // its target, by however little, shows here.
    for (const float sr : { 44100.0f, 48000.0f, 96000.0f })
        for (const auto& [hp, lp] : { std::pair { 20.0f, 12000.0f }, std::pair { 47.0f, 3000.0f },
                                      std::pair { 150.0f, 900.0f }, std::pair { 500.0f, 18000.0f } })
        {
            INFO("high-pass " << hp << " Hz, low-pass " << lp << " Hz at " << sr);
            ideath::TapeDelay moved, fixed;
            for (ideath::TapeDelay* d : { &moved, &fixed })
            {
                d->prepare(sr, 0.1f);
                d->setDelay(0.01f);
                d->setSaturation(false);
            }
            fixed.setHighpass(hp);
            fixed.setLowpass(lp);
            moved.process(0.0f);
            fixed.process(0.0f);
            moved.setHighpass(hp);
            moved.setLowpass(lp);
            for (int n = 0; n < static_cast<int>(sr); ++n)
            {
                moved.process(0.0f);
                fixed.process(0.0f);
            }
            const int arrival = static_cast<int>(std::ceil(0.01f * sr));
            int different = 0;
            float peak = 0.0f;
            for (int n = 0; n < 9600; ++n)
            {
                const float x = n % 100 < 50 ? 0.5f : -0.5f;
                const float y = fixed.process(x);
                const float z = moved.process(x);
                if (n <= arrival)
                    continue;
                different += z != y;
                peak = std::max(peak, std::fabs(y));
            }
            REQUIRE(peak > 0.0f);
            REQUIRE(different == 0);
        }
}

TEST_CASE("TapeDelay: cutoffs set before the first sample apply at once", "[tapedelay]")
{
    // Nothing has played, so there is nothing to glide from: setting them
    // before or after prepare(), or before reset(), is the same, bit for bit.
    ideath::TapeDelay before, after, afterReset;
    before.setLowpass(500.0f);
    before.setHighpass(200.0f);
    before.prepare(48000.0f);
    after.prepare(48000.0f);
    after.setLowpass(500.0f);
    after.setHighpass(200.0f);
    afterReset.prepare(48000.0f);
    afterReset.process(0.5f);
    afterReset.setLowpass(500.0f);
    afterReset.setHighpass(200.0f);
    afterReset.reset();
    for (ideath::TapeDelay* d : { &before, &after, &afterReset })
        d->setDelay(0.001f);
    for (int n = 0; n < 4800; ++n)
    {
        const float x = n < 10 ? 0.5f : 0.0f;
        const float y = before.process(x);
        REQUIRE(after.process(x) == y);
        REQUIRE(afterReset.process(x) == y);
    }
}

TEST_CASE("TapeDelay: the tone filters are second-order at Q 0.707, down to 20 Hz", "[tapedelay]")
{
    // Analytic response of the bilinear second-order pair, in double:
    //   |H| = |1 - z|^2 (1 + c) / |2 a0 - 4 c z + 2 (2 - a0) z^2| (high-pass),
    // likewise for the low-pass.  0.01 dB as in test_Crossover: rounding of
    // the coefficients (2^-24) magnified by 1/g = 764 at 20 Hz is 4.6e-5
    // relative = 4e-4 dB, times a few coefficients.  The tones fit whole
    // periods in the 1 s measured, after 1 s to settle.
    constexpr double sr = 48000.0;
    constexpr double pi = 3.14159265358979323846;
    for (const float hpHz : { 20.0f, 80.0f })
        for (const int hz : { 20, 40, 100, 1000, 8000 })
        {
            ideath::TapeDelay d;
            d.prepare(48000.0f, 0.5f);
            d.setDelay(0.01f);
            d.setSaturation(false);
            d.setHighpass(hpHz);
            d.setLowpass(8000.0f);
            double re = 0.0, im = 0.0;
            for (int n = 0; n < 96000; ++n)
            {
                const double w = 2.0 * pi * hz * (n % 48000) / sr;
                const double y = d.process(static_cast<float>(0.5 * std::sin(w)));
                if (n >= 48000)
                {
                    re += y * std::cos(w);
                    im += y * std::sin(w);
                }
            }
            const double gain = 2.0 * std::hypot(re, im) / 48000.0 / 0.5;

            const auto magnitude = [&](double cutoff, bool high) {
                const double w0 = 2.0 * pi * cutoff / sr, c = std::cos(w0);
                const double alpha = std::sin(w0) / (2.0 * 0.707);
                const std::complex<double> z = std::polar(1.0, -2.0 * pi * hz / sr);
                const std::complex<double> den = 1.0 + alpha - 2.0 * c * z + (1.0 - alpha) * z * z;
                const std::complex<double> num = high ? 0.5 * (1.0 + c) * (1.0 - z) * (1.0 - z)
                                                      : 0.5 * (1.0 - c) * (1.0 + z) * (1.0 + z);
                return std::abs(num / den);
            };
            const double want = magnitude(hpHz, true) * magnitude(8000.0, false);
            INFO("high-pass " << hpHz << " Hz, tone " << hz << " Hz: " << gain << " vs " << want);
            REQUIRE_THAT(20.0 * std::log10(gain / want), WithinAbs(0.0, 0.01));
        }
}
