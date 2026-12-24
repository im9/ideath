#include <ideath/SpringReverb.h>
#include <ideath/HallReverb.h>
#include "Lanes4.h"
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

namespace {

using detail::Float4;
using detail::Int4;
using detail::load4;
using detail::splat;
using detail::store4;

constexpr double kPi = 3.14159265358979323846;
constexpr float kAntiDenormal = 1e-25f;

// Allpass sections: 20 per spring in the loops, 16 rows × 4 lanes = 64 in the
// onset cascade.  An allpass of order N turns the phase by N·π, so the area
// under its delay curve is one cycle (1 s·Hz) per section, and that is all
// the dispersion there is to spend: 64 + 20 sections, ≈ 90 % of them below
// 4.5 kHz, make a first chirp ≈ 60 ms long.  The onset cascade costs a
// quarter per section (its four lanes are one chain), which is why most of
// the dispersion sits there.
constexpr int kLoopRows = 20;
constexpr int kOnsetRows = 16;
constexpr int kRowsPerPass = 4;
static_assert(kLoopRows % kRowsPerPass == 0 && kOnsetRows % kRowsPerPass == 0);

// Loop times.  Two-spring tanks are specified with delays of 33–41 ms
// (Accutronics Type 4); read as one transit, that is a round trip of
// 66–82 ms.  The four are spread 14 / 13 / 10 % apart so that no
// small-integer ratio aligns their modes (0.0560 / 0.0602 / 0.0710 / 0.0763
// instead raised the note-to-note level spread of held sines from 2.7 to
// 4.6 dB).
constexpr double kLoopSec[SpringReverb::kSprings] = { 0.0550, 0.0628, 0.0712, 0.0784 };

// Transition frequencies: 8 % apart around 4 kHz, so the loops' longest
// delays do not pile up at one pitch.  Real springs rarely have theirs above
// 5 kHz (Parker, EURASIP JASP 2011).
constexpr double kTransitionHz[SpringReverb::kSprings] = { 4500.0, 4150.0, 3830.0, 3530.0 };
constexpr double kOnsetTransitionHz = 4000.0;

// Chirp shape (see chirpShape): how far the delay peak at the transition
// frequency is rounded off, and how fast the delay falls above it relative
// to the transition frequency.  A sharper peak (0.15) spends the sections on
// a few very long partials near 4 kHz and leaves 1–3 kHz, where the sweep is
// heard, almost straight.
constexpr double kPeakEps = 0.35;
constexpr double kUpperWidth = 0.05;

// Coupling: a rotation by 10° per pass, C = −(cos·I + sin·S), S = (i + j + k)/√3
// in quaternion form (S² = −I), hence orthogonal.  Weak, because the echoes
// of each spring stay in line and their chirps visible; at 30° the chirps
// are lost in a dense tail after two passes.
constexpr float kCouplingCos = 0.98480775f;
constexpr float kCouplingSin = 0.17364818f;
constexpr float kInvSqrtN = 0.5f; // 1 / √4
constexpr float kOutVec[SpringReverb::kSprings] = { 0.5f, -0.5f, 0.5f, -0.5f };

// Left / right decorrelators: two Schroeder allpasses per side, lanes
// L1 R1 L2 R2, equal total length per side.  An allpass keeps the energy
// at every frequency, so both sides carry the same; the slow motion of the
// delays leaves that true on average but not the peak (see kMaxOutput).
// ReverbTank's four longer stages (18.75 ms per side) blur the chirps; these
// were searched for the least time-averaged L/R correlation of steady tones
// C2–C6 (≤ 0.18) at a spread of ≈ 4 ms.  kDecorrMinSec keeps the shortest
// moment of a stage at 2.4 samples at 8 kHz (the interpolator needs 1.5).
constexpr double kDecorrSec[SpringReverb::kSprings] = { 2.73e-3, 3.78e-3, 3.59e-3, 2.55e-3 };
constexpr double kDecorrModSec = 3.0e-3;
constexpr double kDecorrMinSec = 0.3e-3;
constexpr float kDecorrG[SpringReverb::kSprings] = { 0.5f, -0.5f, 0.5f, -0.5f };

constexpr float kInputHpHz = 20.0f;
constexpr float kLfo2Ratio = 1.3717f;   // as ReverbTank: the LFOs never realign
constexpr float kNoDampCorner = 0.49f;  // as ReverbTank: corner / sr without damping

int nextPow2(int n)
{
    int p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

// Rotate a unit phasor by one step and renormalise it (one Newton step).
void rotate(float& re, float& im, float stepRe, float stepIm)
{
    const float r = re * stepRe - im * stepIm;
    const float i = re * stepIm + im * stepRe;
    const float g = 1.5f - 0.5f * (r * r + i * i);
    re = r * g;
    im = i * g;
}

// Delay against frequency x = f / transition, unscaled: ∝ 1/√(1 − x²) below
// (the group delay of a cut-off mode), rounded at the peak, falling as the
// inverse square of the distance above.  0 at DC.
double chirpShape(double x)
{
    const double floor = 1.0 / std::sqrt(1.0 + kPeakEps * kPeakEps);
    if (x < 1.0)
        return 1.0 / std::sqrt(1.0 - x * x + kPeakEps * kPeakEps) - floor;
    const double q = kUpperWidth / (kUpperWidth + x - 1.0);
    return (1.0 / kPeakEps - floor) * q * q;
}

// Allpass sections whose group delay follows chirpShape (Abel & Smith 2006):
// cut the area under the curve into pieces of one cycle, give each piece a
// pole pair at its centre, with the radius that makes the section's delay at
// the edges of its piece β = 0.85 of its peak.  Writes a1 = −2r·cos θ and
// a2 = r² of section m at [m · spacing].
void designChirp(double transitionHz, double rate, int sections, float* a1, float* a2, int spacing)
{
    constexpr int kGrid = 8192;
    const double nyquist = 0.5 * rate;
    const double fc = std::min(transitionHz, 0.7 * nyquist);
    const double df = nyquist / kGrid;
    std::vector<double> area(static_cast<size_t>(kGrid) + 1, 0.0);
    for (int i = 0; i < kGrid; ++i)
        area[static_cast<size_t>(i) + 1] =
            area[static_cast<size_t>(i)] + chirpShape((i + 0.5) * df / fc);
    const double perSection = area.back() / sections;
    int i = 0;
    double lo = 0.0;
    for (int m = 0; m < sections; ++m)
    {
        double hi = nyquist;
        if (m + 1 < sections)
        {
            const double target = perSection * (m + 1);
            while (i + 1 < kGrid && area[static_cast<size_t>(i) + 1] < target)
                ++i;
            const double a = area[static_cast<size_t>(i)], b = area[static_cast<size_t>(i) + 1];
            hi = df * (i + (target - a) / (b - a));
        }
        constexpr double kBeta = 0.85;
        const double theta = kPi * (lo + hi) / rate;
        const double half = kPi * (hi - lo) / rate;
        const double eta = (1.0 - kBeta * std::cos(half)) / (1.0 - kBeta);
        const double r = eta - std::sqrt(eta * eta - 1.0);
        a1[m * spacing] = static_cast<float>(-2.0 * r * std::cos(theta));
        a2[m * spacing] = static_cast<float>(r * r);
        lo = hi;
    }
}

// Group delay (steps) of one section at ω: the sum over its two poles.
double sectionDelay(double a1, double a2, double omega)
{
    const double r = std::sqrt(a2);
    const double theta = std::acos(std::clamp(-a1 / (2.0 * r), -1.0, 1.0));
    auto pole = [&](double t) {
        return (1.0 - a2) / (1.0 - 2.0 * r * std::cos(omega - t) + a2);
    };
    return pole(theta) + pole(-theta);
}

} // namespace

// --- Cascade ---

void SpringReverb::Cascade::prepare(int rowCount, int stretchFactor)
{
    rows = rowCount;
    stretch = stretchFactor;
    const size_t n = static_cast<size_t>(rows * kSprings);
    a1.assign(n, 0.0f);
    a2.assign(n, 0.0f);
    b1.assign(n, 0.0f);
    history.assign(static_cast<size_t>(frames() * width()), 0.0f);
}

void SpringReverb::Cascade::reset()
{
    std::fill(history.begin(), history.end(), 0.0f);
    frame = 0;
}

void SpringReverb::Cascade::setLoss(float rho)
{
    const float p = stretch == 1 ? rho : std::pow(rho, static_cast<float>(stretch));
    b2 = p * p;
    const int n = rows * kSprings;
    for (int j = 0; j < n; ++j)
        b1[static_cast<size_t>(j)] = p * a1[static_cast<size_t>(j)];
}

// Advance one sample.  DC gain is 1 per section, so the anti-denormal offset
// added at the input reaches every state.  The history is written once per row
// (direct form I; the transposed form writes three values and measured
// 0.83 against 0.63 ns per row), and four rows share one pointer update.
template <typename Cascade>
static inline Float4 runCascade(Cascade& c, Float4 input)
{
    constexpr int kLanes = SpringReverb::kSprings;
    const int frames = c.frames(), width = c.width();
    float* const h = c.history.data();
    auto ago = [&](int n) {
        const int f = c.frame - n * c.stretch;
        return h + (f < 0 ? f + frames : f) * width;
    };
    float* y0 = h + c.frame * width;
    const float* y1 = ago(1);
    const float* y2 = ago(2);
    const float* y3 = ago(3);
    const float* a2 = c.a2.data();
    const float* b1 = c.b1.data();
    const Float4 b2 = splat(c.b2);

    store4(y0, input + splat(kAntiDenormal));
    Float4 x = load4(y1), x1 = load4(y2), x2 = load4(y3);
    Float4 y = x;
    // One row; o is its offset from the pointers.
    auto row = [&](int o) {
        const Float4 p1 = load4(y1 + o + kLanes);
        const Float4 p2 = load4(y2 + o + kLanes);
        y = load4(a2 + o) * (x - b2 * p2) + load4(b1 + o) * (x1 - p1) + b2 * x2;
        store4(y0 + o + kLanes, y);
        x = p1;
        x1 = p2;
        x2 = load4(y3 + o + kLanes);
    };
    for (int r = 0; r < c.rows; r += kRowsPerPass)
    {
        row(0);
        row(kLanes);
        row(2 * kLanes);
        row(3 * kLanes);
        constexpr int kStep = kRowsPerPass * kLanes;
        y0 += kStep;
        y1 += kStep;
        y2 += kStep;
        y3 += kStep;
        a2 += kStep;
        b1 += kStep;
    }
    if (++c.frame >= frames)
        c.frame = 0;
    return y;
}

// --- Delays ---

void SpringReverb::Delays::prepare(int minFrames)
{
    const int frames = nextPow2(minFrames);
    buffer.assign(static_cast<size_t>(frames) * kSprings, 0.0f);
    mask = frames - 1;
}

void SpringReverb::Delays::reset()
{
    std::fill(buffer.begin(), buffer.end(), 0.0f);
    write = 0;
    step = {};
    apState = {};
}

void SpringReverb::Delays::rampTo(int lane, float target)
{
    const size_t i = static_cast<size_t>(lane);
    step[i] = (target - delay[i]) * (1.0f / static_cast<float>(kControlSamples));
}

// First-order allpass (Thiran) interpolated read, as ReverbTank: unit
// magnitude, so a moving delay loses no high end.
template <typename Delays>
static inline Float4 readDelays(Delays& d)
{
    const Float4 half = splat(0.5f), one = splat(1.0f);
    const Float4 delay = load4(d.delay.data()) + load4(d.step.data());
    store4(d.delay.data(), delay);
    const Int4 whole = detail::truncate(delay - half);
    const Float4 frac = delay - detail::toFloat(whole);
    const Int4 n = whole + detail::loadInt4(d.base.data());
    const Float4 eta = (one - frac) / (one + frac);
    const float* const b = d.buffer.data();
    const int w = d.write, m = d.mask;
    const float* const p0 = b + ((w - n[0]) & m) * 4;
    const float* const p1 = b + ((w - n[1]) & m) * 4 + 1;
    const float* const p2 = b + ((w - n[2]) & m) * 4 + 2;
    const float* const p3 = b + ((w - n[3]) & m) * 4 + 3;
    const float* const q0 = b + ((w - n[0] - 1) & m) * 4;
    const float* const q1 = b + ((w - n[1] - 1) & m) * 4 + 1;
    const float* const q2 = b + ((w - n[2] - 1) & m) * 4 + 2;
    const float* const q3 = b + ((w - n[3] - 1) & m) * 4 + 3;
    const Float4 newer{ *p0, *p1, *p2, *p3 };
    const Float4 older{ *q0, *q1, *q2, *q3 };
    const Float4 y = eta * (newer - load4(d.apState.data())) + older;
    store4(d.apState.data(), y);
    return y;
}

template <typename Delays>
static inline void pushDelays(Delays& d, Float4 x)
{
    store4(d.buffer.data() + d.write * 4, x);
    d.write = (d.write + 1) & d.mask;
}

// --- SpringReverb ---

float SpringReverb::sizeToT60(float size)
{
    return HallReverb::sizeToT60(size);
}

SpringReverb::SpringReverb()
{
    prepare(44100.0f);
}

void SpringReverb::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    const double sr = static_cast<double>(sampleRate_);

