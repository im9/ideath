#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <ideath/PolyBlep.h>
#include "PitchAnalysis.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <vector>

using Catch::Matchers::WithinAbs;
using ideath::PolyBlep;

namespace {
constexpr float kEpsF = 5.96e-8f; // 2⁻²⁴
}

// ---------------------------------------------------------------------------
// Residual shape
// ---------------------------------------------------------------------------

TEST_CASE("PolyBlep: a corrected step is the step filtered by the unit triangle", "[polyblep]")
{
    // A step 0 → h at `delay` before sample n.  Convolved with the triangle
    // of half-width one sample, the step at time t is h·(t + 1)²/2 on
    // [−1, 0) and h·(1 − (1 − t)²/2) on [0, 1).  Samples n − 1 (t = d − 1)
    // and n (t = d) must come out exactly so; all others are untouched.
    // Tolerance: d = i/64 and 1 − d are exact; each corrected sample is
    // h·0.5·d·d (two roundings: ·0.5 is exact) plus, after the step, h +
    // that (one more) — ≤ 3 roundings of at most u·|h| each (u = 2⁻²⁴).
    for (int i = 0; i <= 64; ++i)
    {
        const float d = static_cast<float>(i) / 64.0f;
        const float h = -1.7f;
        PolyBlep b;
        b.prepare(48000.0f);
        std::vector<float> out;
        for (int n = 0; n < 6; ++n)
        {
            if (n == 3)
                b.addStep(d, h);
            out.push_back(b.process(n >= 3 ? h : 0.0f));
        }
        out.push_back(b.process(h));
        // out[k] is input sample k − 1 (latency 1).
        const double tol = 3.0 * kEpsF * std::fabs(h);
        REQUIRE(out[0] == 0.0f);
        REQUIRE(out[1] == 0.0f);
        REQUIRE(out[2] == 0.0f);
        REQUIRE_THAT(out[3], WithinAbs(h * 0.5 * d * d, tol));                          // sample 2: t = d − 1
        REQUIRE_THAT(out[4], WithinAbs(h * (1.0 - 0.5 * (1.0 - d) * (1.0 - d)), tol));  // sample 3: t = d
        REQUIRE(out[5] == h);
        REQUIRE(out[6] == h);
    }
}

TEST_CASE("PolyBlep: a corrected slope change is the ramp filtered by the unit triangle", "[polyblep]")
{
    // Ramp s·max(t, 0) convolved with the triangle: s·(t + 1)³/6 on [−1, 0)
    // and s·(t + (1 − t)³/6) on [0, 1); beyond t = 1 the ramp itself.
    for (int i = 0; i <= 64; ++i)
    {
        const double d = i / 64.0;
        const float s = 0.37f;
        PolyBlep b;
        std::vector<float> out;
        for (int n = 0; n < 7; ++n)
        {
            if (n == 3)
                b.addRamp(static_cast<float>(d), s);
            const double t = n - 3 + d; // time since the event at sample n
            out.push_back(b.process(t > 0.0 ? static_cast<float>(s * t) : 0.0f));
        }
        // The naive sample s·t is rounded once; the correction
        // s·(1/6)·d·d·d takes five roundings (1/6 itself and four products)
        // and adding it one more: 7 roundings, each ≤ u times the largest
        // magnitude involved, s·(2 + d) ≤ 3s.
        const double tol = 7.0 * kEpsF * 3.0 * s;
        REQUIRE(out[2] == 0.0f);
        REQUIRE_THAT(out[3], WithinAbs(s * d * d * d / 6.0, tol));
        REQUIRE_THAT(out[4], WithinAbs(s * (d + (1.0 - d) * (1.0 - d) * (1.0 - d) / 6.0), tol));
        REQUIRE_THAT(out[5], WithinAbs(s * (1.0 + d), tol));
        REQUIRE_THAT(out[6], WithinAbs(s * (2.0 + d), tol));
    }
}

