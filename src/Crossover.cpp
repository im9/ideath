#include <ideath/Crossover.h>
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

namespace {

// 1/Q of a 2nd-order Butterworth section.
constexpr float kK = 1.41421356237309504880f;
// DC offset that keeps the SVF states out of the denormal range.
constexpr float kAntiDenormal = 1e-25f;

} // namespace

Crossover::Crossover()
{
    updateCoefficients();
}

void Crossover::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    // Clamp the requested values against the new Nyquist.
    f1_ = std::clamp(f1Requested_, kMinFrequency, 0.45f * sampleRate_);
    f2_ = std::clamp(f2Requested_, kMinFrequency, 0.45f * sampleRate_);
    updateCoefficients();
    reset();
}

void Crossover::reset()
{
    split1_.reset();
    split2_.reset();
    allpass2_ = Stage{};
}

void Crossover::setBandCount(int bands)
{
    const int b = std::clamp(bands, 2, 3);
    if (b == bands_)
        return;
    bands_ = b;
    reset();
}

void Crossover::setLowFrequency(float hz)
{
    setFrequencies(hz, f2Requested_);
}

void Crossover::setHighFrequency(float hz)
{
    setFrequencies(f1Requested_, hz);
}

void Crossover::setFrequencies(float lowHz, float highHz)
{
    if (std::isnan(lowHz) || std::isnan(highHz)) return;
    f1Requested_ = lowHz;
    f2Requested_ = highHz;
    const float f1 = std::clamp(lowHz, kMinFrequency, 0.45f * sampleRate_);
    const float f2 = std::clamp(highHz, kMinFrequency, 0.45f * sampleRate_);
    if (f1 == f1_ && f2 == f2_)
        return; // unchanged: skip the two tan() calls
    f1_ = f1;
    f2_ = f2;
    updateCoefficients();
}

Crossover::Coeffs Crossover::coeffsFor(float hz, float sampleRate)
{
    const float g = std::tan(3.14159265358979323846f * hz / sampleRate);
    Coeffs c;
    c.a1 = 1.0f / (1.0f + g * (g + kK));
    c.a2 = g * c.a1;
    c.a3 = g * c.a2;
    return c;
}

void Crossover::updateCoefficients()
{
    f2eff_ = std::max(f2_, f1_);
    c1_ = coeffsFor(f1_, sampleRate_);
    c2_ = coeffsFor(f2eff_, sampleRate_);
}

float Crossover::Stage::tick(const Coeffs& c, float x, float& band)
{
    const float v3 = x - s2;
    const float v1 = c.a1 * s1 + c.a2 * v3;
    const float v2 = s2 + c.a2 * s1 + c.a3 * v3;
    s1 = 2.0f * v1 - s1 + kAntiDenormal;
    s2 = 2.0f * v2 - s2 + kAntiDenormal;
    band = v1;
    return v2;
}

void Crossover::Split::process(const Coeffs& co, float x, float& low, float& high)
{
    float bandA, bandB, bandC;
    const float lowA = a.tick(co, x, bandA);
    const float highA = x - kK * bandA - lowA;
    low = b.tick(co, lowA, bandB);
    const float lowC = c.tick(co, highA, bandC);
    high = highA - kK * bandC - lowC;
}

Crossover::Bands Crossover::process(float x)
{
    // A non-finite sample is silence: it would otherwise stay in the SVFs.
    x = detail::finiteOrZero(x);
    Bands out;
    float low1, high1;
    split1_.process(c1_, x, low1, high1);
    if (bands_ == 2)
    {
        out.low = low1;
        out.high = high1;
        return out;
    }
    split2_.process(c2_, high1, out.mid, out.high);
    // Allpass of the f₂ split on the low band: (s² − k·s + 1)/(s² + k·s + 1)
    // = 1 − 2k·BP, BP = s/(s² + k·s + 1) the SVF band output.
    float band;
    allpass2_.tick(c2_, low1, band);
    out.low = low1 - 2.0f * kK * band;
    return out;
}

} // namespace ideath