    preDelay_.assign(static_cast<size_t>(
                         nextPow2(static_cast<int>(std::ceil(kMaxPreDelay * sampleRate_)) + 1)),
                     0.0f);
    preDelayMask_ = static_cast<int>(preDelay_.size()) - 1;
    preDelaySamples_ = static_cast<int>(preDelaySec_ * sampleRate_);

    // Allpass steps of 1/48 kHz or as near as whole samples allow (why: see
    // Cascade).
    const int stretch = std::max(1, static_cast<int>(std::lround(sr / 48000.0)));
    const double rate = sr / stretch;

    onset_.prepare(kOnsetRows, stretch);
    std::vector<float> a1(static_cast<size_t>(kOnsetRows * kSprings)), a2(a1.size());
    designChirp(kOnsetTransitionHz, rate, kOnsetRows * kSprings, a1.data(), a2.data(), 1);
    for (int m = 0; m < kOnsetRows * kSprings; ++m)
    {
        const size_t at = static_cast<size_t>((m % kOnsetRows) * kSprings + m / kOnsetRows);
        onset_.a1[at] = a1[static_cast<size_t>(m)];
        onset_.a2[at] = a2[static_cast<size_t>(m)];
    }
    onset_.setLoss(1.0f); // before the loops: passed once, no decay to share

