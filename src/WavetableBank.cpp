#include <ideath/WavetableBank.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ideath {

namespace {

constexpr int kTwiddleBase = 4096; // largest table: every FFT size divides it
constexpr double kPi = 3.14159265358979323846264338327950;
constexpr double kTwoPi = 2.0 * kPi;

// e^{+2πi j/4096}, j = 0..2047.  Built once per process (first constructor),
// shared read-only by every instance.
const std::vector<std::complex<float>>& twiddles()
{
    static const std::vector<std::complex<float>> table = [] {
        std::vector<std::complex<float>> t(kTwiddleBase / 2);
        for (int j = 0; j < kTwiddleBase / 2; ++j)
        {
            const double a = kTwoPi * j / kTwiddleBase;
            t[static_cast<size_t>(j)] = {static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a))};
        }
        return t;
    }();
    return table;
}

// 1 / sinc²(j/4096), j = 0..512: the inverse of linear interpolation's droop
// at harmonic h of an N-sample table, indexed by j = h·4096/N (h/N ≤ 1/8).
const std::vector<float>& droopCompensation()
{
    static const std::vector<float> table = [] {
        std::vector<float> t(WavetableBank::kMaxHarmonics + 1);
        t[0] = 1.0f;
        for (int j = 1; j <= WavetableBank::kMaxHarmonics; ++j)
        {
            const double x = kPi * j / kTwiddleBase;
            const double s = std::sin(x) / x;
            t[static_cast<size_t>(j)] = static_cast<float>(1.0 / (s * s));
        }
        return t;
    }();
    return table;
}

constexpr std::array<int, WavetableBank::kLevels + 1> makeOffsets()
{
    std::array<int, WavetableBank::kLevels + 1> o{};
    for (int l = 0; l < WavetableBank::kLevels; ++l)
        o[static_cast<size_t>(l + 1)] = o[static_cast<size_t>(l)] + WavetableBank::levelSize(l);
    return o;
}
constexpr auto kOffsets = makeOffsets();

int log2Int(int n)
{
    int l = 0;
    while ((1 << l) < n)
        ++l;
    return l;
}

bool isPowerOfTwo(int n) { return n > 0 && (n & (n - 1)) == 0; }

float finiteOrZero(float x) { return std::isfinite(x) ? x : 0.0f; }

void bitReverse(std::complex<float>* a, int n)
{
    for (int i = 1, j = 0; i < n; ++i)
    {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
}

// One radix-2 decimation-in-time stage (half = 1, 2, 4, …) of an n-point FFT
// on bit-reversed data.  sign +1: synthesis e^{+2πi…}, −1: analysis.
void fftStage(std::complex<float>* a, int n, int half, int sign)
{
    const auto& tw = twiddles();
    const int stride = kTwiddleBase / (2 * half);
    for (int i = 0; i < n; i += 2 * half)
    {
        for (int k = 0; k < half; ++k)
        {
            std::complex<float> w = tw[static_cast<size_t>(k * stride)];
            if (sign < 0)
                w = std::conj(w);
            const std::complex<float> u = a[i + k];
            const std::complex<float> v = a[i + k + half] * w;
            a[i + k] = u + v;
            a[i + k + half] = u - v;
        }
    }
}

} // namespace

WavetableBank::WavetableBank(int maxFrames)
    : maxFrames_(std::clamp(maxFrames, 1, kMaxFrames))
{
    for (auto& b : banks_)
    {
        b.samples.assign(static_cast<size_t>(maxFrames_) * kFrameSamples, 0);
        b.scales.assign(static_cast<size_t>(maxFrames_) * kLevels, 0.0f);
    }
    scratch_.assign(kScratchSize, {0.0f, 0.0f});
    spectrum_.assign(kMaxHarmonics, {0.0f, 0.0f});
    (void)twiddles();          // build the shared tables here, off the audio thread
    (void)droopCompensation();
    setSwapTime(swapTime_);
}

void WavetableBank::prepare(float sampleRate)
{
    sampleRate_ = (sampleRate > 0.0f && std::isfinite(sampleRate)) ? sampleRate : 44100.0f;
    setSwapTime(swapTime_);
    reset();
}

void WavetableBank::reset()
{
    fadeGain_ = 1.0f;
    fadeCount_ = 0;
}

