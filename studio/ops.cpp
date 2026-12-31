// VinylClean Studio — operations on a side. Original work based on published methods:
//  - repair by hand: least-squares autoregressive interpolation (Janssen, Veldhuis &
//    Vries 1986; Vaseghi & Rayner 1990);
//  - clipped peaks: the same interpolation, repeated, the result being kept above the
//    clipping level (constrained reconstruction, as in Godsill & Rayner 1998, ch. 6, and
//    the consistency constraint reviewed by Záviška et al., IEEE JSTSP 2021);
//  - retouching: short-time spectral attenuation (Boll 1979; Ephraim & Malah 1984) towards
//    the level interpolated between the frames before and after;
//  - tracks: dynamic programming between the silences found and the durations expected.
#include "ops.h"
#include "fft.h"

#include "ar.h"
#include "longclean.h"
#include "lsar.h"
#include "presets.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace vcs {

// ---- Automatic cleaning ----
std::shared_ptr<Layer> cleanFace(const Face& f, const FaceState& st, int64_t a, int64_t b, const CleanOptions& o, const Progress& progress, std::string& err) {
    const int C = f.src->ch;
    const unsigned rate = f.src->rate;
    a = std::clamp<int64_t>(a, 0, f.src->frames); b = std::clamp<int64_t>(b, a, f.src->frames);
    // The repairs already there are done again from the original (hand repairs are kept).
    const std::pair<int64_t, int64_t> again(a, b);
    const int64_t from = std::max<int64_t>(0, a - 4 * int64_t(rate)), to = std::min<int64_t>(f.src->frames, b + 3 * int64_t(rate));
    vc::ChainParams p = vc::defaultChainParams();
    vc::applySensitivity(p, o.shortOnly ? 0 : o.strength, o.strength);
    p.declick.protect = p.decrackle.protect = std::clamp(o.protect, 0, 2);
    p.declick.maxClickMs = o.maxClickMs;
    p.mode = vc::Mode::Repair;
    auto l = std::make_shared<Layer>();
    l->ch = C; l->kind = "clean";
    if (o.strength <= 0 || b <= a) return l;
    int64_t rd = from, wr = from;
    vc::LongCleanIO io;
    io.progress = progress;
    io.read = [&](float* buf, size_t n) {
        const int64_t m = std::min<int64_t>(int64_t(n), to - rd);
        if (m > 0) f.patched(st, rd, m, buf, &again);
        rd += std::max<int64_t>(m, 0);
        return size_t(std::max<int64_t>(m, 0));
    };
    io.put = [&](const float* clean, const float* raw, size_t n) {
        l->addDiff(raw, clean, wr, n, std::max(8, int(rate / 2000)), a, b);
        wr += int64_t(n);
        return true;
    };
    try {
        if (vc::maxCleanLong(C, rate, p, uint64_t(to - from), io) != vc::LongClean::Ok) { err = "cancelled"; return nullptr; }
    } catch (const std::bad_alloc&) { err = "memory"; return nullptr; }
    return l;
}

