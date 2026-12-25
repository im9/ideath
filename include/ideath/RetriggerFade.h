#pragma once

#include <algorithm>
#include <cmath>

namespace ideath {
namespace detail {

/// 1 ms fade-out FMSynth and DXFMSynth put before a note that arrives while
/// the voice sounds: pitch, velocity and phase would jump the output at full
/// level.  Holds the waiting note and its gate.  Not part of the public API.
class RetriggerFade
{
public:
    /// What the voice does before it renders the next sample, and the gain
    /// of that sample.
    struct Step
    {
        bool startNote = false;
        bool release = false;
        float gain = 1.0f;
    };

    void prepare(float sampleRate)
    {
        length_ = std::max(1, static_cast<int>(std::lround(0.001f * sampleRate)));
        reset();
    }

    void reset()
    {
        position_ = -1;
        gate_ = -1;
    }

    bool isRunning() const { return position_ >= 0; }
    float frequency() const { return frequency_; }
    float velocity() const { return velocity_; }

    /// A note on a sounding voice.  One that arrives during the fade
    /// replaces the waiting one.
    void begin(float frequency, float velocity)
    {
        frequency_ = frequency;
        velocity_ = velocity;
        position_ = std::max(position_, 0);
        noteOnPosition_ = position_;
        gate_ = -1;
    }

    /// Pitch of the waiting note.
    void setFrequency(float frequency) { frequency_ = frequency; }

    /// True if the noteOff belongs to the waiting note: it is then released
    /// as long after its start as the noteOff came after the noteOn.
    bool holdNoteOff()
    {
        if (!isRunning())
        {
            gate_ = -1;
            return false;
        }
        if (gate_ < 0) gate_ = position_ - noteOnPosition_;
        return true;
    }

    /// Call once per rendered sample.
    Step advance()
    {
        Step step;
        if (isRunning())
        {
            if (position_ < length_)
            {
                const float t = static_cast<float>(position_++) / static_cast<float>(length_);
                step.gain = 0.5f * (1.0f + std::cos(3.14159265358979323846f * t));
                return step;
            }
            position_ = -1;
            step.startNote = true;
        }
        if (gate_ >= 0)
            step.release = gate_-- == 0;
        return step;
    }

private:
    int length_ = 44;
    int position_ = -1;       // samples into the fade, −1 = none
    int noteOnPosition_ = 0;  // position_ at the latest noteOn
    int gate_ = -1;           // samples left to the release, −1 = none
    float frequency_ = 440.0f;
    float velocity_ = 1.0f;
};

} // namespace detail
} // namespace ideath
