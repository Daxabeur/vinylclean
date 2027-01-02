// VinylClean Studio — analysis of a record: which strength suits it?
// 1. The whole music is listened to by the real-time engine (fast): damage, calm and
//    loud passages, attacks.
// 2. Short excerpts drawn at random in every kind of passage are cleaned at the five
//    strengths by the very engine of the final cleaning.
// 3. Each repair is measured (shape, place, both channels…). Going from one strength to the
//    next, do the repairs added look like defects of the disc, or like music? A linear
//    model answers, fitted on simulated records whose clean version is known.
// 4. Statistics (bootstrap by excerpt) say how far the figures can be trusted; more
//    excerpts are drawn until they are precise enough.
// The same files always give the same result, whatever the computer. Nothing is changed:
// this only gives figures and an advice. Original work, published methods (see analyse.cpp).
#pragma once

#include "ops.h"

#include <array>

namespace vcs {

constexpr double kExSec = 6, kExBefore = 1.5, kExAfter = 1;   // excerpt, and sound around it
constexpr int kMeasures = 16, kSigns = 20;   // kSigns: the measures and four shares

// One repair of an excerpt, measured.
struct Event {
    int64_t start = 0;                     // frame in the buffer
    int32_t len = 0;
    bool click = false;                    // stronger than the sound around it (otherwise: crackle)
    std::array<float, kMeasures> f{};      // see measureRepair()
    int first = 0;                         // smallest strength (0 to 4) that repairs this place
};
// Repairs between the buffer `x` (interleaved) and its cleaned version `y`, that start in [a, b).
std::vector<Event> measureRepairs(const std::vector<float>& x, const std::vector<float>& y, int ch, unsigned rate, int64_t a, int64_t b);
bool isMono(const std::vector<float>& x, int ch);
// Fills `first`. byForce: the repairs of the same excerpt at the strengths 1 to 5.
void findFirst(std::array<std::vector<Event>, 5>& byForce);

struct Excerpt {
    int face = 0;                          // rank in the list analysed
    int64_t a = 0, b = 0;
    int third = 0, kind = 0;               // 0 start, 1 middle, 2 end; 0 calm, 1 loud, 2 attacks
    bool mono = false;                     // both channels are the same
    double sec = 0, weight = 1;            // length; number of passages it stands for
    // added: repairs that the strength below does not make; signs: sums of their measures.
    struct At { int clicks = 0, crackles = 0, added = 0; double changed = 0; std::array<double, kSigns> signs{}; };
    std::array<At, 5> at;
    std::array<std::shared_ptr<Layer>, 5> cleaned;   // repairs at each strength (to listen to them)
};
// Counts and sums of `at`, from the repairs of the excerpt at the five strengths.
void summarise(Excerpt& e, std::array<std::vector<Event>, 5>& byForce);
struct Range { double v = 0, lo = 0, hi = 0; };   // estimate and its 95 % interval
struct Advice {
    int strength = 3, protect = 1;
    int confidence = 0;                    // 0 low, 1 medium, 2 high (share of errors on the bench: README)
    int outside = 0;                       // inputs of the model beyond what it was fitted on
    double stable = 0;                     // share of the bootstrap draws where this strength is the best, or nearly
    std::array<int, 5> risk{};             // for the music: 0 low, 1 not known, 2 high
    std::array<Range, 5> clicks, crackles, changed;   // per minute (changed: share of the samples)
    std::array<Range, 5> harm;             // places where music may be damaged, per minute (estimated)
    std::array<double, 5> cost{};          // what the advice minimises (strength 1: 0; one unit is a clear error)
};
struct AnalysedFace { std::shared_ptr<Face> face; std::shared_ptr<const FaceState> st; };
struct Analysis {
    std::vector<Excerpt> ex;
    Advice advice;
    int stop = 0;                          // why no more excerpts: 0 precise enough, 1 all the music was used, 2 the most allowed
    double heard = 0;                      // seconds of music listened to (all of it)
    double clicksPerMin = 0;               // found by the real-time engine on all the music
    double grooveClicks = -1, grooveSec = 0;   // in the groove without music (−1: none long enough)
    struct Part { double sec = 0, clicks = 0; };
    std::vector<Part> faces;               // for each side
};

// Draws of the excerpts: seconds [0, n) of music, classed by third and by kind.
struct Window { int face = 0; int64_t a = 0, b = 0; int third = 0, kind = 0; };
// Order in which the windows are used: proportional to the strata at any moment, random inside (seed).
std::vector<size_t> drawOrder(const std::vector<Window>& w, uint64_t seed, size_t count);
// Statistics on the excerpts (weights from the strata).
Advice advise(std::vector<Excerpt>& ex, const std::vector<Window>& all, uint64_t seed);

bool analyse(const std::vector<AnalysedFace>& faces, const CleanOptions& o, Analysis& out, const Progress& progress, std::string& err, int threads = 0);
// The five versions of one excerpt (repairs only). false: cancelled. Several at once: see `threads`.
bool cleanExcerpt(const AnalysedFace& f, const CleanOptions& o, Excerpt& e, const Progress& progress);
bool cleanExcerpts(const std::vector<AnalysedFace>& faces, const CleanOptions& o, std::vector<Excerpt*> todo, int threads, const Progress& progress);
// The excerpts worth judging by ear: where the strengths differ the most, then `random` others. Ranks in `ex`.
std::vector<std::pair<int, bool>> toJudge(const std::vector<Excerpt>& ex, int count, int random, uint64_t seed);

} // namespace vcs
