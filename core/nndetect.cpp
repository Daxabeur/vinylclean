// vinylclean — small neural detector. Original work.
#include "nndetect.h"
#include "nn_weights.h"
#include <algorithm>
#include <cstring>

namespace vc {

namespace {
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
    // Worked by stretches small enough for the processor cache.
    constexpr int kStep = 1024;
    const int M = half();
    const int W = kStep + 2 * M;
    h_.resize(size_t(C) * W);
    t_.resize(size_t(C) * W);
    std::vector<float> in;
    in.resize(size_t(W));
    for (int s0 = 0; s0 < n; s0 += kStep) {
        const int s1 = std::min(n, s0 + kStep), a = s0 - M, len = s1 - s0 + 2 * M;
        const float* w = nnw::kWeights;
        // First layer.
        for (int o = 0; o < C; ++o) std::fill_n(&h_[size_t(o) * W], len, 0.f);
        for (int i = 0; i < 2 * kFeat; ++i) {
            const float* src = i < kFeat ? own[i] : other[i - kFeat];
            for (int t = 0; t < len; ++t) { const int q = a + t; in[size_t(t)] = (q >= 0 && q < n) ? src[q] : 0.f; }
            for (int o = 0; o < C; ++o)
                for (int k = 0; k < K1; ++k)
                    axpy(&h_[size_t(o) * W + K1 / 2], in.data() + k, w[(o * 2 * kFeat + i) * K1 + k], len - K1 + 1);
        }
        w += C * 2 * kFeat * K1;
        for (int o = 0; o < C; ++o) {
            float* h = &h_[size_t(o) * W];
            for (int t = 0; t < len; ++t) h[t] = std::max(0.f, h[t] + w[o]);
        }
        w += C;
        // Dilated residual layers.
        int lo = K1 / 2;
        for (int l = 0; l < L; ++l) {
            const int d = nnw::kDilation[l];
            lo += d;
            const int m = len - 2 * lo;
            for (int o = 0; o < C; ++o) {
                float* y = &t_[size_t(o) * W + lo];
                std::fill_n(y, m, w[C * C * 3 + o]);
                for (int i = 0; i < C; ++i) {
                    const float* x = &h_[size_t(i) * W + lo];
                    const float* c = &w[(o * C + i) * 3];
                    const float c0 = c[0], c1 = c[1], c2 = c[2];
                    const float* __restrict xm = x - d;
                    const float* __restrict xp = x + d;
                    float* __restrict yy = y;
                    for (int t = 0; t < m; ++t) yy[t] += c0 * xm[t] + c1 * x[t] + c2 * xp[t];
                }
            }
            for (int o = 0; o < C; ++o) {
                float* h = &h_[size_t(o) * W + lo];
                const float* y = &t_[size_t(o) * W + lo];
                for (int t = 0; t < m; ++t) h[t] += std::max(0.f, y[t]);
            }
            w += C * C * 3 + C;
        }
        // Output.
        for (int o = 0; o < 2; ++o) {
            float* y = (o ? logv : logit) + s0;
            std::fill_n(y, s1 - s0, w[C]);
            for (int i = 0; i < C; ++i) axpy(y, &h_[size_t(i) * W + M], w[i], s1 - s0);
            w += C + 1;
        }
    }
}

} // namespace vc
