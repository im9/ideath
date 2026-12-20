#include <ideath/GranularProcessor.h>
#include "NonFinite.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace ideath {

namespace {

// Time a reverse grain takes to fade through the write-head seam.  Long enough
// to turn a full-scale step into a ramp, short against the ≥ 10 ms grains the
// seam matters for.
constexpr float kSeamFadeSeconds = 0.002f;

} // namespace

void GranularProcessor::prepare(float sampleRate, int bufferLengthSamples)
{
    // Buffer must be long enough that the modulo arithmetic in renderGrain()
    // is well-defined.  16 samples is an arbitrary floor — anything shorter
    // than a grain is unusable musically, and we want to avoid 0-length
    // corner cases.
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    bufferSize_ = std::max(bufferLengthSamples, 16);
    buffer_.assign(static_cast<size_t>(bufferSize_), 0.0f);
    reset();
}

void GranularProcessor::reset()
{
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
    writePos_   = 0;
    spawnTimer_ = 0.0f;
    for (auto& g : grains_)
        g.active = false;
    // Deterministic seed — two instances reset to the same state.
    rngState_ = seed_ != 0u ? seed_ : kZeroSeedState;
}

void GranularProcessor::writeSample(float input)
{
    // SOS 1 stops here too, so it holds the head exactly like freeze and
    // never touches a NaN or inf input.
    if (frozen_ || sos_ >= 1.0f)
        return;
    if (bufferSize_ <= 0)
        return;
    // A non-finite sample is written as silence: under SOS it would stay
    // in the ring, and grains would read it either way.
    input = detail::finiteOrZero(input);
    float& slot = buffer_[static_cast<size_t>(writePos_)];
    // SOS turns the ring into a feedback path, hence the denormal guard.  The
    // overwrite path stays a plain copy: the guard and the 0 · existing term
    // would both change the stored bits.
    if (sos_ > 0.0f)
        slot = input * (1.0f - sos_) + slot * sos_ + 1e-25f;
    else
        slot = input;
    ++writePos_;
    if (writePos_ >= bufferSize_)
        writePos_ = 0;
}

void GranularProcessor::setGrainRate(float hz)
{
    if (std::isnan(hz)) return;
    // Clamp to [0, sampleRate].  Negative becomes 0 (no spawn).  Above
    // sampleRate the spawn-per-sample saturates the pool; capping at SR
    // avoids surprising behaviour from grainRate > sampleRate (which would
    // otherwise be reinterpreted as 0 by 1/SR step).
    grainRate_ = std::clamp(hz, 0.0f, sampleRate_);
}

void GranularProcessor::setGrainRateKeepingPhase(float hz)
{
    if (std::isnan(hz)) return;
    const float newRate = std::clamp(hz, 0.0f, sampleRate_);
    // timer · rate is the fraction of the period still to go; keep it.  The
    // ratio is formed first so an unchanged rate gives exactly 1 (x / x = 1
    // in IEEE float) and leaves the timer bit-identical.
    //
    // Near-zero rates overflow: the ratio goes to inf for a tiny newRate,
    // and process()'s reload (+= 1 / grainRate) leaves an inf timer after a
    // tiny rate.  A zero timer is skipped (0 · inf = NaN), and the timer is
    // held at FLT_MAX before and after scaling, so a later rise brings it
    // back to within one new period instead of leaving it stuck at inf.
    if (grainRate_ > 0.0f && newRate > 0.0f && spawnTimer_ > 0.0f)
    {
        constexpr float kMax = std::numeric_limits<float>::max();
        spawnTimer_ = std::min(std::min(spawnTimer_, kMax) * (grainRate_ / newRate), kMax);
    }
    grainRate_ = newRate;
}

void GranularProcessor::setGrainSize(float seconds)
{
    if (std::isnan(seconds)) return;
    // 0.1 ms floor matches the test-suite expectation that 1 ms grains are
    // legal but degenerate; 1 s ceiling is musically reasonable and avoids
    // grains that outlive the buffer.
    grainSize_ = std::clamp(seconds, 1e-4f, 1.0f);
}

