#include <catch2/catch_test_macros.hpp>
#include <ideath/HallReverb.h>
#include <ideath/SpringReverb.h>
#include "ReverbTestUtils.h"
#include <algorithm>
#include <cmath>
#include <vector>

using namespace reverbtest;
using ideath::HallReverb;
using ideath::SpringReverb;

static constexpr float kSR = 48000.0f;

// Shared tolerances
// -----------------
// kT60Tol = 10 %: twice the ≈ 5 % reverberation-time JND (ISO 3382-1).
// kLevelTolDb = 1 dB: the level JND for broadband sound, and the required
//   match with HallReverb.
static constexpr double kT60Tol = 0.10;
static constexpr double kLevelTolDb = 1.0;

template <typename Reverb>
static Reverb makeWet(float size, float damp, float sr = kSR)
{
    Reverb rev;
    rev.prepare(sr);
    rev.setMix(1.0f);
    rev.setSize(size);
    rev.setDamp(damp);
    return rev;
}

// T60 of the band around `hz` after a 0.5 s white-noise burst, mean of
// `seeds` bursts (a noise burst excites every mode of the band).
static double bandT60(float size, float damp, float hz, float q, int seeds = 8, float sr = kSR)
{
    SpringReverb rev = makeWet<SpringReverb>(size, damp, sr);
    const double nominal = SpringReverb::sizeToT60(size);
    return seedAverage([&](uint32_t seed) {
        rev.reset();
        const size_t burst = static_cast<size_t>(0.5f * sr);
        std::vector<float> yl(burst + tailSamples(nominal, sr)), yr(yl.size());
        White w;
        w.s = seed;
        for (size_t i = 0; i < yl.size(); ++i)
        {
            auto [l, r] = rev.process(i < burst ? 0.5f * w.next() : 0.0f);
            yl[i] = l;
            yr[i] = r;
        }
        return stereoT30(bandFilter(yl, hz, sr, q), bandFilter(yr, hz, sr, q), burst, sr);
    }, seeds);
}

TEST_CASE("SpringReverb: size map is HallReverb's", "[springreverb]")
{
    for (float size : { -1.0f, 0.0f, 0.3f, 0.5f, 1.0f, 2.0f })
        REQUIRE(SpringReverb::sizeToT60(size) == HallReverb::sizeToT60(size));
}

TEST_CASE("SpringReverb: low-frequency T60 follows the size map", "[springreverb]")
{
    for (float size : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f })
    {
        const double nominal = SpringReverb::sizeToT60(size);
        const double t = bandT60(size, 0.5f, 250.0f, 2.0f);
        INFO("size " << size << ": 250 Hz T60 " << t << " s, nominal " << nominal << " s");
        REQUIRE(std::fabs(t / nominal - 1.0) <= kT60Tol);
    }
}

TEST_CASE("SpringReverb: the transition region does not outlast the rest", "[springreverb]")
{
    // A wave at the transition frequency spends 17–21 ms more in each
    // 55–78 ms pass than a low one (the peak of the sections' group delay).
    // With a plain gain per pass it would ring 27–31 % longer than the lows
    // there, more than kT60Tol even averaged over a band, and whistle on at
    // 4 kHz; the loss inside the allpasses must keep every band at the
    // nominal T60 (damp 0).  Two sizes: the loss per pass is largest at size
    // 0 and the number of passes largest at the longer one.
    for (float size : { 0.0f, 0.6f })
        for (float hz : { 1000.0f, 2500.0f, 3500.0f, 4000.0f, 4500.0f, 8000.0f })
        {
            const double nominal = SpringReverb::sizeToT60(size);
            const double t = bandT60(size, 0.0f, hz, 8.0f);
            INFO("size " << size << ", " << hz << " Hz: T60 " << t << " s, nominal " << nominal);
            CHECK(std::fabs(t / nominal - 1.0) <= kT60Tol);
        }
}

TEST_CASE("SpringReverb: damp shortens the highs, not the lows", "[springreverb]")
{
    // Same law as HallReverb: T60(4 kHz) = 60 / (60/T60 + 60·damp); q = 32
    // for the reason given in test_ReverbTank (absorption grows with
    // frequency, a wide band's T30 leans on its slow lower edge).
    const double t60 = SpringReverb::sizeToT60(0.5f);
    for (float damp : { 0.0f, 0.5f, 1.0f })
    {
        const double expect = 60.0 / (60.0 / t60 + 60.0 * damp);
        const double hf = bandT60(0.5f, damp, 4000.0f, 32.0f);
        INFO("damp " << damp << ": 4 kHz T60 " << hf << " s, expected " << expect << " s");
        CHECK(std::fabs(hf / expect - 1.0) <= kT60Tol);
    }
    const double lf = bandT60(0.5f, 1.0f, 250.0f, 2.0f);
    INFO("250 Hz T60 at damp 1: " << lf);
    REQUIRE(std::fabs(lf / t60 - 1.0) <= kT60Tol);
}

