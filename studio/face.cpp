// VinylClean Studio — layers of repairs, filters, drawing data. Original work.
#include "face.h"
#include "fft.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace vcs {

// ---- Layer ----
void Layer::addDiff(const float* in, const float* out, int64_t pos, size_t n, int join, int64_t a, int64_t b) {
    const size_t C = size_t(ch);
    auto differs = [&](size_t i) { for (size_t c = 0; c < C; ++c) if (in[i * C + c] != out[i * C + c]) return true; return false; };
    for (size_t i = 0; i < n;) {
        if (!differs(i)) { ++i; continue; }
        size_t e = i + 1;
        for (size_t k = e; k < n && k - e < size_t(join); ++k) if (differs(k)) e = k + 1;
        const int64_t s = pos + int64_t(i);
        if (s >= a && s < b) {
            Repair r;
            r.start = s; r.len = int32_t(e - i); r.at = data.size(); r.chans = 0;
            float pk = 0;
            for (size_t k = i; k < e; ++k) for (size_t c = 0; c < C; ++c) {
                const float d = std::fabs(in[k * C + c] - out[k * C + c]);
                if (d > 0) { r.chans |= uint8_t(1 << c); pk = std::max(pk, d); }
            }
            r.db = pk > 0 ? float(20 * std::log10(pk)) : -200.f;
            data.insert(data.end(), out + i * C, out + e * C);
            reps.push_back(r);
        }
        i = e;
    }
}

static void put(std::string& s, const void* p, size_t n) { s.append(static_cast<const char*>(p), n); }
template <class T> static bool get(const std::string& s, size_t& i, T& v) { if (i + sizeof(T) > s.size()) return false; std::memcpy(&v, s.data() + i, sizeof(T)); i += sizeof(T); return true; }

std::string Layer::pack() const {
    std::string s;
    const uint32_t k = uint32_t(kind.size()), n = uint32_t(reps.size());
    const int32_t i = id, c = ch;
    put(s, &i, 4); put(s, &c, 4); put(s, &k, 4); s += kind; put(s, &n, 4);
    for (auto& r : reps) { put(s, &r.start, 8); put(s, &r.len, 4); put(s, &r.chans, 1); put(s, &r.db, 4); }
    const uint64_t d = data.size();
    put(s, &d, 8);
    if (d) put(s, data.data(), size_t(d) * 4);
    return s;
}
std::shared_ptr<Layer> Layer::unpack(const std::string& s, size_t& i) {
    auto l = std::make_shared<Layer>();
    int32_t id = 0, c = 0; uint32_t k = 0, n = 0; uint64_t d = 0;
    if (!get(s, i, id) || !get(s, i, c) || !get(s, i, k) || c < 1 || c > 2 || k > 64 || i + k > s.size()) return nullptr;
    l->id = id; l->ch = c; l->kind = s.substr(i, k); i += k;
    if (!get(s, i, n) || uint64_t(n) * 17 > s.size() - i) return nullptr;
    size_t at = 0;
    int64_t last = 0;
    for (uint32_t j = 0; j < n; ++j) {
        Repair r;
        if (!get(s, i, r.start) || !get(s, i, r.len) || !get(s, i, r.chans) || !get(s, i, r.db)) return nullptr;
        if (r.len <= 0 || r.start < last) return nullptr;
        last = r.start + r.len;
        r.at = at; at += size_t(r.len) * size_t(c);
        l->reps.push_back(r);
    }
    if (!get(s, i, d) || d != at || d > (s.size() - i) / 4) return nullptr;
    l->data.resize(size_t(d));
    if (d) std::memcpy(l->data.data(), s.data() + i, size_t(d) * 4);
    i += size_t(d) * 4;
    return l;
}

// ---- Filters ----
std::vector<Biquad64> highPass(double fs, double fc) {
    std::vector<Biquad64> v;
    const double k = std::tan(kPi * fc / fs);
    for (double q : {0.54119610014619698, 1.3065629648763766}) {   // 4th-order Butterworth
        const double n = 1 / (1 + k / q + k * k);
        v.push_back({n, -2 * n, n, 2 * (k * k - 1) * n, (1 - k / q + k * k) * n});
    }
    return v;
}
Biquad64 notch(double fs, double f, double width) {
    const double k = std::tan(kPi * width / fs), c = std::cos(2 * kPi * f / fs), n = 1 / (1 + k);
    return {n, -2 * c * n, n, -2 * c * n, (1 - k) * n};
}
static std::complex<double> response(const FaceState& st, double fs, double f) {
    const std::complex<double> z1 = std::polar(1.0, -2 * kPi * f / fs), z2 = z1 * z1;
    std::complex<double> h = 1;
    for (auto& b : st.filters) h *= (b.b0 + b.b1 * z1 + b.b2 * z2) / (1.0 + b.a1 * z1 + b.a2 * z2);
    return h;
}

