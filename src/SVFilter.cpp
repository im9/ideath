#include <ideath/SVFilter.h>
#include "DspCommon.h"
#include "NonFinite.h"
#include <cmath>
#include <algorithm>

namespace ideath {

using detail::kAntiDenormal;
using detail::kPi;

SVFilter::SVFilter()
{
    // Precompute coefficients for the default cutoff/resonance/sampleRate so a
    // default-constructed instance is usable without calling prepare() first
    // — matches Biquad's b0_=1.0f passthrough default and avoids the silent
    // zero-output failure mode otherwise produced by a1_=a2_=a3_=0.
    updateCoefficients();
}

void SVFilter::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    // A cutoff set at a higher rate can sit above this rate's 0.45·sr, where
    // tan() turns negative and the filter is unstable.
    cutoffHz_ = std::clamp(cutoffHz_, 5.0f, sampleRate_ * 0.45f);
    updateCoefficients();
    reset();
}

void SVFilter::reset()
{
    ic1eq_ = 0.0f;
    ic2eq_ = 0.0f;
}

void SVFilter::setCutoff(float freqHz)
{
    if (std::isnan(freqHz)) return;
    const float hz = std::clamp(freqHz, 5.0f, sampleRate_ * 0.45f);
    // Hosts call setters every sample; skip the tan() when nothing moved.
    if (hz == cutoffHz_) return;
    cutoffHz_ = hz;
    updateCoefficients();
}

void SVFilter::setResonance(float r)
{
    if (std::isnan(r)) return;
    const float res = std::clamp(r, 0.0f, 0.99f);
    if (res == resonance_) return;
    resonance_ = res;
    updateCoefficients();
}

void SVFilter::setMode(Mode mode)
{
    mode_ = mode;
}

SVFilter::Output SVFilter::processMulti(float x)
{
    x = detail::finiteOrZero(x);
    const float v3 = x - ic2eq_;
    const float v1 = a1_ * ic1eq_ + a2_ * v3;
    const float v2 = ic2eq_ + a2_ * ic1eq_ + a3_ * v3;
    ic1eq_ = 2.0f * v1 - ic1eq_ + kAntiDenormal;
    ic2eq_ = 2.0f * v2 - ic2eq_ + kAntiDenormal;

    const float low  = v2;
    const float band = v1;
    const float high = x - k_ * band - low;
    const float notch = low + high;

    return { low, high, band, notch };
}

float SVFilter::process(float x)
{
    auto out = processMulti(x);
    switch (mode_)
    {
        case Mode::Lowpass:  return out.low;
        case Mode::Highpass: return out.high;
        case Mode::Bandpass: return out.band;
        case Mode::Notch:    return out.notch;
    }
    return out.low;
}

void SVFilter::updateCoefficients()
{
    g_  = std::tan(kPi * cutoffHz_ / sampleRate_);
    k_  = 2.0f - 2.0f * resonance_;
    a1_ = 1.0f / (1.0f + g_ * (g_ + k_));
    a2_ = g_ * a1_;
    a3_ = g_ * a2_;
}

} // namespace ideath
