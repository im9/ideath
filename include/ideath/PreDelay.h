#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace ideath {
namespace detail {

/// Pre-delay of HallReverb, ShimmerReverb and SpringReverb: a whole-sample
/// delay on a power-of-two ring.  Not part of the public API.
class PreDelay
{
public:
    /// Allocates for `maxSeconds`.  The delay is kept in seconds, so its
    /// length in samples follows the rate.
    void prepare(float sampleRate, float maxSeconds)
    {
        const int needed = static_cast<int>(std::ceil(maxSeconds * sampleRate)) + 1;
        int size = 1;
        while (size < needed)
            size <<= 1;
        buffer_.assign(static_cast<size_t>(size), 0.0f);
        mask_ = size - 1;
        write_ = 0;
        maxSeconds_ = maxSeconds;
        sampleRate_ = sampleRate;
        samples_ = static_cast<int>(seconds_ * sampleRate_);
    }

    void reset()
    {
        std::fill(buffer_.begin(), buffer_.end(), 0.0f);
        write_ = 0;
    }

    /// Clamped to [0, maxSeconds]; NaN keeps the delay.
    void setDelay(float seconds)
    {
        if (std::isnan(seconds)) return;
        seconds_ = std::clamp(seconds, 0.0f, maxSeconds_);
        samples_ = static_cast<int>(seconds_ * sampleRate_);
    }

    float process(float input)
    {
        buffer_[static_cast<size_t>(write_)] = input;
        const float delayed = buffer_[static_cast<size_t>((write_ - samples_) & mask_)];
        write_ = (write_ + 1) & mask_;
        return delayed;
    }

private:
    std::vector<float> buffer_;
    int mask_ = 0;
    int write_ = 0;
    int samples_ = 0;
    float seconds_ = 0.0f;
    float maxSeconds_ = 0.0f;
    float sampleRate_ = 44100.0f;
};

} // namespace detail
} // namespace ideath
