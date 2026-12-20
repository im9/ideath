#include <ideath/Distortion.h>
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

namespace {

constexpr double kPi = 3.14159265358979323846;

float dbToGain(float db) { return std::pow(10.0f, db / 20.0f); }

float onePoleCoeff(float seconds, float sampleRate)
{
    return 1.0f - std::exp(-1.0f / (seconds * sampleRate));
}

double tptG(float hz, float sampleRate)
{
    const double g = std::tan(kPi * static_cast<double>(hz) / static_cast<double>(sampleRate));
    return g / (1.0 + g);
}

// Envelopes below this are flushed to 0: 1e−12 of a knee width (or of the
// sag envelope's full scale) is 240 dB down, far under any audible effect
// and far above the denormal range.
constexpr float kFlushEnvelope = 1e-12f;

} // namespace

Distortion::Distortion()
{
    shaper_.setDcBlocking(false);
    shaper_.setMode(Waveshaper::Mode::Asymmetric);
    prepare(44100.0f);
}

void Distortion::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    sampleRate = sampleRate_;
    shaper_.prepare(sampleRate);
    dc_.prepare(sampleRate, Waveshaper::kDcCornerHz);
    bloomAttack_ = onePoleCoeff(kBloomAttackSec, sampleRate);
    bloomRelease_ = onePoleCoeff(bloomRecoverySec_, sampleRate);
    sagAttack_ = onePoleCoeff(kSagAttackSec, sampleRate);
    sagRelease_ = onePoleCoeff(kSagReleaseSec, sampleRate);
    updateTight();
    updateTone();
    updateCompensation();
    updateStarve();
    reset();
}

void Distortion::reset()
{
    shaper_.reset();
    dc_.reset();
    tightPre_.s = 0.0;
    tightPost_.s = 0.0;
    tone_.s = 0.0;
    bloomShift_ = 0.0f;
    sagEnv_ = 0.0f;
    dryPrev_ = 0.0f;
    dryHalfband_.reset();
}

void Distortion::setMode(Mode mode)
{
    if (mode == mode_)
        return;
    mode_ = mode;
    shaper_.setMode(mode == Mode::Fuzz ? Waveshaper::Mode::HardClip : Waveshaper::Mode::Asymmetric);
    updateCompensation();
    updateStarve();
}

void Distortion::setDrive(float db)
{
    if (std::isnan(db)) return;
    const float d = std::clamp(db, 0.0f, kMaxDriveDb);
    if (d == driveDb_)
        return;
    driveDb_ = d;
    updateCompensation();
}

void Distortion::setBias(float bias)
{
    if (std::isnan(bias)) return;
    const float b = std::clamp(bias, -1.0f, 1.0f);
    if (b == bias_)
        return;
    bias_ = b;
    shaper_.setBias(b);
    ceilPos_ = std::exp2(-Waveshaper::kBiasOctaves * std::max(b, 0.0f));
    updateStarve();
}

void Distortion::setTight(float cornerHz, float amountDb)
{
    if (std::isnan(cornerHz) || std::isnan(amountDb)) return;
    const float a = std::clamp(amountDb, 0.0f, kMaxTightDb);
    if (cornerHz == tightHzRequested_ && a == tightDb_)
        return;
    tightHzRequested_ = cornerHz;
    tightDb_ = a;
    updateTight();
}

void Distortion::setTone(float cornerHz)
{
    if (std::isnan(cornerHz)) return;
    if (cornerHz == toneHzRequested_)
        return;
    toneHzRequested_ = cornerHz;
    updateTone();
}

void Distortion::setBloom(float amount)
{
    if (std::isnan(amount)) return;
    bloom_ = std::clamp(amount, 0.0f, 1.0f);
}

void Distortion::setBloomRecovery(float seconds)
{
    if (std::isnan(seconds)) return;
    const float t = std::clamp(seconds, kMinBloomRecoverySec, kMaxBloomRecoverySec);
    if (t == bloomRecoverySec_)
        return;
    bloomRecoverySec_ = t;
    bloomRelease_ = onePoleCoeff(t, sampleRate_);
}

void Distortion::setSag(float db)
{
    if (std::isnan(db)) return;
    sagDb_ = std::clamp(db, 0.0f, kMaxSagDb);
}

void Distortion::setStarve(float width)
{
    if (std::isnan(width)) return;
    starve_ = std::clamp(width, 0.0f, 1.0f);
    updateStarve();
}

void Distortion::setLevel(float db)
{
    if (std::isnan(db)) return;
    const float d = std::clamp(db, -kMaxLevelDb, kMaxLevelDb);
    if (d == levelDb_)
        return;
    levelDb_ = d;
    level_ = dbToGain(d);
}

void Distortion::setMix(float mix)
{
    if (std::isnan(mix)) return;
    mix_ = std::clamp(mix, 0.0f, 1.0f);
}

