// vinylclean — "Maximum quality" cleaning. Original work (clean-room).
//
// 1. The real-time chain is run on the whole file: its detections (with all its
//    musical protections) are the starting point.
// 2. Several passes over each channel, in blocks of ≈ 20 ms:
//    - high-order autoregressive models of the CURRENT estimate of the music,
//      one centred on the block, one from what comes before, one from what
//      comes after;
//    - at each sample, the error of an interpolation from the neighbours; a
//      sample is suspect only if all three models find it strange;
//    - for the suspect samples, the music and the strength of the disturbance
//      are estimated together by iterations: weighted least squares (the less
//      disturbed a sample, the closer to the recording it stays).
#include "maxclean.h"
#include "presets.h"
#include "../tools/offline.h"
#include "ar.h"
#include "lsar.h"
#include "nndetect.h"
#include "evidence.h"
#include "vc_util.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>
#ifdef VC_DEV
#include <cstdio>
#include <cstdlib>
#endif

namespace vc {

namespace {

// Settings, tuned on the measurement bench (bench/).
struct Tune {
    int    passes  = 2;
    double order   = 240;     // model order at 48 kHz (also the maximum)
    double blockMs = 20;
    double ctxMs   = 45;      // music used to fit a model
    double k0      = 9.0;     // detection threshold at sensitivity 3, first pass
    double k1      = 7.0;     // … last pass
    double kext    = 3.0;     // extension of a detection
    double beta    = 4.0;     // fidelity to the recording inside a repair
    int    em      = 3;       // iterations of the estimate
    double nu      = 0.2;
    double locMs   = 8;       // window of the local level
    double padMs   = 0.04;
    double quant   = 1.4;     // level floor from the 90 % quantile (spiky music)
    double rep     = 0.6;     // a spike repeated periodically is music
    double onR     = 1.5;     // louder after than before: a note or drum onset
    double onHuge  = 30;      // … unless the detection is that strong
    double onMs    = 5;
    double seedK   = 4;       // real-time detections kept if at least this suspicious
    bool   strict  = false;   // maximum protection
    double scale   = 1;       // threshold scale of the chosen sensitivity
    // Neural detector (above 40 kHz; tuned on bench/).
    bool   nn       = true;
    int    nnPasses = 2;
    double on       = 1.39;   // log-odds above which a sample is suspect (probability 0.8)
    double ext      = -0.41;  // … extension of a detection (0.4)
    double evid     = 0.5;    // weight of the second opinion on the event (Evidence)
    double event    = 2.0;    // peak log-odds + weight × opinion needed
    double agree    = 1.6;    // … less when the real-time detector agrees
    double nuV      = 0.5;    // confidence in the predicted strength
    double betaN    = 2.0;    // fidelity to the recording
    int    emN      = 2;      // iterations after the first estimate
};

// One channel. y: recording; s: estimate of the music; flag: suspect samples.
struct Channel {
    std::vector<float> y;
    std::vector<float> s;
    std::vector<unsigned char> seed, flag;
    const Channel* other = nullptr;
    std::vector<float> var;   // expected power of the disturbance (neural detector)
    size_t n = 0;
};

struct Worker {
    Tune t;
    double fs;
    int p, B, C, loc;
    std::vector<float> win, xw;
    std::vector<double> r, a, tmp;
    std::vector<double> c[3];
    std::vector<double> e, d, sig, post;
    std::vector<float> ctx, ctxY;
    std::vector<double> lam;
    std::vector<float> prior, abs_, cfr, cff, ef, gv;
    LsarInterpolator lsar;
    int maxLen;
    const std::atomic<bool>* cancel = nullptr;
    std::function<void()> tick;   // between two blocks (calling thread only)

    void prepare(double fs_, int maxLen_) {
        fs = fs_;
        p = std::clamp(roundi(t.order * std::sqrt(fs / 48000.0) * (fs > 60000 ? 1.4 : 1.0)), 16, int(t.order));
        B = std::max(256, roundi(t.blockMs * 1e-3 * fs));
        C = std::max(4 * p, roundi(t.ctxMs * 1e-3 * fs));
        loc = std::max(64, roundi(t.locMs * 1e-3 * fs));
        maxLen = maxLen_;
        r.assign(p + 1, 0.0); a.assign(p, 0.0); tmp.assign(p, 0.0);
        for (auto& v : c) v.assign(p + 1, 0.0);
        evid.prepare(fs);
        lsar.prepare(maxLen + 4 * p, p);
        lam.assign(maxLen + 4 * p, 0.0);
        prior.assign(lam.size(), 0.f);
        post.assign(lam.size(), 0.0);
    }

    // Model of s over [a0, a1) (clamped), as a prediction-error filter.
    bool model(const Channel& ch, long a0, long a1, std::vector<double>& out) {
        a0 = std::max<long>(a0, 0);
        a1 = std::min<long>(a1, long(ch.n));
        const int N = int(a1 - a0);
        if (N < 3 * p) return false;
        xw.resize(N);
        // Tukey window: flat in the middle, short tapers.
        const int ramp = std::max(8, N / 8);
        for (int i = 0; i < N; ++i) {
            const int m = std::min(i, N - 1 - i);
            const float w = m >= ramp ? 1.f : 0.5f - 0.5f * std::cos(3.14159265f * (m + 0.5f) / ramp);
            xw[i] = ch.s[a0 + i] * w;
        }
        autocorrelation(xw.data(), N, p, r.data());
        r[0] += 1e-12 * N;    // floor ≈ −120 dB
        levinson(r.data(), p, a.data(), tmp.data());
        out[0] = 1.0;
        for (int k = 0; k < p; ++k) out[k + 1] = -a[k];
        return true;
    }

