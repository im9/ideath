#pragma once

// Exact spectral analysis of a linearly interpolated, single-cycle table read
// (MultiShapeWavetable, WavetableBank).
//
// A stateless reader `read(phase, increment)` that linearly interpolates an
// N-sample periodic table T returns T[i] exactly at phase i/N (fraction 0),
// so the table actually being played at a given increment — including any
// mipmap or frame blend, which is linear in the tables — can be read back
// sample by sample.  Its DFT c_j (j = 1..N/2−1, amplitude of harmonic j) then
// predicts the whole output spectrum: the piecewise-linear interpolant of T
// has harmonic m with amplitude |c_(m mod N)| · sinc²(m/N), where
// sinc(x) = sin(πx)/(πx) (the triangle kernel's transform), at m = j + qN
// and m = qN − j for q ≥ 0.  Sampled at |increment| cycles/sample, harmonic
// m lies above Nyquist when m·|increment| > 1/2 and folds back as alias.
//
// The measurement side uses an exactly periodic read: increment k/F with F
// the FFT length (dyadic, so the double phase n·k/F is exact), rectangular
// window, so every harmonic sits in bin j·k with no leakage.  For odd k the
// folded image of harmonic m lands in bin ±m·k mod F, which is a multiple of
// k only when k divides the fold count — those few are counted as harmonic.
// Images m and F − m fold into the same bin and add coherently, so the
// plain energy sum is not a bound for an F-periodic read; aliasRatioBound
// is (see its comment).

#include "PitchAnalysis.h"
#include <cmath>
#include <complex>
#include <vector>

