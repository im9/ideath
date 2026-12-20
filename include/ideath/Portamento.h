#pragma once

namespace ideath {

/// Smooth pitch/value glide using exponential approach.
/// Useful for portamento, parameter smoothing, etc.
class Portamento
{
public:
    Portamento() = default;

    /// Keeps the glide time in seconds (the coefficient follows the rate).
    void prepare(float sampleRate);
    /// Returns the value and target to 0; the glide time is kept.
    void reset();

    /// Set glide time in seconds (99.3 % of the way in this time). 0 =
    /// instant (no glide); +inf = hold the current value.
    void setTime(float timeSec);

    /// Set the target value to glide towards. Non-finite targets are ignored.
    void setTarget(float target);

    /// Jump immediately to a value (no glide). Non-finite values are ignored.
    void setValue(float value);

    float process();

    float getValue() const { return static_cast<float>(current_); }
    float getTarget() const { return target_; }

private:
    void updateCoef();

    float sampleRate_ = 44100.0f;
    float timeSec_ = 0.0f; // 0 = instant
    // The glide runs in double (see process()); the output is its float.
    double current_ = 0.0;
    float target_ = 0.0f;
    double coef_ = 1.0; // 1.0 = instant, 0.0 = hold
};

} // namespace ideath
