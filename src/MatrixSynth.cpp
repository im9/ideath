#include <ideath/MatrixSynth.h>

#include "MatrixVoiceCore.inl"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace ideath {

namespace {

constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kHalfPi = 1.57079632679489661923f;
constexpr double kPiD = 3.14159265358979323846;
constexpr float kInvTwoPi = 0.15915494309189533577f;

constexpr int kSize = 4096;
constexpr int kStride = kSize + 1; // one guard sample per table
constexpr int kLevels = 11;
constexpr int kShapes = 3; // triangle, saw, square

/// Band-limited triangle, saw and square for 1, 2, 4 … 1024 harmonics, in
/// sine phase, each shape scaled by one factor (its largest peak over all
/// levels) so every level peaks ≤ 1 and the fundamental is the same at
/// every level.  Sample-rate independent; built once per process.
struct ShapeTables
{
    std::vector<float> data;

    ShapeTables() : data(static_cast<size_t>(kShapes * kLevels * kStride))
    {
        std::vector<double> sine(kSize);
        for (int n = 0; n < kSize; ++n)
            sine[static_cast<size_t>(n)] = std::sin(2.0 * kPiD * n / kSize);

        std::vector<double> acc(kSize);
        std::vector<double> levels(static_cast<size_t>(kLevels * kSize));
        for (int s = 0; s < kShapes; ++s)
        {
            std::fill(acc.begin(), acc.end(), 0.0);
            int k = 1;
            double peak = 0.0;
            for (int level = 0; level < kLevels; ++level)
            {
                const int harmonics = 1 << level;
                for (; k <= harmonics; ++k)
                {
                    double c = 0.0;
                    if (s == 0 && (k & 1)) // triangle: 8/(π²k²), alternating odd
                        c = 8.0 / (kPiD * kPiD * k * k) * (((k - 1) / 2) % 2 == 0 ? 1.0 : -1.0);
                    else if (s == 1) // saw (1 − 2φ): 2/(πk)
                        c = 2.0 / (kPiD * k);
                    else if (s == 2 && (k & 1)) // square: 4/(πk), odd
                        c = 4.0 / (kPiD * k);
                    if (c == 0.0) continue;
                    for (int n = 0; n < kSize; ++n)
                        acc[static_cast<size_t>(n)] += c * sine[static_cast<size_t>((k * n) & (kSize - 1))];
                }
                for (int n = 0; n < kSize; ++n)
                {
                    const double v = acc[static_cast<size_t>(n)];
                    levels[static_cast<size_t>(level * kSize + n)] = v;
                    peak = std::max(peak, std::abs(v));
                }
            }
            for (int level = 0; level < kLevels; ++level)
            {
                float* t = &data[static_cast<size_t>((s * kLevels + level) * kStride)];
                for (int n = 0; n < kSize; ++n)
                    t[n] = static_cast<float>(levels[static_cast<size_t>(level * kSize + n)] / peak);
                t[kSize] = t[0];
            }
        }
    }
};

const float* shapeTables()
{
    static const ShapeTables tables; // thread-safe one-time build (C++11)
    return tables.data.data();
}

inline float lookup(const float* t, float phase)
{
    const float pos = phase * static_cast<float>(kSize);
    int i = static_cast<int>(pos);
    const float f = pos - static_cast<float>(i);
    i &= kSize - 1; // phase rounding up to 1.0 wraps to the start
    return t[i] + f * (t[i + 1] - t[i]);
}

/// log2 by exponent + linear mantissa: exact at powers of two, monotonic,
/// within 0.086 of log2 between them.  It only picks the crossfade weight
/// between two tables that are both below the harmonic limit, so its error
/// moves the timbre by a fraction of an octave of roll-off, never past the
/// limit.
inline float roughLog2(float x)
{
    uint32_t bits;
    std::memcpy(&bits, &x, sizeof bits);
    const int e = static_cast<int>((bits >> 23) & 0xFFu) - 127;
    const float m = static_cast<float>(bits & 0x7FFFFFu) * (1.0f / 8388608.0f);
    return static_cast<float>(e) + m;
}

inline float randomSign(uint32_t& s)
{
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return (s & 0x80000000u) ? 1.0f : -1.0f;
}

MatrixKind clampKind(MatrixKind k)
{
    return static_cast<MatrixKind>(std::clamp(static_cast<int>(k), 0, static_cast<int>(MatrixKind::Filter)));
}

constexpr uint32_t seedFor(int op)
{
    return (0x9E3779B9u * static_cast<uint32_t>(op + 1)) | 1u; // never 0 (xorshift fixed point)
}

} // namespace