    // Normalized leave-one-out interpolation error of the recording over
    // [b0, b1), neighbours taken from the current estimate. Keeps the smallest.
    void score(const Channel& ch, const std::vector<double>& cf, long b0, long b1, bool first) {
        const long n = long(ch.n);
        const int L = int(b1 - b0);
        const long e0 = b0 - loc - p, e1 = b1 + loc + p;
        e.assign(size_t(e1 - e0 + p), 0.0);
        auto at = [&](long i) { return (i >= 0 && i < n) ? double(ch.s[i]) : 0.0; };
        ctx.resize(size_t(e1 - e0 + 2 * p));
        for (size_t i = 0; i < ctx.size(); ++i) ctx[i] = float(at(e0 - p + long(i)));
        std::vector<float> cfr(p + 1);
        for (int k = 0; k <= p; ++k) cfr[p - k] = float(cf[k]);
        for (size_t i = 0; i < e.size(); ++i) e[i] = double(dot(cfr.data(), ctx.data() + i, p + 1));
        // g[t] = Σ_k c_k e[t+k] ; interpolation error = g / R0
        double R0 = 0;
        for (int k = 0; k <= p; ++k) R0 += cf[k] * cf[k];
        std::vector<float> cff(p + 1);
        for (int k = 0; k <= p; ++k) cff[k] = float(cf[k]);
        std::vector<float> ef(e.begin(), e.end());
        const int M = int(e.size()) - p;
        std::vector<double> g(M);
        for (int i = 0; i < M; ++i) g[i] = double(dot(cff.data(), ef.data() + i, p + 1)) / R0;
        // Robust local level of the interpolation error (the music): medians of |g|
        // over ± loc, on a coarse grid.
        const int step = std::max(16, loc / 4);
        double gAll = 0;
        {
            abs_.resize(L);
            for (int i = 0; i < L; ++i) abs_[i] = float(std::fabs(g[size_t(i + loc + p)]));
            std::nth_element(abs_.begin(), abs_.begin() + L / 2, abs_.end());
            gAll = 1.4826 * abs_[L / 2];
        }
        for (int s0 = 0; s0 < L; s0 += step) {
            const long c0 = loc + p + s0 + step / 2;
            const long w0 = std::max<long>(0, c0 - loc), w1 = std::min<long>(M, c0 + loc);
            abs_.resize(size_t(w1 - w0));
            for (long i = w0; i < w1; ++i) abs_[size_t(i - w0)] = float(std::fabs(g[size_t(i)]));
            std::nth_element(abs_.begin(), abs_.begin() + abs_.size() / 2, abs_.end());
            double sl = std::max({1.4826 * abs_[abs_.size() / 2], 0.7 * gAll, 2e-6});
            // the louder of "just before" and "just after": the start of a sound is not a click
            for (int side = 0; side < 2; ++side) {
                const long q0 = side ? c0 + step / 2 : w0, q1 = side ? w1 : c0 - step / 2;
                if (q1 - q0 < 16) continue;
                abs_.resize(size_t(q1 - q0));
                for (long i = q0; i < q1; ++i) abs_[size_t(i - q0)] = float(std::fabs(g[size_t(i)]));
                std::nth_element(abs_.begin(), abs_.begin() + abs_.size() / 2, abs_.end());
                sl = std::max(sl, 1.4826 * abs_[abs_.size() / 2]);
            }
            {
                const long q0 = std::max<long>(0, c0 - 2 * loc), q1 = std::min<long>(M, c0 + 2 * loc);
                abs_.resize(size_t(q1 - q0));
                for (long i = q0; i < q1; ++i) abs_[size_t(i - q0)] = float(std::fabs(g[size_t(i)]));
                const size_t at_ = std::min(abs_.size() - 1, size_t(0.9 * double(abs_.size())));
                std::nth_element(abs_.begin(), abs_.begin() + at_, abs_.end());
                sl = std::max(sl, t.quant * abs_[at_]);
            }
            for (int i = s0; i < std::min(L, s0 + step); ++i) {
                const long t_ = b0 + i;
                const double z = (t_ >= 0 && t_ < n) ? double(ch.y[t_]) - ch.s[t_] + g[size_t(i + loc + p)] : 0.0;
                const double v = std::fabs(z) / sl;
                if (first || v < d[i]) { d[i] = v; sig[i] = sl; }
            }
        }
    }

    // Leave-one-out interpolation error of the recording over [b0, b1), signed,
    // in units of its robust local level (sl), neighbours from the estimate.
    // fwd (optional): plain prediction error of the recording itself.
    void loo(const Channel& ch, const std::vector<double>& cf, long b0, long b1, float* zOut, float* slOut, float* q90) {
        const long n = long(ch.n);
        const int Lb = int(b1 - b0);
        const long e0 = b0 - loc, e1 = b1 + loc;   // g over [e0, e1)
        const int M = int(e1 - e0);
        ctx.resize(size_t(M + 2 * p));
        for (size_t i = 0; i < ctx.size(); ++i) { const long q = e0 - p + long(i); ctx[i] = (q >= 0 && q < n) ? ch.s[size_t(q)] : 0.f; }
        cfr.resize(size_t(p + 1)); cff.resize(size_t(p + 1));
        double R0 = 0;
        for (int k = 0; k <= p; ++k) { cfr[size_t(p - k)] = float(cf[size_t(k)]); cff[size_t(k)] = float(cf[size_t(k)]); R0 += cf[size_t(k)] * cf[size_t(k)]; }
        ef.resize(size_t(M + p));
        for (int i = 0; i < M + p; ++i) ef[size_t(i)] = dot(cfr.data(), ctx.data() + i, p + 1);
        gv.resize(size_t(M));
        const float inv = float(1.0 / R0);
        for (int i = 0; i < M; ++i) gv[size_t(i)] = dot(cff.data(), ef.data() + i, p + 1) * inv;
        const int step = std::max(16, loc / 2);
        for (int s0 = 0; s0 < Lb; s0 += step) {
            const int c0 = loc + s0 + step / 2, w0 = std::max(0, c0 - loc), w1 = std::min(M, c0 + loc);
            abs_.resize(size_t(w1 - w0));
            for (int i = w0; i < w1; ++i) abs_[size_t(i - w0)] = std::fabs(gv[size_t(i)]);
            const size_t h = abs_.size() / 2;
            std::nth_element(abs_.begin(), abs_.begin() + long(h), abs_.end());
            const float sl = std::max(1.4826f * abs_[h], 2e-6f);
            float q9 = 0;
            if (q90) { const size_t a9 = size_t(0.95 * double(abs_.size())); std::nth_element(abs_.begin(), abs_.begin() + long(a9), abs_.end()); q9 = abs_[a9] / sl; }
            for (int i = s0; i < std::min(Lb, s0 + step); ++i) {
                const long t_ = b0 + i;
                const float d_ = (t_ >= 0 && t_ < n) ? ch.y[size_t(t_)] - ch.s[size_t(t_)] + gv[size_t(i + loc)] : 0.f;
                zOut[i] = d_ / sl;
                if (slOut) slOut[i] = sl;
                if (q90) q90[i] = q9;
            }
        }
    }