// ---- Autoregressive model of what surrounds [i0, i1) ----
// Least squares, forward and backward (modified covariance method: Marple 1980), on W
// samples before and W after. No window, so a high order stays precise on a short stretch:
// a gap of 2 ms is rebuilt 10 to 18 dB closer than with the usual autocorrelation method
// (measured on two pieces). c[0..p] = error filter.
static bool modelAround(const std::vector<float>& x, int i0, int i1, int W, int p, std::vector<double>& c) {
    const size_t P = size_t(p) + 1;
    std::vector<double> G(P * P), R(P * P, 0.0), s;
    for (int side = 0; side < 2; ++side) {
        const int s0 = side ? i1 : std::max(0, i0 - W), s1 = side ? std::min(int(x.size()), i1 + W) : i0, n = s1 - s0;
        if (n < 2 * p) continue;
        s.assign(x.begin() + s0, x.begin() + s1);
        // G[i][j] = sum of s[t−i]·s[t−j]: the first row in full, then along the diagonals.
        for (int j = 0; j <= p; ++j) { double v = 0; for (int t = p; t < n; ++t) v += s[size_t(t)] * s[size_t(t - j)]; G[size_t(j)] = v; }
        for (int i = 0; i < p; ++i) for (int j = i; j < p; ++j)
            G[size_t(i + 1) * P + size_t(j + 1)] = G[size_t(i) * P + size_t(j)] + s[size_t(p - 1 - i)] * s[size_t(p - 1 - j)] - s[size_t(n - 1 - i)] * s[size_t(n - 1 - j)];
        for (int i = 0; i <= p; ++i) for (int j = i; j <= p; ++j) R[size_t(i) * P + size_t(j)] += G[size_t(i) * P + size_t(j)] + G[size_t(p - j) * P + size_t(p - i)];
    }
    double tr = 0;
    for (size_t i = 0; i < P; ++i) tr += R[i * P + i];
    if (!(tr > 1e-12)) return false;
    // Cholesky, by rows: R[i][j] (j ≥ i, i ≥ 1) → L.
    const size_t n = size_t(p);
    std::vector<double> L(n * n), b(n);
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j <= i; ++j) {
            double v = R[(j + 1) * P + i + 1] + (i == j ? tr / double(P) * 1e-8 : 0.0);
            const double *a = &L[i * n], *d = &L[j * n];
            for (size_t k = 0; k < j; ++k) v -= a[k] * d[k];
            if (i == j) { if (!(v > 0)) return false; L[i * n + i] = std::sqrt(v); } else L[i * n + j] = v / L[j * n + j];
        }
        double v = R[i + 1];
        for (size_t k = 0; k < i; ++k) v -= L[i * n + k] * b[k];
        b[i] = v / L[i * n + i];
    }
    for (size_t i = n; i-- > 0;) { b[i] /= L[i * n + i]; for (size_t k = 0; k < i; ++k) b[k] -= L[i * n + k] * b[i]; }
    c.assign(P, 0.0);
    c[0] = 1;
    for (size_t k = 0; k < n; ++k) c[k + 1] = -b[k];
    return true;
}

static bool touchesProtected(const FaceState& st, int64_t a, int64_t b) {
    for (auto& p : st.protect) if (a < p.second && b > p.first) return true;
    return false;
}

std::shared_ptr<Layer> handRepair(const Face& f, const FaceState& st, int64_t a, int64_t b, int chans, std::string& err) {
    const Source& s = *f.src;
    const int C = s.ch, L = int(std::min<int64_t>(b - a, 1 << 20));
    if (L < 1 || a < 0 || b > s.frames) { err = "selection"; return nullptr; }
    if (L > kMaxHandMs * 1e-3 * s.rate) { err = "too_long"; return nullptr; }
    if (touchesProtected(st, a, b)) { err = "protected"; return nullptr; }
    const int p = s.rate > 64000 ? 1500 : 1000, W = std::max(3 * p, int(0.15 * s.rate));
    const int64_t pos = a - W;
    const int n = L + 2 * W;
    std::vector<float> in(size_t(n) * size_t(C)), out;
    f.patched(st, pos, n, in.data());
    out = in;
    vc::LsarInterpolator li;
    li.prepare(L, p);
    std::vector<double> c;
    std::vector<float> x(static_cast<size_t>(n));
    for (int k = 0; k < C; ++k) {
        if (C == 2 && !(chans >> k & 1)) continue;
        for (int i = 0; i < n; ++i) x[size_t(i)] = in[size_t(i * C + k)];
        if (!modelAround(x, W, W + L, W, p, c) || !li.solve(x.data(), W, L, c.data(), p)) for (int i = 0; i < L; ++i) x[size_t(W + i)] = 0.f;   // silence around
        for (int i = W; i < W + L; ++i) out[size_t(i * C + k)] = x[size_t(i)];
    }
    auto l = std::make_shared<Layer>();
    l->ch = C; l->kind = "hand";
    l->addDiff(in.data(), out.data(), pos, size_t(n), L + 1, 0, s.frames);
    return l;
}

// ---- Clipped peaks ----
// Runs of at least 2 samples in a row at the level of the highest ones, on the same side.
static void clipRuns(const float* x, int n, int step, float level, std::vector<std::pair<int, int>>& runs) {
    runs.clear();
    for (int i = 0; i < n;) {
        const float v = x[size_t(i) * size_t(step)];
        if (std::fabs(v) < level) { ++i; continue; }
        int e = i + 1;
        while (e < n && x[size_t(e) * size_t(step)] * (v > 0 ? 1.f : -1.f) >= level) ++e;
        if (e - i >= 2) runs.emplace_back(i, e);
        i = e;
    }
}

