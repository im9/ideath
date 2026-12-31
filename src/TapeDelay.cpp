#include <ideath/TapeDelay.h>
#include "DspCommon.h"
#include "NonFinite.h"
#include <ideath/Saturation.h>
#include <algorithm>
#include <cmath>

namespace ideath {

using detail::kAntiDenormal;
using detail::kPi;
using detail::kTwoPi;
using detail::nextPow2;
using detail::rotatePhasor;

// Shortest read: 4-point Hermite needs the sample one newer than the
// interpolation interval, and the current input is written after the read.
static constexpr float kMinDelaySamples = 2.0f;

// In-loop diffuser: four Schroeder allpasses, mutually prime lengths at
// 48 kHz (1.4–4.0 ms, 10.4 ms in all).  g = kMaxDiffuseG · diffusion; at 0.7
// each stage rings for ≈ 19 × its length (T60 = 3·N / −log10 g), so a
// repeat is smeared over a few tens of ms and every pass smears it more.
static constexpr int kDiffuserLengths48k[4] = { 67, 101, 139, 191 };
static constexpr float kMaxDiffuseG = 0.7f;

static constexpr float kMaxOffsetSec = 0.05f;

// Crossfade between the straight and the diffused read when the delay
// crosses the diffuser's length: long enough that a 200 Hz tone's two
// reads (≈ 2 cycles apart) blend without a step, short against any echo.
// Linear: the two reads carry the same repeats, so they are correlated.
static constexpr float kDiffuseFadeSec = 0.005f;

// Diffusion changes glide over ≈ 10 ms: a Schroeder allpass's output has a
// −g·w term, so a step in g is a step in the output (0.35 measured on a
// 0.6-amplitude tone when diffusion jumps 0 → 0.7).
static constexpr float kDiffuseGlideSec = 0.01f;

// Tone filters: k = 1/Q at Q 0.707 (Butterworth).
static constexpr float kToneK = 1.0f / 0.707f;

// Cutoff changes glide with this time constant, as diffusion changes do.
// The TPT form alone is not enough in a loop: a low-pass alternating fast
// over a wide range can hold a peak like a sample-and-hold, and a pass then
// comes out with more energy than went in (feedback 0.9, 50 Hz / 21 kHz
// every 10 ms still grew).  With 5–50 ms of glide each of 126 patterns, up
// to feedback 0.98, faded; 10 ms is short enough to follow a sweep.
static constexpr float kToneGlideSec = 0.01f;

// When the diffuser starts with repeats already in flight, its allpasses
// are first run over this much of the loop's recent history, so they do not
// start from silence (the chain's longest ring at g = 0.7 is ≈ 19 × 4 ms).
// At least twice the chain's length, which passes this at very high rates
// (7968 samples at 768 kHz): a shorter run leaves silence inside the chain.
static constexpr int kWarmSamples = 4096;

// Clean-repeat ceiling: identity below kCleanKnee, tanh-shaped approach to
// 1 above it (unit slope at the knee, so no kink).
static constexpr float kCleanKnee = 0.8f;

static float cleanClip(float x)
{
    const float a = std::fabs(x);
    if (a <= kCleanKnee)
        return x;
    const float y = kCleanKnee + (1.0f - kCleanKnee) * std::tanh((a - kCleanKnee) / (1.0f - kCleanKnee));
    return std::copysign(y, x);
}

void TapeDelay::prepare(float sampleRate, float maxDelaySec)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    // At most 2^29 samples: rounded up to a power of two below, + 4 makes
    // that 2^30, and the next doubling would overflow int.
    maxDelaySamples_ = std::clamp(detail::bufferSamples(maxDelaySec, sampleRate_),
                                  kMinDelaySamples + 1.0f, 0.5f * detail::kMaxBufferSamples);
    // + 4: Hermite reads two samples past the integer delay; the extra
    // keeps the oldest read clear of the write head.  Power of two, so the
    // four taps wrap with a mask instead of a branch each.
    bufferSize_ = nextPow2(static_cast<int>(maxDelaySamples_) + 4);
    bufferMask_ = bufferSize_ - 1;
    diffuserSamples_ = 0.0f;
    for (Loop* loop : { &a_, &b_ })
    {
        loop->buffer.assign(static_cast<size_t>(bufferSize_), 0.0f);
        loop->diffused.assign(static_cast<size_t>(bufferSize_), 0.0f);
        for (int k = 0; k < 4; ++k)
        {
            AllpassFilter& ap = loop->diffuser[static_cast<size_t>(k)];
            ap.prepare(sampleRate_, 0.01f);
            ap.setDelay(static_cast<float>(kDiffuserLengths48k[k]) / 48000.0f);
        }
    }
    for (const AllpassFilter& ap : a_.diffuser)
        diffuserSamples_ += static_cast<float>(ap.getDelaySamples());