// --- Construction --------------------------------------------------------

template <int N>
BasicMatrixSynth<N>::BasicMatrixSynth()
{
    tables_ = shapeTables();
    for (auto& x : ext_)
    {
        x.foldGain.set(1.0f);
        x.modeWeight[0].set(1.0f);
    }
    this->prepare(44100.0f);
}

// --- Hooks ---------------------------------------------------------------

template <int N>
void BasicMatrixSynth<N>::onRate()
{
    dcCoef_ = std::exp(-kTwoPi * kFoldDcHz / this->rate_);
    tableLimit_ = this->factor_ == 2 ? 0.375f : 0.5f;
    for (int op = 0; op < N; ++op)
    {
        updatePitchCoef(op);
        ext_[op].cachedCutoff = -1.0f; // coefficients depend on the rate
    }
}

template <int N>
void BasicMatrixSynth<N>::onReset()
{
    for (int op = 0; op < N; ++op)
    {
        Ext& x = ext_[op];
        takePendingKind(op); // idle from here on: a deferred kind applies
        clearKindState(op);
        x.pmPrev = 0.0f;
        x.pitchOct = 0.0f;
        x.pitchMul = 1.0;
        x.rng = seedFor(op);
        x.noiseA = randomSign(x.rng);
        x.noiseB = randomSign(x.rng);
    }
}

template <int N>
void BasicMatrixSynth<N>::beginNote()
{
    // A kind deferred by a live setKind first, then the staged set (a
    // staged kind wins over a live one).
    for (int op = 0; op < N; ++op) takePendingKind(op);
    applyStaged();
}

template <int N>
void BasicMatrixSynth<N>::takePendingKind(int op)
{
    Ext& x = ext_[op];
    if (x.pendingKind < 0) return;
    applyKind(op, static_cast<Kind>(x.pendingKind));
    x.pendingKind = -1;
}

template <int N>
void BasicMatrixSynth<N>::onRestart()
{
    for (int op = 0; op < N; ++op)
    {
        startPitchEnvelope(op);
        if (this->phaseReset_)
        {
            // Same start as a fresh voice: kind state, noise sequence and
            // the shape tables' phase history from zero.
            Ext& x = ext_[op];
            clearKindState(op);
            x.pmPrev = 0.0f;
            x.rng = seedFor(op);
            x.noiseA = randomSign(x.rng);
            x.noiseB = randomSign(x.rng);
        }
    }
}

template <int N>
void BasicMatrixSynth<N>::tickGlides()
{
    for (auto& x : ext_)
    {
        x.shape.tick();
        x.foldGain.tick();
        x.foldBias.tick();
        x.resonance.tick();
        for (auto& w : x.modeWeight) w.tick();
    }
}

template <int N>
void BasicMatrixSynth<N>::snapGlides()
{
    for (auto& x : ext_)
    {
        x.shape.snap();
        x.foldGain.snap();
        x.foldBias.snap();
        x.resonance.snap();
        for (auto& w : x.modeWeight) w.snap();
    }
}

template <int N>
void BasicMatrixSynth<N>::clearKindState(int op)
{
    Ext& x = ext_[op];
    x.noisePos = 0.0f;
    x.foldPrev = 0.0f;
    x.dcIn = 0.0f;
    x.dcOut = 0.0f;
    x.ic1 = 0.0f;
    x.ic2 = 0.0f;
}

