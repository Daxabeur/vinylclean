// vinylclean — tests of the MAXIMUM music protection:
//  - clean music goes through untouched, bit for bit, at every sensitivity,
//    in real time and in maximum quality;
//  - on damaged music, (almost) nothing changes outside the defects added.
//   ./vc-tests-strict          (returns 0 if everything passes)
//   ./vc-tests-strict --quick  (short version)
#include "presets.h"
#include "offline.h"
#include "maxclean.h"
#include "synth.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace vc;
using namespace vctest;

static int gFail = 0, gPass = 0;
static void check(bool ok, const char* what) {
    std::printf("  [%s] %s\n", ok ? " OK " : "FAIL", what);
    (ok ? gPass : gFail)++;
}

static std::vector<float> clean(double fs, int nch, const std::vector<float>& x, int sens, int protect, bool maxq, bool worker = false, int threads = 0) {
    ChainParams p = defaultChainParams();
    applySensitivity(p, sens, sens);
    p.declick.protect = p.decrackle.protect = protect;
    if (maxq) {
        std::vector<float> y = x;
        maxClean(y, nch, fs, p, {}, nullptr, nullptr, threads);
        return y;
    }
    Chain ch;
    ch.prepare(fs, nch);
    ChannelWorker w;
    if (worker && w.start()) ch.setWorker(&w);
    ch.setParams(p);
    return processOffline(ch, x, nch, 512);
}

static size_t changed(const std::vector<float>& a, const std::vector<float>& b) {
    size_t n = 0;
    for (size_t i = 0; i < a.size(); ++i) n += std::memcmp(&a[i], &b[i], sizeof(float)) != 0;
    return n;
}