    toneGlide_ = std::exp(-1.0f / (kToneGlideSec * sampleRate_));
    updateToneTargets();
    diffuseGlide_ = std::exp(-1.0f / (kDiffuseGlideSec * sampleRate_));
    setDiffusion(diffusion_);
    setStereoOffset(offsetSec_);
    // Times and rates are kept in seconds and Hz; their sample counts and
    // steps are derived again for this rate (and this maximum delay).
    applyTimes();
    reset();
}

void TapeDelay::reset()
{
    for (Loop* loop : { &a_, &b_ })
    {
        clearLoop(*loop);
        loop->writePos = 0;
    }
    // Both copies are empty now, so a diffuser started from here is valid
    // from the first repeat on.
    written_ = 0;
    chainOn_ = false;
    diffusedFill_ = 0;
    diffuseMix_ = 0.0f;
    offsetDiffuseMix_ = 0.0f;
    gNow_ = gTarget_;
    applyDiffuseG();
    offsetHighpass_ = {};
    offsetLowpass_ = {};
    snapTone();
    wow_ = { 1.0f, 0.0f };
    flutter_ = { 1.0f, 0.0f };
}

void TapeDelay::setDelay(float delaySec)
{
    if (std::isnan(delaySec)) return;
    delaySec_ = delaySec;
    delaySamples_ = std::clamp(delaySec * sampleRate_, kMinDelaySamples, maxDelaySamples_);
}

void TapeDelay::applyTimes()
{
    setDelay(delaySec_);
    setWowDepth(wowDepthSec_);
    setWowRate(wowRateHz_);
    setFlutterDepth(flutterDepthSec_);
    setFlutterRate(flutterRateHz_);
}

void TapeDelay::setFeedback(float feedback)
{
    if (std::isnan(feedback)) return;
    feedback_ = std::clamp(feedback, -0.999f, 0.999f);
}

void TapeDelay::setMix(float mix)
{
    if (std::isnan(mix)) return;
    mix_ = std::clamp(mix, 0.0f, 1.0f);
}

void TapeDelay::setWowDepth(float seconds)
{
    if (std::isnan(seconds)) return;
    wowDepthSec_ = seconds;
    const float maxDepth = std::min(0.05f * sampleRate_, maxDelaySamples_ * 0.25f);
    wowDepthSamples_ = std::clamp(seconds * sampleRate_, 0.0f, maxDepth);
}

void TapeDelay::setWowRate(float rateHz)
{
    if (std::isnan(rateHz)) return;
    rateHz = std::clamp(rateHz, 0.01f, 10.0f);
    wowRateHz_ = rateHz;
    wowStep_ = { std::cos(kTwoPi * rateHz / sampleRate_), std::sin(kTwoPi * rateHz / sampleRate_) };
}

void TapeDelay::setFlutterDepth(float seconds)
{
    if (std::isnan(seconds)) return;
    flutterDepthSec_ = seconds;
    const float maxDepth = std::min(0.01f * sampleRate_, maxDelaySamples_ * 0.1f);
    flutterDepthSamples_ = std::clamp(seconds * sampleRate_, 0.0f, maxDepth);
}