    static float squash(float v) { return std::asinh(v); }

    // Inputs of the neural detector for [f0, f1). feat: kFeat arrays.
    void features(const Channel& ch, long f0, long f1, std::vector<float>* feat, std::vector<float>& level) {
        const long n = long(ch.n);
        const size_t N = size_t(f1 - f0);
        for (int k = 0; k < NnDetector::kFeat; ++k) feat[k].assign(N, 0.f);
        level.assign(N, 1.f);
        for (long b0 = f0; b0 < f1; b0 += B) {
            if (tick) tick();
            if (cancel && cancel->load()) return;
            const long b1 = std::min<long>(b0 + B, f1);
            if (b1 <= 0 || b0 >= n) continue;
            const size_t o = size_t(b0 - f0);
            const int Lb = int(b1 - b0);
            if (!model(ch, b0 - C / 2, b1 + C / 2, c[0])) continue;
            loo(ch, c[0], b0, b1, &feat[0][o], &level[o], &feat[7][o]);
            if (model(ch, b0 - C, b0 + B / 4, c[1])) loo(ch, c[1], b0, b1, &feat[1][o], nullptr, nullptr);
            else std::copy_n(&feat[0][o], Lb, &feat[1][o]);
            if (model(ch, b1 - B / 4, b1 + C, c[2])) loo(ch, c[2], b0, b1, &feat[2][o], nullptr, nullptr);
            else std::copy_n(&feat[0][o], Lb, &feat[2][o]);
            // Prediction errors of the recording, forward and backward.
            double R0 = 0;
            for (int k = 0; k <= p; ++k) { cfr[size_t(p - k)] = float(c[0][size_t(k)]); cff[size_t(k)] = float(c[0][size_t(k)]); R0 += c[0][size_t(k)] * c[0][size_t(k)]; }
            const float g = float(1.0 / std::sqrt(R0));   // σe = σ(interpolation) × √R0
            ctxY.resize(size_t(Lb + 2 * p));
            for (size_t i = 0; i < ctxY.size(); ++i) { const long q = b0 - p + long(i); ctxY[i] = (q >= 0 && q < n) ? ch.y[size_t(q)] : 0.f; }
            for (int i = 0; i < Lb; ++i) {
                const size_t q = o + size_t(i);
                const long t_ = b0 + i;
                const float sl = level[q];
                feat[3][q] = squash(dot(cfr.data(), &ctxY[size_t(i)], p + 1) * g / sl);
                feat[4][q] = squash(dot(cff.data(), &ctxY[size_t(i + p)], p + 1) * g / sl);
                feat[5][q] = (t_ >= 0 && t_ < n) ? squash((ch.y[size_t(t_)] - ch.s[size_t(t_)]) / sl) : 0.f;
                const auto yv = [&](long u) { return (u >= 0 && u < n) ? ch.y[size_t(u)] : 0.f; };
                feat[6][q] = squash((yv(t_ + 1) - 2 * yv(t_) + yv(t_ - 1)) / sl);
                feat[7][q] = std::log(feat[7][q] + 1.f);
                feat[8][q] = 0.25f * std::log(sl / 1e-4f);
                for (int k = 0; k < 3; ++k) feat[k][q] = squash(feat[k][q]);
            }
        }
    }

    // A spike that comes back one period before or after, with the same shape,
    // belongs to the music (pitched or rhythmic sound), not to the disc.
    void veto(const Channel& ch, long b0, long b1, double k) {
        const long n = long(ch.n);
        const int L = int(b1 - b0);
        const int minLag = std::max(2, roundi(0.0008 * fs)), maxLag = roundi(0.022 * fs);
        const int h = std::max(8, roundi(0.0004 * fs));
        const long a0 = std::max<long>(0, b0 - maxLag - 2 * h - p), a1 = std::min<long>(n, b1 + maxLag + 2 * h);
        std::vector<float> res(size_t(a1 - a0), 0.f);
        for (long i = std::max<long>(a0, p); i < a1; ++i) {
            double v = 0;
            for (int q = 0; q <= p; ++q) v += c[0][q] * ch.y[i - q];
            res[size_t(i - a0)] = float(v);
        }
        auto at = [&](long i) { return (i >= a0 && i < a1) ? res[size_t(i - a0)] : 0.f; };
        for (int i = 0; i < L; ++i) {
            if (!(d[i] > k)) continue;
            int pk = i, hi = i;
            while (hi + 1 < L && d[hi + 1] > t.kext) ++hi;
            for (int j = i; j <= hi; ++j) if (std::fabs(at(b0 + j)) > std::fabs(at(b0 + pk))) pk = j;
            const long c_ = b0 + pk;
            double e0 = 0;
            for (int q = -h; q <= h; ++q) e0 += double(at(c_ + q)) * at(c_ + q);
            auto corr = [&](long o) {
                double xy = 0, yy = 0;
                for (int q = -h; q <= h; ++q) { const double v = at(o + q); xy += v * at(c_ + q); yy += v * v; }
                if (xy <= 0 || yy < t.rep * t.rep * e0 || yy > e0 / (t.rep * t.rep)) return 0.0;
                return xy / std::sqrt(e0 * yy);
            };
            int found = 0;
            for (int side = -1; side <= 1 && e0 > 0; side += 2) {
                double best = 0;
                int bl = 0;
                for (int lag = minLag; lag <= maxLag; ++lag) {
                    const double v = corr(c_ + side * lag);
                    if (v > best) { best = v; bl = lag; }
                }
                if (best <= t.rep) continue;
                ++found;
                double second = 0;
                for (int j = -2; j <= 2; ++j) second = std::max(second, corr(c_ + side * (2 * bl + j)));
                if (second > t.rep) ++found;
            }
            if (found >= 2) for (int j = i; j <= hi; ++j) d[j] = 0;
            i = hi;
        }
    }

