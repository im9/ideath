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

void Biquad::retuneBandpass(float freqHz, float q, float sampleRate, float ringGain)
{
    if (std::isnan(freqHz) || std::isnan(q) || std::isnan(sampleRate) || !std::isfinite(ringGain))
        return;
    const double a1Was = a1_;
    const double a2Was = a2_;
    setBandpass(freqHz, q, sampleRate);

    if (z1_ == 0.0f && z2_ == 0.0f)
        return;
    if (a1_ == a1Was && a2_ == a2Was && ringGain == 1.0f)
        return;

    // With no input the state holds the next two output samples:
    // y[0] = z1, y[1] = z2 − a1·z1.  Write them as the ring's quadratures u, v,
    //   y[0] = u,   y[1] = (u·cos w0 − v·sin w0) / a0,
    // and carry (u, v) to the new tuning.  For any Q worth calling a ring
    // √(u² + v²) is its amplitude and atan2(v, u) its phase (to sin w0 / 8Q²).
    // Down to Q ½ it also never rises as the filter runs, which the exact
    // amplitude A of A·r^k·cos(φ + k·w) does not offer: A grows without limit
    // as the poles meet at Q ½, and a retune would make that audible.
    //
    // The design has a1 = −2·cos w0 / a0 and 1 + a2 = 2 / a0, so with
    //   h = −a1/2 = cos w0 / a0,   p = (1 + a2)/2 = 1 / a0,
    // sin w0 / a0 is √(p² − h²).  Taken from the float coefficients the
    // filter runs on, not from the frequency asked for: at low pitch their
    // rounding moves the pole, and the ring in the state is that pole's.  In
    // double, as p² − h² ≈ w0² would lose most of a float's digits there.
    const double hWas = -0.5 * a1Was;
    const double hNow = -0.5 * a1_;
    const double pWas = 0.5 * (1.0 + a2Was);
    const double pNow = 0.5 * (1.0 + a2_);
    const double sin2Was = (pWas - hWas) * (pWas + hWas);
    const double sin2Now = (pNow - hNow) * (pNow + hNow);

    const double u = z1_;
    const double y1 = z2_ + 2.0 * hWas * u;
    double vSin = 0.0; // v·sin w0 / a0 at the new tuning
    if (hWas * hWas < a2Was && sin2Was > 0.0) // complex poles: it oscillates
        vSin = (u * hWas - y1) * std::sqrt(std::max(sin2Now, 0.0) / sin2Was);

    // New y[0] = u and y[1] = u·hNow − vSin, times the gain, as a state.
    const double gain = std::max(ringGain, 0.0f);
    z1_ = detail::finiteOrZero(static_cast<float>(gain * u));
    z2_ = detail::finiteOrZero(static_cast<float>(gain * (-u * hNow - vSin)));
}

} // namespace ideath
