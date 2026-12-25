#include <ideath/FeedbackBuffer.h>
#include "DspCommon.h"
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

using detail::kAntiDenormal;

void FeedbackBuffer::prepare(float sampleRate, float maxLengthSec)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    bufferSize_ = static_cast<int>(detail::bufferSamples(maxLengthSec, sampleRate_)) + 1;
    buffer_.resize(static_cast<size_t>(bufferSize_), 0.0f);
    setCrossfade(crossfadeSec_); // kept in seconds (5 ms by default)
    reset();
}

void FeedbackBuffer::reset()
{
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
    writePos_ = 0;
    readPos_ = 0.0;
    loopLength_ = 0;
    overdubPos_ = -1;
    mode_ = Mode::Stopped;
}

void FeedbackBuffer::setFeedback(float feedback)
{
    if (std::isnan(feedback)) return;
    feedback_ = std::clamp(feedback, 0.0f, 1.0f);
}

void FeedbackBuffer::setMix(float mix)
{
    if (std::isnan(mix)) return;
    mix_ = std::clamp(mix, 0.0f, 1.0f);
}

void FeedbackBuffer::setSpeed(float speed)
{
    if (std::isnan(speed)) return;
    speed_ = std::clamp(speed, -4.0f, 4.0f);
}

void FeedbackBuffer::setCrossfade(float seconds)
{
    if (std::isnan(seconds)) return;
    crossfadeSec_ = seconds;
    // Clamped while still a float, so an inf or huge time never reaches the
    // cast.
    const float samples = std::clamp(seconds * sampleRate_, 0.0f,
                                     static_cast<float>(maxCrossfade()));
    if (static_cast<int>(samples) == crossfadeSamples_)
        return;
    crossfadeSamples_ = static_cast<int>(samples);
    overdubPos_ = -1; // the seam moved: the latched tail is another cell now
    rebuildSeamTable();
}

void FeedbackBuffer::rebuildSeamTable()
{
    // Resize the seam LUT. Allocates only when crossfadeSamples_ grows
    // past the previous high-water mark (std::vector::resize keeps
    // capacity). Typically called during prepare() or setCrossfade()
    // at setup time — not real-time.
    const size_t n = static_cast<size_t>(crossfadeSamples_);
    seamHeadGain_.resize(n);
    seamTailGain_.resize(n);
    if (n == 0)
        return;
    constexpr float kHalfPi = 1.570796327f;
    const float invCf = 1.0f / static_cast<float>(crossfadeSamples_);
    for (size_t i = 0; i < n; ++i)
    {
        const float x = static_cast<float>(i) * invCf;
        seamHeadGain_[i] = std::sin(kHalfPi * x);
        seamTailGain_[i] = std::cos(kHalfPi * x);
    }
}

void FeedbackBuffer::record()
{
    writePos_ = 0;
    readPos_ = 0.0;
    loopLength_ = 0;
    mode_ = Mode::Recording;
}

void FeedbackBuffer::stop()
{
    if (mode_ == Mode::Recording)
        loopLength_ = writePos_;
    mode_ = Mode::Stopped;
    readPos_ = 0.0;
}

void FeedbackBuffer::play()
{
    if (loopLength_ > 0)
    {
        readPos_ = startPosition();
        mode_ = Mode::Playing;
    }
}

void FeedbackBuffer::overdub()
{
    if (loopLength_ > 0)
    {
        readPos_ = startPosition();
        overdubPos_ = -1;
        mode_ = Mode::Overdub;
    }
}

double FeedbackBuffer::startPosition() const
{
    // For negative speed, start at end of playable region
    return speed_ < 0.0f ? static_cast<double>(effectiveLength() - 1) : 0.0;
}

double FeedbackBuffer::wrapPosition(double pos) const
{
    const double len = static_cast<double>(effectiveLength());
    pos = std::fmod(pos, len);
    if (pos < 0.0)
        pos += len;
    return pos;
}

int FeedbackBuffer::effectiveLength() const
{
    // When crossfade is active, the playback wraps at loopLength_ − crossfadeSamples_.
    // The final cf samples of the recorded buffer are not played directly;
    // they are reused as the "tail overlap" blended into the first cf samples
    // of the playback region (see readSample). This makes the wrap point
    // (pos = effectiveLength − 1 → pos = 0) seamless regardless of signal
    // shape, because buf[effLen − 1] and the pos=0 blend both converge to
    // the same audio neighborhood.
    if (!crossfadeActive())
        return loopLength_;
    return loopLength_ - crossfadeSamples_;
}

