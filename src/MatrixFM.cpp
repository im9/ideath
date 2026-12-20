#include <ideath/MatrixFM.h>

#include "MatrixVoiceCore.inl"

#include <algorithm>
#include <cmath>

namespace ideath {

namespace {

constexpr float kTwoPi = 6.28318530717958647692f;

} // namespace

template <int N>
BasicMatrixFM<N>::BasicMatrixFM()
{
    this->prepare(44100.0f);
}

template <int N>
void BasicMatrixFM<N>::setModulation(int src, int dst, float radians)
{
    if (std::isnan(radians)) return;
    this->setModulationTarget(src, dst, std::clamp(radians, 0.0f, this->kMaxModIndex));
}

template <int N>
float BasicMatrixFM<N>::getModulation(int src, int dst) const
{
    return this->getModulationTarget(src, dst);
}

template <int N>
IDEATH_MATRIX_INLINE void BasicMatrixFM<N>::renderOperators(float* y)
{
    auto& ops = this->ops_;
    const auto& mod = this->mod_;
    for (int dst = 0; dst < N; ++dst)
    {
        auto& op = ops[dst];

        // Phase input (header: lower-numbered sources this sample, higher-
        // numbered ones from the previous sample, self as the mean of the
        // last two outputs).
        float pm = mod[dst][dst].value * 0.5f * (op.y1 + op.y2);
        for (int src = 0; src < dst; ++src)
            pm += mod[src][dst].value * y[src];
        for (int src = dst + 1; src < N; ++src)
            pm += mod[src][dst].value * ops[src].y1;

        const float env = op.env.process();
        const float gain = env * this->level_[dst].value * op.velFactor;
        y[dst] = gain != 0.0f ? std::sin(kTwoPi * static_cast<float>(op.phase) + pm) * gain : 0.0f;

        op.phase += op.phaseInc;
        op.phase -= std::floor(op.phase);
    }
}

template class detail::MatrixVoiceCore<4, BasicMatrixFM<4>>;
template class detail::MatrixVoiceCore<6, BasicMatrixFM<6>>;
template class BasicMatrixFM<4>;
template class BasicMatrixFM<6>;

} // namespace ideath