TEST_CASE("PolyBlep: latency, reset, linearity and argument handling", "[polyblep]")
{
    PolyBlep b;
    REQUIRE(PolyBlep::kLatency == 1);
    REQUIRE(b.process(0.25f) == 0.0f);
    REQUIRE(b.process(0.5f) == 0.25f);

    // Two events in one interval add.
    PolyBlep one, two;
    one.process(0.0f);
    two.process(0.0f);
    one.addStep(0.3f, 1.0f);
    one.addStep(0.7f, -0.4f);
    two.addStep(0.3f, 1.0f);
    const float a1 = one.process(0.6f), b1 = one.process(0.6f);
    PolyBlep three;
    three.process(0.0f);
    three.addStep(0.7f, -0.4f);
    const float a2 = two.process(0.6f) + three.process(0.0f);
    const float b2 = two.process(0.6f) + three.process(0.0f);
    // Both sides form the same corrections (same products); they differ only
    // in where the sums happen — two additions per side, every value below 1
    // in magnitude: ≤ 4 roundings of u.
    REQUIRE_THAT(a1, WithinAbs(a2, 4 * kEpsF));
    REQUIRE_THAT(b1, WithinAbs(b2, 4 * kEpsF));

    // Non-finite arguments are ignored; delay clamps to [0, 1].
    PolyBlep c, ref;
    c.process(1.0f);
    ref.process(1.0f);
    c.addStep(std::numeric_limits<float>::quiet_NaN(), 1.0f);
    c.addStep(0.5f, std::numeric_limits<float>::infinity());
    c.addRamp(std::numeric_limits<float>::infinity(), 1.0f);
    REQUIRE(c.process(1.0f) == ref.process(1.0f));
    PolyBlep lo, lo0, hi, hi1;
    lo.addStep(-3.0f, 1.0f);
    lo0.addStep(0.0f, 1.0f);
    hi.addStep(9.0f, 1.0f);
    hi1.addStep(1.0f, 1.0f);
    REQUIRE(lo.process(1.0f) == lo0.process(1.0f));
    REQUIRE(hi.process(1.0f) == hi1.process(1.0f));

    // reset() drops pending corrections and the held sample.
    PolyBlep r;
    r.process(0.9f);
    r.addStep(0.5f, 2.0f);
    r.reset();
    REQUIRE(r.process(0.0f) == 0.0f);
    REQUIRE(r.process(0.0f) == 0.0f);
}

// ---------------------------------------------------------------------------
// Hard sync: alias against the exact Fourier series
// ---------------------------------------------------------------------------

