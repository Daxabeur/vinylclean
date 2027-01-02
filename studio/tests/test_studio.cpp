// VinylClean Studio — tests: every operation on sounds whose right answer is known.
//   vinylclean-studio-tests [folder for the temporary files [anything: only the analysis]]
#include "album.h"
#include "analyse.h"
#include "fft.h"
#include "longclean.h"
#include "platform.h"
#include "presets.h"
#include "session.h"
#include "synth.h"

#include <FLAC/metadata.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

using namespace vcs;

static int gFail = 0, gPass = 0;
static void check(bool ok, const char* what) { std::printf("  [%s] %s\n", ok ? " OK " : "FAIL", what); std::fflush(stdout); (ok ? gPass : gFail)++; }
static std::string gDir;

static std::vector<float> music(double fs, double sec, unsigned seed, float level = 0.35f) {
    auto x = vctest::synthStereo(fs, size_t(fs * sec), vctest::kPiano | vctest::kBrass | vctest::kVoice, seed);
    float pk = 1e-9f; for (float v : x) pk = std::max(pk, std::fabs(v));
    for (auto& v : x) v *= level / pk;
    return x;
}
static std::string wav(const char* name, const std::vector<float>& x, unsigned rate, int bits, int ch = 2, const char* fmt = "wav") {
    const std::string p = gDir + "/" + name;
    std::string err;
    auto w = Writer::create(p, fmt, rate, ch, bits, x.size() / size_t(ch), false, nullptr, err);
    if (!w || !w->write(x.data(), x.size() / size_t(ch)) || !w->close()) { std::printf("cannot write %s\n", p.c_str()); std::exit(2); }
    return p;
}
static std::shared_ptr<Face> open(const std::string& p) {
    std::string err;
    auto s = Source::open(p, gDir, {}, err);
    if (!s) { std::printf("cannot open %s: %s\n", p.c_str(), err.c_str()); std::exit(2); }
    return std::make_shared<Face>(s);
}
static std::vector<float> whole(const Face& f, View v = View::After) { std::vector<float> x(size_t(f.src->frames) * size_t(f.src->ch)); f.render(*f.state(), v, 0, f.src->frames, x.data()); return x; }
static double snr(const std::vector<float>& ref, const std::vector<float>& x, size_t a, size_t b) { double s = 1e-30, n = 1e-30; for (size_t i = a; i < b; ++i) { s += double(ref[i]) * ref[i]; n += double(x[i] - ref[i]) * (x[i] - ref[i]); } return 10 * std::log10(s / n); }
static Json J(const std::string& s) { Json j; if (!Json::parse(s, j)) { std::printf("bad JSON in the tests: %s\n", s.c_str()); std::exit(2); } return j; }
static std::string file(const std::string& p) { FILE* f = vcd::openUtf8(p, "rb"); std::string s; if (!f) return s; char b[65536]; for (size_t k; (k = std::fread(b, 1, sizeof b, f)) > 0;) s.append(b, k); std::fclose(f); return s; }

static void addClicks(std::vector<float>& x, double fs, int n, unsigned seed) {
    std::mt19937 g(seed);
    std::uniform_real_distribution<double> u(0, 1);
    const size_t N = x.size() / 2;
    for (int i = 0; i < n; ++i) {
        const size_t s = size_t((i + 0.3 + 0.4 * u(g)) * double(N) / n), L = size_t(fs * (0.0003 + 0.001 * u(g)));
        const double a = 0.15 + 0.3 * u(g), f = 2000 + 4000 * u(g);
        for (size_t k = 0; k < L && s + k < N; ++k) { const float c = float(a * std::exp(-4.0 * double(k) / double(L)) * std::cos(2 * kPi * f * double(k) / fs)); x[2 * (s + k)] += c; x[2 * (s + k) + 1] += 0.6f * c; }
    }
}

// As on a record: the two walls of the groove are not hit the same way.
static void addRealClicks(std::vector<float>& x, double fs, int n, unsigned seed) {
    std::vector<float> a(x.size(), 0.f), b = a;
    addClicks(a, fs, n, seed); addClicks(b, fs, n, seed);
    std::mt19937 g(seed + 1);
    std::uniform_real_distribution<float> u(-1.f, 1.f);
    const size_t each = x.size() / size_t(n);
    std::vector<float> l(size_t(n) + 1), r(size_t(n) + 1);
    for (auto& v : l) v = u(g);
    for (auto& v : r) v = u(g);
    for (size_t i = 0; i + 9 < x.size(); i += 2) { x[i] += l[i / each] * a[i]; x[i + 1] += r[i / each] * b[i + 8]; }
}

static void testFiles() {
    std::printf("1. Reading and writing\n");
    const auto m = music(44100, 3, 1);
    for (int bits : {16, 24, 32}) {
        const double sc = std::ldexp(1.0, bits - 1);
        std::vector<float> q = m;
        if (bits < 32) for (auto& v : q) v = float(std::nearbyint(v * sc) / sc);
        const auto f = open(wav("t.wav", q, 44100, bits));
        check(f->src->bits == bits && f->src->frames == int64_t(m.size() / 2) && whole(*f, View::Before) == q, bits == 16 ? "WAV 16 bits: read back bit for bit" : bits == 24 ? "WAV 24 bits: read back bit for bit" : "WAV 32 bits (float): read back bit for bit");
        if (bits < 32) { const auto g = open(wav("t.flac", q, 44100, bits, 2, "flac")); check(g->src->bits == bits && whole(*g, View::Before) == q && g->src->hash == f->src->hash, bits == 16 ? "FLAC 16 bits: same sound" : "FLAC 24 bits: same sound"); }
    }
    const auto f = open(gDir + "/t.flac");
    std::vector<float> a(2000), b = whole(*f, View::Before);
    f->src->read(-500, 1000, a.data());
    bool ok = true;
    for (int i = 0; i < 500; ++i) ok = ok && a[size_t(2 * i)] == 0;
    for (int i = 500; i < 1000; ++i) ok = ok && a[size_t(2 * i)] == b[size_t(2 * (i - 500))];
    check(ok, "Silence before the beginning, then the sound");
    std::string err;
    FILE* t = vcd::openUtf8(gDir + "/bad.flac", "wb"); std::fputs("this is not music", t); std::fclose(t);
    check(!Source::open(gDir + "/bad.flac", gDir, {}, err) && err == "unreadable", "A wrong file is refused");
}