// ---- State ----
std::shared_ptr<const FaceState> Face::build(const Json& d, const std::map<int, std::shared_ptr<Layer>>& all) const {
    auto s = std::make_shared<FaceState>(defaults());
    const int64_t N = src->frames;
    const double fs = src->rate;
    for (size_t i = 0; i < d["protect"].size(); ++i) {
        const Json& p = d["protect"][i];
        const int64_t a = std::clamp<int64_t>(p[0].i64(), 0, N), b = std::clamp<int64_t>(p[1].i64(), 0, N);
        if (b > a) s->protect.emplace_back(a, b);
    }
    std::sort(s->protect.begin(), s->protect.end());
    for (size_t i = 0; i < d["layers"].size(); ++i) {
        const Json& j = d["layers"][i];
        const auto it = all.find(int(j["id"].i64()));
        if (it == all.end() || it->second->ch != src->ch) continue;
        const auto& l = it->second;
        std::vector<char> off(l->reps.size(), 0);
        for (size_t k = 0; k < j["off"].size(); ++k) { const int64_t o = j["off"][k].i64(-1); if (o >= 0 && size_t(o) < off.size()) off[size_t(o)] = 1; }
        std::vector<FaceState::Ref> v;
        for (size_t k = 0; k < l->reps.size(); ++k) {
            const Repair& r = l->reps[k];
            bool out = off[k] || r.start < 0 || r.start + r.len > N;
            for (size_t c = 0; !out && c < j["cuts"].size(); ++c) out = r.start >= j["cuts"][c][0].i64() && r.start < j["cuts"][c][1].i64();
            for (auto& p : s->protect) if (r.start < p.second && r.start + r.len > p.first) out = true;
            if (!out) v.push_back({r.start, r.start + r.len, l.get(), &r});
        }
        s->layers.push_back(std::move(v));
        s->keep.push_back(l);
    }
    const Json& t = d["trim"];
    s->trimA = std::clamp<int64_t>(t["a"].i64(0), 0, N);
    s->trimB = std::clamp<int64_t>(t["b"].i64(N), 0, N);
    if (s->trimB <= s->trimA) { s->trimA = 0; s->trimB = N; }
    s->fadeIn = std::clamp<int64_t>(t["fi"].i64(0), 0, s->trimB - s->trimA);
    s->fadeOut = std::clamp<int64_t>(t["fo"].i64(0), 0, s->trimB - s->trimA);
    // A fade never enters a protected zone.
    for (auto& p : s->protect) {
        if (p.first < s->trimA + s->fadeIn && p.second > s->trimA) s->fadeIn = std::max<int64_t>(0, p.first - s->trimA);
        if (p.second > s->trimB - s->fadeOut && p.first < s->trimB) s->fadeOut = std::max<int64_t>(0, s->trimB - p.second);
    }
    const Json& h = d["hum"];
    if (h["on"].b()) {
        const double w = std::clamp(h["width"].num(1.0), 0.3, 6.0);
        for (size_t i = 0; i < h["freqs"].size() && i < 24; ++i) {
            const double f = h["freqs"][i].num();
            if (f > 20 && f < fs * 0.45) { s->filters.push_back(notch(fs, f, w)); s->settle = std::max(s->settle, 8 / (kPi * w)); }
        }
    }
    const Json& r = d["rumble"];
    if (r["on"].b()) {
        const double fc = std::clamp(r["fc"].num(20), 8.0, 120.0);
        for (auto& b : highPass(fs, fc)) s->filters.push_back(b);
        s->settle = std::max(s->settle, 12 / fc);
    }
    // Balance: only the louder side is lowered (nothing can clip).
    const double bal = std::clamp(d["balance"].num(0), -12.0, 12.0);
    if (src->ch == 2 && bal != 0) s->gain[bal > 0 ? 0 : 1] = float(std::pow(10.0, -std::fabs(bal) / 20));
    return s;
}

