#pragma once

#include <limits>

namespace ideath {

/// Bit depth reduction + sample rate reduction.
/// Emulates lo-fi digital converters (Game Boy, NES, etc.).
class BitCrusher
{
public:
    BitCrusher() = default;

    void prepare(float sampleRate);
    void reset();

    /// Set bit depth (1-32, clamped). Lower = more quantized.
    ///
    /// Mid-tread quantizer: with half = 2^(bits - 1) the output is
    /// round(x * half) / half clamped to [-1, (half - 1) / half], i.e. the
    /// 2^bits two's-complement levels k / half, k = -half ... half - 1.
    /// 0 is a level, so silence (and anything below half a step, 2^-bits)
    /// comes out as exactly 0. The range is one step short of +1 at the top.
    /// 1 bit gives the levels -1 and 0: x <= -0.5 -> -1, anything else -> 0
    /// (silence stays 0; only the negative half below -0.5 is heard).
    /// A signal that reaches the top level clips on that side only and
    /// carries DC: a full-scale sine averages -1/3 at 1 bit, -0.115 at 2,
    /// -0.040 at 3, -0.014 at 4 and -0.0002 at 8 bits.
    /// Above 25 bits the top level is not a float and rounds to 1.
    /// Inputs beyond [-1, 1] (±inf included) are clipped to the end levels,
    /// like an ADC at full scale. NaN passes through (held until the next
    /// downsample update).
    void setBitDepth(int bits);

    /// Set downsampling rate in Hz. The input is held until the next
    /// downsample step, creating the classic "staircase" effect.
    /// Pass `sampleRate` (or higher) to disable downsampling; the default is
    /// off. The rate is kept in Hz: `prepare()` at another sample rate keeps
    /// the same hold frequency (a rate at or above the new sample rate is off).
    /// Values below 1 Hz are clamped to 1 Hz; `setDownsampleRate(0)` therefore
    /// produces a maximally destructive 1-second sample hold, NOT bypass.
    void setDownsampleRate(float rateHz);

    /// True at a bit depth below 32 or a downsample rate below the sample
    /// rate. At its defaults the crusher only rounds to a 2^-31 grid and
    /// clips at ±1; a host may bypass it then (Voice does).
    bool isEngaged() const { return half_ < 0x1p31f || downsampleInc_ < 1.0f; }

    float process(float input);

private:
    float sampleRate_ = 44100.0f;
    float half_ = 0x1p31f;                 // 2^(bits - 1), 32 bits
    float invHalf_ = 0x1p-31f;             // 2^-(bits - 1)
    float ceiling_ = 1.0f;                 // (half_ - 1) / half_, rounds to 1 at 32 bits
    float downsampleRateHz_ = std::numeric_limits<float>::infinity(); // as set; ∞ = off
    float downsampleInc_ = 1.0f;
    float downsamplePhase_ = 0.0f;
    float holdSample_ = 0.0f;
};

} // namespace ideath