void TapeDelay::setFlutterRate(float rateHz)
{
    if (std::isnan(rateHz)) return;
    rateHz = std::clamp(rateHz, 0.1f, 20.0f);
    flutterRateHz_ = rateHz;
    flutterStep_ = { std::cos(kTwoPi * rateHz / sampleRate_), std::sin(kTwoPi * rateHz / sampleRate_) };
}

void TapeDelay::setLowpass(float freqHz)
{
    if (std::isnan(freqHz)) return;
    // Hosts call setters every sample; recompute the coefficients only
    // on a change.
    if (freqHz == lowpassHz_)
        return;
    lowpassHz_ = freqHz;
    updateToneTargets();
}

void TapeDelay::setHighpass(float freqHz)
{
    if (std::isnan(freqHz)) return;
    if (freqHz == highpassHz_)
        return;
    highpassHz_ = freqHz;
    updateToneTargets();
}

void TapeDelay::setDrive(float drive)
{
    // No upper bound to clamp to, and tanh(inf · 0) is NaN on silent samples.
    if (!std::isfinite(drive)) return;
    drive_ = std::max(1.0f, drive);
}

void TapeDelay::setSaturation(bool enabled)
{
    saturation_ = enabled;
}

void TapeDelay::setDiffusion(float amount)
{
    if (std::isnan(amount)) return;
    diffusion_ = std::clamp(amount, 0.0f, 1.0f);
    gTarget_ = kMaxDiffuseG * diffusion_;
    // Nothing played since reset: no glide needed.
    if (written_ == 0)
    {
        gNow_ = gTarget_;
        applyDiffuseG();
    }
}

void TapeDelay::applyDiffuseG()
{
    for (Loop* loop : { &a_, &b_ })
        for (AllpassFilter& ap : loop->diffuser)
            ap.setFeedback(gNow_);
}

void TapeDelay::startDiffuser()
{
    chainOn_ = true;
    if (written_ == 0)
    {
        // Both copies start together: the diffused one is valid at once.
        diffusedFill_ = bufferSize_;
        return;
    }
    // Repeats are in flight.  Warm the allpasses on the recent history; the
    // diffused copy is read only once it holds a full delay (see run).
    diffusedFill_ = 0;
    const int warm = std::min(written_,
                              std::max(kWarmSamples, 2 * static_cast<int>(diffuserSamples_)));
    // One-off cost when diffusion is switched on mid-stream: ≈ 4 k samples
    // (above ≈ 197 kHz, 21 ms) × 4 allpasses per loop; the right loop only
    // exists in PingPong.
    const int loops = stereoMode_ == StereoMode::PingPong ? 2 : 1;
    Loop* const all[2] = { &a_, &b_ };
    for (int l = 0; l < loops; ++l)
    {
        Loop* loop = all[l];
        for (AllpassFilter& ap : loop->diffuser)
            ap.reset();
        for (int age = warm; age >= 1; --age)
        {
            float v = loop->buffer[static_cast<size_t>((loop->writePos - age) & bufferMask_)];
            for (AllpassFilter& ap : loop->diffuser)
                v = ap.process(v);
        }
    }
}

void TapeDelay::setStereoMode(StereoMode mode)
{
    // The right loop only runs in PingPong; clear it on entry so a tail
    // left from an earlier PingPong stretch does not replay.
    if (mode == StereoMode::PingPong && stereoMode_ != StereoMode::PingPong)
        clearLoop(b_);
    stereoMode_ = mode;
}

void TapeDelay::clearLoop(Loop& loop)
{
    std::fill(loop.buffer.begin(), loop.buffer.end(), 0.0f);
    std::fill(loop.diffused.begin(), loop.diffused.end(), 0.0f);
    loop.highpass = {};
    loop.lowpass = {};
    for (AllpassFilter& ap : loop.diffuser)
        ap.reset();
}

void TapeDelay::setStereoOffset(float seconds)
{
    if (std::isnan(seconds)) return;
    // Kept in seconds too, so prepare() at another rate keeps the time.
    offsetSec_ = std::clamp(seconds, 0.0f, kMaxOffsetSec);
    offsetSamples_ = offsetSec_ * sampleRate_;
}

