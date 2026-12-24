#pragma once

// Four floats processed together (private to the library).
//
// On GCC / Clang this is the compilers' own 128-bit vector type — NEON on
// arm64, SSE on x86-64, no intrinsics — and elsewhere four floats in a loop,
// with the same results up to rounding (the compiler may contract a·b + c
// differently).  It exists for one thing a plain float[4] loop cannot give:
// lanes built from scalars stay in a register.  Written to a float[4] first,
// the four narrow stores cannot be forwarded to the wide load that follows,
// and that load waits for them to leave the store buffer — which serialises
// the samples of a feedback structure (SpringReverb measured 57.5 ns per
// sample that way, 50.0 with this type).

#include <cstring>

namespace ideath::detail {

#if defined(__GNUC__) || defined(__clang__)

using Float4 = float __attribute__((vector_size(16)));
using Int4 = int __attribute__((vector_size(16)));

inline Float4 splat(float x) { return Float4{ x, x, x, x }; }
inline Int4 truncate(Float4 x) { return __builtin_convertvector(x, Int4); }
inline Float4 toFloat(Int4 x) { return __builtin_convertvector(x, Float4); }

#else

struct Float4
{
    float v[4];
    float operator[](int i) const { return v[i]; }
};
struct Int4
{
    int v[4];
    int operator[](int i) const { return v[i]; }
};

template <typename Op>
inline Float4 each(Op&& op) { return { { op(0), op(1), op(2), op(3) } }; }

inline Float4 operator+(Float4 a, Float4 b) { return each([&](int i) { return a.v[i] + b.v[i]; }); }
inline Float4 operator-(Float4 a, Float4 b) { return each([&](int i) { return a.v[i] - b.v[i]; }); }
inline Float4 operator*(Float4 a, Float4 b) { return each([&](int i) { return a.v[i] * b.v[i]; }); }
inline Float4 operator/(Float4 a, Float4 b) { return each([&](int i) { return a.v[i] / b.v[i]; }); }

inline Int4 operator+(Int4 a, Int4 b)
{
    return { { a.v[0] + b.v[0], a.v[1] + b.v[1], a.v[2] + b.v[2], a.v[3] + b.v[3] } };
}

inline Float4 splat(float x) { return { { x, x, x, x } }; }
inline Int4 truncate(Float4 x)
{
    return { { static_cast<int>(x.v[0]), static_cast<int>(x.v[1]),
               static_cast<int>(x.v[2]), static_cast<int>(x.v[3]) } };
}
inline Float4 toFloat(Int4 x) { return each([&](int i) { return static_cast<float>(x.v[i]); }); }

#endif

inline Float4 load4(const float* p)
{
    Float4 x;
    std::memcpy(&x, p, sizeof x);
    return x;
}

inline Int4 loadInt4(const int* p)
{
    Int4 x;
    std::memcpy(&x, p, sizeof x);
    return x;
}

inline void store4(float* p, Float4 x) { std::memcpy(p, &x, sizeof x); }

} // namespace ideath::detail