// Steady-state wet power gain in dB on broadband noise.
template <typename Reverb>
static double steadyGainDb(float size, float damp, bool pink, float sr)
{
    Reverb rev = makeWet<Reverb>(size, damp, sr);
    // After 0.6·T60 the build-up is within 10^(−3.6) of its end.
    const size_t settle = static_cast<size_t>(std::max(1.0f, 0.6f * HallReverb::sizeToT60(size)) * sr);
    const size_t total = settle + static_cast<size_t>(10.0f * sr);
    Pink p;
    White w;
    double e = 0.0, x2 = 0.0;
    for (size_t i = 0; i < total; ++i)
    {
        const float x = 0.3f * (pink ? p.next() : w.next());
        auto [l, r] = rev.process(x);
        if (i >= settle)
        {
            e += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
            x2 += static_cast<double>(x) * x;
        }
    }
    return 10.0 * std::log10(e / x2);
}

TEST_CASE("SpringReverb: steady broadband level matches HallReverb", "[springreverb]")
{
    // The required crossfade condition: within 1 dB at the same size, for
    // noise of either colour.  Both reverbs get the same noise.
    for (bool pink : { true, false })
        for (float damp : { 0.0f, 0.3f, 1.0f })
            for (float size : { 0.0f, 0.5f, 1.0f })
            {
                const double d = steadyGainDb<SpringReverb>(size, damp, pink, kSR)
                                 - steadyGainDb<HallReverb>(size, damp, pink, kSR);
                INFO((pink ? "pink" : "white") << ", size " << size << ", damp " << damp << ": "
                                               << d << " dB vs HallReverb");
                CHECK(std::fabs(d) <= kLevelTolDb);
            }
}

TEST_CASE("SpringReverb: level and decay hold at other sample rates", "[springreverb]")
{
    for (float sr : { 22050.0f, 44100.0f, 96000.0f, 192000.0f })
    {
        const double d = steadyGainDb<SpringReverb>(0.25f, 0.3f, true, sr)
                         - steadyGainDb<HallReverb>(0.25f, 0.3f, true, sr);
        INFO(sr << " Hz: " << d << " dB vs HallReverb");
        CHECK(std::fabs(d) <= kLevelTolDb);
        const double t = bandT60(0.25f, 0.0f, 3500.0f, 8.0f, 8, sr);
        INFO("3.5 kHz T60 " << t << " s");
        CHECK(std::fabs(t / SpringReverb::sizeToT60(0.25f) - 1.0) <= kT60Tol);
    }
}

// Time (ms) by which half the energy of a click's first arrival has come in
// around `hz`.  80 ms window: the first arrival (28 ms after the click) and
// its chirp, before the second one (28 + 55 ms).
template <typename Reverb>
static double arrivalMs(float hz, float sr)
{
    Reverb rev = makeWet<Reverb>(0.5f, 0.0f, sr);
    std::vector<float> y(static_cast<size_t>(0.08f * sr));
    for (size_t i = 0; i < y.size(); ++i)
        y[i] = rev.process(i == 0 ? 1.0f : 0.0f).first;
    const std::vector<float> b = bandFilter(y, hz, sr, 6.0f);
    double total = 0.0, sum = 0.0;
    for (float v : b)
        total += static_cast<double>(v) * v;
    size_t i = 0;
    while (i < b.size() && sum < 0.5 * total)
    {
        sum += static_cast<double>(b[i]) * b[i];
        ++i;
    }
    return 1000.0 * static_cast<double>(i) / sr;
}

TEST_CASE("SpringReverb: a click comes back as a rising chirp", "[springreverb]")
{
    // The defining sound: higher frequencies arrive later.  20 ms is the
    // onset difference at which listeners tell which of two sounds came
    // first (Hirsh 1959) — a sweep longer than that is heard as a sweep, not
    // as a click.  It must be there between 500 Hz and 3.2 kHz, and be
    // monotonic on the way (each step later than the last by more than the
    // ≈ 2 ms the ear resolves only for the steep part, so order alone is
    // asked).  HallReverb must not have it: under 10 ms, half of that.
    for (float sr : { 44100.0f, 48000.0f, 96000.0f, 192000.0f })
    {
        const double t500 = arrivalMs<SpringReverb>(500.0f, sr);
        const double t2000 = arrivalMs<SpringReverb>(2000.0f, sr);
        const double t2600 = arrivalMs<SpringReverb>(2600.0f, sr);
        const double t3200 = arrivalMs<SpringReverb>(3200.0f, sr);
        INFO(sr << " Hz: 500 Hz " << t500 << ", 2 kHz " << t2000 << ", 2.6 kHz " << t2600
                << ", 3.2 kHz " << t3200 << " ms");
        CHECK(t2000 > t500);
        CHECK(t2600 > t2000);
        CHECK(t3200 > t2600);
        CHECK(t3200 - t500 >= 20.0);
    }
    const double hall = arrivalMs<HallReverb>(3200.0f, kSR) - arrivalMs<HallReverb>(500.0f, kSR);
    INFO("HallReverb: " << hall << " ms");
    CHECK(std::fabs(hall) < 10.0);
}

