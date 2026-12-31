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
                for (int i = 0; i < C; ++i) {
                    const float* __restrict x = buf + size_t(i) * Wl;
                    const float* c = &w[(o * C + i) * 3];
                    const float c0 = c[0], c1 = c[1], c2 = c[2];
                    for (int t = 0; t < m; ++t) y[t] += c0 * x[t] + c1 * x[t + d] + c2 * x[t + 2 * d];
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
