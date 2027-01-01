// vinylclean — small neural detector. Original work.
#include "nndetect.h"
#include "nn_weights.h"
#include <algorithm>
#include <cstring>

namespace vc {

namespace {
constexpr int kIn = NnDetector::kFeat + NnDetector::kOther;
constexpr int C = nnw::kWidth, K1 = nnw::kFirst, L = nnw::kLayers;

int half() {
    int m = K1 / 2;
    for (int l = 0; l < L; ++l) m += nnw::kDilation[l];
    return m;
}
// y[0..n) += w · x[0..n)
inline void axpy(float* __restrict y, const float* __restrict x, float w, int n) {
    for (int i = 0; i < n; ++i) y[i] += w * x[i];
}
// y[0..n) += Σ w[k] · x[k][0..n), 12 terms read together: far fewer trips to the memory.
// Each y depends only on its own x, in a fixed order: the wider registers of recent
// processors (AVX2, without fused multiply-add) give exactly the same numbers.
#if defined(__GNUC__)
#define VC_INLINE inline __attribute__((always_inline))
#else
#define VC_INLINE inline
#endif
VC_INLINE void twelve(float* __restrict y, const float* const* x, const float* w, int n) {
    const float *a0 = x[0], *a1 = x[1], *a2 = x[2], *a3 = x[3], *a4 = x[4], *a5 = x[5];
    const float *a6 = x[6], *a7 = x[7], *a8 = x[8], *a9 = x[9], *a10 = x[10], *a11 = x[11];
    const float w0 = w[0], w1 = w[1], w2 = w[2], w3 = w[3], w4 = w[4], w5 = w[5];
    const float w6 = w[6], w7 = w[7], w8 = w[8], w9 = w[9], w10 = w[10], w11 = w[11];
    for (int t = 0; t < n; ++t)
        y[t] += ((w0 * a0[t] + w1 * a1[t] + w2 * a2[t]) + (w3 * a3[t] + w4 * a4[t] + w5 * a5[t])) +
                ((w6 * a6[t] + w7 * a7[t] + w8 * a8[t]) + (w9 * a9[t] + w10 * a10[t] + w11 * a11[t]));
}
void twelveAny(float* y, const float* const* x, const float* w, int n) { twelve(y, x, w, n); }
using Twelve = void (*)(float*, const float* const*, const float*, int);
#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
__attribute__((target("avx2"))) void twelveAvx2(float* y, const float* const* x, const float* w, int n) { twelve(y, x, w, n); }
Twelve best() { __builtin_cpu_init(); return __builtin_cpu_supports("avx2") ? twelveAvx2 : twelveAny; }
#else
Twelve best() { return twelveAny; }
#endif
const Twelve kTwelve = best();
static_assert(C % 4 == 0, "the layers are computed 4 channels at a time");
} // namespace

int NnDetector::margin() { return half(); }

void NnDetector::run(const float* const* own, const float* const* other, int n, float* logit, float* logv) {
    // Worked as a stream, by short stretches that fit in the processor cache: each
    // layer keeps the last 2·d values it received, so nothing is computed twice.
    constexpr int kStep = 512;
    const int M = half();
    const int W1 = K1 - 1 + kStep;
    in_.assign(size_t(kIn) * W1, 0.f);
    t_.resize(size_t(C) * kStep);
    out_.resize(size_t(C) * kStep);
    size_t need = 0;
    for (int l = 0; l < L; ++l) need += size_t(C) * (2 * nnw::kDilation[l] + kStep);
    h_.assign(need, 0.f);
    // Input position a (outside [0, n): 0) gives output position a − M.
    for (int a = -M; a < n + M; a += kStep) {
        const int m = std::min(kStep, n + M - a);
        const float* w = nnw::kWeights;
        // First layer.
        for (int o = 0; o < C; ++o) std::fill_n(&out_[size_t(o) * kStep], m, 0.f);
        for (int i = 0; i < kIn; ++i) {
            const float* src = i < kFeat ? own[i] : other[i - kFeat];
            float* x = &in_[size_t(i) * W1];
            for (int t = 0; t < m; ++t) { const int q = a + t; x[K1 - 1 + t] = (q >= 0 && q < n) ? src[q] : 0.f; }
            for (int o = 0; o < C; ++o)
                for (int k = 0; k < K1; ++k) axpy(&out_[size_t(o) * kStep], x + k, w[(o * kIn + i) * K1 + k], m);
            std::memmove(x, x + m, sizeof(float) * (K1 - 1));
        }
        w += C * kIn * K1;
        for (int o = 0; o < C; ++o) {
            float* y = &out_[size_t(o) * kStep];
            for (int t = 0; t < m; ++t) y[t] = std::max(0.f, y[t] + w[o]);
        }
        w += C;
        // Dilated residual layers.
        float* buf = h_.data();
        for (int l = 0; l < L; ++l) {
            const int d = nnw::kDilation[l], Wl = 2 * d + kStep;
            for (int i = 0; i < C; ++i) std::memcpy(buf + size_t(i) * Wl + 2 * d, &out_[size_t(i) * kStep], sizeof(float) * size_t(m));
            for (int o = 0; o < C; ++o) {
                float* __restrict y = &t_[size_t(o) * kStep];
                std::fill_n(y, m, w[C * C * 3 + o]);
                for (int i = 0; i < C; i += 4) {
                    const float* x[12];
                    for (int k = 0; k < 12; ++k) x[k] = buf + size_t(i + k / 3) * Wl + (k % 3) * d;
                    kTwelve(y, x, &w[(o * C + i) * 3], m);
                }
            }
            for (int o = 0; o < C; ++o) {
                float* __restrict y = &out_[size_t(o) * kStep];
                const float* __restrict x = buf + size_t(o) * Wl + d;
                const float* __restrict v = &t_[size_t(o) * kStep];
                for (int t = 0; t < m; ++t) y[t] = x[t] + std::max(0.f, v[t]);
            }
            for (int i = 0; i < C; ++i) std::memmove(buf + size_t(i) * Wl, buf + size_t(i) * Wl + m, sizeof(float) * size_t(2 * d));
            buf += size_t(C) * Wl;
            w += C * C * 3 + C;
        }
        // Output: positions a − M + [0, m), of which those in [0, n) are wanted.
        const int p0 = a - M, t0 = std::max(0, -p0), t1 = std::min(m, n - p0);
        for (int o = 0; o < 2; ++o) {
            if (t1 > t0) {
                float* y = (o ? logv : logit) + p0;
                std::fill(y + t0, y + t1, w[C]);
                for (int i = 0; i < C; ++i) axpy(y + t0, &out_[size_t(i) * kStep + t0], w[i], t1 - t0);
            }
            w += C + 1;
        }
    }
}

} // namespace vc