TEST_CASE("SpringReverb: held notes are as even as HallReverb's, nearly so above C7",
          "[springreverb]")
{
    // Held sines on every semitone, level over 4 s after 3 s of build-up.  A
    // reverb with few strong modes lets single notes ring out.  HallReverb
    // is the reference for "smooth enough on pads and drones".
    //
    // C2–C7: the note-to-note spread must not exceed its own, the loudest
    // note's excess over the mean by no more than 1 dB (one note of 61,
    // level JND).
    // C#7–D#8 (2.2–5 kHz), the springs' transition region: SpringReverb is
    // less even than HallReverb here (documented in the header), and the
    // limits hold it to a little less, both against HallReverb in the same
    // octave.  Spread: 1 dB wider at most, one level JND on the statistic
    // itself (not a claim that the unevenness is inaudible).  Loudest note:
    // 2 dB further out at most, twice the JND as for kT60Tol, so that a
    // single note ringing out cannot hide in the spread.
    struct Spread { double sd, peak; };
    auto spread = [](auto make, float size, int first, int last) {
        std::vector<double> d;
        for (int midi = first; midi <= last; ++midi)
        {
            auto rev = make(size);
            const double hz = 440.0 * std::pow(2.0, (midi - 69) / 12.0);
            double e = 0.0, ph = 0.0;
            for (int i = 0; i < static_cast<int>(7.0f * kSR); ++i)
            {
                auto [l, r] = rev.process(0.5f * static_cast<float>(std::sin(2.0 * kPi * ph)));
                ph += hz / kSR;
                ph -= std::floor(ph);
                if (i >= static_cast<int>(3.0f * kSR))
                    e += static_cast<double>(l) * l + static_cast<double>(r) * r;
            }
            d.push_back(10.0 * std::log10(e));
        }
        double mean = 0.0, var = 0.0, peak = -1e9;
        for (double v : d) mean += v / static_cast<double>(d.size());
        for (double v : d)
        {
            var += (v - mean) * (v - mean) / static_cast<double>(d.size());
            peak = std::max(peak, v - mean);
        }
        return Spread{ std::sqrt(var), peak };
    };
    for (float size : { 0.5f, 0.8f })
    {
        const Spread s = spread([](float z) { return makeWet<SpringReverb>(z, 0.3f); }, size, 36, 96);
        const Spread h = spread([](float z) { return makeWet<HallReverb>(z, 0.3f); }, size, 36, 96);
        INFO("size " << size << ": spring sd " << s.sd << " dB, loudest +" << s.peak
                     << " dB; hall sd " << h.sd << " dB, loudest +" << h.peak << " dB");
        CHECK(s.sd <= h.sd);
        CHECK(s.peak <= h.peak + kLevelTolDb);
        for (float damp : { 0.0f, 0.3f })
        {
            const Spread sHigh = spread(
                [&](float z) { return makeWet<SpringReverb>(z, damp); }, size, 97, 111);
            const Spread hHigh = spread(
                [&](float z) { return makeWet<HallReverb>(z, damp); }, size, 97, 111);
            INFO("C#7-D#8, damp " << damp << ": spring sd " << sHigh.sd << " dB, loudest +"
                                  << sHigh.peak << " dB; hall sd " << hHigh.sd
                                  << " dB, loudest +" << hHigh.peak << " dB");
            CHECK(sHigh.sd <= hHigh.sd + kLevelTolDb);
            CHECK(sHigh.peak <= hHigh.peak + 2.0 * kLevelTolDb);
        }
    }
}