static void testClean() {
    std::printf("2. Automatic cleaning: layers, zones, undo\n");
    const double fs = 44100;
    auto x = music(fs, 14, 2);
    addClicks(x, fs, 40, 5);
    for (auto& v : x) v = float(std::nearbyint(v * 8388608.0) / 8388608.0);
    const auto f = open(wav("c.wav", x, 44100, 24));
    CleanOptions o;
    std::string err;
    auto l = cleanFace(*f, *f->state(), 0, f->src->frames, o, {}, err);
    // Reference: "Maximum quality" of vinylclean on the whole recording.
    vc::ChainParams p = vc::defaultChainParams();
    std::vector<float> ref;
    size_t at = 0;
    vc::LongCleanIO io;
    io.read = [&](float* b, size_t n) { const size_t m = std::min(n, x.size() / 2 - at); std::copy(x.begin() + long(2 * at), x.begin() + long(2 * (at + m)), b); at += m; return m; };
    io.put = [&](const float* c, const float*, size_t n) { ref.insert(ref.end(), c, c + 2 * n); return true; };
    vc::maxCleanLong(2, 44100, p, x.size() / 2, io);
    std::map<int, std::shared_ptr<Layer>> all{{1, l}};
    l->id = 1;
    f->setState(f->build(J("{\"layers\":[{\"id\":1}]}"), all));
    const auto y = whole(*f);
    check(l->reps.size() >= 30 && y == ref, "Whole side: same result as \"Maximum quality\", bit for bit");
    std::vector<float> rem = whole(*f, View::Removed);
    bool ok = true;
    for (size_t i = 0; i < x.size(); ++i) ok = ok && rem[i] == x[i] - y[i];
    check(ok, "\"Removed\" = original − cleaned");
    // One repair put back.
    const Repair& r = l->reps[5];
    f->setState(f->build(J("{\"layers\":[{\"id\":1,\"off\":[5]}]}"), all));
    auto z = whole(*f);
    ok = true; bool rest = true;
    for (size_t i = 0; i < x.size(); ++i) { const int64_t k = int64_t(i / 2); if (k >= r.start && k < r.start + r.len) ok = ok && z[i] == x[i]; else rest = rest && z[i] == y[i]; }
    check(ok && rest, "\"It was music\": this repair only is undone");
    // Protected zone.
    const int64_t za = 5 * 44100, zb = 9 * 44100;
    f->setState(f->build(J("{\"layers\":[{\"id\":1}],\"protect\":[[220500,396900]],\"rumble\":{\"on\":true,\"fc\":20},\"hum\":{\"on\":true,\"freqs\":[50,100]},\"balance\":2}"), all));
    z = whole(*f);
    ok = true; size_t out = 0;
    for (size_t i = 0; i < x.size(); ++i) { const int64_t k = int64_t(i / 2); if (k >= za && k < zb) ok = ok && z[i] == x[i]; else out += z[i] != x[i]; }
    check(ok && out > 100000, "Protected zone: not one sample changed, even with every filter on");
    f->setState(f->build(J("{}"), all));
    check(whole(*f) == x, "Everything undone: the original, bit for bit");
    // A selection only.
    const int64_t a = 4 * 44100, b = 8 * 44100;
    auto s = cleanFace(*f, *f->state(), a, b, o, {}, err);
    ok = s->reps.size() > 5;
    for (auto& q : s->reps) ok = ok && q.start >= a && q.start < b;
    check(ok, "Selection: repairs only inside it");
    // Selection cleaned again after the whole side: hand repairs stay, old ones are replaced.
    s->id = 2; all[2] = s;
    f->setState(f->build(J("{\"layers\":[{\"id\":1,\"cuts\":[[176400,352800]]},{\"id\":2}]}"), all));
    z = whole(*f);
    ok = true;
    for (size_t i = 0; i < x.size(); ++i) { const int64_t k = int64_t(i / 2); if (k < a || k >= b + 200) ok = ok && z[i] == y[i]; }
    check(ok, "Selection over a cleaned side: nothing changes elsewhere");
    int calls = 0;
    check(!cleanFace(*f, *f->state(), 0, f->src->frames, o, [&](double) { return ++calls < 3; }, err) && err == "cancelled", "Cancelled when asked");
    // Reading by pieces = reading at once (playback).
    f->setState(f->build(J("{\"layers\":[{\"id\":1}],\"rumble\":{\"on\":true,\"fc\":25},\"hum\":{\"on\":true,\"freqs\":[50,150]}}"), all));
    const auto st = f->state();
    Stream one, two;
    std::vector<float> A(2 * 200000), B(2 * 200000);
    f->render(*st, View::After, 100000, 200000, A.data(), &one);
    for (int i = 0; i < 200000; i += 7001) f->render(*st, View::After, 100000 + i, std::min(7001, 200000 - i), &B[size_t(2 * i)], &two);
    check(A == B, "Filters: no join between two readings");
}

static void testRepairs() {
    std::printf("3. Repairs by hand, clipped peaks, retouching\n");
    const double fs = 48000;
    std::string err;
    auto x = music(fs, 8, 3);
    auto d = x;
    double worst = 1e9;
    for (int k = 0; k < 6; ++k) { const size_t s = size_t(fs * (1 + k)); for (size_t i = 0; i < 96; ++i) { d[2 * (s + i)] += (i % 7 < 3 ? 0.4f : -0.5f); } }
    auto f = open(wav("h.wav", d, 48000, 32));
    for (int k = 0; k < 6; ++k) {
        const int64_t s = int64_t(fs * (1 + k));
        auto l = handRepair(*f, *f->state(), s, s + 96, 1, err);
        l->id = 1;
        std::map<int, std::shared_ptr<Layer>> all{{1, l}};
        f->setState(f->build(J("{\"layers\":[{\"id\":1}]}"), all));
        const auto y = whole(*f);
        std::vector<float> rl, yl;
        for (int64_t i = s; i < s + 96; ++i) { rl.push_back(x[size_t(2 * i)]); yl.push_back(y[size_t(2 * i)]); }
        worst = std::min(worst, snr(rl, yl, 0, 96));
        if (l->reps.size() != 1 || l->reps[0].chans != 1) worst = -99;
        f->setState(f->build(J("{}"), all));
    }
    std::printf("      worst of 6 scratches of 2 ms: %.1f dB\n", worst);
    check(worst > 10, "Repair by hand: 2 ms rebuilt, on the chosen channel only");
    f->setState(f->build(J("{\"protect\":[[48000,96000]]}"), {}));
    check(!handRepair(*f, *f->state(), 50000, 50100, 3, err) && err == "protected", "Repair by hand refused in a protected zone");
    f->setState(f->build(J("{}"), {}));
    check(!handRepair(*f, *f->state(), 0, 48000, 3, err) && err == "too_long", "Repair by hand refused when the selection is too long");

    // Clipping at 70 % of the peak.
    auto loud = music(fs, 6, 4, 1.0f);
    auto cl = loud;
    for (auto& v : cl) v = std::clamp(v, -0.7f, 0.7f);
    auto g = open(wav("k.wav", cl, 48000, 32));
    const ClipInfo ci = findClipping(*g, *g->state(), 0.995, {});
    auto l = declip(*g, *g->state(), 0.995, {}, err);
    l->id = 1;
    std::map<int, std::shared_ptr<Layer>> all{{1, l}};
    g->setState(g->build(J("{\"layers\":[{\"id\":1}]}"), all));
    const auto y = whole(*g);
    double e0 = 0, e1 = 0; size_t bad = 0;
    for (size_t i = 0; i < loud.size(); ++i) { e0 += std::pow(double(cl[i]) - loud[i], 2); e1 += std::pow(double(y[i]) - loud[i], 2); if (std::fabs(cl[i]) < 0.69f && y[i] != cl[i]) ++bad; if (std::fabs(y[i]) + 1e-6 < std::fabs(cl[i])) ++bad; }
    std::printf("      %d clipped peaks, error reduced by %.1f dB\n", ci.peaks, 10 * std::log10(e0 / e1));
    check(ci.peaks > 20 && e1 < e0 * 0.1 && !bad, "Clipped peaks: error divided by more than 3, the rest untouched");
    check(findClipping(*open(wav("n.wav", loud, 48000, 24)), FaceState(), 0.995, {}).peaks <= 2, "No clipping seen on a clean recording");

    // A 3 kHz whistle of 0.4 s over the music.
    auto w = x;
    for (size_t i = 0; i < size_t(0.4 * fs); ++i) { const float v = float(0.05 * std::sin(2 * kPi * 3000 * double(i) / fs) * std::min(1.0, std::min(double(i), 0.4 * fs - double(i)) / 200)); w[2 * (size_t(3 * fs) + i)] += v; w[2 * (size_t(3 * fs) + i) + 1] += v; }
    auto q = open(wav("w.wav", w, 48000, 32));
    l = retouch(*q, *q->state(), int64_t(3 * fs), int64_t(3.4 * fs), 2800, 3200, 1, err);
    l->id = 1; all[1] = l;
    q->setState(q->build(J("{\"layers\":[{\"id\":1}]}"), all));
    const auto z = whole(*q);
    const size_t a = size_t(2 * 3 * fs), b = size_t(2 * 3.4 * fs);
    e0 = e1 = 0; bad = 0;
    for (size_t i = 0; i < x.size(); ++i) { if (i >= a && i < b) { e0 += std::pow(double(w[i]) - x[i], 2); e1 += std::pow(double(z[i]) - x[i], 2); } else if ((i + 8192 < a || i > b + 8192) && z[i] != w[i]) ++bad; }
    std::printf("      whistle reduced by %.1f dB\n", 10 * std::log10(e0 / e1));
    check(e1 < e0 * 0.05 && !bad, "Retouching: whistle removed, nothing changed elsewhere");
    // Steady noise: nothing to remove, neither in the middle nor at the edges of the recording.
    std::mt19937 rg(5);
    std::normal_distribution<float> nd(0, 0.05f);
    std::vector<float> no(size_t(2 * 6 * fs));
    for (auto& v : no) v = nd(rg);
    auto nf = open(wav("no.wav", no, 48000, 32));
    std::string lv;
    bool even = true;
    for (double t0 : {0.0, 0.05, 3.0, 5.8}) {
        l = retouch(*nf, *nf->state(), int64_t(t0 * fs), int64_t((t0 + 0.2) * fs), 2000, 4000, 1, err);
        l->id = 1; all[1] = l;
        const auto o = [&] { nf->setState(nf->build(J("{\"layers\":[{\"id\":1}]}"), all)); return whole(*nf); }();
        const auto pw = [&](const std::vector<float>& v) {   // 2-4 kHz band of the left side
            double e = 0;
            for (double f = 2200; f < 3900; f += 7) { double re = 0, im = 0; for (int64_t i = int64_t((t0 + 0.03) * fs); i < int64_t((t0 + 0.17) * fs); ++i) { re += v[size_t(2 * i)] * std::cos(2 * kPi * f * double(i) / fs); im += v[size_t(2 * i)] * std::sin(2 * kPi * f * double(i) / fs); } e += re * re + im * im; }
            return 10 * std::log10(e);
        };
        const double d = pw(o) - pw(no);
        even = even && d > -6;
        lv += (lv.empty() ? "" : ", ") + std::to_string(d).substr(0, 5);
        nf->setState(nf->build(J("{}"), all));
    }
    std::printf("      steady noise at 0, 0.05, 3 and 5.8 s of 6 s: %s dB\n", lv.c_str());
    check(even, "Retouching near the beginning or the end takes no more than in the middle");
}