ClipInfo findClipping(const Face& f, const FaceState& st, double ratio, const Progress& progress) {
    const Source& s = *f.src;
    ClipInfo r;
    for (int c = 0; c < s.ch; ++c) {
        float pk = 0;
        for (auto& p : s.peaks.p[c]) pk = std::max(pk, std::max(p.hi, -p.lo));
        r.level[c] = float(pk * ratio);
    }
    std::vector<float> x;
    std::vector<std::pair<int, int>> runs;
    // Only the blocks that reach the level are read.
    const size_t C = size_t(s.ch), blocks = s.peaks.p[0].size();
    for (size_t b = 0; b < blocks; ++b) {
        if (progress && b % 4096 == 0 && !progress(double(b) / double(blocks))) break;
        bool hot = false;
        for (size_t c = 0; c < C; ++c) { const Peak& p = s.peaks.p[c][b]; hot = hot || std::max(p.hi, -p.lo) >= r.level[c]; }
        if (!hot) continue;
        x.resize(size_t(kPeakBlock + 1) * C);
        f.patched(st, int64_t(b) * kPeakBlock, kPeakBlock + 1, x.data());
        for (size_t c = 0; c < C; ++c) if (r.level[c] > 0) { clipRuns(&x[c], kPeakBlock + 1, s.ch, r.level[c], runs); for (auto& q : runs) r.peaks += q.first < kPeakBlock; }
    }
    return r;
}

std::shared_ptr<Layer> declip(const Face& f, const FaceState& st, double ratio, const Progress& progress, std::string& err) {
    const Source& s = *f.src;
    const ClipInfo info = findClipping(f, st, ratio, {});
    const int C = s.ch, fs = int(s.rate), p = fs > 64000 ? 128 : 64, W = fs / 20, maxRun = fs / 200, step = 8 * fs, margin = 2 * W;
    auto l = std::make_shared<Layer>();
    l->ch = C; l->kind = "clip";
    vc::LsarInterpolator li;
    li.prepare(maxRun, p);
    std::vector<float> in, out, x;
    std::vector<double> c;
    std::vector<std::pair<int, int>> runs;
    for (int64_t pos = 0; pos < s.frames; pos += step) {
        if (progress && !progress(double(pos) / double(s.frames))) { err = "cancelled"; return nullptr; }
        const int n = step + 2 * margin;
        in.resize(size_t(n) * size_t(C));
        f.patched(st, pos - margin, n, in.data());
        out = in;
        for (int k = 0; k < C; ++k) {
            const float T = info.level[k];
            if (!(T > 1e-3f)) continue;
            clipRuns(&in[size_t(k)], n, C, T, runs);
            runs.erase(std::remove_if(runs.begin(), runs.end(), [&](const std::pair<int, int>& r) { return r.second - r.first > maxRun || r.first < W + p || r.second > n - W - p; }), runs.end());
            if (runs.empty()) continue;
            x.resize(size_t(n));
            for (int i = 0; i < n; ++i) x[size_t(i)] = in[size_t(i * C + k)];
            // Neighbouring peaks influence each other: a few passes, the model being estimated again.
            for (int pass = 0; pass < 4; ++pass) {
                int modelAt = -1;
                for (auto& r : runs) {
                    const int mid = (r.first + r.second) / 2;
                    if (modelAt < 0 || std::abs(mid - modelAt) > W / 4) {
                        std::vector<float> w(size_t(2 * W));
                        for (int i = 0; i < 2 * W; ++i) w[size_t(i)] = x[size_t(mid - W + i)] * float(0.5 - 0.5 * std::cos(kPi * (i + 0.5) / W));
                        std::vector<double> rr(size_t(p) + 1), a(static_cast<size_t>(p)), tmp(static_cast<size_t>(p));
                        vc::autocorrelation(w.data(), 2 * W, p, rr.data());
                        vc::levinson(rr.data(), p, a.data(), tmp.data(), 1e-8);
                        c.assign(size_t(p) + 1, 0.0); c[0] = 1;
                        for (int i = 0; i < p; ++i) c[size_t(i) + 1] = -a[size_t(i)];
                        modelAt = mid;
                    }
                    if (!li.solve(x.data(), r.first, r.second - r.first, c.data(), p)) continue;
                    const float sg = in[size_t(r.first * C + k)] > 0 ? 1.f : -1.f;
                    // The true peak is at least as high as the clipped one (and not absurdly higher).
                    for (int i = r.first; i < r.second; ++i) x[size_t(i)] = sg * std::clamp(sg * x[size_t(i)], std::fabs(in[size_t(i * C + k)]), 4 * T);
                }
            }
            for (auto& r : runs) for (int i = r.first; i < r.second; ++i) out[size_t(i * C + k)] = x[size_t(i)];
        }
        l->addDiff(in.data(), out.data(), pos - margin, size_t(n), 8, pos, pos + step);
    }
    return l;
}