TEST_CASE("SpringReverb: left and right are balanced and decorrelated", "[springreverb]")
{
    // The bounds of test_ReverbTank: sustained triangles C2–C6 at size 0.75,
    // 17.6 s (one period of the slowest decorrelator LFO) after 2 s.
    // Balance ±3 dB (≈ 10° image shift); |ρ| ≤ 0.3 (Beranek, 1 − IACC ≥ 0.7).
    const float sr = 44100.0f;
    for (int midi = 36; midi <= 84; midi += 3)
    {
        const double f = 440.0 * std::pow(2.0, (midi - 69) / 12.0);
        SpringReverb rev = makeWet<SpringReverb>(0.75f, 0.3f, sr);
        double el = 0.0, er = 0.0, elr = 0.0;
        const int settle = static_cast<int>(2.0f * sr);
        const int total = settle + static_cast<int>(17.6f * sr);
        for (int i = 0; i < total; ++i)
        {
            const float ph = static_cast<float>(std::fmod(f * i / sr, 1.0));
            auto [l, r] = rev.process(0.3f * (ph < 0.5f ? 4.0f * ph - 1.0f : 3.0f - 4.0f * ph));
            if (i >= settle)
            {
                el += static_cast<double>(l) * l;
                er += static_cast<double>(r) * r;
                elr += static_cast<double>(l) * r;
            }
        }
        INFO("MIDI " << midi << ": R − L " << 10.0 * std::log10(er / el) << " dB, rho "
                     << elr / std::sqrt(el * er));
        CHECK(std::fabs(10.0 * std::log10(er / el)) <= 3.0);
        CHECK(std::fabs(elr / std::sqrt(el * er)) <= 0.3);
    }

    SpringReverb rev = makeWet<SpringReverb>(0.5f, 0.3f);
    White w;
    double el = 0.0, er = 0.0, elr = 0.0;
    for (int i = 0; i < static_cast<int>(6.0f * kSR); ++i)
    {
        auto [l, r] = rev.process(0.5f * w.next());
        if (i < static_cast<int>(2.0f * kSR))
            continue;
        el += static_cast<double>(l) * l;
        er += static_cast<double>(r) * r;
        elr += static_cast<double>(l) * r;
    }
    INFO("noise: rho " << elr / std::sqrt(el * er));
    REQUIRE(std::fabs(elr / std::sqrt(el * er)) <= 0.3);
}

TEST_CASE("SpringReverb: pre-delay offsets the first arrival", "[springreverb]")
{
    // The onset must move by exactly the pre-delay (whole samples), clamp at
    // 120 ms, and keep its time across prepare() at a new rate.
    auto onset = [](SpringReverb& rev) {
        for (int i = 0; i < 48000; ++i)
        {
            auto [l, r] = rev.process(i == 0 ? 1.0f : 0.0f);
            // 1e−12: far above the 1e−25 anti-denormal residue, far below
            // any part of the response.
            if (std::fabs(l) > 1e-12f || std::fabs(r) > 1e-12f)
                return i;
        }
        return -1;
    };
    SpringReverb none = makeWet<SpringReverb>(0.5f, 0.3f);
    const int base = onset(none);
    REQUIRE(base > 0);
    for (float sec : { 0.03f, 0.12f, 1.0f })
    {
        SpringReverb rev = makeWet<SpringReverb>(0.5f, 0.3f);
        rev.setPreDelay(sec);
        const int shift = static_cast<int>(std::min(sec, SpringReverb::kMaxPreDelay) * kSR);
        REQUIRE(onset(rev) == base + shift);
    }
    SpringReverb moved;
    moved.prepare(96000.0f);
    moved.setMix(1.0f);
    moved.setSize(0.5f);
    moved.setPreDelay(0.08f);
    moved.prepare(kSR);
    REQUIRE(onset(moved) == base + static_cast<int>(0.08f * kSR));
}

TEST_CASE("SpringReverb: modulation changes the tail", "[springreverb]")
{
    auto render = [](float depth) {
        SpringReverb rev = makeWet<SpringReverb>(0.5f, 0.3f);
        rev.setModDepth(depth);
        std::vector<float> y(48000);
        for (size_t i = 0; i < y.size(); ++i)
            y[i] = rev.process(i == 0 ? 1.0f : 0.0f).first;
        return y;
    };
    const auto a = render(0.0f), b = render(1.0f);
    double diff = 0.0, energy = 0.0;
    for (size_t i = 24000; i < a.size(); ++i)
    {
        diff += (a[i] - b[i]) * (a[i] - b[i]);
        energy += a[i] * a[i];
    }
    // −10 dB: a different waveform, not a rounding difference (as HallReverb).
    REQUIRE(diff > 0.1 * energy);
}

