#include <ideath/Biquad.h>
#include "DspCommon.h"
#include "NonFinite.h"
#include <cmath>
#include <algorithm>

namespace ideath {

using detail::kAntiDenormal;
using detail::kTwoPi;

void Biquad::reset()
{
    z1_ = 0.0f;
    z2_ = 0.0f;
}

float Biquad::process(float x)
{
    x = detail::finiteOrZero(x);
    const float y = b0_ * x + z1_;
    z1_ = b1_ * x - a1_ * y + z2_ + kAntiDenormal;
    z2_ = b2_ * x - a2_ * y;
    return y;
}

void Biquad::setCoefficients(float b0, float b1, float b2, float a1, float a2)
{
    if (!(std::isfinite(b0) && std::isfinite(b1) && std::isfinite(b2)
          && std::isfinite(a1) && std::isfinite(a2)))
        return;
    b0_ = b0;
    b1_ = b1;
    b2_ = b2;
    a1_ = a1;
    a2_ = a2;
}

// RBJ Audio EQ Cookbook formulae.
// https://www.w3.org/2011/audio/audio-eq-cookbook.html

// The terms its low-, high- and band-pass share.
struct Design
{
    float cosw0;
    float alpha;
    float a0;
};

// False when an argument is NaN: the caller then keeps its coefficients.
static bool design(float freqHz, float q, float sampleRate, Design& d)
{
    if (std::isnan(freqHz) || std::isnan(q) || std::isnan(sampleRate))
        return false;
    sampleRate = std::clamp(sampleRate, detail::kMinSampleRate, detail::kMaxSampleRate);
    freqHz = std::clamp(freqHz, 10.0f, sampleRate * 0.45f);
    q = std::max(q, 0.01f);
    const float w0 = kTwoPi * freqHz / sampleRate;
    d.cosw0 = std::cos(w0);
    const float sinw0 = std::sin(w0);
    d.alpha = sinw0 / (2.0f * q);
    d.a0 = 1.0f + d.alpha;
    return true;
}

void Biquad::setLowpass(float freqHz, float q, float sampleRate)
{
    Design d;
    if (!design(freqHz, q, sampleRate, d)) return;
    const auto [cosw0, alpha, a0] = d;
    b0_ = ((1.0f - cosw0) * 0.5f) / a0;
    b1_ = (1.0f - cosw0) / a0;
    b2_ = b0_;
    a1_ = (-2.0f * cosw0) / a0;
    a2_ = (1.0f - alpha) / a0;
}

void Biquad::setHighpass(float freqHz, float q, float sampleRate)
{
    Design d;
    if (!design(freqHz, q, sampleRate, d)) return;
    const auto [cosw0, alpha, a0] = d;
    b0_ = ((1.0f + cosw0) * 0.5f) / a0;
    b1_ = -(1.0f + cosw0) / a0;
    b2_ = b0_;
    a1_ = (-2.0f * cosw0) / a0;
    a2_ = (1.0f - alpha) / a0;
}

void Biquad::setBandpass(float freqHz, float q, float sampleRate)
{
    Design d;
    if (!design(freqHz, q, sampleRate, d)) return;
    const auto [cosw0, alpha, a0] = d;
    b0_ = alpha / a0;
    b1_ = 0.0f;
    b2_ = -alpha / a0;
    a1_ = (-2.0f * cosw0) / a0;
    a2_ = (1.0f - alpha) / a0;
}

} // namespace ideath