void WavetableBank::setSwapTime(float seconds)
{
    swapTime_ = (seconds >= 0.0f) ? std::min(seconds, 1.0f) : 0.0f; // NaN → 0
    swapSamples_ = static_cast<int>(std::lround(swapTime_ * sampleRate_));
}

int WavetableBank::frameCount() const { return banks_[static_cast<size_t>(front_)].frameCount; }

// --- reading -----------------------------------------------------------------

float WavetableBank::readFrame(const Bank& bank, int frame, int level, double phase01) const
{
    const int n = levelSize(level);
    const int16_t* t = bank.samples.data() + static_cast<size_t>(frame) * kFrameSamples
                       + kOffsets[static_cast<size_t>(level)];
    const double pos = phase01 * n; // exact: n is a power of two
    const int i0 = static_cast<int>(pos);
    const int i1 = (i0 + 1) & (n - 1);
    const float sf = static_cast<float>(pos - i0);
    const float s0 = t[i0];
    const float s1 = t[i1];
    return bank.scales[static_cast<size_t>(frame * kLevels + level)] * (s0 + sf * (s1 - s0));
}

float WavetableBank::readBank(const Bank& bank, double phase01, int level, float t, float framePos) const
{
    const int count = bank.frameCount;
    if (count == 0)
        return 0.0f;
    const float maxPos = static_cast<float>(count - 1);
    const float fp = (framePos >= 0.0f) ? std::min(framePos, maxPos) : 0.0f; // NaN → 0
    const int f0 = static_cast<int>(fp);
    const int f1 = std::min(f0 + 1, count - 1);
    const float ff = fp - static_cast<float>(f0);

    auto atLevel = [&](int l) {
        if (l >= kLevels)
            return 0.0f; // above the fundamental's level: silence
        const float a = readFrame(bank, f0, l, phase01);
        if (ff == 0.0f)
            return a;
        return a + ff * (readFrame(bank, f1, l, phase01) - a);
    };
    const float y = atLevel(level);
    if (t == 0.0f)
        return y;
    return y + t * (atLevel(level + 1) - y);
}

float WavetableBank::readAt(double phase, float phaseIncrement, float framePosition) const
{
    double p = phase - std::floor(phase);
    if (!(p >= 0.0 && p < 1.0))
        p = 0.0; // non-finite phase, or a tiny negative phase rounded up to 1.0

    float a = std::fabs(phaseIncrement);
    if (!(a >= 0.0f))
        a = 0.0f; // NaN
    if (a >= 0.5f)
        return 0.0f; // the fundamental itself would be at or above Nyquist

    // u = |inc|·4·H₀: level L serves u ∈ (2^L, 2^(L+1)], crossfading toward
    // L + 1 by t = u/2^L − 1.  frexp gives u = m·2^e, m ∈ [0.5, 1), so
    // L = e − 1 and t = 2m − 1 (u = 2^(L+1) lands on L + 1 with t = 0, the
    // same blend as L with t = 1).
    const float u = a * static_cast<float>(4 * kMaxHarmonics);
    int level = 0;
    float t = 0.0f;
    if (u > 1.0f)
    {
        int e = 0;
        const float m = std::frexp(u, &e);
        level = e - 1;
        t = 2.0f * m - 1.0f;
    }

    const float front = readBank(banks_[static_cast<size_t>(front_)], p, level, t, framePosition);
    if (fadeGain_ >= 1.0f)
        return front;
    const float back = readBank(banks_[static_cast<size_t>(1 - front_)], p, level, t, framePosition);
    return back + fadeGain_ * (front - back);
}

void WavetableBank::advance()
{
    if (fadeGain_ >= 1.0f)
        return;
    ++fadeCount_;
    fadeGain_ = (fadeCount_ >= fadeLength_) ? 1.0f
                                            : static_cast<float>(fadeCount_) / static_cast<float>(fadeLength_);
}

// --- staging -----------------------------------------------------------------

char* WavetableBank::sourceBytes(int frame)
{
    // A frame's source is parked in its own level-0 slot of the rebuild bank
    // (4096 int16 = 8 KiB): it is consumed by the frame's analysis before the
    // frame's level-0 table is written there.
    Bank& back = banks_[static_cast<size_t>(1 - front_)];
    return reinterpret_cast<char*>(back.samples.data() + static_cast<size_t>(frame) * kFrameSamples);
}