    // The start of a note or of a drum hit: the signal stays strong after it,
    // whereas after a click everything returns to the previous level.
    void onsetVeto(const Channel& ch, long b0, long b1, double k) {
        const long n = long(ch.n);
        const int L = int(b1 - b0);
        const int W = std::max(32, roundi(t.onMs * 1e-3 * fs)), gap = std::max(4, roundi(0.0004 * fs));
        constexpr int q_ = 12;
        const long a0 = std::max<long>(q_, b0 - 2 * W), a1 = std::min<long>(n, b1 + 2 * W + maxLen);
        if (a1 - a0 < 4 * W / 2) return;
        xw.resize(size_t(a1 - a0));
        for (long i = a0; i < a1; ++i) xw[size_t(i - a0)] = ch.s[i];
        double rl[q_ + 1], al[q_], tl[q_];
        autocorrelation(xw.data(), int(a1 - a0), q_, rl);
        rl[0] += 1e-12 * double(a1 - a0);
        levinson(rl, q_, al, tl);
        std::vector<float> res(size_t(a1 - a0), 0.f);
        for (long i = a0; i < a1; ++i) {
            double v = ch.s[i];
            for (int q = 0; q < q_; ++q) v -= al[q] * ch.s[i - q - 1];
            res[size_t(i - a0)] = float(v);
        }
        auto rms = [&](long x0, long x1) {
            x0 = std::max(x0, a0); x1 = std::min(x1, a1);
            if (x1 - x0 < 8) return 0.0;
            double e_ = 0;
            for (long i = x0; i < x1; ++i) e_ += double(res[size_t(i - a0)]) * res[size_t(i - a0)];
            return std::sqrt(e_ / double(x1 - x0));
        };
        for (int i = 0; i < L; ++i) {
            if (!(d[i] > k)) continue;
            int lo = i, hi = i;
            double top = 0;
            while (lo > 0 && d[lo - 1] > t.kext) --lo;
            while (hi + 1 < L && d[hi + 1] > t.kext) ++hi;
            for (int j = lo; j <= hi; ++j) top = std::max(top, d[j]);
            const double pre = rms(b0 + lo - gap - W, b0 + lo - gap), post_ = rms(b0 + hi + 1 + gap, b0 + hi + 1 + gap + W);
            if (post_ > t.onR * std::max(pre, 1e-6) && top < t.onHuge) for (int j = lo; j <= hi; ++j) d[j] = 0;
            i = hi;
        }
    }

    // Finds the suspect samples of the block [b0, b1) with threshold k.
    void detect(Channel& ch, long b0, long b1, double k, bool firstPass) {
        const int L = int(b1 - b0);
        d.assign(L, 0.0);
        sig.assign(L, 0.0);
        bool first = true;
        if (model(ch, b0 - C / 2, b1 + C / 2, c[0])) { score(ch, c[0], b0, b1, first); first = false; }
        {
            if (model(ch, b0 - C, b0 + B / 4, c[1])) { score(ch, c[1], b0, b1, first); first = false; }
            if (model(ch, b1 - B / 4, b1 + C, c[2])) { score(ch, c[2], b0, b1, first); first = false; }
        }
        if (first) return;
        const long n = long(ch.n);
        if (firstPass) {
            // a detection of the real-time chain that this analysis does not
            // find suspicious at all is dropped
            for (long i = b0; i < b1 && i < n;) {
                if (!ch.seed[size_t(i)]) { ++i; continue; }
                long e_ = i;
                double top = 0;
                while (e_ < b1 && e_ < n && ch.seed[size_t(e_)]) { top = std::max(top, d[size_t(e_ - b0)]); ++e_; }
                if (top < t.seedK) for (long j = i; j < e_; ++j) { ch.flag[size_t(j)] = 0; ch.s[size_t(j)] = ch.y[j]; }
                i = e_;
            }
        }
        if (t.rep > 0) veto(ch, b0, b1, k);
        if (t.onR > 0) onsetVeto(ch, b0, b1, k);
        for (int i = 0; i < L; ++i) {
            if (!(d[i] > k)) continue;
            int lo = i, hi = i;
            while (lo > 0 && d[lo - 1] > t.kext) --lo;
            while (hi + 1 < L && d[hi + 1] > t.kext) ++hi;
            if (hi - lo + 1 > maxLen) { lo = std::max(lo, i - maxLen / 2); hi = std::min(hi, i + maxLen / 2); }
            for (int j = lo; j <= hi; ++j) if (b0 + j >= 0 && b0 + j < n) ch.flag[size_t(b0 + j)] = 1;
            i = hi;
        }
    }

