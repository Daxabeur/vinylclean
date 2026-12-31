// vinylclean — LSAR interpolation. Original work.
//
// Notation: e[n] = sum_{k=0..p} c_k x[n-k]. We look for the unknowns u
// (positions start..start+len-1) minimizing sum_n e[n]^2. The equations that
// involve at least one unknown are n = start .. start+len+p-1.
// The normal system is  T u = b  with T[i][j] = Rc(|i-j|) (Toeplitz, band p)
// where Rc(m) = sum_k c_k c_{k+m}, and b_i = - sum_j c_j ek[i+j], ek being the
// error computed with the unknowns replaced by 0.
#include "lsar.h"
#include "vc_util.h"
#include <cmath>
#include <algorithm>

namespace vc {

void LsarInterpolator::prepare(int maxGap, int maxOrder) {
    maxGap_ = maxGap;
    maxOrder_ = maxOrder;
    rc_.assign(maxOrder + 1, 0.0);
    xt_.assign(maxGap + 2 * maxOrder, 0.0);
    ek_.assign(maxGap + maxOrder, 0.0);
    b_.assign(maxGap, 0.0);
    b0_.assign(maxGap, 0.0);
    cr_.assign(maxOrder + 1, 0.0);
    chol_.assign(static_cast<size_t>(maxGap) * (maxOrder + 1), 0.0);
    inv_.assign(chol_.size(), 0.0);
}

bool LsarInterpolator::solve(float* x, int start, int len, const double* c, int p) {
    return solve(x, start, len, c, p, nullptr, 0.0);
}

bool LsarInterpolator::solve(float* x, int start, int len, const double* c, int p, const float* prior, double lambda) {
    return solveImpl(x, start, len, c, p, prior, lambda, nullptr);
}

bool LsarInterpolator::solveWeighted(float* x, int start, int len, const double* c, int p, const float* prior, const double* lam) {
    return solveImpl(x, start, len, c, p, prior, 0.0, lam);
}

bool LsarInterpolator::solveImpl(float* x, int start, int len, const double* c, int p, const float* prior, double lambda, const double* lam) {
    return prepareGap(x, start, len, c, p) && solveGap(x, start, prior, lam, lambda);
}

double LsarInterpolator::cost(int len, int p, int n, bool posterior) {
    const double L = len, P = p, m = std::min(L, P);
    const double chol = m * m * m / 6.0 + (L - m) * P * P / 2.0 + 2.0 * L * m;
    return 0.5 * P * P + (2.0 * L + P) * (P + 1.0) + n * chol * (posterior ? 3.0 : 1.0);
}

bool LsarInterpolator::prepareGap(const float* x, int start, int len, const double* c, int p) {
    if (len <= 0 || len > maxGap_ || p < 0 || p > maxOrder_) return false;
    len_ = len;
    p_ = p;

    // 1) Autocorrelation of the error filter.
    for (int m = 0; m <= p; ++m) rc_[m] = dot(c, c + m, p + 1 - m);
    for (int k = 0; k <= p; ++k) cr_[k] = c[p - k];

    // 2) Context: p samples before, the gap (set to 0), p after.
    for (int j = 0; j < len + 2 * p; ++j) {
        const int idx = start - p + j;
        const bool inGap = (idx >= start && idx < start + len);
        xt_[j] = inGap ? 0.0 : static_cast<double>(x[idx]);
    }

    // 3) Prediction error due to the known samples only.
    for (int i = 0; i < len + p; ++i) ek_[i] = dot(cr_.data(), &xt_[i], p + 1);

    // 4) Right-hand side.
    for (int i = 0; i < len; ++i) b0_[i] = -dot(c, &ek_[i], p + 1);
    return true;
}

bool LsarInterpolator::solveGap(float* x, int start, const float* prior, const double* lam, double lambda) {
    const int len = len_, p = p_, w = p + 1;
    for (int i = 0; i < len; ++i) b_[i] = b0_[i] + (prior ? (lam ? lam[i] : lambda) * prior[i] : 0.0);

    // 5) Banded Cholesky: T = L L^T. Row i of the band: chol_[i*w + p − (i − k)] = L[i][k].
    const double diagLoad = rc_[0] * 1e-9 + 1e-30;
    for (int i = 0; i < len; ++i) {
        double* li = &chol_[size_t(i) * w];
        const int j0 = std::max(0, i - p);
        for (int j = j0; j < i; ++j) {
            const double* lj = &chol_[size_t(j) * w];   // (its row starts at or before j0)
            li[p - i + j] = (rc_[i - j] - dot(li + (p - i + j0), lj + (p - j + j0), j - j0)) / lj[p];
        }
        const double* r = li + (p - i + j0);
        const double s = rc_[0] + diagLoad + (prior ? (lam ? lam[i] : lambda) : 0.0) - dot(r, r, i - j0);
        if (!(s > 0.0)) return false;  // should never happen
        li[p] = std::sqrt(s);
    }

    // 6) Forward substitution: L z = b (z stored in b_).
    for (int i = 0; i < len; ++i) {
        const double* li = &chol_[size_t(i) * w];
        const int k0 = std::max(0, i - p);
        b_[i] = (b_[i] - dot(li + (p - i + k0), &b_[k0], i - k0)) / li[p];
    }
    // 7) Back substitution: L^T u = z.
    for (int i = len - 1; i >= 0; --i) {
        const double* li = &chol_[size_t(i) * w];
        const int k0 = std::max(0, i - p);
        const double u = b_[i] /= li[p];
        const double* r = li + (p - i);
        for (int k = k0; k < i; ++k) b_[k] -= r[k] * u;
    }

    for (int i = 0; i < len; ++i) {
        const double v = b_[i];
        if (!std::isfinite(v)) return false;
    }
    for (int i = 0; i < len; ++i) x[start + i] = static_cast<float>(b_[i]);
    return true;
}

// Takahashi recursion: the entries of the inverse inside the band only need
// entries inside the band.
void LsarInterpolator::inverseDiag(int len, int p, double* out) {
    const int w = p + 1;
    // inv_[i*w + d] = Z[i][i+d]
    for (int i = len - 1; i >= 0; --i) {
        const double lii = chol_[size_t(i) * w + p];
        const int kEnd = std::min(len - 1, i + p);
        for (int j = kEnd; j >= i; --j) {
            double s = 0.0;
            for (int k = i + 1; k <= kEnd; ++k) {
                const int a = std::min(k, j), b = std::max(k, j);
                s += chol_[size_t(k) * w + (p - k + i)] * inv_[a * w + (b - a)];
            }
            inv_[size_t(i) * w + (j - i)] = ((i == j ? 1.0 / lii : 0.0) - s) / lii;
        }
        out[i] = inv_[i * w];
    }
}

} // namespace vc
