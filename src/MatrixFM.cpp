#include <ideath/MatrixFM.h>

#include <algorithm>
#include <cmath>

namespace ideath {

namespace {

constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kPi = 3.14159265358979323846f;

} // namespace

template <int N>
BasicMatrixFM<N>::BasicMatrixFM()
{
    out_[0].value = out_[0].target = 1.0f;
    for (auto& l : level_)
        l.value = l.target = 1.0f;
    prepare(44100.0f);
}

template <int N>
void BasicMatrixFM<N>::prepare(float sampleRate)
{
    sampleRate_ = sampleRate;
    baseFreq_ = std::clamp(baseFreq_, 0.0f, 0.45f * sampleRate_);
    factor_ = wantOversampling_ ? 2 : 1;
    applyRate();
    reset();
}

template <int N>
void BasicMatrixFM<N>::applyRate()
{
    rate_ = sampleRate_ * static_cast<float>(factor_);
    glideSamples_ = std::max(1, static_cast<int>(std::lround(kSmoothingSeconds * rate_)));
    chokeSamples_ = std::max(1, static_cast<int>(std::lround(kChokeSeconds * rate_)));
    for (auto& op : ops_)
    {
        // AdsrEnvelope turns seconds into per-sample rates when they are set,
        // so a new rate needs them set again (prepare also resets it).
        op.env.prepare(rate_);
        op.env.setAttack(op.attack);
        op.env.setDecay(op.decay);
        op.env.setSustain(op.sustain);
        op.env.setRelease(op.release);
    }
    updatePhaseIncrements();
    decimator_.reset();
    flush_ = 0;
}

template <int N>
void BasicMatrixFM<N>::reset()
{
    for (auto& op : ops_)
    {
        op.phase = 0.0;
        op.y1 = 0.0f;
        op.y2 = 0.0f;
        op.env.reset();
    }
    for (auto& row : mod_)
        for (auto& g : row) g.snap();
    for (auto& g : out_) g.snap();
    for (auto& g : level_) g.snap();
    glideTicks_ = 0;
    landRouting();
    chokePos_ = -1;
    gateStart_ = 0;
    pendingGate_ = -1;
    offCountdown_ = -1;
    sounding_ = false;
    flush_ = 0;
    decimator_.reset();
}

// --- Pitch ---------------------------------------------------------------

template <int N>
void BasicMatrixFM<N>::setFrequency(float hz)
{
    baseFreq_ = std::clamp(hz, 0.0f, 0.45f * sampleRate_);
    const double base = static_cast<double>(baseFreq_) / rate_;
    for (auto& op : ops_) op.phaseInc = base * op.freqFactor;
}

template <int N>
void BasicMatrixFM<N>::updatePhaseIncrements()
{
    for (auto& op : ops_)
        op.freqFactor = op.ratio * std::pow(2.0, op.detuneCents / 1200.0);
    setFrequency(baseFreq_);
}

// --- Notes ---------------------------------------------------------------

template <int N>
bool BasicMatrixFM<N>::isActive() const
{
    return sounding_ || flush_ > 0;
}

template <int N>
bool BasicMatrixFM<N>::heard() const
{
    if (chokePos_ >= 0) return true;
    unsigned live = 0;
    for (int i = 0; i < kNumOperators; ++i)
    {
        // An envelope held at sustain 0 is silent for good (a percussive
        // operator after its decay): it does not keep the voice active.
        const auto& env = ops_[i].env;
        const auto stage = env.getStage();
        if (stage != AdsrEnvelope::Stage::Idle
            && !(stage == AdsrEnvelope::Stage::Sustain && env.getValue() == 0.0f))
            live |= 1u << i;
    }
    // Heard: live, level > 0, and output > 0 or modulating a heard
    // operator.  Each pass adds one more modulation edge; a chain through
    // all N operators needs N − 1.
    const unsigned can = live & levelBits_;
    unsigned heard = can & outBits_;
    for (int pass = 1; pass < kNumOperators; ++pass)
    {
        unsigned more = heard;
        for (int i = 0; i < kNumOperators; ++i)
            if ((can >> i & 1u) && (modBits_[i] & heard)) more |= 1u << i;
        if (more == heard) break;
        heard = more;
    }
    return heard != 0;
}

template <int N>
void BasicMatrixFM<N>::noteOn(float velocity)
{
    pendingVelocity_ = std::clamp(velocity, 0.0f, 1.0f);
    pendingGate_ = -1;
    offCountdown_ = -1;
    if (chokePos_ >= 0)
    {
        // Already fading out: restart picks the new velocity, and a gate
        // counts from this noteOn.
        gateStart_ = chokePos_;
        return;
    }
    if (sounding_)
    {
        chokePos_ = 0;
        gateStart_ = 0;
        return;
    }
    // From silence: take a pending oversampling switch unless the 2×
    // decimator is still ringing out (the switch would cut it; it waits for
    // the next silence).  A decimator that has rung out holds only zeros,
    // so every hit from full silence starts from the same state; a hit
    // during the ring-out adds onto the tail.
    if (flush_ == 0) takeOversampling();
    restart();
}

template <int N>
void BasicMatrixFM<N>::noteOff()
{
    if (chokePos_ >= 0)
    {
        // The note has not started yet: keep the gate it was given (samples
        // since its noteOn) and release that long after it starts.  A later
        // noteOff would land in that release and change nothing.
        if (pendingGate_ < 0) pendingGate_ = chokePos_ - gateStart_;
        return;
    }
    offCountdown_ = -1;
    for (auto& op : ops_) op.env.noteOff();
}

template <int N>
void BasicMatrixFM<N>::restart()
{
    sounding_ = true;
    chokePos_ = -1;
    velocity_ = pendingVelocity_;
    updateVelocityFactors();
    // The output is silent here (fade finished, or the voice was idle), so
    // glides can jump to their targets without a step.
    for (auto& row : mod_)
        for (auto& g : row) g.snap();
    for (auto& g : out_) g.snap();
    for (auto& g : level_) g.snap();
    glideTicks_ = 0;
    landRouting();
    for (auto& op : ops_)
    {
        if (phaseReset_)
        {
            op.phase = 0.0;
            op.y1 = 0.0f;
            op.y2 = 0.0f;
        }
        // Start every envelope from 0 together (AdsrEnvelope's own retrigger
        // fade would start each operator's attack at a different time).
        op.env.reset();
        op.env.noteOn();
    }
    offCountdown_ = pendingGate_;
    pendingGate_ = -1;
}

template <int N>
void BasicMatrixFM<N>::updateVelocityFactors()
{
    for (auto& op : ops_) op.velFactor = 1.0f + op.velSens * (velocity_ - 1.0f);
}

// --- Routing -------------------------------------------------------------

template <int N>
void BasicMatrixFM<N>::setGlide(Glide& g, float target)
{
    // On an idle voice the glide is not rendered and the next note start
    // (restart) snaps it to the target, so the change applies at once.
    if (target == g.target) return;
    g.target = target;
    g.step = (target - g.value) / static_cast<float>(glideSamples_);
    g.remaining = glideSamples_;
    glideTicks_ = glideSamples_;
}

template <int N>
void BasicMatrixFM<N>::updateRouting()
{
    outTargetBits_ = 0;
    levelTargetBits_ = 0;
    for (int i = 0; i < kNumOperators; ++i)
    {
        modTargetBits_[i] = 0;
        for (int j = 0; j < kNumOperators; ++j)
            if (j != i && mod_[i][j].target > 0.0f) modTargetBits_[i] |= 1u << j;
        if (out_[i].target > 0.0f) outTargetBits_ |= 1u << i;
        if (level_[i].target > 0.0f) levelTargetBits_ |= 1u << i;
        // Until the glide lands the old value still sounds.
        modBits_[i] |= modTargetBits_[i];
    }
    outBits_ |= outTargetBits_;
    levelBits_ |= levelTargetBits_;
}

template <int N>
void BasicMatrixFM<N>::landRouting()
{
    for (int i = 0; i < kNumOperators; ++i) modBits_[i] = modTargetBits_[i];
    outBits_ = outTargetBits_;
    levelBits_ = levelTargetBits_;
}

template <int N>
void BasicMatrixFM<N>::setModulation(int src, int dst, float radians)
{
    if (!valid(src) || !valid(dst)) return;
    setGlide(mod_[src][dst], std::clamp(radians, 0.0f, kMaxModIndex));
    updateRouting();
}

template <int N>
float BasicMatrixFM<N>::getModulation(int src, int dst) const
{
    return valid(src) && valid(dst) ? mod_[src][dst].target : 0.0f;
}

template <int N>
void BasicMatrixFM<N>::setOutput(int op, float amount)
{
    if (!valid(op)) return;
    setGlide(out_[op], std::clamp(amount, 0.0f, 1.0f));
    updateRouting();
}

template <int N>
float BasicMatrixFM<N>::getOutput(int op) const
{
    return valid(op) ? out_[op].target : 0.0f;
}

// --- Per-operator parameters -------------------------------------------

template <int N>
void BasicMatrixFM<N>::setRatio(int op, float ratio)
{
    if (!valid(op)) return;
    const float r = std::clamp(ratio, kMinRatio, kMaxRatio);
    if (r == ops_[op].ratio) return;
    ops_[op].ratio = r;
    updatePhaseIncrements();
}

template <int N>
void BasicMatrixFM<N>::setDetune(int op, float cents)
{
    if (!valid(op)) return;
    const float c = std::clamp(cents, -kMaxDetuneCents, kMaxDetuneCents);
    if (c == ops_[op].detuneCents) return;
    ops_[op].detuneCents = c;
    updatePhaseIncrements();
}

template <int N>
void BasicMatrixFM<N>::setLevel(int op, float level)
{
    if (!valid(op)) return;
    setGlide(level_[op], std::clamp(level, 0.0f, 1.0f));
    updateRouting();
}

template <int N>
void BasicMatrixFM<N>::setAttack(int op, float seconds)
{
    if (!valid(op)) return;
    ops_[op].attack = std::clamp(seconds, 0.0f, kMaxEnvelopeSeconds);
    ops_[op].env.setAttack(ops_[op].attack);
}

template <int N>
void BasicMatrixFM<N>::setDecay(int op, float seconds)
{
    if (!valid(op)) return;
    ops_[op].decay = std::clamp(seconds, 0.0f, kMaxEnvelopeSeconds);
    ops_[op].env.setDecay(ops_[op].decay);
}

template <int N>
void BasicMatrixFM<N>::setSustain(int op, float level)
{
    if (!valid(op)) return;
    ops_[op].sustain = std::clamp(level, 0.0f, 1.0f);
    ops_[op].env.setSustain(ops_[op].sustain);
}

template <int N>
void BasicMatrixFM<N>::setRelease(int op, float seconds)
{
    if (!valid(op)) return;
    ops_[op].release = std::clamp(seconds, 0.0f, kMaxEnvelopeSeconds);
    ops_[op].env.setRelease(ops_[op].release);
}

template <int N>
void BasicMatrixFM<N>::setVelocitySensitivity(int op, float sens)
{
    if (!valid(op)) return;
    ops_[op].velSens = std::clamp(sens, 0.0f, 1.0f);
    // Takes effect at the next note start (a jump mid-note would step).
    if (!isActive()) updateVelocityFactors();
}

// --- Anti-aliasing -----------------------------------------------------

template <int N>
void BasicMatrixFM<N>::setOversampling(bool on)
{
    wantOversampling_ = on;
    if (!isActive()) takeOversampling();
}

template <int N>
void BasicMatrixFM<N>::takeOversampling()
{
    const int factor = wantOversampling_ ? 2 : 1;
    if (factor == factor_) return;
    factor_ = factor;
    applyRate();
}

// --- Render --------------------------------------------------------------

template <int N>
float BasicMatrixFM<N>::process()
{
    if (!sounding_)
    {
        if (flush_ > 0)
        {
            // 2×: let the decimator ring out what it still holds.
            --flush_;
            return decimator_.downsample(0.0f, 0.0f);
        }
        takeOversampling();
        return 0.0f;
    }
    float out;
    if (factor_ == 1)
    {
        out = renderSample();
    }
    else
    {
        const float even = renderSample();
        const float odd = renderSample();
        out = decimator_.downsample(even, odd);
        flush_ = kDecimatorFlush;
    }
    if (!heard()) endNote();
    return out;
}

template <int N>
void BasicMatrixFM<N>::endNote()
{
    // Nothing heard is left: the note is over.  Held operators end too, so
    // an idle voice stays silent until the next note whatever is changed
    // meanwhile (routing, sustain, oversampling), and a deferred noteOff
    // has nothing left to release.
    sounding_ = false;
    offCountdown_ = -1;
    for (auto& op : ops_) op.env.reset();
}

template <int N>
float BasicMatrixFM<N>::renderSample()
{
    if (glideTicks_ > 0)
    {
        --glideTicks_;
        for (auto& row : mod_)
            for (auto& g : row) g.tick();
        for (auto& g : out_) g.tick();
        for (auto& g : level_) g.tick();
        if (glideTicks_ == 0) landRouting();
    }

    if (offCountdown_ == 0)
    {
        // A noteOff that arrived during the retrigger fade, gate samples
        // into the new note.
        offCountdown_ = -1;
        for (auto& op : ops_) op.env.noteOff();
    }
    else if (offCountdown_ > 0)
    {
        --offCountdown_;
    }

    float y[kNumOperators];
    for (int dst = 0; dst < kNumOperators; ++dst)
    {
        Operator& op = ops_[dst];

        // Phase input (header: lower-numbered sources this sample, higher-
        // numbered ones from the previous sample, self as the mean of the
        // last two outputs).
        float pm = mod_[dst][dst].value * 0.5f * (op.y1 + op.y2);
        for (int src = 0; src < dst; ++src)
            pm += mod_[src][dst].value * y[src];
        for (int src = dst + 1; src < kNumOperators; ++src)
            pm += mod_[src][dst].value * ops_[src].y1;

        const float env = op.env.process();
        const float gain = env * level_[dst].value * op.velFactor;
        y[dst] = gain != 0.0f ? std::sin(kTwoPi * static_cast<float>(op.phase) + pm) * gain : 0.0f;

        op.phase += op.phaseInc;
        op.phase -= std::floor(op.phase);
    }

    float sum = 0.0f;
    float weights = 0.0f;
    for (int i = 0; i < kNumOperators; ++i)
    {
        Operator& op = ops_[i];
        op.y2 = op.y1;
        op.y1 = y[i];
        sum += out_[i].value * y[i];
        weights += out_[i].value;
    }
    float out = sum / std::max(1.0f, weights);

    if (chokePos_ >= 0)
    {
        // Half-cosine fade to exactly 0 on the last sample, then restart.
        const int p = ++chokePos_;
        out *= p >= chokeSamples_
                   ? 0.0f
                   : 0.5f * (1.0f + std::cos(kPi * static_cast<float>(p) / static_cast<float>(chokeSamples_)));
        if (p >= chokeSamples_) restart();
    }
    return out;
}

template class BasicMatrixFM<4>;
template class BasicMatrixFM<6>;

} // namespace ideath
