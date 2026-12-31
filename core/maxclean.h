// vinylclean — "Maximum quality" cleaning of a whole recording (not real time).
// Original work (clean-room) based on published methods:
//  - additive model "recording = music + disturbance", music autoregressive,
//    disturbance of unknown strength at each sample, estimated by iterations
//    (Godsill & Rayner 1998, Bayesian restoration; EM algorithm);
//  - detection with the signal before AND after each instant (bidirectional
//    processing, Niedźwiecki & Ciołek 2013), leave-one-out interpolation
//    errors (Ciołek & Niedźwiecki 2017);
//  - high-order models (the whole file is known).
//  - since 1.17.0, a small neural detector (nndetect.h) tells where the disc added
//    something, and how strong; the models do the repair;
//  - since 1.18.0, both channels are repaired together where their music is related
//    (rotation that makes their prediction errors uncorrelated, as in the classical
//    principal component analysis), and the detector sees that comparison too.
#pragma once

#include "decrackle.h"
#include <atomic>
#include <functional>
#include <vector>

namespace vc {

struct MaxStats {
    unsigned long long events = 0;   // damaged stretches repaired
    unsigned long long samples = 0;  // samples changed
};

// Cleans "x" (interleaved, nch channels) in place. p: the usual settings
// (sensitivities, protection, maximum click length). progress: 0..1, called
// from the calling thread only. cancel: set to true to stop (returns false,
// x is then partly processed and must be discarded).
bool maxClean(std::vector<float>& x, int nch, double fs, const ChainParams& p,
              const std::function<void(double)>& progress = {}, const std::atomic<bool>* cancel = nullptr,
              MaxStats* stats = nullptr, int threads = 0);

} // namespace vc