// ---- Retouching a frequency range ----
std::shared_ptr<Layer> retouch(const Face& f, const FaceState& st, int64_t a, int64_t b, double f0, double f1, double strength, std::string& err) {
    const Source& s = *f.src;
    const double fs = s.rate;
    if (b <= a || a < 0 || b > s.frames || f1 <= f0) { err = "selection"; return nullptr; }
    if (b - a > int64_t(30 * fs)) { err = "too_long"; return nullptr; }
    const int N = fs > 64000 ? 4096 : 2048, H = N / 4, C = s.ch;
    if (touchesProtected(st, a - N * 5 / 4 - H, b + N * 5 / 4 + H)) { err = "protected"; return nullptr; }
    // Frames: `ctx` of them before and after the selection tell the normal level.
    const int inside = int((b - a + H - 1) / H) + 1, ctx = std::clamp(inside, 4, 24), guard = 3;   // guard: frames that still hear the selection
    const int F = inside + 2 * (ctx + guard);
    const int64_t pos = a - int64_t(ctx + guard) * H - N / 2;
    const size_t n = size_t(F) * size_t(H) + size_t(N);
    std::vector<float> in(n * size_t(C));
    f.patched(st, pos, int64_t(n), in.data());
    std::vector<float> out = in;
    std::vector<double> win(static_cast<size_t>(N));
    for (int i = 0; i < N; ++i) win[size_t(i)] = std::sin(kPi * (i + 0.5) / N);   // square root of Hann: analysis and synthesis
    const Fft<double> fft(N);
    const int k0 = std::max(1, int(std::floor(f0 * N / fs))), k1 = std::min(N / 2 - 1, int(std::ceil(f1 * N / fs)));
    if (k1 < k0) { err = "selection"; return nullptr; }
    const int K = k1 - k0 + 1;
    for (int c = 0; c < C; ++c) {
        std::vector<std::vector<std::complex<double>>> X(size_t(F), std::vector<std::complex<double>>(static_cast<size_t>(N)));
        for (int t = 0; t < F; ++t) {
            for (int i = 0; i < N; ++i) X[size_t(t)][size_t(i)] = win[size_t(i)] * in[(size_t(t) * size_t(H) + size_t(i)) * size_t(C) + size_t(c)];
            fft.forward(X[size_t(t)].data());
        }
        // Mean level (in dB) of each bin before and after.
        // Frames outside the recording, or silent, say nothing about it: the other side is used alone.
        std::vector<double> lb(size_t(K), 0), la(size_t(K), 0);
        const auto lev = [&](int t, int k) { return 10 * std::log10(std::norm(X[size_t(t)][size_t(k)]) + 1e-18); };
        const auto real = [&](int t) {
            const int64_t p = pos + int64_t(t) * H;
            if (p < 0 || p + N > s.frames) return false;
            double e = 0;
            for (int i = 0; i < N; ++i) { const double v = in[(size_t(t) * size_t(H) + size_t(i)) * size_t(C) + size_t(c)]; e += v * v; }
            return e / N > 1e-11;
        };
        int nb = 0, na = 0;
        for (int t = 0; t < ctx; ++t) {
            if (real(t)) { ++nb; for (int k = 0; k < K; ++k) lb[size_t(k)] += lev(t, k0 + k); }
            if (real(F - 1 - t)) { ++na; for (int k = 0; k < K; ++k) la[size_t(k)] += lev(F - 1 - t, k0 + k); }
        }
        if (!nb && !na) continue;   // nothing around on this channel
        for (int k = 0; k < K; ++k) {
            double &b0 = lb[size_t(k)], &a0 = la[size_t(k)];
            if (nb) b0 /= nb;
            if (na) a0 /= na;
            if (!nb) b0 = a0;
            if (!na) a0 = b0;
        }
        std::vector<double> d(n, 0.0);   // what is added to the sound
        for (int t = ctx; t < F - ctx; ++t) {
            // Fades over the guard frames.
            const double edge = std::min(1.0, std::min(double(t - ctx + 1), double(F - ctx - t)) / guard), u = std::clamp(double(t - ctx - guard) / std::max(1, inside - 1), 0.0, 1.0);
            std::vector<std::complex<double>> D(static_cast<size_t>(N));
            for (int k = 0; k < K; ++k) {
                const double want = lb[size_t(k)] * (1 - u) + la[size_t(k)] * u, have = lev(t, k0 + k);
                if (have <= want) continue;
                double g = (std::pow(10.0, (want - have) / 20) - 1) * strength * edge;
                const std::complex<double> v = X[size_t(t)][size_t(k0 + k)] * g;
                D[size_t(k0 + k)] = v; D[size_t(N - k0 - k)] = std::conj(v);
            }
            fft.inverse(D.data());
            for (int i = 0; i < N; ++i) d[size_t(t) * size_t(H) + size_t(i)] += 0.5 * win[size_t(i)] * D[size_t(i)].real();   // overlap-add: Σ win² = 2
        }
        for (size_t i = 0; i < n; ++i) if (std::fabs(d[i]) > 1e-7 && pos + int64_t(i) >= 0 && pos + int64_t(i) < s.frames) out[i * size_t(C) + size_t(c)] += float(d[i]);
    }
    auto l = std::make_shared<Layer>();
    l->ch = C; l->kind = "retouch";
    l->addDiff(in.data(), out.data(), pos, n, N, 0, s.frames);
    return l;
}