void Face::patched(const FaceState& st, int64_t pos, int64_t n, float* out, const std::pair<int64_t, int64_t>* exceptClean) const {
    src->read(pos, n, out);
    const size_t C = size_t(src->ch);
    for (auto& v : st.layers) {
        auto it = std::partition_point(v.begin(), v.end(), [&](const FaceState::Ref& r) { return r.b <= pos; });
        for (; it != v.end() && it->a < pos + n; ++it) {
            if (exceptClean && it->l->kind == "clean" && it->a >= exceptClean->first && it->a < exceptClean->second) continue;
            const int64_t a = std::max(pos, it->a), b = std::min(pos + n, it->b);
            const float* d = it->l->data.data() + it->r->at + size_t(a - it->a) * C;
            for (int64_t i = a; i < b; ++i, d += C)
                for (size_t c = 0; c < C; ++c) if (it->r->chans >> c & 1) out[size_t(i - pos) * C + c] = d[c];
        }
    }
}

void Face::render(const FaceState& st, View v, int64_t pos, int64_t n, float* out, Stream* stream) const {
    const size_t C = size_t(src->ch), M = size_t(n) * C;
    if (v == View::Before) { src->read(pos, n, out); return; }
    if (st.filtered()) {
        Stream local;
        Stream& s = stream ? *stream : local;
        const size_t nf = st.filters.size();
        std::vector<float> x;
        auto run = [&](int64_t m, float* o) {   // filters m frames, in place
            for (size_t c = 0; c < C; ++c) {
                std::array<double, 4>* z = s.z.data() + c * nf;
                for (int64_t i = 0; i < m; ++i) {
                    double y = o[size_t(i) * C + c];
                    for (size_t f = 0; f < nf; ++f) {
                        const Biquad64& b = st.filters[f];
                        const double u = b.b0 * y + z[f][0];
                        z[f][0] = b.b1 * y - b.a1 * u + z[f][1];
                        z[f][1] = b.b2 * y - b.a2 * u;
                        y = u;
                    }
                    o[size_t(i) * C + c] = float(y * st.gain[c]);
                }
            }
        };
        if (s.uid != st.uid || s.next != pos || s.z.size() != nf * C) {
            // Another place: the filters first run on what comes before.
            s.z.assign(nf * C, {});
            const int64_t pre = std::min<int64_t>(int64_t(st.settle * src->rate), std::max<int64_t>(pos, 0));
            for (int64_t p = pos - pre; p < pos;) {
                const int64_t m = std::min<int64_t>(65536, pos - p);
                x.resize(size_t(m) * C);
                patched(st, p, m, x.data());
                run(m, x.data());
                p += m;
            }
        }
        patched(st, pos, n, out);
        // Protected stretches: the unfiltered sound, with a short crossfade outside them.
        const int64_t ramp = int64_t(0.05 * src->rate);
        std::vector<float> dry;
        for (auto& p : st.protect) if (p.first - ramp < pos + n && p.second + ramp > pos) { dry.assign(out, out + M); break; }
        run(n, out);
        s.next = pos + n;
        s.uid = st.uid;
        for (auto& p : st.protect) {
            if (dry.empty()) break;
            for (int64_t i = std::max(pos, p.first - ramp); i < std::min(pos + n, p.second + ramp); ++i) {
                const double w = i < p.first ? double(p.first - i) / double(ramp) : i >= p.second ? double(i - p.second + 1) / double(ramp) : 0.0;
                for (size_t c = 0; c < C; ++c) {
                    const size_t k = size_t(i - pos) * C + c;
                    out[k] = w <= 0 ? dry[k] : float(dry[k] + (out[k] - dry[k]) * std::min(1.0, w));
                }
            }
        }
    } else patched(st, pos, n, out);
    if (v == View::Removed) {
        std::vector<float> o(M);
        src->read(pos, n, o.data());
        for (size_t i = 0; i < M; ++i) out[i] = o[i] - out[i];
    }
}

// ---- Drawing ----
void Face::computePeaks(const FaceState& st, const std::atomic<bool>& stop) {
    const size_t C = size_t(src->ch), blocks = src->peaks.p[0].size();
    auto after = std::make_shared<Peaks>(src->peaks), rem = std::make_shared<Peaks>();
    rem->resize(blocks);
    std::vector<float> x, y;
    auto doBlocks = [&](size_t b0, size_t n, Stream* s) {
        const int64_t pos = int64_t(b0) * kPeakBlock, m = std::min<int64_t>(int64_t(n) * kPeakBlock, src->frames - pos);
        x.resize(size_t(m) * C); y.resize(size_t(m) * C);
        render(st, View::After, pos, m, x.data(), s);
        src->read(pos, m, y.data());
        for (size_t i = 0; i < y.size(); ++i) y[i] -= x[i];
        for (size_t b = 0; b < n; ++b) {
            const size_t i = b * kPeakBlock, k = std::min<size_t>(kPeakBlock, size_t(m) - i);
            for (size_t c = 0; c < C; ++c) { after->p[c][b0 + b] = peakOf(&x[i * C + c], k, int(C)); rem->p[c][b0 + b] = peakOf(&y[i * C + c], k, int(C)); }
        }
    };
    if (st.filtered()) {
        Stream s;
        for (size_t b = 0; b < blocks && !stop; b += 128) doBlocks(b, std::min<size_t>(128, blocks - b), &s);
    } else {
        std::vector<char> hit(blocks, 0);
        for (auto& v : st.layers) for (auto& r : v) for (int64_t b = r.a / kPeakBlock; b <= (r.b - 1) / kPeakBlock; ++b) hit[size_t(b)] = 1;
        for (size_t b = 0; b < blocks && !stop; ++b) if (hit[b]) { size_t e = b + 1; while (e < blocks && hit[e] && e - b < 256) ++e; doBlocks(b, e - b, nullptr); b = e - 1; }
    }
    if (stop) return;
    std::lock_guard<std::mutex> lk(m_);
    if (st_.get() != &st) return;
    peaks_[0] = after; peaks_[1] = rem;
}

