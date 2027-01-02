// The measures of studio/analyse.cpp, for fit.py (the very code of the program).
// g++ -std=c++17 -O3 -shared -fPIC -Icore -Itools -Istudio -o libmeasure.so bench/advice/measure.cpp studio/analyse.cpp studio/face.cpp core/*.cpp -lpthread
#include "analyse.h"

// Not used here: nothing is read from a file.
namespace vcs {
TrimInfo findTrim(const Source& s) { return {0, s.frames}; }
Peak peakOf(const float*, size_t, int) { return {}; }
Source::~Source() {}
void Source::read(int64_t, int64_t, float*) const {}
void RandomFile::close() {}
}

// out: 23 values for each strength (repairs added, sums of their 20 signs, clicks, crackles).
extern "C" void measure(const float* x, const float* y, long frames, unsigned rate, long a, long b, double* out) {
    const size_t n = size_t(frames) * 2;
    const std::vector<float> in(x, x + n);
    std::array<std::vector<vcs::Event>, 5> by;
    for (size_t s = 0; s < 5; ++s) by[s] = vcs::measureRepairs(in, std::vector<float>(y + s * n, y + (s + 1) * n), 2, rate, a, b);
    vcs::Excerpt e;
    vcs::summarise(e, by);
    for (auto& t : e.at) { *out++ = t.added; for (double v : t.signs) *out++ = v; *out++ = t.clicks; *out++ = t.crackles; }
}
