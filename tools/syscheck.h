// vinylclean — "Check" of the Raspberry Pi, from the page (Advanced → System).
//
// Replaces the long automatic tests of the installation: a quick look at what
// matters while listening, run in a thread at the lowest priority (nice 19), the
// sound keeps its real-time core:
//   - the Pi: model, cores, memory;
//   - power supply (under-voltage, throttling) and temperature;
//   - the sound card: open, format, dropouts, automatic restarts;
//   - the live load of the processing;
//   - a short benchmark with the current settings (and 96 kHz), on synthetic music;
//   - a self-test of the cleaning: share of the click energy removed on synthetic
//     clicks, with the default settings (the same value on every machine);
//   - free space (SD card), helpers installed (USB key, power buttons).
// The result is a JSON array of {"id", "lvl": ok|warn|bad|info, "v": [values]};
// the page writes the sentences (English / French).
// Original work.
#pragma once

#include "decrackle.h"   // Chain, ChainParams
#include "presets.h"     // defaultChainParams
#include "synth.h"       // synthetic music and clicks (tests)

#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <time.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace vc {

struct CheckInput {
    double rate = 48000;
    ChainParams prm;
    bool engineOpen = false;
    std::string outState, format, inDev, outDev;
    unsigned xruns = 0, restarts = 0;
    float loadAvg = 0, loadMax = 0;
    std::string recDir;
    std::string usbState;          // none / ready / failed…
};