// RMS frequency deviation (Hz) of a held 1 kHz sine: the energy-weighted
// second moment of the wet spectrum around the tone, taken in the baseband
// (two 60 Hz one-poles) over 16 s after 4 s of build-up.
template <typename Reverb>
static double wobbleHz(float depth, float rateHz)
{
    Reverb rev = makeWet<Reverb>(0.5f, 0.0f);
    rev.setModDepth(depth);
    rev.setModRate(rateHz);
    const double k = 1.0 - std::exp(-2.0 * kPi * 60.0 / kSR);
    double re1 = 0.0, im1 = 0.0, re2 = 0.0, im2 = 0.0, num = 0.0, den = 0.0;
    for (int i = 0; i < static_cast<int>(20.0f * kSR); ++i)
    {
        const double ph = 2.0 * kPi * (i % 48) / 48.0; // 1 kHz at 48 kHz
        const double y = rev.process(0.5f * static_cast<float>(std::sin(ph))).first;
        re1 += k * (y * std::cos(ph) - re1);
        im1 += k * (-y * std::sin(ph) - im1);
        const double dRe = k * (re1 - re2), dIm = k * (im1 - im2);
        re2 += dRe;
        im2 += dIm;
        if (i >= static_cast<int>(4.0f * kSR))
        {
            num += dRe * dRe + dIm * dIm;
            den += re2 * re2 + im2 * im2;
        }
    }
    return std::sqrt(num / den) * kSR / (2.0 * kPi);
}

TEST_CASE("SpringReverb: modulation bends a held note as much as HallReverb's", "[springreverb]")
{
    // Same excursion (1 ms) in loops as long on average (67 vs 64 ms), so
    // the same pitch wobble at the same settings.  The limit is √2 either
    // way, the geometric middle between a match and an excursion wrong by a
    // factor of 2.
    for (float depth : { 0.5f, 1.0f })
    {
        const double s = wobbleHz<SpringReverb>(depth, 0.6f);
        const double h = wobbleHz<HallReverb>(depth, 0.6f);
        INFO("depth " << depth << ": spring " << s << " Hz, hall " << h << " Hz");
        CHECK(s <= std::sqrt(2.0) * h);
        CHECK(s >= std::sqrt(0.5) * h);
    }
    // The Doppler shift is 2π·rate·excursion, so 6 times the rate gives 6
    // times the shift while the LFO is slow against the decay, and less as
    // passes from different parts of its cycle mix (period 1.7 s, T60 3.9 s).
    // At least half of that growth, a factor of 3, must be there.  The
    // decorrelators' own motion (what is left at depth 0) is independent of
    // the loops' and comes out in the squares.
    const double still = wobbleHz<SpringReverb>(0.0f, 0.6f);
    const double slow = wobbleHz<SpringReverb>(1.0f, 0.1f);
    const double fast = wobbleHz<SpringReverb>(1.0f, 0.6f);
    INFO("depth 0: " << still << " Hz, rate 0.1 Hz: " << slow << " Hz, rate 0.6 Hz: " << fast
                     << " Hz");
    REQUIRE(slow > still);
    CHECK(fast * fast - still * still >= 9.0 * (slow * slow - still * still));
}

TEST_CASE("SpringReverb: slow modulation leaves no sidebands of the control rate",
          "[springreverb]")
{
    // The delays move in ramps of kControlSamples.  Ramps rounded to the
    // float spacing of a whole loop length (0.001 samples at 192 kHz) put
    // sidebands at sr/32 ± f.  They must stay under the 16-bit noise floor
    // relative to the tone: −96 dB.
    // Not a promise for 44.1 / 48 kHz: there the interpolator's own error
    // on high tones is larger, in HallReverb as well (4 kHz at depth 0.5,
    // 48 kHz: −68 dB here, −63 dB there), and hides the ramps'.
    for (float sr : { 96000.0f, 192000.0f })
    {
        SpringReverb rev = makeWet<SpringReverb>(0.5f, 0.0f, sr);
        rev.setModDepth(0.1f);
        rev.setModRate(0.6f);
        const double hz = 2000.0;
        const int settle = static_cast<int>(3.0f * sr), n = static_cast<int>(2.0f * sr);
        std::vector<double> y(static_cast<size_t>(n));
        for (int i = 0; i < settle + n; ++i)
        {
            const double ph = 2.0 * kPi * std::fmod(hz * i / sr, 1.0);
            const float out = rev.process(0.5f * static_cast<float>(std::sin(ph))).first;
            if (i >= settle) // Hann window
                y[static_cast<size_t>(i - settle)] =
                    out * (0.5 - 0.5 * std::cos(2.0 * kPi * (i - settle) / n));
        }
        // Power within ±8 Hz (the modulated line's width) in bins of 1/2 s.
        auto power = [&](double centre) {
            double p = 0.0;
            for (double f = centre - 8.0; f <= centre + 8.0; f += 0.5)
            {
                const double c = 2.0 * std::cos(2.0 * kPi * f / sr);
                double s1 = 0.0, s2 = 0.0;
                for (double v : y)
                {
                    const double s0 = v + c * s1 - s2;
                    s2 = s1;
                    s1 = s0;
                }
                p += s1 * s1 + s2 * s2 - c * s1 * s2;
            }
            return p;
        };
        const double control = sr / SpringReverb::kControlSamples;
        const double db = 10.0 * std::log10((power(control - hz) + power(control + hz)) / power(hz));
        INFO(sr << " Hz: sidebands " << db << " dB");
        CHECK(db <= -96.0);
    }
}

