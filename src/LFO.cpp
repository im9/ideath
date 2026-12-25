#include <ideath/LFO.h>
#include "DspCommon.h"
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

using detail::kTwoPi;

namespace {

// --- analytical waveform helpers, all bipolar [-1, 1], phase in [0, 1) ---

inline float waveSine(float phase)
{
    return std::sin(kTwoPi * phase);
}

inline float waveTriangle(float phase)
{
    return (phase < 0.5f) ? (4.0f * phase - 1.0f) : (3.0f - 4.0f * phase);
}

inline float waveSaw(float phase)
{
    return 2.0f * phase - 1.0f;
}

inline float waveSquare(float phase)
{
    return (phase < 0.5f) ? 1.0f : -1.0f;
}

// Curve morph: 0=sine, 1/3=tri, 2/3=saw, 1=square.  Implemented as three
// linear crossfade segments between the four analytical waveforms.  This is
// dirt cheap (LFO rate, no aliasing concerns) and gives perfectly predictable
// behaviour at the named anchor points.
inline float waveMorph(float curve, float phase)
{
    curve = std::clamp(curve, 0.0f, 1.0f);
    if (curve <= 1.0f / 3.0f)
    {
        const float t = curve * 3.0f; // 0..1
        return (1.0f - t) * waveSine(phase) + t * waveTriangle(phase);
    }
    if (curve <= 2.0f / 3.0f)
    {
        const float t = (curve - 1.0f / 3.0f) * 3.0f;
        return (1.0f - t) * waveTriangle(phase) + t * waveSaw(phase);
    }
    const float t = (curve - 2.0f / 3.0f) * 3.0f;
    return (1.0f - t) * waveSaw(phase) + t * waveSquare(phase);
}

// Shape ratio table: snap to a small set of musically meaningful poly-ratios
// that produce visually distinct Lissajous figures.  Index 0 (Shape=0) is
// unused — Shape=0 means "second oscillator silent" — but the table starts
// at a useful ratio for any positive Shape value.  Ratios > 1 so the second
// osc is faster than the carrier, which gives clearer beating.
constexpr double kShapeRatios[] = {
    5.0 / 4.0,   // 5:4
    4.0 / 3.0,   // 4:3
    3.0 / 2.0,   // 3:2  (== 2:3)
    5.0 / 3.0,   // 5:3
    2.0 / 1.0,   // 2:1  (== 1:2)
    5.0 / 2.0,   // 5:2
    3.0 / 1.0,   // 3:1  (== 1:3)
};
constexpr int kNumShapeRatios = sizeof(kShapeRatios) / sizeof(kShapeRatios[0]);

inline double pickShapeRatio(float shape)
{
    shape = std::clamp(shape, 0.0f, 1.0f);
    int idx = static_cast<int>(shape * static_cast<float>(kNumShapeRatios));
    if (idx >= kNumShapeRatios) idx = kNumShapeRatios - 1;
    return kShapeRatios[idx];
}

} // namespace

void LFO::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    phaseInc_ = static_cast<double>(rateHz_) / sampleRate_;
    reset();
}

void LFO::reset()
{
    phase_ = 0.0;
    phase2_ = 0.0;
    finished_ = false;
    holdValue_ = 0.0f;
    quantizeHold_ = 0.0f;
    prevPhase_ = 0.0;
    atStart_ = true;
    noiseState_ = 0x12345678u; // restore S&H RNG seed for deterministic replay
}

void LFO::setRate(float rateHz)
{
    // LFO rates are low but clamp to non-negative for safety.
    // No Nyquist upper bound — LFO at audio rate is a valid use case — so a
    // non-finite rate is ignored: an inf increment makes the phase NaN.
    if (!std::isfinite(rateHz)) return;
    rateHz_ = std::max(0.0f, rateHz);
    phaseInc_ = static_cast<double>(rateHz_) / sampleRate_;
}

void LFO::setWaveform(Waveform wf)
{
    waveform_ = wf;
}

void LFO::setPolarity(Polarity pol)
{
    polarity_ = pol;
}

void LFO::setOneShot(bool enabled)
{
    oneShot_ = enabled;
    if (!enabled)
        finished_ = false; // a held one-shot runs on from where it stopped
}