    // Estimates the music on the flagged samples that start in [b0, b1).
    void repair(Channel& ch, long b0, long b1) {
        const long n = long(ch.n);
        long i = b0;
        const int pad = t.strict ? 0 : std::max(1, roundi(t.padMs * 1e-3 * fs));
        while (i < b1) {
            if (!ch.flag[size_t(i)]) { ++i; continue; }
            // A cluster: flagged samples closer than p/2 are solved together.
            long e_ = i, last = i;
            while (e_ < n && e_ - last <= p / 2 && e_ - i < maxLen + p) { if (ch.flag[size_t(e_)]) last = e_; ++e_; }
            long g0 = std::max<long>(i - pad, p), g1 = std::min<long>(last + 1 + pad, n - p);
            i = last + 1 + pad;
            const int L = int(g1 - g0);
            if (L <= 0 || L > int(lam.size())) continue;
            if (!model(ch, g0 - C / 2, g1 + C / 2, c[0])) continue;
            // Excitation level around the cluster (robust).
            const long w0 = std::max<long>(p, g0 - loc), w1 = std::min<long>(n, g1 + loc);
            abs_.clear();
            for (long q = w0; q < w1; ++q) {
                if (ch.flag[size_t(q)]) continue;
                double s_ = 0;
                for (int k = 0; k <= p; ++k) s_ += c[0][k] * ch.s[size_t(q - k)];
                abs_.push_back(float(std::fabs(s_)));
            }
            if (abs_.size() < 32) continue;
            std::nth_element(abs_.begin(), abs_.begin() + abs_.size() / 2, abs_.end());
            const double se = std::max(1.4826 * abs_[abs_.size() / 2], 1e-7), se2 = se * se;
            auto flagged = [&](long q) {
                for (long j = q - pad; j <= q + pad; ++j) if (j >= 0 && j < n && ch.flag[size_t(j)]) return true;
                return false;
            };
            // Iteration 0: plain interpolation of the flagged samples.
            for (int j = 0; j < L; ++j) { prior[j] = ch.y[g0 + j]; lam[j] = flagged(g0 + j) ? 0.0 : 1e9; }
            if (!lsar.solveWeighted(ch.s.data(), int(g0), L, c[0].data(), p, prior.data(), lam.data())) continue;
            lsar.inverseDiag(L, p, post.data());
            if (t.strict) {
                // Keeps only the samples whose correction clearly exceeds what the
                // interpolation does not know (its standard deviation: post).
                const size_t at = abs_.size() * 95 / 100;
                std::nth_element(abs_.begin(), abs_.begin() + long(at), abs_.end());
                const double sq = std::max(se, 0.6 * double(abs_[at]));
                double top = 0;
                for (int j = 0; j < L; ++j) top = std::max(top, std::fabs(double(ch.y[size_t(g0 + j)]) - ch.s[size_t(g0 + j)]));
                // … and only where the recording itself is strange (two-sided error).
                const int reach = roundi(1.2e-4 * fs), M = L + 2 * reach;
                std::vector<double> e1(size_t(M + p), 0.0);
                std::vector<char> strange(size_t(L), 0);
                auto yv = [&](long q) { return q >= 0 && q < n ? double(ch.y[size_t(q)]) : 0.0; };
                double R0 = 0;
                for (int k = 0; k <= p; ++k) R0 += c[0][size_t(k)] * c[0][size_t(k)];
                for (int j = 0; j < M + p; ++j) for (int k = 0; k <= p; ++k) e1[size_t(j)] += c[0][size_t(k)] * yv(g0 - reach + j - k);
                for (int j = 0; j < M; ++j) {
                    double v = 0;
                    for (int k = 0; k <= p; ++k) v += c[0][size_t(k)] * e1[size_t(j + k)];
                    if (std::fabs(v) > 3 * sq * std::sqrt(R0)) for (int q = std::max(0, j - 2 * reach); q <= std::min(L - 1, j); ++q) strange[size_t(q)] = 1;
                }
                for (int j = 0; j < L; ++j) {
                    if (!strange[size_t(j)]) { ch.flag[size_t(g0 + j)] = 0; continue; }
                    const double c_ = std::fabs(double(ch.y[size_t(g0 + j)]) - ch.s[size_t(g0 + j)]);
                    if (!(c_ > 3 * sq * std::sqrt(std::max(post[size_t(j)], 0.0)) && c_ > 0.04 * top)) ch.flag[size_t(g0 + j)] = 0;
                }
                onlyCertain(ch, g0, g1, 0.5f);
            }
            if (t.nn) {
                // The neural detector gives the expected power of the disturbance.
                for (int it = 0; it < 1 + t.emN; ++it) {
                    for (int j = 0; j < L; ++j) {
                        if (!flagged(g0 + j)) { lam[j] = 1e9; continue; }
                        double v = 0;
                        for (long q = std::max<long>(0, g0 + j - pad); q <= std::min<long>(n - 1, g0 + j + pad); ++q) v = std::max(v, double(ch.var[size_t(q)]));
                        if (it > 0) {
                            const double r_ = double(ch.y[g0 + j]) - ch.s[g0 + j];
                            v = (t.nuV * v + r_ * r_ + se2 * post[j]) / (t.nuV + 1.0);
                        }
                        lam[j] = t.betaN * se2 / std::max(v, 1e-3 * se2);
                    }
                    if (!lsar.solveWeighted(ch.s.data(), int(g0), L, c[0].data(), p, prior.data(), lam.data())) break;
                    if (it < t.emN) lsar.inverseDiag(L, p, post.data());
                }
                for (int j = 0; j < L; ++j) if (!flagged(g0 + j)) ch.s[size_t(g0 + j)] = ch.y[size_t(g0 + j)];   // exactly
                continue;
            }
            for (int it = 0; it < t.em; ++it) {
                for (int j = 0; j < L; ++j) {
                    if (!flagged(g0 + j)) { lam[j] = 1e9; continue; }
                    double m = 0;
                    for (int q = std::max(0, j - 2); q <= std::min(L - 1, j + 2); ++q) m = std::max(m, std::fabs(double(ch.y[g0 + q]) - ch.s[g0 + q]));
                    const double c2 = m * m + 0.5 * se2 * post[j];
                    lam[j] = t.beta * se2 * (1.0 + t.nu) / (t.nu * se2 + c2);
                }
                if (!lsar.solveWeighted(ch.s.data(), int(g0), L, c[0].data(), p, prior.data(), lam.data())) break;
                lsar.inverseDiag(L, p, post.data());
            }
        }
    }

