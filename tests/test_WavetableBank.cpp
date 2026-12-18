#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/WavetableBank.h>
#include "WavetableAnalysis.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <vector>

using ideath::WavetableBank;
namespace wa = wavetable_analysis;

namespace {

constexpr float kSr = 44100.0f;
constexpr int kFft = 65536;
constexpr float kEpsF = 5.96e-8f; // 2⁻²⁴, float rounding unit

// Increment at which level L plays alone (crossfade weight t = 0):
// |inc|·4·512 = 2^L.
float pureIncrement(int level) { return std::ldexp(1.0f, level) / 2048.0f; }

std::vector<float> sawAmps(int count)
{
    std::vector<float> a(static_cast<size_t>(count));
    for (int h = 1; h <= count; ++h)
        a[static_cast<size_t>(h - 1)] = 1.0f / static_cast<float>(h);
    return a;
}

// Builds `frames` frames with the given amplitude/phase sets (frame f uses
// amps[f % amps.size()]) and swaps at once.
void buildHarmonics(WavetableBank& bank, const std::vector<std::vector<float>>& amps,
                    const std::vector<std::vector<float>>& phases, int frames)
{
    bank.setSwapTime(0.0f);
    REQUIRE(bank.beginBuild(frames));
    for (int f = 0; f < frames; ++f)
    {
        const auto& a = amps[static_cast<size_t>(f) % amps.size()];
        const float* p = phases.empty() ? nullptr : phases[static_cast<size_t>(f) % phases.size()].data();
        REQUIRE(bank.setFrameHarmonics(f, a.data(), p, static_cast<int>(a.size())));
    }
    REQUIRE(bank.buildAll());
}

// Table of level L of frame position fp, read back at its own sample points.
std::vector<float> levelTable(const WavetableBank& bank, int level, float fp)
{
    auto read = [&](double p, float i) { return bank.readAt(p, i, fp); };
    return wa::extractTable(read, WavetableBank::levelSize(level), pureIncrement(level));
}

double maxAbs(const std::vector<float>& t)
{
    double m = 0.0;
    for (float x : t)
        m = std::max(m, static_cast<double>(std::fabs(x)));
    return m;
}

// Bound on the error of one stored harmonic coefficient:
//  - 16-bit quantisation: each entry errs by ≤ ½ LSB = peak/65534, and a
//    DFT coefficient (2/N)·Σ e_i·e^{…} is ≤ 2·max|e| = peak/32767;
//  - float synthesis: the half-size FFT has log₂M stages plus the pack and
//    unpack, each rounding by ≤ 2ε of the largest magnitude in flight
//    (≤ Σ|X| = ½·1.053·Σ|aₕ|), and the coefficient is ≤ 2× that.
double coefficientTolerance(double peak, int level, double sumAbsAmp)
{
    const int m = WavetableBank::levelSize(level) / 2;
    const double stages = std::log2(static_cast<double>(m)) + 2.0;
    return peak / 32767.0 + 2.0 * stages * 2.0 * kEpsF * 0.5 * 1.053 * sumAbsAmp;
}

} // namespace

// ---------------------------------------------------------------------------
// Lifecycle and contract numbers
// ---------------------------------------------------------------------------

TEST_CASE("WavetableBank: empty bank reads silence", "[wtbank]")
{
    WavetableBank bank;
    bank.prepare(kSr);
    REQUIRE(bank.capacity() == 16);
    REQUIRE(bank.frameCount() == 0);
    for (int i = 0; i < 100; ++i)
        REQUIRE(bank.readAt(i * 0.0137, 0.01f, 0.0f) == 0.0f);
}

TEST_CASE("WavetableBank: level layout and memory figures", "[wtbank]")
{
    // Spec: H_L = 512/2^L in max(8·H_L, 64) samples.
    const int sizes[] = {4096, 2048, 1024, 512, 256, 128, 64, 64, 64, 64};
    int total = 0;
    for (int l = 0; l < WavetableBank::kLevels; ++l)
    {
        REQUIRE(WavetableBank::levelHarmonics(l) == (512 >> l));
        REQUIRE(WavetableBank::levelSize(l) == sizes[l]);
        total += sizes[l];
    }
    REQUIRE(total == 8320);
    // Header figures: 2 banks × (8320 × 2 B + 10 × 4 B) per frame + 20 KiB.
    REQUIRE(WavetableBank::memoryBytes(16) == 554240);
    REQUIRE(WavetableBank::memoryBytes(64) == 2155520);

    REQUIRE(WavetableBank(0).capacity() == 1);
    REQUIRE(WavetableBank(1000).capacity() == WavetableBank::kMaxFrames);
}

// ---------------------------------------------------------------------------
// Band limit and amplitude reproduction, per level
// ---------------------------------------------------------------------------