void TapeDelay::updateToneTargets()
{
    // The high-pass stops 5 Hz under the low-pass ceiling, so the low-pass
    // range [hp + 5, 0.45·sr] below is never empty.
    const float hp = std::clamp(highpassHz_, 5.0f, sampleRate_ * 0.45f - 5.0f);
    const float lp = std::clamp(lowpassHz_, hp + 5.0f, sampleRate_ * 0.45f);
    moveTone(highpassCut_, hp, sampleRate_);
    moveTone(lowpassCut_, lp, sampleRate_);
    // Nothing played since reset: nothing to glide from.
    if (written_ == 0)
        snapTone();
}

void TapeDelay::moveTone(ToneCutoff& c, float cutoffHz, float sampleRate)
{
    // The cutoff in use stays where it is.
    const float target = std::log(std::tan(kPi * cutoffHz / sampleRate));
    c.offset += c.target - target;
    c.target = target;
}

void TapeDelay::snapTone()
{
    for (ToneCutoff* c : { &highpassCut_, &lowpassCut_ })
    {
        c->offset = 0.0f;
        applyTone(*c);
    }
}

void TapeDelay::glideTone(ToneCutoff& c) const
{
    // The distance decays, not the position: near −6 a float position is
    // 5e-7 apart, and steps of 1/480 of the distance (48 kHz) round to
    // nothing while it is still 1e-4 away.
    c.offset *= toneGlide_;
    // 1e-4 is 0.01 % of the cutoff, 0.17 cents.
    if (std::fabs(c.offset) < 1e-4f)
        c.offset = 0.0f;
    applyTone(c);
}

void TapeDelay::applyTone(ToneCutoff& c)
{
    const float g = std::exp(c.target + c.offset);
    c.a1 = 1.0f / (1.0f + g * (g + kToneK));
    c.a2 = g * c.a1;
    c.a3 = g * c.a2;
}

float TapeDelay::readDelay(const std::vector<float>& buffer, int writePos,
                           float delaySamples) const
{
    // 4-point cubic Hermite (Catmull-Rom).  A linear read at a fractional
    // delay is a low-pass applied once per repeat (|cos(πf/sr)| at fraction
    // 0.5: −1.5 dB per pass at 8 kHz), so clean repeats would dull audibly;
    // Hermite loses 0.3 dB there.  It is also smooth as a moving (wow /
    // flutter) delay crosses sample boundaries: a first-order allpass read,
    // whose state jumps at each crossing, measured 20 dB more high-band
    // artefacts.
    const int delayInt = static_cast<int>(delaySamples);
    const float f = delaySamples - static_cast<float>(delayInt);

    auto at = [&](int age) { return buffer[static_cast<size_t>((writePos - age) & bufferMask_)]; };
    const float ym1 = at(delayInt - 1);
    const float y0 = at(delayInt);
    const float y1 = at(delayInt + 1);
    const float y2 = at(delayInt + 2);
    const float c1 = 0.5f * (y1 - ym1);
    const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
    const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
    return ((c3 * f + c2) * f + c1) * f + y0;
}

float TapeDelay::color(ToneState& highpass, ToneState& lowpass, float wet) const
{
    // Tape playback coloring on every head read (first echo included).
    // TPT state-variable filters (as SVFilter), inline: SVFilter also computes
    // the outputs not used here, through a call per filter, which made the
    // delay 24 % slower.
    float band = 0.0f;
    const auto low = [&band](ToneState& s, const ToneCutoff& c, float x) {
        const float v3 = x - s.s2;
        band = c.a1 * s.s1 + c.a2 * v3;
        const float v2 = s.s2 + c.a2 * s.s1 + c.a3 * v3;
        s.s1 = 2.0f * band - s.s1 + kAntiDenormal;
        s.s2 = 2.0f * v2 - s.s2 + kAntiDenormal;
        return v2;
    };
    wet = detail::finiteOrZero(wet);
    const float under = low(highpass, highpassCut_, wet);
    const float colored = low(lowpass, lowpassCut_, wet - kToneK * band - under);
    return saturation_ ? Saturation::tanhDrive(colored, drive_) : cleanClip(colored);
}