static void testFilters() {
    std::printf("4. Hum, rumble, balance\n");
    const double fs = 44100;
    auto x = music(fs, 40, 6);
    std::mt19937 g(1); std::normal_distribution<float> n(0, 1e-4f);
    auto h = x;
    for (size_t i = 0; i < x.size() / 2; ++i) {
        const double t = double(i) / fs, v = 0.004 * std::sin(2 * kPi * 50.02 * t) + 0.002 * std::sin(2 * kPi * 100.04 * t + 1) + 0.0015 * std::sin(2 * kPi * 150.06 * t + 2);
        for (int c = 0; c < 2; ++c) h[2 * i + size_t(c)] += float(v) + n(g);
        if (i > 20 * 44100 && i < 28 * 44100) for (int c = 0; c < 2; ++c) h[2 * i + size_t(c)] -= x[2 * i + size_t(c)];   // 8 s of silence
    }
    auto f = open(wav("hum.wav", h, 44100, 24));
    const HumInfo hi = findHum(*f, {});
    std::printf("      base %.2f Hz, lines above their surroundings: %.0f %.0f %.0f %.0f dB\n", hi.base, hi.h[0].over, hi.h[1].over, hi.h[2].over, hi.h[3].over);
    check(std::fabs(hi.base - 50.02) < 0.06 && hi.h[0].over > 12 && hi.h[1].over > 12 && hi.h[2].over > 12 && hi.h[3].over < 9, "Hum found, with the right harmonics");
    f->setState(f->build(J("{\"hum\":{\"on\":true,\"width\":1,\"freqs\":[50.02,100.04,150.06]}}"), {}));
    const auto y = whole(*f);
    auto line = [&](const std::vector<float>& s, double fr) { double re = 0, im = 0; const size_t a = 22 * 44100, L = 4 * 44100; for (size_t i = 0; i < L; ++i) { const double w = 0.5 - 0.5 * std::cos(2 * kPi * double(i) / double(L)); re += w * s[2 * (a + i)] * std::cos(2 * kPi * fr * double(i) / fs); im += w * s[2 * (a + i)] * std::sin(2 * kPi * fr * double(i) / fs); } return 20 * std::log10(std::hypot(re, im) / double(L) * 4 + 1e-12); };
    check(line(h, 50.02) - line(y, 50.02) > 30 && line(h, 100.04) - line(y, 100.04) > 30, "Hum lowered by more than 30 dB");
    const auto hp = highPass(fs, 20);
    auto mag = [&](double fr) { std::complex<double> z = std::polar(1.0, -2 * kPi * fr / fs), r = 1; for (auto& b : hp) r *= (b.b0 + b.b1 * z + b.b2 * z * z) / (1.0 + b.a1 * z + b.a2 * z * z); return 20 * std::log10(std::abs(r)); };
    check(mag(5) < -45 && std::fabs(mag(20) + 3.01) < 0.1 && mag(60) > -0.1, "Rumble filter: −45 dB at 5 Hz, −3 dB at 20 Hz, nothing at 60 Hz");
    f->setState(f->build(J("{\"balance\":3}"), {}));
    const auto b = whole(*f);
    check(std::fabs(20 * std::log10(std::fabs(b[88200] / h[88200])) + 3) < 0.02 && std::fabs(b[88201] - h[88201]) < 1e-6, "Balance: the left side is lowered by 3 dB, the right one is untouched");
}