int main(int argc, char** argv) {
    const bool quick = argc > 1 && !std::strcmp(argv[1], "--quick");
    const double secs = quick ? 4 : 12;
    struct { const char* name; unsigned m; } instrs[] = {
        {"piano", kPiano}, {"brass", kBrass}, {"voice", kVoice}, {"percussion", kPerc}, {"square-wave synth", kPulse},
        {"harpsichord", kHarpsi}, {"everything", kAll & ~unsigned(kSurface)}};

    std::printf("1. Clean music, maximum protection: samples changed (must be 0)\n");
    size_t rtBad = 0, mxBad = 0;
    for (double fs : {48000.0, 44100.0, 96000.0}) {
        if (quick && fs != 48000.0) continue;
        for (auto& in : instrs) {
            const auto x = synthStereo(fs, size_t(fs * secs), in.m, 77);
            size_t rt = 0, mx = 0;
            for (int s = 1; s <= 5; ++s) rt += changed(x, clean(fs, 2, x, s, 2, false));
            if (fs == 48000.0) for (int s = 1; s <= 5; s += 2) mx += changed(x, clean(fs, 2, x, s, 2, true));
            std::printf("   %6.0f Hz %-18s real time %zu   maximum quality %zu\n", fs, in.name, rt, mx);
            rtBad += rt; mxBad += mx;
        }
    }
    check(rtBad == 0, "real time, sensitivities 1 to 5: clean music identical bit for bit");
    check(mxBad == 0, "maximum quality, sensitivities 1, 3, 5: clean music identical bit for bit");

    std::printf("\n2. Damaged music, maximum protection\n");
    for (int maxq = 0; maxq < 2; ++maxq) {
        size_t stray = 0;
        double minutes = 0;
        double eIn = 0, eOut = 0;
        const double fs = 48000;
        for (auto& in : instrs) {
            const auto x = synthStereo(fs, size_t(fs * secs), in.m, 78);
            auto d = x;
            addClicks(d, 2, fs, 6.0, 2.0, 79);
            const auto y = clean(fs, 2, d, 5, 2, maxq != 0);
            const long frames = long(x.size() / 2), tol = roundi(0.25e-3 * fs);
            for (int c = 0; c < 2; ++c) {
                long last = -1000000;   // last damaged sample seen
                std::vector<unsigned char> near(size_t(frames), 0);
                for (long i = 0; i < frames; ++i) { if (d[size_t(2 * i + c)] != x[size_t(2 * i + c)]) last = i; if (i - last <= tol) near[size_t(i)] = 1; }
                last = 1000000000;
                for (long i = frames - 1; i >= 0; --i) { if (d[size_t(2 * i + c)] != x[size_t(2 * i + c)]) last = i; if (last - i <= tol) near[size_t(i)] = 1; }
                size_t here = 0;
                long first = -1, lastBad = -100000;
                for (long i = 0; i < frames; ++i) if (!near[size_t(i)] && y[size_t(2 * i + c)] != d[size_t(2 * i + c)]) { if (i > lastBad + 480) { ++here; if (first < 0) first = i; } lastBad = i; }
                if (here) std::printf("   %s, channel %d: %zu place(s), first at sample %ld\n", in.name, c, here, first);
                stray += here;
            }
            minutes += secs / 60;
            for (size_t i = 0; i < x.size(); ++i) { eIn += std::pow(double(d[i]) - x[i], 2); eOut += std::pow(double(y[i]) - x[i], 2); }
        }
        const double gain = 10 * std::log10(eIn / eOut);
        std::printf("   %s: %zu places changed outside the defects in %.1f min; clicks reduced by %.1f dB\n", maxq ? "maximum quality" : "real time", stray, minutes, gain);
        // (a pulse of a synthetic brass right next to a click: seen once)
        check(double(stray) <= std::max(1.0, 1.0 * minutes), "at most one place per minute changed further than 0.25 ms from an added click");
        check(gain > 1.5, "the certain clicks are still removed (> 1.5 dB)");
    }

    std::printf("\n3. Same result whatever the number of threads\n");
    {
        const double fs = 48000;
        auto d = synthStereo(fs, size_t(fs * 9), kAll, 80);
        addClicks(d, 2, fs, 8.0, 2.0, 81);
        for (int prot = 1; prot <= 2; ++prot) {
            check(changed(clean(fs, 2, d, 3, prot, false, false), clean(fs, 2, d, 3, prot, false, true)) == 0, "real time: one or two cores, identical");
            check(changed(clean(fs, 2, d, 3, prot, true, false, 1), clean(fs, 2, d, 3, prot, true, false, 3)) == 0, "maximum quality: 1 or 3 threads, identical");
        }
        check(changed(d, clean(fs, 2, d, 0, 2, true)) == 0 && changed(d, clean(fs, 2, d, 0, 2, false)) == 0, "sensitivity 0: identical bit for bit");
    }
    std::printf("\n4. Maximum quality, normal protection: mono record in a stereo file (both channels solved together)\n");
    for (double fs : {48000.0, 96000.0}) {
        // Dull (4th-order low-pass at 5 kHz), exactly the same in both channels: the hardest numerically.
        const size_t n = size_t(fs * 5);
        auto m = synthMono(fs, n, kPiano | kVoice, 82);
        const float a = float(1.0 - std::exp(-2 * 3.14159265358979 * 5000 / fs));
        for (int k = 0; k < 4; ++k) { float v = 0; for (auto& q : m) { v += a * (q - v); q = v; } }
        std::vector<float> x(2 * n);
        for (size_t i = 0; i < n; ++i) x[2 * i] = x[2 * i + 1] = m[i];
        auto d = x;
        addClicks(d, 2, fs, 8.0, 1.0, 83);
        const auto y = clean(fs, 2, d, 3, 1, true);
        double eIn = 0, eOut = 0, worst = 0;
        for (size_t i = 0; i < x.size(); ++i) { eIn += std::pow(double(d[i]) - x[i], 2); eOut += std::pow(double(y[i]) - x[i], 2); worst = std::max(worst, std::fabs(double(y[i]) - x[i])); }
        std::printf("   %6.0f Hz: clicks reduced by %.1f dB, largest error left %.4f\n", fs, 10 * std::log10(eIn / eOut), worst);
        check(10 * std::log10(eIn / eOut) > 20, "clicks reduced by more than 20 dB");
    }

    std::printf("\n%d passed, %d failed\n", gPass, gFail);
    return gFail ? 1 : 0;
}
