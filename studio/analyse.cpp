// VinylClean Studio — analysis of a record (see analyse.h). Original work, published methods:
//  - stratified random sampling (Cochran, Sampling Techniques, 1977);
//  - bootstrap confidence intervals, by excerpt (Efron & Tibshirani 1993);
//  - ridge regression (Hoerl & Kennard 1970), fitted on music whose clean version is known.
#include "analyse.h"
#include "analyse_weights.h"
#include "fft.h"

#include "declick.h"
#include "evidence.h"
#include "maxclean.h"
#include "offline.h"
#include "presets.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <mutex>
#include <numeric>
#include <random>
#include <system_error>
#include <thread>

namespace vcs {

namespace {

// Random numbers: the same on every computer (the distributions of the standard library are not).
struct Dice {
    std::mt19937_64 g;
    explicit Dice(uint64_t seed) : g(seed) {}
    size_t below(size_t n) { return n ? size_t(g() % n) : 0; }
};

// Every core of a small computer, one left alone on the others.
int cores() { const int n = int(std::thread::hardware_concurrency()); return n <= 4 ? std::max(1, n) : n - 1; }
// Runs fn(i) for i in [0, n) on several threads; progress from the calling one. false: cancelled.
bool parallel(size_t n, int threads, const std::function<void(size_t)>& fn, const Progress& say, std::atomic<bool>& cancel) {
    std::atomic<size_t> next{0}, done{0};
    std::exception_ptr wrong;
    std::mutex m;
    const auto work = [&] {
        for (;;) {
            const size_t i = next.fetch_add(1);
            if (i >= n || cancel) break;
            try { fn(i); } catch (...) { std::lock_guard<std::mutex> lk(m); if (!wrong) wrong = std::current_exception(); cancel = true; }
            done.fetch_add(1);
        }
    };
    std::vector<std::thread> pool;
    for (int i = 0; i < threads; ++i) try { pool.emplace_back(work); } catch (const std::system_error&) { break; }   // (fewer threads, then)
    if (pool.empty()) work();
    // This one only watches: "Stop" is heard at once.
    while (!cancel && done.load() < n) { if (say && !say(double(done.load()) / double(n))) cancel = true; std::this_thread::sleep_for(std::chrono::milliseconds(30)); }
    for (auto& t : pool) t.join();
    if (say && !cancel && !say(1)) cancel = true;
    if (wrong) std::rethrow_exception(wrong);
    return !cancel;
}

vc::ChainParams params(const CleanOptions& o, int strength) {   // as cleanFace()
    vc::ChainParams p = vc::defaultChainParams();
    vc::applySensitivity(p, o.shortOnly ? 0 : strength, strength);
    p.declick.protect = p.decrackle.protect = std::clamp(o.protect, 0, 2);
    p.declick.maxClickMs = o.maxClickMs;
    p.mode = vc::Mode::Repair;
    return p;
}

inline float lg(double v) { return float(std::log(std::max(v, 1e-12))); }

} // namespace

bool isMono(const std::vector<float>& x, int ch) {
    if (ch == 1) return true;
    double m = 0, d = 0;
    for (size_t i = 0; i + 1 < x.size(); i += 2) { const double u = x[i], w = x[i + 1]; m += (u + w) * (u + w); d += (u - w) * (u - w); }
    return d <= 1e-6 * m;
}

// ---- Measurements of a repair ----
// 0 length · 1 peak removed / level around · 2 energy removed in the treble / around ·
// 3 evidence of a defect (core/evidence.h) · 4 no evidence measured · 5 level after / before ·
// 6 repairs in the second around · 7 peak removed (dBFS) · 8 both channels hit the same way ·
// 9 stands out of the slope of the sound within 150 ms · 10 colour of what is removed ·
// 11 close to the highest level (saturated) · 12 peak removed / quietest moments · 13 share of the stretch rebuilt next to it ·
// 14 same shape as another repair close by (a pulse of the music comes back, a click does not) · 15 both channels as strong
std::vector<Event> measureRepairs(const std::vector<float>& x, const std::vector<float>& y, int ch, unsigned rate, int64_t a, int64_t b) {
    const size_t C = size_t(ch), n = x.size() / C;
    Layer l;
    l.ch = ch;
    l.addDiff(x.data(), y.data(), 0, n, std::max(8, int(rate / 2000)), 0, int64_t(n));
    std::vector<Event> out;
    if (l.reps.empty()) return out;
    const int w20 = int(rate / 50), w10 = int(rate / 100), w150 = int(rate * 3 / 20);
    // Each channel apart, cleaned; slope of it; level every 10 ms.
    std::vector<std::vector<float>> X(C), Y(C), D(C);
    float top = 0;
    for (size_t c = 0; c < C; ++c) {
        X[c].resize(n); Y[c].resize(n); D[c].assign(n, 0.f);
        for (size_t i = 0; i < n; ++i) { X[c][i] = x[i * C + c]; Y[c][i] = y[i * C + c]; top = std::max(top, std::fabs(Y[c][i])); }
        for (size_t i = 1; i < n; ++i) D[c][i] = Y[c][i] - Y[c][i - 1];
    }
    std::vector<float> calm;
    for (size_t i = 0; i + size_t(w10) <= n; i += size_t(w10)) {
        double e = 0;
        for (size_t k = i; k < i + size_t(w10); ++k) for (size_t c = 0; c < C; ++c) e += double(D[c][k]) * D[c][k];
        calm.push_back(float(std::sqrt(e / double(w10) / double(C))));
    }
    std::nth_element(calm.begin(), calm.begin() + std::ptrdiff_t(calm.size() / 10), calm.end());
    const float quiet = calm[calm.size() / 10];
    // The same sound in both channels (made mono before): they say nothing of each other.
    const bool twins = isMono(x, ch);
    vc::Evidence ev;
    ev.prepare(rate);
    std::vector<float> own, twin;
    // Shape of what each repair removes, around its peak: 1 ms, in the channel most repaired.
    const int hs = std::max(8, int(rate / 2000)), W = 2 * hs + 1;
    std::vector<float> shape(l.reps.size() * size_t(W), 0.f);
    std::vector<uint8_t> chan(l.reps.size(), 0);
    for (size_t k = 0; k < l.reps.size(); ++k) {
        const Repair& r = l.reps[k];
        float pk = -1;
        int at = 0;
        for (size_t q = 0; q < C; ++q) for (int i = int(r.start); i < int(r.start) + r.len; ++i) { const float d = std::fabs(X[q][size_t(i)] - Y[q][size_t(i)]); if (d > pk) { pk = d; at = i; chan[k] = uint8_t(q); } }
        double e = 1e-20;
        for (int j = 0; j < W; ++j) { const int i = at - hs + j; if (i < int(r.start) || i >= int(r.start) + r.len) continue; const float d = X[chan[k]][size_t(i)] - Y[chan[k]][size_t(i)]; shape[k * size_t(W) + size_t(j)] = d; e += double(d) * d; }
        for (int j = 0; j < W; ++j) shape[k * size_t(W) + size_t(j)] /= float(std::sqrt(e));
    }
    for (size_t k = 0; k < l.reps.size(); ++k) {
        const Repair& r = l.reps[k];
        if (r.start < a || r.start >= b) continue;
        const int s = int(r.start), e = s + r.len;
        Event v;
        v.start = s; v.len = r.len;
        // The channel most repaired.
        size_t c = 0;
        float pk = 0, pd = 0;
        double er = 0, ed = 0, ll = 1e-20, rr = 1e-20, lr = 0;
        for (size_t q = 0; q < C; ++q) for (int i = s; i < e; ++i) { const float d = std::fabs(X[q][size_t(i)] - Y[q][size_t(i)]); if (d > pk) { pk = d; c = q; } }
        const auto rem = [&](size_t q, int i) { return i < s || i >= e ? 0.0 : double(X[q][size_t(i)]) - Y[q][size_t(i)]; };
        for (int i = s; i <= e; ++i) { const double d = rem(c, i), g = d - rem(c, i - 1); er += d * d; ed += g * g; pd = std::max(pd, float(std::fabs(g))); }
        if (C == 2) for (int i = s; i < e; ++i) { const double u = rem(0, i), w = rem(1, i); ll += u * u; rr += w * w; lr += u * w; }
        const auto energy = [&](const std::vector<float>& z, int i0, int i1) { double q = 0; i0 = std::max(0, i0); i1 = std::min(int(n), i1); for (int i = i0; i < i1; ++i) q += double(z[size_t(i)]) * z[size_t(i)]; return q / std::max(1, i1 - i0); };
        const double around = std::sqrt(energy(Y[c], s - w20, e + w20)), slope = energy(D[c], s - w20, e + w20);
        float high = 0;
        for (int i = std::max(0, s - w150); i < std::min(int(n), e + w150); ++i) high = std::max(high, std::fabs(D[c][size_t(i)]));
        int near = 0;
        int64_t rebuilt = 0;
        for (size_t j = 0; j < l.reps.size(); ++j) if (std::llabs(l.reps[j].start - r.start) < int64_t(rate) / 2) { ++near; if (std::llabs(l.reps[j].start - r.start) < w20) rebuilt += l.reps[j].len; }
        v.click = pk > around;
        v.f[0] = lg(1000.0 * r.len / rate);
        v.f[1] = lg(pk / std::max(around, 1e-7));
        v.f[2] = 0.5f * lg(ed / std::max(1, r.len) / std::max(slope, 1e-14));
        v.f[5] = 0.5f * (lg(energy(D[c], e, e + w10) + 1e-12) - lg(energy(D[c], s - w10, s) + 1e-12));
        v.f[6] = lg(near);
        v.f[7] = 0.25f * lg(pk / 1e-4);
        v.f[8] = float(twins ? 0.0 : lr / std::sqrt(ll * rr));
        v.f[9] = lg(pd / std::max(high, 1e-7f));
        v.f[10] = 0.5f * lg(ed / std::max(er, 1e-20));
        float mx = 0;
        for (int i = std::max(0, s - 4); i < std::min(int(n), e + 4); ++i) mx = std::max(mx, std::fabs(X[c][size_t(i)]));
        v.f[11] = std::min(1.f, mx / std::max(top, 1e-7f));
        v.f[12] = lg(pd / std::max(quiet, 1e-7f));
        v.f[13] = float(double(rebuilt) / (2.0 * w20));
        float alike = 0;
        for (size_t j = k < 12 ? 0 : k - 12; j < std::min(l.reps.size(), k + 13); ++j) if (j != k && chan[j] == chan[k])
            for (int lag = -3; lag <= 3; ++lag) { float q = 0; for (int i = std::max(0, lag); i < W + std::min(0, lag); ++i) q += shape[k * size_t(W) + size_t(i)] * shape[j * size_t(W) + size_t(i - lag)]; alike = std::max(alike, q); }
        v.f[14] = alike;
        v.f[15] = twins ? 1.f : std::min(3.f, std::fabs(0.5f * (lg(ll) - lg(rr))));
        // Is it a defect? The event alone, everything else being repaired.
        const int i0 = std::max(0, s - ev.left()), i1 = std::min(int(n), e + ev.right());
        own.assign(Y[c].begin() + i0, Y[c].begin() + i1);
        for (int i = s; i < e; ++i) own[size_t(i - i0)] = X[c][size_t(i)];
        float g[vc::Evidence::kFeat] = {};
        if (!twins) { twin.assign(Y[1 - c].begin() + i0, Y[1 - c].begin() + i1); for (int i = s; i < e; ++i) twin[size_t(i - i0)] = X[1 - c][size_t(i)]; }
        const float* other = twins ? nullptr : twin.data();
        if (ev.measure(own.data(), other, i1 - i0, s - i0, e - i0, g)) {
            ev.comesBack(own.data(), other, i1 - i0, e - i0, g);
            v.f[3] = std::clamp(ev.raw(g), -12.f, 12.f) / 4;
        } else v.f[4] = 1;
        for (float& q : v.f) if (!std::isfinite(q)) q = 0;
        out.push_back(v);
    }
    return out;
}

void findFirst(std::array<std::vector<Event>, 5>& by) {
    for (size_t s = 0; s < 5; ++s) for (Event& e : by[s]) {
        e.first = int(s);
        for (size_t q = 0; q < s && e.first == int(s); ++q)
            for (const Event& o : by[q]) if (o.start < e.start + e.len && e.start < o.start + o.len) { e.first = int(q); break; }
    }
}

void summarise(Excerpt& e, std::array<std::vector<Event>, 5>& by) {
    findFirst(by);
    for (size_t s = 0; s < 5; ++s) {
        Excerpt::At& t = e.at[s];
        t.clicks = t.crackles = t.added = 0; t.signs = {};
        for (auto& q : by[s]) {
            ++(q.click ? t.clicks : t.crackles);
            if (q.first != int(s)) continue;
            ++t.added;
            for (size_t m = 0; m < size_t(kMeasures); ++m) t.signs[m] += q.f[m];
            const bool both = std::fabs(q.f[8]) > 0.9f;   // the same thing in both channels: seldom a click
            t.signs[16] += both; t.signs[17] += q.f[3] > 0.5f; t.signs[18] += q.f[14] > 0.9f; t.signs[19] += both && q.f[15] < 0.15f;
        }
    }
}

bool cleanExcerpts(const std::vector<AnalysedFace>& faces, const CleanOptions& o, std::vector<Excerpt*> todo, int threads, const Progress& progress) {
    if (threads <= 0) threads = cores();
    struct Work { int64_t from = 0, to = 0; std::vector<float> x; std::array<std::vector<Event>, 5> ev; std::once_flag read; };
    std::vector<Work> w(todo.size());
    std::atomic<bool> cancel{false};
    const auto one = [&](size_t k) {
        Excerpt& e = *todo[k / 5];
        Work& q = w[k / 5];
        const size_t s = k % 5;
        const AnalysedFace& f = faces[size_t(e.face)];
        const Source& src = *f.face->src;
        const size_t C = size_t(src.ch);
        const int64_t rate = src.rate;
        std::call_once(q.read, [&] {
            q.from = std::max<int64_t>(0, e.a - int64_t(kExBefore * double(rate))); q.to = std::min<int64_t>(src.frames, e.b + int64_t(kExAfter * double(rate)));
            const std::pair<int64_t, int64_t> again(0, src.frames);
            q.x.resize(size_t(q.to - q.from) * C);
            f.face->patched(*f.st, q.from, q.to - q.from, q.x.data(), &again);
        });
        std::vector<float> y = q.x;
        if (!vc::maxClean(y, src.ch, src.rate, params(o, int(s) + 1), {}, &cancel, nullptr, 1)) return;
        auto l = std::make_shared<Layer>();
        l->ch = src.ch; l->kind = "clean";
        l->addDiff(q.x.data(), y.data(), q.from, y.size() / C, std::max(8, int(rate / 2000)), e.a, e.b);
        q.ev[s] = measureRepairs(q.x, y, src.ch, src.rate, e.a - q.from, e.b - q.from);
        double changed = 0;
        for (auto& r : l->reps) changed += r.len;
        e.at[s].changed = changed / double(std::max<int64_t>(1, e.b - e.a));
        e.cleaned[s] = std::move(l);
    };
    if (!parallel(todo.size() * 5, threads, one, progress, cancel)) return false;
    for (size_t k = 0; k < todo.size(); ++k) { summarise(*todo[k], w[k].ev); todo[k]->mono = isMono(w[k].x, faces[size_t(todo[k]->face)].face->src->ch); }
    return true;
}
bool cleanExcerpt(const AnalysedFace& f, const CleanOptions& o, Excerpt& e, const Progress& progress) {
    Excerpt x = e;
    x.face = 0;
    if (!cleanExcerpts({f}, o, {&x}, 0, progress)) return false;
    x.face = e.face;
    e = std::move(x);
    return true;
}

// ---- Choice of the excerpts ----
std::vector<size_t> drawOrder(const std::vector<Window>& w, uint64_t seed, size_t count) {
    Dice d(seed);
    std::array<std::vector<size_t>, 9> h;
    for (size_t i = 0; i < w.size(); ++i) h[size_t(w[i].third * 3 + w[i].kind)].push_back(i);
    for (auto& v : h) {
        for (size_t i = v.size(); i > 1; --i) std::swap(v[i - 1], v[d.below(i)]);
    }
    std::vector<size_t> out;
    std::array<size_t, 9> used{};
    count = std::min(count, w.size());
    while (out.size() < count) {
        // The kind of passage the furthest behind its share; each one at least once.
        size_t best = 9;
        double most = -1e9;
        for (size_t s = 0; s < 9; ++s) if (used[s] < h[s].size()) {
            const double late = double(h[s].size()) * double(out.size() + 1) / double(w.size()) - double(used[s]) + (used[s] ? 0 : 10);
            if (late > most + 1e-9) { most = late; best = s; }
        }
        out.push_back(h[best][used[best]++]);
    }
    return out;
}

// ---- Statistics ----
Advice advise(std::vector<Excerpt>& ex, const std::vector<Window>& all, uint64_t seed) {
    Advice r;
    if (ex.empty()) return r;
    std::array<double, 9> N{}, n{};
    for (auto& w : all) N[size_t(w.third * 3 + w.kind)] += 1;
    for (auto& e : ex) n[size_t(e.third * 3 + e.kind)] += 1;
    for (auto& e : ex) { const size_t s = size_t(e.third * 3 + e.kind); e.weight = std::max(1.0, N[s]) / n[s]; }
    // Mono: what compares both channels says nothing, the average of the bench takes its place.
    size_t monos = 0;
    for (auto& e : ex) monos += e.mono;
    const bool mono = 2 * monos > ex.size();
    struct Row { std::array<std::array<double, 5>, 4> v{}; std::array<double, 5> cost{}; int outside = 0; };   // clicks, crackles, changed, harm
    const auto total = [&](const std::vector<int>& times) {
        Row t;
        double sec = 0;
        std::array<double, 5> n{};
        std::array<std::array<double, kSigns>, 5> g{};
        for (size_t i = 0; i < ex.size(); ++i) if (times[i]) {
            const double w = ex[i].weight * times[i];
            sec += w * ex[i].sec;
            for (size_t s = 0; s < 5; ++s) {
                const auto& a = ex[i].at[s];
                t.v[0][s] += w * a.clicks; t.v[1][s] += w * a.crackles; t.v[2][s] += w * a.changed * ex[i].sec;
                n[s] += w * a.added;
                for (size_t m = 0; m < size_t(kSigns); ++m) g[s][m] += w * a.signs[m];
            }
        }
        const double min = std::max(sec, 1e-9) / 60;
        // What the model is given: the average repair added by this strength, the average one
        // of strength 1, and how many each strength adds per minute.
        std::array<double, anw::kIn> x{};
        for (size_t s = 0; s < 5; ++s) {
            n[s] /= min;
            for (auto& q : g[s]) q *= n[s] > 0 ? std::min(1.0, n[s] / 25) / (n[s] * min) : 0;
            t.v[0][s] /= min; t.v[1][s] /= min; t.v[2][s] /= sec;
        }
        const auto model = [&](const float* w, size_t s) {
            for (size_t m = 0; m < size_t(kSigns); ++m) { x[m] = g[s][m]; x[size_t(kSigns) + m] = g[0][m]; }
            for (size_t q = 0; q < 5; ++q) x[size_t(2 * kSigns) + q] = std::log1p(n[q]);
            x[size_t(2 * kSigns) + 5] = double(s);
            if (mono) for (size_t m : {8, 15, 16, 19}) for (size_t k : {m, m + size_t(kSigns)}) x[k] = anw::kMean[k];
            double y = w[anw::kIn];
            for (size_t m = 0; m < size_t(anw::kIn); ++m) {
                const double v = std::clamp(x[m], double(anw::kLeast[m]), double(anw::kMost[m])), wide = 0.05 * double(anw::kMost[m] - anw::kLeast[m]);
                t.outside += s == 4 && (x[m] < v - wide || x[m] > v + wide);
                y += w[m] * v;
            }
            return y;
        };
        for (size_t s = 0; s < 5; ++s) {
            // (a strength that repairs nothing more changes nothing)
            const bool more = n[s] > 0;
            t.v[3][s] = std::max(s ? t.v[3][s - 1] : 0.0, more ? std::expm1(std::clamp(model(anw::kHarm, s), 0.0, 8.0)) : 0.0);
            if (s) t.cost[s] = t.cost[s - 1] + (more ? model(anw::kStep, s) : 0.0);
        }
        return t;
    };
    // The gentlest strength among those as good as the best.
    const auto pick = [](const Row& t) { const double least = *std::min_element(t.cost.begin(), t.cost.end()); int b = 0; while (t.cost[size_t(b)] > least + 0.05) ++b; return b + 1; };
    const Row m = total(std::vector<int>(ex.size(), 1));
    r.strength = pick(m);
    r.cost = m.cost;
    for (size_t s = 0; s < 5; ++s) r.risk[s] = m.v[3][s] < anw::kLow ? 0 : m.v[3][s] < anw::kHigh ? 1 : 2;
    r.protect = r.risk[0] == 2 ? 2 : 1;   // music in danger even at strength 1
    // Bootstrap: the excerpts drawn again, with replacement.
    constexpr size_t B = 1000;
    Dice d(seed ^ 0x9e3779b97f4a7c15ull);
    std::vector<Row> draws;
    draws.reserve(B);
    size_t same = 0;
    for (size_t q = 0; q < B; ++q) {
        std::vector<int> times(ex.size(), 0);
        for (size_t i = 0; i < ex.size(); ++i) ++times[d.below(ex.size())];
        draws.push_back(total(times));
        // (one unit of the cost is a clear error)
        const auto& c = draws.back().cost;
        same += c[size_t(r.strength - 1)] - *std::min_element(c.begin(), c.end()) < 0.3;
    }
    r.stable = double(same) / double(B);
    // Bench: a clear margin or a very low risk, 8 clear errors out of 100; otherwise 18 (mono: 5 out of 28).
    double next = 1e9;
    for (size_t s = 0; s < 5; ++s) if (int(s) + 1 != r.strength) next = std::min(next, m.cost[s] - m.cost[size_t(r.strength - 1)]);
    r.outside = m.outside / 2;   // (two models)
    r.confidence = ex.size() < 6 || r.stable < 0.7 || r.outside > 3 || r.risk[size_t(r.strength - 1)] == 2 ? 0 : r.stable >= 0.9 && !r.outside && !mono && (next >= 0.4 || m.v[3][size_t(r.strength - 1)] < 1) ? 2 : 1;
    std::array<Range, 5>* to[4] = {&r.clicks, &r.crackles, &r.changed, &r.harm};
    // Few excerpts: a little wider, as Student's distribution asks.
    const double K = double(ex.size()), wide = K > 1 ? std::sqrt(K / (K - 1)) * (1.96 + 2.4 / (K - 1)) / 1.96 : 1;
    std::vector<double> v(B);
    for (size_t k = 0; k < 4; ++k) for (size_t s = 0; s < 5; ++s) {
        for (size_t q = 0; q < B; ++q) v[q] = draws[q].v[k][s];
        std::sort(v.begin(), v.end());
        const double c = m.v[k][s];
        (*to[k])[s] = {c, std::max(0.0, c - wide * std::max(0.0, c - v[B / 40])), c + wide * std::max(0.0, v[B - 1 - B / 40] - c)};
    }
    return r;
}

std::vector<std::pair<int, bool>> toJudge(const std::vector<Excerpt>& ex, int count, int random, uint64_t seed) {
    std::vector<int> o(ex.size());
    std::iota(o.begin(), o.end(), 0);
    const auto apart = [&](int i) { double v = 0; for (size_t s = 1; s < 5; ++s) v += ex[size_t(i)].at[s].added; return v; };
    std::stable_sort(o.begin(), o.end(), [&](int a, int b) { return apart(a) > apart(b); });
    std::vector<std::pair<int, bool>> r;
    const size_t first = size_t(std::max(0, count - random));
    for (size_t i = 0; i < o.size() && i < first; ++i) r.push_back({o[i], false});
    std::vector<int> rest(o.begin() + std::ptrdiff_t(r.size()), o.end());
    Dice d(seed + 7);
    while (!rest.empty() && int(r.size()) < count) { const size_t i = d.below(rest.size()); r.push_back({rest[i], true}); rest.erase(rest.begin() + std::ptrdiff_t(i)); }
    return r;
}

// ---- The whole music, with the real-time engine ----
namespace {
struct Cell { double clicks = 0, level = 0, attack = 0; };   // level: mean square of the cleaned sound
// n cells of `len` frames from `a`.
std::vector<Cell> listen(const AnalysedFace& f, const CleanOptions& o, int64_t a, int64_t len, size_t n) {
    const Source& src = *f.face->src;
    const size_t C = size_t(src.ch);
    const std::pair<int64_t, int64_t> again(0, src.frames);
    const int64_t from = std::max<int64_t>(0, a - 2 * int64_t(src.rate)), to = a + len * int64_t(n);   // 2 s to settle
    std::vector<float> x(size_t(to - from) * C);
    f.face->patched(*f.st, from, to - from, x.data(), &again);
    vc::Chain ch;
    std::vector<Cell> out(n);
    if (!ch.prepare(src.rate, src.ch)) return out;
    ch.setParams(params(o, 3));
    constexpr size_t B = 512;
    std::vector<float> in(B * C), res(B * C);
    std::vector<const float*> ip(C);
    std::vector<float*> op(C);
    for (size_t c = 0; c < C; ++c) { ip[c] = &in[c * B]; op[c] = &res[c * B]; }
    const int hop = int(src.rate / 100);
    const double k = std::exp(-2 * kPi * 60 / double(src.rate));   // above 60 Hz
    std::vector<double> lp(C, 0.0), last(C, 0.0);
    std::array<double, 5> before{};
    double e = 0, g = 0;
    int inHop = 0, hops = 0;
    uint64_t c0 = 0;
    const auto count = [&] { return ch.declickStats().repaired + ch.decrackleStats().repaired; };
    for (int64_t t = from; t < to;) {
        const int64_t edge = t < a ? a : a + ((t - a) / len + 1) * len;
        const size_t m = size_t(std::min<int64_t>(int64_t(B), edge - t));
        if (t == a) c0 = count();
        for (size_t i = 0; i < m; ++i) for (size_t c = 0; c < C; ++c) in[c * B + i] = x[(size_t(t - from) + i) * C + c];
        ch.process(ip.data(), op.data(), int(m));
        Cell* w = t >= a ? &out[size_t((t - a) / len)] : nullptr;
        for (size_t i = 0; i < m; ++i) {
            for (size_t c = 0; c < C; ++c) {
                const double v = res[c * B + i];
                lp[c] = (1 - k) * v + k * lp[c];
                const double h = v - lp[c], d = v - last[c];
                last[c] = v; e += h * h; g += d * d;
            }
            if (++inHop == hop) {
                const double av = std::accumulate(before.begin(), before.end(), 0.0) / 5 + 1e-7 * hop;
                if (w) { w->level += e; if (hops > 5) w->attack += std::max(0.0, std::log(g / av) - std::log(4.0)); }
                before[size_t(hops++ % 5)] = g;
                e = g = 0; inHop = 0;
            }
        }
        t += int64_t(m);
        if (w && t == edge) { const uint64_t c1 = count(); w->clicks = double(c1 - c0); c0 = c1; w->level /= double(len) * double(C); }
    }
    return out;
}
} // namespace

bool analyse(const std::vector<AnalysedFace>& faces, const CleanOptions& o, Analysis& out, const Progress& progress, std::string& err, int threads) {
    if (threads <= 0) threads = cores();
    std::atomic<bool> cancel{false};
    double shown = 0;
    const auto say = [&](double v) { shown = std::max(shown, std::min(v, 0.999)); return !progress || progress(shown); };
    uint64_t seed = 21;
    for (auto& f : faces) for (char c : f.face->src->hash) seed = (seed ^ uint8_t(c)) * 1099511628211ull;
    // 1. Everything, fast.
    struct Block { int face; int64_t a, len; size_t n; int kind; std::vector<Cell> c; };   // kind: 0 music, 1 what is left at its end, 2 groove alone
    std::vector<Block> todo;
    out = Analysis();
    out.faces.resize(faces.size());
    std::vector<std::pair<int64_t, int64_t>> music;
    for (size_t i = 0; i < faces.size(); ++i) {
        const Source& s = *faces[i].face->src;
        const TrimInfo t = findTrim(s);
        const int64_t R = s.rate, A = std::max(t.a, faces[i].st->trimA), E = std::min(t.b, faces[i].st->trimB);
        int64_t len = int64_t(kExSec * double(R));
        if (E - A < 2 * len) len = std::max<int64_t>(1, E - A);   // very short recording: one excerpt
        for (int64_t a = A; a + len <= E && E > A; a += 5 * len) todo.push_back({int(i), a, len, size_t(std::min<int64_t>(5, (E - a) / len)), 0, {}});
        if (const int64_t rest = E > A ? (E - A) % len : 0; rest > R / 2) todo.push_back({int(i), E - rest, rest, 1, 1, {}});
        // The groove without music: before and after (not the second next to the music).
        for (const auto& [g0, g1] : {std::pair<int64_t, int64_t>{0, t.a - R}, {t.b + R, s.frames}})
            for (int64_t a = g0; a + R <= g1; a += 30 * R) todo.push_back({int(i), a, R, size_t(std::min<int64_t>(30, (g1 - a) / R)), 2, {}});
    }
    if (!parallel(todo.size(), threads, [&](size_t i) { todo[i].c = listen(faces[size_t(todo[i].face)], o, todo[i].a, todo[i].len, todo[i].n); },
                  [&](double v) { return say(0.35 * v); }, cancel)) { err = "cancelled"; return false; }
    std::vector<Window> all;
    for (size_t i = 0; i < faces.size(); ++i) {
        const double R = faces[i].face->src->rate;
        std::vector<double> lv, at, gl;
        std::vector<Cell> gr;
        std::vector<Window> w;
        for (auto& b : todo) if (b.face == int(i)) for (size_t k = 0; k < b.n; ++k) {
            const Cell& c = b.c[k];
            if (b.kind == 2) { gr.push_back(c); gl.push_back(c.level); continue; }
            out.faces[i].sec += double(b.len) / R; out.faces[i].clicks += c.clicks;
            if (b.kind == 1) continue;
            Window q;
            q.face = int(i); q.a = b.a + int64_t(k) * b.len; q.b = q.a + b.len;
            w.push_back(q); lv.push_back(c.level); at.push_back(c.attack);
        }
        // Third of the music with the most attacks; the rest: calm or loud.
        const auto at_ = [](std::vector<double> v, double q) { const size_t k = std::min(v.size() - 1, size_t(q * double(v.size()))); std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(k), v.end()); return v[k]; };
        if (!w.empty()) {
            const double high = at_(at, 2.0 / 3);
            std::vector<double> rest;
            for (size_t k = 0; k < w.size(); ++k) if (at[k] < high) rest.push_back(lv[k]);
            const double mid = rest.empty() ? 0 : at_(rest, 0.5);
            for (size_t k = 0; k < w.size(); ++k) { w[k].third = int(k * 3 / w.size()); w[k].kind = at[k] >= high ? 2 : lv[k] >= mid ? 1 : 0; }
            all.insert(all.end(), w.begin(), w.end());
        }
        // Stylus set down, hand on the arm: much louder than the groove, left out.
        if (gl.size() >= 3) {
            const double lim = 30 * at_(gl, 0.5) + 1e-12;
            for (auto& c : gr) if (c.level <= lim) { out.grooveSec += 1; out.grooveClicks = std::max(0.0, out.grooveClicks) + c.clicks; }
        }
        out.heard += out.faces[i].sec; out.clicksPerMin += out.faces[i].clicks;
    }
    if (out.grooveSec > 0) out.grooveClicks *= 60 / out.grooveSec;
    if (all.empty() || out.heard < 3) { err = "short"; return false; }
    out.clicksPerMin *= 60 / out.heard;
    // 2. Excerpts, by groups of a fixed size (the result does not depend on the computer).
    constexpr size_t kFirst = 12, kMore = 6, kMost = 24;
    const std::vector<size_t> order = drawOrder(all, seed, kMost);
    size_t have = 0;
    for (;;) {
        const size_t add = std::min(order.size() - have, have ? kMore : kFirst), goal = std::min(order.size(), have + add + kMore);
        for (size_t i = have; i < have + add; ++i) {
            const Window& w = all[order[i]];
            Excerpt e;
            e.face = w.face; e.a = w.a; e.b = w.b; e.third = w.third; e.kind = w.kind;
            e.sec = double(w.b - w.a) / double(faces[size_t(w.face)].face->src->rate);
            out.ex.push_back(std::move(e));
        }
        std::vector<Excerpt*> now;
        for (size_t i = 0; i < add; ++i) now.push_back(&out.ex[have + i]);
        if (!cleanExcerpts(faces, o, now, threads, [&](double v) { return say(0.35 + 0.65 * (double(have) + v * double(add)) / double(std::max<size_t>(goal, 1))); })) { err = "cancelled"; return false; }
        have += add;
        out.advice = advise(out.ex, all, seed);
        if (have >= order.size()) { out.stop = have == all.size() ? 1 : 2; break; }
        // Precise enough? The advice holds, and the number of repairs is known within 20 %.
        const size_t s = size_t(out.advice.strength - 1);
        const double v = out.advice.clicks[s].v + out.advice.crackles[s].v, half = std::max(out.advice.clicks[s].hi - out.advice.clicks[s].lo, out.advice.crackles[s].hi - out.advice.crackles[s].lo) / 2;
        if (out.advice.stable >= 0.95 && half <= std::max(2.0, 0.2 * v)) break;
    }
    return true;
}

} // namespace vcs