// ---- Measurements ----
HumInfo findHum(const Face& f, const Progress& progress) {
    const Source& s = *f.src;
    int N = 1 << 17;
    while (N < s.rate * 1.4) N *= 2;
    HumInfo best;
    if (s.frames < N) return best;
    // Mean spectrum of the quietest stretches (between the tracks, before and after the
    // music when there are some): the hum stands out there, and nothing else does.
    const int64_t hop = N / 4;
    const size_t count = size_t((s.frames - N) / hop + 1);
    std::vector<std::pair<double, size_t>> order;
    for (size_t i = 0; i < count; ++i) {
        const size_t e0 = i * size_t(hop) / (s.rate / 100), e1 = std::min(s.env.size(), (i * size_t(hop) + size_t(N)) / (s.rate / 100));
        std::vector<float> v(s.env.begin() + std::ptrdiff_t(e0), s.env.begin() + std::ptrdiff_t(std::max(e0, e1)));
        if (v.empty()) continue;
        std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() * 9 / 10), v.end());   // (a few clicks do not count)
        order.emplace_back(v[v.size() * 9 / 10], i);
    }
    std::sort(order.begin(), order.end());
    const double quiet = order[0].first * 4 + 1e-12;   // within 6 dB of the quietest
    size_t keep = 1;
    while (keep < order.size() && keep < 24 && order[keep].first <= quiet) ++keep;
    order.resize(keep);
    const Fft<double> fft(N);
    std::vector<double> pw(size_t(N / 2), 0.0);
    std::vector<float> x(size_t(N) * size_t(s.ch));
    std::vector<std::complex<double>> z(static_cast<size_t>(N));
    int done = 0;
    for (auto& o : order) {
        if (progress && !progress(double(done++) / double(order.size()))) return best;
        s.read(int64_t(o.second) * hop, N, x.data());
        for (int i = 0; i < N; ++i) z[size_t(i)] = (0.5 - 0.5 * std::cos(2 * kPi * i / N)) * (s.ch == 2 ? double(x[size_t(2 * i)]) + x[size_t(2 * i + 1)] : double(x[size_t(i)]));
        fft.forward(z.data());
        for (int k = 0; k < N / 2; ++k) pw[size_t(k)] += std::norm(z[size_t(k)]);
    }
    const double bin = double(s.rate) / N;
    auto over = [&](double fr) {   // dB of the line at fr above the median of its surroundings (±3 to 9 Hz)
        const int k = int(std::lround(fr / bin));
        double pk = 0; for (int i = k - 1; i <= k + 1; ++i) if (i > 0 && i < N / 2) pk = std::max(pk, pw[size_t(i)]);
        std::vector<double> v;
        for (int sgn : {-1, 1}) for (double d = 3; d < 9; d += bin) { const int i = int(std::lround((fr + sgn * d) / bin)); if (i > 0 && i < N / 2) v.push_back(pw[size_t(i)]); }
        if (v.empty()) return 0.0;
        std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end());
        return 10 * std::log10((pk + 1e-30) / (v[v.size() / 2] + 1e-30));
    };
    double bestSum = -1e9;
    for (double nom : {50.0, 60.0})
        for (double b = nom - 0.5; b <= nom + 0.5; b += 0.05) {
            double sum = 0;
            for (int h = 1; h <= 8; ++h) sum += std::clamp(over(b * h), 0.0, 30.0);
            if (sum > bestSum) { bestSum = sum; best.base = b; }
        }
    // Finer: exact place (parabola on the three highest bins) of the lines that stand out.
    double sw = 0, sf = 0;
    for (int h = 1; h <= 8; ++h) {
        const double o = over(best.base * h);
        if (o < 10) continue;
        const int c = int(std::lround(best.base * h / bin));
        int k = c;
        for (int i = c - 2; i <= c + 2; ++i) if (pw[size_t(i)] > pw[size_t(k)]) k = i;
        const double a = std::log(pw[size_t(k - 1)] + 1e-30), b = std::log(pw[size_t(k)] + 1e-30), d = std::log(pw[size_t(k + 1)] + 1e-30), q = a - 2 * b + d;
        const double f0 = (k + (q < 0 ? std::clamp(0.5 * (a - d) / q, -0.5, 0.5) : 0.0)) * bin / h, w = h * std::min(o, 40.0);
        if (std::fabs(f0 - best.base) < 0.5) { sw += w; sf += w * f0; }
    }
    if (sw > 0) best.base = sf / sw;
    for (int h = 1; h <= 16 && best.base * h < s.rate * 0.4; ++h) best.h.push_back({best.base * h, over(best.base * h)});
    return best;
}