std::vector<float> Face::wave(View v, double a, double b, int w) const {
    const size_t C = size_t(src->ch);
    std::vector<float> o(size_t(w) * C * 3, 0.f);
    const double per = (b - a) / w;
    std::shared_ptr<const Peaks> pk;
    std::shared_ptr<const FaceState> st;
    { std::lock_guard<std::mutex> lk(m_); st = st_; if (v != View::Before) pk = peaks_[v == View::After ? 0 : 1]; }
    if (v == View::Before || (v == View::After && !pk)) pk = std::shared_ptr<const Peaks>(src, &src->peaks);
    std::vector<float> x;
    int64_t x0 = 0;
    const bool direct = per < 4 * kPeakBlock;
    if (direct) {
        x0 = int64_t(std::floor(a)) - 1;
        const int64_t n = int64_t(std::ceil(b)) + 2 - x0;
        x.resize(size_t(n) * C);
        render(*st, v, x0, n, x.data());
    }
    for (int i = 0; i < w; ++i) {
        const double p0 = a + i * per, p1 = p0 + per;
        for (size_t c = 0; c < C; ++c) {
            Peak p;
            if (direct) {
                const int64_t i0 = int64_t(std::floor(p0)), i1 = std::max(i0 + 1, int64_t(std::floor(p1)) + 1);
                p = peakOf(&x[size_t(i0 - x0) * C + c], size_t(std::min<int64_t>(i1 - i0, int64_t(x.size() / C) - (i0 - x0))), int(C));
            } else if (pk) {
                const auto& q = pk->p[c];
                const int64_t b0 = std::max<int64_t>(0, int64_t(p0 / kPeakBlock)), b1 = std::min<int64_t>(int64_t(q.size()), std::max(b0 + 1, int64_t(p1 / kPeakBlock)));
                double s = 0;
                for (int64_t k = b0; k < b1; ++k) { p.lo = k == b0 ? q[size_t(k)].lo : std::min(p.lo, q[size_t(k)].lo); p.hi = k == b0 ? q[size_t(k)].hi : std::max(p.hi, q[size_t(k)].hi); s += q[size_t(k)].ms; }
                p.ms = b1 > b0 ? float(s / double(b1 - b0)) : 0.f;
            }
            float* d = &o[(size_t(i) * C + c) * 3];
            d[0] = p.lo; d[1] = p.hi; d[2] = std::sqrt(p.ms);
        }
    }
    return o;
}