    // Neural detection over [from, to) of every channel (reads the estimates only).
    NnDetector net;
    Evidence evid;
    std::vector<float> feat[2][NnDetector::kFeat], level[2], logit, logv;
    void detectNn(std::vector<Channel>& chs, long from, long to) {
        const int nch = int(chs.size());
        const int M = NnDetector::margin();
        const long f0 = from - M, f1 = to + M;
        for (int c_ = 0; c_ < nch; ++c_) features(chs[size_t(c_)], f0, f1, feat[c_], level[c_]);
        if (cancel && cancel->load()) return;
        const int N = int(f1 - f0);
        logit.assign(size_t(N), 0.f);
        logv.assign(size_t(N), 0.f);
        for (int c_ = 0; c_ < nch; ++c_) {
            Channel& ch = chs[size_t(c_)];
            const float *own[NnDetector::kFeat], *oth[NnDetector::kFeat];
            for (int k = 0; k < NnDetector::kFeat; ++k) { own[k] = feat[c_][k].data(); oth[k] = feat[nch == 2 ? 1 - c_ : c_][k].data(); }
            net.run(own, oth, N, logit.data(), logv.data());
            const float on = float(t.on), ext = float(t.ext);
            const int L = int(to - from);
            const float* z = logit.data() + M;
            for (int i = 0; i < L; ++i) ch.flag[size_t(from + i)] = 0;
            for (int i = 0; i < L; ++i) {
                const float sl = level[c_][size_t(i + M)];
                ch.var[size_t(from + i)] = std::exp(std::clamp(logv[size_t(i + M)], -5.f, 20.f)) * sl * sl;
            }
            for (int i = 0; i < L; ++i) {
                // (easier when the real-time detector found it too)
                const float agreed = !ch.seed.empty() && ch.seed[size_t(from + i)] ? float(t.agree) : 0.f;
                if (!(z[i] > on - agreed)) continue;
                int lo = i, hi = i;
                while (lo > 0 && z[lo - 1] > ext) --lo;
                while (hi + 1 < L && z[hi + 1] > ext) ++hi;
                if (hi - lo + 1 > maxLen) { lo = std::max(lo, i - maxLen / 2); hi = std::min(hi, i + maxLen / 2); }
                if (t.evid > 0) {
                    // Second opinion on the whole event (what surrounds it).
                    float top = -99.f, f[Evidence::kFeat];
                    for (int j = lo; j <= hi; ++j) top = std::max(top, z[j]);
                    const long a = std::max<long>(0, from + lo - evid.left()), b = std::min<long>(long(ch.n), from + hi + 1 + evid.right());
                    float ev = -3.f;
                    const float* own_ = &ch.y[size_t(a)], *oth_ = ch.other ? &ch.other->y[size_t(a)] : nullptr;
                    const int n_ = int(b - a), s_ = std::max(0, int(from + lo - a) - 2), e_ = std::min(n_, int(from + hi + 1 - a) + 4);
                    if (evid.measure(own_, oth_, n_, s_, e_, f)) { evid.comesBack(own_, oth_, n_, e_, f); ev = std::clamp(evid.raw(f), -6.f, 6.f); }
                    if (top + t.evid * ev < t.event - agreed) { i = hi; continue; }
                }
                for (int j = lo; j <= hi; ++j) ch.flag[size_t(from + j)] = 1;
                i = hi;
            }
        }
    }

    // Maximum protection: certainly a defect? [i, j): samples of the recording.
    bool certain(const Channel& ch, long i, long j, float margin) {
        const long a = std::max<long>(0, i - evid.left()), b = std::min<long>(long(ch.n), j + evid.right());
        return evid.isDefect(&ch.y[size_t(a)], ch.other ? &ch.other->y[size_t(a)] : nullptr, int(b - a), int(i - a), int(j - a), margin);
    }
    // Drops the detections of [from, to) that are not certain. gap: samples between
    // two detections taken as one event.
    void onlyCertain(Channel& ch, long from, long to, float margin) {
        const int hole = roundi(0.25e-3 * fs), pre = roundi(4e-5 * fs), post_ = roundi(8e-5 * fs);
        for (long i = from; i < to; ++i) {
            if (!ch.flag[size_t(i)]) continue;
            long last = i;
            for (long j = i; j < to && j - last <= hole; ++j) if (ch.flag[size_t(j)]) last = j;
            if (!certain(ch, std::max<long>(0, i - pre), std::min<long>(long(ch.n), last + 1 + post_), margin)) std::fill(ch.flag.begin() + i, ch.flag.begin() + last + 1, 0);
            i = last;
        }
    }

    void repairRange(Channel& ch, long from, long to) {
        for (long b0 = from; b0 < to; b0 += B) {
            if (tick) tick();
            if (cancel && cancel->load()) return;
            repair(ch, b0, std::min<long>(b0 + B, to));
        }
    }

