// vinylclean — dynamics of the side being played, measured on the ORIGINAL
// sound (turntable signal after the phono preamp, before any cleaning), from
// the moment the stylus is dropped to now. For the "loudness war" question:
// how much dynamics does this music really have?
//
//  - DR: crest factor of the loudest passages, the published "DR" method
//    (3 s blocks; RMS of each block = √(2·mean x²); DR of a channel =
//    second highest block peak / RMS of the loudest 20 % of the blocks, in dB;
//    mean of the channels). DR 14 and more: very dynamic; 8 to 13: moderate;
//    7 and less: strongly compressed.
//  - PLR: highest sample peak − integrated loudness (dB).
//  - Integrated loudness: ITU-R BS.1770-4 (K-weighting, 400 ms blocks every
//    100 ms, absolute gate −70 LUFS, relative gate −10 LU).
//
// The audio thread K-weights the original (2 small filters per sample) and,
// every period, puts the sums of each channel into a lock-free queue.
// A new side starts when the groove comes back after ≥ 6 s of "arm up", or on
// request ("New side" button, or "I am dropping the stylus" of the anti-distortion).
//
// "Arm up": no treble peak above −50 dBFS (neither music nor loud surface noise;
// the hum of the raised arm is ignored) AND a treble level close to the floor of
// the electronics, learned the previous times the arm was raised. On a clean
// record, very quiet music or the groove between two tracks can stay under
// −50 dBFS for a long time, but the groove noise is still 10 to 20 dB above the
// floor of the raised arm: it is not taken for a raised arm any more. Before the
// floor is known (start of the program), the −50 dBFS rule alone decides.
// 30 s under −50 dBFS end the side anyway (the floor may have risen: more gain).
// Original work based on the public standards.
#pragma once