float TapeDelay::loopRead(const Loop& loop, float delay, float diffuseMix) const
{
    // Each loop is written twice: straight, and through the diffuser (an
    // allpass chain of total length diffuserSamples_).  An allpass's group
    // delay averaged over frequency equals its length for any g, so reading
    // the diffused copy that much sooner puts each smeared repeat's energy
    // centroid at the asked-for time (at g = 0 the chain is a pure delay:
    // the echo is exactly where it was).  When the delay (at its modulation
    // trough) is shorter than the diffuser, the straight copy is read
    // instead; crossing that threshold crossfades the two reads over
    // kDiffuseFadeSec rather than jumping the read point by ≈ 10 ms.
    // A delay or offset raised soon after the diffuser started can ask for a
    // part of the diffused copy from before that (silence, or what an earlier
    // stretch left there): the read waits at the oldest written sample while
    // it fades to the straight one.  − 3: the fill counts the current sample,
    // written after the read, and Hermite needs two older ones.
    const float direct = std::max(kMinDelaySamples, delay);
    if (diffuseMix <= 0.0f)
        return readDelay(loop.buffer, loop.writePos, direct);
    const float oldest = static_cast<float>(diffusedFill_ - 3);
    const float shortened = std::max(kMinDelaySamples, std::min(delay - diffuserSamples_, oldest));
    const float diffused = readDelay(loop.diffused, loop.writePos, shortened);
    if (diffuseMix >= 1.0f)
        return diffused;
    const float straight = readDelay(loop.buffer, loop.writePos, direct);
    return straight + diffuseMix * (diffused - straight);
}

bool TapeDelay::diffuserActive() const
{
    return delaySamples_ - wowDepthSamples_ - flutterDepthSamples_
           >= diffuserSamples_ + kMinDelaySamples;
}

void TapeDelay::writeLoop(Loop& loop, float value)
{
    loop.buffer[static_cast<size_t>(loop.writePos)] = value + kAntiDenormal;
    // The diffuser (four serial allpasses, ≈ 12 ns/sample) only runs while
    // diffusion is on or its read is still fading out.
    if (chainOn_)
    {
        float v = value;
        for (AllpassFilter& ap : loop.diffuser)
            v = ap.process(v);
        loop.diffused[static_cast<size_t>(loop.writePos)] = v + kAntiDenormal;
    }
    loop.writePos = (loop.writePos + 1) & bufferMask_;
}

// Wow and flutter are rotating phasors (cos, sin), renormalised every
// sample; this replaces a phase accumulator and its wrap.
void TapeDelay::advanceLfos(float& wow, float& flutter, float* wowQ, float* flutterQ)
{
    wow = wow_.im;
    flutter = flutter_.im;
    if (wowQ)
    {
        *wowQ = wow_.re;
        *flutterQ = flutter_.re;
    }
    rotatePhasor(wow_, wowStep_);
    rotatePhasor(flutter_, flutterStep_);
}

float TapeDelay::process(float input)
{
    return run(input, false).first;
}

std::pair<float, float> TapeDelay::processStereo(float input)
{
    return run(input, true);
}