std::vector<uint8_t> Face::spectrogram(View v, double a, double b, int w, int h, double f0, double f1) const {
    const size_t C = size_t(src->ch);
    const double fs = src->rate, per = (b - a) / w;
    // The window follows the zoom: fine in frequency from far, fine in time from close.
    int N = fs > 64000 ? 4096 : 2048;
    while (N > 256 && per * w < N * 14.0) N /= 2;
    const auto st = state();
    std::vector<uint8_t> o(size_t(w) * size_t(h) * C, 0);
    f1 = std::isfinite(f1) ? std::clamp(f1, 40.0, fs * 0.5) : fs * 0.5;
    f0 = std::isfinite(f0) ? std::clamp(f0, 10.0, f1 * 0.5) : 10.0;
    // Rows on a logarithmic scale.
    struct Row { double lo, hi, tilt; };
    std::vector<Row> rows(static_cast<size_t>(h));
    for (int r = 0; r < h; ++r) {
        const double g0 = f0 * std::pow(f1 / f0, double(r) / h), g1 = f0 * std::pow(f1 / f0, double(r + 1) / h);
        rows[size_t(r)] = {g0 * N / fs, g1 * N / fs, 3.2 * std::clamp(std::log2(std::sqrt(g0 * g1) / 1000), -5.0, 2.5)};
    }
    std::vector<float> win(static_cast<size_t>(N));
    double ws = 0;
    for (int i = 0; i < N; ++i) { win[size_t(i)] = float(0.5 - 0.5 * std::cos(2 * kPi * (i + 0.5) / N)); ws += win[size_t(i)]; }
    const Fft<float> fft(N);
    // Filters: their response is applied to the spectrum.
    std::vector<std::complex<float>> H;
    const bool filt = st->filtered() && v != View::Before;
    if (filt) { H.resize(size_t(N / 2 + 1)); for (int k = 0; k <= N / 2; ++k) H[size_t(k)] = std::complex<float>(response(*st, fs, k * fs / N)); }
    const int K = int(std::clamp(per / (N * 0.5), 1.0, 4.0));
    std::atomic<int> next{0};
    auto job = [&] {
        std::vector<float> x(size_t(N) * C), y(size_t(N) * C);
        std::vector<std::complex<float>> z(static_cast<size_t>(N));
        std::vector<float> pw((size_t(N / 2) + 1) * C);
        for (int col; (col = next.fetch_add(1)) < w;) {
            std::fill(pw.begin(), pw.end(), 0.f);
            for (int q = 0; q < K; ++q) {
                const int64_t pos = int64_t(std::llround(a + (col + (q + 0.5) / K) * per)) - N / 2;
                if (pos + N <= 0 || pos >= src->frames) continue;
                if (v != View::After || !filt) src->read(pos, N, y.data());
                if (v != View::Before) patched(*st, pos, N, x.data());
                // Both channels in one transform (left = real part, right = imaginary part).
                auto spec = [&](const float* s, std::vector<std::complex<float>>& t) {
                    for (int i = 0; i < N; ++i) t[size_t(i)] = {s[size_t(i) * C] * win[size_t(i)], C == 2 ? s[size_t(i) * 2 + 1] * win[size_t(i)] : 0.f};
                    fft.forward(t.data());
                };
                auto split = [&](const std::vector<std::complex<float>>& t, int k, size_t c) {
                    const std::complex<float> p = t[size_t(k)], m = std::conj(t[size_t((N - k) & (N - 1))]);
                    return c == 0 ? 0.5f * (p + m) : std::complex<float>(0, -0.5f) * (p - m);
                };
                std::vector<std::complex<float>> t0;
                if (v == View::Before) spec(y.data(), z);
                else if (v == View::After) spec(x.data(), z);
                else if (!filt) { for (size_t i = 0; i < x.size(); ++i) y[i] -= x[i]; spec(y.data(), z); }
                else { t0.resize(size_t(N)); spec(y.data(), t0); spec(x.data(), z); }
                for (size_t c = 0; c < C; ++c)
                    for (int k = 0; k <= N / 2; ++k) {
                        std::complex<float> s = split(z, k, c);
                        if (filt) s *= H[size_t(k)] * st->gain[c];
                        if (!t0.empty()) s = split(t0, k, c) - s;
                        float& d = pw[size_t(k) * C + c];
                        d = std::max(d, std::norm(s));
                    }
            }
            const float g = float(4 / (ws * ws));
            for (size_t c = 0; c < C; ++c)
                for (int r = 0; r < h; ++r) {
                    const Row& R = rows[size_t(r)];
                    float p;
                    const int k0 = int(std::ceil(R.lo)), k1 = std::min(N / 2, int(std::floor(R.hi)));
                    if (k1 > k0) { p = 0; for (int k = k0; k <= k1; ++k) p = std::max(p, pw[size_t(k) * C + c]); }
                    else {
                        const double m = std::min(0.5 * (R.lo + R.hi), N / 2 - 1e-6);
                        const int k = int(m);
                        const float f = float(m - k);
                        p = pw[size_t(k) * C + c] * (1 - f) + pw[size_t(k + 1) * C + c] * f;
                    }
                    const double db = 10 * std::log10(double(p) * g + 1e-20) + R.tilt;
                    o[c * size_t(w) * size_t(h) + size_t(h - 1 - r) * size_t(w) + size_t(col)] = uint8_t(std::clamp((db + 130) * 255 / 120, 0.0, 255.0));
                }
        }
    };
    const int nt = std::clamp(int(std::thread::hardware_concurrency()) - 1, 1, 6);
    std::vector<std::thread> pool;
    for (int i = 1; i < nt; ++i) pool.emplace_back(job);
    job();
    for (auto& t : pool) t.join();
    return o;
}

} // namespace vcs
