#include <ideath/AllpassFilter.h>
#include "NonFinite.h"
#include <algorithm>

namespace ideath {

// DC offset to prevent denormals accumulating in the feedback buffer.
// Same value used across the library (see CLAUDE.md, commit eede258).
static constexpr float kAntiDenormal = 1e-25f;

AllpassFilter::AllpassFilter()
{
    prepare(44100.0f, 0.1f);
}

void AllpassFilter::prepare(float sampleRate, float maxDelaySec)
{
    sampleRate_       = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    maxDelaySamples_  = std::max(1, static_cast<int>(detail::bufferSamples(maxDelaySec, sampleRate_)));
    bufferSize_       = maxDelaySamples_;
    buffer_.assign(static_cast<size_t>(bufferSize_), 0.0f);
    writePos_         = 0;
    delaySamples_     = std::min(delaySamples_, maxDelaySamples_);
    if (delaySamples_ < 1) delaySamples_ = 1;
}

void AllpassFilter::reset()
{
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
    writePos_ = 0;
}

void AllpassFilter::setDelay(float delaySec)
{
    if (std::isnan(delaySec)) return;
    // Clamped while still a float: an inf or huge delay must not reach the cast.
    const float requested = std::clamp(delaySec * sampleRate_, 1.0f,
                                       static_cast<float>(maxDelaySamples_));
    delaySamples_ = std::clamp(static_cast<int>(requested), 1, maxDelaySamples_);
}

void AllpassFilter::setFeedback(float g)
{
    if (std::isnan(g)) return;
    g_ = std::clamp(g, -0.99f, 0.99f);
}

float AllpassFilter::process(float input)
{
    // Schroeder allpass, direct-form II:
    //     w[n]    = x[n] + g w[n-N]
    //     y[n]    = -g w[n] + w[n-N]
    //     buf[n]  = w[n]
    // Reading w[n-N] from writePos - N (with circular wrap).
    int readPos = writePos_ - delaySamples_;
    if (readPos < 0) readPos += bufferSize_;

    const float wDelayed = buffer_[static_cast<size_t>(readPos)];
    // A non-finite sample is silence: it would otherwise recirculate.
    const float wNow     = detail::finiteOrZero(input) + g_ * wDelayed;
    const float output   = -g_ * wNow + wDelayed;

    buffer_[static_cast<size_t>(writePos_)] = wNow + kAntiDenormal;

    if (++writePos_ >= bufferSize_)
        writePos_ = 0;

    return output;
}

} // namespace ideath