namespace wavetable_analysis {

inline double sinc(double x)
{
    if (x == 0.0)
        return 1.0;
    const double px = M_PI * x;
    return std::sin(px) / px;
}

/// Harmonic amplitudes |c_j|, j = 0..n/2 (index 0 = DC), of an n-sample
/// table.  `table[i]` is the value at phase i/n.
inline std::vector<double> harmonicAmplitudes(const std::vector<float>& table)
{
    const size_t n = table.size();
    std::vector<std::complex<double>> a(n);
    for (size_t i = 0; i < n; ++i)
        a[i] = table[i];
    pitch_analysis::fftInPlace(a);
    std::vector<double> amp(n / 2 + 1);
    amp[0] = std::abs(a[0]) / static_cast<double>(n);
    for (size_t j = 1; j <= n / 2; ++j)
        amp[j] = 2.0 * std::abs(a[j]) / static_cast<double>(n);
    return amp;
}

/// Complex amplitudes C_j = (2/n)·Σ table[i]·e^{−2πiji/n}, j = 0..n/2, so
/// the table is Σ Re(C_j e^{2πijφ}) (index 0 holds the mean, not doubled).
/// A component a·sin(2πjφ + p) has C_j = a·e^{i(p − π/2)}.
inline std::vector<std::complex<double>> harmonicCoefficients(const std::vector<float>& table)
{
    const size_t n = table.size();
    std::vector<std::complex<double>> a(n);
    for (size_t i = 0; i < n; ++i)
        a[i] = table[i];
    pitch_analysis::fftInPlace(a);
    std::vector<std::complex<double>> c(n / 2 + 1);
    c[0] = a[0] / static_cast<double>(n);
    for (size_t j = 1; j <= n / 2; ++j)
        c[j] = a[j] * (2.0 / static_cast<double>(n)); // fftInPlace is the forward (e^{−}) DFT
    return c;
}

/// Reads back the n-sample table a reader plays at `increment`.
template <class Reader>
std::vector<float> extractTable(Reader&& read, int n, float increment)
{
    std::vector<float> t(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        t[static_cast<size_t>(i)] = read(static_cast<double>(i) / n, increment);
    return t;
}

/// Predicted alias / harmonic energy ratio of a stationary read of `table`
/// at |increment| cycles/sample: Σ alias-image energy / Σ in-band energy,
/// images up to q = 63 (the 1/q⁴ tail beyond is < 2e-6 of the q = 1 term).
/// Energies add only for images that land in different output bins, which
/// is what a long, aperiodic read sees.
inline double predictedAliasRatio(const std::vector<float>& table, double increment)
{
    const int n = static_cast<int>(table.size());
    const auto c = harmonicAmplitudes(table);
    const double inc = std::fabs(increment);
    double harmonic = 0.0, alias = 0.0;
    for (int j = 1; j < n / 2; ++j)
    {
        const double e = c[static_cast<size_t>(j)] * c[static_cast<size_t>(j)];
        if (e == 0.0)
            continue;
        for (int q = 0; q < 64; ++q)
        {
            for (int sign : {1, -1})
            {
                if (q == 0 && sign < 0)
                    continue;
                const double m = q * n + sign * j;
                const double s = sinc(m / n);
                (m * inc > 0.5 ? alias : harmonic) += e * s * s * s * s;
            }
        }
    }
    return alias / harmonic;
}

/// Upper bound on what `measuredAliasRatio` can report for an exactly
/// periodic read of `table` at increment k/fftSize (k odd).  In an F-point
/// FFT, harmonic m lands in bin ±m·k mod F, so two images share a bin only
/// when m₁ ≡ ±m₂ (mod F): never for two images below F/2.  Those add as
/// energies (A); each group of images above F/2 with one q and one sign is
/// itself free of coincidences, and the bins' alias vectors add with
/// Minkowski's inequality: ‖total‖ ≤ √A + Σ_groups √E_group.
inline double aliasRatioBound(const std::vector<float>& table, double increment, int fftSize);

/// Image energies of a stationary read of `table` at |increment|, in
/// amplitude² (a sinusoid of amplitude a counts a²), scaled by `weight`
/// (the table's share of a level crossfade): in-band energy, and the root
/// of the Minkowski bound on the alias energy an F-periodic read can show
/// (see aliasRatioBound).
struct ImageEnergy
{
    double harmonic = 0.0;
    double aliasRoot = 0.0;
};

inline ImageEnergy imageEnergy(const std::vector<float>& table, double increment, int fftSize, double weight = 1.0)
{
    const int n = static_cast<int>(table.size());
    const auto c = harmonicAmplitudes(table);
    const double inc = std::fabs(increment);
    double harmonic = 0.0, low = 0.0, highRoots = 0.0;
    for (int q = 0; q < 64; ++q)
    {
        for (int sign : {1, -1})
        {
            if (q == 0 && sign < 0)
                continue;
            double group = 0.0;
            for (int j = 1; j < n / 2; ++j)
            {
                const double m = q * n + sign * j;
                const double s = sinc(m / n);
                const double a = weight * c[static_cast<size_t>(j)] * s * s;
                const double p = a * a;
                if (m * inc <= 0.5)
                    harmonic += p;
                else if (m < 0.5 * fftSize)
                    low += p;
                else
                    group += p;
            }
            highRoots += std::sqrt(group);
        }
    }
    return {harmonic, std::sqrt(low) + highRoots};
}

/// Alias and in-band energy (amplitude²) of an F-sample buffer whose
/// legitimate content lies on multiples of bin `grid` (DC excluded).
struct MeasuredEnergy
{
    double harmonic = 0.0;
    double alias = 0.0;
};

inline MeasuredEnergy measuredEnergy(const std::vector<float>& y, int grid)
{
    const size_t n = y.size();
    std::vector<std::complex<double>> a(n);
    for (size_t i = 0; i < n; ++i)
        a[i] = y[i];
    pitch_analysis::fftInPlace(a);
    const double norm = 4.0 / (static_cast<double>(n) * static_cast<double>(n));
    MeasuredEnergy e;
    for (size_t b = 1; b < n / 2; ++b)
        (b % static_cast<size_t>(grid) == 0 ? e.harmonic : e.alias) += norm * std::norm(a[b]);
    return e;
}

inline double aliasRatioBound(const std::vector<float>& table, double increment, int fftSize)
{
    const ImageEnergy e = imageEnergy(table, increment, fftSize);
    return e.aliasRoot * e.aliasRoot / e.harmonic;
}

/// Measured alias / harmonic energy ratio of an F-sample buffer whose
/// legitimate content lies on multiples of bin `grid` (DC excluded).
inline double measuredAliasRatio(const std::vector<float>& y, int grid)
{
    const size_t n = y.size();
    std::vector<std::complex<double>> a(n);
    for (size_t i = 0; i < n; ++i)
        a[i] = y[i];
    pitch_analysis::fftInPlace(a);
    double harmonic = 0.0, alias = 0.0;
    for (size_t b = 1; b < n / 2; ++b)
        (b % static_cast<size_t>(grid) == 0 ? harmonic : alias) += std::norm(a[b]);
    return alias / harmonic;
}

inline double toDb(double ratio)
{
    return 10.0 * std::log10(ratio);
}

} // namespace wavetable_analysis
