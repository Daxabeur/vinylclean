// vinylclean — evidence that an event is a defect of the disc. Original work.
#include "evidence.h"
#include "evidence_weights.h"
#include "ar.h"
#include "vc_util.h"
#include <algorithm>
#include <cmath>

namespace vc {

namespace {
inline float lg(double v) { return float(std::log(std::max(v, 1e-12))); }
}

void Evidence::prepare(double fs) {
    fs_ = fs;
    const double r = fs / 48000.0;
    p_ = fs > 60000 ? 32 : 24;
    w_ = roundi(480 * r);
    left_ = roundi(2400 * r);
    right_ = w_;
    g1_ = roundi(48 * r);
    hw_ = std::max(8, roundi(20 * r));
    lagMin_ = std::max(12, roundi(24 * r));
    twin_ = std::max(8, roundi(24 * r));
    const size_t cap = size_t(left_ + right_ + roundi(12e-3 * fs) + 4 * p_ + 16);
    for (auto* v : {&xw_, &ef_, &g_, &go_, &abs_, &d2_}) v->assign(cap, 0.f);
    d2_.assign(2 * cap, 0.f);
    cum_.assign(cap + 1, 0.0);
    cf_.assign(size_t(p_ + 1), 0.f);
    cr_.assign(size_t(p_ + 1), 0.f);
    r_.assign(size_t(p_ + 1), 0.0);
    a_.assign(size_t(p_), 0.0);
    t_.assign(size_t(p_), 0.0);
    c_.assign(size_t(p_ + 1), 0.0);
    maxGap_ = roundi(6e-3 * fs);
    fix_.assign(size_t(maxGap_ + 4 * p_ + 8), 0.f);
    lsar_.prepare(maxGap_, p_);
}

// Two-sided error (matched filter) of x over [a0 + p, a1 − p), stored from g[0];
// model of the surroundings, the event being replaced by a straight line.
void Evidence::errors(const float* x, int a0, int a1, int s, int e, std::vector<float>& g) {
    const int n = a1 - a0;
    const int q0 = std::max(a0 + 1, s - 3), q1 = std::min(a1 - 2, e + 3);
    const float y0 = x[q0 - 1], y1 = x[q1];
    const float w = 3.14159265f / float(n);
    for (int i = 0; i < n; ++i) {
        const int t = a0 + i;
        const float v = (t >= q0 && t < q1) ? y0 + (y1 - y0) * float(t - q0 + 1) / float(q1 - q0 + 1) : x[t];
        const float h = std::sin(w * (float(i) + 0.5f));
        xw_[size_t(i)] = v * h;
    }
    autocorrelation(xw_.data(), n, p_, r_.data());
    r_[0] = r_[0] * (1 + 1e-7) + 1e-11 * n;
    levinson(r_.data(), p_, a_.data(), t_.data());
    cf_[0] = cr_[size_t(p_)] = 1.f;
    for (int k = 0; k < p_; ++k) { cf_[size_t(k + 1)] = float(-a_[size_t(k)]); cr_[size_t(p_ - 1 - k)] = float(-a_[size_t(k)]); }
    const int m = n - p_;
    for (int i = 0; i < m; ++i) ef_[size_t(i)] = dot(cr_.data(), x + a0 + i, p_ + 1);
    for (int i = 0; i < m - p_; ++i) g[size_t(i)] = dot(cf_.data(), &ef_[size_t(i)], p_ + 1);
}

bool Evidence::measure(const float* own, const float* other, int n, int s, int e, float* f, bool quick) {
    const int a0 = std::max(0, s - w_), a1 = std::min(n, e + w_);
    if (e <= s || s - a0 < w_ * 3 / 4 || a1 - e < w_ / 2 || size_t(a1 - a0) > xw_.size()) return false;
    errors(own, a0, a1, s, e, g_);
    const int o = a0 + p_, m = a1 - p_ - o;      // g_[i] ↔ sample o + i
    const int es = s - o, ee = e - o;            // the event in g_
    int pk = es;
    for (int i = std::max(0, es - 1); i < std::min(m, ee + 1); ++i) if (std::fabs(g_[size_t(i)]) > std::fabs(g_[size_t(pk)])) pk = i;
    const float P = std::fabs(g_[size_t(pk)]);
    const int b1 = es - g1_ / 2, c0 = ee + g1_ / 2;   // before: [0, b1), after: [c0, m)
    if (b1 < 64 || m - c0 < 64) return false;
    auto med = [&](const std::vector<float>& g, int i0, int i1, float q) {
        const int k = i1 - i0;
        for (int i = 0; i < k; ++i) abs_[size_t(i)] = std::fabs(g[size_t(i0 + i)]);
        const int at = std::min(k - 1, int(q * float(k)));
        std::nth_element(abs_.begin(), abs_.begin() + at, abs_.begin() + k);
        return abs_[size_t(at)];
    };
    const float sB = 1.4826f * med(g_, 0, b1, 0.5f), sA = 1.4826f * med(g_, c0, m, 0.5f);
    const float qB = med(g_, 0, b1, 0.95f), qA = med(g_, c0, m, 0.95f);
    if (!(P > 1e-6f) || !(std::max(sA, sB) > 1e-9f)) return false;
    float mx = 0.f;
    int many = 0;
    double eB = 0, eA = 0;
    const int w4 = 4 * g1_;
    for (int i = 0; i < b1; ++i) { const float v = std::fabs(g_[size_t(i)]); mx = std::max(mx, v); many += v > 0.3f * P; if (i >= b1 - w4) eB += double(v) * v; }
    for (int i = c0; i < m; ++i) { const float v = std::fabs(g_[size_t(i)]); mx = std::max(mx, v); many += v > 0.3f * P; if (i < c0 + w4) eA += double(v) * v; }
    const int kB = std::min(b1, w4), kA = std::min(m - c0, w4);
    f[0] = lg(P / std::max(sA, sB));
    f[1] = lg(P / std::max(1e-12f, std::min(sA, sB)));
    f[2] = lg(P / std::max(mx, 1e-12f));
    f[3] = lg(P / std::max({qA, qB, 1e-12f}));
    f[4] = 0.5f * (lg(eA / kA) - lg(eB / kB));
    // Hardly above its surroundings: never a certain defect, no need to go on.
    if (quick && (f[0] < 2.6f || f[3] < 1.f)) return false;
    // The sound itself, before and after: level, and level of its slope.
    double xB = 0, xA = 0, dB = 0, dA = 0;
    for (int i = std::max(1, s - g1_ / 2 - w4); i < s - g1_ / 2; ++i) { xB += double(own[i]) * own[i]; const double d = double(own[i]) - own[i - 1]; dB += d * d; }
    const int zA = std::min(n, e + g1_ / 2 + w4);
    for (int i = e + g1_ / 2; i < zA; ++i) { xA += double(own[i]) * own[i]; const double d = double(own[i]) - own[i - 1]; dA += d * d; }
    const double nA = std::max(1, zA - e - g1_ / 2);
    xB /= w4; dB /= w4; xA /= nA; dA /= nA;
    f[5] = 0.5f * (lg(dA) - lg(dB));
    f[6] = 0.5f * (lg(xA) - lg(xB));
    const float y0 = own[std::max(0, s - 1)], y1 = own[std::min(n - 1, e)];
    float bump = 0.f;
    for (int i = s; i < e; ++i) bump = std::max(bump, std::fabs(own[i] - (y0 + (y1 - y0) * float(i - s + 1) / float(e - s + 1))));
    f[7] = lg(bump / std::sqrt(std::max({xA, xB, 1e-16})));
    f[8] = lg(double(e - s) / fs_ * 1000.0);
    // Does it leave a step behind (edge of a synthetic wave)? Straight lines
    // through what precedes and what follows, compared at the event.
    {
        const int q = std::max(6, roundi(8 * fs_ / 48000.0));
        const double mid = 0.5 * (s + e - 1);
        auto line = [&](int from) {
            double sx = 0, sy = 0, sxx = 0, sxy = 0;
            int k = 0;
            for (int i = from; i < from + q; ++i) if (i >= 0 && i < n) { const double u = i - mid; sx += u; sy += own[i]; sxx += u * u; sxy += u * own[i]; ++k; }
            const double det = k * sxx - sx * sx;
            return det > 0 ? (sy * sxx - sx * sxy) / det : 0.0;
        };
        const double b_ = line(s - q), c_ = line(e);
        double far = 0;
        for (int i = s; i < e; ++i) far = std::max(far, std::fabs(own[i] - 0.5 * (b_ + c_)));
        f[18] = lg(std::fabs(c_ - b_) / std::max(far, 1e-12) + 0.01);
    }
    // Take it out (autoregressive interpolation): is what remains ordinary?
    f[19] = 3.f;
    if (const int gs = s - 1, L = e - s + 2; L <= maxGap_ && gs - 2 * p_ >= 0 && e + 1 + 2 * p_ <= n) {
        c_[0] = 1.0;
        for (int k = 0; k < p_; ++k) c_[size_t(k + 1)] = -a_[size_t(k)];
        const int N = L + 4 * p_, x0 = gs - 2 * p_;
        std::copy_n(own + x0, N, fix_.data());
        if (lsar_.solve(fix_.data(), 2 * p_, L, c_.data(), p_)) {
            float top = 0.f;
            for (int i = p_; i < N; ++i) top = std::max(top, std::fabs(dot(cr_.data(), &fix_[size_t(i - p_)], p_ + 1)));
            // median of the prediction error around
            const int q = std::min(b1, 256);
            for (int i = 0; i < q; ++i) abs_[size_t(i)] = std::fabs(ef_[size_t(b1 - q + i)]);
            for (int i = 0; i < q && c0 + p_ + i < m; ++i) abs_[size_t(i)] = std::max(abs_[size_t(i)], std::fabs(ef_[size_t(c0 + p_ + i)]));
            std::nth_element(abs_.begin(), abs_.begin() + q / 2, abs_.begin() + q);
            f[19] = lg(top / std::max(abs_[size_t(q / 2)], 1e-9f));
        }
    }
    // The other channel at the same instant.
    f[9] = f[10] = f[11] = f[16] = f[20] = 0.f;
    if (other) {
        errors(other, a0, a1, s, e, go_);
        const float so = std::max({1.4826f * med(go_, 0, b1, 0.5f), 1.4826f * med(go_, c0, m, 0.5f), 1e-9f});
        const int h = hw_ / 2;
        float po = 0.f;
        const int u0 = std::max(h, pk - twin_), u1 = std::min(m - h - 1, pk + twin_);
        double xx = 1e-30, z0 = 0, best = 0;
        for (int q = -h; q <= h; ++q) { const float v = g_[size_t(std::clamp(pk + q, 0, m - 1))]; xx += double(v) * v; }
        for (int u = u0; u <= u1; ++u) {
            po = std::max(po, std::fabs(go_[size_t(u)]));
            double xy = 0, yy = 1e-30;
            for (int q = -h; q <= h; ++q) { const double a = g_[size_t(std::clamp(pk + q, 0, m - 1))], b = go_[size_t(u + q)]; xy += a * b; yy += b * b; }
            const double c = xy / std::sqrt(xx * yy);
            if (u == pk) z0 = c;
            if (std::fabs(c) > std::fabs(best)) best = c;
        }
        f[9] = float(best);
        f[10] = lg(std::max(po / so, 0.1f));
        f[11] = float(z0);
        f[20] = lg(po / P + 0.01f);
        double ab = 0, aa = 1e-30, bb = 1e-30;
        for (int i = 0; i < b1; ++i) { ab += double(g_[size_t(i)]) * go_[size_t(i)]; aa += double(g_[size_t(i)]) * g_[size_t(i)]; bb += double(go_[size_t(i)]) * go_[size_t(i)]; }
        f[16] = float(ab / std::sqrt(aa * bb));
    }
    f[12] = 0.f;
    f[13] = 0.45f;
    pk_ = o + pk;
    f[14] = 0.25f * lg(P / 1e-4f);
    f[15] = 0.25f * lg(std::max(sA, sB) / 1e-4f);
    f[17] = std::log1p(float(many));
    for (int i = 0; i < kFeat; ++i) if (!std::isfinite(f[i])) return false;
    return true;
}

// Does it come back? Similarity of the curvature around the event with what
// comes before and after, for each delay, over both channels at once (a sound
// that repeats keeps its place in the stereo image; clicks do not).
void Evidence::comesBack(const float* own, const float* other, int n, int e, float* f) {
    f[12] = f[13] = 0.f;
    {
        const int c = pk_, h = hw_;
        const int l0 = std::max(1, c - left_), l1 = std::min(n - 1, e + right_);
        const int W = l1 - l0, cc = c - l0, nc = other ? 2 : 1;
        for (int ch = 0; ch < nc; ++ch) {
            const float* x = ch ? other : own;
            float* d = &d2_[size_t(ch) * (d2_.size() / 2)];
            for (int i = l0; i < l1; ++i) d[i - l0] = x[i + 1] - 2.f * x[i] + x[i - 1];
        }
        const float* D[2] = {d2_.data(), &d2_[d2_.size() / 2]};
        if (cc - h >= 0 && cc + h < W) {
            const int len = 2 * h + 1;
            float ee0 = 0.f;
            cum_[0] = 0.0;
            for (int i = 0; i < W; ++i) cum_[size_t(i + 1)] = cum_[size_t(i)] + double(D[0][i]) * D[0][i] + (nc == 2 ? double(D[1][i]) * D[1][i] : 0.0);
            for (int ch = 0; ch < nc; ++ch) ee0 += dot(D[ch] + cc - h, D[ch] + cc - h, len);
            auto sim = [&](int lag) {
                const int b = cc - h + lag;
                if (b < 0 || b + len > W) return 0.f;
                // (a twin must also be of a comparable strength)
                const float yy = float(cum_[size_t(b + len)] - cum_[size_t(b)]);
                if (yy < 0.09f * ee0 || yy > 11.f * ee0) return 0.f;
                float xy = 0.f;
                for (int ch = 0; ch < nc; ++ch) xy += dot(D[ch] + cc - h, D[ch] + b, len);
                if (xy <= 0.f) return 0.f;
                return xy / std::sqrt(ee0 * yy + 1e-30f);
            };
            const int far = std::min(W - cc - h - 1, cc - h);
            float two = 0.f, one = 0.f;
            for (int lag = lagMin_; lag <= cc - h; ++lag) {
                const float a = sim(-lag);
                one = std::max(one, a);
                if (lag <= far && a > two) two = std::max(two, std::min(a, std::max({sim(lag - 1), sim(lag), sim(lag + 1)})));
            }
            for (int lag = lagMin_; lag <= W - cc - h - 1; ++lag) one = std::max(one, sim(lag));
            f[12] = two;
            f[13] = one;
        }
    }
}

bool Evidence::isDefect(const float* own, const float* other, int n, int s, int e, float margin) {
    float f[kFeat];
    if (!measure(own, other, n, s, e, f, true)) return false;
    // The search for a repetition is long: only when the rest speaks for a
    // defect (it can only lower the score by a wide margin).
    if (score(f) <= margin - 1.2f) return false;
    comesBack(own, other, n, e, f);
    return score(f) > margin;
}

float Evidence::raw(const float* f) const {
    const float* w = evw::kWeights;
    float out = w[evw::kHidden * (kFeat + 1) + evw::kHidden];
    for (int h = 0; h < evw::kHidden; ++h) {
        const float* r = w + h * (kFeat + 1);
        float v = r[kFeat];
        for (int i = 0; i < kFeat; ++i) v += r[i] * std::clamp(f[i], -12.f, 12.f);
        out += w[evw::kHidden * (kFeat + 1) + h] * std::tanh(v);
    }
    return out;
}

float Evidence::score(const float* f) const {
    // Exactly the same thing in both channels (or its exact opposite): made by
    // a mixing desk, not by a scratch.
    if (std::fabs(f[9]) > 0.95f) return -1.f;
    return raw(f) - evw::kThreshold;
}

} // namespace vc