LevelInfo measureLevels(const Face& f, const Progress& progress) {
    const Source& s = *f.src;
    LevelInfo r;
    double e[2] = {0, 0};
    for (int c = 0; c < s.ch; ++c) { for (auto& p : s.peaks.p[c]) e[c] += p.ms; e[c] /= double(std::max<size_t>(1, s.peaks.p[c].size())); }
    if (s.ch == 1) e[1] = e[0];
    // Below 20 Hz: the recording, decimated by blocks, minus nothing audible.
    const auto hp = highPass(s.rate, 20);
    double z[2][2] = {}, low = 0;
    std::vector<float> x(size_t(65536) * size_t(s.ch));
    int64_t n = 0;
    const int64_t hop = std::max<int64_t>(65536, s.frames / 40);   // 40 places are enough
    for (int64_t pos = 0; pos + 65536 <= s.frames; pos += hop) {
        if (progress && !progress(double(pos) / double(s.frames))) break;
        s.read(pos, 65536, x.data());
        for (auto& q : z) q[0] = q[1] = 0;
        for (int i = 0; i < 65536; ++i) {
            const double v = s.ch == 2 ? 0.5 * (double(x[size_t(2 * i)]) + x[size_t(2 * i + 1)]) : double(x[size_t(i)]);
            double y = v;
            for (int b = 0; b < 2; ++b) { const auto& q = hp[size_t(b)]; const double u = q.b0 * y + z[b][0]; z[b][0] = q.b1 * y - q.a1 * u + z[b][1]; z[b][1] = q.b2 * y - q.a2 * u; y = u; }
            if (i >= 16384) { low += (v - y) * (v - y); ++n; }
        }
    }
    const auto db = [](double v) { return v > 1e-12 ? 10 * std::log10(v) : -120.0; };
    r.left = db(e[0]); r.right = db(e[1]); r.rumble = n ? db(low / double(n)) : -120;
    return r;
}

// ---- Start, end, tracks ----
// Level (dB) of each tenth of a second. Median of ten 10 ms levels: a click does not count.
static std::vector<float> levels(const Source& s) {
    std::vector<float> v;
    float t[10];
    for (size_t i = 0; i + 10 <= s.env.size(); i += 10) {
        std::copy(s.env.begin() + std::ptrdiff_t(i), s.env.begin() + std::ptrdiff_t(i + 10), t);
        std::nth_element(t, t + 5, t + 10);
        v.push_back(float(10 * std::log10(double(t[5]) + 1e-12)));
    }
    return v;
}
static float percentile(std::vector<float> v, double p) {
    if (v.empty()) return -120;
    const size_t k = std::min(v.size() - 1, size_t(p * double(v.size())));
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(k), v.end());
    return v[k];
}