void LFO::setShape(float shape)
{
    if (std::isnan(shape)) return;
    shape_ = std::clamp(shape, 0.0f, 1.0f);
}

void LFO::setCurve(float curve)
{
    if (std::isnan(curve)) return;
    curve_ = std::clamp(curve, 0.0f, 1.0f);
}

void LFO::setQuantize(float quantize)
{
    if (std::isnan(quantize)) return;
    quantize_ = std::clamp(quantize, 0.0f, 1.0f);
}

void LFO::trigger()
{
    finished_ = false;
    phase_ = 0.0;
    phase2_ = 0.0;
    prevPhase_ = 0.0;
    atStart_ = true;
}

float LFO::process()
{
    if (finished_)
        return (polarity_ == Polarity::Unipolar) ? (holdValue_ + 1.0f) * 0.5f : holdValue_;

    prevPhase_ = phase_;
    phase_ += phaseInc_;

    // Check for one-shot completion.  The phase stays at 1 rather than
    // wrapping, so the held value is the end of the cycle (a saw holds +1,
    // a square −1), not its start.
    if (oneShot_ && phase_ >= 1.0)
    {
        phase_ = 1.0;
        finished_ = true;
    }
    else
    {
        phase_ -= std::floor(phase_);
    }

    // Advance second oscillator phase (used by Shape > 0).  Doing this
    // unconditionally keeps state coherent if Shape is modulated.
    {
        const double ratio = pickShapeRatio(shape_);
        phase2_ += phaseInc_ * ratio;
        phase2_ -= std::floor(phase2_);
    }

    // --- Carrier waveform ---
    //
    // Selection priority:
    //   * If curve_ is non-default (> 0), the new sine→tri→saw→square morph
    //     drives the carrier.
    //   * Otherwise the legacy `Waveform` enum selection is used unchanged.
    //
    // This keeps every existing caller bit-equivalent while letting the new
    // continuous Curve parameter take over when callers drive it.
    float carrier = 0.0f;
    const float phase = static_cast<float>(phase_);

    if (curve_ > 0.0f)
    {
        carrier = waveMorph(curve_, phase);
    }
    else
    {
        switch (waveform_)
        {
            case Waveform::Sine:
                carrier = waveSine(phase);
                break;
            case Waveform::Triangle:
                carrier = waveTriangle(phase);
                break;
            case Waveform::Square:
                carrier = waveSquare(phase);
                break;
            case Waveform::Saw:
                carrier = waveSaw(phase);
                break;
            case Waveform::SampleAndHold:
                if (phase_ < prevPhase_)
                    holdValue_ = detail::nextBipolar(noiseState_);
                carrier = holdValue_;
                break;
        }
    }

    // --- Shape: mix in second oscillator at a poly-rhythmic ratio ---
    //
    // The second oscillator uses the same morph curve so the timbral
    // character stays consistent.  Mix amount is half the Shape value so the
    // total amplitude stays bounded around ±1 (the two oscillators are
    // independent and can constructively add).
    if (shape_ > 0.0f)
    {
        const float phase2 = static_cast<float>(phase2_);
        const float second = (curve_ > 0.0f) ? waveMorph(curve_, phase2)
                                              : waveSine(phase2);
        const float mix = shape_ * 0.5f;
        carrier = (1.0f - mix) * carrier + mix * second;
    }

    // --- Quantize: lerp between smooth carrier and a once-per-cycle S&H ---
    //
    // The held value updates exactly once per LFO cycle (at phase wrap),
    // matching the spec's "1 sample hold per cycle".  The Quantize knob
    // crossfades between the smooth and held branches, so 0.5 produces the
    // documented hybrid (half slewed, half stepped).
    float out = carrier;
    if (quantize_ > 0.0f)
    {
        if (phase_ < prevPhase_ || atStart_)
            quantizeHold_ = carrier;
        out = (1.0f - quantize_) * carrier + quantize_ * quantizeHold_;
    }

    if (phase_ > 0.0)
        atStart_ = false;

    if (finished_)
        holdValue_ = out;

    // Convert to unipolar if needed
    if (polarity_ == Polarity::Unipolar)
        out = (out + 1.0f) * 0.5f;

    return out;
}

} // namespace ideath
