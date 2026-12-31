// VinylClean Studio — operations on a side: automatic cleaning, repair by hand,
// clipped peaks, retouching of a frequency range, measurements, search of the
// start, the end and the tracks. Original work, published methods (see ops.cpp).
#pragma once

#include "face.h"

#include <functional>
#include <set>

namespace vcs {

using Progress = std::function<bool(double)>;   // 0..1; false = cancel

struct CleanOptions { int strength = 3, protect = 1; float maxClickMs = 2.5f; bool shortOnly = false; };
// Same engine and same result as "Maximum quality" of vinylclean (core/longclean.h).
// [a, b): stretch to clean. nullptr + err ("cancelled", "memory") on failure.
std::shared_ptr<Layer> cleanFace(const Face& f, const FaceState& st, int64_t a, int64_t b, const CleanOptions& o, const Progress& progress, std::string& err);

constexpr double kMaxHandMs = 50;
// Rebuilds [a, b) from the sound just before and after it. chans: bit 0 left, bit 1 right.
std::shared_ptr<Layer> handRepair(const Face& f, const FaceState& st, int64_t a, int64_t b, int chans, std::string& err);

struct ClipInfo { float level[2] = {0, 0}; int peaks = 0; };
ClipInfo findClipping(const Face& f, const FaceState& st, double ratio, const Progress& progress);
std::shared_ptr<Layer> declip(const Face& f, const FaceState& st, double ratio, const Progress& progress, std::string& err);

// Brings the band [f0, f1] of [a, b) down to the level it has just before and after.
std::shared_ptr<Layer> retouch(const Face& f, const FaceState& st, int64_t a, int64_t b, double f0, double f1, double strength, std::string& err);

struct HumInfo { double base = 50; struct H { double f, over; }; std::vector<H> h; };   // over: dB above what surrounds it
HumInfo findHum(const Face& f, const Progress& progress);
struct LevelInfo { double left = -120, right = -120, rumble = -120; };                  // dBFS (rumble: below 20 Hz)
LevelInfo measureLevels(const Face& f, const Progress& progress);

struct TrimInfo { int64_t a = 0, b = 0; };
TrimInfo findTrim(const Source& s);
struct Mark { int64_t t = 0; bool doubt = false; };
// Start of each track inside [a, b). durations (s, 0 = unknown): of the tracks expected on this side; empty = by the silences alone.
// breaks: tracks that begin another side of the record, when the file holds several sides end to end
// (the silence before them can be long).
std::vector<Mark> findTracks(const Source& s, int64_t a, int64_t b, const std::vector<double>& durations, const std::set<size_t>& breaks = {});

} // namespace vcs