template <int N>
void BasicMatrixSynth<N>::startPitchEnvelope(int op)
{
    Ext& x = ext_[op];
    if (x.pitchStart == 1.0f)
    {
        x.pitchOct = 0.0f;
        x.pitchMul = 1.0;
        return;
    }
    x.pitchOct = std::log2(x.pitchStart);
    x.pitchMul = std::exp2(static_cast<double>(x.pitchOct));
}

template <int N>
void BasicMatrixSynth<N>::updatePitchCoef(int op)
{
    // Same −60 dB convention as AdsrEnvelope::calcCoef: the offset falls to
    // 1/1000 in `fall` seconds (at least one sample).
    const float samples = std::max(1.0f, ext_[op].pitchFall * this->rate_);
    ext_[op].pitchCoef = std::exp(-6.9078f / samples);
}

// --- Staging -------------------------------------------------------------

template <int N>
void BasicMatrixSynth<N>::NextNote::set(Field f, int op, float v)
{
    // NaN keeps what was staged, as the live setters keep their value.
    if (op < 0 || op >= N || std::isnan(v)) return;
    value_[f][op] = v;
    dirty_[f] |= 1u << op;
}

template <int N>
void BasicMatrixSynth<N>::NextNote::setFrequency(float hz)
{
    if (std::isnan(hz)) return;
    freq_ = hz;
    freqDirty_ = true;
}

template <int N>
void BasicMatrixSynth<N>::NextNote::setModulation(int src, int dst, float amount)
{
    if (src < 0 || src >= N || dst < 0 || dst >= N || std::isnan(amount)) return;
    mod_[src][dst] = amount;
    modDirty_ |= uint64_t{1} << (src * N + dst);
}

