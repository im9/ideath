#include <ideath/BitCrusher.h>
#include "NonFinite.h"
#include <cmath>
#include <algorithm>

namespace ideath {

void BitCrusher::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    // The downsample rate is a frequency: re-derive the increment for the
    // new sample rate (a rate at or above it means no downsampling).
    setDownsampleRate(downsampleRateHz_);
    reset();
}

void BitCrusher::reset()
{
    downsamplePhase_ = 0.0f;
    holdSample_ = 0.0f;
}

void BitCrusher::setBitDepth(int bits)
{
    bits = std::clamp(bits, 1, 32);
    // half = 2^(bits - 1) and its reciprocal are powers of two, exact in float.
    half_ = std::ldexp(1.0f, bits - 1);
    invHalf_ = std::ldexp(1.0f, 1 - bits);
    // Top level (half - 1) / half; above 25 bits it is not a float and rounds to 1.
    ceiling_ = (half_ - 1.0f) * invHalf_;
}

void BitCrusher::setDownsampleRate(float rateHz)
{
    if (std::isnan(rateHz)) return;
    downsampleRateHz_ = rateHz;
    rateHz = std::clamp(rateHz, 1.0f, sampleRate_);
    downsampleInc_ = rateHz / sampleRate_;
}

float BitCrusher::process(float input)
{
    // Sample rate reduction: hold the sample until phase wraps
    downsamplePhase_ += downsampleInc_;
    if (downsamplePhase_ >= 1.0f)
    {
        downsamplePhase_ -= std::floor(downsamplePhase_);

        // Bit depth reduction: mid-tread quantizer on the 2^bits levels
        // k / half, k = -half ... half - 1 (0 is a level). Scaling by a power
        // of two is exact, so the result is exactly k / half.
        const float quantized = std::clamp(std::round(input * half_) * invHalf_, -1.0f, ceiling_);
        // A NaN passes through on its own sample but is held as 0, so the
        // output is finite again as soon as the input is (it would
        // otherwise repeat for the rest of the hold).
        holdSample_ = detail::finiteOrZero(quantized);
        return quantized;
    }

    return holdSample_;
}

} // namespace ideath