namespace {

constexpr int kF = 65536;

// Piecewise-linear slave shapes on slave phase φ ∈ [0, 1).
enum class Shape { Saw, Triangle };

double shapeValue(Shape s, double phi)
{
    if (s == Shape::Saw)
        return 2.0 * phi - 1.0;
    return phi < 0.5 ? 4.0 * phi - 1.0 : 3.0 - 4.0 * phi;
}
double shapeSlope(Shape s, double phi) // d value / d φ
{
    if (s == Shape::Saw)
        return 2.0;
    return phi < 0.5 ? 4.0 : -4.0;
}
// Breakpoints in (0, 1]: where value or slope jumps.
std::vector<double> breakpoints(Shape s)
{
    if (s == Shape::Saw)
        return {1.0};
    return {0.5, 1.0};
}

struct Rendered
{
    std::vector<float> naive, corrected;
};

// Master at k/F cycles/sample (k odd), slave at ratio × that, slave phase
// reset to 0 at every master wrap.  Every value and slope jump (slave
// breakpoints and resets) is reported to PolyBlep at its exact time.
Rendered renderSync(Shape shape, int k, double ratio, double master0)
{
    const double incM = static_cast<double>(k) / kF;
    const double incS = ratio * incM;
    const auto bps = breakpoints(shape);
    Rendered r;
    r.naive.resize(kF);
    r.corrected.resize(kF);
    PolyBlep blep;
    double um = master0, us = master0 * ratio; // slave in sync from the start
    us -= std::floor(us);
    // Run one period of warm-up so the corrector is primed, then F samples
    // (+1 for the latency).
    const int warm = kF;
    for (int n = -warm; n <= kF; ++n)
    {
        double left = 1.0; // time remaining in this sample interval
        while (true)
        {
            const double tMaster = (1.0 - um) / incM;
            double tSlave = std::numeric_limits<double>::infinity();
            double bpHit = 0.0;
            for (double bp : bps)
            {
                if (bp > us + 1e-15)
                {
                    tSlave = (bp - us) / incS;
                    bpHit = bp;
                    break;
                }
            }
            const double t = std::min(tMaster, tSlave);
            if (t >= left)
                break;
            um += t * incM;
            us += t * incS;
            left -= t;
            const float delay = static_cast<float>(left);
            // Left limits: just before the event, inside the segment that ends here.
            const double phiLeft = std::min(std::max(us - 1e-12, 0.0), 1.0 - 1e-12);
            const double before = shapeValue(shape, phiLeft);
            const double slopeBefore = shapeSlope(shape, phiLeft) * incS;
            if (tMaster <= tSlave)
            {
                um = 0.0;
                us = 0.0;
            }
            else
            {
                us = (bpHit >= 1.0) ? 0.0 : bpHit;
            }
            const double after = shapeValue(shape, us);
            const double slopeAfter = shapeSlope(shape, us) * incS;
            if (after != before)
                blep.addStep(delay, static_cast<float>(after - before));
            if (slopeAfter != slopeBefore)
                blep.addRamp(delay, static_cast<float>(slopeAfter - slopeBefore));
        }
        um += left * incM;
        us += left * incS;
        const float x = static_cast<float>(shapeValue(shape, us));
        const float y = blep.process(x);
        if (n >= 0 && n < kF)
            r.naive[static_cast<size_t>(n)] = x;
        if (n >= 1)
            r.corrected[static_cast<size_t>(n - 1)] = y;
    }
    return r;
}

// Complex Fourier amplitude C_h (signal = Σ Re(C_h e^{2πihu})) over one
// master period u ∈ [0, 1) of the synced slave, piecewise α + β·u:
// C_h = 2·Σ_segments ∫ (α + βu)·e^{−iωu} du, ω = 2πh, with
// ∫ (α + βu)·e^{−iωu} du = (iα/ω + iβu/ω + β/ω²)·e^{−iωu}.
struct Series
{
    std::vector<std::complex<double>> c;
    double valueJumps = 0.0; // Σ|value jumps| per period
    double slopeJumps = 0.0; // Σ|slope jumps| per period, in d/du
};

Series syncSeries(Shape shape, double ratio, int hMax)
{
    // Segment boundaries in u: slave breakpoints at (j + bp)/ratio.
    struct Seg
    {
        double u0, u1, alpha, beta;
    };
    std::vector<Seg> segs;
    const auto bps = breakpoints(shape);
    double u = 0.0;
    int cycle = 0;
    double startPhi = 0.0;
    while (u < 1.0)
    {
        for (double bp : bps)
        {
            if (bp <= startPhi)
                continue;
            const double uEnd = std::min(1.0, (cycle + bp) / ratio);
            // value = shape(φ) with φ = ratio·u − cycle, linear in u on this piece.
            const double phiMid = 0.5 * (startPhi + bp);
            const double slope = shapeSlope(shape, phiMid) * ratio;
            const double v0 = shapeValue(shape, startPhi);
            segs.push_back({u, uEnd, v0 - slope * u, slope});
            u = uEnd;
            startPhi = bp;
            if (u >= 1.0)
                break;
        }
        if (startPhi >= 1.0)
        {
            startPhi = 0.0;
            ++cycle;
        }
    }
    Series out;
    for (size_t i = 0; i < segs.size(); ++i)
    {
        const auto& a = segs[i];
        const auto& b = segs[(i + 1) % segs.size()];
        const double ub = (i + 1 == segs.size()) ? 0.0 : b.u0; // wrap: next period starts at u = 0
        const double endValue = a.alpha + a.beta * a.u1;
        const double startNext = b.alpha + b.beta * ub;
        out.valueJumps += std::fabs(startNext - endValue);
        out.slopeJumps += std::fabs(b.beta - a.beta);
    }
    auto& c = out.c;
    c.assign(static_cast<size_t>(hMax + 1), {0.0, 0.0});
    const std::complex<double> I(0.0, 1.0);
    for (int h = 1; h <= hMax; ++h)
    {
        const double w = 2.0 * M_PI * h;
        std::complex<double> acc{};
        for (const auto& sg : segs)
        {
            auto F = [&](double x) { return (I * sg.alpha / w + I * sg.beta * x / w + sg.beta / (w * w)) * std::exp(-I * w * x); };
            acc += F(sg.u1) - F(sg.u0);
        }
        c[static_cast<size_t>(h)] = 2.0 * acc;
    }
    return out;
}

struct Energy
{
    double harmonic = 0.0, alias = 0.0;
};

// Energies (amplitude²) of an F-sample buffer: bins on multiples of k are
// harmonics of the master, the rest alias.
Energy measure(const std::vector<float>& y, int k)
{
    std::vector<std::complex<double>> a(y.begin(), y.end());
    pitch_analysis::fftInPlace(a);
    Energy e;
    for (int b = 1; b < kF / 2; ++b)
        (b % k == 0 ? e.harmonic : e.alias) += 4.0 * std::norm(a[static_cast<size_t>(b)]) / (double(kF) * kF);
    return e;
}

// The same energies predicted from the series: sampling Σ Re(C_h·w_h·
// e^{2πih(u₀ + n·k/F)}) puts C_h·w_h·e^{2πihu₀}/2 in bin h·k mod F (and its
// conjugate in −h·k); w_h = 1 for the naive signal, sinc²(h·k/F) for the
// triangle-filtered one.
Energy predict(const std::vector<std::complex<double>>& c, int k, double master0, bool filtered)
{
    std::vector<std::complex<double>> bins(kF, {0.0, 0.0});
    for (size_t h = 1; h < c.size(); ++h)
    {
        double w = 1.0;
        if (filtered)
        {
            const double x = M_PI * static_cast<double>(h) * k / kF;
            w = std::pow(std::sin(x) / x, 2);
        }
        const std::complex<double> v = 0.5 * c[h] * w * std::polar(1.0, 2.0 * M_PI * static_cast<double>(h) * master0);
        const long b = static_cast<long>((static_cast<long long>(h) * k) % kF);
        bins[static_cast<size_t>(b)] += v;
        bins[static_cast<size_t>((kF - b) % kF)] += std::conj(v);
    }
    Energy e;
    for (int b = 1; b < kF / 2; ++b)
        (b % k == 0 ? e.harmonic : e.alias) += 4.0 * std::norm(bins[static_cast<size_t>(b)]);
    return e;
}

} // namespace

