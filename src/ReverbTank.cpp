#include <ideath/ReverbTank.h>
#include "NonFinite.h"
#include <algorithm>
#include <cmath>

namespace ideath {

static constexpr float kTwoPi = 6.283185307f;
static constexpr float kAntiDenormal = 1e-25f;

// Line lengths at 48 kHz (samples): mutually prime, 41.6–85.3 ms, sum
// 24 676 (0.514 s).  Total delay ≥ ~0.15 × T60 keeps the modal density
// high enough for a smooth tail at mid decays (Jot); line modulation
// smears the modes for the long ones.
static constexpr float kLineLengths48k[ReverbTank::kLines] = {
    1999.0f, 2333.0f, 2687.0f, 2903.0f, 3209.0f, 3571.0f, 3881.0f, 4093.0f
};

// Input diffuser: Dattorro's input-diffusion lengths (142, 107, 379, 277
// at 29.761 kHz) rescaled to 48 kHz, with his coefficients.
static constexpr int kDiffuserLengths48k[4] = { 229, 173, 611, 447 };
static constexpr float kDiffuserG[4] = { 0.75f, 0.75f, 0.625f, 0.625f };

// Unit-norm sign vectors (÷ √8 applied at use).  The input vector is not a
// Hadamard row and not the all-ones eigenvector of the Householder matrix,
// so every line receives the input and the mix spreads it at once.
static constexpr float kInVec[ReverbTank::kLines] = { 1, -1, 1, 1, -1, 1, -1, -1 };
static constexpr float kInvSqrtN = 0.35355339f; // 1 / √8

// Output tap: one unit-norm sign combination of all eight lines (a
// Hadamard row, ÷ √8), then two different allpass decorrelator chains for
// L and R.  |allpass| = 1, so L and R carry the same energy at every
// frequency — a held note cannot lean to one side.  (Two fixed taps, one
// per channel, give every mode a random L/R projection: a sustained low
// tone can lean up to 15 dB, and slowly rotating taps still leave ±10 dB.)  The chains' different dispersion decorrelates the diffuse
// tail: impulse-response correlation ≤ 0.12 in each of the < 200 Hz,
// 200 Hz–2 kHz and > 2 kHz bands.  Equal total length (900 samples at
// 48 kHz = 18.75 ms) gives both channels the same mean group delay, so
// neither side leads (no precedence-effect pull on transients).
//
// For a sustained partial, though, fixed chains leave L and R the same
// sine Δφ(f) apart: ρ = cos Δφ(f), measured −0.94 at 440 Hz and +0.99 at
// 523 Hz.  So every stage's delay moves slowly (kDecorrModSec, eight
// rates), and Δφ keeps rotating.  The nominal lengths stay as above, so
// the modulation is centred on the same mean group delay.
static constexpr float kOutVec[ReverbTank::kLines] = { 1, 1, 1, 1, -1, -1, -1, -1 };
static constexpr int kDecorrLeft48k[4] = { 113, 167, 241, 379 };
static constexpr int kDecorrRight48k[4] = { 127, 181, 263, 329 };
static constexpr float kDecorrG = 0.65f; // + on the left chain, − on the right

// Input high-pass.  DC is a 7-fold degenerate tank mode (the Householder
// matrix has seven +1 eigenvalues and every delay has zero phase at DC),
// so infrasonic input piles up there at 1/(1 − g) — inaudible energy that
// eats headroom (measured 1.2 dB of a pink-noise tail below 20 Hz).
static constexpr float kInputHpHz = 20.0f;

// Second LFO runs at this ratio of the first so the eight line
// modulations never realign.
static constexpr float kLfo2Ratio = 1.3717f;

// Decorrelator modulation: stage s of the eight (left 0–3, right 0–3
// interleaved: L0 R0 L1 R1 …) runs at kDecorrModRateMinHz · r^s, r =
// (max / min)^(1/7) = 1.152.  No two rates are in an exact small-integer
// ratio; the nearest, r⁵ = 2.02 against 2:1, slips a whole cycle every
// 1 / (0.057 Hz · 0.024) ≈ 730 s, so the stages do not lock into a repeating
// pattern.  Start phases s/8 of a turn: the stages start spread over their
// excursions, not all at the nominal lengths.
static double decorrRate(int stage)
{
    const double ratio = static_cast<double>(ReverbTank::kDecorrModRateMaxHz)
                         / static_cast<double>(ReverbTank::kDecorrModRateMinHz);
    return ReverbTank::kDecorrModRateMinHz * std::pow(ratio, stage / 7.0);
}

static int nextPow2(int n)
{
    int p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

// Damping low-pass: 2nd-order Butterworth, bilinear.  Its magnitude is
// |H|² = 1 / (1 + (Ω/Ω_c)⁴), Ω = tan(πf/sr): DC gain exactly 1 and a
// fourth-power roll-off, so the low end keeps the Jot decay.  (A one-pole
// low-pass reaching the same 4 kHz attenuation — up to 5 dB per pass —
// needs its corner near 2.7 kHz and shortens the 250 Hz decay by ≈ 20 %
// at T60 = 30 s; normalising it at 250 Hz instead would stretch the
// sub-250 Hz decay to ≈ 35 s.  The Butterworth's droop at 250 Hz is
// ≈ 0.0002 dB.)
//
// It runs as a Cytomic TPT state-variable filter (damping k = √2), which
// has exactly this response.  Its states are the two integrators' memory,
// not a mix of past signals weighted by the coefficients (as in a direct
// form), so damp / size changes — which move the corner instantly, also
// while hosts sweep them per sample — leave the output continuous.  The
// direct form stepped by up to (b0_new − b0_old)·x — up to 3.3× the
// tail's own steepest motion when damp left or reached 0.
//
// No damping is not a bypass but the corner at kNoDampCorner·sr: there
// |H|² = 1 / (1 + (Ω/31.8)⁴), so even 16 kHz at 48 kHz (Ω = 1.73) loses
// 4·10⁻⁵ dB per pass, and 20 kHz at 44.1 kHz (Ω = 6.8) 0.01 dB.  Leaving
// the filter in keeps the state continuous through damp 0.
static constexpr float kNoDampCorner = 0.49f;

static float butterMag2(float omegaC, float hz, float sampleRate)
{
    const float r = std::tan(3.14159265f * hz / sampleRate) / omegaC;
    return 1.0f / (1.0f + r * r * r * r);
}

void ReverbTank::DcBlocker::prepare(float cutoffHz, float sampleRate)
{
    a = std::exp(-kTwoPi * cutoffHz / sampleRate);
    reset();
}

float ReverbTank::DcBlocker::process(float x)
{
    const float y = a * (y1 + x - x1) + kAntiDenormal;
    x1 = x;
    y1 = y;
    return y;
}

ReverbTank::ReverbTank()
{
    prepare(44100.0f);
}

void ReverbTank::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    sampleRate = sampleRate_;
    const float scale = sampleRate / 48000.0f;
    const int modHeadroom = static_cast<int>(std::ceil(kMaxModSec * sampleRate)) + 4;

    for (int i = 0; i < kLines; ++i)
    {
        Line& line = lines_[i];
        line.length = std::round(kLineLengths48k[i] * scale);
        const int size = nextPow2(static_cast<int>(line.length) + modHeadroom);
        line.buffer.assign(static_cast<size_t>(size), 0.0f);
        line.mask = size - 1;
    }
    auto setup = [scale](Diffuser& d, int length48k, float g) {
        d.size = std::max(1, static_cast<int>(std::round(static_cast<float>(length48k) * scale)));
        d.buffer.assign(static_cast<size_t>(d.size), 0.0f);
        d.g = g;
    };
    auto setupMod = [scale, sampleRate](ModDiffuser& d, int length48k, float g, int stage) {
        d.length = std::max(2.0f, std::round(static_cast<float>(length48k) * scale));
        // The allpass interpolator needs d ≥ 1.5 (n ≥ 1, reads strictly in
        // the past); only binds below ≈ 4.2 kHz sample rate.
        d.excursion = std::min(kDecorrModSec * sampleRate, d.length - 1.5f);
        const int size = nextPow2(static_cast<int>(std::ceil(d.length + d.excursion)) + 4);
        d.buffer.assign(static_cast<size_t>(size), 0.0f);
        d.mask = size - 1;
        d.g = g;
        const double w = 6.283185307179586 * decorrRate(stage) * kDecorrControlSamples
                         / sampleRate;
        d.step = { static_cast<float>(std::cos(w)), static_cast<float>(std::sin(w)) };
    };
    for (int k = 0; k < 4; ++k)
    {
        setup(diffusers_[static_cast<size_t>(k)], kDiffuserLengths48k[k], kDiffuserG[k]);
        setupMod(decorrLeft_[static_cast<size_t>(k)], kDecorrLeft48k[k], kDecorrG, 2 * k);
        setupMod(decorrRight_[static_cast<size_t>(k)], kDecorrRight48k[k], -kDecorrG, 2 * k + 1);
    }

    // Input gain b: steady-state per-line output power is
    // p = b²·P_in / Σ(1 − g_i²) (energy injected per sample = energy lost
    // per sample, Householder mix lossless).  Each tap is a unit-norm sum
    // of decorrelated line outputs → tap power = p.  Unity at kUnityT60:
    // b² = Σ(1 − g_i²) evaluated there.
    float loss = 0.0f;
    for (const Line& line : lines_)
    {
        const float g = std::pow(10.0f, -3.0f * line.length / (sampleRate * kUnityT60));
        loss += 1.0f - g * g;
    }
    inputGain_ = std::sqrt(loss);
    inputHp_.prepare(kInputHpHz, sampleRate);
    inputHp2_.prepare(kInputHpHz, sampleRate);
    freezeStep_ = 1.0f / std::max(1.0f, std::round(kFreezeRampSec * sampleRate));

    setModRate(modRate_);
    setModDepth(modDepth_);
    updateGains();
    reset();
}

void ReverbTank::reset()
{
    for (Line& line : lines_)
    {
        std::fill(line.buffer.begin(), line.buffer.end(), 0.0f);
        line.write = 0;
        line.ic1 = 0.0f;
        line.ic2 = 0.0f;
        line.apState = 0.0f;
    }
    for (Diffuser& d : diffusers_)
    {
        std::fill(d.buffer.begin(), d.buffer.end(), 0.0f);
        d.index = 0;
    }
    for (int k = 0; k < 4; ++k)
        for (int side = 0; side < 2; ++side)
        {
            ModDiffuser& d = (side == 0 ? decorrLeft_ : decorrRight_)[static_cast<size_t>(k)];
            std::fill(d.buffer.begin(), d.buffer.end(), 0.0f);
            d.write = 0;
            d.apState = 0.0f;
            const double ph = 6.283185307179586 * (2 * k + side) / 8.0;
            d.lfo = { static_cast<float>(std::cos(ph)), static_cast<float>(std::sin(ph)) };
            d.delay = d.length + d.excursion * d.lfo.im;
            d.delayStep = 0.0f;
        }
    decorrCountdown_ = 0;
    inputHp_.reset();
    inputHp2_.reset();
    lfo1_ = { 1.0f, 0.0f }; // phase 0
    lfo2_ = { 0.0f, 1.0f }; // phase 1/4
    lfoOut_ = 0.0f;
    monoTap_ = 0.0f;
    // Buffers are empty, so there is nothing to click: start at the end
    // of the ramp.
    freezeAmount_ = freeze_ ? 1.0f : 0.0f;
}

float ReverbTank::Diffuser::process(float x)
{
    // Schroeder allpass: w = x + g·w[n−N], y = w[n−N] − g·w.
    const float delayed = buffer[static_cast<size_t>(index)];
    const float w = x + g * delayed + kAntiDenormal;
    buffer[static_cast<size_t>(index)] = w;
    if (++index >= size)
        index = 0;
    return delayed - g * w;
}

// Rotate a unit phasor by one step, then pull the magnitude back to 1 with
// one Newton step for 1/√(re² + im²) (error O(ε²) per sample, so it cannot
// drift).
static inline void rotatePhasor(float& re, float& im, float stepRe, float stepIm)
{
    const float r = re * stepRe - im * stepIm;
    const float i = re * stepIm + im * stepRe;
    const float g = 1.5f - 0.5f * (r * r + i * i);
    re = r * g;
    im = i * g;
}

// First-order allpass (Thiran) fractional-delay read of a power-of-two
// ring buffer whose next write goes to `write`.  Unit magnitude at every
// frequency, so a modulated read loses no high end (a Hermite or linear
// read of a moving delay is a time-varying low-pass — measured −4 dB at
// 16 kHz in the tank's steady state).  d = N + Δ with Δ ∈ [0.5, 1.5)
// keeps η = (1 − Δ)/(1 + Δ) in (−0.2, 0.33], well away from the pole at −1.
static inline float thiranRead(const std::vector<float>& buffer, int mask, int write,
                               float delay, float& apState)
{
    const int n = static_cast<int>(delay - 0.5f);
    const float frac = delay - static_cast<float>(n);
    const float eta = (1.0f - frac) / (1.0f + frac);
    const float xa = buffer[static_cast<size_t>((write - n) & mask)];
    const float xb = buffer[static_cast<size_t>((write - n - 1) & mask)];
    const float y = eta * xa + xb - eta * apState;
    apState = y;
    return y;
}

float ReverbTank::ModDiffuser::process(float x)
{
    // Schroeder allpass with a moving delay: w = x + g·w[n−d(t)],
    // y = w[n−d(t)] − g·w.  With the delay element itself an allpass the
    // stage is (D − g)/(1 − g·D), an allpass, at every instant.
    delay += delayStep;
    const float delayed = thiranRead(buffer, mask, write, delay, apState);
    const float w = x + g * delayed + kAntiDenormal;
    buffer[static_cast<size_t>(write)] = w;
    write = (write + 1) & mask;
    return delayed - g * w;
}

void ReverbTank::setDecay(float t60Seconds)
{
    if (std::isnan(t60Seconds)) return;
    const float t = std::clamp(t60Seconds, kMinT60, kMaxT60);
    if (t == t60_)
        return;
    t60_ = t;
    updateGains();
}

void ReverbTank::setDamp(float damp)
{
    if (std::isnan(damp)) return;
    const float d = std::clamp(damp, 0.0f, 1.0f);
    if (d == damp_)
        return;
    damp_ = d;
    updateGains();
}

void ReverbTank::setModDepth(float depth)
{
    if (std::isnan(depth)) return;
    modDepth_ = std::clamp(depth, 0.0f, 1.0f);
    modSamples_ = modDepth_ * kMaxModSec * sampleRate_;
}

void ReverbTank::setModRate(float rateHz)
{
    if (std::isnan(rateHz)) return;
    modRate_ = std::clamp(rateHz, 0.05f, 5.0f);
    // Only the step changes; the phasors keep their phase (no jump).
    const double w1 = 6.283185307179586 * modRate_ / sampleRate_;
    const double w2 = w1 * kLfo2Ratio;
    lfoStep1_ = { static_cast<float>(std::cos(w1)), static_cast<float>(std::sin(w1)) };
    lfoStep2_ = { static_cast<float>(std::cos(w2)), static_cast<float>(std::sin(w2)) };
}

void ReverbTank::setFreeze(bool freeze)
{
    // Only the target moves; process() ramps freezeAmount_ toward it.  The
    // line gains and damping filters always hold the unfrozen settings.
    freeze_ = freeze;
}

void ReverbTank::updateGains()
{
    // Jot: a line of L samples with gain g = 10^(−3·L / (sr·T60)) loses
    // 60 dB per T60 seconds whatever L is, so all lines decay together.
    // Damping adds kMaxDampDbPerSec·damp dB/s at kDampRefHz:
    //   T60_hf = 60 / (60/T60 + kMaxDampDbPerSec·damp).
    // The Butterworth low-pass supplies the ratio t = g_hf / g at the
    // reference: 1 / (1 + (Ω_ref/Ω_c)⁴) = t²  →  Ω_c = Ω_ref / (1/t² − 1)^¼.
    // t is the extra loss per pass alone: 1/T60_hf − 1/T60 =
    // kMaxDampDbPerSec·damp / 60, so 1/t² − 1 = 10^(L·kMaxDampDbPerSec·damp
    // / (10·sr)) − 1, taken with expm1.  (Dividing g_hf by g instead left
    // rounding residue of a few ulp at damp 0, which put about 1 line in
    // 1600 at a corner of 7–16 instead of the clamp.)
    const float refHz = std::min(kDampRefHz, 0.45f * sampleRate_);
    const float omegaRef = std::tan(3.14159265f * refHz / sampleRate_);
    const float omegaMax = std::tan(3.14159265f * kNoDampCorner);

    float loss = 0.0f;
    for (Line& line : lines_)
    {
        const float g = std::pow(10.0f, -3.0f * line.length / (sampleRate_ * t60_));
        line.gain = g;
        // d = 0 (damp 0) puts the corner at infinity; it stops at
        // kNoDampCorner.
        const float d = std::expm1(2.30258509f * line.length * kMaxDampDbPerSec * damp_
                                   / (10.0f * sampleRate_));
        const float k = d > 0.0f ? std::min(omegaRef / std::pow(d, 0.25f), omegaMax) : omegaMax;
        line.omegaC = k;
        line.a1 = 1.0f / (1.0f + k * (k + 1.41421356f));
        line.a2 = k * line.a1;
        line.a3 = k * line.a2;
        line.loss = 1.0f - g * g;
        loss += line.loss;
    }
    powerGain_ = inputGain_ * inputGain_ / loss;

    // Pink weighting = equal weight per octave: mean over a third-octave
    // grid of G(f) = b² / Σ(1 − |H_i(f)|²), |H_i| = gain_i·|LP_i(f)| (the
    // allpass interpolator is unit-magnitude).
    float sum = 0.0f;
    int count = 0;
    for (float hz = 25.0f; hz <= std::min(16000.0f, 0.45f * sampleRate_); hz *= 1.2599210f)
    {
        float l = 0.0f;
        for (const Line& line : lines_)
            l += 1.0f - line.gain * line.gain * butterMag2(line.omegaC, hz, sampleRate_);
        sum += inputGain_ * inputGain_ / l;
        ++count;
    }
    pinkPowerGain_ = count > 0 ? sum / static_cast<float>(count) : powerGain_;
}

float ReverbTank::readLine(Line& line, float delay)
{
    // Allpass interpolation: a Hermite or linear read of a moving delay is
    // a time-varying low-pass that compounds over the tail.
    return thiranRead(line.buffer, line.mask, line.write, delay, line.apState);
}

std::pair<float, float> ReverbTank::process(float input)
{
    // A non-finite sample is silence: it would otherwise stay in the lines.
    input = detail::finiteOrZero(input);

    // --- Freeze ramp ---
    // One position a ∈ [0, 1] moves the input gain (1 − a), each line's
    // gain ((1 − a)·g + a) and how much of the damping is mixed out
    // ((1 − a)·LP + a·dry) together and linearly.  Switching them in one
    // sample clicks: the line output jumps from the damped to the undamped
    // signal, the step is written into the line and comes back one pass
    // (≈ 50 ms) later.  The filters keep their unfrozen coefficients and
    // keep running; freeze only mixes them out.  Linear, not equal-power:
    // LP(out) and out are the same signal, identical well below the
    // damping corner, so the blend keeps the level there.  Around the
    // corner the low-pass lags by 90° at |H| = 0.707, and mid-ramp
    // (a = 1/3) |(1 − a)H + a| = 0.577, so the blend dips up to 1.8 dB
    // below both ends for the one pass the ramp lasts — a brief timbre
    // change, no step.  The (1 − a)·x + a forms give exactly 1 and exactly
    // the dry read at a = 1 (lossless hold) and exactly the unfrozen values
    // at a = 0.
    if (freeze_ ? freezeAmount_ < 1.0f : freezeAmount_ > 0.0f)
        freezeAmount_ = std::clamp(freezeAmount_ + (freeze_ ? freezeStep_ : -freezeStep_),
                                   0.0f, 1.0f);
    const float frz = freezeAmount_;
    const float keep = 1.0f - frz;

    // --- Input diffusion (Schroeder allpasses, lossless) ---
    // The input is muted after the diffusers and DC blockers, so they keep
    // running on live input while frozen and nothing they hold drains into
    // the held tail.
    float u = inputHp2_.process(inputHp_.process(input));
    for (Diffuser& d : diffusers_)
        u = d.process(u);
    u *= inputGain_ * kInvSqrtN * keep;

    // --- LFOs: two quadrature pairs at incommensurate rates ---
    const float s1 = lfo1_.im;
    const float c1 = lfo1_.re;
    const float s2 = lfo2_.im;
    const float c2 = lfo2_.re;
    rotatePhasor(lfo1_.re, lfo1_.im, lfoStep1_.re, lfoStep1_.im);
    rotatePhasor(lfo2_.re, lfo2_.im, lfoStep2_.re, lfoStep2_.im);
    lfoOut_ = c2;
    const float mod[kLines] = { s1, c1, -s1, -c1, s2, c2, -s2, -c2 };

    // --- Read, absorb, mix ---
    float out[kLines];
    float damped[kLines];
    float lp[kLines];
    float sum = 0.0f;
    for (int i = 0; i < kLines; ++i)
    {
        Line& line = lines_[i];
        out[i] = readLine(line, line.length + mod[i] * modSamples_);
        // Damping low-pass (TPT state-variable, low-pass output).
        const float v3 = out[i] - line.ic2;
        const float v1 = line.a1 * line.ic1 + line.a2 * v3;
        const float y = line.ic2 + line.a2 * line.ic1 + line.a3 * v3;
        line.ic1 = 2.0f * v1 - line.ic1 + kAntiDenormal;
        line.ic2 = 2.0f * y - line.ic2 + kAntiDenormal;
        lp[i] = y;
        damped[i] = line.gain * y;
        sum += damped[i];
    }
    if (frz != 0.0f)
    {
        // Freeze blend, only while frozen or ramping (the unfrozen loop
        // above stays branch-free).
        sum = 0.0f;
        for (int i = 0; i < kLines; ++i)
        {
            damped[i] = (keep * lines_[i].gain + frz) * (keep * lp[i] + frz * out[i]);
            sum += damped[i];
        }
    }

    // Householder: A = I − (2/N)·1·1ᵀ (orthogonal, O(N)).
    const float h = sum * (2.0f / static_cast<float>(kLines));
    float tap = 0.0f;
    for (int i = 0; i < kLines; ++i)
    {
        Line& line = lines_[i];
        line.buffer[static_cast<size_t>(line.write)] = damped[i] - h + u * kInVec[i];
        line.write = (line.write + 1) & line.mask;
        tap += kOutVec[i] * out[i];
    }
    monoTap_ = tap * kInvSqrtN;

    // Decorrelator LFOs at control rate: next knot, linear ramp toward it.
    if (--decorrCountdown_ < 0)
    {
        decorrCountdown_ = kDecorrControlSamples - 1;
        for (auto* chain : { &decorrLeft_, &decorrRight_ })
            for (ModDiffuser& d : *chain)
            {
                rotatePhasor(d.lfo.re, d.lfo.im, d.step.re, d.step.im);
                const float target = d.length + d.excursion * d.lfo.im;
                d.delayStep = (target - d.delay) * (1.0f / kDecorrControlSamples);
            }
    }

    float left = monoTap_, right = monoTap_;
    for (ModDiffuser& d : decorrLeft_)
        left = d.process(left);
    for (ModDiffuser& d : decorrRight_)
        right = d.process(right);
    return { left, right };
}

} // namespace ideath
