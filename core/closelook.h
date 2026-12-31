// vinylclean — close look at each suspect of the real-time detector. Original work.
// A very small dilated convolutional network (published architecture: van den
// Oord et al. 2016; Bai et al. 2018) reads the prediction errors around the
// suspect and answers, for every sample, how likely it is that the disc added
// something there and how strong the addition is. It only DETECTS: the repair is
// always done by the autoregressive model. Trained by bench/train/train_look.py.
#pragma once

#include <vector>

namespace vc {

class CloseLook {
public:
    static constexpr int kFeat = 13;     // inputs (see DeclickChannel::lookInputs)
    static int margin();                 // context needed on each side
    static double cost(int n);           // multiply-adds for n samples of interest
    void prepare(int maxLen);            // allocates (n + 2·margin ≤ maxLen)
    // x: kFeat lines (stride apart) of n + 2·margin values. logit, logv: n values. No allocation.
    void run(const float* x, int stride, int n, bool crackle, float* logit, float* logv);
private:
    int W_ = 0;
    std::vector<float> h_, t_;
};

} // namespace vc