TEST_CASE("PolyBlep: hard-synced saw and triangle alias exactly as the triangle-filtered series", "[polyblep][antialias]")
{
    // A naive piecewise-linear slave hard-synced to a master: with every
    // value and slope jump corrected, the output is the sampled waveform
    // convolved with the unit triangle (straight segments pass unchanged),
    // whose harmonics are the series' C_h × sinc²(h·k/F).  Both the naive
    // and the corrected alias are therefore predicted bin by bin (aliases
    // folding into one bin add as complex numbers) from the closed-form
    // series.  The ratio sweeps 1.03 … 4.9 on an irregular grid (continuous
    // ratio change: every fractional reset position occurs).
    //
    // Tolerances, on root energies (the measured alias vector is the
    // predicted one plus the truncated tail plus float rounding, so by the
    // triangle inequality |√measured − √predicted| ≤ ‖tail‖ + ‖rounding‖):
    //  - tail: integrating by parts, a period with value jumps J and slope
    //    jumps K (per unit u) has |C_h| ≤ ΣJ/(πh) + ΣK/(2π²h²) ≤ A/h for
    //    h > H with A = ΣJ/π + ΣK/(2π²H); Σ_{h>H} A²/h² ≤ A²/H.  Filtered,
    //    each term is further × sinc²(hk/F) ≤ (F/(πhk))², Σ_{h>H} h⁻⁶ ≤
    //    1/(5H⁵).
    //  - rounding: each sample within 4 roundings of 2⁻²⁴ (values ≤ 2);
    //    by Parseval the half-spectrum energy (amplitude², 4|X|²/F²) of an
    //    error e is ≤ 4·max e², root ≤ 2·8ε.
    // The reduction PolyBlep delivers is then ≥ (√pNaive − slackNaive)² /
    // (√pCorr + slackCorr)².
    const int hMax = 1 << 18;
    const double floatRoot = 2.0 * 8.0 * kEpsF;
    for (Shape shape : {Shape::Saw, Shape::Triangle})
        for (int k : {371, 1489, 2979})
            for (int i = 0; i < 6; ++i)
            {
                const double ratio = 1.03 + 0.647 * i + 0.0131 * k / 371.0;
                const double master0 = 0.318309886; // no event lands exactly on a sample
                const auto rendered = renderSync(shape, k, ratio, master0);
                const auto series = syncSeries(shape, ratio, hMax);
                const double a = series.valueJumps / M_PI + series.slopeJumps / (2.0 * M_PI * M_PI * hMax);
                const double tailNaive = a / std::sqrt(static_cast<double>(hMax));
                const double g = static_cast<double>(kF) / (M_PI * k);
                const double tailCorr = a * g * g / std::sqrt(5.0 * std::pow(static_cast<double>(hMax), 5.0));
                const Energy mNaive = measure(rendered.naive, k);
                const Energy mCorr = measure(rendered.corrected, k);
                const Energy pNaive = predict(series.c, k, master0, false);
                const Energy pCorr = predict(series.c, k, master0, true);
                const double slackNaive = tailNaive + floatRoot;
                const double slackCorr = tailCorr + floatRoot;
                const double reductionDb = 10.0 * std::log10(mNaive.alias / mCorr.alias);
                const double predictedDb = 20.0 * std::log10((std::sqrt(pNaive.alias) - slackNaive)
                                                             / (std::sqrt(pCorr.alias) + slackCorr));
                INFO("shape " << (shape == Shape::Saw ? "saw" : "tri") << " k " << k << " ratio " << ratio
                              << " naive " << 10 * std::log10(mNaive.alias / mNaive.harmonic) << " dB (pred "
                              << 10 * std::log10(pNaive.alias / pNaive.harmonic) << "), corrected "
                              << 10 * std::log10(mCorr.alias / mCorr.harmonic) << " dB (pred "
                              << 10 * std::log10(pCorr.alias / pCorr.harmonic) << "), reduction " << reductionDb
                              << " dB (>= " << predictedDb << ")");
                REQUIRE(std::fabs(std::sqrt(mNaive.alias) - std::sqrt(pNaive.alias)) <= slackNaive);
                REQUIRE(std::fabs(std::sqrt(mCorr.alias) - std::sqrt(pCorr.alias)) <= slackCorr);
                REQUIRE(reductionDb >= predictedDb);
            }
}