    loop_.prepare(kLoopRows, stretch);
    for (int i = 0; i < kSprings; ++i)
        designChirp(kTransitionHz[i], rate, kLoopRows, loop_.a1.data() + i, loop_.a2.data() + i,
                    kSprings);
    auto chirpSec = [&](int spring, double hz) {
        double d = 0.0;
        for (int m = 0; m < kLoopRows; ++m)
        {
            const size_t at = static_cast<size_t>(m * kSprings + spring);
            d += sectionDelay(loop_.a1[at], loop_.a2[at], 2.0 * kPi * hz / rate);
        }
        return d / rate;
    };

    double longest = 0.0;
    for (int i = 0; i < kSprings; ++i)
    {
        const size_t l = static_cast<size_t>(i);
        const double inCascade = chirpSec(i, 0.0) * sr + kLoopRows * stretch;
        const double length = std::round(kLoopSec[i] * sr - inCascade);
        lineLength_[l] = static_cast<float>(length);
        tap_[l] = std::max(1, static_cast<int>(std::lround(0.5 * kLoopSec[i] * sr - inCascade)));
        loopSec_[l] = static_cast<float>((length + inCascade) / sr);
        dampSec_[l] = static_cast<float>(loopSec_[l] - chirpSec(i, 0.0)
                                         + chirpSec(i, std::min(static_cast<double>(ReverbTank::kDampRefHz),
                                                                0.45 * sr)));
        longest = std::max(longest, length);
    }
    const int reach = static_cast<int>(std::ceil(kMaxModSec * sr)) + 1; // keeps delay ≥ 1
    lines_.prepare(static_cast<int>(longest) + reach + 4);
    lineCentre_ = static_cast<float>(reach);
    for (size_t l = 0; l < kSprings; ++l)
        lines_.base[l] = static_cast<int>(lineLength_[l]) - reach;