TrimInfo findTrim(const Source& s) {
    const auto L = levels(s);
    TrimInfo r{0, s.frames};
    const int n = int(L.size());
    if (n < 50) return r;
    const float thr = percentile(L, 0.6) - 25;
    auto steady = [&](int i, int dir) {   // music, not the noise of the stylus set down
        int k = 0, m = 0;
        for (int j = 0; j < 15; ++j) { const int q = i + dir * j; if (q >= 0 && q < n) { ++m; k += L[size_t(q)] > thr; } }
        return m >= 8 && k >= 0.75 * m;
    };
    int a = 0, b = n - 1;
    while (a < n && !(L[size_t(a)] > thr && steady(a, 1))) ++a;
    while (b > a && !(L[size_t(b)] > thr && steady(b, -1))) --b;
    if (b - a < 50) return r;
    // Soft beginnings and endings: as far as the sound is above the noise of the groove.
    if (a > 10) {
        const float fl = percentile(std::vector<float>(L.begin(), L.begin() + a), 0.3) + 4;
        while (a > 0 && L[size_t(a - 1)] > fl) --a;
    }
    if (n - 1 - b > 10) {
        const float fl = percentile(std::vector<float>(L.begin() + b + 1, L.end()), 0.3) + 4;
        while (b < n - 1 && L[size_t(b + 1)] > fl) ++b;
    }
    const double tenth = double(s.rate / 100) * 10;
    r.a = std::max<int64_t>(0, int64_t(a * tenth - 0.3 * s.rate));
    r.b = std::min<int64_t>(s.frames, int64_t((b + 1) * tenth + 1.0 * s.rate));
    return r;
}