float FeedbackBuffer::readSample(int pos) const
{
    if (!crossfadeActive())
        return buffer_[static_cast<size_t>(pos)];

    // Blend head [0, cf) with tail [loopLength − cf, loopLength).
    // fade = pos / cf: at pos=0 output equals tail (buf[loopLength − cf]);
    // at pos=cf−1 output ≈ head (buf[cf−1]). In the middle region
    // [cf, effectiveLength−1] the signal passes through unmodified.
    // Seamless wrap: pos=effectiveLength−1 = loopLength − cf − 1 plays
    // buf[loopLength − cf − 1]; pos=0 plays buf[loopLength − cf].
    // For any smooth recorded signal these two samples are adjacent, so
    // the per-sample step at the wrap is bounded by the signal's own slope.
    //
    // Equal-power gains (cos²+sin²=1) keep the blend RMS constant across
    // the seam for decorrelated head/tail — which is the common case for
    // noise, dense textures, and any loop whose end/start aren't phase-
    // aligned. A linear (fade, 1−fade) blend would drop ~3 dB at the
    // midpoint of such seams, audible as a thinning on each loop repeat.
    if (pos < crossfadeSamples_)
    {
        const float head = buffer_[static_cast<size_t>(pos)];
        const float tail = buffer_[static_cast<size_t>(loopLength_ - crossfadeSamples_ + pos)];
        return head * seamHeadGain_[static_cast<size_t>(pos)]
             + tail * seamTailGain_[static_cast<size_t>(pos)];
    }
    return buffer_[static_cast<size_t>(pos)];
}

float FeedbackBuffer::readInterpolated(double pos) const
{
    const int effLen = effectiveLength();
    pos = wrapPosition(pos);

    int i0 = static_cast<int>(pos);
    int i1 = i0 + 1;
    if (i1 >= effLen)
        i1 = 0;

    const float frac = static_cast<float>(pos - std::floor(pos));
    const float s0 = readSample(i0);
    const float s1 = readSample(i1);
    return s0 + frac * (s1 - s0);
}

void FeedbackBuffer::writeOverdub(int pos, float input)
{
    // The feedback scales the stored samples, not the signal read from
    // them.  Writing the read signal back processes the loop again on every
    // pass: the seam blend (h·sin + t·cos) grows toward t·cos / (1 − sin),
    // and at a fractional position the interpolation is a low-pass.
    //
    // Inside the seam two cells sound together, the head h and its partner
    // t in the tail.  Both are scaled by the feedback and take the input
    // through their own read gain, so the next pass reads
    //   (fb·h + x·sin)·sin + (fb·t + x·cos)·cos = fb·(h·sin + t·cos) + x,
    // the same as anywhere else in the loop, and x runs on across the wrap
    // (at pos 0 all of it is in the tail, which follows the last cell).
    //
    // Below unity speed the head stays on a cell for several samples: each
    // of them starts again from what the cell held before (the last input
    // wins), so feedback and input count once per pass.
    const bool seam = crossfadeActive() && pos < crossfadeSamples_;
    const size_t head = static_cast<size_t>(pos);
    const size_t tail = seam ? static_cast<size_t>(loopLength_ - crossfadeSamples_ + pos) : head;
    if (pos != overdubPos_)
    {
        overdubPos_ = pos;
        overdubHead_ = buffer_[head];
        if (seam)
            overdubTail_ = buffer_[tail];
    }

    if (seam)
    {
        buffer_[head] = input * seamHeadGain_[head] + overdubHead_ * feedback_ + kAntiDenormal;
        buffer_[tail] = input * seamTailGain_[head] + overdubTail_ * feedback_ + kAntiDenormal;
        return;
    }
    buffer_[head] = input + overdubHead_ * feedback_ + kAntiDenormal;
}

float FeedbackBuffer::process(float input)
{
    // A non-finite sample is silence: recorded, it would replay every pass.
    input = detail::finiteOrZero(input);

    float output = 0.0f;

    switch (mode_)
    {
    case Mode::Stopped:
        return input;

    case Mode::Recording:
        buffer_[static_cast<size_t>(writePos_)] = input;
        ++writePos_;
        if (writePos_ >= bufferSize_)
        {
            loopLength_ = bufferSize_;
            mode_ = Mode::Playing;
            readPos_ = 0.0;
        }
        return input;

    case Mode::Playing:
        output = readInterpolated(readPos_);
        readPos_ = wrapPosition(readPos_ + static_cast<double>(speed_));
        return input * (1.0f - mix_) + output * mix_;

    case Mode::Overdub:
    {
        output = readInterpolated(readPos_);
        // Tape-style: write at read position. Skip write when frozen (speed=0)
        if (speed_ != 0.0f)
            writeOverdub(static_cast<int>(wrapPosition(readPos_)), input);
        const double next = readPos_ + static_cast<double>(speed_);
        // Compared before the wrap: a loop can be so short, or a step so
        // long, that the head comes back to the cell it just left.
        if (std::floor(next) != std::floor(readPos_))
            overdubPos_ = -1;
        readPos_ = wrapPosition(next);
        return input * (1.0f - mix_) + output * mix_;
    }
    }

    return input;
}

} // namespace ideath