std::pair<float, float> TapeDelay::run(float input, bool stereo)
{
    // A non-finite sample is silence: it would otherwise stay in the loop.
    input = detail::finiteOrZero(input);

    // One code path for mono and stereo, so in Offset mode the left channel
    // of processStereo() is bit-identical to process() (in PingPong the left
    // loop is fed from the right one instead of itself).

    // Diffusion off and the diffuser stopped (the common case): nothing to
    // update, the straight copy is read.
    if (diffusion_ > 0.0f || chainOn_ || gNow_ != gTarget_)
    {
        // Diffusion amount: glide g toward its target.
        if (gNow_ != gTarget_)
        {
            gNow_ = gTarget_ + (gNow_ - gTarget_) * diffuseGlide_;
            if (std::fabs(gNow_ - gTarget_) < 1e-5f)
                gNow_ = gTarget_;
            applyDiffuseG();
        }

        // Run the diffuser while diffusion is on; read its copy once that
        // copy reaches back a full delay and the delay is longer than the
        // diffuser.  Otherwise (and while it winds down) read the straight
        // copy.
        const bool wanted = diffusion_ > 0.0f;
        if (wanted && !chainOn_)
            startDiffuser();
        const float fadeStep = 1.0f / (kDiffuseFadeSec * sampleRate_);
        const bool usable = wanted && chainOn_ && diffuserActive();
        // Reads stop at the maximum delay, and so does what they wait for.
        const float deepest = delaySamples_ + wowDepthSamples_ + flutterDepthSamples_;
        auto fade = [&](float& mix, float delay) {
            const float reach = std::min(delay, maxDelaySamples_) - diffuserSamples_ + 4.0f;
            const float target =
                usable && static_cast<float>(diffusedFill_) >= reach ? 1.0f : 0.0f;
            mix = target > mix ? std::min(target, mix + fadeStep)
                               : std::max(target, mix - fadeStep);
        };
        fade(diffuseMix_, deepest);
        // The Offset mode's right side reads further back, so it changes
        // over later, on its own; the left side stays the mono delay.
        fade(offsetDiffuseMix_, deepest + offsetSamples_);
        if (!wanted && chainOn_ && diffuseMix_ == 0.0f && offsetDiffuseMix_ == 0.0f)
            chainOn_ = false;
        if (chainOn_)
            diffusedFill_ = std::min(diffusedFill_ + 1, bufferSize_);
    }
    if (written_ < bufferSize_)
        ++written_;
    if (highpassCut_.offset != 0.0f)
        glideTone(highpassCut_);
    if (lowpassCut_.offset != 0.0f)
        glideTone(lowpassCut_);

    float wow, flutter, wowQ = 0.0f, flutterQ = 0.0f;
    advanceLfos(wow, flutter, stereo ? &wowQ : nullptr, &flutterQ);

    const float delayL = std::clamp(delaySamples_ + wow * wowDepthSamples_
                                        + flutter * flutterDepthSamples_,
                                    kMinDelaySamples, maxDelaySamples_);
    const float dry = input * (1.0f - mix_);
    const float coloredL = color(a_.highpass, a_.lowpass, loopRead(a_, delayL, diffuseMix_));

    if (!stereo)
    {
        writeLoop(a_, input + coloredL * feedback_);
        return { dry + coloredL * mix_, 0.0f };
    }

    // Right channel: wow/flutter in quadrature, so the modulation also
    // decorrelates the two sides.
    const float delayR = std::clamp(delaySamples_ + wowQ * wowDepthSamples_
                                        + flutterQ * flutterDepthSamples_,
                                    kMinDelaySamples, maxDelaySamples_);

    if (stereoMode_ == StereoMode::PingPong)
    {
        // Two loops cross-fed: input enters the left loop, each loop's
        // repeat is written into the other → echoes alternate L, R, L, …
        const float coloredR = color(b_.highpass, b_.lowpass, loopRead(b_, delayR, diffuseMix_));
        writeLoop(a_, input + coloredR * feedback_);
        writeLoop(b_, coloredL * feedback_);
        return { dry + coloredL * mix_, dry + coloredR * mix_ };
    }

    // Offset: one loop (the mono one), right channel read stereoOffset
    // later through its own coloring filters.
    const float coloredR = color(
        offsetHighpass_, offsetLowpass_,
        loopRead(a_, std::min(delayR + offsetSamples_, maxDelaySamples_), offsetDiffuseMix_));

    writeLoop(a_, input + coloredL * feedback_);
    return { dry + coloredL * mix_, dry + coloredR * mix_ };
}

} // namespace ideath
