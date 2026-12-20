#include <ideath/Waveshaper.h>
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

namespace detail {

void DcBlocker::prepare(float sampleRate, float cornerHz)
{
    const double g = std::tan(3.14159265358979323846 * static_cast<double>(cornerHz)
                              / static_cast<double>(sampleRate));
    G_ = g / (1.0 + g);
    reset();
}

} // namespace detail

namespace {

// Ceiling of one side of the Asymmetric curve for the part of the bias that
// pushes that side (b ≥ 0): 2^(−kBiasOctaves·b).
float ceilingFor(float b)
{
    return std::exp2(-Waveshaper::kBiasOctaves * std::max(b, 0.0f));
}

// log(cosh(u)) without overflow: cosh u = e^|u|·(1 + e^(−2|u|))/2.
double logCosh(double u)
{
    const double a = std::fabs(u);
    return a + std::log1p(std::exp(-2.0 * a)) - 0.69314718055994530942;
}

// Below this |x − x₁| the F difference is replaced by the midpoint value
// (see header for both error terms).
constexpr double kMinStep = 1e-7;

// The curve of one mode at u with ceilings a₊ / a₋ and dead zone w.
float shape(Waveshaper::Mode mode, float u, float aPos, float aNeg, float w)
{
    if (u >= 0.0f)
    {
        const float v = u - w;
        if (v <= 0.0f)
            return u * 0.0f; // ±0 with u's sign, as clamp / tanh give at 0
        return mode == Waveshaper::Mode::HardClip ? std::min(v, aPos) : aPos * std::tanh(v / aPos);
    }
    const float v = -u - w;
    if (v <= 0.0f)
        return u * 0.0f;
    return mode == Waveshaper::Mode::HardClip ? -std::min(v, aNeg) : -aNeg * std::tanh(v / aNeg);
}

// G(u) = ∫₀ᵘ shape, in double (see header).
double shapeIntegral(Waveshaper::Mode mode, double u, double aPos, double aNeg, double w)
{
    const double v = std::fabs(u) - w;
    if (v <= 0.0)
        return 0.0;
    const double a = u >= 0.0 ? aPos : aNeg;
    if (mode == Waveshaper::Mode::HardClip)
        return v <= a ? 0.5 * v * v : a * v - 0.5 * a * a;
    return a * a * logCosh(v / a);
}

} // namespace

float Waveshaper::curve(Mode mode, float x, float drive, float bias, float deadZone)
{
    return shape(mode, x * drive, ceilingFor(bias), ceilingFor(-bias), deadZone);
}

void Waveshaper::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    dc_.prepare(sampleRate_, kDcCornerHz);
    reset();
}

void Waveshaper::reset()
{
    prevInput_ = 0.0f;
    prevF_ = 0.0; // F(0) = 0 for both curves
    prevFStale_ = false;
    halfband_.reset();
    dc_.reset();
    biasSinceReset_ = bias_ != 0.0f;
}

void Waveshaper::setMode(Mode mode)
{
    if (mode == mode_)
        return;
    mode_ = mode;
    prevFStale_ = true;
    dc_.reset();
    biasSinceReset_ = bias_ != 0.0f;
}

void Waveshaper::setDeadZone(float width)
{
    if (std::isnan(width)) return;
    const float w = std::clamp(width, 0.0f, 1.0f);
    if (w == deadZone_)
        return;
    deadZone_ = w;
    prevFStale_ = true;
}

void Waveshaper::setDcBlocking(bool enabled)
{
    if (enabled == dcBlocking_)
        return;
    dcBlocking_ = enabled;
    dc_.reset();
}

void Waveshaper::setDrive(float drive)
{
    if (std::isnan(drive)) return;
    const float d = std::clamp(drive, kMinDrive, kMaxDrive);
    if (d == drive_)
        return;
    drive_ = d;
    prevFStale_ = true;
}

void Waveshaper::setBias(float bias)
{
    if (std::isnan(bias)) return;
    const float b = std::clamp(bias, -1.0f, 1.0f);
    if (b == bias_)
        return;
    bias_ = b;
    ceilPos_ = ceilingFor(b);
    ceilNeg_ = ceilingFor(-b);
    prevFStale_ = true;
    if (b != 0.0f)
        biasSinceReset_ = true;
}

void Waveshaper::setAntialiasing(Antialiasing mode)
{
    if (mode == aaMode_)
        return;
    aaMode_ = mode;
    prevInput_ = 0.0f;
    prevF_ = 0.0;
    prevFStale_ = false;
    halfband_.reset();
}

float Waveshaper::latencySamples() const
{
    switch (aaMode_)
    {
        case Antialiasing::Adaa:   return 0.5f;
        case Antialiasing::Adaa2x: return detail::Halfband2x::kLatency + 0.25f;
        case Antialiasing::Off:    break;
    }
    return 0.0f;
}

float Waveshaper::curveAt(float x) const
{
    // Same expressions as curve(), with the ceilings cached.
    return shape(mode_, x * drive_, ceilPos_, ceilNeg_, deadZone_);
}

double Waveshaper::antiderivative(double x) const
{
    const double d = static_cast<double>(drive_);
    return shapeIntegral(mode_, d * x, ceilPos_, ceilNeg_, deadZone_) / d;
}

float Waveshaper::adaa(float x)
{
    if (prevFStale_)
    {
        prevF_ = antiderivative(static_cast<double>(prevInput_));
        prevFStale_ = false;
    }
    const double f = antiderivative(static_cast<double>(x));
    const double step = static_cast<double>(x) - static_cast<double>(prevInput_);
    float y;
    if (std::fabs(step) < kMinStep)
        y = curveAt(0.5f * (x + prevInput_));
    else
        y = static_cast<float>((f - prevF_) / step);
    prevInput_ = x;
    prevF_ = f;
    return y;
}

float Waveshaper::process(float input)
{
    // A non-finite sample is silence: through the DC blocker (or an infinite
    // antiderivative difference) it would otherwise leave NaN in the state.
    input = detail::finiteOrZero(input);

    float y;
    switch (aaMode_)
    {
        case Antialiasing::Adaa:
            y = adaa(input);
            break;
        case Antialiasing::Adaa2x:
        {
            float even, odd;
            halfband_.upsample(input, even, odd);
            const float ye = adaa(even);
            const float yo = adaa(odd);
            y = halfband_.downsample(ye, yo);
            break;
        }
        case Antialiasing::Off:
        default:
            y = curveAt(input);
            break;
    }
    const bool block = dcBlocking_ && (mode_ == Mode::Asymmetric || biasSinceReset_);
    return block ? dc_.process(y) : y;
}

} // namespace ideath