    void channelRange(Channel& ch, long from, long to, int pass) {
        const double k = t.scale * (t.passes > 1 ? t.k0 + (t.k1 - t.k0) * pass / (t.passes - 1) : t.k0);
        for (long b0 = from; b0 < to; b0 += B) {
            if (tick) tick();
            if (cancel && cancel->load()) return;
            const long b1 = std::min<long>(b0 + B, to);
            detect(ch, b0, b1, k, pass == 0);
            repair(ch, b0, b1);
        }
    }
};

#ifdef VC_DEV
// Training tools: writes the inputs of the neural detector to the file VC_DUMP.
bool dumpInputs(const std::vector<Channel>& C, const Tune& t, double fs, int maxLen, int pass) {
    const char* f = std::getenv("VC_DUMP");
    const char* k = std::getenv("VC_DUMP_PASS");
    if (!f || pass != (k ? std::atoi(k) : 0)) return false;
    constexpr int F = NnDetector::kFeat;
    FILE* g = std::fopen(f, "wb");
    if (!g) return true;
    Worker w;
    w.t = t;
    w.prepare(fs, maxLen);
    std::vector<std::vector<float>> fe(C.size() * F), lv(C.size());
    for (size_t c = 0; c < C.size(); ++c) w.features(C[c], 0, long(C[c].n), &fe[c * F], lv[c]);
    for (size_t i = 0; i < C[0].n; ++i)
        for (size_t c = 0; c < C.size(); ++c) {
            for (int j = 0; j < F; ++j) std::fwrite(&fe[c * F + size_t(j)][i], 4, 1, g);
            std::fwrite(&lv[c][i], 4, 1, g);
        }
    std::fclose(g);
    return true;
}
#endif

// Zero-phase low-pass + decimation by q (windowed sinc).
void decimate(const std::vector<float>& x, int q, std::vector<float>& y) {
    const int H = 32 * q;
    std::vector<float> h(size_t(2 * H + 1));
    double sum = 0;
    for (int i = -H; i <= H; ++i) {
        const double u = 0.92 * i / q, w = 0.5 + 0.5 * std::cos(3.14159265358979 * i / (H + 1));
        const double v = (i ? std::sin(3.14159265358979 * u) / (3.14159265358979 * u) : 1.0) * w;
        h[size_t(i + H)] = float(v);
        sum += v;
    }
    for (auto& v : h) v = float(v / sum);
    const long n = long(x.size());
    y.assign(size_t((n + q - 1) / q), 0.f);
    std::vector<float> edge(h.size());
    for (long j = 0; j < long(y.size()); ++j) {
        const long a = j * q - H;
        const float* p = nullptr;
        if (a >= 0 && a + 2 * H < n) p = &x[size_t(a)];
        else {
            for (int k = 0; k <= 2 * H; ++k) edge[size_t(k)] = (a + k >= 0 && a + k < n) ? x[size_t(a + k)] : 0.f;
            p = edge.data();
        }
        y[size_t(j)] = dot(h.data(), p, 2 * H + 1);
    }
}

} // namespace

bool maxClean(std::vector<float>& x, int nch, double fs, const ChainParams& prm,
              const std::function<void(double)>& progress, const std::atomic<bool>* cancel, MaxStats* stats, int threads) {
    const size_t frames = nch > 0 ? x.size() / nch : 0;
    const float di = prm.declick.intensity, ci = prm.decrackle.intensity;
    const bool repairOn = di > 0.f || ci > 0.f;
    if (frames == 0 || prm.mode == Mode::Bypass || (!repairOn && !prm.dist.enabled)) return true;
    DenormalGuard noDenormals;
    auto stopped = [&] { return cancel && cancel->load(); };
    std::vector<float> orig;
    if (prm.mode == Mode::Removed) orig = x;
    if (repairOn) {
        Tune t;
        // Same scale of thresholds as the real-time sensitivities (3 = 1.0).
        t.scale = di > 0.f ? declickThreshold(di) / declickThreshold(declickIntensityForSens(3))
                           : decrackleThreshold(ci) / decrackleThreshold(decrackleIntensityForSens(3));
        t.nn = fs > 40000;
        const double shift = std::log(t.scale);   // a lower sensitivity must be surer
        t.on += 1.5 * shift;
        t.event += 3.0 * shift;
        const int prot = std::clamp(prm.declick.protect, 0, 2);
        if (prot == 0 || !prm.declick.pitchProtect) { t.rep = t.onR = 0; t.evid = 0; t.on -= 1.4; }
        if (prot == 2) { t.scale *= 1.3; t.strict = true; }
        std::vector<Channel> C(nch);
        {
            // 1. Real-time chain: first set of detections, with its protections.
            std::vector<float> rt;
            {
                Chain ch;
                if (!ch.prepare(fs, nch)) return false;
                ChainParams q = prm;
                q.mode = Mode::Repair;
                q.dist.enabled = false;
                ch.setParams(q);
                rt = processOffline(ch, x, nch, 512);
            }
            for (int c = 0; c < nch; ++c) {
                Channel& h = C[c];
                h.n = frames;
                h.other = nch == 2 ? &C[1 - c] : nullptr;
                h.s.resize(frames);
                h.y.resize(frames);
                h.seed.assign(frames, 0);
                for (size_t i = 0; i < frames; ++i) {
                    h.y[i] = x[i * nch + c];
                    h.s[i] = rt[i * nch + c];
                    h.seed[i] = std::fabs(h.s[i] - h.y[i]) > 1e-4f;
                }
                h.flag = h.seed;
            }
        }
        const size_t samples = x.size();
        std::vector<float>().swap(x);   // memory: a long side at 96 kHz is large
        if (progress) progress(0.02);
        if (stopped()) return false;
        // 2. Passes. The file is cut into stretches of ≈ 4 s, processed in
        // parallel. Even and odd stretches are done one after the other: a
        // stretch never reads samples that another thread is writing, so the
        // result does not depend on the number of threads.
        const int maxLen = std::max(32, roundi((di > 0.f ? std::max(prm.declick.maxClickMs, 0.5f) * 2.f : 1.f) * 1e-3 * fs));
        const int nth = std::max(1, threads > 0 ? threads : int(std::thread::hardware_concurrency()));
        const size_t chunk = size_t(4 * fs);
        const size_t nChunks = (frames + chunk - 1) / chunk;
        const auto run = [&](size_t jobs, double rate, const std::function<void(Worker&, size_t)>& fn, double p0, double p1) {
            std::atomic<size_t> next{0}, done{0};
            auto job = [&](bool report) {
                DenormalGuard noDenormals;
                Worker w;
                w.t = t;
                w.cancel = cancel;
                w.prepare(rate, std::max(32, roundi(maxLen * rate / fs)));
                const auto say = [&] { progress(p0 + (p1 - p0) * double(done.load()) / double(std::max<size_t>(jobs, 1))); };
                if (report && progress) w.tick = say;
                for (;;) {
                    const size_t i = next.fetch_add(1);
                    if (i >= jobs || stopped()) break;
                    fn(w, i);
                    done.fetch_add(1);
                    if (report && progress) say();
                }
            };
            std::vector<std::thread> pool;
            for (int i = 1; i < nth; ++i) pool.emplace_back(job, false);
            job(true);
            for (auto& th : pool) th.join();
        };
        const auto range = [&](size_t i) { return std::pair<long, long>(long(i * chunk), long(std::min(frames, (i + 1) * chunk))); };
        if (t.nn) {
            // The detector works at 44.1 or 48 kHz: a faster recording is decimated
            // for the detection only (nothing audible above), repaired at full rate.
            const int q = std::max(1, roundi(fs / 48000.0));
            const double fsD = fs / q;
            std::vector<Channel> low(q > 1 ? size_t(nch) : 0);
            for (int c = 0; q > 1 && c < nch; ++c) {
                Channel& h = low[size_t(c)];
                decimate(C[size_t(c)].y, q, h.y);
                h.n = h.y.size();
                h.other = nch == 2 ? &low[size_t(1 - c)] : nullptr;
                h.flag.assign(h.n, 0);
                h.var.assign(h.n, 0.f);
                h.seed.assign(h.n, 0);
                for (size_t i = 0; i < frames; ++i) if (C[size_t(c)].seed[i]) h.seed[i / size_t(q)] = 1;
            }
            for (auto& h : C) h.var.assign(frames, 0.f);
            const size_t nD = q > 1 ? low[0].n : frames, chunkD = size_t(4 * fsD), jobsD = (nD + chunkD - 1) / chunkD;
            for (int pass = 0; pass < t.nnPasses && !stopped(); ++pass) {
                const double u0 = 0.02 + 0.98 * pass / t.nnPasses, u1 = 0.02 + 0.98 * (pass + 1) / t.nnPasses;
                for (int c = 0; q > 1 && c < nch; ++c) decimate(C[size_t(c)].s, q, low[size_t(c)].s);
                std::vector<Channel>& D = q > 1 ? low : C;
#ifdef VC_DEV
                if (dumpInputs(D, t, fsD, maxLen, pass)) return false;
#endif
                run(jobsD, fsD, [&](Worker& w, size_t i) { w.detectNn(D, long(i * chunkD), long(std::min(nD, (i + 1) * chunkD))); }, u0, u0 + 0.6 * (u1 - u0));
                if (stopped()) return false;
                for (int c = 0; q > 1 && c < nch; ++c) {
                    Channel& h = C[size_t(c)];
                    const Channel& l = low[size_t(c)];
                    std::fill(h.flag.begin(), h.flag.end(), 0);
                    std::fill(h.var.begin(), h.var.end(), 0.f);
                    for (size_t i = 0; i < l.n; ++i) if (l.flag[i])
                        for (long j = long(i) * q - (q - 1); j <= long(i) * q + q - 1; ++j) if (j >= 0 && j < long(frames)) { h.flag[size_t(j)] = 1; h.var[size_t(j)] = std::max(h.var[size_t(j)], l.var[i]); }
                }
                if (t.strict && pass == t.nnPasses - 1)
                    run(nChunks * nch, fs, [&](Worker& w, size_t i) { const auto r = range(i / nch); w.onlyCertain(C[i % nch], r.first, r.second, 0.f); }, u0 + 0.6 * (u1 - u0), u0 + 0.6 * (u1 - u0));
                for (auto& h : C) for (size_t i = 0; i < frames; ++i) if (!h.flag[i]) h.s[i] = h.y[i];
                for (int par = 0; par < 2 && !stopped(); ++par)
                    run(((nChunks + 1 - par) / 2) * nch, fs, [&](Worker& w, size_t i) { const auto r = range(2 * (i / nch) + par); w.repairRange(C[i % nch], r.first, r.second); },
                        u0 + (0.6 + 0.2 * par) * (u1 - u0), u0 + (0.8 + 0.2 * par) * (u1 - u0));
            }
        } else {
            for (int pass = 0; pass < t.passes && !stopped(); ++pass)
                for (int par = 0; par < 2 && !stopped(); ++par)
                    run(((nChunks + 1 - par) / 2) * nch, fs, [&](Worker& w, size_t i) { const auto r = range(2 * (i / nch) + par); w.channelRange(C[i % nch], r.first, r.second, pass); },
                        0.02 + 0.98 * (2 * pass + par) / (2.0 * t.passes), 0.02 + 0.98 * (2 * pass + par + 1) / (2.0 * t.passes));
        }
        if (stopped()) return false;
        x.assign(samples, 0.f);
        for (int c = 0; c < nch; ++c) {
            const Channel& h = C[c];
            bool in = false;
            for (size_t i = 0; i < frames; ++i) {
                const bool changed = std::fabs(h.s[i] - h.y[i]) > 1e-6f;
                if (changed && stats) { stats->samples++; if (!in) stats->events++; }
                in = changed;
                x[i * nch + c] = h.s[i];
            }
        }
    }
    if (prm.dist.enabled) {
        Chain ch;
        if (!ch.prepare(fs, nch)) return false;
        ChainParams q = prm;
        q.mode = Mode::Repair;
        q.declick.intensity = q.decrackle.intensity = 0.f;
        ch.setParams(q);
        if (q.dist.autoPos) ch.distStartSide();   // the file starts at the beginning of a side
        x = processOffline(ch, x, nch, 512);
    }
    if (prm.mode == Mode::Removed)
        for (size_t i = 0; i < x.size(); ++i) x[i] = orig[i] - x[i];
    if (progress) progress(1.0);
    return !stopped();
}

} // namespace vc