void GranularProcessor::setPitchSpread(float semitones)
{
    if (std::isnan(semitones)) return;
    // Allow up to ±24 semitones — two octaves either side.  Beyond that
    // the varispeed read aliases badly and grain envelopes start
    // overlapping in ways that no longer sound like granular synthesis.
    pitchSpread_ = std::clamp(semitones, 0.0f, 24.0f);
}

void GranularProcessor::setPitchOffset(float semitones)
{
    if (std::isnan(semitones)) return;
    // Bipolar transposition centre.  Same ±24 st range as pitchSpread_ so
    // the combined semis window (offset ± spread) stays inside ±48 st;
    // beyond that the varispeed read aliases badly for the same reasons
    // called out on setPitchSpread.
    pitchOffset_ = std::clamp(semitones, -24.0f, 24.0f);
}

void GranularProcessor::setPositionScatter(float amount)
{
    // Legacy convenience form: window `[0, amount]`.  All clamping happens
    // inside setReadWindow so both entry points share one code path.
    setReadWindow(0.0f, amount);
}

void GranularProcessor::setReadWindow(float nearOffset01, float farOffset01)
{
    if (std::isnan(nearOffset01) || std::isnan(farOffset01)) return;
    float n = std::clamp(nearOffset01, 0.0f, 1.0f);
    float f = std::clamp(farOffset01, 0.0f, 1.0f);
    // Canonicalise: if the caller passes them reversed (e.g. from a UI whose
    // "near" marker was dragged past its "far" marker), swap so the window
    // stays in `[min, max]` order.  Documented behaviour in the header.
    if (n > f) std::swap(n, f);
    readWindowNear_ = n;
    readWindowFar_  = f;
}

void GranularProcessor::setFreeze(bool on)
{
    frozen_ = on;
}

void GranularProcessor::setSos(float amount01)
{
    if (std::isnan(amount01)) return;
    sos_ = std::clamp(amount01, 0.0f, 1.0f);
}

void GranularProcessor::setPlaybackDirection(bool reverse)
{
    reverse_ = reverse;
}

void GranularProcessor::setSeed(uint32_t seed)
{
    if (seed == seed_)
        return;
    seed_ = seed;
    rngState_ = seed_ != 0u ? seed_ : kZeroSeedState;
}

int GranularProcessor::activeGrainCount() const
{
    int n = 0;
    for (const auto& g : grains_)
        if (g.active) ++n;
    return n;
}

void GranularProcessor::snapshotGrains(GrainSnapshot* out) const
{
    // Flat copy of the pool.  No allocation, no locks — a concurrent
    // process() call may tear individual grain fields (readPos/envPhase
    // advance every sample) but the snapshot is used at UI framerate so a
    // one-frame smear is invisible.  See the header docblock for rationale.
    for (int i = 0; i < kMaxGrains; ++i)
    {
        const Grain& g = grains_[i];
        out[i].active   = g.active;
        // The index rounded to float can land on bufferSize itself (a
        // double one hair below it); keep the documented [0, bufferSize).
        out[i].readPos  = std::min(static_cast<float>(g.readPos),
                                   std::nextafter(static_cast<float>(bufferSize_), 0.0f));
        out[i].envPhase = g.envPhase;
        out[i].pitch    = g.pitch;
    }
}

int GranularProcessor::writePos() const
{
    return writePos_;
}

int GranularProcessor::bufferSize() const
{
    return bufferSize_;
}

// xorshift32, matching ideath::Noise — same algorithm, separated state so
// we don't disturb Noise instances elsewhere.
float GranularProcessor::nextUniform01()
{
    rngState_ ^= rngState_ << 13;
    rngState_ ^= rngState_ >> 17;
    rngState_ ^= rngState_ << 5;
    constexpr float kScale = 1.0f / 4294967296.0f;  // 1 / 2^32
    return static_cast<float>(rngState_) * kScale;
}

