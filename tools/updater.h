// vinylclean — "Update" button: latest published version and progress of the
// update (done by scripts/vc-update). Original work.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <string>

namespace vc {

// "1.15.0" / "v1.15.0" → comparable number; −1 if it is not exactly X.Y.Z.
inline long long versionNumber(const std::string& s) {
    int a, b, c, n = 0;
    const char* p = s.c_str();
    if (*p == 'v') ++p;
    if (std::sscanf(p, "%d.%d.%d%n", &a, &b, &c, &n) != 3 || p[n] != 0) return -1;
    if (a < 0 || b < 0 || c < 0 || a > 9999 || b > 9999 || c > 9999) return -1;
    return (a * 10000LL + b) * 10000LL + c;
}

// Highest version in the output of "git ls-remote --tags --refs" ("" if none).
inline std::string latestTag(const std::string& refs) {
    std::string best;
    long long bestN = -1;
    size_t i = 0;
    while (i < refs.size()) {
        size_t e = refs.find('\n', i);
        if (e == std::string::npos) e = refs.size();
        const std::string line = refs.substr(i, e - i);
        i = e + 1;
        const size_t t = line.find("refs/tags/v");
        if (t == std::string::npos) continue;
        const std::string v = line.substr(t + 11);
        const long long n = versionNumber(v);
        if (n > bestN) { bestN = n; best = v; }
    }
    return best;
}

struct UpdateProgress {
    std::string status;   // "", "running", "failed", "done X.Y.Z"
    int step = 0;         // 1 to 4 (install.sh)
    int percent = -1;     // of the build
};

inline std::string readTail(const std::string& path, long max) {
    std::string r;
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        if (std::fseek(f, 0, SEEK_END) == 0) {
            const long n = std::ftell(f);
            std::fseek(f, n > max ? n - max : 0, SEEK_SET);
        }
        char b[1024];
        size_t got;
        while ((got = std::fread(b, 1, sizeof b, f)) > 0 && r.size() < size_t(max)) r.append(b, got);
        std::fclose(f);
    }
    return r;
}

inline UpdateProgress updateProgress(const std::string& dir) {
    UpdateProgress u;
    u.status = readTail(dir + "/status", 100);
    while (!u.status.empty() && (u.status.back() == '\n' || u.status.back() == '\r')) u.status.pop_back();
    if (u.status != "running") return u;
    const std::string log = readTail(dir + "/log", 16000);
    const size_t s = log.rfind("=== ");
    if (s != std::string::npos) u.step = std::atoi(log.c_str() + s + 4);
    if (u.step == 2) {
        const size_t p = log.rfind("%]");
        const size_t b = p == std::string::npos ? p : log.rfind('[', p);
        if (b != std::string::npos && b > s) u.percent = std::atoi(log.c_str() + b + 1);
    }
    return u;
}

} // namespace vc