TEST_CASE("WavetableBank: harmonic frames reproduce amplitude and phase on every level", "[wtbank]")
{
    // Two frames: a saw (all 512 harmonics, 1/h) and a sparse set with
    // arbitrary phases.  At the pure increment of each level the read-back
    // table's coefficient C_j, times the interpolation droop sinc²(j/N),
    // must equal aₕ·e^{i(φₕ − π/2)} for every j ≤ H_L, and nothing above H_L
    // may be stored (the level's band limit).
    std::vector<float> saw = sawAmps(512);
    std::vector<float> sawPh(512, 0.0f);
    std::vector<float> sparse(300, 0.0f), sparsePh(300, 0.0f);
    const int picks[] = {1, 2, 3, 5, 8, 13, 21, 34, 55, 89, 144, 233, 299};
    for (int i = 0; i < 13; ++i)
    {
        sparse[static_cast<size_t>(picks[i] - 1)] = 0.9f / (1.0f + 0.1f * i);
        sparsePh[static_cast<size_t>(picks[i] - 1)] = 0.7f * static_cast<float>(i) - 2.0f;
    }
    WavetableBank bank(2);
    bank.prepare(kSr);
    buildHarmonics(bank, {saw, sparse}, {sawPh, sparsePh}, 2);
    REQUIRE(bank.frameCount() == 2);

    for (int frame = 0; frame < 2; ++frame)
    {
        const auto& amps = frame == 0 ? saw : sparse;
        const auto& phs = frame == 0 ? sawPh : sparsePh;
        double sumAbs = 0.0;
        for (float a : amps)
            sumAbs += std::fabs(a);
        for (int l = 0; l < WavetableBank::kLevels; ++l)
        {
            const auto table = levelTable(bank, l, static_cast<float>(frame));
            const int n = WavetableBank::levelSize(l);
            const auto c = wa::harmonicCoefficients(table);
            const double tol = coefficientTolerance(maxAbs(table), l, sumAbs);
            INFO("frame " << frame << " level " << l << " tol " << tol);
            REQUIRE(std::abs(c[0]) <= tol); // DC removed
            for (int j = 1; j <= n / 2; ++j)
            {
                const double s = wa::sinc(static_cast<double>(j) / n);
                std::complex<double> expected{};
                if (j <= WavetableBank::levelHarmonics(l) && j <= static_cast<int>(amps.size()))
                    expected = std::polar(static_cast<double>(amps[static_cast<size_t>(j - 1)]),
                                          static_cast<double>(phs[static_cast<size_t>(j - 1)]) - 0.5 * M_PI);
                INFO("harmonic " << j);
                REQUIRE(std::abs(c[static_cast<size_t>(j)] * (s * s) - expected) <= tol);
            }
        }
    }
}