static void testTracks() {
    std::printf("5. Start, end, tracks\n");
    const double fs = 44100;
    std::mt19937 g(3); std::normal_distribution<float> n(0, 1.f);
    std::vector<float> x;
    auto noise = [&](double s, float a) { for (size_t i = 0; i < size_t(s * fs) * 2; ++i) x.push_back(a * n(g)); };
    std::vector<double> starts, dur{60, 45, 70, 50};
    noise(12, 6e-4f);
    for (size_t i = 0; i < 300; ++i) x[2 * (size_t(0.5 * fs) + i)] += 0.5f;   // the stylus is set down
    for (size_t k = 0; k < dur.size(); ++k) {
        starts.push_back(double(x.size() / 2) / fs);
        auto m = music(fs, dur[k], unsigned(10 + k));
        for (auto& v : m) v += 6e-4f * n(g);
        x.insert(x.end(), m.begin(), m.end());
        if (k + 1 < dur.size()) noise(k == 1 ? 0.1 : 2.5, 6e-4f);   // the 2nd and 3rd tracks run into each other
    }
    const double end = double(x.size() / 2) / fs;
    noise(15, 6e-4f);
    const auto f = open(wav("side.wav", x, 44100, 16));
    const TrimInfo t = findTrim(*f->src);
    std::printf("      music from %.2f to %.2f s; found %.2f to %.2f s\n", starts[0], end, double(t.a) / fs, double(t.b) / fs);
    check(double(t.a) / fs <= starts[0] && double(t.a) / fs > starts[0] - 1.5 && double(t.b) / fs >= end - 0.3 && double(t.b) / fs < end + 3, "Empty beginning and end found (a noise of the stylus does not count)");
    const auto m = findTracks(*f->src, t.a, t.b, dur);
    bool ok = m.size() == 4;
    for (size_t k = 0; ok && k < 4; ++k) { std::printf("      track %zu: %.2f s, found %.2f s%s\n", k + 1, starts[k], double(m[k].t) / fs, m[k].doubt ? " (to check)" : ""); }
    check(ok && std::fabs(double(m[1].t) / fs - starts[1]) < 0.6 && std::fabs(double(m[3].t) / fs - starts[3]) < 0.6 && !m[1].doubt && !m[3].doubt, "Tracks separated by a silence: found");
    check(ok && std::fabs(double(m[2].t) / fs - starts[2]) < 7 && m[2].doubt, "Tracks that run into each other: near, and marked as doubtful");
    const auto s = findTracks(*f->src, t.a, t.b, {});
    check(s.size() == 3 && std::fabs(double(s[1].t) / fs - starts[1]) < 0.6, "Without durations: by the silences alone");
    // A whole album in one file: 4 sides end to end, long silences between them, durations slightly
    // wrong (a turntable a little slow), some tracks that run into each other.
    const std::vector<double> da{58, 41, 66, 47, 52, 39, 61, 44, 55, 49, 63, 42};
    const std::set<size_t> br{3, 6, 9}, joined{2, 5, 8, 11};
    std::vector<float> y;
    std::vector<double> st;
    auto quiet = [&](double sec) { for (size_t i = 0; i < size_t(sec * fs) * 2; ++i) y.push_back(6e-4f * n(g)); };
    const auto base = music(fs, 70, 40);
    quiet(6);
    for (size_t k = 0; k < da.size(); ++k) {
        if (k == 6) y.insert(y.end(), size_t(12 * fs) * 2, 0.f), quiet(9);   // a true silence, then the groove
        else if (k) quiet(br.count(k) ? 14 + 5 * double(k) / 3 : joined.count(k) ? 0.1 : 3);
        st.push_back(double(y.size() / 2) / fs);
        for (size_t i = 0; i < size_t(da[k] * 1.012 * fs) * 2; ++i) y.push_back(base[i] + 6e-4f * n(g));
    }
    quiet(12);
    const auto al = open(wav("album.wav", y, 44100, 16));
    const TrimInfo ta = findTrim(*al->src);
    const auto ma = findTracks(*al->src, ta.a, ta.b, da, br);
    double worst = 0, worstJ = 0;
    bool sure = ma.size() == da.size();
    for (size_t k = 0; sure && k < da.size(); ++k) {
        const double e = std::fabs(double(ma[k].t) / fs - st[k]);
        std::printf("      album, track %zu: %.1f s, found %.1f s%s\n", k + 1, st[k], double(ma[k].t) / fs, ma[k].doubt ? " (to check)" : "");
        (joined.count(k) ? worstJ : worst) = std::max(joined.count(k) ? worstJ : worst, e);
        if (joined.count(k) != size_t(ma[k].doubt)) sure = false;
    }
    check(sure && worst < 0.6 && worstJ < 7, "All the sides in one file: every track found, through the long silences between sides");
    // No duration at all (frequent): the new sides are put on the longest silences.
    const auto mu = findTracks(*al->src, ta.a, ta.b, std::vector<double>(8, 0), {2, 4, 6});
    bool side = mu.size() == 8;
    for (size_t k = 1; side && k < 4; ++k) side = std::fabs(double(mu[2 * k].t) / fs - st[3 * k]) < 0.6;
    check(side, "Same file without durations: the new sides are at the longest silences");
}

static void testLoudness() {
    std::printf("6. Loudness\n");
    for (unsigned r : {44100u, 48000u, 96000u}) {
        // EBU Tech 3341, case 1: 1 kHz at −23 dBFS on both channels = −23 LUFS.
        Loudness l(r, 2);
        std::vector<float> x(size_t(r) * 20 * 2);
        for (size_t i = 0; i < x.size() / 2; ++i) x[2 * i] = x[2 * i + 1] = float(std::pow(10, -23 / 20.0) * std::sin(2 * kPi * 1000 * double(i) / r));
        for (size_t i = 0; i < x.size() / 2; i += 1000) l.add(&x[2 * i], std::min<size_t>(1000, x.size() / 2 - i));
        check(std::fabs(l.lufs() + 23) < 0.1, r == 44100 ? "44.1 kHz: −23 LUFS" : r == 48000 ? "48 kHz: −23 LUFS" : "96 kHz: −23 LUFS");
    }
    // True peak: sine at a quarter of the rate, sampled 45° away from its peaks (samples at −3 dB).
    Loudness t(48000, 1);
    std::vector<float> x(48000);
    for (size_t i = 0; i < x.size(); ++i) x[i] = float(0.5 * std::sin(kPi / 2 * double(i) + kPi / 4) * std::min(1.0, double(std::min(i, x.size() - i)) / 4800));
    t.add(x.data(), x.size());
    check(std::fabs(20 * std::log10(t.truePeak() / 0.5)) < 0.2, "True peak found between the samples");
}

// Marks in the wrong place, names that would collide, untouched samples of a 16-bit recording.
static void testPlan(Json d, Session& s) {
    std::vector<FaceRef> fr;
    const auto plan = [&] { s.setDoc(d); s.faces(d, fr); return planAlbum(d, fr); };
    const auto warned = [](const AlbumPlan& p, const char* w) { return std::find(p.warnings.begin(), p.warnings.end(), w) != p.warnings.end(); };
    d.at("out").set("mode", "faces");
    d.at("faces").at(size_t(0)).set("marks", J("[{\"t\":10,\"title\":\"x\"},{\"t\":20000,\"title\":\"Un\"},{\"t\":132300,\"title\":\"Deux\"},{\"t\":132400,\"title\":\"Trois\"}]"));
    AlbumPlan p = plan();
    check(p.files[0].tracks.size() == 3 && p.files[0].tracks[0].title == "Un" && p.files[0].tracks[0].at == 0 && warned(p, "outside:A") && warned(p, "close:A"), "Marks before the start: only the last one is kept; two marks together: warned");
    d.at("faces").at(size_t(0)).set("letter", "b");
    p = plan();
    check(p.files[0].name != p.files[1].name && p.files[0].name.size() == p.files[1].name.size() - 1, "Sides \"b\" and \"B\": two files even on Windows");
    std::string lo; for (int i = 0; i < 130; ++i) lo += "\xC3\xA9";
    d.at("album").set("artist", lo).set("title", lo);
    p = plan();
    std::string err;
    ExportResult r;
    check(p.cueName.size() <= 190 && exportAlbum(d, fr, gDir + "/long", "", 0, 0, {}, r, err), "Very long names are shortened and can be written");
    // The .cue alone, over the recordings themselves: their names, times from their beginning.
    Json e = d;
    e.at("faces").at(size_t(0)).set("marks", J("[{\"t\":20000,\"title\":\"Un\"},{\"t\":132300,\"title\":\"Deux\"}]")).set("trim", J("{\"a\":20000,\"b\":220500,\"fi\":0,\"fo\":0}"));
    s.setDoc(e); s.faces(e, fr);
    const AlbumPlan po = planOriginals(e, fr), pe = planAlbum(e, fr);
    const std::string own = vcd::fromPath(vcd::u8(e["faces"][size_t(0)]["src"]["path"].str()).filename());
    check(po.files[0].name == own && po.files[0].tracks[0].at == 0 && po.files[0].tracks[1].at == 132300 && pe.files[0].tracks[1].at == 112300 && po.files[1].tracks[0].number == 3,
          "The .cue alone: names of the recordings, times from their beginning");
    s.setDoc(d);
    // 16 bits, fades only: nothing else moves.
    auto m = music(44100, 6, 33, 0.3f);
    for (auto& v : m) v = float(std::nearbyint(v * 32768) / 32768);
    Json f = s.importFace(wav("sixteen.wav", m, 44100, 16), {}, err);
    f.set("letter", "A").set("trim", J("{\"a\":0,\"b\":264600,\"fi\":2205,\"fo\":44100}")).set("protect", J("[[230000,240000]]")).set("marks", Json::array());
    d.set("faces", Json::array().push(f));
    d.at("out").set("level", "none").set("bits", 0);
    d.at("album").set("artist", "a").set("title", "b");
    plan();
    ExportResult q;
    const bool ok = exportAlbum(d, fr, gDir + "/long", "", 0, 0, {}, q, err);
    const auto y = ok ? whole(*open(q.dir + "/a - b.flac"), View::Before) : std::vector<float>(m.size());
    check(ok && y != m && std::equal(y.begin() + 2 * 2205, y.begin() + 2 * 240000, m.begin() + 2 * 2205), "16 bits: only the fades change, and they stay out of the protected zone");
    // Recording whose end is missing.
    const std::string cut = gDir + "/cut.wav";
    std::string by = file(gDir + "/sixteen.wav"); by.resize(by.size() / 2);
    FILE* o = vcd::openUtf8(cut, "wb"); std::fwrite(by.data(), 1, by.size(), o); std::fclose(o);
    check(open(cut)->src->damaged && !open(gDir + "/sixteen.wav")->src->damaged, "WAV whose end is missing: noticed");
}

