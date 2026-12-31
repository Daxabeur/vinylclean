// vinylclean — close look at each suspect of the real-time detector. Original work.
#include "closelook.h"
#include "closelook_weights.h"
#include <algorithm>

namespace vc {

namespace {
constexpr int C = lkw::kWidth, K1 = lkw::kFirst, L = lkw::kLayers;
}

int CloseLook::margin() {
    int m = K1 / 2;
    for (int l = 0; l < L; ++l) m += lkw::kDilation[l];
    return m;
}

double CloseLook::cost(int n) {
    int len = n + 2 * margin() - (K1 - 1);
    double c = double(len) * C * kFeat * K1;
    for (int l = 0; l < L; ++l) { len -= 2 * lkw::kDilation[l]; c += double(len) * C * C * 3; }
    return c;
}

void CloseLook::prepare(int maxLen) {
    W_ = maxLen;
    h_.assign(size_t(C) * W_, 0.f);
    t_.assign(size_t(C) * W_, 0.f);
}

void CloseLook::run(const float* x, int stride, int n, bool crackle, float* logit, float* logv) {
    const float* w = crackle ? lkw::kCrackle : lkw::kClick;
    const int len = n + 2 * margin();
    int lo = K1 / 2;
    // First layer.
    {
        const int m = len - 2 * lo;
        const float* bias = w + C * kFeat * K1;
        for (int o = 0; o < C; ++o) {
            float* __restrict y = &h_[size_t(o) * W_ + lo];
            std::fill_n(y, m, bias[o]);
            for (int i = 0; i < kFeat; ++i) {
                const float* __restrict s = x + size_t(i) * stride;
                const float* c = &w[(o * kFeat + i) * K1];
                static_assert(K1 == 5, "first filter: 5 values");
                for (int t = 0; t < m; ++t) y[t] += c[0] * s[t] + c[1] * s[t + 1] + c[2] * s[t + 2] + c[3] * s[t + 3] + c[4] * s[t + 4];
            }
            for (int t = 0; t < m; ++t) y[t] = std::max(0.f, y[t]);
        }
        w += C * kFeat * K1 + C;
    }
    // Dilated residual layers.
    for (int l = 0; l < L; ++l) {
        const int d = lkw::kDilation[l];
        lo += d;
        const int m = len - 2 * lo;
        for (int o = 0; o < C; ++o) {
            float* __restrict y = &t_[size_t(o) * W_ + lo];
            std::fill_n(y, m, w[C * C * 3 + o]);
            for (int i = 0; i < C; ++i) {
                const float* __restrict s = &h_[size_t(i) * W_ + lo - d];
                const float* c = &w[(o * C + i) * 3];
                const float c0 = c[0], c1 = c[1], c2 = c[2];
                for (int t = 0; t < m; ++t) y[t] += c0 * s[t] + c1 * s[t + d] + c2 * s[t + 2 * d];
            }
        }
        for (int o = 0; o < C; ++o) {
            float* __restrict h = &h_[size_t(o) * W_ + lo];
            const float* __restrict y = &t_[size_t(o) * W_ + lo];
            for (int t = 0; t < m; ++t) h[t] += std::max(0.f, y[t]);
        }
        w += C * C * 3 + C;
    }
    // Output.
    for (int o = 0; o < 2; ++o) {
        float* __restrict y = o ? logv : logit;
        std::fill_n(y, n, w[C]);
        for (int i = 0; i < C; ++i) {
            const float* __restrict s = &h_[size_t(i) * W_ + lo];
            for (int t = 0; t < n; ++t) y[t] += w[i] * s[t];
        }
        w += C + 1;
    }
}

} // namespace vc