bool WavetableBank::beginBuild(int frameCount)
{
    if (isSwapping() || frameCount < 1 || frameCount > maxFrames_)
        return false;
    buildState_ = BuildState::Staging;
    buildFrames_ = frameCount;
    sources_.fill(Source::None);
    sourceLengths_.fill(0);
    frame_ = 0;
    level_ = 0;
    job_ = Job::Spectrum;
    jobIndex_ = 0;
    return true;
}

bool WavetableBank::setFrameSamples(int frame, const float* samples, int length)
{
    if (buildState_ != BuildState::Staging || frame < 0 || frame >= buildFrames_ || samples == nullptr
        || length < 2 || length > kMaxSourceLength)
        return false;
    char* dst = sourceBytes(frame);
    for (int i = 0; i < length; ++i)
    {
        const float x = finiteOrZero(samples[i]);
        std::memcpy(dst + sizeof(float) * static_cast<size_t>(i), &x, sizeof(float));
    }
    sources_[static_cast<size_t>(frame)] = Source::Samples;
    sourceLengths_[static_cast<size_t>(frame)] = length;
    return true;
}

bool WavetableBank::setFrameHarmonics(int frame, const float* amplitudes, const float* phases, int count)
{
    if (buildState_ != BuildState::Staging || frame < 0 || frame >= buildFrames_ || amplitudes == nullptr
        || count < 0)
        return false;
    const int n = std::min(count, kMaxHarmonics);
    char* dst = sourceBytes(frame);
    for (int i = 0; i < kMaxHarmonics; ++i)
    {
        const float a = (i < n) ? finiteOrZero(amplitudes[i]) : 0.0f;
        const float p = (i < n && phases != nullptr) ? finiteOrZero(phases[i]) : 0.0f;
        std::memcpy(dst + sizeof(float) * static_cast<size_t>(i), &a, sizeof(float));
        std::memcpy(dst + sizeof(float) * static_cast<size_t>(kMaxHarmonics + i), &p, sizeof(float));
    }
    sources_[static_cast<size_t>(frame)] = Source::Harmonics;
    sourceLengths_[static_cast<size_t>(frame)] = n;
    return true;
}

// --- building ----------------------------------------------------------------

bool WavetableBank::buildStep(int workBudget)
{
    lastStepWork_ = 0;
    if (buildState_ == BuildState::Idle)
        return false;
    buildState_ = BuildState::Running;
    const int budget = std::max(workBudget, 1);
    // The next chunk is started only if it fits the budget, except the
    // first, so every call progresses and none exceeds
    // max(budget, kMaxChunkWork).
    while (buildState_ == BuildState::Running)
    {
        const int cost = nextChunkCost();
        if (lastStepWork_ > 0 && lastStepWork_ + cost > budget)
            break;
        lastStepWork_ += runChunk();
    }
    return buildState_ == BuildState::Idle;
}

bool WavetableBank::buildAll()
{
    if (buildState_ == BuildState::Idle)
        return false;
    while (!buildStep(1 << 30))
    {
    }
    return true;
}

int WavetableBank::nextChunkCost() const
{
    const Source src = sources_[static_cast<size_t>(frame_)];
    const int len = sourceLengths_[static_cast<size_t>(frame_)];
    const int m = levelSize(level_) / 2;
    switch (job_)
    {
        case Job::Spectrum:
            if (src == Source::Samples)
            {
                if (isPowerOfTwo(len))
                {
                    // 0: copy, 1: bit-reverse, 2..: stages, last: extract
                    const int stages = log2Int(len);
                    if (jobIndex_ <= 1)
                        return len;
                    if (jobIndex_ < 2 + stages)
                        return len / 2;
                    return kMaxHarmonics;
                }
                return jobIndex_ == 0 ? kMaxHarmonics : len; // clear, then one harmonic each
            }
            return kMaxHarmonics;
        case Job::Fill:
        case Job::BitReverse:
        case Job::Peak:
        case Job::Quantize:
            return m;
        case Job::Butterflies:
            return m / 2;
    }
    return 1;
}