static void testAlbum() {
    std::printf("7. Album: names, .cue, export\n");
    check(cueTime(0, 44100) == "00:00:00" && cueTime(44100 * 61 + 22050, 44100) == "01:01:37" && cueTime(int64_t(96000) * 6000, 96000) == "100:00:00", "Times: MM:SS:FF, 75 per second");
    check(safeName("L'\xC3\x89t\xC3\xA9: vol. 2 / caf\xC3\xA9?") == "L\xC3\x89t\xC3\xA9 vol. 2 - caf\xC3\xA9" && safeName("  ..a  b.. ") == "a b" && safeName("con") == "con_" && safeName("\xE2\x80\x99x\xE2\x80\x93y") == "x-y", "File names: letters, digits, spaces, . _ - only");
    check(rippedOn("2026-12-31") == "31 December 2026", "Date of the rip");
    // Two sides, 3 + 1 tracks.
    const double fs = 44100;
    const auto a = music(fs, 9, 20, 0.2f), b = music(fs, 6, 21, 0.25f);
    const std::string pa = wav("A.wav", a, 44100, 24), pb = wav("B.wav", b, 44100, 24);
    Session s(gDir);
    std::string err;
    Json fa = s.importFace(pa, {}, err), fb = s.importFace(pb, {}, err);
    Json d = J("{\"name\":\"x\",\"album\":{\"artist\":\"L'artiste\",\"title\":\"Alb\\\"um\",\"year\":\"1979\",\"genre\":\"Rock\",\"processing\":\"Test\",\"ripday\":\"2026-12-31\",\"notes\":\"one\\ntwo\",\"equip\":{\"turntable\":\"TT\",\"phono\":\"PH\",\"cartridge\":\"CA\",\"interface\":\"IN\"}},\"out\":{\"fmt\":\"flac\",\"mode\":\"faces\",\"level\":\"none\",\"bits\":0}}");
    fa.set("letter", "A").set("trim", J("{\"a\":44100,\"b\":374850,\"fi\":0,\"fo\":0}")).set("marks", J("[{\"t\":44100,\"title\":\"Un\"},{\"t\":132300,\"title\":\"Deux\",\"artist\":\"Autre\"},{\"t\":264600,\"title\":\"Trois\"}]"));
    fb.set("letter", "B").set("trim", J("{\"a\":0,\"b\":264600,\"fi\":0,\"fo\":0}")).set("marks", J("[{\"t\":0,\"title\":\"Quatre\"}]"));
    d.set("faces", Json::array().push(fa).push(fb));
    s.setDoc(d);
    std::vector<FaceRef> fr;
    s.faces(d, fr);
    const AlbumPlan p = planAlbum(d, fr);
    const std::string want = "\xEF\xBB\xBFREM TURNTABLE: TT\r\nREM PHONO_STAGE: PH\r\nREM CARTRIDGE: CA\r\nREM INTERFACE: IN\r\nREM POST_PROCESSING: Test\r\nREM RIP DAY : 31 December 2026\r\nREM NOTES: one\r\nREM NOTES: two\r\n"
        "PERFORMER \"L'artiste\"\r\nTITLE \"Alb'um\"\r\nFILE \"Lartiste - Album A.flac\" FLAC\r\n  TRACK 01 AUDIO\r\n    TITLE \"Un\"\r\n    PERFORMER \"L'artiste\"\r\n    INDEX 01 00:00:00\r\n"
        "  TRACK 02 AUDIO\r\n    TITLE \"Deux\"\r\n    PERFORMER \"Autre\"\r\n    INDEX 01 00:02:00\r\n  TRACK 03 AUDIO\r\n    TITLE \"Trois\"\r\n    PERFORMER \"L'artiste\"\r\n    INDEX 01 00:05:00\r\n"
        "FILE \"Lartiste - Album B.flac\" FLAC\r\n  TRACK 04 AUDIO\r\n    TITLE \"Quatre\"\r\n    PERFORMER \"L'artiste\"\r\n    INDEX 01 00:00:00\r\n";
    check(planCue(d, p, nullptr) == want, ".cue: exact text (BOM, CRLF, REM, one FILE per side, numbers that go on)");
    check(std::find(p.warnings.begin(), p.warnings.end(), "single_track:B") != p.warnings.end(), "Side with a single track: warned");
    const std::string dest = gDir + "/out";
    ExportResult r1, r2, r3;
    const std::string jpg = "\xFF\xD8\xFF\xE0" + std::string(5000, 'x');
    check(exportAlbum(d, fr, dest, jpg, 600, 600, {}, r1, err), "Export, one file per side");
    const auto xa = whole(*open(r1.dir + "/Lartiste - Album A.flac"), View::Before);
    const auto src = whole(*s.face("f1"), View::Before);
    check(xa.size() == 2 * (374850 - 44100) && std::equal(xa.begin(), xa.end(), src.begin() + 2 * 44100), "Exported side: the kept part, bit for bit");
    check(file(r1.dir + "/Lartiste - Album.cue") == want && file(r1.dir + "/cover.jpg") == jpg, ".cue and cover.jpg written");
    FLAC__StreamMetadata *tags = nullptr, *pic = nullptr;
    FLAC__metadata_get_tags((r1.dir + "/Lartiste - Album B.flac").c_str(), &tags);
    std::string all;
    for (unsigned i = 0; tags && i < tags->data.vorbis_comment.num_comments; ++i) all += std::string(reinterpret_cast<char*>(tags->data.vorbis_comment.comments[i].entry)) + "\n";
    check(all.find("ALBUM=Alb\"um\n") != std::string::npos && all.find("TITLE=Quatre\n") != std::string::npos && all.find("TRACKNUMBER=4\n") != std::string::npos && all.find("DATE=1979\n") != std::string::npos && all.find("TURNTABLE=TT\n") != std::string::npos && all.find("RIP_DAY=31 December 2026\n") != std::string::npos, "Tags in the FLAC");
    FLAC__metadata_get_picture((r1.dir + "/Lartiste - Album B.flac").c_str(), &pic, FLAC__STREAM_METADATA_PICTURE_TYPE_FRONT_COVER, nullptr, nullptr, 9999, 9999, 99, 99);
    check(pic && pic->data.picture.data_length == jpg.size() && !std::memcmp(pic->data.picture.data, jpg.data(), jpg.size()), "Cover in the FLAC");
    if (tags) FLAC__metadata_object_delete(tags);
    if (pic) FLAC__metadata_object_delete(pic);
    check(exportAlbum(d, fr, dest, "", 0, 0, {}, r2, err) && r2.dir != r1.dir && vcd::fileExists(r1.dir), "Second export: another folder, nothing is overwritten");
    // One file, same loudness for all, .zip.
    d.at("out").set("mode", "one").set("level", "norm").set("zip", true);
    s.setDoc(d);
    s.faces(d, fr);
    check(exportAlbum(d, fr, dest, jpg, 600, 600, {}, r3, err) && vcd::fileExists(r3.zip), "Export, a single file and a .zip");
    const auto one = whole(*open(r3.dir + "/Lartiste - Album.flac"), View::Before);
    check(one.size() == 2 * (374850 - 44100 + 264600), "Single file: the sides one after the other");
    Loudness l(44100, 2);
    l.add(one.data(), one.size() / 2);
    std::printf("      gain %+.2f dB: %.2f LUFS, peak %.2f dB\n", r3.gainDb, l.lufs(), 20 * std::log10(l.truePeak()));
    check((std::fabs(l.lufs() + 18) < 0.1 || std::fabs(20 * std::log10(l.truePeak()) + 1) < 0.1) && l.truePeak() < 0.8925, "Same gain for the album: −18 LUFS, never above −1 dB");
    const std::string c = file(r3.dir + "/Lartiste - Album.cue");
    check(c.find("FILE \"Lartiste - Album.flac\" FLAC") != std::string::npos && c.find("INDEX 01 00:07:37") != std::string::npos && c.find("FILE", c.find("FILE") + 4) == std::string::npos, "Single file: the marks of side B follow those of side A");
    // ReplayGain: the sound is not changed.
    d.at("out").set("mode", "faces").set("level", "rg").set("zip", false);
    s.setDoc(d); s.faces(d, fr);
    ExportResult r4;
    exportAlbum(d, fr, dest, "", 0, 0, {}, r4, err);
    check(whole(*open(r4.dir + "/Lartiste - Album A.flac"), View::Before) == xa && file(r4.dir + "/Lartiste - Album.cue").find("REM REPLAYGAIN_ALBUM_GAIN ") != std::string::npos, "ReplayGain: tags only, sound untouched");
    int n = 0;
    ExportResult r5;
    check(!exportAlbum(d, fr, dest, "", 0, 0, [&](double p2) { return p2 < 0.6 || ++n < 2; }, r5, err) && err == "cancelled", "Export cancelled");
    bool left = false;
    for (auto& e : std::filesystem::directory_iterator(vcd::u8(dest))) left = left || e.path().extension() == ".part";
    check(!left, "… and nothing is left behind");
    testPlan(d, s);
    // Project file.
    auto h = handRepair(*fr[0].face, *fr[0].face->state(), 100000, 100050, 3, err);
    const int id = s.addLayer(h);
    d.at("faces").at(size_t(0)).set("layers", Json::array().push(Json::object().set("id", id).set("kind", "hand")));
    s.setDoc(d);
    d.set("cover", Json::object().set("rev", 77).set("w", 600).set("h", 600));
    s.setDoc(d);
    s.setCover(77, jpg, 600, 600);
    s.setCover(78, "other", 1, 1);
    const std::string pj = gDir + "/p.vcstudio";
    check(s.save(pj), "Project saved");
    Session t(gDir);
    std::vector<std::pair<std::string, std::string>> miss;
    check(t.load(pj, {}, miss, err) && miss.empty() && t.doc().dump() == d.dump() && t.cover(77) == jpg && t.cover(78).empty() && whole(*t.face("f1")) == whole(*s.face("f1")) && whole(*t.face("f1")) != whole(*t.face("f1"), View::Before), "Project opened again: same document, same repairs");
    // The recording has changed since.
    wav("B.wav", a, 44100, 24);
    Session u(gDir);
    check(u.load(pj, {}, miss, err) && miss.size() == 1 && miss[0].second == "changed" && !u.face("f2"), "Recording changed since: noticed");
    std::string cut = file(pj); cut.resize(cut.size() / 2);
    FILE* fp = vcd::openUtf8(pj, "wb"); std::fwrite(cut.data(), 1, cut.size(), fp); std::fclose(fp);
    check(!u.load(pj, {}, miss, err) && err == "not_a_project", "Damaged project refused without a crash");
}

