#include <ideath/Wavetable.h>
#include "DspCommon.h"
#include "NonFinite.h"
#include <cmath>
#include <algorithm>

namespace ideath {

using detail::kTwoPi;

void Wavetable::prepare(float sampleRate)
{
    sampleRate_ = detail::sanitizeSampleRate(sampleRate, sampleRate_);
    updateIncrement();
    reset();
}

void Wavetable::reset()
{
    phase_ = 0.0f;
}

void Wavetable::setFrequency(float freqHz)
{
    if (std::isnan(freqHz)) return;
    freqHz_ = freqHz;
    updateIncrement();
}

void Wavetable::updateIncrement()
{
    phaseInc_ = std::clamp(freqHz_, 0.0f, sampleRate_ * 0.5f) / sampleRate_;
}

void Wavetable::setInterpolation(Interpolation mode)
{
    interpolation_ = mode;
}

void Wavetable::setTable(const float* data, int size)
{
    size = std::clamp(size, 1, kMaxTableSize);
    tableSize_ = size;
    for (int i = 0; i < size; ++i)
        table_[static_cast<size_t>(i)] = (data[i] / 7.5f) - 1.0f;
}

void Wavetable::setTableNormalized(const float* data, int size)
{
    size = std::clamp(size, 1, kMaxTableSize);
    tableSize_ = size;
    for (int i = 0; i < size; ++i)
        table_[static_cast<size_t>(i)] = data[i];
}

float Wavetable::process()
{
    phase_ += phaseInc_;
    phase_ -= std::floor(phase_);

    const float pos = phase_ * static_cast<float>(tableSize_);

    if (interpolation_ == Interpolation::Nearest)
    {
        int index = static_cast<int>(pos);
        if (index >= tableSize_) index = tableSize_ - 1;
        return table_[static_cast<size_t>(index)];
    }

    // Linear interpolation
    int i0 = static_cast<int>(pos);
    if (i0 >= tableSize_) i0 = tableSize_ - 1;
    int i1 = (i0 + 1) % tableSize_;
    float frac = pos - static_cast<float>(i0);
    return table_[static_cast<size_t>(i0)]
         + frac * (table_[static_cast<size_t>(i1)] - table_[static_cast<size_t>(i0)]);
}

// --- Factory methods ---

Wavetable Wavetable::squareTable(int size)
{
    Wavetable wt;
    float buf[kMaxTableSize];
    size = std::clamp(size, 1, kMaxTableSize);
    int half = size / 2;
    for (int i = 0; i < size; ++i)
        buf[i] = (i < half) ? 1.0f : -1.0f;
    wt.setTableNormalized(buf, size);
    return wt;
}

Wavetable Wavetable::sawTable(int size)
{
    Wavetable wt;
    float buf[kMaxTableSize];
    size = std::clamp(size, 1, kMaxTableSize);
    for (int i = 0; i < size; ++i)
        buf[i] = (2.0f * static_cast<float>(i) / static_cast<float>(size)) - 1.0f;
    wt.setTableNormalized(buf, size);
    return wt;
}

Wavetable Wavetable::triangleTable(int size)
{
    Wavetable wt;
    float buf[kMaxTableSize];
    size = std::clamp(size, 1, kMaxTableSize);
    for (int i = 0; i < size; ++i)
    {
        float t = static_cast<float>(i) / static_cast<float>(size);
        buf[i] = (t < 0.5f)
            ? (4.0f * t - 1.0f)
            : (3.0f - 4.0f * t);
    }
    wt.setTableNormalized(buf, size);
    return wt;
}

Wavetable Wavetable::sineTable(int size)
{
    Wavetable wt;
    float buf[kMaxTableSize];
    size = std::clamp(size, 1, kMaxTableSize);
    for (int i = 0; i < size; ++i)
        buf[i] = std::sin(kTwoPi * static_cast<float>(i)
                          / static_cast<float>(size));
    wt.setTableNormalized(buf, size);
    return wt;
}

} // namespace ideath