namespace check_detail {

inline std::string readLine(const std::string& p) {
    std::ifstream f(p); std::string s; std::getline(f, s);
    while (!s.empty() && (s.back() == '\0' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}
inline std::string esc(const std::string& s) {
    std::string o;
    for (unsigned char c : s) { if (c == '"' || c == '\\') o += '\\'; if (c >= 0x20) o += char(c); }
    return o;
}
inline double cpuNow() { timespec ts; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts); return ts.tv_sec + ts.tv_nsec * 1e-9; }

// Throttling flags of the Pi firmware (−1: not a Pi / unknown).
inline long throttled() {
    const std::string s = readLine("/sys/devices/platform/soc/soc:firmware/get_throttled");
    if (!s.empty()) return std::strtol(s.c_str(), nullptr, 16);
    if (FILE* p = ::popen("vcgencmd get_throttled 2>/dev/null", "r")) {
        char b[64] = {0};
        const bool got = std::fgets(b, sizeof b, p) != nullptr;
        ::pclose(p);
        const char* e = got ? std::strstr(b, "0x") : nullptr;
        if (e) return std::strtol(e, nullptr, 16);
    }
    return -1;
}

struct RunResult { double cpuPct = 0, removedPct = 0, changeDb = -200; };

// Processes the signal x (interleaved stereo) like vc-live; clean: the same without
// clicks (removed share and change measured against it), truth: the clicks.
inline RunResult run(double fs, const ChainParams& p, const std::vector<float>& x, const std::vector<float>& clean,
                     const std::vector<vctest::ClickTruth>* truth) {
    Chain c;
    c.prepare(fs, 2);
    c.setParams(p);
    const int hop = c.hopSize();
    const size_t F = x.size() / 2;
    std::vector<float> L(hop), R(hop), oL(hop), oR(hop), y(x.size(), 0.f);
    const float* ip[2] = {L.data(), R.data()};
    float* op[2] = {oL.data(), oR.data()};
    const double c0 = cpuNow();
    for (size_t t = 0; t + hop <= F; t += hop) {
        for (int i = 0; i < hop; ++i) { L[i] = x[2 * (t + i)]; R[i] = x[2 * (t + i) + 1]; }
        c.process(ip, op, hop);
        for (int i = 0; i < hop; ++i) { y[2 * (t + i)] = oL[i]; y[2 * (t + i) + 1] = oR[i]; }
    }
    RunResult r;
    r.cpuPct = 100.0 * (cpuNow() - c0) / (double(F) / fs);
    const size_t lat = size_t(c.latency()), skip = size_t(0.5 * fs);
    auto outAt = [&](size_t n, int ch) { return n + lat < F ? double(y[2 * (n + lat) + ch]) : 0.0; };
    if (truth) {
        const size_t m = size_t(1e-3 * fs);
        double ein = 0, eout = 0;
        for (const auto& k : *truth) {
            if (k.start < skip + m || k.start + k.len + m + lat >= F) continue;
            for (size_t n = k.start - m; n < k.start + k.len + m; ++n) {
                const double ref = clean[2 * n + k.ch];
                ein += (x[2 * n + k.ch] - ref) * (x[2 * n + k.ch] - ref);
                eout += (outAt(n, k.ch) - ref) * (outAt(n, k.ch) - ref);
            }
        }
        r.removedPct = ein > 0 ? 100.0 * (1.0 - eout / ein) : 0;
    } else {
        double es = 0, ed = 0;
        for (size_t n = skip; n + lat < F; ++n)
            for (int ch = 0; ch < 2; ++ch) { const double ref = clean[2 * n + ch], d = outAt(n, ch) - ref; es += ref * ref; ed += d * d; }
        r.changeDb = es > 0 && ed > 0 ? 10 * std::log10(ed / es) : -200;
    }
    return r;
}

} // namespace check_detail

// Runs everything (a few seconds on a Pi 3). Called from a thread of its own.
constexpr double kSelfTestRef = 49.0;   // result of the self-test (x86-64 and ARM64)

inline std::string runChecks(const CheckInput& in) {
    using namespace check_detail;
    ::setpriority(PRIO_PROCESS, pid_t(::syscall(SYS_gettid)), 19);
    std::ostringstream o;
    bool first = true;
    auto item = [&](const char* id, const char* lvl, std::initializer_list<std::string> v) {
        o << (first ? "" : ",") << "{\"id\":\"" << id << "\",\"lvl\":\"" << lvl << "\",\"v\":[";
        bool f2 = true;
        for (const auto& s : v) { o << (f2 ? "" : ",") << "\"" << esc(s) << "\""; f2 = false; }
        o << "]}";
        first = false;
    };
    char b[64];
    auto fmt = [&](const char* f, double v) { std::snprintf(b, sizeof b, f, v); return std::string(b); };

    // The Pi
    std::string model = readLine("/proc/device-tree/model");
    if (model.empty()) model = "Linux";
    long memKb = 0;
    { std::ifstream f("/proc/meminfo"); std::string k; f >> k >> memKb; }
    item("model", "info", {model, std::to_string(std::thread::hardware_concurrency()), std::to_string(memKb / 1024)});

    // Power supply and temperature
    const long th = throttled();
    if (th >= 0) {
        const bool uvNow = th & 0x1, uvPast = th & 0x10000, thNow = th & 0x6, thPast = th & 0x60000;
        std::snprintf(b, sizeof b, "0x%lx", th);
        item("power", uvNow ? "bad" : (uvPast || thNow) ? "warn" : thPast ? "warn" : "ok",
             {b, uvNow ? "now" : uvPast ? "past" : thNow ? "thNow" : thPast ? "thPast" : "ok"});
    }
    const std::string t = readLine("/sys/class/thermal/thermal_zone0/temp");
    if (!t.empty()) {
        const double c = std::atof(t.c_str()) / 1000.0;
        item("temp", c >= 80 ? "bad" : c >= 70 ? "warn" : "ok", {fmt("%.0f", c)});
    }

    // Sound card
    if (!in.engineOpen) item("card", "bad", {in.inDev, in.outDev});
    else item("card", (in.xruns > 0 || in.restarts > 0 || in.outState != "RUNNING") ? "warn" : "ok",
              {in.inDev, in.outDev, fmt("%.0f", in.rate), in.format, std::to_string(in.xruns), std::to_string(in.restarts), in.outState});
    if (in.engineOpen)
        item("load", in.loadMax > 85 ? "warn" : "ok", {fmt("%.0f", in.loadAvg), fmt("%.0f", in.loadMax)});

    // Benchmark and self-test with the current settings (anti-distortion off: it needs a side).
    ChainParams p = in.prm;
    p.dist.enabled = false;
    p.mode = Mode::Repair;
    const double fs = in.rate > 0 ? in.rate : 48000;
    // One synthetic piece (6 s at 48 kHz), reused: the synthesis costs more than the cleaning.
    const auto clean48 = vctest::synthStereo(48000, size_t(48000 * 6), vctest::kAll, 99);
    auto clicks48 = clean48;
    const auto truth48 = vctest::addClicks(clicks48, 2, 48000, 15, 2.0, 98);
    {
        // Load with the current settings, at the current rate. One core per channel in
        // vc-live: the busiest core carries about half of it.
        const auto x = fs == 48000 ? clicks48 : [&] { auto c = vctest::synthStereo(fs, size_t(fs * 3), vctest::kAll, 99);
                                                     vctest::addClicks(c, 2, fs, 15, 2.0, 98); return c; }();
        const auto r = run(fs, p, x, x, nullptr);
        item("bench", r.cpuPct > 160 ? "bad" : r.cpuPct > 100 ? "warn" : "ok", {fmt("%.0f", fs / 1000), fmt("%.0f", r.cpuPct)});
    }
    {
        // Self-test of the cleaning, always with the default settings (sensitivity 3,
        // normal protection) on the same difficult synthetic test: the result does not
        // depend on the machine (about 49 % of the click energy removed; dense music,
        // many small clicks hidden in it). Far from it: the program is damaged.
        const auto r = run(48000, defaultChainParams(), clicks48, clean48, &truth48);
        item("quality", std::fabs(r.removedPct - kSelfTestRef) <= 6 ? "ok" : "bad", {fmt("%.0f", r.removedPct), fmt("%.0f", kSelfTestRef)});
    }
    if (fs < 88200) {
        auto x = vctest::synthStereo(96000, size_t(96000 * 2), vctest::kAll, 55);
        vctest::addClicks(x, 2, 96000, 15, 2.0, 54);
        const auto r = run(96000, p, x, x, nullptr);
        item("bench96", r.cpuPct > 140 ? "warn" : "ok", {fmt("%.0f", r.cpuPct)});
    }

    // Storage and helpers
    struct statvfs s;
    if (!in.recDir.empty() && statvfs(in.recDir.c_str(), &s) == 0) {
        const double gb = double(s.f_bavail) * s.f_frsize / 1e9;
        item("disk", gb < 0.3 ? "bad" : gb < 2 ? "warn" : "ok", {fmt("%.1f", gb)});
    }
    if (!in.usbState.empty()) item("usb", in.usbState == "failed" ? "warn" : "info", {in.usbState});
    struct stat st;
    const bool helpers = ::stat("/usr/local/lib/vinylclean/vc-usb", &st) == 0 && ::stat("/usr/local/lib/vinylclean/vc-power", &st) == 0;
    item("helpers", helpers ? "ok" : "warn", {});
    return "[" + o.str() + "]";
}

} // namespace vc