static void testDatabases() {
    std::printf("8. Answers of the databases\n");
    // Made-up examples with the structure of the real answers.
    const Json mb = parseMbRelease(J(R"##({"id":"11111111-2222-3333-4444-555555555555","title":"Album","date":"1981-05-02","country":"FR","artist-credit":[{"name":"Un","joinphrase":" & "},{"name":"Deux","joinphrase":""}],
      "label-info":[{"catalog-number":"CAT 1","label":{"name":"Lab"}}],"cover-art-archive":{"front":true},"media":[{"position":1,"format":"12\" Vinyl","tracks":[
      {"number":"A1","title":"T1","length":185000,"artist-credit":[{"name":"Un","joinphrase":" & "},{"name":"Deux","joinphrase":""}]},{"number":"A2","title":"T2","length":null,"recording":{"length":61000}},{"number":"B1","title":"T3","length":200500,"artist-credit":[{"name":"Trois"}]}]}]})##"));
    check(mb["artist"].str() == "Un & Deux" && mb["year"].str() == "1981" && mb["label"].str() == "Lab" && mb["tracks"].size() == 3 && mb["tracks"][0]["side"].str() == "A" && mb["tracks"][0]["dur"].num() == 185 && mb["tracks"][0]["artist"].str().empty() && mb["tracks"][1]["dur"].num() == 61 && mb["tracks"][2]["side"].str() == "B" && mb["tracks"][2]["artist"].str() == "Trois", "MusicBrainz release");
    const Json dg = parseDiscogsRelease(J(R"##({"id":123,"title":"Album","year":1979,"country":"UK","artists":[{"name":"Nom (3)","anv":"","join":"&"},{"name":"Autre","anv":"L'Autre","join":""}],"labels":[{"name":"Lab","catno":"X-1"}],"genres":["Rock"],"styles":["Prog Rock"],
      "formats":[{"name":"Vinyl","qty":"2","descriptions":["LP","Album"]}],"images":[{"type":"secondary","uri":"https://i.discogs.com/b.jpg"},{"type":"primary","uri":"https://i.discogs.com/a.jpg"}],
      "tracklist":[{"position":"","type_":"heading","title":"Side one","duration":""},{"position":"A1","type_":"track","title":"T1","duration":"4:35"},{"position":"","type_":"index","title":"Suite","duration":"","sub_tracks":[{"position":"A2a","title":"x","duration":"1:00"},{"position":"A2b","title":"y","duration":"2:30"}]},{"position":"B1","type_":"track","title":"T3","duration":""}]})##"));
    check(dg["artist"].str() == "Nom & L'Autre" && dg["genre"].str() == "Prog Rock" && dg["cover"].str() == "https://i.discogs.com/a.jpg" && dg["tracks"].size() == 3 && dg["tracks"][0]["dur"].num() == 275 && dg["tracks"][1]["side"].str() == "A" && dg["tracks"][1]["dur"].num() == 210 && dg["tracks"][2]["dur"].num() == 0, "Discogs release (headings, tracks in several parts, missing durations)");
    check(releaseFromLink("https://www.discogs.com/fr/release/249504-Rick") == "discogs:249504" && releaseFromLink("[r249504]") == "discogs:249504" && releaseFromLink("https://musicbrainz.org/release/11111111-2222-3333-4444-555555555555?x") == "mb:11111111-2222-3333-4444-555555555555" && releaseFromLink("https://www.discogs.com/master/12").empty() && releaseFromLink("abc").empty(), "Links of a release");
    Json j;
    check(!Json::parse("{\"a\":", j) && !Json::parse("[1,2", j) && !Json::parse("\"\\u12\"", j) && !Json::parse(std::string(5000, '['), j) && Json::parse(" {\"a\":[1,-2.5e3,true,null,\"\\u00e9\\ud83d\\ude00\"]} ", j) && j["a"][1].num() == -2500 && j["a"][4].str() == "\xC3\xA9\xF0\x9F\x98\x80" && Json(j.dump()).str() == "{\"a\":[1,-2500,true,null,\"\xC3\xA9\xF0\x9F\x98\x80\"]}", "JSON");
}

