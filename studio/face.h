// VinylClean Studio — one side of a record being worked on: the original (never
// changed) + layers of repairs + filters. Nothing is applied for good before the
// export: every step can be undone. Original work.
#pragma once

#include "audio.h"
#include "json.h"

#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace vcs {

// One repair: the new samples of a short stretch.
struct Repair {
    int64_t start = 0;
    int32_t len = 0;
    uint8_t chans = 3;     // bit 0: left, bit 1: right
    float db = -120;       // peak of what is removed (dBFS)
    size_t at = 0;         // place of its samples in Layer::data
};
// Result of one operation (automatic cleaning, repair by hand…). Never changes
// once made: undoing takes the layer out of the list, that is all.
struct Layer {
    int id = 0, ch = 2;
    std::string kind;            // "clean", "hand", "clip", "retouch"
    std::vector<Repair> reps;    // in order, never overlapping
    std::vector<float> data;     // for each repair: len × ch interleaved samples
    // Keeps the places where `out` differs from `in` (n frames from `pos`); two changes
    // less than `join` frames apart are one repair. Only repairs that start in [a, b).
    void addDiff(const float* in, const float* out, int64_t pos, size_t n, int join, int64_t a, int64_t b);
    std::string pack() const;
    static std::shared_ptr<Layer> unpack(const std::string& s, size_t& i);
};

struct Biquad64 { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };
std::vector<Biquad64> highPass(double fs, double fc);              // Butterworth, 24 dB/octave
Biquad64 notch(double fs, double f, double width);

// What must be applied to the original (from the document of the page).
struct FaceState {
    struct Ref { int64_t a, b; const Layer* l; const Repair* r; };
    std::vector<std::vector<Ref>> layers;                 // repairs really applied, layer by layer
    std::vector<std::shared_ptr<const Layer>> keep;
    std::vector<std::pair<int64_t, int64_t>> protect;     // never touched
    std::vector<Biquad64> filters;
    double settle = 0;                                    // seconds for the filters to settle
    float gain[2] = {1, 1};
    int64_t trimA = 0, trimB = 0, fadeIn = 0, fadeOut = 0;
    const uint64_t uid = newUid();                        // two states never have the same one
    FaceState() = default;
    FaceState(const FaceState& o) : layers(o.layers), keep(o.keep), protect(o.protect), filters(o.filters), settle(o.settle),
        gain{o.gain[0], o.gain[1]}, trimA(o.trimA), trimB(o.trimB), fadeIn(o.fadeIn), fadeOut(o.fadeOut) {}
    static uint64_t newUid() { static std::atomic<uint64_t> n{0}; return ++n; }
    bool filtered() const { return !filters.empty() || gain[0] != 1.f || gain[1] != 1.f; }
};

enum class View { Before, After, Removed };

// Reading position of the filters (playback and export: no join between two reads).
struct Stream {
    uint64_t uid = 0;          // state it belongs to
    int64_t next = -1;
    std::vector<std::array<double, 4>> z;
};

class Face {
public:
    explicit Face(std::shared_ptr<Source> s) : src(std::move(s)) { setState(std::make_shared<FaceState>(defaults())); }
    const std::shared_ptr<Source> src;

    FaceState defaults() const { FaceState s; s.trimB = src->frames; return s; }
    // Builds the state described by `doc` (layers from `all`).
    std::shared_ptr<const FaceState> build(const Json& doc, const std::map<int, std::shared_ptr<Layer>>& all) const;
    void setState(std::shared_ptr<const FaceState> s) { std::lock_guard<std::mutex> lk(m_); st_ = std::move(s); }
    std::shared_ptr<const FaceState> state() const { std::lock_guard<std::mutex> lk(m_); return st_; }

    // Original + repairs (no filter). except: repairs that start in this stretch are left out.
    void patched(const FaceState& st, int64_t pos, int64_t n, float* out, const std::pair<int64_t, int64_t>* exceptClean = nullptr) const;
    void render(const FaceState& st, View v, int64_t pos, int64_t n, float* out, Stream* stream = nullptr) const;

    // Drawing. rows: 0 = low … h−1 = high.
    void computePeaks(const FaceState& st, const std::atomic<bool>& stop);   // of the "after" and "removed" views
    // For each of w columns and each channel: min, max, rms (3 floats).
    std::vector<float> wave(View v, double a, double b, int w) const;
    // w × h bytes for each channel, −130…−10 dB (tilted by 3.2 dB per octave).
    std::vector<uint8_t> spectrogram(View v, double a, double b, int w, int h, double f0, double f1) const;

private:
    mutable std::mutex m_;
    std::shared_ptr<const FaceState> st_;
    std::shared_ptr<const Peaks> peaks_[2];   // after, removed
};

} // namespace vcs
