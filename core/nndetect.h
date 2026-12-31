// vinylclean — small neural detector of the "Maximum quality" cleaning.
// Original work. A dilated one-dimensional convolutional network (a published
// architecture: van den Oord et al. 2016; Bai et al. 2018) looks at the
// errors of the autoregressive models and answers, for every sample:
//  - how likely it is that the disc added something there;
//  - how strong the addition is (expected power).
// It only DETECTS: the repair is always done by the autoregressive models.
// Trained by bench/train/train_nn.py on freely licensed music with defects added.
#pragma once

#include <vector>

namespace vc {

class NnDetector {
public:
    static constexpr int kFeat = 12;     // features of the channel to analyse (see maxclean.cpp)
    static constexpr int kOther = 9;     // … the first ones, for the other channel
    // Context needed on each side of the samples of interest.
    static int margin();
    // own: kFeat arrays of n values, other: kOther arrays.
    // logit, logv: n values. Not thread-safe (one object per thread).
    void run(const float* const* own, const float* const* other, int n, float* logit, float* logv);
private:
    std::vector<float> in_, h_, t_, out_;
};

} // namespace vc