static void testDrawing() {
    std::printf("9. Drawing\n");
    std::vector<float> x(2 * 480000, 0.f);
    for (size_t i = 0; i < 480000; ++i) { x[2 * i] = float(0.5 * std::sin(2 * kPi * 1000 * double(i) / 48000)); if (i > 240000) x[2 * i + 1] = 0.25f; }
    const auto f = open(wav("d.wav", x, 48000, 24));
    const auto w = f->wave(View::Before, 0, 480000, 100);
    check(std::fabs(w[1] - 0.5) < 0.01 && std::fabs(w[0] + 0.5) < 0.01 && std::fabs(w[2] - 0.3535) < 0.01 && w[4] == 0 && std::fabs(w[size_t(80 * 6 + 4)] - 0.25) < 0.001, "Waveform");
    const int H = 200;
    const auto s = f->spectrogram(View::Before, 100000, 200000, 50, H, 30, 22000);
    int best = 0;
    for (int r = 0; r < H; ++r) if (s[size_t(r * 50 + 25)] > s[size_t(best * 50 + 25)]) best = r;
    const double fr = 30 * std::pow(22000.0 / 30, double(H - 1 - best + 0.5) / H);
    check(std::fabs(std::log2(fr / 1000)) < 0.08, "Spectrogram: 1 kHz at the right place");
    std::atomic<bool> stop{false};
    f->computePeaks(*f->state(), stop);
    const auto z = f->wave(View::Removed, 0, 480000, 100);
    double m = 0; for (float v : z) m = std::max(m, double(std::fabs(v)));
    check(m == 0, "\"Removed\" is empty when nothing is repaired");
}

