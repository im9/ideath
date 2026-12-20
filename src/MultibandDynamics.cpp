#include <ideath/MultibandDynamics.h>
#include "NonFinite.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace ideath {

namespace {

constexpr float kMinMeanSquare = 1e-15f;               // −150 dB
// Band samples below this magnitude (−300 dBFS) square to 0: on silence the
// crossover's 1e−25 denormal guard leaves bands near 2e−22 at a 20 Hz split,
// whose square (≈ 6e−44) is itself denormal and would be formed every sample.
constexpr float kFlushBand = 1e-15f;

// Squares are capped at FLT_MAX: a finite band above 1.8e19 would square to
// inf, and inf in the mean square turns the gain into inf − inf = NaN.
float squareFlushed(float x)
{
    return std::fabs(x) < kFlushBand ? 0.0f : std::min(x * x, std::numeric_limits<float>::max());
}

// Mean squares below this are flushed to 0 (exponential decay toward the
// denormal range on silence); 50 dB under the detector floor, so readings
// are unaffected.
constexpr float kFlushMeanSquare = 1e-20f;
// The smoothed gain snaps to its target once within this (1e−6 dB =
// 1.2e−7 relative, under a float ulp of a unity factor): a gain decaying
// toward 0 dB would otherwise pass through the denormal range.
constexpr float kGainSnapDb = 1e-6f;
constexpr float kDbPerLog2Power = 3.01029995663981f;    // 10·log10(2)
constexpr float kLog2PerDbAmp = 0.166096404744368f;     // log2(10)/20

float dbToGain(float dB)
{
    return std::exp2(dB * kLog2PerDbAmp);
}

float onePoleCoeff(float seconds, float sampleRate)
{
    return std::exp(-1.0f / (seconds * sampleRate));
}

} // namespace

MultibandDynamics::MultibandDynamics()
{
    prepare(44100.0f);
}

void MultibandDynamics::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    xoverL_.prepare(sampleRate_);
    xoverR_.prepare(sampleRate_);
    xoverL_.setBandCount(3);
    xoverR_.setBandCount(3);
    for (auto& p : params_)
        updateDerived(p);
    updateTimeCoeffs();
    reset();
}

void MultibandDynamics::reset()
{
    xoverL_.reset();
    xoverR_.reset();
    for (auto& s : state_)
        s = BandState{};
}

int MultibandDynamics::clampBand(int band)
{
    return std::clamp(band, 0, kBands - 1);
}

void MultibandDynamics::updateDerived(BandParams& p) const
{
    p.downSlope = 1.0f - 1.0f / p.downRatio;
    p.upSlope = 1.0f - 1.0f / p.upRatio;
    p.lowerEff = std::min(p.lowerDb, p.upperDb);
    p.floorEff = std::min(p.floorDb, p.lowerEff);
}

void MultibandDynamics::updateTimeCoeffs()
{
    // Scaled times keep the setters' lower limits.
    rmsCoeff_ = 1.0f - onePoleCoeff(kRmsWindow * timeScale_, sampleRate_);
    for (auto& p : params_)
    {
        p.attackCoeff = onePoleCoeff(std::max(p.attack * timeScale_, 1e-4f), sampleRate_);
        p.releaseCoeff = onePoleCoeff(std::max(p.release * timeScale_, 1e-3f), sampleRate_);
    }
}

void MultibandDynamics::setCrossoverFrequencies(float lowHz, float highHz)
{
    xoverL_.setFrequencies(lowHz, highHz);
    xoverR_.setFrequencies(lowHz, highHz);
}

void MultibandDynamics::setUpperThreshold(int band, float dB)
{
    if (std::isnan(dB)) return;
    auto& p = params_[clampBand(band)];
    p.upperDb = std::clamp(dB, -120.0f, 0.0f);
    updateDerived(p);
}

void MultibandDynamics::setDownwardRatio(int band, float ratio)
{
    if (std::isnan(ratio)) return;
    auto& p = params_[clampBand(band)];
    p.downRatio = std::max(ratio, 1.0f);
    updateDerived(p);
}

void MultibandDynamics::setLowerThreshold(int band, float dB)
{
    if (std::isnan(dB)) return;
    auto& p = params_[clampBand(band)];
    p.lowerDb = std::clamp(dB, -120.0f, 0.0f);
    updateDerived(p);
}

void MultibandDynamics::setUpwardRatio(int band, float ratio)
{
    if (std::isnan(ratio)) return;
    auto& p = params_[clampBand(band)];
    p.upRatio = std::max(ratio, 1.0f);
    updateDerived(p);
}

void MultibandDynamics::setBoostCap(int band, float dB)
{
    if (std::isnan(dB)) return;
    auto& p = params_[clampBand(band)];
    p.capDb = std::clamp(dB, 0.0f, kMaxCapDb);
}

