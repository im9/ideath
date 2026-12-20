#pragma once

namespace ideath {

/// Band-limited-ish phase-accumulator oscillator.
/// Supports saw, square, and continuous morph between them.
class Oscillator
{
public:
    Oscillator() = default;

    void prepare(float sampleRate);
    void reset();

    void setFrequency(float freqHz);

    /// Returns next sample. waveform: 0.0 = square, 1.0 = saw. A per-sample
    /// argument, not clamped: outside [0, 1] the linear mix extrapolates
    /// past both shapes (Voice clamps its setting; other callers keep it in
    /// range). Nothing is stored, so a bad value affects only its sample.
    float process(float waveform = 1.0f);

    float getPhase() const { return phase_; }

    /// Advance phase by `delta` cycles and wrap to [0, 1). Hook for
    /// external phase coupling (e.g. Kuramoto-style audio-rate alignment
    /// driven by a consensus signal computed in the plugin layer).
    /// Positive delta pushes forward, negative retards.
    void nudgePhase(float delta);

private:
    float sampleRate_ = 44100.0f;
    float phase_ = 0.0f;
    float phaseInc_ = 0.0f;
};

} // namespace ideath