static void testAnalysis() {
    std::printf("10. Which strength: excerpts, statistics, advice\n");
    // 400 passages: a third of attacks, two sides.
    std::vector<Window> w;
    std::mt19937 g(4);
    for (int i = 0; i < 400; ++i) { Window q; q.face = i / 200; q.a = i * 100; q.b = q.a + 100; q.third = (i % 200) * 3 / 200; q.kind = int(g() % 3); w.push_back(q); }
    const auto o = drawOrder(w, 5, 36);
    std::set<size_t> once(o.begin(), o.end());
    std::array<int, 9> n{}, N{}, first{};
    std::array<int, 2> side{};
    for (auto& q : w) ++N[size_t(q.third * 3 + q.kind)];
    for (size_t i = 0; i < o.size(); ++i) { const auto& q = w[o[i]]; ++n[size_t(q.third * 3 + q.kind)]; if (i < 12) ++first[size_t(q.third * 3 + q.kind)]; ++side[size_t(q.face)]; }
    bool ok = o.size() == 36 && once.size() == 36, every = true;
    for (size_t s = 0; s < 9; ++s) { ok = ok && std::fabs(n[s] - 36.0 * N[s] / 400) < 1.6; every = every && first[s] > 0; }
    check(ok && std::abs(side[0] - side[1]) < 14, "Excerpts: never twice, in the proportions of the music, both sides");
    check(every, "Every kind of passage is among the first twelve");
    check(o == drawOrder(w, 5, 36) && o != drawOrder(w, 6, 36) && drawOrder(w, 5, 5000).size() == 400, "Same seed, same excerpts; another seed, others");
    // A whole record whose truth is known: how often does the 95 % interval hold it?
    std::vector<Excerpt> all(400);
    std::gamma_distribution<double> gd(1.5, 6);
    double truth = 0;
    for (size_t i = 0; i < 400; ++i) {
        Excerpt& e = all[i];
        e.face = w[i].face; e.third = w[i].third; e.kind = w[i].kind; e.a = w[i].a; e.b = w[i].b; e.sec = 6;
        const double d = gd(g) * (e.kind == 0 ? 1.5 : 1);
        for (size_t s = 0; s < 5; ++s) { e.at[s].clicks = int(d * double(s + 1)); e.at[s].added = int(d); }
        truth += e.at[2].clicks * 10.0 / 400;
    }
    int in = 0;
    for (int k = 0; k < 200; ++k) {
        std::vector<Excerpt> ex;
        for (size_t i : drawOrder(w, 100 + uint64_t(k), 24)) ex.push_back(all[i]);
        const Advice a = advise(ex, w, uint64_t(k));
        in += a.clicks[2].lo <= truth && truth <= a.clicks[2].hi;
    }
    std::printf("      interval right %d times out of 200\n", in);
    check(in >= 176, "The 95 % interval holds the truth about as often as it says");
    // A long quiet side and a short one full of clicks: each counts for its length.
    std::vector<Window> w2;
    for (int i = 0; i < 250; ++i) { Window q; q.face = i >= 200; const int k = q.face ? i - 200 : i; q.a = i * 100; q.b = q.a + 100; q.third = k * 3 / (q.face ? 50 : 200); q.kind = k % 3; w2.push_back(q); }
    double mean = 0;
    for (int k = 0; k < 300; ++k) {
        std::vector<Excerpt> e2;
        for (size_t i : drawOrder(w2, 500 + uint64_t(k), 24)) { Excerpt e; e.third = w2[i].third; e.kind = w2[i].kind; e.sec = 6; for (auto& t : e.at) t.clicks = w2[i].face ? 20 : 2; e2.push_back(e); }
        mean += advise(e2, w2, 1).clicks[2].v / 300;
    }
    std::printf("      %.1f per minute for 56\n", mean);
    check(std::fabs(mean - 56) < 4, "Sides of different lengths: no bias");
    std::vector<Excerpt> none(8);
    for (auto& e : none) { e.sec = 6; e.mono = true; }
    const Advice z = advise(none, {8, Window()}, 1);
    check(z.strength == 1 && z.cost[4] == 0 && z.risk[4] == 0, "Nothing to repair: the gentlest strength, no risk, in mono too");
    std::vector<Excerpt> ex;
    for (size_t i : drawOrder(w, 1, 30)) ex.push_back(all[i]);
    const auto j = toJudge(ex, 10, 3, 1);
    std::set<int> r; int random = 0;
    for (auto& x : j) { r.insert(x.first); random += x.second; }
    check(j.size() == 10 && r.size() == 10 && random == 3 && toJudge({ex.begin(), ex.begin() + 4}, 10, 3, 1).size() == 4, "Ten excerpts to judge, three of them at random");

    // Two simulated records of the bench: clicks, crackles, repairs added and sums of their
    // measures at the five strengths. The model of bench/advice/fit.py gives these costs.
    const auto record = [](const double (&v)[5][23], double sec) {
        Excerpt e;
        e.sec = sec;
        for (size_t s = 0; s < 5; ++s) { e.at[s].clicks = int(v[s][0]); e.at[s].crackles = int(v[s][1]); e.at[s].added = int(v[s][2]); for (size_t m = 0; m < 20; ++m) e.at[s].signs[m] = v[s][m + 3]; }
        std::vector<Excerpt> one{e};
        return advise(one, {Window()}, 1);
    };
    const double worn[5][23] = {{279, 1124, 1403, -2259, -1216, 972.1, 560.4, 0, -3.131, 5416, 1872, -139.6, -850.6, 251.1, 255.6, 3197, 28.54, 1230, 2706, 251, 518, 751, 74},
 {283, 1368, 246, -374.6, -543.4, -179, -86.51, 0, 21.95, 980.9, 251.7, -30.31, -466.6, 64.02, 43.21, 275, 4.929, 204.9, 560.6, 23, 2, 89, 7},
 {283, 1514, 149, -205.7, -394.4, -170.6, -87.79, 0, 13.56, 605.2, 142.6, -8.165, -317.8, 43.7, 31.77, 130.2, 3.741, 121.2, 338.1, 5, 0, 44, 1},
 {285, 1602, 91, -120.1, -249.9, -116.5, -75.79, 0, 14.38, 377.7, 85.26, -2.849, -203, 25.53, 19.89, 76.5, 2.923, 71.53, 213.1, 0, 0, 17, 0},
 {284, 1702, 100, -127.4, -295.9, -145.7, -89.63, 0, 13.64, 420.7, 87.58, 1.551, -245.5, 28.85, 23.47, 60.53, 3.573, 75.62, 226.1, 0, 0, 19, 0}};
    const double synth[5][23] = {{16, 174, 190, -326.8, -97.14, 79.96, -17.5, 0, -6.799, 489.6, 357.4, -30.61, -261.6, 21.06, 82.79, 212.4, 2.526, 146.7, 401.4, 20, 5, 53, 5},
 {22, 465, 298, -518.5, -278.3, -28.18, -83.83, 0, 2.467, 991.2, 541.2, -33.53, -506, 27.87, 154.7, 238.6, 5.198, 239.1, 655.7, 29, 1, 83, 11},
 {21, 802, 343, -598.5, -448.8, -180, -135, 0, -6.021, 1320, 594.9, -1.628, -694.2, 36.5, 209.1, 158.2, 8.045, 275.6, 745.1, 33, 0, 97, 13},
 {22, 1122, 329, -627.6, -536.7, -240.9, -164.2, 0, -8.038, 1376, 546.6, 35.63, -758.2, 68.13, 203, 58.51, 10.08, 268.5, 673.1, 43, 0, 95, 27},
 {28, 1590, 489, -961.7, -945.8, -502.9, -273.1, 0, -8.442, 2207, 778.9, 66.29, -1258, 114.5, 313.8, -34.49, 19.88, 408, 1004, 56, 0, 172, 39}};
    const Advice p = record(worn, 30), q = record(synth, 18);
    check(p.strength == 3 && std::fabs(p.cost[2] + 1.424) < 0.01 && std::fabs(p.cost[4] + 0.833) < 0.01 && p.risk[0] == 0 && std::fabs(p.harm[2].v - 5.25) < 0.05, "A worn record: strength 3, as the model says");
    check(q.strength == 1 && std::fabs(q.cost[4] - 6.202) < 0.02 && q.risk[4] == 2, "Music made of pulses: strength 1, high risk above");

    // The real thing, on a short recording.
    const double fs = 44100;
    auto x = music(fs, 24, 12);
    addRealClicks(x, fs, 96, 6);
    for (size_t i = 0; i < size_t(2 * 3 * fs); ++i) x[i] *= 0.0005f;   // 3 s of groove alone
    const auto f = open(wav("an.wav", x, 44100, 24));
    const std::vector<AnalysedFace> in1{{f, f->state()}};
    Analysis a, b;
    std::string err;
    double last = 0;
    bool up = true;
    ok = analyse(in1, CleanOptions(), a, [&](double v) { up = up && v >= last && v <= 1; last = v; return true; }, err, 1);
    check(ok && up && a.heard > 12 && a.heard <= 24 && a.ex.size() >= 2, "A whole analysis, progress never goes back");
    ok = analyse(in1, CleanOptions(), b, {}, err, 3) && a.ex.size() == b.ex.size() && a.advice.strength == b.advice.strength && a.advice.stable == b.advice.stable && a.clicksPerMin == b.clicksPerMin;
    for (size_t i = 0; ok && i < a.ex.size(); ++i) for (size_t s = 0; s < 5; ++s) ok = ok && a.ex[i].a == b.ex[i].a && a.ex[i].at[s].clicks == b.ex[i].at[s].clicks && a.ex[i].at[s].signs == b.ex[i].at[s].signs && a.ex[i].cleaned[s]->data == b.ex[i].cleaned[s]->data;
    check(ok, "Same file, same result, whatever the number of threads");
    for (size_t s = 1, k = 2; s < 5; ++s) ok = ok && a.advice.clicks[s].lo <= a.advice.clicks[s].v && a.advice.clicks[s].v <= a.advice.clicks[s].hi && k;
    check(ok && a.advice.clicks[2].v + a.advice.crackles[2].v > 100, "The 240 clicks per minute are seen");
    check(a.advice.cost[0] == 0 && a.advice.harm[4].v >= a.advice.harm[0].v && a.advice.stable > 0, "… and an advice comes out");
    // What is listened to is what the cleaning gives.
    auto l = cleanFace(*f, *f->state(), 0, f->src->frames, CleanOptions(), {}, err);
    size_t same = 0, of = 0;
    for (auto& e : a.ex) for (auto& q : e.cleaned[2]->reps) { ++of; for (auto& z : l->reps) same += z.start < q.start + q.len && q.start < z.start + z.len; }
    std::printf("      %d of %d\n", int(same), int(of));
    check(of > 30 && double(same) >= 0.97 * double(of), "The excerpts are repaired as the whole side is");
    const auto clean = open(wav("an2.wav", music(fs, 14, 12), 44100, 24));
    check(analyse({{clean, clean->state()}}, CleanOptions(), b, {}, err) && b.advice.strength <= 2, "No click: a gentle strength");
    int calls = 0;
    check(!analyse(in1, CleanOptions(), b, [&](double) { return ++calls < 3; }, err, 1) && err == "cancelled", "Cancelled when asked");
    check(!analyse({{open(wav("short.wav", music(fs, 1, 3), 44100, 24)), std::make_shared<FaceState>()}}, CleanOptions(), b, {}, err, 1) && err == "short", "Too short: said");
}

int main(int argc, char** argv) {
    std::error_code ec;
    gDir = argc > 1 ? argv[1] : vcd::fromPath(std::filesystem::temp_directory_path(ec) / "vinylclean-studio-tests");
    std::filesystem::remove_all(vcd::u8(gDir), ec);
    std::filesystem::create_directories(vcd::u8(gDir), ec);
    if (argc < 3) { testFiles(); testClean(); testRepairs(); testFilters(); testTracks(); testLoudness(); testAlbum(); testDatabases(); testDrawing(); }
    testAnalysis();
    std::filesystem::remove_all(vcd::u8(gDir), ec);
    std::printf("%d passed, %d failed\n", gPass, gFail);
    return gFail ? 1 : 0;
}