std::vector<Mark> findTracks(const Source& s, int64_t a, int64_t b, const std::vector<double>& dur, const std::set<size_t>& breaks) {
    std::vector<Mark> out{{a, false}};
    const auto L = levels(s);
    const double tenth = double(s.rate / 100) * 10;   // frames per level
    const int i0 = std::max(0, int(double(a) / tenth)), i1 = std::min(int(L.size()), int(double(b) / tenth));
    const size_t K = dur.size();
    if (i1 - i0 < 50 || K == 1) return out;
    const float thr = percentile(std::vector<float>(L.begin() + i0, L.begin() + i1), 0.6) - 25;
    struct Cand { double t; double cost; bool doubt; double len = 0; bool late = false; };   // t: seconds from a; len: of the silence; late: second choice for the same silence
    std::vector<Cand> cand;
    const double sec = tenth / s.rate, t0 = double(a) / s.rate, T = double(b - a) / s.rate;
    // Silences, and where the sound comes back.
    for (int i = i0; i < i1;) {
        if (L[size_t(i)] >= thr) { ++i; continue; }
        int e = i;
        float fl = 0;
        while (e < i1 && L[size_t(e)] < thr) { fl = std::min(fl, L[size_t(e)]); ++e; }
        int up = e;
        while (up > i + 1 && L[size_t(up - 1)] > fl + 6) --up;
        const double len = (e - i) * sec, t = std::max(up * sec - 0.3, (i + e) * 0.5 * sec) - t0;
        if (len >= 0.35 && t > 5 && t < T - 5) cand.push_back({t, len >= 1 ? 0.0 : 1.5, len < 1, len});
        // Two sides put together: a true silence, then the noise of the groove, then the music. The
        // place after that noise is proposed too; the durations choose (a soft beginning looks the same).
        if (len >= 3) {
            std::vector<float> w;
            for (int j = std::max(i, e - int(5 / sec)); j < e; ++j) if (L[size_t(j)] > -100) w.push_back(L[size_t(j)]);
            const float gr = percentile(w, 0.3) + 6;
            int u2 = e;
            while (u2 > up && L[size_t(u2 - 1)] > gr) --u2;
            const double t2 = u2 * sec - 0.3 - t0;
            if (!w.empty() && t2 > t + 1.5 && t2 > 5 && t2 < T - 5) {
                // After a true silence (added while editing), the noise of the groove is the likeliest.
                const bool cut = fl < -100;
                if (cut) { cand.back().cost += 0.3; cand.back().late = true; }
                cand.push_back({t2, cut ? 0.0 : 0.3, false, len, !cut});
            }
        }
        i = e;
    }
    if (dur.empty()) {
        double last = 0;
        for (auto& c : cand) if (!c.doubt && !c.late && c.t - last > 30) { out.push_back({a + int64_t(c.t * s.rate), false}); last = c.t; }
        return out;
    }
    // Expected places without a silence (tracks that run into each other): the quietest moment near
    // them. Counted from the start, and again from each silence that can be the start of track k:
    // over a whole album, the small differences with the durations announced add up.
    const std::vector<Cand> sil = cand;
    auto expect = [&](size_t k, double at, size_t most) {
        for (; k + 1 < K && dur[k] > 0 && most > 0; ++k, --most) {
            at += dur[k] + 1;
            if (at >= T - 5) return;
            const int c0 = std::max(i0, int((t0 + at - 6) / sec)), c1 = std::min(i1, int((t0 + at + 6) / sec));
            int q = -1;
            for (int i = c0; i < c1; ++i) if (q < 0 || L[size_t(i)] < L[size_t(q)]) q = i;
            if (q >= 0) cand.push_back({q * sec - t0, 6, true});
            cand.push_back({at, 8, true});
        }
    };
    expect(0, 0, K);
    double at = 0, slack = 0;
    for (size_t k = 1; k + 1 < K && dur[k - 1] > 0; ++k) {
        at += dur[k - 1] + 1;
        slack += 5 + 0.015 * dur[k - 1] + (breaks.count(k) ? 45 : 0);
        for (auto& c : sil) if (!c.doubt && c.t > at - 0.02 * at - 5 && c.t < at + slack) expect(k, c.t, 3);
    }
    std::sort(cand.begin(), cand.end(), [](const Cand& x, const Cand& y) { return x.t < y.t; });
    // Distance between two marks against the duration announced: a vinyl adds 0 to 5 s of silence.
    auto fit = [](double len, double d) {
        if (d <= 0) return len < 15 ? 20.0 : 0.0;
        const double e = len - d, tol = 0.015 * d;
        return (e < -1.5 - tol ? -1.5 - tol - e : e > 6 + tol ? e - 6 - tol : 0.0) + 0.08 * std::fabs(e - 2);
    };
    // Length of track k - 1, up to track k. Between two sides the silence can last: up to 45 s cost little.
    // Without a duration, the long silences are preferred there.
    auto until = [&](size_t k, double len, const Cand& c) {
        const double d = dur[k - 1];
        if (d <= 0 && breaks.count(k)) return fit(len, d) + std::max(0.0, 1 - c.len / 8);
        if (!breaks.count(k)) return fit(len, d);
        const double e = len - d;
        return e <= 6 ? fit(len, d) : fit(d + 6, d) + 0.02 * (e - 6) + std::max(0.0, e - 45);
    };
    const size_t M = cand.size();
    std::vector<std::vector<double>> D(K, std::vector<double>(M, 1e18));
    std::vector<std::vector<int>> from(K, std::vector<int>(M, -1));
    for (size_t k = 1; k < K; ++k)
        for (size_t j = 0; j < M; ++j) {
            if (k == 1) { D[k][j] = until(1, cand[j].t, cand[j]) + cand[j].cost; continue; }
            for (size_t i = 0; i < j; ++i) {
                if (D[k - 1][i] > 1e17 || cand[j].t - cand[i].t < 5) continue;
                const double v = D[k - 1][i] + until(k, cand[j].t - cand[i].t, cand[j]) + cand[j].cost;
                if (v < D[k][j]) { D[k][j] = v; from[k][j] = int(i); }
            }
        }
    int bj = -1;
    double bv = 1e17;
    for (size_t j = 0; j < M; ++j) { const double v = D[K - 1][j] + 0.5 * fit(T - cand[j].t, dur[K - 1]); if (v < bv) { bv = v; bj = int(j); } }
    if (bj < 0) {   // not enough places: equal parts, all doubtful
        for (size_t k = 1; k < K; ++k) out.push_back({a + int64_t(double(b - a) * double(k) / double(K)), true});
        return out;
    }
    std::vector<int> pick(K, -1);
    for (size_t k = K - 1; k >= 1; --k) { pick[k] = bj; bj = from[k][size_t(bj)]; if (k == 1) break; }
    double prev = 0;
    for (size_t k = 1; k < K; ++k) {
        const Cand& c = cand[size_t(pick[k])];
        const double e = dur[k - 1] > 0 ? c.t - prev - dur[k - 1] : 0;
        out.push_back({a + int64_t(c.t * s.rate), c.doubt || e < -4 || e > (breaks.count(k) ? 45 : 9)});
        prev = c.t;
    }
    return out;
}

} // namespace vcs