TEST_CASE("SpringReverb: freeze holds the tail and ignores the input", "[springreverb]")
{
    // 30 s (hundreds of passes) of full-scale input into the frozen reverb,
    // at the default modulation and at its deepest and fastest: no 1 s block
    // may exceed the first by 1 dB (JND: growth) or fall 3 dB below it (half
    // power: no longer a hold).
    for (bool extreme : { false, true })
    {
        SpringReverb rev = makeWet<SpringReverb>(0.4f, 0.3f);
        if (extreme)
        {
            rev.setModDepth(1.0f);
            rev.setModRate(5.0f);
        }
        White w;
        for (int i = 0; i < 48000; ++i)
            rev.process(0.5f * w.next());
        rev.setFreeze(true);
        double first = 0.0;
        for (int b = 0; b < 30; ++b)
        {
            double e = 0.0;
            for (int i = 0; i < 48000; ++i)
            {
                auto [l, r] = rev.process(w.next());
                e += static_cast<double>(l) * l + static_cast<double>(r) * r;
            }
            const double level = std::sqrt(e / 48000.0);
            if (b == 0)
                first = level;
            INFO("block " << b << ": " << db(level / first) << " dB");
            REQUIRE(db(level / first) <= 1.0);
            REQUIRE(db(level / first) >= -3.0);
        }
    }
}

TEST_CASE("SpringReverb: input during freeze does not enter the held tail", "[springreverb]")
{
    auto render = [](bool feed) {
        SpringReverb rev = makeWet<SpringReverb>(0.5f, 0.3f);
        for (int i = 0; i < 9600; ++i)
            rev.process(i == 0 ? 1.0f : 0.0f);
        rev.setFreeze(true);
        // Once the ramp is over the input is multiplied by exactly 0.
        const int ramp = static_cast<int>(std::ceil(ideath::ReverbTank::kFreezeRampSec * kSR)) + 1;
        for (int i = 0; i < ramp; ++i)
            rev.process(0.0f);
        std::vector<float> y(20000);
        White w;
        for (auto& s : y)
            s = rev.process(feed ? w.next() : 0.0f).first;
        return y;
    };
    REQUIRE(render(true) == render(false));
}

TEST_CASE("SpringReverb: freeze, damp and size changes do not click", "[springreverb]")
{
    // HallReverb's criterion: the largest sample-to-sample change after the
    // change stays under 3× the reverb's own (a step written in one sample
    // jumps 5–10×, a smooth change stays within 2×).
    for (float size : { 0.5f, 0.8f })
        for (float damp : { 0.0f, 0.3f, 1.0f })
            for (bool keepInput : { true, false })
            {
                SpringReverb rev = makeWet<SpringReverb>(size, damp);
                const FreezeSteps s = freezeSteps(rev, keepInput, kSR);
                INFO("size " << size << ", damp " << damp << (keepInput ? ", input on" : ", tail only")
                             << ": press ×" << s.press << ", release ×" << s.release);
                CHECK(s.press < 3.0);
                CHECK(s.release < 3.0);
            }

    const size_t sweep = static_cast<size_t>(0.5f * kSR);
    const float damps[][2] = { { 0.0f, 0.3f }, { 0.3f, 0.0f }, { 0.0f, 1.0f }, { 1.0f, 0.0f } };
    for (const auto& d : damps)
        for (bool swept : { false, true })
        {
            SpringReverb rev = makeWet<SpringReverb>(0.8f, d[0]);
            const double r = setterStep(rev, true, kSR, [&](auto& x, size_t i) {
                x.setDamp(swept ? d[0] + (d[1] - d[0]) * static_cast<float>(i + 1)
                                             / static_cast<float>(sweep)
                                : d[1]);
            }, swept ? sweep : 1);
            INFO("damp " << d[0] << " -> " << d[1] << (swept ? " swept" : "") << ": ×" << r);
            CHECK(r < 3.0);
        }

    // Tail only: with the input on, a longer T60 raises the level.
    const float sizes[][2] = { { 0.3f, 0.8f }, { 0.8f, 0.3f }, { 0.0f, 1.0f }, { 1.0f, 0.0f } };
    for (const auto& z : sizes)
    {
        SpringReverb rev = makeWet<SpringReverb>(z[0], 0.3f);
        const double r = setterStep(rev, false, kSR, [&](auto& x, size_t) { x.setSize(z[1]); }, 1);
        INFO("size " << z[0] << " -> " << z[1] << ": ×" << r);
        CHECK(r < 3.0);
    }
}