TEST_CASE("WavetableBank: sample frames are split into their DFT harmonics", "[wtbank]")
{
    // A naive (aliased) saw, an offset band-limited mix, and odd / even
    // non-power-of-two lengths.  Reference: direct DFT of the source in
    // double, C_h = (2/L)·Σ x[n]·e^{−2πihn/L} for 1 ≤ h ≤ (L − 1)/2, no DC.
    struct Case
    {
        int length;
        int kind; // 0 naive saw, 1 band-limited mix + DC offset
    };
    const Case cases[] = {{2048, 0}, {1024, 1}, {1000, 0}, {777, 1}, {7, 1}, {2, 0}, {600, 0}};
    for (const auto& cs : cases)
    {
        const int len = cs.length;
        std::vector<float> x(static_cast<size_t>(len));
        for (int i = 0; i < len; ++i)
        {
            const double ph = static_cast<double>(i) / len;
            x[static_cast<size_t>(i)] = cs.kind == 0
                ? static_cast<float>(2.0 * ph - 1.0)
                : static_cast<float>(0.3 + 0.5 * std::sin(2 * M_PI * ph + 0.4) + 0.25 * std::sin(2 * M_PI * 3 * ph - 1.1));
        }
        WavetableBank bank(1);
        bank.prepare(kSr);
        bank.setSwapTime(0.0f);
        REQUIRE(bank.beginBuild(1));
        REQUIRE(bank.setFrameSamples(0, x.data(), len));
        REQUIRE(bank.buildAll());

        const int keep = std::min(512, (len - 1) / 2);
        std::vector<std::complex<double>> ref(static_cast<size_t>(keep + 1));
        double sumAbs = 0.0;
        for (int h = 1; h <= keep; ++h)
        {
            std::complex<double> acc{};
            for (int i = 0; i < len; ++i)
                acc += static_cast<double>(x[static_cast<size_t>(i)]) * std::polar(1.0, -2.0 * M_PI * h * i / len);
            ref[static_cast<size_t>(h)] = acc * (2.0 / len);
            sumAbs += std::abs(ref[static_cast<size_t>(h)]);
        }
        for (int l = 0; l < WavetableBank::kLevels; ++l)
        {
            const auto table = levelTable(bank, l, 0.0f);
            const int n = WavetableBank::levelSize(l);
            const auto c = wa::harmonicCoefficients(table);
            // Analysis adds its own rounding to each kept coefficient.  The
            // power-of-two path is a float FFT: log₂L ≤ 11 stages, each
            // rounding by ≤ 2ε of the largest magnitude in flight (≤ Σ|x| =
            // L·max|x|), times 2/L for the coefficient: ≤ 4·11·ε·max|x|,
            // max|x| ≤ 1.05 for both sources here.  The direct DFT sums in
            // double and rounds the coefficient to float once (≤ ε·|C| ≤
            // ε·2.1), well inside the same term.
            const double analysis = 4.0 * 11.0 * kEpsF * 1.05;
            const double tol = coefficientTolerance(maxAbs(table), l, sumAbs) + analysis;
            INFO("length " << len << " level " << l << " tol " << tol);
            REQUIRE(std::abs(c[0]) <= tol);
            for (int j = 1; j <= n / 2; ++j)
            {
                const double s = wa::sinc(static_cast<double>(j) / n);
                const std::complex<double> expected =
                    (j <= keep && j <= WavetableBank::levelHarmonics(l)) ? ref[static_cast<size_t>(j)]
                                                                         : std::complex<double>{};
                INFO("harmonic " << j);
                REQUIRE(std::abs(c[static_cast<size_t>(j)] * (s * s) - expected) <= tol);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Played output: crossfade weights, alias, direction
// ---------------------------------------------------------------------------

namespace {

// Crossfade position of a read at |inc|: level L and weight t of L + 1.
void levelAndWeight(float inc, int& level, double& t)
{
    const double u = std::fabs(inc) * 2048.0;
    level = 0;
    t = 0.0;
    if (u > 1.0)
    {
        level = static_cast<int>(std::ceil(std::log2(u))) - 1;
        t = u / std::ldexp(1.0, level) - 1.0;
    }
}

std::vector<float> periodicRead(const WavetableBank& bank, int k, float fp, bool reverse = false)
{
    const float inc = static_cast<float>(k) / kFft;
    std::vector<float> y(kFft);
    for (int n = 0; n < kFft; ++n)
    {
        const double ph = static_cast<double>(n) * k / kFft;
        y[static_cast<size_t>(n)] = reverse ? bank.readAt(-ph, -inc, fp) : bank.readAt(ph, inc, fp);
    }
    return y;
}

} // namespace

TEST_CASE("WavetableBank: played harmonics follow the level crossfade", "[wtbank]")
{
    // Exactly periodic read at k/F (k odd).  Harmonic h ≤ H_{L+1} is in both
    // crossfaded levels at its given amplitude (droop compensated), so it
    // plays at aₕ; H_{L+1} < h ≤ H_L only in level L, at (1 − t)·aₕ.
    // Tolerance per harmonic: the two levels' coefficient bounds (above),
    // plus interpolation images that fold exactly onto harmonic h's bin —
    // image q·N ± h of harmonic h lands on bin ±h·k when q·N is a multiple
    // of F — at most aₕ·Σ_s sinc²(s·F/N ± h/N)/sinc²(h/N).
    const auto saw = sawAmps(512);
    WavetableBank bank(1);
    bank.prepare(kSr);
    buildHarmonics(bank, {saw}, {}, 1);
    double sumAbs = 0.0;
    for (float a : saw)
        sumAbs += a;

    for (int k : {7, 61, 345, 1489, 3001, 5945, 9999, 18001, 30001})
    {
        const float inc = static_cast<float>(k) / kFft;
        int level = 0;
        double t = 0.0;
        levelAndWeight(inc, level, t);
        const auto y = periodicRead(bank, k, 0.0f);
        std::vector<std::complex<double>> a(y.begin(), y.end());
        pitch_analysis::fftInPlace(a);

        const auto tL = levelTable(bank, level, 0.0f);
        double tol = coefficientTolerance(maxAbs(tL), level, sumAbs);
        if (level + 1 < WavetableBank::kLevels)
            tol += coefficientTolerance(maxAbs(levelTable(bank, level + 1, 0.0f)), level + 1, sumAbs);
        const int hTop = WavetableBank::levelHarmonics(level);
        const int hNext = level + 1 < WavetableBank::kLevels ? WavetableBank::levelHarmonics(level + 1) : 0;
        for (int h = 1; h <= hTop && static_cast<long>(h) * k < kFft / 2; ++h)
        {
            const double ah = saw[static_cast<size_t>(h - 1)];
            const double expected = (h <= hNext ? 1.0 : 1.0 - t) * ah;
            double coincident = 0.0;
            for (int lv : {level, level + 1})
            {
                if (lv >= WavetableBank::kLevels)
                    continue;
                const int n = WavetableBank::levelSize(lv);
                const double nu = static_cast<double>(h) / n;
                const double s0 = wa::sinc(nu);
                for (int s = 1; s <= 64; ++s)
                    for (int sign : {1, -1})
                    {
                        const double q = static_cast<double>(s) * kFft / n;
                        const double sq = wa::sinc(q - sign * nu);
                        coincident += ah * sq * sq / (s0 * s0);
                    }
            }
            const double measured = 2.0 * std::abs(a[static_cast<size_t>(h) * static_cast<size_t>(k)]) / kFft;
            INFO("k " << k << " level " << level << " t " << t << " harmonic " << h);
            REQUIRE(std::fabs(measured - expected) <= tol + coincident);
        }
    }
}

TEST_CASE("WavetableBank: alias is bounded by interpolation images, forward and reversed", "[wtbank][antialias]")
{
    // The played signal is (1 − t)·(level L read) + t·(level L+1 read).  Each
    // level's alias is bounded from its own table (Minkowski bound in
    // WavetableAnalysis.h); the two add as vectors, so the alias energy is
    // ≤ ((1 − t)·root_L + t·root_L+1)².  Float rounding of the blend and the
    // output: ≤ 3 roundings of 2⁻²⁴ of the peak per sample, energy ≤
    // 9·(2⁻²⁴·peak)² — added as a third Minkowski term.  A reversed read is
    // the forward read mirrored in time: same alias to float rounding.
    const auto saw = sawAmps(512);
    std::vector<float> flat(512, 0.05f);
    for (const auto& amps : {saw, flat})
    {
        WavetableBank bank(1);
        bank.prepare(kSr);
        buildHarmonics(bank, {amps}, {}, 1);
        for (int k : {7, 61, 345, 1489, 3001, 5945, 9999, 18001, 30001})
        {
            const float inc = static_cast<float>(k) / kFft;
            int level = 0;
            double t = 0.0;
            levelAndWeight(inc, level, t);
            const auto tL = levelTable(bank, level, 0.0f);
            double root = wa::imageEnergy(tL, inc, kFft, 1.0 - t).aliasRoot;
            double peak = maxAbs(tL);
            if (level + 1 < WavetableBank::kLevels)
            {
                const auto tN = levelTable(bank, level + 1, 0.0f);
                root += wa::imageEnergy(tN, inc, kFft, t).aliasRoot;
                peak = std::max(peak, maxAbs(tN));
            }
            root += 3.0 * kEpsF * peak;
            const auto fwd = wa::measuredEnergy(periodicRead(bank, k, 0.0f), k);
            const auto rev = wa::measuredEnergy(periodicRead(bank, k, 0.0f, true), k);
            INFO("k " << k << " level " << level << " t " << t << " fwd " << wa::toDb(fwd.alias / fwd.harmonic)
                      << " dB, bound " << wa::toDb(root * root / fwd.harmonic) << " dB");
            REQUIRE(fwd.alias <= root * root);
            REQUIRE(rev.alias <= root * root);
            // Mirror identity: 0.01 dB (0.23 %) is far above rounding.
            REQUIRE(std::fabs(wa::toDb(rev.alias / rev.harmonic) - wa::toDb(fwd.alias / fwd.harmonic)) < 0.01);
        }
    }
}

TEST_CASE("WavetableBank: mipmap depends on |increment|; silent at and above Nyquist", "[wtbank]")
{
    const auto saw = sawAmps(512);
    WavetableBank bank(2);
    bank.prepare(kSr);
    buildHarmonics(bank, {saw, sawAmps(40)}, {}, 2);
    for (int i = 0; i < 300; ++i)
    {
        const float inc = 0.4999f * std::pow(1.03f, -static_cast<float>(i));
        for (double ph : {0.0, 0.2, 0.61, 0.97})
            for (float fp : {0.0f, 0.4f, 1.0f})
                REQUIRE(bank.readAt(ph, -inc, fp) == bank.readAt(ph, inc, fp));
    }
    // |inc| ≥ 1/2: even the fundamental is at or above Nyquist → 0.
    for (float inc : {0.5f, -0.5f, 0.75f, 3.0f, std::numeric_limits<float>::infinity()})
        REQUIRE(bank.readAt(0.25, inc, 0.0f) == 0.0f);
    // Just below 1/2 the fundamental has faded almost out: level 9 (the
    // fundamental alone, 64 samples) blended toward silence by t =
    // 2048·|inc|/512 − 1.  At φ = 0.25 the read hits a stored sample: the
    // fundamental (amplitude 1) × droop pre-compensation 1/sinc²(1/64)
    // (1.0008), within ½ LSB (1/65534); then × (1 − t) with ≤ 3 roundings.
    const double t9 = 2048.0 * static_cast<double>(0.49988f) / 512.0 - 1.0;
    const double droop9 = 1.0 / (wa::sinc(1.0 / 64) * wa::sinc(1.0 / 64));
    const double edge = (1.0 - t9) * droop9 * (1.0 + 1.0 / 65534) + 3.0 * kEpsF * droop9;
    REQUIRE(std::fabs(bank.readAt(0.25, 0.49988f, 0.0f)) <= edge);
}

TEST_CASE("WavetableBank: through-zero phase modulation stays below the stationary alias", "[wtbank][antialias]")
{
    // As the MultiShapeWavetable test: pure PM through zero at fm = 2 Hz is
    // locally a stationary read, so its alias ratio is at most the largest
    // stationary alias ratio over the increments visited.  Stationary ratio
    // at |inc|: alias from the crossfaded levels' images (vector sum of the
    // two levels' energy-sum roots) over the blend's in-band energy.
    const auto saw = sawAmps(512);
    WavetableBank bank(1);
    bank.prepare(kSr);
    buildHarmonics(bank, {saw}, {}, 1);
    const int j = 3;
    for (double fmax : {1000.0, 3000.0, 8000.0})
    {
        const double incMax = fmax / kSr;
        const double amp = incMax / (2.0 * M_PI * j / kFft);
        std::vector<float> y(kFft);
        for (int n = 0; n < kFft; ++n)
        {
            const double th = 2.0 * M_PI * n * j / kFft;
            y[static_cast<size_t>(n)] = bank.readAt(amp * std::sin(th), static_cast<float>(incMax * std::cos(th)), 0.0f);
        }
        double worst = 0.0;
        for (int i = 0; i <= 400; ++i)
        {
            const float inc = static_cast<float>(incMax * i / 400.0);
            int level = 0;
            double t = 0.0;
            levelAndWeight(inc, level, t);
            // Aperiodic read: image energies within a level add (pass a huge
            // F so no image counts as coinciding); the two levels' alias
            // vectors add (Minkowski).  In-band energy of the blend follows
            // from the crossfade rule tested above: aₕ for h ≤ H_{L+1},
            // (1 − t)·aₕ above.
            double aliasRoot = wa::imageEnergy(levelTable(bank, level, 0.0f), inc, 1 << 30, 1.0 - t).aliasRoot;
            const int hNext = level + 1 < WavetableBank::kLevels ? WavetableBank::levelHarmonics(level + 1) : 0;
            if (level + 1 < WavetableBank::kLevels)
                aliasRoot += wa::imageEnergy(levelTable(bank, level + 1, 0.0f), inc, 1 << 30, t).aliasRoot;
            double harmonic = 0.0;
            for (int h = 1; h <= WavetableBank::levelHarmonics(level); ++h)
            {
                const double a = (h <= hNext ? 1.0 : 1.0 - t) * saw[static_cast<size_t>(h - 1)];
                harmonic += a * a;
            }
            worst = std::max(worst, aliasRoot * aliasRoot / harmonic);
        }
        const double measured = wa::measuredAliasRatio(y, j);
        INFO("fmax " << fmax << " measured " << wa::toDb(measured) << " worst stationary " << wa::toDb(worst));
        REQUIRE(measured <= worst);
    }
}

// ---------------------------------------------------------------------------
// Frame crossfade
// ---------------------------------------------------------------------------

TEST_CASE("WavetableBank: frame position crossfades adjacent frames linearly", "[wtbank]")
{
    // readAt at f + x is (1 − x)·frame f + x·frame f+1 at every phase and
    // increment.  The read blends the frames inside each of the two
    // crossfaded levels and then blends the levels (3 float operations per
    // lerp, 9 in all), the integer-position reads blend only the levels, so
    // the two paths differ by ≤ 9 roundings of 2⁻²⁴ of the largest value
    // in flight — every stored value is ≤ 1.053·Σaₕ of its frame (see the
    // output-bound test).
    std::vector<std::vector<float>> amps;
    for (int f = 0; f < 4; ++f)
    {
        std::vector<float> a(64);
        for (int h = 1; h <= 64; ++h)
            a[static_cast<size_t>(h - 1)] = (h % (f + 1) == 0 ? 1.0f : 0.2f) / static_cast<float>(h);
        amps.push_back(a);
    }
    WavetableBank bank(4);
    bank.prepare(kSr);
    buildHarmonics(bank, amps, {}, 4);
    double sumMax = 0.0;
    for (const auto& a : amps)
    {
        double sum = 0.0;
        for (float v : a)
            sum += std::fabs(v);
        sumMax = std::max(sumMax, sum);
    }
    const double tol = 9.0 * kEpsF * 1.0530 * sumMax;

    for (float inc : {0.0003f, 0.004f, 0.02f, -0.11f})
        for (int i = 0; i < 200; ++i)
        {
            const double ph = i * 0.0173 - 1.0;
            for (float pos : {0.25f, 1.5f, 2.875f})
            {
                const int f0 = static_cast<int>(pos);
                const double x = pos - f0;
                const float a = bank.readAt(ph, inc, static_cast<float>(f0));
                const float b = bank.readAt(ph, inc, static_cast<float>(f0 + 1));
                const double expected = a + x * (b - a);
                REQUIRE_THAT(bank.readAt(ph, inc, pos), Catch::Matchers::WithinAbs(expected, tol));
            }
        }
    // Clamping and NaN: below 0 → frame 0, above count − 1 → last frame.
    REQUIRE(bank.readAt(0.3, 0.01f, -2.0f) == bank.readAt(0.3, 0.01f, 0.0f));
    REQUIRE(bank.readAt(0.3, 0.01f, 99.0f) == bank.readAt(0.3, 0.01f, 3.0f));
    REQUIRE(bank.readAt(0.3, 0.01f, std::numeric_limits<float>::quiet_NaN()) == bank.readAt(0.3, 0.01f, 0.0f));
    REQUIRE(bank.readAt(std::nan(""), 0.01f, 1.0f) == bank.readAt(0.0, 0.01f, 1.0f));
    REQUIRE(bank.readAt(0.3, std::numeric_limits<float>::quiet_NaN(), 1.0f) == bank.readAt(0.3, 0.0f, 1.0f));
    REQUIRE(bank.readAt(-1e-20, 0.01f, 1.0f) == bank.readAt(0.0, 0.01f, 1.0f));
}

// ---------------------------------------------------------------------------
// Stepwise rebuild
// ---------------------------------------------------------------------------

namespace {

// Analytic work of one frame's synthesis: per level, with M = N/2, fill +
// bit reversal + peak + quantise (M units each) and log₂M butterfly stages
// of M/2 butterflies.
long synthesisWork()
{
    long w = 0;
    for (int l = 0; l < WavetableBank::kLevels; ++l)
    {
        const long m = WavetableBank::levelSize(l) / 2;
        w += 4 * m + (m / 2) * static_cast<long>(std::log2(static_cast<double>(m)));
    }
    return w;
}

} // namespace

TEST_CASE("WavetableBank: each buildStep stays within its work budget", "[wtbank][build]")
{
    // Harmonic frames: 512 units (spectrum) + synthesis.  Power-of-two
    // sample frames of length L: copy, bit reversal (L each), log₂L stages of
    // L/2 butterflies, extraction (512).  Other lengths: clear (512) + L per
    // harmonic kept.  No call may do more than max(budget, kMaxChunkWork).
    REQUIRE(synthesisWork() == 37312);
    std::vector<float> src2048(2048), src1000(1000);
    for (size_t i = 0; i < src2048.size(); ++i)
        src2048[i] = static_cast<float>(std::sin(0.01 * static_cast<double>(i * i)));
    for (size_t i = 0; i < src1000.size(); ++i)
        src1000[i] = static_cast<float>(std::cos(0.02 * static_cast<double>(i)));
    const auto saw = sawAmps(512);

    for (int budget : {1, 100, 2048, 5000, 32768, 1 << 20})
    {
        WavetableBank bank(3);
        bank.prepare(kSr);
        REQUIRE(bank.beginBuild(3));
        REQUIRE(bank.setFrameHarmonics(0, saw.data(), nullptr, 512));
        REQUIRE(bank.setFrameSamples(1, src2048.data(), 2048));
        REQUIRE(bank.setFrameSamples(2, src1000.data(), 1000));
        long total = 0;
        int calls = 0;
        bool done = false;
        while (!done)
        {
            done = bank.buildStep(budget);
            ++calls;
            REQUIRE(bank.lastStepWork() > 0);
            REQUIRE(bank.lastStepWork() <= std::max(budget, WavetableBank::kMaxChunkWork));
            total += bank.lastStepWork();
            REQUIRE(calls < 100000);
        }
        const long expected = (512 + synthesisWork()) + (2048 + 2048 + 11 * 1024 + 512 + synthesisWork())
                              + (512 + 499L * 1000 + synthesisWork());
        REQUIRE(total == expected);
        REQUIRE_FALSE(bank.isBuilding());
        REQUIRE(bank.frameCount() == 3);
        // Large budgets finish in one call; small ones need ≥ total/budget.
        if (budget >= expected)
            REQUIRE(calls == 1);
        else
            REQUIRE(calls >= expected / std::max(budget, WavetableBank::kMaxChunkWork));
    }
}

TEST_CASE("WavetableBank: the previous bank plays unchanged until the rebuild completes", "[wtbank][build]")
{
    // Reference: a second bank holding only A.  While B is being built in
    // small steps, every read of the rebuilding bank must equal the
    // reference bit for bit.
    const auto saw = sawAmps(512);
    std::vector<float> square(512, 0.0f);
    for (int h = 1; h <= 512; h += 2)
        square[static_cast<size_t>(h - 1)] = 1.0f / static_cast<float>(h);

    WavetableBank bank(8), reference(8);
    bank.prepare(kSr);
    reference.prepare(kSr);
    buildHarmonics(bank, {saw}, {}, 8);
    buildHarmonics(reference, {saw}, {}, 8);
    bank.setSwapTime(0.01f);

    REQUIRE(bank.beginBuild(8));
    for (int f = 0; f < 8; ++f)
        REQUIRE(bank.setFrameHarmonics(f, square.data(), nullptr, 512));
    double phase = 0.0;
    const float inc = 220.0f / kSr;
    int steps = 0;
    while (true)
    {
        const bool done = bank.buildStep(3000);
        ++steps;
        if (done)
            break;
        for (int i = 0; i < 64; ++i) // one 64-sample block per step
        {
            const float fp = static_cast<float>(i % 8) * 0.9f;
            REQUIRE(bank.readAt(phase, inc, fp) == reference.readAt(phase, inc, fp));
            bank.advance();
            phase += inc;
        }
    }
    REQUIRE(steps > 10); // the build really spanned many blocks
    REQUIRE(bank.isSwapping());
}

TEST_CASE("WavetableBank: the swap crossfade has no click", "[wtbank][build]")
{
    // Worst case for a swap: B = −A (a saw replaced by the inverted saw).
    // During the crossfade y = A + g·(B − A) with g stepping 1/T per sample
    // (T = round(0.01·sr) = 441), so the sample-to-sample change is
    //   |Δy| ≤ max(|ΔA|, |ΔB|) + max|B − A|/T
    // (plus 3 roundings of 2⁻²⁴ of the peak).  An instant swap would jump by
    // up to max|B − A| = 2·peak — 441× the ramp term.  At the end the
    // output is B alone, bit for bit.
    const auto saw = sawAmps(512);
    std::vector<float> inv(saw);
    for (auto& a : inv)
        a = -a;
    WavetableBank bank(1), refA(1), refB(1);
    for (auto* b : {&bank, &refA, &refB})
        b->prepare(kSr);
    buildHarmonics(bank, {saw}, {}, 1);
    buildHarmonics(refA, {saw}, {}, 1);
    buildHarmonics(refB, {inv}, {}, 1);

    const float inc = 110.0f / kSr;
    double phase = 0.0;
    double maxSlope = 0.0, maxDiff = 0.0, peak = 0.0;
    {
        double ph = 0.0;
        float a0 = refA.readAt(ph, inc, 0.0f), b0 = refB.readAt(ph, inc, 0.0f);
        for (int i = 0; i < 4000; ++i)
        {
            ph += inc;
            const float a1 = refA.readAt(ph, inc, 0.0f), b1 = refB.readAt(ph, inc, 0.0f);
            maxSlope = std::max({maxSlope, static_cast<double>(std::fabs(a1 - a0)), static_cast<double>(std::fabs(b1 - b0))});
            maxDiff = std::max(maxDiff, static_cast<double>(std::fabs(b1 - a1)));
            peak = std::max({peak, static_cast<double>(std::fabs(a1)), static_cast<double>(std::fabs(b1))});
            a0 = a1;
            b0 = b1;
        }
    }

    bank.setSwapTime(0.01f);
    REQUIRE(bank.beginBuild(1));
    REQUIRE(bank.setFrameHarmonics(0, inv.data(), nullptr, 512));
    float prev = bank.readAt(phase, inc, 0.0f);
    REQUIRE(bank.buildStep(1 << 30)); // completes: the swap starts here
    REQUIRE(bank.isSwapping());
    REQUIRE_FALSE(bank.beginBuild(1)); // refused while the crossfade runs

    const int fadeSamples = static_cast<int>(std::lround(0.01 * kSr));
    const double bound = maxSlope + maxDiff / fadeSamples + 3.0 * kEpsF * peak;
    double worstStep = 0.0;
    for (int i = 0; i < fadeSamples + 100; ++i)
    {
        const float y = bank.readAt(phase, inc, 0.0f);
        worstStep = std::max(worstStep, static_cast<double>(std::fabs(y - prev)));
        prev = y;
        bank.advance();
        phase += inc;
        if (i == fadeSamples - 1)
            REQUIRE_FALSE(bank.isSwapping()); // T advances complete it
    }
    INFO("worst step " << worstStep << " bound " << bound << " instant-swap jump up to " << maxDiff);
    REQUIRE(worstStep <= bound);
    REQUIRE(bank.readAt(0.37, inc, 0.0f) == refB.readAt(0.37, inc, 0.0f));
    REQUIRE(bank.beginBuild(1)); // accepted again
}

TEST_CASE("WavetableBank: build API acceptance rules", "[wtbank][build]")
{
    const auto saw = sawAmps(512);
    const std::vector<float> x(100, 0.5f);
    WavetableBank bank(4);
    bank.prepare(kSr);
    bank.setSwapTime(0.0f);

    // Nothing pending.
    REQUIRE_FALSE(bank.buildStep());
    REQUIRE_FALSE(bank.buildAll());
    REQUIRE_FALSE(bank.setFrameHarmonics(0, saw.data(), nullptr, 512)); // no beginBuild yet

    REQUIRE_FALSE(bank.beginBuild(0));
    REQUIRE_FALSE(bank.beginBuild(5)); // over capacity
    REQUIRE(bank.beginBuild(2));
    REQUIRE_FALSE(bank.setFrameHarmonics(2, saw.data(), nullptr, 512)); // frame out of range
    REQUIRE_FALSE(bank.setFrameHarmonics(-1, saw.data(), nullptr, 512));
    REQUIRE_FALSE(bank.setFrameHarmonics(0, nullptr, nullptr, 512));
    REQUIRE_FALSE(bank.setFrameSamples(0, x.data(), 1));      // too short
    REQUIRE_FALSE(bank.setFrameSamples(0, x.data(), 2049));   // too long
    REQUIRE(bank.setFrameHarmonics(0, saw.data(), nullptr, 9999)); // extra entries ignored
    REQUIRE(bank.isBuilding());
    REQUIRE_FALSE(bank.buildStep(10)); // first step: staging closes
    REQUIRE_FALSE(bank.setFrameSamples(1, x.data(), 100));
    REQUIRE(bank.buildAll());
    REQUIRE(bank.frameCount() == 2);
    // Frame 1 was never set: silent.
    for (int i = 0; i < 50; ++i)
        REQUIRE(bank.readAt(i * 0.021, 0.003f, 1.0f) == 0.0f);

    // Restart: a second beginBuild mid-build discards the first.
    std::vector<float> sine(1, 0.8f);
    REQUIRE(bank.beginBuild(3));
    REQUIRE(bank.setFrameHarmonics(0, saw.data(), nullptr, 512));
    REQUIRE_FALSE(bank.buildStep(5000));
    REQUIRE(bank.beginBuild(1));
    REQUIRE(bank.setFrameHarmonics(0, sine.data(), nullptr, 1));
    REQUIRE(bank.buildAll());
    REQUIRE(bank.frameCount() == 1);
    // A pure sine of amplitude 0.8 at level 0 (a slow read): linear
    // interpolation sags by ≤ π²/(2N²) of the amplitude (N = 4096), the
    // droop pre-compensation raises the stored sine by 1/sinc²(1/N) − 1 ≈
    // π²/(3N²), quantisation adds ≤ ½ LSB = 1/65534 of the peak, and the
    // float read (lerp, scale) ≤ 4 roundings of u = 2⁻²⁴.
    for (int i = 0; i < 100; ++i)
    {
        const double ph = i * 0.0123;
        REQUIRE_THAT(bank.readAt(ph, 0.0001f, 0.0f),
                     Catch::Matchers::WithinAbs(0.8 * std::sin(2 * M_PI * ph), 0.8 * (M_PI * M_PI / (2.0 * 4096 * 4096) + M_PI * M_PI / (3.0 * 4096 * 4096) + 1.0 / 65534 + 4 * kEpsF)));
    }

    // Non-finite inputs read as 0.
    const float bad[3] = {std::numeric_limits<float>::quiet_NaN(), 0.5f, std::numeric_limits<float>::infinity()};
    REQUIRE(bank.beginBuild(1));
    REQUIRE(bank.setFrameHarmonics(0, bad, bad, 3));
    REQUIRE(bank.buildAll());
    // Only harmonic 2 at amplitude 0.5, phase 0.5 rad: as above with the
    // table N/2 samples per cycle of the harmonic (both π² terms × 4).
    REQUIRE_THAT(bank.readAt(0.1, 0.0001f, 0.0f),
                 Catch::Matchers::WithinAbs(0.5 * std::sin(2 * M_PI * 2 * 0.1 + 0.5), 0.5 * (M_PI * M_PI * 4 / (2.0 * 4096 * 4096) + M_PI * M_PI * 4 / (3.0 * 4096 * 4096) + 1.0 / 65534 + 4 * kEpsF)));
}

TEST_CASE("WavetableBank: first build fades in from silence; reset completes a fade", "[wtbank][build]")
{
    const auto saw = sawAmps(512);
    WavetableBank bank(1);
    bank.prepare(kSr);
    REQUIRE(bank.beginBuild(1));
    REQUIRE(bank.setFrameHarmonics(0, saw.data(), nullptr, 512));
    REQUIRE(bank.buildAll());
    REQUIRE(bank.isSwapping());
    // Weight of the new bank is 0 on the completing sample: silence first.
    REQUIRE(bank.readAt(0.2, 0.001f, 0.0f) == 0.0f);
    bank.advance();
    const float early = bank.readAt(0.2, 0.001f, 0.0f);
    bank.reset();
    REQUIRE_FALSE(bank.isSwapping());
    const float full = bank.readAt(0.2, 0.001f, 0.0f);
    // After one of 441 samples the weight is 1/441: early = g·full with g =
    // float(1/441) (one rounding) times full (one more); the reference
    // full/441 rounds once: ≤ 3 roundings of u·|full|/441.
    REQUIRE_THAT(early, Catch::Matchers::WithinAbs(full / 441.0f, 3.0 * kEpsF * std::fabs(full) / 441.0));
}

TEST_CASE("WavetableBank: setSwapTime during a fade applies to the next swap", "[wtbank][build]")
{
    // Bank A = sine, bank B = the same sine inverted.  During the fade the
    // read is A + g·(B − A) with g = k/T (k advances, T taken when the
    // swap started), computed here the same way in float: exact equality.
    const std::vector<float> amp{0.5f};
    const std::vector<float> up{0.0f}, down{static_cast<float>(M_PI)};
    WavetableBank bank(1), refA(1), refB(1);
    for (auto* b : {&bank, &refA, &refB})
        b->prepare(kSr);
    buildHarmonics(refA, {amp}, {up}, 1);
    buildHarmonics(refB, {amp}, {down}, 1);
    buildHarmonics(bank, {amp}, {up}, 1);

    const double ph = 0.23;
    const float inc = 1e-4f;
    const float a = refA.readAt(ph, inc, 0.0f);
    const float b = refB.readAt(ph, inc, 0.0f);
    REQUIRE(a != b);

    bank.setSwapTime(0.01f); // T = 441
    REQUIRE(bank.beginBuild(1));
    REQUIRE(bank.setFrameHarmonics(0, amp.data(), down.data(), 1));
    REQUIRE(bank.buildAll());
    const int fade = 441;
    for (int k = 0; k < fade; ++k)
    {
        if (k == 200)
            bank.setSwapTime(0.001f); // mid-fade: must not touch this fade
        const float g = static_cast<float>(k) / static_cast<float>(fade);
        REQUIRE(bank.isSwapping());
        REQUIRE(bank.readAt(ph, inc, 0.0f) == a + g * (b - a));
        bank.advance();
    }
    REQUIRE_FALSE(bank.isSwapping());
    REQUIRE(bank.readAt(ph, inc, 0.0f) == b);

    // The next swap takes the new time: round(0.001 · 44100) = 44 samples.
    REQUIRE(bank.beginBuild(1));
    REQUIRE(bank.setFrameHarmonics(0, amp.data(), up.data(), 1));
    REQUIRE(bank.buildAll());
    for (int k = 0; k < 44; ++k)
    {
        REQUIRE(bank.isSwapping());
        bank.advance();
    }
    REQUIRE_FALSE(bank.isSwapping());

    // A change made while a build runs applies to that build's swap (the
    // length is taken when the swap starts).
    REQUIRE(bank.beginBuild(1));
    REQUIRE(bank.setFrameHarmonics(0, amp.data(), down.data(), 1));
    REQUIRE_FALSE(bank.buildStep(3000));
    bank.setSwapTime(0.002f); // 88 samples
    REQUIRE(bank.buildAll());
    for (int k = 0; k < 88; ++k)
    {
        REQUIRE(bank.isSwapping());
        bank.advance();
    }
    REQUIRE_FALSE(bank.isSwapping());
}

TEST_CASE("WavetableBank: prepare and reset keep a build in progress", "[wtbank][build]")
{
    // prepare() only sets the swap length and completes a running fade;
    // a build half done carries on and produces exactly the bank a build
    // without the interruption produces.
    const auto saw = sawAmps(512);
    WavetableBank bank(2), ref(2);
    bank.prepare(kSr);
    ref.prepare(kSr);
    bank.setSwapTime(0.0f);
    ref.setSwapTime(0.0f);
    for (auto* b : {&bank, &ref})
    {
        REQUIRE(b->beginBuild(2));
        REQUIRE(b->setFrameHarmonics(0, saw.data(), nullptr, 512));
        REQUIRE(b->setFrameHarmonics(1, saw.data(), nullptr, 64));
    }
    REQUIRE_FALSE(bank.buildStep(20000));
    bank.prepare(48000.0f);
    REQUIRE(bank.isBuilding());
    REQUIRE_FALSE(bank.buildStep(20000));
    bank.reset();
    REQUIRE(bank.isBuilding());
    bank.setSwapTime(0.0f); // prepare() kept the 0 s swap time; restated
    REQUIRE(bank.buildAll());
    REQUIRE(ref.buildAll());
    REQUIRE_FALSE(bank.isSwapping());
    for (int i = 0; i < 200; ++i)
    {
        const double ph = i * 0.0137;
        const float inc = 0.0003f * static_cast<float>(1 + i % 7);
        REQUIRE(bank.readAt(ph, inc, 0.6f) == ref.readAt(ph, inc, 0.6f));
    }
}

// ---------------------------------------------------------------------------
// Output bound and long-run stability
// ---------------------------------------------------------------------------

TEST_CASE("WavetableBank: output stays within the harmonic-sum bound", "[wtbank]")
{
    // All harmonics in cosine phase peak together at φ = 0: the stored
    // table reaches Σ aₕ/sinc²(h/N) ≤ 1.053·Σ aₕ (1/sinc²(1/8) = 1.0530),
    // and linear interpolation, the level and frame blends and the swap are
    // convex combinations of stored values.  Quantisation rounds to the
    // nearest step of a scale set by the peak itself: never beyond it.
    std::vector<float> amps(512), phases(512, static_cast<float>(M_PI / 2));
    double sum = 0.0;
    for (int h = 1; h <= 512; ++h)
    {
        amps[static_cast<size_t>(h - 1)] = 1.0f / std::sqrt(static_cast<float>(h));
        sum += amps[static_cast<size_t>(h - 1)];
    }
    WavetableBank bank(2);
    bank.prepare(kSr);
    buildHarmonics(bank, {amps, sawAmps(512)}, {phases, std::vector<float>(512, 0.0f)}, 2);
    const double bound = 1.0530 * sum * (1.0 + 2.0 * kEpsF);
    double peak = 0.0;
    for (int i = 0; i < 400; ++i)
    {
        const float inc = 0.49f * std::pow(1.025f, -static_cast<float>(i));
        for (int k = 0; k < 64; ++k)
        {
            const float y = bank.readAt(k / 64.0, inc, (i % 5) * 0.25f); // φ = 0 included
            peak = std::max(peak, static_cast<double>(std::fabs(y)));
            REQUIRE(std::fabs(y) <= bound);
        }
    }
    REQUIRE(peak > 0.9 * sum); // the in-phase peak is really reached
}

TEST_CASE("WavetableBank: 10 s of modulated reads with rebuilds stay finite and bounded", "[wtbank]")
{
    // Self-phase-modulated read through zero, frame sweep, a rebuild every
    // 0.5 s (tilt changes, kept in [0, 1]) running in 128-sample blocks.
    // Frame f of a build is aₕ = h^−(1 + tilt + 0.2f): the brightest frame
    // any build stages is frame 0 at tilt 0, the saw.  Bound: 1.053·Σ aₕ of
    // it (Σ 1/h for h ≤ 512 = 6.80).
    WavetableBank bank(8);
    bank.prepare(kSr);
    std::vector<float> amps(512);
    auto stage = [&](double tilt) {
        REQUIRE(bank.beginBuild(8));
        for (int f = 0; f < 8; ++f)
        {
            for (int h = 1; h <= 512; ++h)
                amps[static_cast<size_t>(h - 1)] = static_cast<float>(std::pow(h, -(1.0 + tilt + 0.2 * f)));
            REQUIRE(bank.setFrameHarmonics(f, amps.data(), nullptr, 512));
        }
    };
    stage(0.0);
    double sawSum = 0.0;
    for (int h = 1; h <= 512; ++h)
        sawSum += 1.0 / h;
    const double bound = 1.0530 * sawSum * (1.0 + 2.0 * kEpsF);

    double phase = 0.0;
    float prevOut = 0.0f;
    const int total = static_cast<int>(10 * kSr);
    int rebuilds = 0;
    for (int n = 0; n < total; ++n)
    {
        if (n % 128 == 0)
            bank.buildStep(8192);
        if (n % 22050 == 0 && n > 0 && !bank.isBuilding() && !bank.isSwapping())
        {
            stage(0.5 + 0.5 * std::sin(n * 1e-5));
            ++rebuilds;
        }
        const double t = static_cast<double>(n) / kSr;
        const float inc = static_cast<float>((180.0 + 900.0 * prevOut) / kSr);
        const float y = bank.readAt(phase, inc, static_cast<float>(3.5 + 3.5 * std::sin(0.7 * t)));
        bank.advance();
        REQUIRE(std::isfinite(y));
        REQUIRE(std::fabs(y) <= bound);
        phase += inc;
        prevOut = y / static_cast<float>(bound);
    }
    REQUIRE(rebuilds >= 15);
    // A double phase accumulated over 441 000 samples stays exact enough:
    // |phase| < 1e6 cycles keeps 2⁻³³ cycle resolution.
    REQUIRE(std::fabs(phase) < 1e6);
}
