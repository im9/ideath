#include <ideath/MatrixFM.h>

#include "MatrixVoiceCore.inl"

#include <algorithm>
#include <cmath>

namespace ideath {

using detail::kTwoPi;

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
IDEATH_DETAIL_FORCE_INLINE void BasicMatrixFM<N>::renderOperators(float* y)
{
    auto& ops = this->ops_;
    for (int dst = 0; dst < N; ++dst)
    {
        auto& op = ops[dst];

        // Phase input, in radians.
        const float pm = this->addInputs(this->selfFeedback(dst), y, dst);

        const float gain = this->nextGain(dst);
        y[dst] = gain != 0.0f ? std::sin(kTwoPi * static_cast<float>(op.phase) + pm) * gain : 0.0f;

        this->advancePhase(op, op.phaseInc);
    }
}

template class detail::MatrixVoiceCore<4, BasicMatrixFM<4>>;
template class detail::MatrixVoiceCore<6, BasicMatrixFM<6>>;
template class BasicMatrixFM<4>;
template class BasicMatrixFM<6>;

} // namespace ideath
