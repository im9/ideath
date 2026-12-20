#pragma once

namespace ideath {

/// Peak envelope compressor.
/// The level detector is a peak envelope follower followed by a second
/// one-pole, both in attack while their input is above them and in release
/// otherwise; the gain is the static threshold / ratio / knee curve of that
/// level. The two stages' times are scaled so a step in level still reaches
/// 63 % in the set attack or release time, as one one-pole would.
class Compressor
{
public:
    Compressor();

    /// Settings (threshold, ratio, times, makeup, knee) are kept; the time
    /// constants are recomputed for the new rate.
    void prepare(float sampleRate);
    void reset();

    /// Threshold in dB (e.g., -20.0). Signal above this is compressed.
    /// Clamped to [-120, 0]; positive values collapse to 0 dB.
    void setThreshold(float dB);

    /// Compression ratio (1.0 = no compression, inf = limiting).
    void setRatio(float ratio);

    /// Attack time in seconds: a rising step in level reaches 63 % in this
    /// time. Minimum 0.1 ms.
    void setAttack(float seconds);

    /// Release time in seconds: a falling step in level is 63 % of the way
    /// down in this time. Minimum 1 ms.
    void setRelease(float seconds);

    /// Makeup gain in dB. Applied after compression. Clamped to [-40, +40].
    void setMakeup(float dB);

    /// Knee width in dB (0 = hard knee). Soft knee smooths the transition.
    void setKnee(float dB);

    /// Process one sample. Returns compressed output.
    float process(float input);

    /// Current gain reduction in dB (for metering, always <= 0).
    float getGainReductionDb() const;

private:
    void updateTimeCoeffs();

    float sampleRate_ = 44100.0f;
    float thresholdDb_ = -20.0f;
    float ratio_ = 4.0f;
    float attackSec_ = 0.01f;   // kept across prepare()
    float releaseSec_ = 0.1f;
    float attackCoeff_ = 0.0f;
    float releaseCoeff_ = 0.0f;
    float makeupLinear_ = 1.0f;
    float kneeDb_ = 0.0f;

    float envelope_ = 0.0f;   // peak envelope (linear), detector stage 1
    float level_ = 0.0f;      // detector stage 2 (linear), drives the curve
    float gainDb_ = 0.0f;     // current gain reduction (dB, <= 0), for metering
};

} // namespace ideath