void Distortion::setAntialiasing(Antialiasing mode)
{
    if (mode == shaper_.getAntialiasing())
        return;
    shaper_.setAntialiasing(mode);
    dryPrev_ = 0.0f;
    dryHalfband_.reset();
}

void Distortion::updateTight()
{
    const float top = std::min(kMaxTightHz, 0.45f * sampleRate_);
    const float hz = std::clamp(tightHzRequested_, kMinTightHz, top);
    const double G = tptG(hz, sampleRate_);
    const double k = 1.0 - static_cast<double>(dbToGain(-tightDb_));
    tightPre_.G = G;
    tightPost_.G = G;
    tightK_ = k;
    tightPostScale_ = 1.0 / (1.0 - k * G);
}

void Distortion::updateTone()
{
    const float top = 0.45f * sampleRate_;
    tone_.G = tptG(std::clamp(toneHzRequested_, std::min(kMinToneHz, top), top), sampleRate_);
}

void Distortion::updateCompensation()
{
    drive_ = dbToGain(driveDb_);
    shaper_.setDrive(drive_);
    const auto curveMode = mode_ == Mode::Fuzz ? Waveshaper::Mode::HardClip : Waveshaper::Mode::Asymmetric;
    comp_ = kCompensationRef / Waveshaper::curve(curveMode, kCompensationRef, drive_, 0.0f);
}

void Distortion::updateStarve()
{
    const float w = mode_ == Mode::Fuzz ? starve_ : 0.0f;
    shaper_.setDeadZone(w);
    clipPoint_ = ceilPos_ + w;
}

float Distortion::dryPath(float x)
{
    switch (shaper_.getAntialiasing())
    {
        case Antialiasing::Adaa:
        {
            const float m = 0.5f * (x + dryPrev_);
            dryPrev_ = x;
            return m;
        }
        case Antialiasing::Adaa2x:
        {
            float even, odd;
            dryHalfband_.upsample(x, even, odd);
            const float me = 0.5f * (even + dryPrev_);
            const float mo = 0.5f * (odd + even);
            dryPrev_ = odd;
            return dryHalfband_.downsample(me, mo);
        }
        case Antialiasing::Off:
        default:
            return x;
    }
}

float Distortion::process(float input)
{
    // A non-finite sample is silence: it would otherwise stay in the
    // filter, bloom and sag states.
    input = detail::finiteOrZero(input);

    const float dry = dryPath(input);

    // Tight pre-shelf: y = x − k·lp(x).
    const double x = static_cast<double>(input);
    const double preV = (x - tightPre_.s) * tightPre_.G;
    const double preLp = preV + tightPre_.s;
    tightPre_.s = preLp + preV + 1e-25;
    float p = static_cast<float>(x - tightK_ * preLp);

    // Sag, then the operating-point shift (in units of u = drive·x).
    if (sagEnv_ > 0.0f)
        p *= std::exp2(-sagDb_ * sagEnv_ * (1.0f / 6.0205999f));
    const float shifted = p - bloomShift_ / drive_;
    const float c = shaper_.process(shifted);

    // Bloom: charge on the positive excess over the clip point, recover
    // through the leak.
    const float target = bloom_ * std::max(drive_ * shifted - clipPoint_, 0.0f);
    bloomShift_ += (target > bloomShift_ ? bloomAttack_ : bloomRelease_) * (target - bloomShift_);
    bloomShift_ = std::min(bloomShift_, kMaxBloomShift);
    if (!(bloomShift_ >= kFlushEnvelope)) // a NaN shift flushes too
        bloomShift_ = 0.0f;

    // Sag envelope of |c| (only while sag is on; it releases to 0 otherwise).
    const float level = sagDb_ > 0.0f ? std::min(std::fabs(c), 1.0f) : 0.0f;
    sagEnv_ += (level > sagEnv_ ? sagAttack_ : sagRelease_) * (level - sagEnv_);
    if (!(sagEnv_ >= kFlushEnvelope)) // a NaN envelope flushes too
        sagEnv_ = 0.0f;

    // Tight post-shelf: solve y = x·(1 − k·G) − k·(1 − G)·s for x.
    const double y = static_cast<double>(c);
    const double post = (y + tightK_ * (1.0 - tightPost_.G) * tightPost_.s) * tightPostScale_;
    const double postV = (post - tightPost_.s) * tightPost_.G;
    const double postLp = postV + tightPost_.s;
    tightPost_.s = postLp + postV + 1e-25;

    float w = dc_.process(static_cast<float>(post));

    const double toneV = (static_cast<double>(w) - tone_.s) * tone_.G;
    const double toneLp = toneV + tone_.s;
    tone_.s = toneLp + toneV + 1e-25;
    w = static_cast<float>(toneLp) * comp_;

    if (mix_ == 1.0f)
        return level_ * w;
    return level_ * ((1.0f - mix_) * dry + mix_ * w);
}

} // namespace ideath
