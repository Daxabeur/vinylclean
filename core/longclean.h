// vinylclean — "Maximum quality" (maxclean.h) of a long recording, read and
// written little by little: the memory needed does not depend on its length.
// Used by the desktop version (file cleaning) and by Studio: same result, bit
// for bit. Original work.
#pragma once

#include "decrackle.h"
#include "maxclean.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <thread>
#include <vector>

namespace vc {

enum class LongClean { Ok, Cancelled, WriteError };

struct LongCleanIO {
    // Reads up to n frames (interleaved) into buf; fewer than n = end of the recording.
    std::function<size_t(float* buf, size_t n)> read;
    // Receives n cleaned frames, in order, with the input they come from. false = stop (write error).
    std::function<bool(const float* clean, const float* raw, size_t n)> put;
    std::function<bool(double)> progress;   // 0..1; returns false to cancel (optional)
    bool wantRaw = true;                    // `raw` is not needed: a little less work with the anti-distortion
};

// total: length if known (only for the progress). Throws std::bad_alloc.
//
// By stretches of about 90 s, each cleaned with the seconds before and after it as
// context (the whole file at once took 5 GB for 20 minutes at 96 kHz). The joins are
// put where nothing is repaired.
inline LongClean maxCleanLong(int nch, unsigned rate, const ChainParams& prm, uint64_t total, const LongCleanIO& io,
                              uint64_t* repaired = nullptr, uint64_t* framesRead = nullptr) {
    const size_t N = size_t(nch), piece = size_t(90) * rate, before = size_t(4) * rate, after = size_t(3) * rate;
    std::vector<float> in, block(size_t(4096) * N);   // input not finished yet, from frame `base`
    uint64_t base = 0, done = 0, frames = 0;          // `done`: frames already written
    bool end = false, ok = true;
    std::atomic<bool> cancel{false};
    // One core is left to the sound that may be playing.
    const int threads = std::max(1, int(std::thread::hardware_concurrency()) - 1);
    // The anti-distortion follows the side from its start: applied to the joined result.
    ChainParams clicksOnly = prm, distOnly = prm;
    clicksOnly.dist.enabled = false;
    distOnly.declick.intensity = distOnly.decrackle.intensity = 0.f;
    Chain dc;
    const bool dist = prm.dist.enabled;
    size_t skip = 0;
    if (dist) {
        dc.prepare(rate, nch);
        dc.setParams(distOnly);
        if (prm.dist.autoPos) dc.distStartSide();
        skip = size_t(dc.latency());
    }
    std::deque<float> dry;
    std::vector<std::vector<float>> pl(N, std::vector<float>(512));
    std::vector<const float*> pi(N);
    std::vector<float*> po(N);
    for (size_t c = 0; c < N; ++c) { pi[c] = pl[c].data(); po[c] = pl[c].data(); }
    auto put = [&](const float* clean, const float* raw, size_t n) { ok = ok && io.put(clean, raw, n); };
    // Through the anti-distortion (its delay removed). raw = nullptr: silence, to push the end out.
    auto throughDist = [&](const float* clean, const float* raw, size_t n) {
        std::vector<float> o, r;
        for (size_t i = 0; ok && i < n; i += 512) {
            const size_t m = std::min<size_t>(512, n - i);
            for (size_t j = 0; j < m; ++j) for (size_t c = 0; c < N; ++c) pl[c][j] = clean ? clean[(i + j) * N + c] : 0.f;
            if (raw && io.wantRaw) dry.insert(dry.end(), raw + i * N, raw + (i + m) * N);
            dc.process(pi.data(), po.data(), int(m));
            const size_t k0 = std::min(skip, m);
            skip -= k0;
            o.clear();
            for (size_t j = k0; j < m; ++j) for (size_t c = 0; c < N; ++c) o.push_back(pl[c][j]);
            r.assign(o.size(), 0.f);
            if (io.wantRaw) for (auto& v : r) { v = dry.front(); dry.pop_front(); }
            if (!o.empty()) put(o.data(), r.data(), o.size() / N);
        }
    };
    if (repaired) *repaired = 0;
    while (ok && !(end && done >= frames)) {
        while (!end && in.size() / N < size_t(done - base) + piece + after) {
            const size_t got = io.read(block.data(), 4096);
            in.insert(in.end(), block.begin(), block.begin() + std::ptrdiff_t(got * N));
            frames += got;
            if (got < 4096) end = true;
        }
        if (frames == done) break;
        std::vector<float> x = in;
        const double all = double(std::max<uint64_t>(std::max<uint64_t>(total, frames), 1)), here = double(done), span = double(std::min<uint64_t>(piece, frames - done));
        if (!maxClean(x, nch, rate, clicksOnly, [&](double f) {
                if (io.progress && !io.progress(std::min(0.999, (here + f * span) / all))) cancel = true;
            }, &cancel, nullptr, threads)) return LongClean::Cancelled;
        const size_t from = size_t(done - base), have = in.size() / N;
        size_t to = have;
        if (!(end && have <= from + piece + after)) {
            // Join: the first place after the 90 s where 5 ms are left as they were.
            const size_t quiet = size_t(rate) / 200, last = from + piece + after / 2;
            size_t run = 0;
            to = from + piece;
            for (size_t i = to; i < last; ++i) {
                bool same = true;
                for (size_t c = 0; c < N; ++c) same = same && x[i * N + c] == in[i * N + c];
                run = same ? run + 1 : 0;
                if (run == quiet) { to = i - quiet / 2; break; }
            }
        }
        bool inside = false;   // number of damaged spots repaired
        size_t since = 0;
        for (size_t i = from; repaired && i < to; ++i) {
            bool same = true;
            for (size_t c = 0; c < N; ++c) same = same && std::fabs(x[i * N + c] - in[i * N + c]) <= 1e-6f;
            since = same ? since + 1 : 0;
            if (!same && !inside) { ++*repaired; inside = true; }
            if (since > 8) inside = false;
        }
        if (dist) throughDist(&x[from * N], &in[from * N], to - from); else put(&x[from * N], &in[from * N], to - from);
        done = base + to;
        const size_t drop = done - base > before ? size_t(done - base) - before : 0;
        in.erase(in.begin(), in.begin() + std::ptrdiff_t(drop * N));
        base += drop;
    }
    if (ok && dist) throughDist(nullptr, nullptr, size_t(dc.latency()));
    if (framesRead) *framesRead = frames;
    return ok ? LongClean::Ok : LongClean::WriteError;
}

} // namespace vc
