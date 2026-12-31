// vinylclean — least-squares autoregressive interpolation (LSAR).
// Published principle: Vaseghi & Rayner (1990); Godsill & Rayner, "Digital Audio
// Restoration" (1998). The missing samples are chosen to minimize the energy
// of the AR model's prediction error around the gap.
// Original work: banded Toeplitz system solved by banded Cholesky.
#pragma once

#include <vector>

namespace vc {

class LsarInterpolator {
public:
    // maxGap: maximum gap length; maxOrder: maximum AR order.
    // Allocates all memory (call outside the audio thread).
    void prepare(int maxGap, int maxOrder);

    // Replaces x[start .. start+len) with the LSAR interpolation.
    // c[0..p] = [1, -a_1, ..., -a_p] (prediction-error filter).
    // Requirements: x[start-p .. start+len+p) accessible; len ≤ maxGap.
    // Returns false if the requirements are not met (nothing is modified).
    bool solve(float* x, int start, int len, const double* c, int p);
    // Variant with a prior estimate "prior" (len values) of weight
    // lambda: minimizes Σ e² + λ Σ (u − prior)².
    bool solve(float* x, int start, int len, const double* c, int p, const float* prior, double lambda);
    // Variant with one weight per sample: minimizes Σ e² + Σ lam[i] (u_i − prior_i)².
    // A large weight keeps the sample close to the prior (the original, where the
    // click is weak); a weight of 0 is the plain interpolation.
    bool solveWeighted(float* x, int start, int len, const double* c, int p, const float* prior, const double* lam);

    // Diagonal of T⁻¹ (posterior variance of each sample, in units of σe²) for the
    // system of the last successful solve.
    void inverseDiag(int len, int p, double* out);

    // Several solutions of the same gap with other weights: prepareGap() once (the
    // part that depends on the model and on the known samples), then solveGap().
    bool prepareGap(const float* x, int start, int len, const double* c, int p);
    // Result in x[start …]. prior / lam: as above (null: plain interpolation).
    bool solveGap(float* x, int start, const float* prior, const double* lam, double lambda = 0.0);
    // Multiply-adds of one gap: preparation + n solutions (posterior: with inverseDiag).
    static double cost(int len, int p, int n, bool posterior);

private:
    std::vector<double> inv_, b0_, cr_;
    int len_ = 0, p_ = 0;
    bool solveImpl(float* x, int start, int len, const double* c, int p, const float* prior, double lambda, const double* lam);
    int maxGap_ = 0, maxOrder_ = 0;
    std::vector<double> rc_;   // autocorrelation of filter c
    std::vector<double> xt_;   // context with the gap set to zero
    std::vector<double> ek_;   // error due to the known samples
    std::vector<double> b_;    // right-hand side
    std::vector<double> chol_; // banded Cholesky factor (len × (p+1))
};

} // namespace vc