float GranularProcessor::nextUniformPM1()
{
    return nextUniform01() * 2.0f - 1.0f;
}

void GranularProcessor::trySpawnGrain()
{
    if (bufferSize_ <= 0) return;
    if (grainRate_ <= 0.0f) return;

    // Find first inactive slot.  If none, drop the spawn silently — see
    // header comment on pool exhaustion.
    Grain* slot = nullptr;
    for (auto& g : grains_)
    {
        if (!g.active)
        {
            slot = &g;
            break;
        }
    }
    if (!slot) return;

    // Pitch: ratio = 2^(semis/12), semis ∈ pitchOffset ± pitchSpread.
    const float semis = pitchOffset_ + nextUniformPM1() * pitchSpread_;
    const float pitch = std::pow(2.0f, semis * (1.0f / 12.0f));

    // Read start position: a uniform offset in
    //   [readWindowNear · bufferSize, readWindowFar · bufferSize)
    // samples *behind* the current write head, wrapped into [0, bufferSize).
    // Note nextUniform01() is called unconditionally (even for degenerate
    // windows where near == far) to keep RNG consumption per spawn constant
    // — this preserves determinism across all readWindow configurations,
    // including the equivalence setPositionScatter(x) == setReadWindow(0, x).
    const float u = nextUniform01();
    const double offset = static_cast<double>(readWindowNear_
                                              + u * (readWindowFar_ - readWindowNear_))
                          * static_cast<double>(bufferSize_);
    double readPos = static_cast<double>(writePos_) - offset;
    // Modulo into [0, bufferSize_), kept fractional for the interpolated
    // read.  std::floor on a negative value gives the correct positive
    // remainder after the add-back.
    const double bsd = static_cast<double>(bufferSize_);
    readPos -= bsd * std::floor(readPos / bsd);
    if (readPos < 0.0) readPos += bsd;     // guard against fp drift
    if (readPos >= bsd) readPos -= bsd;
    const float bs = static_cast<float>(bufferSize_);

    // Grain size in samples; envelope advances 1/N per sample.
    const float grainSamples = std::max(grainSize_ * sampleRate_, 1.0f);

    slot->active   = true;
    slot->readPos  = readPos;
    slot->pitch    = pitch;
    slot->step     = reverse_ ? -pitch : pitch;
    slot->envPhase = 0.0f;
    slot->envInc   = 1.0f / grainSamples;

    // The read point closes on the seam at pitch samples per sample, plus one
    // while the head runs against it, so the fade spans that many samples per
    // unit of time and lasts the same at any speed.
    const bool  headHeld = frozen_ || sos_ >= 1.0f;
    const float closingSpeed = headHeld ? pitch : pitch + 1.0f;
    const float seamFade = std::clamp(kSeamFadeSeconds * sampleRate_ * closingSpeed,
                                      1.0f, bs * 0.25f);
    slot->seamFadeInv = 1.0f / seamFade;
}