    // Input gain b.  A stationary input of power P leaves
    // b²·P / Σ(1 − g_i²) in each spring (injected = lost, coupling lossless),
    // with g_i(f)² = 10^(−6·pass time(f) / T60).  Its pink mean (third-octave
    // grid) is set to 1 at T60 = kUnityT60 — HallReverb's reference, so
    // both reverbs have the same gain at every size.
    double mean = 0.0;
    int count = 0;
    for (double hz = 25.0; hz <= std::min(16000.0, 0.45 * sr); hz *= 1.2599210498948732)
    {
        double loss = 0.0;
        for (int i = 0; i < kSprings; ++i)
        {
            const double sec = loopSec_[static_cast<size_t>(i)] - chirpSec(i, 0.0) + chirpSec(i, hz);
            loss += 1.0 - std::pow(10.0, -6.0 * sec / ReverbTank::kUnityT60);
        }
        mean += 1.0 / loss;
        ++count;
    }
    inputGain_ = static_cast<float>(std::sqrt(count / mean));

    double longestDecorr = 0.0;
    for (int i = 0; i < kSprings; ++i)
    {
        const size_t l = static_cast<size_t>(i);
        const double excursion = std::min(kDecorrModSec, kDecorrSec[i] - kDecorrMinSec);
        decorrLength_[l] = static_cast<float>(kDecorrSec[i] * sr);
        decorrExcursion_[l] = static_cast<float>(excursion * sr);
        longestDecorr = std::max(longestDecorr, (kDecorrSec[i] + excursion) * sr);
        const double hz = kDecorrModRateMinHz
                          * std::pow(static_cast<double>(kDecorrModRateMaxHz)
                                         / static_cast<double>(kDecorrModRateMinHz),
                                     i / 3.0);
        const double w = 2.0 * kPi * hz * kControlSamples / sr;
        decorrStep_[l] = { static_cast<float>(std::cos(w)), static_cast<float>(std::sin(w)) };
    }
    decorr_.prepare(static_cast<int>(std::ceil(longestDecorr)) + 4);

