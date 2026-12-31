#pragma once

namespace ideath {

/// Direct Form II Transposed biquad filter.
/// JUCE-free, real-time safe (no allocation after construction).
class Biquad
{
public:
    Biquad() = default;

    void reset();

    float process(float x);

    // Coefficient setters — all take Hz + Q + sampleRate.
    void setLowpass(float freqHz, float q, float sampleRate);
    void setHighpass(float freqHz, float q, float sampleRate);
    void setBandpass(float freqHz, float q, float sampleRate);

    /// setBandpass() for a filter that may be ringing: the ring goes on at
    /// the new frequency and decay from the phase it had, its amplitude
    /// scaled by `ringGain` (≥ 0).  setBandpass() alone keeps the state,
    /// which means another amplitude under another pole, so each retune of a
    /// ring can add energy.  Pass old Q / new Q when the output is multiplied
    /// by Q (as in ModalResonator), 1 to keep this filter's own output level.
    ///
    /// The coefficients are exactly setBandpass()'s.  The state is left
    /// alone, bit for bit, when it is zero or when neither the coefficients
    /// nor the level change; a NaN argument or a non-finite `ringGain`
    /// changes nothing at all.  A filter that did not oscillate (Q ≤ ½) has no
    /// phase to carry: its output goes on from the present value.
    void retuneBandpass(float freqHz, float q, float sampleRate, float ringGain = 1.0f);

    // Direct coefficient access (for custom filter types).
    void setCoefficients(float b0, float b1, float b2, float a1, float a2);

    // Read-only access for testing.
    float getB0() const { return b0_; }
    float getB1() const { return b1_; }
    float getB2() const { return b2_; }
    float getA1() const { return a1_; }
    float getA2() const { return a2_; }

private:
    float b0_ = 1.0f, b1_ = 0.0f, b2_ = 0.0f;
    float a1_ = 0.0f, a2_ = 0.0f;
    float z1_ = 0.0f, z2_ = 0.0f;
};

} // namespace ideath