float GranularProcessor::reverseSeamGain(const Grain& g) const
{
    // The seam lies between buffer_[writePos_ - 1] (newest) and
    // buffer_[writePos_] (oldest).  `ahead` is how far the read point sits
    // past the oldest sample; the two-point read straddles the seam once
    // `ahead` exceeds bufferSize - 1, where the distance below goes negative.
    // In double, like the read position: in float the distance would move
    // in steps of 0.25–0.5 samples in a buffer of millions.
    const double bs = static_cast<double>(bufferSize_);
    double ahead = g.readPos - static_cast<double>(writePos_);
    if (ahead < 0.0) ahead += bs;
    const float t = static_cast<float>(std::min(ahead, bs - 1.0 - ahead) * g.seamFadeInv);
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

float GranularProcessor::renderGrain(Grain& g) const
{
    // Linear-interpolated ring-buffer read at g.readPos.
    const double bs = static_cast<double>(bufferSize_);
    int i0 = static_cast<int>(g.readPos);
    // Robust against fp edge cases where readPos sits a touch below 0 or
    // a touch above bufferSize from upstream arithmetic.
    if (i0 < 0)              i0 = ((i0 % bufferSize_) + bufferSize_) % bufferSize_;
    else if (i0 >= bufferSize_) i0 %= bufferSize_;
    int i1 = i0 + 1;
    if (i1 >= bufferSize_) i1 -= bufferSize_;
    const float frac = static_cast<float>(g.readPos - std::floor(g.readPos));
    const float s0 = buffer_[static_cast<size_t>(i0)];
    const float s1 = buffer_[static_cast<size_t>(i1)];
    const float sample = s0 + frac * (s1 - s0);

    // Hann window over envPhase ∈ [0, 1):  0.5 − 0.5·cos(2π·envPhase).
    constexpr float kTwoPi = 6.28318530717958647692f;
    const float env = 0.5f - 0.5f * std::cos(kTwoPi * g.envPhase);

    // Advance read pointer (varispeed) and envelope.
    g.readPos += g.step;
    // Wrap read pos into [0, bufferSize_).  std::floor on the quotient
    // gives the correct positive remainder for both positive and negative
    // readPos.  The two trailing single-step adjustments guard against
    // rounding leaving readPos pinned exactly at bs or one ULP below 0
    // (which would otherwise drift indices over time).
    if (g.readPos >= bs || g.readPos < 0.0)
        g.readPos -= bs * std::floor(g.readPos / bs);
    if (g.readPos >= bs) g.readPos -= bs;
    if (g.readPos < 0.0) g.readPos += bs;

    g.envPhase += g.envInc;
    if (g.envPhase >= 1.0f)
        g.active = false;

    return sample * env;
}

float GranularProcessor::process()
{
    if (bufferSize_ <= 0)
        return 0.0f;

    // Spawn timer.  Counts down by one sample period each call.  When it
    // crosses zero, launch a grain (if pool has room) and reset by
    // 1/grainRate.  We may need to spawn multiple grains per call if the
    // timer was overdrawn (e.g. very high grainRate); cap the inner loop
    // at kMaxGrains to bound CPU and silently drop excess spawns.
    if (grainRate_ > 0.0f)
    {
        spawnTimer_ -= 1.0f / sampleRate_;
        int safety = kMaxGrains;
        while (spawnTimer_ <= 0.0f && safety-- > 0)
        {
            trySpawnGrain();
            spawnTimer_ += 1.0f / grainRate_;
        }
        // If the timer is still negative after kMaxGrains spawns this call
        // (grainRate ≫ sampleRate / kMaxGrains), clamp it forward to keep
        // future calls cheap.
        if (spawnTimer_ < 0.0f)
            spawnTimer_ = 1.0f / grainRate_;
    }

    // Sum active grains.  The reverse branch stays out of renderGrain():
    // inside it, the forward path measured about 20% slower.
    float sum = 0.0f;
    for (auto& g : grains_)
    {
        if (g.active)
        {
            if (g.step < 0.0f)
            {
                const float seamGain = reverseSeamGain(g);
                sum += renderGrain(g) * seamGain;
            }
            else
            {
                sum += renderGrain(g);
            }
        }
    }

    // Gain compensation — see test_GranularProcessor.cpp threshold
    // derivations.  O = grainRate · grainSize is the expected overlap;
    // 0.5 is the Hann mean; sqrt() targets power-preserving sum for
    // decorrelated grains, with a 0.5 floor so sparse-grain regimes
    // don't blow up.
    const float overlap = grainRate_ * grainSize_;
    const float denom = std::max(overlap * 0.5f, 0.5f);
    const float gain = 1.0f / std::sqrt(denom);

    return sum * gain;
}

} // namespace ideath