    inputHp_.prepare(kInputHpHz, sampleRate_);
    inputHp2_.prepare(kInputHpHz, sampleRate_);
    freezeStep_ = 1.0f / std::max(1.0f, std::round(ReverbTank::kFreezeRampSec * sampleRate_));

    setModRate(modRate_);
    updateGains();
    reset();
}

void SpringReverb::reset()
{
    std::fill(preDelay_.begin(), preDelay_.end(), 0.0f);
    preDelayWrite_ = 0;
    inputHp_.reset();
    inputHp2_.reset();
    onset_.reset();
    loop_.reset();
    lines_.reset();
    lpS1_ = {};
    lpS2_ = {};
    lfo1_ = { 1.0f, 0.0f };
    lfo2_ = { 0.0f, 1.0f };
    const float depth = modDepth_ * kMaxModSec * sampleRate_;
    const Lanes mod = { lfo1_.im, lfo2_.im, lfo1_.re, lfo2_.re };
    decorr_.reset();
    decorrOut_ = {};
    for (size_t i = 0; i < kSprings; ++i)
    {
        lines_.delay[i] = lineCentre_ + mod[i] * depth;
        const double ph = 2.0 * kPi * static_cast<double>(i) / kSprings;
        decorrLfo_[i] = { static_cast<float>(std::cos(ph)), static_cast<float>(std::sin(ph)) };
        decorr_.delay[i] = decorrLength_[i] + decorrExcursion_[i] * decorrLfo_[i].im;
    }
    controlCountdown_ = 0;
    const float target = freeze_ ? 1.0f : 0.0f;
    if (freezeAmount_ != target)
    {
        freezeAmount_ = target;
        loop_.setLoss(freeze_ ? 1.0f : rho_);
    }
}

