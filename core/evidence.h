// vinylclean — "is this really a defect of the disc?" Original work.
//
// Used by the MAXIMUM protection: the last word on every repair, in real time
// and in maximum quality. The question is asked for one event at a time, from
// what the ear and the physics of a record say of a click:
//  - it stands out of everything around it, not only of the average;
//  - after it, the sound goes back to exactly what it was (a note does not);
//  - once it is taken out, what remains is ordinary music;
//  - it happens once (the pulses of a voice, a reed, a synthesizer repeat);
//  - the two walls of the groove are seldom hit the same way.
// These measurements are combined by a very small network (one hidden layer),
// trained on clean and damaged music, with a threshold placed above everything
// clean music was able to produce. In doubt: not a defect.
#pragma once

#include "lsar.h"
#include <vector>

namespace vc {

class Evidence {
public:
    static constexpr int kFeat = 21;
    void prepare(double fs);   // allocates everything
    int  left() const { return left_; }     // useful context before / after the event
    int  right() const { return right_; }
    // own / other: the recording around the event ("other" may be null), n
    // samples; the event is [s, e). Fills f (kFeat values); false: not enough
    // context, or silence.
    // quick: gives up early on events that cannot be certain.
    bool measure(const float* own, const float* other, int n, int s, int e, float* f, bool quick = false);
    // The higher, the surer (0: as likely as not).
    float raw(const float* f) const;
    // > 0: certainly a defect.
    float score(const float* f) const;
    // margin: surer still (another event close by troubles the measurements).
    bool isDefect(const float* own, const float* other, int n, int s, int e, float margin = 0.f);
    // Fills f[12] and f[13] (the longest part); call measure() first.
    void comesBack(const float* own, const float* other, int n, int e, float* f);
private:
    void errors(const float* x, int a0, int a1, int s, int e, std::vector<float>& g);
    double fs_ = 48000;
    int pk_ = 0;
    int p_ = 24, w_ = 480, left_ = 1440, right_ = 480, g1_ = 48, hw_ = 24, lagMin_ = 24, twin_ = 48;
    std::vector<float> xw_, ef_, g_, go_, abs_, cf_, cr_, d2_;
    std::vector<double> r_, a_, t_, c_, cum_;
    std::vector<float> fix_;
    LsarInterpolator lsar_;
    int maxGap_ = 240;
};

} // namespace vc