template <int N> void BasicMatrixSynth<N>::NextNote::setOutput(int op, float v) { set(kOutput, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setRatio(int op, float v) { set(kRatio, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setDetune(int op, float v) { set(kDetune, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setLevel(int op, float v) { set(kLevel, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setAttack(int op, float v) { set(kAttack, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setDecay(int op, float v) { set(kDecay, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setSustain(int op, float v) { set(kSustain, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setRelease(int op, float v) { set(kRelease, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setVelocitySensitivity(int op, float v) { set(kVelSens, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setKind(int op, Kind k) { set(kKind, op, static_cast<float>(static_cast<int>(k))); }
template <int N> void BasicMatrixSynth<N>::NextNote::setShape(int op, float v) { set(kShape, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setNoiseWidth(int op, float v) { set(kNoiseWidth, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setFoldGain(int op, float v) { set(kFoldGain, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setFoldBias(int op, float v) { set(kFoldBias, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setFilterResonance(int op, float v) { set(kResonance, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setFilterMode(int op, FilterMode m) { set(kFilterMode, op, static_cast<float>(static_cast<int>(m))); }
template <int N> void BasicMatrixSynth<N>::NextNote::setLoop(int op, bool on) { set(kLoop, op, on ? 1.0f : 0.0f); }
template <int N> void BasicMatrixSynth<N>::NextNote::setPitchStart(int op, float v) { set(kPitchStart, op, v); }
template <int N> void BasicMatrixSynth<N>::NextNote::setPitchFall(int op, float v) { set(kPitchFall, op, v); }

template <int N>
void BasicMatrixSynth<N>::NextNote::clear()
{
    for (auto& d : dirty_) d = 0;
    modDirty_ = 0;
    freqDirty_ = false;
}

template <int N>
bool BasicMatrixSynth<N>::NextNote::empty() const
{
    if (freqDirty_ || modDirty_ != 0) return false;
    for (const auto d : dirty_)
        if (d != 0) return false;
    return true;
}

template <int N>
void BasicMatrixSynth<N>::applyStaged()
{
    NextNote& s = next_;
    if (s.empty()) return;
    // Through the live setters (same clamping); every glide they start is
    // snapped by the core's restart right after this, and the envelopes
    // start after it, so the note starts on exactly these values.
    if (s.freqDirty_) this->setFrequency(s.freq_);
    if (s.modDirty_ != 0)
        for (int src = 0; src < N; ++src)
            for (int dst = 0; dst < N; ++dst)
                if (s.modDirty_ & (uint64_t{1} << (src * N + dst)))
                    setModulation(src, dst, s.mod_[src][dst]);
    for (int f = 0; f < NextNote::kFieldCount; ++f)
    {
        const unsigned mask = s.dirty_[f];
        if (mask == 0) continue;
        for (int op = 0; op < N; ++op)
        {
            if (!(mask & (1u << op))) continue;
            const float v = s.value_[f][op];
            switch (static_cast<typename NextNote::Field>(f))
            {
                case NextNote::kOutput: this->setOutput(op, v); break;
                case NextNote::kRatio: this->setRatio(op, v); break;
                case NextNote::kDetune: this->setDetune(op, v); break;
                case NextNote::kLevel: this->setLevel(op, v); break;
                case NextNote::kAttack: this->setAttack(op, v); break;
                case NextNote::kDecay: this->setDecay(op, v); break;
                case NextNote::kSustain: this->setSustain(op, v); break;
                case NextNote::kRelease: this->setRelease(op, v); break;
                case NextNote::kVelSens: this->setVelocitySensitivity(op, v); break;
                case NextNote::kKind: applyKind(op, static_cast<Kind>(static_cast<int>(v))); break;
                case NextNote::kShape: setShape(op, v); break;
                case NextNote::kNoiseWidth: setNoiseWidth(op, v); break;
                case NextNote::kFoldGain: setFoldGain(op, v); break;
                case NextNote::kFoldBias: setFoldBias(op, v); break;
                case NextNote::kResonance: setFilterResonance(op, v); break;
                case NextNote::kFilterMode: setFilterMode(op, static_cast<FilterMode>(static_cast<int>(v))); break;
                case NextNote::kLoop: setLoop(op, v != 0.0f); break;
                case NextNote::kPitchStart: setPitchStart(op, v); break;
                case NextNote::kPitchFall: setPitchFall(op, v); break;
                case NextNote::kFieldCount: break;
            }
        }
    }
    s.clear();
}

// --- Setters -------------------------------------------------------------

template <int N>
void BasicMatrixSynth<N>::setModulation(int src, int dst, float amount)
{
    if (!this->valid(src) || !this->valid(dst) || std::isnan(amount)) return;
    const float a = std::clamp(amount, 0.0f, 1.0f);
    amount_[src][dst] = a;
    // Stored as radians so a Tone patch computes exactly what MatrixFM
    // computes with mod = a · kMaxModIndex.
    this->setModulationTarget(src, dst, a * this->kMaxModIndex);
}

template <int N>
float BasicMatrixSynth<N>::getModulation(int src, int dst) const
{
    return this->valid(src) && this->valid(dst) ? amount_[src][dst] : 0.0f;
}

template <int N>
void BasicMatrixSynth<N>::setKind(int op, Kind kind)
{
    if (!this->valid(op)) return;
    const Kind k = clampKind(kind);
    Ext& x = ext_[op];
    if (this->isActive())
    {
        // Never on a sounding note: deferred to the next note start.  The
        // latest live call decides, so setting the kind in effect again
        // cancels a deferred change.
        x.pendingKind = k == x.kind ? -1 : static_cast<int>(k);
        return;
    }
    x.pendingKind = -1;
    applyKind(op, k);
}

template <int N>
void BasicMatrixSynth<N>::applyKind(int op, Kind kind)
{
    kind = clampKind(kind);
    if (ext_[op].kind == kind) return;
    ext_[op].kind = kind;
    clearKindState(op); // the new kind starts from rest
}

template <int N>
typename BasicMatrixSynth<N>::Kind BasicMatrixSynth<N>::getKind(int op) const
{
    return this->valid(op) ? ext_[op].kind : Kind::Tone;
}

template <int N>
void BasicMatrixSynth<N>::setShape(int op, float shape)
{
    if (!this->valid(op) || std::isnan(shape)) return;
    this->setGlide(ext_[op].shape, std::clamp(shape, 0.0f, 1.0f));
}

template <int N>
void BasicMatrixSynth<N>::setNoiseWidth(int op, float width)
{
    if (!this->valid(op) || std::isnan(width)) return;
    ext_[op].noiseWidth = std::clamp(width, kMinNoiseWidth, kMaxNoiseWidth);
}

template <int N>
void BasicMatrixSynth<N>::setFoldGain(int op, float gain)
{
    if (!this->valid(op) || std::isnan(gain)) return;
    this->setGlide(ext_[op].foldGain, std::clamp(gain, kMinFoldGain, kMaxFoldGain));
}

template <int N>
void BasicMatrixSynth<N>::setFoldBias(int op, float bias)
{
    if (!this->valid(op) || std::isnan(bias)) return;
    this->setGlide(ext_[op].foldBias, std::clamp(bias, -1.0f, 1.0f));
}

template <int N>
void BasicMatrixSynth<N>::setFilterResonance(int op, float resonance)
{
    if (!this->valid(op) || std::isnan(resonance)) return;
    this->setGlide(ext_[op].resonance, std::clamp(resonance, 0.0f, 1.0f));
}

template <int N>
void BasicMatrixSynth<N>::setFilterMode(int op, FilterMode mode)
{
    if (!this->valid(op)) return;
    const int m = std::clamp(static_cast<int>(mode), 0, 2);
    ext_[op].filterMode = static_cast<FilterMode>(m);
    for (int i = 0; i < 3; ++i)
        this->setGlide(ext_[op].modeWeight[i], i == m ? 1.0f : 0.0f);
}

template <int N>
void BasicMatrixSynth<N>::setLoop(int op, bool on)
{
    if (!this->valid(op)) return;
    ext_[op].loop = on;
    this->ops_[op].env.setLoop(on);
}

template <int N>
void BasicMatrixSynth<N>::setPitchStart(int op, float ratio)
{
    if (!this->valid(op) || std::isnan(ratio)) return;
    ext_[op].pitchStart = std::clamp(ratio, kMinPitchStart, kMaxPitchStart);
}

template <int N>
void BasicMatrixSynth<N>::setPitchFall(int op, float seconds)
{
    if (!this->valid(op) || std::isnan(seconds)) return;
    ext_[op].pitchFall = std::clamp(seconds, 0.0f, kMaxPitchFall);
    updatePitchCoef(op);
}

template <int N> float BasicMatrixSynth<N>::getShape(int op) const { return this->valid(op) ? ext_[op].shape.target : 0.0f; }
template <int N> float BasicMatrixSynth<N>::getNoiseWidth(int op) const { return this->valid(op) ? ext_[op].noiseWidth : 0.0f; }
template <int N> float BasicMatrixSynth<N>::getFoldGain(int op) const { return this->valid(op) ? ext_[op].foldGain.target : 0.0f; }
template <int N> float BasicMatrixSynth<N>::getFoldBias(int op) const { return this->valid(op) ? ext_[op].foldBias.target : 0.0f; }
template <int N> float BasicMatrixSynth<N>::getFilterResonance(int op) const { return this->valid(op) ? ext_[op].resonance.target : 0.0f; }
template <int N> typename BasicMatrixSynth<N>::FilterMode BasicMatrixSynth<N>::getFilterMode(int op) const { return this->valid(op) ? ext_[op].filterMode : FilterMode::Low; }
template <int N> bool BasicMatrixSynth<N>::getLoop(int op) const { return this->valid(op) && ext_[op].loop; }
template <int N> float BasicMatrixSynth<N>::getPitchStart(int op) const { return this->valid(op) ? ext_[op].pitchStart : 1.0f; }
template <int N> float BasicMatrixSynth<N>::getPitchFall(int op) const { return this->valid(op) ? ext_[op].pitchFall : 0.0f; }

// --- Render --------------------------------------------------------------

template <int N>
float BasicMatrixSynth<N>::wave(Ext& x, double phase, float pm, float inc) const
{
    const float shape = x.shape.value;
    if (shape == 0.0f) return std::sin(kTwoPi * static_cast<float>(phase) + pm);

    // Instantaneous frequency in cycles per sample: the increment plus the
    // change of the phase input since the previous sample.
    const float dt = std::abs(inc + (pm - x.pmPrev) * kInvTwoPi);
    const float h = tableLimit_ / std::max(dt, 1e-9f);
    const float p = std::clamp(roughLog2(h), 1.0f, 11.0f);
    const int level = std::min(static_cast<int>(p), kLevels - 1);
    const float t = p - static_cast<float>(level);

    double ph = phase + static_cast<double>(pm * kInvTwoPi);
    ph -= std::floor(ph);
    const float phf = static_cast<float>(ph);

    auto table = [&](int s) {
        const float* hi = tables_ + (s * kLevels + level) * kStride;
        const float lo = lookup(hi - kStride, phf); // half the harmonics
        return lo + t * (lookup(hi, phf) - lo);
    };

    const float pos = shape * 3.0f;
    const int seg = std::clamp(static_cast<int>(pos), 0, 2);
    const float f = pos - static_cast<float>(seg);
    const float a = seg == 0 ? std::sin(kTwoPi * static_cast<float>(phase) + pm) : table(seg - 1);
    if (f == 0.0f) return a;
    const float b = table(seg);
    return a + f * (b - a);
}

template <int N>
void BasicMatrixSynth<N>::updateFilter(Ext& x, float cutoff)
{
    const float res = x.resonance.value;
    x.cachedCutoff = cutoff;
    x.cachedRes = res;
    const float q = 0.5f * std::pow(40.0f, res);
    x.g = std::tan(3.14159265358979323846f * cutoff);
    x.k = 1.0f / q;
    x.a1 = 1.0f / (1.0f + x.g * (x.g + x.k));
    x.a2 = x.g * x.a1;
    x.a3 = x.g * x.a2;
    // Peak of |1/(s² + ks + 1)| (low; high is its mirror): Q/√(1 − 1/(4Q²))
    // above Q = 1/√2, 1 (at DC / Nyquist) below.  The bilinear transform
    // maps the analog response onto the digital axis, peaks included.
    x.peakInv = q > 0.70710678f ? std::sqrt(1.0f - 1.0f / (4.0f * q * q)) / q : 1.0f;
}

template <int N>
IDEATH_MATRIX_INLINE void BasicMatrixSynth<N>::renderOperators(float* y)
{
    auto& ops = this->ops_;
    const auto& mod = this->mod_;
    constexpr float kInvMax = 1.0f / (4.0f * 3.14159265358979323846f); // edge radians → amount

    // Every operator a sine Tone with no pitch envelope moving: MatrixFM's
    // straight-line loop (no per-operator dispatch), same arithmetic.
    bool allSine = true;
    for (const Ext& x : ext_)
        allSine = allSine && x.kind == Kind::Tone && x.shape.value == 0.0f && x.pitchOct == 0.0f;
    if (allSine)
    {
        for (int dst = 0; dst < N; ++dst)
        {
            auto& op = ops[dst];
            float pm = mod[dst][dst].value * 0.5f * (op.y1 + op.y2);
            for (int src = 0; src < dst; ++src)
                pm += mod[src][dst].value * y[src];
            for (int src = dst + 1; src < N; ++src)
                pm += mod[src][dst].value * ops[src].y1;

            const float env = op.env.process();
            const float gain = env * this->level_[dst].value * op.velFactor;
            y[dst] = gain != 0.0f ? std::sin(kTwoPi * static_cast<float>(op.phase) + pm) * gain : 0.0f;
            ext_[dst].pmPrev = pm;
            op.phase += op.phaseInc;
            op.phase -= std::floor(op.phase);
        }
        return;
    }

    for (int dst = 0; dst < N; ++dst)
    {
        auto& op = ops[dst];
        Ext& x = ext_[dst];
        const double inc = x.pitchOct == 0.0f ? op.phaseInc : op.phaseInc * x.pitchMul;

        switch (x.kind)
        {
            case Kind::Tone:
            {
                // Exactly MatrixFM's phase input and sine (header: Edges).
                float pm = mod[dst][dst].value * 0.5f * (op.y1 + op.y2);
                for (int src = 0; src < dst; ++src)
                    pm += mod[src][dst].value * y[src];
                for (int src = dst + 1; src < N; ++src)
                    pm += mod[src][dst].value * ops[src].y1;

                const float env = op.env.process();
                const float gain = env * this->level_[dst].value * op.velFactor;
                // Shape 0 inline (the sine, MatrixFM's expression); other
                // shapes through the tables.
                if (gain == 0.0f)
                    y[dst] = 0.0f;
                else if (x.shape.value == 0.0f)
                    y[dst] = std::sin(kTwoPi * static_cast<float>(op.phase) + pm) * gain;
                else
                    y[dst] = wave(x, op.phase, pm, static_cast<float>(inc)) * gain;
                x.pmPrev = pm;
                op.phase += inc;
                op.phase -= std::floor(op.phase);
                break;
            }
            case Kind::Ring:
            {
                const float fb = mod[dst][dst].value * 0.5f * (op.y1 + op.y2);
                float factor = 1.0f;
                for (int src = 0; src < N; ++src)
                {
                    if (src == dst) continue;
                    const float d = mod[src][dst].value * kInvMax;
                    if (d == 0.0f) continue; // the factor would be exactly 1
                    // Clamped to ±1 so the factor stays within ±1 (Fold and
                    // Filter outputs can exceed 1; header: Output bound).
                    const float in = std::clamp(src < dst ? y[src] : ops[src].y1, -1.0f, 1.0f);
                    factor *= 1.0f - d + d * in;
                }
                const float env = op.env.process();
                const float gain = env * this->level_[dst].value * op.velFactor;
                y[dst] = gain != 0.0f ? wave(x, op.phase, fb, static_cast<float>(inc)) * factor * gain : 0.0f;
                x.pmPrev = fb;
                op.phase += inc;
                op.phase -= std::floor(op.phase);
                break;
            }
            case Kind::Fold:
            {
                const float fb = mod[dst][dst].value * 0.5f * (op.y1 + op.y2);
                float u = 0.0f;
                for (int src = 0; src < dst; ++src)
                    u += mod[src][dst].value * kInvMax * y[src];
                for (int src = dst + 1; src < N; ++src)
                    u += mod[src][dst].value * kInvMax * ops[src].y1;
                const float env = op.env.process();
                const float gain = env * this->level_[dst].value * op.velFactor;
                if (gain != 0.0f)
                {
                    u += wave(x, op.phase, fb, static_cast<float>(inc));
                    // First-order ADAA of sin(dd·u + b): the mean over the
                    // segment from the previous input is
                    // sin(dd·m + b)·sin(w)/w, m the midpoint, w = dd·Δu/2.
                    const float dd = kHalfPi * x.foldGain.value;
                    const float b = kHalfPi * x.foldBias.value;
                    const float w = 0.5f * dd * (u - x.foldPrev);
                    const float sinc = std::abs(w) < 1e-4f ? 1.0f - w * w * (1.0f / 6.0f) : std::sin(w) / w;
                    const float v = std::sin(dd * 0.5f * (u + x.foldPrev) + b) * sinc;
                    x.foldPrev = u;
                    // DC blocker (bias offset out; +1e-25 denormal guard).
                    const float z = v - x.dcIn + dcCoef_ * x.dcOut + 1e-25f;
                    x.dcIn = v;
                    x.dcOut = z;
                    y[dst] = z * gain;
                }
                else
                {
                    clearKindState(dst); // computes nothing; resumes from rest
                    y[dst] = 0.0f;
                }
                x.pmPrev = fb;
                op.phase += inc;
                op.phase -= std::floor(op.phase);
                break;
            }
            case Kind::Noise:
            {
                float dev = 0.0f;
                for (int src = 0; src < dst; ++src)
                    dev += mod[src][dst].value * kInvMax * y[src];
                for (int src = dst + 1; src < N; ++src)
                    dev += mod[src][dst].value * kInvMax * ops[src].y1;
                const float env = op.env.process();
                const float gain = env * this->level_[dst].value * op.velFactor;
                if (gain != 0.0f)
                {
                    // Constant-variance interpolation (header: Noise): the
                    // linear blend over √(2·((1 − t)² + t²)) = √(1 + s²),
                    // s = 1 − 2t, so E[r²] = ½ at every t.
                    const float t = x.noisePos;
                    const float s = 1.0f - 2.0f * t;
                    const float r = (x.noiseA + t * (x.noiseB - x.noiseA)) / std::sqrt(1.0f + s * s);
                    y[dst] = std::sin(kTwoPi * static_cast<float>(op.phase)) * r * gain;
                }
                else
                {
                    y[dst] = 0.0f;
                }
                // Draw rate width · f_c (the set centre, pitch envelope
                // included), at most once per sample.
                x.noisePos += std::min(1.0f, x.noiseWidth * static_cast<float>(inc));
                if (x.noisePos >= 1.0f)
                {
                    x.noisePos -= 1.0f;
                    x.noiseA = x.noiseB;
                    x.noiseB = randomSign(x.rng);
                }
                op.phase += inc * (1.0 + static_cast<double>(dev));
                op.phase -= std::floor(op.phase);
                break;
            }
            case Kind::Filter:
            {
                float in = 0.0f;
                for (int src = 0; src < dst; ++src)
                    in += mod[src][dst].value * kInvMax * y[src];
                for (int src = dst + 1; src < N; ++src)
                    in += mod[src][dst].value * kInvMax * ops[src].y1;
                // Header ("Output bound"): only a Filter output can feed a
                // Filter more than non-Filter sources can (2 each), so this
                // clamp engages only in Filter chains / loops and keeps them
                // finite.
                in = std::clamp(in, -kFilterInputLimit, kFilterInputLimit);
                const float env = op.env.process();
                const float gain = env * this->level_[dst].value * op.velFactor;
                // At rest with no input it stays exactly silent (the
                // denormal guard below would otherwise seed ±1e-25).
                if (gain != 0.0f && (in != 0.0f || x.ic1 != 0.0f || x.ic2 != 0.0f))
                {
                    const float cutoff = std::clamp(static_cast<float>(inc), 5.0f / this->rate_, 0.45f);
                    if (cutoff != x.cachedCutoff || x.resonance.value != x.cachedRes)
                        updateFilter(x, cutoff);
                    const float v3 = in - x.ic2;
                    const float v1 = x.a1 * x.ic1 + x.a2 * v3;
                    const float v2 = x.ic2 + x.a2 * x.ic1 + x.a3 * v3;
                    x.ic1 = 2.0f * v1 - x.ic1 + 1e-25f;
                    x.ic2 = 2.0f * v2 - x.ic2 + 1e-25f;
                    const float low = v2;
                    const float band = v1;
                    const float high = in - x.k * band - low;
                    const float out = (x.modeWeight[0].value * low + x.modeWeight[2].value * high) * x.peakInv
                                      + x.modeWeight[1].value * band * x.k;
                    y[dst] = out * gain;
                }
                else
                {
                    if (gain == 0.0f) clearKindState(dst);
                    y[dst] = 0.0f;
                }
                break;
            }
        }

        if (x.pitchOct != 0.0f)
        {
            x.pitchOct *= x.pitchCoef;
            if (std::abs(x.pitchOct) < 1e-6f)
            {
                x.pitchOct = 0.0f;
                x.pitchMul = 1.0;
            }
            else
            {
                x.pitchMul = std::exp2(static_cast<double>(x.pitchOct));
            }
        }
    }
}

template class detail::MatrixVoiceCore<4, BasicMatrixSynth<4>>;
template class detail::MatrixVoiceCore<6, BasicMatrixSynth<6>>;
template class BasicMatrixSynth<4>;
template class BasicMatrixSynth<6>;

} // namespace ideath