void SpringReverb::setSize(float size)
{
    if (std::isnan(size)) return;
    const float s = std::clamp(size, 0.0f, 1.0f);
    if (s == size_)
        return;
    size_ = s;
    updateGains();
}

void SpringReverb::setDamp(float damp)
{
    if (std::isnan(damp)) return;
    const float d = std::clamp(damp, 0.0f, 1.0f);
    if (d == damp_)
        return;
    damp_ = d;
    updateGains();
}

void SpringReverb::setPreDelay(float seconds)
{
    if (std::isnan(seconds)) return;
    preDelaySec_ = std::clamp(seconds, 0.0f, kMaxPreDelay);
    preDelaySamples_ = static_cast<int>(preDelaySec_ * sampleRate_);
}

void SpringReverb::setModDepth(float depth)
{
    if (std::isnan(depth)) return;
    modDepth_ = std::clamp(depth, 0.0f, 1.0f);
}

void SpringReverb::setModRate(float rateHz)
{
    if (std::isnan(rateHz)) return;
    modRate_ = std::clamp(rateHz, 0.05f, 5.0f);
    const float w1 = 6.2831853f * modRate_ * kControlSamples / sampleRate_;
    const float w2 = w1 * kLfo2Ratio;
    lfoStep1_ = { std::cos(w1), std::sin(w1) };
    lfoStep2_ = { std::cos(w2), std::sin(w2) };
}

void SpringReverb::setMix(float mix)
{
    if (std::isnan(mix)) return;
    mix_ = std::clamp(mix, 0.0f, 1.0f);
}

void SpringReverb::setFreeze(bool freeze)
{
    freeze_ = freeze; // process() ramps freezeAmount_ toward it
}

void SpringReverb::updateGains()
{
    // ρ = 10^(−3 / (sr·T60)) per sample of delay.  In the allpasses, scaling
    // each unit delay by ρ gives |A(e^{jω}/ρ)| ≈ ρ^(group delay at ω) and
    // never more than 1 (an allpass is contractive outside the unit circle),
    // so every frequency loses 60 dB per T60 however long its pass takes.
    const float t60 = sizeToT60(size_);
    const float perSample = -6.9077553f / (sampleRate_ * t60);
    rho_ = std::exp(perSample);
    loop_.setLoss((1.0f - freezeAmount_) * rho_ + freezeAmount_);

    // Damping corner: ReverbTank::updateGains(), with each spring's pass time
    // at the reference frequency.
    const float refHz = std::min(ReverbTank::kDampRefHz, 0.45f * sampleRate_);
    const float omegaRef = std::tan(3.14159265f * refHz / sampleRate_);
    const float omegaMax = std::tan(3.14159265f * kNoDampCorner);
    for (size_t i = 0; i < kSprings; ++i)
    {
        gain_[i] = std::exp(perSample * (lineLength_[i] + static_cast<float>(kLoopRows * loop_.stretch)));
        const float d = std::expm1(2.30258509f * dampSec_[i] * ReverbTank::kMaxDampDbPerSec
                                   * damp_ / 10.0f);
        const float k = d > 0.0f ? std::min(omegaRef / std::sqrt(std::sqrt(d)), omegaMax)
                                 : omegaMax;
        lpA1_[i] = 1.0f / (1.0f + k * (k + 1.41421356f));
        lpA2_[i] = k * lpA1_[i];
        lpA3_[i] = k * lpA2_[i];
    }
}

void SpringReverb::updateModulation()
{
    rotate(lfo1_.re, lfo1_.im, lfoStep1_.re, lfoStep1_.im);
    rotate(lfo2_.re, lfo2_.im, lfoStep2_.re, lfoStep2_.im);
    const float depth = modDepth_ * kMaxModSec * sampleRate_;
    const Lanes mod = { lfo1_.im, lfo2_.im, lfo1_.re, lfo2_.re };
    for (int i = 0; i < kSprings; ++i)
    {
        const size_t l = static_cast<size_t>(i);
        lines_.rampTo(i, lineCentre_ + mod[l] * depth);
        Phasor& p = decorrLfo_[l];
        rotate(p.re, p.im, decorrStep_[l].re, decorrStep_[l].im);
        decorr_.rampTo(i, decorrLength_[l] + decorrExcursion_[l] * p.im);
    }
}