void MultibandDynamics::setFloor(int band, float dB)
{
    if (std::isnan(dB)) return;
    auto& p = params_[clampBand(band)];
    p.floorDb = std::clamp(dB, kLevelFloorDb, 0.0f);
    updateDerived(p);
}

void MultibandDynamics::setAttack(int band, float seconds)
{
    if (std::isnan(seconds)) return;
    auto& p = params_[clampBand(band)];
    const float t = std::clamp(seconds, 1e-4f, 10.0f);
    if (t == p.attack)
        return;
    p.attack = t;
    updateTimeCoeffs();
}

void MultibandDynamics::setRelease(int band, float seconds)
{
    if (std::isnan(seconds)) return;
    auto& p = params_[clampBand(band)];
    const float t = std::clamp(seconds, 1e-3f, 10.0f);
    if (t == p.release)
        return;
    p.release = t;
    updateTimeCoeffs();
}

void MultibandDynamics::setOutputGain(int band, float dB)
{
    if (std::isnan(dB)) return;
    auto& p = params_[clampBand(band)];
    const float g = std::clamp(dB, -40.0f, 40.0f);
    if (g == p.outputGainDb)
        return;
    p.outputGainDb = g;
    p.outputGain = dbToGain(g);
}

void MultibandDynamics::setDepth(float depth)
{
    if (std::isnan(depth)) return;
    depth_ = std::clamp(depth, 0.0f, 1.0f);
}

void MultibandDynamics::setTimeScale(float scale)
{
    if (std::isnan(scale)) return;
    const float s = std::clamp(scale, kMinTimeScale, kMaxTimeScale);
    if (s == timeScale_)
        return;
    timeScale_ = s;
    updateTimeCoeffs();
}

float MultibandDynamics::staticGainDb(const BandParams& p, float levelDb) const
{
    if (levelDb > p.upperDb)
        return -(levelDb - p.upperDb) * p.downSlope;
    if (levelDb < p.lowerEff && levelDb > p.floorEff)
        return std::min({ (p.lowerEff - levelDb) * p.upSlope, p.capDb, levelDb - p.floorEff });
    return 0.0f;
}

// Level, curve and gain ballistics for one band from its mean square;
// returns the band's output factor 1 + depth·(g·o − 1).
float MultibandDynamics::bandFactor(int band, float meanSquare)
{
    const auto& p = params_[band];
    auto& s = state_[band];
    if (!(s.msL >= kFlushMeanSquare)) // a NaN mean square flushes too
        s.msL = 0.0f;
    if (!(s.msR >= kFlushMeanSquare))
        s.msR = 0.0f;
    s.levelDb = kDbPerLog2Power * std::log2(std::max(meanSquare, kMinMeanSquare));
    const float target = staticGainDb(p, s.levelDb);
    // Falling gain (more cut, less boost) on the attack time, rising gain
    // on the release time.
    const float coeff = target < s.gainDb ? p.attackCoeff : p.releaseCoeff;
    s.gainDb = target + coeff * (s.gainDb - target);
    if (std::fabs(s.gainDb - target) < kGainSnapDb)
        s.gainDb = target;
    return 1.0f + depth_ * (dbToGain(s.gainDb) * p.outputGain - 1.0f);
}

float MultibandDynamics::process(float input)
{
    const auto b = xoverL_.process(input);
    const float band[kBands] = { b.low, b.mid, b.high };
    float m[kBands];
    for (int i = 0; i < kBands; ++i)
    {
        auto& s = state_[i];
        s.msL += rmsCoeff_ * (squareFlushed(band[i]) - s.msL);
        m[i] = bandFactor(i, s.msL);
    }
    return band[0] * m[0] + band[1] * m[1] + band[2] * m[2];
}

void MultibandDynamics::process(float& left, float& right)
{
    const auto bl = xoverL_.process(left);
    const auto br = xoverR_.process(right);
    const float bandL[kBands] = { bl.low, bl.mid, bl.high };
    const float bandR[kBands] = { br.low, br.mid, br.high };
    float m[kBands];
    for (int i = 0; i < kBands; ++i)
    {
        auto& s = state_[i];
        s.msL += rmsCoeff_ * (squareFlushed(bandL[i]) - s.msL);
        s.msR += rmsCoeff_ * (squareFlushed(bandR[i]) - s.msR);
        m[i] = bandFactor(i, std::max(s.msL, s.msR));
    }
    left = bandL[0] * m[0] + bandL[1] * m[1] + bandL[2] * m[2];
    right = bandR[0] * m[0] + bandR[1] * m[1] + bandR[2] * m[2];
}

float MultibandDynamics::getGainDb(int band) const
{
    return state_[clampBand(band)].gainDb;
}

float MultibandDynamics::getLevelDb(int band) const
{
    return state_[clampBand(band)].levelDb;
}

} // namespace ideath