#include "loudness.h"
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <string>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace vc {

struct SideItem { float kl, kr, ll, rr, pl, pr, ph, th; uint32_t n; };   // K-weighted Σx², Σx², peaks, treble peak, treble Σx²

struct SideRing {                       // single-producer / single-consumer queue
    static constexpr uint32_t N = 1024;
    SideItem buf[N];
    std::atomic<uint32_t> w{0}, r{0};
    void push(const SideItem& it) {
        const uint32_t wi = w.load(std::memory_order_relaxed);
        if (wi - r.load(std::memory_order_acquire) >= N) return;   // full: skip
        buf[wi % N] = it;
        w.store(wi + 1, std::memory_order_release);
    }
    bool pop(SideItem& it) {
        const uint32_t ri = r.load(std::memory_order_relaxed);
        if (ri == w.load(std::memory_order_acquire)) return false;
        it = buf[ri % N];
        r.store(ri + 1, std::memory_order_release);
        return true;
    }
};

// Audio thread: K-weighting filters of the two channels + sums of one period.
// The treble peak (high-pass 1 kHz) tells "stylus in the groove" from "arm raised":
// the groove always brings surface noise and ticks in the treble, while with the
// arm raised there is only hum (bass) and a little hiss, whatever the gain.
struct SideTap {
    Biquad shelf[2], hp[2], tre[2];
    void prepare(double fs) {
        for (int c = 0; c < 2; ++c) {
            kWeighting(fs, shelf[c], hp[c]);
            // Butterworth high-pass, 1 kHz, 2nd order.
            const double K = std::tan(M_PI * 1000.0 / fs), Q = 0.7071067811865476, a0 = 1.0 + K / Q + K * K;
            tre[c].b0 = float(1.0 / a0); tre[c].b1 = float(-2.0 / a0); tre[c].b2 = float(1.0 / a0);
            tre[c].a1 = float(2.0 * (K * K - 1.0) / a0); tre[c].a2 = float((1.0 - K / Q + K * K) / a0);
        }
    }
    SideItem sums(const float* l, const float* r, size_t n) {
        double kl = 0, kr = 0, ll = 0, rr = 0, tl = 0, tr = 0; float pl = 0, pr = 0, ph = 0;
        for (size_t i = 0; i < n; ++i) {
            const float a = l[i], b = r[i];
            const float ka = hp[0].tick(shelf[0].tick(a)), kb = hp[1].tick(shelf[1].tick(b));
            kl += double(ka) * ka; kr += double(kb) * kb; ll += double(a) * a; rr += double(b) * b;
            pl = std::fmax(pl, std::fabs(a)); pr = std::fmax(pr, std::fabs(b));
            const float ta = tre[0].tick(a), tb = tre[1].tick(b);
            tl += double(ta) * ta; tr += double(tb) * tb;
            ph = std::fmax(ph, std::fmax(std::fabs(ta), std::fabs(tb)));
        }
        return {float(kl), float(kr), float(ll), float(rr), pl, pr, ph, float(std::max(tl, tr)), uint32_t(n)};
    }
};

// Main thread.
class SideMeter {
public:
    // Results (NAN = not known yet).
    double lufs = NAN, plr = NAN, dr = NAN, peakDb = NAN, seconds = 0;
    bool armUp = true;              // no signal at the moment (arm raised)
    unsigned sideCount = 0;         // number of sides started (the page sees a new side)
    unsigned autoSides = 0;         // of which detected by themselves (stylus dropped after the arm was raised)
    unsigned drops = 0, lifts = 0;  // groove back after the arm was raised (first side too) / arm seen raised

    void reset(unsigned rate) {
        startSide();   // first: the side that ends is measured with its own sample rate
        blockLen_ = std::max(1u, rate / 10); rate_ = std::max(1u, rate);
        // Not "arm raised" yet: music already playing at start (or after a change of
        // card) is not a stylus drop; 6 s of silence first make it one.
        cur_ = Block{}; armBlocks_ = quietBlocks_ = upBlocks_ = 0; armUp = false;
        resetFloor();
        sideCount = 0;
    }
    // The floor of the raised arm must be learned again (other card, gain, preamp).
    void resetFloor() { floorKnown_ = false; floorDb_ = -200.0; }
    // Floor of the raised arm (treble level, dB), NAN if not known yet.
    double floorDb() const { return floorKnown_ ? floorDb_ : NAN; }
    void startSide() {             // "New side" (button, or stylus dropped)
        // The side that ends goes into the history if it lasted at least a minute.
        finish();
        label_.clear(); finished_ = false;
        blocks_.clear(); big_.clear(); bigCur_ = Big{}; nPend_ = 0;
        lufs = plr = dr = peakDb = NAN; seconds = 0; started_ = false;
        ++sideCount;
    }
    // Name of the recording made during the side (the first one seen is kept).
    void setLabel(const std::string& s) {
        if (!label_.empty() || s.empty() || !started_) return;
        size_t n = std::min<size_t>(s.size(), 200);
        while (n > 0 && n < s.size() && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;   // whole UTF-8 characters
        label_ = s.substr(0, n);
    }
    struct Summary { long long end; double seconds, dr, lufs, plr, peak; std::string name; };
    // The side has ended (arm raised, new side, quit): summary if it lasted a minute (once).
    void finish() {
        if (finished_) return;
        compute();
        if (seconds >= 60.0 && std::isfinite(lufs)) {
            fin_ = {(long long)std::time(nullptr), seconds, dr, lufs, plr, peakDb, label_};
            hasFin_ = true; finished_ = true;
        }
    }
    bool takeFinished(Summary& out) { if (!hasFin_) return false; out = fin_; hasFin_ = false; return true; }
    void add(const SideItem& it) {
        cur_.k += double(it.kl) + it.kr; cur_.l += it.ll; cur_.r += it.rr;
        cur_.pl = std::max(cur_.pl, it.pl); cur_.pr = std::max(cur_.pr, it.pr); cur_.ph = std::max(cur_.ph, it.ph);
        cur_.t += it.th; cur_.n += it.n;
        if (cur_.n >= blockLen_) { block(cur_); cur_ = Block{}; }
    }
    // Once per second.
    void compute() {
        const size_t nb = blocks_.size();
        uint64_t total = 0;
        for (const Block& b : blocks_) total += b.n;
        seconds = double(total) / rate_;
        if (nb < 4) return;
        // Integrated loudness: 400 ms blocks (4 × 100 ms) every 100 ms.
        auto L = [](double e) { return e > 1e-20 ? -0.691 + 10.0 * std::log10(e) : -200.0; };
        double sum = 0; size_t cnt = 0;
        mom_.clear();
        for (size_t i = 3; i < nb; ++i) {
            const double e = (blocks_[i].k + blocks_[i - 1].k + blocks_[i - 2].k + blocks_[i - 3].k) /
                             double(blocks_[i].n + blocks_[i - 1].n + blocks_[i - 2].n + blocks_[i - 3].n);
            mom_.push_back(e);
            if (L(e) > -70.0) { sum += e; ++cnt; }
        }
        if (cnt) {
            const double rel = L(sum / cnt) - 10.0;
            double s2 = 0; size_t c2 = 0;
            for (double e : mom_) if (L(e) > -70.0 && L(e) > rel) { s2 += e; ++c2; }
            lufs = c2 ? L(s2 / c2) : NAN;
        }
        float pk = 0;
        for (const Block& b : blocks_) pk = std::max(pk, std::max(b.pl, b.pr));
        peakDb = pk > 0 ? 20.0 * std::log10(pk) : NAN;
        plr = (std::isfinite(lufs) && std::isfinite(peakDb)) ? peakDb - lufs : NAN;
        // DR: 3 s blocks of the side (+ the block in progress if it already lasts 1 s).
        // At least 4 whole blocks (12 s of music): before that, one loud and one
        // quiet block would give a meaningless figure.
        const bool withCur = bigCur_.n >= rate_;
        if (big_.size() >= 4) {
            double drs = 0; int nch = 0;
            for (int c = 0; c < 2; ++c) {
                rmsTmp_.clear(); pkTmp_.clear();
                auto put = [&](const Big& b) { rmsTmp_.push_back(std::sqrt(2.0 * (c ? b.r : b.l) / b.n)); pkTmp_.push_back(c ? b.pr : b.pl); };
                for (const Big& b : big_) put(b);
                if (withCur) put(bigCur_);
                std::sort(rmsTmp_.begin(), rmsTmp_.end(), std::greater<double>());
                std::sort(pkTmp_.begin(), pkTmp_.end(), std::greater<double>());
                const size_t top = std::max<size_t>(1, size_t(std::lround(0.2 * rmsTmp_.size())));
                double q = 0; for (size_t i = 0; i < top; ++i) q += rmsTmp_[i] * rmsTmp_[i];
                const double rms = std::sqrt(q / top), pk2 = pkTmp_[1];
                if (rms > 1e-9 && pk2 > 0) { drs += 20.0 * std::log10(pk2 / rms); ++nch; }
            }
            dr = nch ? std::max(0.0, drs / nch) : NAN;
        }
    }

private:
    struct Block { double k = 0, l = 0, r = 0, t = 0; float pl = 0, pr = 0, ph = 0; uint32_t n = 0; };
    struct Big { double l = 0, r = 0; float pl = 0, pr = 0; uint32_t n = 0; };
    static double tDb(const Block& b) { return 10.0 * std::log10(std::max(1e-30, b.t / std::max(1u, b.n))); }
    // Median treble level (dB) of the last n pending blocks.
    double pendMedian(int n) {
        n = std::min(n, nPend_);
        tmpDb_.clear();
        for (int i = nPend_ - n; i < nPend_; ++i) tmpDb_.push_back(tDb(pend_[i]));
        if (tmpDb_.empty()) return NAN;
        std::sort(tmpDb_.begin(), tmpDb_.end());
        return tmpDb_[tmpDb_.size() / 2];
    }
    void block(const Block& b) {
        const double lvl = 10.0 * std::log10(std::max(1e-30, std::max(b.l, b.r) / b.n));
        const double t = tDb(b);
        const bool none = lvl < -110.0 || t < -120.0;         // nothing at all (digital silence, card silent)
        // No treble peak above −50 dBFS: a gap between tracks, very quiet music, or the arm raised.
        const bool quiet = none || b.ph < 3.16e-3f;
        if (armUp) {
            // Waiting for the stylus: groove again if a treble peak is back, or if the
            // treble level stays 10 dB above the floor of the raised arm (quiet lead-in).
            upBlocks_ = (!quiet || (floorKnown_ && !none && t > floorDb_ + kUpDb)) ? upBlocks_ + 1 : 0;
            if (quiet && upBlocks_ < kUpBlocks) {
                if (!none) { floorDb_ = floorKnown_ ? std::min(floorDb_, t) : t; floorKnown_ = true; }
                ++armBlocks_; ++quietBlocks_;
                return;
            }
        } else if (quiet) {
            // Close to the floor of the raised arm (or floor not known yet: the −50 dBFS rule alone).
            const bool atFloor = none || !floorKnown_ || t < floorDb_ + kFloorDb;
            armBlocks_ = atFloor ? armBlocks_ + 1 : 0;
            ++quietBlocks_;
            if (started_ && nPend_ < kPendMax) pend_[nPend_++] = b;     // counted only if the music comes back
            const bool lift = armBlocks_ >= kArm, longQuiet = quietBlocks_ >= kQuietMax;
            if (lift || longQuiet) {                 // arm raised, not counted
                // The floor only goes down here (a long quiet passage must not raise it);
                // it is learned again after a change of card, gain or preamp.
                const double med = pendMedian(kArm);
                if (lift && std::isfinite(med) && med > -120.0) { floorDb_ = floorKnown_ ? std::min(floorDb_, med) : med; floorKnown_ = true; }
                if (started_) { finish(); ++lifts; }   // the side is over: into the history now
                armUp = true; nPend_ = 0; upBlocks_ = 0;
                armBlocks_ = kArm;                     // "6 s of arm up" already
            }
            return;
        }
        if (armUp) ++drops;                                                            // groove again (automatic recording)
        if (armUp && armBlocks_ >= kArm && started_) { startSide(); ++autoSides; }   // the stylus is dropped again: new side
        armBlocks_ = quietBlocks_ = upBlocks_ = 0; armUp = false; started_ = true;
        for (int i = 0; i < nPend_; ++i) append(pend_[i]);
        nPend_ = 0;
        append(b);
    }
    void append(const Block& b) {
        if (blocks_.size() < 36000) blocks_.push_back(b);   // ≤ 1 hour
        bigCur_.l += b.l; bigCur_.r += b.r; bigCur_.pl = std::max(bigCur_.pl, b.pl); bigCur_.pr = std::max(bigCur_.pr, b.pr);
        bigCur_.n += b.n;
        if (bigCur_.n >= 30u * blockLen_) { big_.push_back(bigCur_); bigCur_ = Big{}; }
    }
    static constexpr int kArm = 60;          // 6 s at the floor: arm raised (a gap between tracks is shorter)
    static constexpr int kQuietMax = 300;    // 30 s under −50 dBFS but above the floor: arm raised anyway
    static constexpr int kPendMax = kQuietMax;
    static constexpr int kUpBlocks = 5;      // 0.5 s above the floor: stylus dropped (quiet lead-in)
    static constexpr double kFloorDb = 6.0;  // "at the floor": less than 6 dB above it
    static constexpr double kUpDb = 10.0;    // groove again: 10 dB above the floor
    Block pend_[kPendMax];
    int nPend_ = 0;
    int quietBlocks_ = 0, upBlocks_ = 0;
    bool floorKnown_ = false;
    double floorDb_ = -200.0;
    std::vector<double> tmpDb_;
    unsigned blockLen_ = 4800, rate_ = 48000;
    std::string label_;
    Summary fin_{};
    bool hasFin_ = false, finished_ = false;
    Block cur_;
    std::vector<Block> blocks_;
    std::vector<Big> big_;
    Big bigCur_;
    int armBlocks_ = 0;
    bool started_ = false;
    std::vector<double> mom_, rmsTmp_, pkTmp_;
};

// History of the last sides (newest first), kept in a small text file:
// one side per line "end|seconds|dr|lufs|plr|peak|name".
class SideHistory {
public:
    std::vector<SideMeter::Summary> items;
    static constexpr size_t kMax = 50;
    void add(const SideMeter::Summary& s) {
        items.insert(items.begin(), s);
        if (items.size() > kMax) items.resize(kMax);
    }
    // open(path, mode): fopen, or a UTF-8 aware version on Windows.
    template <class Open> void load(const std::string& path, Open open) {
        items.clear();
        FILE* f = open(path, "rb");
        if (!f) return;
        char line[512];
        while (items.size() < kMax && std::fgets(line, sizeof line, f)) {
            SideMeter::Summary s{};
            int pos = 0;
            if (std::sscanf(line, "%lld|%lf|%lf|%lf|%lf|%lf|%n", &s.end, &s.seconds, &s.dr, &s.lufs, &s.plr, &s.peak, &pos) < 6 || pos <= 0) continue;
            s.name = line + pos;
            while (!s.name.empty() && (s.name.back() == '\n' || s.name.back() == '\r')) s.name.pop_back();
            items.push_back(s);
        }
        std::fclose(f);
    }
    template <class Open> bool save(const std::string& path, Open open) const {
#ifdef _WIN32
        const std::string& tmp = path;
#else
        const std::string tmp = path + ".tmp";   // then renamed: a power cut keeps the old list
#endif
        FILE* f = open(tmp, "wb");
        if (!f) return false;
        for (const auto& s : items) {
            std::string n = s.name;
            for (char& c : n) if (c == '\n' || c == '\r' || c == '|') c = ' ';
            std::fprintf(f, "%lld|%.1f|%.2f|%.2f|%.2f|%.2f|%s\n", s.end, s.seconds, std::isfinite(s.dr) ? s.dr : -1.0,
                         s.lufs, std::isfinite(s.plr) ? s.plr : -1.0, std::isfinite(s.peak) ? s.peak : -200.0, n.c_str());
        }
#ifdef _WIN32
        return std::fclose(f) == 0;
#else
        bool ok = std::fflush(f) == 0 && ::fsync(fileno(f)) == 0;
        ok = std::fclose(f) == 0 && ok;
        return ok && std::rename(tmp.c_str(), path.c_str()) == 0;
#endif
    }
    // {"type":"sides","items":[{"end":…,"sec":…,"dr":…,"lufs":…,"plr":…,"name":"…"}]}
    template <class Esc> std::string json(Esc esc) const {
        std::string o = "{\"type\":\"sides\",\"items\":[";
        char b[200];
        for (size_t i = 0; i < items.size(); ++i) {
            const auto& s = items[i];
            std::snprintf(b, sizeof b, "%s{\"end\":%lld,\"sec\":%.0f,\"dr\":%s,\"lufs\":%.1f,\"plr\":%s,\"name\":\"", i ? "," : "",
                          s.end, s.seconds, s.dr >= 0 ? std::to_string(s.dr).c_str() : "null", s.lufs,
                          s.plr >= 0 ? std::to_string(s.plr).c_str() : "null");
            o += b; o += esc(s.name); o += "\"}";
        }
        return o + "]}";
    }
};

} // namespace vc