std::pair<float, float> SpringReverb::process(float input)
{
    // The dry path passes the sample itself; the pre-delay stores a
    // non-finite one as 0.
    const float in = detail::finiteOrZero(input);
    preDelay_[static_cast<size_t>(preDelayWrite_)] = in;
    const float delayed =
        preDelay_[static_cast<size_t>((preDelayWrite_ - preDelaySamples_) & preDelayMask_)];
    preDelayWrite_ = (preDelayWrite_ + 1) & preDelayMask_;

    if (freeze_ ? freezeAmount_ < 1.0f : freezeAmount_ > 0.0f)
    {
        freezeAmount_ = std::clamp(freezeAmount_ + (freeze_ ? freezeStep_ : -freezeStep_),
                                   0.0f, 1.0f);
        loop_.setLoss((1.0f - freezeAmount_) * rho_ + freezeAmount_);
    }
    const float frz = freezeAmount_;
    const float keep = 1.0f - frz;

    if (--controlCountdown_ < 0)
    {
        controlCountdown_ = kControlSamples - 1;
        updateModulation();
    }

    // --- Onset chirp: four lanes in series ---
    const float* const onsetOut = onset_.output();
    // Each lane takes the end of the one before, a sample later.
    const Float4 onsetIn{ inputHp2_.process(inputHp_.process(delayed)), onsetOut[0],
                          onsetOut[1], onsetOut[2] };
    const float u = runCascade(onset_, onsetIn)[3] * inputGain_ * kInvSqrtN * keep;

    // --- Line ends: absorption ---
    const Float4 two = splat(2.0f), tiny = splat(kAntiDenormal);
    const Float4 end = readDelays(lines_);
    const Float4 s1 = load4(lpS1_.data()), s2 = load4(lpS2_.data());
    const Float4 a2 = load4(lpA2_.data());
    const Float4 v3 = end - s2;
    const Float4 v1 = load4(lpA1_.data()) * s1 + a2 * v3;
    const Float4 lp = s2 + a2 * s1 + load4(lpA3_.data()) * v3;
    store4(lpS1_.data(), two * v1 - s1 + tiny);
    store4(lpS2_.data(), two * lp - s2 + tiny);
    Float4 v = load4(gain_.data()) * lp;
    if (frz != 0.0f)
        v = (splat(keep) * load4(gain_.data()) + splat(frz)) * (splat(keep) * lp + splat(frz) * end);

    // --- Coupling, then each spring's dispersion ---
    constexpr float q = -kCouplingSin * 0.57735027f; // ÷ √3
    const float v0 = v[0], v1s = v[1], v2 = v[2], v3s = v[3];
    const Float4 mixed{ -v1s - v2 - v3s, v0 - v2 + v3s, v0 + v1s - v3s, v0 - v1s + v2 };
    const Float4 dispersed =
        runCascade(loop_, splat(-kCouplingCos) * v + splat(q) * mixed + splat(u));

    // --- Pickup: halfway round every loop ---
    float tap = 0.0f;
    const float* const b = lines_.buffer.data();
    for (int i = 0; i < kSprings; ++i)
        tap += kOutVec[i]
               * b[((lines_.write - tap_[static_cast<size_t>(i)]) & lines_.mask) * kSprings + i];
    pushDelays(lines_, dispersed);

    // --- Left / right ---
    const Float4 g = load4(kDecorrG);
    const Float4 held = readDelays(decorr_);
    const Float4 w = Float4{ tap, tap, decorrOut_[0], decorrOut_[1] } + g * held + tiny;
    const Float4 out = held - g * w;
    pushDelays(decorr_, w);
    store4(decorrOut_.data(), out);

    const float left = out[2];
    const float right = out[3];
    const float dry = input * (1.0f - mix_);
    return { dry + left * mix_, dry + right * mix_ };
}

} // namespace ideath