int WavetableBank::runChunk()
{
    const int cost = nextChunkCost();
    switch (job_)
    {
        case Job::Spectrum:
            if (spectrumChunk())
            {
                job_ = Job::Fill;
                level_ = 0;
                jobIndex_ = 0;
            }
            break;
        case Job::Fill:
            fillLevel();
            job_ = Job::BitReverse;
            break;
        case Job::BitReverse:
            bitReverse(scratch_.data(), levelSize(level_) / 2);
            job_ = Job::Butterflies;
            jobIndex_ = 0;
            break;
        case Job::Butterflies:
        {
            const int m = levelSize(level_) / 2;
            fftStage(scratch_.data(), m, 1 << jobIndex_, +1);
            if ((2 << jobIndex_) >= m)
                job_ = Job::Peak;
            else
                ++jobIndex_;
            break;
        }
        case Job::Peak:
        {
            const int m = levelSize(level_) / 2;
            float peak = 0.0f;
            for (int i = 0; i < m; ++i)
                peak = std::max({peak, std::fabs(scratch_[static_cast<size_t>(i)].real()),
                                 std::fabs(scratch_[static_cast<size_t>(i)].imag())});
            peak_ = peak;
            job_ = Job::Quantize;
            break;
        }
        case Job::Quantize:
            quantizeLevel();
            if (++level_ < kLevels)
            {
                job_ = Job::Fill;
            }
            else if (++frame_ < buildFrames_)
            {
                job_ = Job::Spectrum;
                jobIndex_ = 0;
                level_ = 0;
            }
            else
            {
                finishBuild();
            }
            break;
    }
    return cost;
}

bool WavetableBank::spectrumChunk()
{
    const Source src = sources_[static_cast<size_t>(frame_)];
    const int len = sourceLengths_[static_cast<size_t>(frame_)];
    const char* bytes = sourceBytes(frame_);
    auto sourceAt = [bytes](int i) {
        float x;
        std::memcpy(&x, bytes + sizeof(float) * static_cast<size_t>(i), sizeof(float));
        return x;
    };

    if (src == Source::None)
    {
        std::fill(spectrum_.begin(), spectrum_.end(), std::complex<float>{});
        spectrumCount_ = 0;
        return true;
    }

    if (src == Source::Harmonics)
    {
        // a·sin(2πhφ + p) = Re(a·e^{i(p − π/2)}·e^{2πihφ}).
        for (int i = 0; i < kMaxHarmonics; ++i)
        {
            const double a = sourceAt(i);
            const double p = sourceAt(kMaxHarmonics + i) - 0.5 * kPi;
            spectrum_[static_cast<size_t>(i)] = {static_cast<float>(a * std::cos(p)),
                                                 static_cast<float>(a * std::sin(p))};
        }
        spectrumCount_ = len;
        return true;
    }

    // Samples: harmonic h of one period of `len` samples has complex
    // amplitude C_h = (2/len)·Σ x[n]·e^{−2πihn/len}, so the frame is
    // Σ Re(C_h e^{2πihφ}).  Kept: h ≤ min(512, (len − 1)/2) — no DC, and
    // for an even length no Nyquist bin.
    const int keep = std::min(kMaxHarmonics, (len - 1) / 2);
    if (isPowerOfTwo(len))
    {
        const int stages = log2Int(len);
        if (jobIndex_ == 0)
        {
            for (int i = 0; i < len; ++i)
                scratch_[static_cast<size_t>(i)] = {sourceAt(i), 0.0f};
        }
        else if (jobIndex_ == 1)
        {
            bitReverse(scratch_.data(), len);
        }
        else if (jobIndex_ < 2 + stages)
        {
            fftStage(scratch_.data(), len, 1 << (jobIndex_ - 2), -1);
        }
        else
        {
            const float g = 2.0f / static_cast<float>(len);
            for (int h = 1; h <= kMaxHarmonics; ++h)
                spectrum_[static_cast<size_t>(h - 1)] =
                    (h <= keep) ? g * scratch_[static_cast<size_t>(h)] : std::complex<float>{};
            spectrumCount_ = keep;
            return true;
        }
        ++jobIndex_;
        return false;
    }

    // Any other length: one harmonic per chunk, direct DFT in double with a
    // rotating phasor (|error| grows ≈ len·1e−16 — negligible).
    if (jobIndex_ == 0)
    {
        std::fill(spectrum_.begin(), spectrum_.end(), std::complex<float>{});
        spectrumCount_ = keep;
        jobIndex_ = 1;
        return keep == 0;
    }
    const int h = jobIndex_;
    const double w = -kTwoPi * h / len;
    const std::complex<double> rot(std::cos(w), std::sin(w));
    std::complex<double> z(1.0, 0.0), acc(0.0, 0.0);
    for (int i = 0; i < len; ++i)
    {
        acc += static_cast<double>(sourceAt(i)) * z;
        z *= rot;
    }
    const std::complex<double> c = acc * (2.0 / len);
    spectrum_[static_cast<size_t>(h - 1)] = {static_cast<float>(c.real()), static_cast<float>(c.imag())};
    ++jobIndex_;
    return h >= keep;
}

