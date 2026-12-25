#pragma once

#include <vector>

namespace ideath {

/// Long circular-buffer looper with record, overdub, and playback modes.
/// Builds on the same circular buffer concept as DelayLine but designed
/// for looper-style operation: record a phrase, then overdub or play back.
class FeedbackBuffer
{
public:
    enum class Mode { Stopped, Recording, Overdub, Playing };

    /// Prepared at 44.1 kHz (and the default sizes), so an instance is
    /// usable before its own prepare().
    FeedbackBuffer() { prepare(44100.0f); }

    /// Allocate buffer for up to maxLengthSec seconds.
    void prepare(float sampleRate, float maxLengthSec = 10.0f);
    void reset();

    /// Set feedback amount for overdub (0 = replace, 1 = full mix). Clamped to [0, 1].
    /// Scales each stored sample the head stops on once per pass; at 1 with
    /// no input the loop keeps its level, the seam included.  Above speed ±1
    /// the head skips samples, and those keep what they held.
    void setFeedback(float feedback);

    /// Set dry/wet mix (0 = fully dry, 1 = fully wet). Clamped to [0, 1].
    void setMix(float mix);

    /// Set playback speed. 1.0 = normal, 0.5 = half speed, -1.0 = reverse.
    /// Clamped to [-4, 4]. Uses linear interpolation for fractional positions.
    void setSpeed(float speed);
    float getSpeed() const { return speed_; }

    /// Start recording (resets loop length).
    void record();

    /// Stop recording and set loop length, or stop playback.
    void stop();

    /// Start playback from beginning of loop.
    void play();

    /// Start overdub (play + record layered).
    void overdub();

    /// Process one sample.
    float process(float input);

    Mode getMode() const { return mode_; }
    int getLoopLength() const { return loopLength_; }

    /// Set crossfade length in seconds (default 0.005 = 5ms; kept across
    /// prepare()).
    void setCrossfade(float seconds);

private:
    float readSample(int pos) const;
    float readInterpolated(double pos) const;
    void writeOverdub(int pos, float input);
    bool crossfadeActive() const
    {
        return crossfadeSamples_ > 0 && loopLength_ > crossfadeSamples_ * 2;
    }
    int effectiveLength() const;
    double startPosition() const;            // where play() / overdub() begin
    double wrapPosition(double pos) const;   // into [0, effectiveLength)
    // The longest crossfade kept: one past half the buffer.  The crossfade
    // acts only on loops longer than twice it, and a loop is at most the
    // buffer long, so anything from here up is off, as any longer request
    // is; the cap keeps cf · 2 and the seam table bounded.
    int maxCrossfade() const { return bufferSize_ / 2 + 1; }

    void rebuildSeamTable();

    float sampleRate_ = 44100.0f;
    std::vector<float> buffer_;
    // Precomputed equal-power seam gains: seamHeadGain_[p] = sin(π·p/(2·cf)),
    // seamTailGain_[p] = cos(π·p/(2·cf)). Sized to crossfadeSamples_ by
    // rebuildSeamTable() whenever the crossfade length changes. Avoids a
    // per-sample sin/cos call in the playback hot path.
    std::vector<float> seamHeadGain_;
    std::vector<float> seamTailGain_;
    int bufferSize_ = 0;
    int writePos_ = 0;
    double readPos_ = 0.0;
    int loopLength_ = 0;
    // The cell the overdub head is on (−1: it has just moved) and what it held, with
    // its tail partner inside the seam, before the head reached it.
    int overdubPos_ = -1;
    float overdubHead_ = 0.0f;
    float overdubTail_ = 0.0f;
    int crossfadeSamples_ = 0;
    float crossfadeSec_ = 0.005f; // as asked, kept across prepare()
    Mode mode_ = Mode::Stopped;
    float feedback_ = 0.8f;
    float mix_ = 1.0f;
    float speed_ = 1.0f;
};

} // namespace ideath