TEST_CASE("SpringReverb: every corner of the settings stays within kMaxOutput",
          "[springreverb][stability]")
{
    // Both ends of every parameter together, 10 s each of full-scale white
    // noise and of sines (one inside the transition region).  None of them
    // sits on a mode, so this is a check for instability; the ceiling itself
    // is tested on the strongest modes below.
    const double hz[] = { 0.0, 55.0, 261.63, 3900.0 };
    for (int corner = 0; corner < 16; ++corner)
        for (int stim = 0; stim < 4; ++stim)
        {
            SpringReverb rev = makeWet<SpringReverb>((corner & 1) ? 1.0f : 0.0f,
                                                     (corner & 2) ? 1.0f : 0.0f);
            rev.setModDepth((corner & 4) ? 1.0f : 0.0f);
            rev.setModRate((corner & 8) ? 5.0f : 0.05f);
            White w;
            float peak = 0.0f;
            bool finite = true;
            for (int i = 0; i < static_cast<int>(10.0f * kSR); ++i)
            {
                const float x = stim == 0
                    ? w.next()
                    : static_cast<float>(std::sin(2.0 * kPi * std::fmod(hz[stim] * i / kSR, 1.0)));
                auto [l, r] = rev.process(x);
                finite = finite && std::isfinite(l) && std::isfinite(r);
                peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
            }
            INFO("corner " << corner << ", stimulus " << stim << ": peak " << peak);
            CHECK(finite);
            CHECK(peak <= SpringReverb::kMaxOutput);
        }
}

TEST_CASE("SpringReverb: a sine parked on the strongest modes stays within kMaxOutput",
          "[springreverb][stability]")
{
    // The worst case of the ceiling's derivation: T60 30 s, no damping,
    // loops at rest, the sine exactly on a mode.  The two frequencies come
    // from evaluating the network's transfer function at 48 kHz: its
    // strongest mode, and one near the top where the moving decorrelators
    // add much more.  150 s = 5 T60s of build-up and 8 cycles of the slowest
    // decorrelator.
    // A mode is only 1/T60 wide, so the test also checks that it still hits
    // one: 20 dB above the broadband gain √(30 / 3.87) = 2.8 (peak 3.9 for a
    // sine).  If the network changes, look the modes up again.
    for (double hz : { 4858.43, 20777.40 })
    {
        SpringReverb rev = makeWet<SpringReverb>(1.0f, 0.0f);
        rev.setModDepth(0.0f);
        float peak = 0.0f;
        double ph = 0.0;
        for (int i = 0; i < static_cast<int>(150.0f * kSR); ++i)
        {
            auto [l, r] = rev.process(static_cast<float>(std::sin(2.0 * kPi * ph)));
            ph += hz / kSR;
            ph -= std::floor(ph);
            peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
        }
        INFO(hz << " Hz: peak " << peak);
        CHECK(peak >= 39.0f);
        CHECK(peak <= SpringReverb::kMaxOutput);
    }
}

TEST_CASE("SpringReverb: the tail dies away to silence, also after a freeze", "[springreverb]")
{
    // Size 0 (T60 0.5 s): 5 s are 10 T60s, −600 dB, so only the anti-
    // denormal offset is left.  It enters at 1e−25 per state and sample and
    // passes ≈ 100 states and the loops' gain 1/(1 − g) ≤ 2 → below 1e−22;
    // 1e−20 is the bound HallReverb's silence tests use.
    SpringReverb rev = makeWet<SpringReverb>(0.0f, 0.0f);
    White w;
    for (int pass = 0; pass < 2; ++pass)
    {
        for (int i = 0; i < 48000; ++i)
            rev.process(w.next());
        if (pass == 1)
        {
            rev.setFreeze(true);
            for (int i = 0; i < 96000; ++i)
                rev.process(0.0f);
            rev.setFreeze(false);
        }
        for (int i = 0; i < static_cast<int>(5.0f * kSR); ++i)
            rev.process(0.0f);
        float peak = 0.0f;
        for (int i = 0; i < 4800; ++i)
        {
            auto [l, r] = rev.process(0.0f);
            peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
        }
        INFO((pass == 0 ? "plain" : "after a freeze") << ": " << peak);
        REQUIRE(peak < 1e-20f);
    }
}