void WavetableBank::fillLevel()
{
    // Real inverse DFT of an N-point Hermitian spectrum through an
    // N/2-point complex one (synthesis sums, no 1/N):
    //   x[n] = Σ_k X[k]·W^{kn},  W = e^{2πi/N},  X[N − k] = conj X[k]
    //   x[2m]     = Σ_{k<M} E[k]·V^{km},  E[k] = X[k] + X[k + M]
    //   x[2m + 1] = Σ_{k<M} O[k]·V^{km},  O[k] = (X[k] − X[k + M])·W^k
    // with M = N/2, V = e^{2πi/M} and X[k + M] = conj X[M − k]; both are real,
    // so z[m] = x[2m] + i·x[2m + 1] is the M-point synthesis of E + iO.
    // X[h] = C_h/2 · 1/sinc²(h/N) for 1 ≤ h ≤ min(H_L, harmonics present).
    const int n = levelSize(level_);
    const int m = n / 2;
    const int hMax = std::min(levelHarmonics(level_), spectrumCount_);
    const int step = kTwiddleBase / n;
    const auto& tw = twiddles();
    const auto& comp = droopCompensation();
    auto X = [&](int k) -> std::complex<float> {
        if (k < 1 || k > hMax)
            return {};
        return spectrum_[static_cast<size_t>(k - 1)] * (0.5f * comp[static_cast<size_t>(k * step)]);
    };
    for (int k = 0; k < m; ++k)
    {
        const std::complex<float> a = X(k);
        const std::complex<float> b = std::conj(X(m - k));
        const std::complex<float> e = a + b;
        const std::complex<float> o = (a - b) * tw[static_cast<size_t>(k * step)];
        scratch_[static_cast<size_t>(k)] = e + std::complex<float>(-o.imag(), o.real()); // e + i·o
    }
}

void WavetableBank::quantizeLevel()
{
    Bank& back = banks_[static_cast<size_t>(1 - front_)];
    const int n = levelSize(level_);
    int16_t* dst = back.samples.data() + static_cast<size_t>(frame_) * kFrameSamples
                   + kOffsets[static_cast<size_t>(level_)];
    float& scale = back.scales[static_cast<size_t>(frame_ * kLevels + level_)];
    if (!(peak_ > 0.0f) || !std::isfinite(peak_))
    {
        std::fill(dst, dst + n, int16_t{0});
        scale = 0.0f;
        return;
    }
    // ±peak ↔ ±32767: rounding error ≤ ½ LSB = peak/65534.
    const float toInt = 32767.0f / peak_;
    scale = peak_ / 32767.0f;
    auto q = [toInt](float x) {
        const long v = std::lround(x * toInt);
        return static_cast<int16_t>(std::clamp(v, -32767L, 32767L));
    };
    for (int i = 0; i < n / 2; ++i)
    {
        dst[2 * i] = q(scratch_[static_cast<size_t>(i)].real());
        dst[2 * i + 1] = q(scratch_[static_cast<size_t>(i)].imag());
    }
}

void WavetableBank::finishBuild()
{
    Bank& back = banks_[static_cast<size_t>(1 - front_)];
    back.frameCount = buildFrames_;
    front_ = 1 - front_;
    buildState_ = BuildState::Idle;
    // The fade length is taken here: a setSwapTime during this fade applies
    // to the next swap, so the running weight never jumps.
    fadeLength_ = swapSamples_;
    fadeCount_ = 0;
    fadeGain_ = (fadeLength_ <= 0) ? 1.0f : 0.0f;
}

} // namespace ideath
