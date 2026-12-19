#include <ideath/Waveshaper.h>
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

} // namespace

float Waveshaper::curve(Mode mode, float x, float drive, float bias)
{
    const float u = x * drive;
    if (mode == Mode::HardClip)
        return std::clamp(u, -1.0f, 1.0f);
    const float a = u >= 0.0f ? ceilingFor(bias) : ceilingFor(-bias);
    return a * std::tanh(u / a);
}

void Waveshaper::prepare(float sampleRate)
{
    sampleRate_ = sampleRate;
    dc_.prepare(sampleRate, kDcCornerHz);
    reset();
}

void Waveshaper::reset()
{
    prevInput_ = 0.0f;
    prevF_ = 0.0; // F(0) = 0 for both curves
    prevFStale_ = false;
    halfband_.reset();
    dc_.reset();
}

void Waveshaper::setMode(Mode mode)
{
    if (mode == mode_)
        return;
    mode_ = mode;
    prevFStale_ = true;
    dc_.reset();
}

void Waveshaper::setDrive(float drive)
{
    const float d = std::clamp(drive, kMinDrive, kMaxDrive);
    if (d == drive_)
        return;
    drive_ = d;
    prevFStale_ = true;
}

void Waveshaper::setBias(float bias)
{
    const float b = std::clamp(bias, -1.0f, 1.0f);
    if (b == bias_)
        return;
    bias_ = b;
    ceilPos_ = ceilingFor(b);
    ceilNeg_ = ceilingFor(-b);
    prevFStale_ = true;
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
    const float u = x * drive_;
    if (mode_ == Mode::HardClip)
        return std::clamp(u, -1.0f, 1.0f);
    const float a = u >= 0.0f ? ceilPos_ : ceilNeg_;
    return a * std::tanh(u / a);
}

double Waveshaper::antiderivative(double x) const
{
    const double d = static_cast<double>(drive_);
    if (mode_ == Mode::HardClip)
    {
        const double u = d * x;
        return std::fabs(u) <= 1.0 ? 0.5 * u * x : std::fabs(x) - 0.5 / d;
    }
    const double a = static_cast<double>(x >= 0.0 ? ceilPos_ : ceilNeg_);
    return a * a / d * logCosh(d * x / a);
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
    return mode_ == Mode::Asymmetric ? dc_.process(y) : y;
}

} // namespace ideath