TEST_CASE("SpringReverb: DC does not build up", "[springreverb]")
{
    // A full-scale DC input for 20 s at the longest decay, then frozen for
    // 20 s: the mean output must stay below 1e−3 of it (−60 dB, the level at
    // which a decay counts as over).
    SpringReverb rev = makeWet<SpringReverb>(1.0f, 0.0f);
    auto mean = [&](float x) {
        double sl = 0.0, sr = 0.0;
        for (int i = 0; i < 48000; ++i)
        {
            auto [l, r] = rev.process(x);
            sl += l;
            sr += r;
        }
        return std::max(std::fabs(sl), std::fabs(sr)) / 48000.0;
    };
    double dc = 0.0;
    for (int i = 0; i < 20; ++i)
        dc = mean(1.0f);
    REQUIRE(dc < 1e-3);
    rev.setFreeze(true);
    for (int i = 0; i < 20; ++i)
        dc = mean(1.0f);
    REQUIRE(dc < 1e-3);
}

TEST_CASE("SpringReverb: dry/wet mix 0 passes the input bit-exact", "[springreverb]")
{
    SpringReverb rev;
    rev.prepare(kSR);
    rev.setMix(0.0f);
    White w;
    for (int i = 0; i < 10000; ++i)
    {
        const float x = w.next();
        auto [l, r] = rev.process(x);
        REQUIRE(l == x);
        REQUIRE(r == x);
    }
}

TEST_CASE("SpringReverb: reset matches a freshly prepared instance", "[springreverb]")
{
    // Also when the reset comes in the middle of a freeze ramp, at a rate
    // where the allpass steps span two samples.
    for (float sr : { kSR, 96000.0f })
    {
        SpringReverb a = makeWet<SpringReverb>(0.6f, 0.4f, sr);
        SpringReverb b = makeWet<SpringReverb>(0.6f, 0.4f, sr);
        White w;
        for (int i = 0; i < 20001; ++i)
            a.process(w.next());
        a.setFreeze(true);
        for (int i = 0; i < 100; ++i)
            a.process(w.next());
        a.setFreeze(false);
        a.reset();
        bool same = true;
        for (int i = 0; i < 20000; ++i)
        {
            const float x = w.next();
            same = same && a.process(x) == b.process(x);
        }
        REQUIRE(same);
    }
}

TEST_CASE("SpringReverb: settings survive prepare() and clamp to their ranges", "[springreverb]")
{
    auto same = [](SpringReverb& a, SpringReverb& b) {
        White w;
        for (int i = 0; i < 20000; ++i)
        {
            const float x = w.next();
            if (a.process(x) != b.process(x))
                return false;
        }
        return true;
    };
    auto set = [](SpringReverb& r, float size, float damp, float pre, float depth, float rate,
                  float mix) {
        r.setSize(size); r.setDamp(damp); r.setPreDelay(pre);
        r.setModDepth(depth); r.setModRate(rate); r.setMix(mix);
    };
    SpringReverb a, b;
    set(a, 0.2f, 0.7f, 0.01f, 0.9f, 2.0f, 0.8f);
    a.prepare(kSR);
    b.prepare(kSR);
    set(b, 0.2f, 0.7f, 0.01f, 0.9f, 2.0f, 0.8f);
    b.reset();
    REQUIRE(same(a, b));

    SpringReverb lo, loRef, hi, hiRef;
    set(lo, -3.0f, -1.0f, -1.0f, -2.0f, 0.0f, 9.0f);
    set(loRef, 0.0f, 0.0f, 0.0f, 0.0f, 0.05f, 1.0f);
    set(hi, 5.0f, 4.0f, 7.0f, 3.0f, 99.0f, 9.0f);
    set(hiRef, 1.0f, 1.0f, 0.12f, 1.0f, 5.0f, 1.0f);
    REQUIRE(same(lo, loRef));
    REQUIRE(same(hi, hiRef));
}

TEST_CASE("SpringReverb: default-constructible, no subnormals in a silent tail", "[springreverb]")
{
    // Seen from the output only: 10 s of silence at T60 0.5 s.  The input
    // DC blockers inject their own 1e−25, which already keeps the network
    // out of the subnormals, so this does not prove that each of
    // SpringReverb's own offsets is needed.
    SpringReverb rev;
    rev.setSize(0.0f);
    rev.setDamp(1.0f);
    rev.setMix(1.0f);
    rev.process(1.0f);
    bool subnormal = false;
    for (int i = 0; i < 441000; ++i)
    {
        auto [l, r] = rev.process(0.0f);
        subnormal = subnormal || std::fpclassify(l) == FP_SUBNORMAL
                    || std::fpclassify(r) == FP_SUBNORMAL;
    }
    REQUIRE_FALSE(subnormal);
}
