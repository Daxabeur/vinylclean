// vinylclean — real-time declick. Original work (clean-room).
//
// Layout of one channel (linear buffer of B samples, shifted by H at every
// "hop"):
//
//   [ left context | core (H) | right context ]
//     already repaired  analyzed   upcoming (raw)
//
// At each hop: AR model estimation on a window centered on the core,
// forward/backward prediction errors, detection of the clicks that START in
// the core, musical protection, then LSAR interpolation. The H samples that
// can no longer change are sent to the output. The latency is therefore fixed.
#include "declick.h"
#include "quick_weights.h"
#include <cstring>
#include <algorithm>
#include <cmath>
#ifdef VC_DEV
#include <cstdio>
#include <cstdlib>
#endif

namespace vc {

namespace {
constexpr float kSigmaMin  = 3e-6f;   // ≈ −110 dBFS: floor of the standard deviation
constexpr float kThreshAbs = 2e-5f;   // ≈ −94 dBFS: below this, inaudible
constexpr float kLookEdge  = -0.5f;   // close look: log-odds that bound a defect
constexpr float kNearMargin = 1.f;    // evidence asked in addition next to another event
constexpr double kPi = 3.14159265358979323846;
#ifdef VC_DEV
int gDevLat = 0;
#endif
}

float declickThreshold(float intensity) {
    if (!(intensity > 0.f)) return 0.f;
    const float I = std::min(intensity, 10.f);
    // k(1) = 30, k(10) = 4, geometric progression (≈ ×0.80 per step).
    // Scale widened in 0.6 to cover everything from "very light" (k ≈ 22)
    // to "very strong" (k ≈ 5.5); see presets.h.
    // Below k ≈ 4 the noise of the music itself starts being taken for
    // clicks.
    return 30.f * std::pow(4.f / 30.f, (I - 1.f) / 9.f);
}

// ---------------------------------------------------------------------------
// DeclickChannel
// ---------------------------------------------------------------------------

void DeclickChannel::prepare(double fs, bool crackle) {
    fs_ = fs;
    const double r = fs / 48000.0;
    p_ = (fs > 60000.0) ? 32 : 24;
    H_ = std::max(64, roundi(512.0 * r));
    N_ = 2 * H_;
    lmaxMax_ = std::max(8, roundi((crackle ? 0.5e-3 : 5e-3) * fs));
    wPre_  = crackle ? 1 : std::max(1, roundi(2.0 * r));
    wPost_ = crackle ? std::max(1, roundi(1.0 * r)) : std::max(2, roundi(4.0 * r));
    gMerge_ = std::max(3, roundi(6.0 * r));
    gBridge_ = std::max(gMerge_, roundi(0.5e-3 * fs));   // bridge inside a long click
    slack_ = gBridge_ + 8;  // a click straddling two hops is never lost
    g1_ = std::max(8, roundi(1e-3 * fs));
    W_  = std::max(32, roundi(8e-3 * fs));
    decim_ = std::max(2, roundi(4.0 * r));
    tMin_ = roundi(0.4e-3 * fs);   // up to 2.5 kHz (high notes)
    tMax_ = roundi(12e-3 * fs);
    repW_ = std::max(4, roundi(4.0 * r));
    repMin_ = std::max(16, roundi(24.0 * r));
    bigW_ = std::max(32, roundi(8e-3 * fs));
    bigG_ = std::max(4, roundi(1e-3 * fs));
    bigIso_ = std::max(48, roundi(10e-3 * fs));
    bigNear_ = std::max(48, roundi(12e-3 * fs));
    burstPre_ = std::max(16, roundi(2e-3 * fs));
    onsetGap_ = std::max(4, roundi(6.0 * r));
    crackle_ = crackle;
    if (crackle) {
        // A crackle is tiny: threshold barely raised on onsets, no "long
        // event on an onset" rule (it cannot be long).
        onsetGuard = 1.3f;
        strongOnset = 1e9f;
        extentK = 1.0f;       // tight extent: a crackle is a few samples long
        extentRel_ = 0.25f;
        maxGaps_ = 96;
    }
    // Crackle profile: two neighboring crackles are not merged (that would
    // re-invent the healthy music between them).
    mergeDist_ = crackle ? 3 : p_;
    softMax_ = lmaxMax_ + wPre_ + wPost_ + 8;
    keep_.assign(softMax_, 0.f);
    longGap_ = std::max(8, roundi(12.0 * r));
    blk_ = std::max(16, roundi(64.0 * r));
    locHalf_ = roundi(4e-3 * fs);  // 8 ms local window

    const int halfPad  = (N_ - H_) / 2;
    const int detAfter = lmaxMax_ + wPost_ + 2 * gMerge_;
    const int lctx = std::max(halfPad, slack_ + wPre_ + pM_) + std::max(p_, g1_ + W_) + 8;
    const int afterCore = std::max(halfPad, detAfter + 1);
    const int R = afterCore + std::max(pM_, g1_ + W_) + wPost_ + 8;

    // Multiband: the correction of a gap, split into bands, spills over by
    // mbM_ (2.5 ms) on each side; the neighboring music (mbNb_ ≤ 1.5 ms)
    // is the reference. The output is delayed by mbM_ (latency + 2.5 ms).
    mbM_ = roundi(2.5e-3 * fs);
    twinHw_ = std::max(3, roundi(6.0 * r));
    twinLag_ = std::max(8, roundi(1e-3 * fs));
    jointMin_ = std::max(8, roundi(jointMinMs * 1e-3 * fs));
    xTrain_ = roundi(16e-3 * fs);
    mbNb_ = std::max(32, roundi(1.5e-3 * fs));
    C0_ = lctx;
    B_  = lctx + H_ + R;
    i0_ = C0_ - slack_ - wPre_ - mbM_;
    latency_ = B_ - 1 - i0_;
#ifdef VC_DEV
    if (!crackle) gDevLat = latency_;
#endif
    eS_ = C0_ - halfPad;
    eE_ = C0_ + H_ + afterCore;
    dS_ = C0_ - slack_ - gBridge_;
    dE_ = C0_ + H_ + detAfter;

    raw_.assign(B_, 0.f);
    evid_.prepare(fs);
    pastLen_ = evid_.left();
    past_.assign(size_t(pastLen_ + B_), 0.f);
    rest_.assign(B_, 0.f);
    scratch_.assign(B_, 0.f);
    restPre_.assign(B_, 0.f);
    bigCx_.assign(B_ + 1, 0.0);
    bigCd_.assign(B_ + 1, 0.0);
    bigCn_.assign(B_ + 1, 0.0);
    ef_.assign(B_, 0.f);
    md_.assign(B_, 0.f);
    eb_.assign(B_, 0.f);
    win_.resize(N_);
    for (int i = 0; i < N_; ++i)
        win_[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * (i + 0.5) / N_));
    xw_.assign(N_, 0.f);
    absbuf_.assign(std::max(N_, 2 * roundi(4e-3 * fs) + 2), 0.f);
    outQRaw_.assign(H_, 0.f);
    outQRest_.assign(H_, 0.f);
    env_.assign(B_ / decim_ + 2, 0.f);
    r_.assign(p_ + 1, 0.0);
    aD_.assign(p_, 0.0);
    tmp_.assign(p_, 0.0);
    c_.assign(p_ + 1, 0.0);
    aF_.assign(p_, 0.f);
    aRevF_.assign(p_, 0.f);
    cF_.assign(p_ + 1, 0.f);
    rW_.assign(p_ + 1, 0.0); aW_.assign(p_, 0.0); yW_.assign(p_ + 1, 0.0); tW_.assign(p_ + 1, 0.0);
    xW_.assign(N_, 0.f);
    psum_.assign(B_ + 1, 0.0);
    bandAbs_.assign(B_, 0.f);
    bandBg_.assign((dE_ - dS_) / blk_ + 2, 0.f);
    bandGaps_.clear(); bandGaps_.reserve(128);
    {
        // Band-pass filters of the pre-detector (RBJ biquads, Q ≈ 0.7).
        const double bands[2][2] = {{1000.0, 4000.0}, {4000.0, std::min(12000.0, 0.45 * fs)}};
        for (int b = 0; b < 2; ++b) {
            const double f0 = std::sqrt(bands[b][0] * bands[b][1]), bw = bands[b][1] / bands[b][0];
            const double Q = std::sqrt(bw) / (bw - 1.0), w0 = 2.0 * 3.14159265358979323846 * f0 / fs, al = std::sin(w0) / (2.0 * Q);
            const double a0 = 1.0 + al;
            bandF_[b].b0 = float(al / a0); bandF_[b].b1 = 0.f; bandF_[b].b2 = float(-al / a0);
            bandF_[b].a1 = float(-2.0 * std::cos(w0) / a0); bandF_[b].a2 = float((1.0 - al) / a0);
        }
    }
    {
        const double fc[kMbCross] = {1000.0, 3000.0, 7000.0};
        for (int b = 0; b < kMbCross; ++b) {
            // 2nd-order Butterworth (RBJ, Q = 1/√2); forward-backward = 4th order, zero phase.
            const double w0 = 2.0 * kPi * std::min(fc[b], 0.45 * fs) / fs, al = std::sin(w0) / (2.0 * std::sqrt(0.5)), cw = std::cos(w0);
            const double a0 = 1.0 + al;
            mbLP_[b].b0 = float((1.0 - cw) / 2.0 / a0); mbLP_[b].b1 = float((1.0 - cw) / a0); mbLP_[b].b2 = mbLP_[b].b0;
            mbLP_[b].a1 = float(-2.0 * cw / a0); mbLP_[b].a2 = float((1.0 - al) / a0);
        }
        const int gmax = lmaxMax_ + wPre_ + wPost_ + 2 * gBridge_ + 16;
        mbWin_ = gmax + 2 * (mbM_ + 24 + mbNb_) + 8;
        for (int b = 0; b <= kMbCross; ++b) { mbX_[b].assign(mbWin_, 0.f); mbC_[b].assign(mbWin_, 0.f); }
        keep_.assign(std::max<size_t>(keep_.size(), gmax + 8), 0.f);
    }
    bridged_.assign(B_, 0.f); xm_.assign(B_, 0.f); em_.assign(B_, 0.f);
    taper_.resize(B_ / 8);
    for (int i = 0; i < B_ / 8; ++i) taper_[i] = float(0.5 - 0.5 * std::cos(kPi * (i + 0.5) / (B_ / 8)));
    cM_.assign(pM_ + 1, 0.0); cMf_.assign(pM_ + 1, 0.f); cMr_.assign(pM_ + 1, 0.f);
    mHalf_ = roundi(5e-3 * fs);
    lookW_ = std::max(448, lmaxMax_ + wPre_ + wPost_ + 2 * (roundi(1e-3 * fs) + CloseLook::margin()));
    look_.assign(size_t(CloseLook::kFeat) * lookW_, 0.f);
    for (auto* v : {&own_.e, &own_.m, &own_.b, &oth_.e, &oth_.m}) v->assign(B_, 0.f);
    net_.prepare(lookW_);
    lookZ_.assign(lookW_, 0.f); lookV_.assign(lookW_, 0.f); vr_.assign(B_, 0.f);
    jd_.reserve(maxGaps_ * 4);
    e2p_.assign(B_ + 1, 0.0);
    xA_.assign((2 * xK_ + 1) * (2 * xK_ + 1), 0.0);
    xb_.assign(2 * xK_ + 1, 0.0);
    xPrior_.assign(keep_.size(), 0.f);
    xWx_.assign(2 * xTrain_ + keep_.size() + 16, 0.f);
    xWr_.assign(xWx_.size(), 0.f);
    d1_.assign(B_, 0.f);
    d1Sum_.assign(B_ + 1, 0.0);
    repL_.assign(tMax_ + 2, 0.f);
    repR_.assign(tMax_ + 2, 0.f);
    gaps_.clear();
    gaps_.reserve(maxGaps_ * 4);
    sure_.assign(size_t(maxGaps_ * 4), 0);
    gaps1_.reserve(maxGaps_ * 4);
    rej_.reserve(maxGaps_ * 4);
    locSig_.assign((dE_ - dS_) / blk_ + 2, 0.f);
    rH_.assign(pM_ + 1, 0.0);
    aH_.assign(pM_, 0.0);
    tmpH_.assign(pM_, 0.0);
    lsar_.prepare(lmaxMax_ + wPre_ + wPost_ + 4, pM_);
    emLam_.assign(lmaxMax_ + wPre_ + wPost_ + 4, 0.0);
    emAbs_.assign(lmaxMax_ + wPre_ + wPost_ + 4, 0.f);
    emPrior_.assign(lmaxMax_ + wPre_ + wPost_ + 4, 0.f);
    emMin_ = std::max(1, roundi(emMinMs * 1e-3 * fs));
    emPadMin_ = roundi(emPadMinMs * 1e-3 * fs);
    // Clicks (1.16.0, measured on bench/): no band gate after the reweighted
    // repair (it cancelled part of good repairs) and no assumed decay of the
    // click in the widening zones. The decrackler keeps both.
    if (!crackle) emGate = emTauMs = 0.f;
    emTau_ = static_cast<float>(emTauMs * 1e-3 * fs);
    emPadPre_ = roundi(emPadPreMs * 1e-3 * fs);
    emPadPost_ = roundi(emPadPostMs * 1e-3 * fs);
    // Bounded cost (guaranteed real time): per hop (≈ 10.7 ms whatever the rate),
    // at most ≈ 2.4 million multiply-adds, i.e. as much as the plain interpolations
    // of half a hop at 48 kHz with the high-order model (a few ms on a Pi 3).
    emBudget_ = 0.5 * 512.0 * 97.0 * 97.0;
    reset();
}

void DeclickChannel::reset() {
    std::fill(raw_.begin(), raw_.end(), 0.f);
    std::fill(rest_.begin(), rest_.end(), 0.f);
    std::fill(past_.begin(), past_.end(), 0.f);
    std::fill(outQRaw_.begin(), outQRaw_.end(), 0.f);
    std::fill(outQRest_.begin(), outQRest_.end(), 0.f);
    inFill_ = 0;
    rp_ = 1;  // H-1 pending zeros: the latency is B-1-i0 right from the start
    doneUntil_ = 0;
    stats_ = DeclickStats{};
}

bool DeclickChannel::push(const float* in, float* outRaw, float* outRest, int m) {
    const int base = B_ - H_ + inFill_;
    std::memcpy(&raw_[base], in, sizeof(float) * m);
    std::memcpy(&rest_[base], in, sizeof(float) * m);
    const bool doHop = (inFill_ + m == H_);
    const int fromOld = doHop ? m - 1 : m;
    std::memcpy(outRaw, &outQRaw_[rp_], sizeof(float) * fromOld);
    std::memcpy(outRest, &outQRest_[rp_], sizeof(float) * fromOld);
    rp_ += fromOld;
    inFill_ += m;
#ifdef VC_DEV
    devPos_ += m;
#endif
    return doHop;
}

void DeclickChannel::finishHop(float* outRaw, float* outRest) {
    inFill_ = 0;
    *outRaw = outQRaw_[0];
    *outRest = outQRest_[0];
    rp_ = 1;
}

void DeclickChannel::process(const float* in, float* outRaw, float* outRest, int n,
                             const DeclickParams& prm) {
    int done = 0;
    while (done < n) {
        const int m = std::min(n - done, H_ - inFill_);
        if (push(in + done, outRaw + done, outRest + done, m)) {
            hop(prm);
            finishHop(outRaw + done + m - 1, outRest + done + m - 1);
        }
        done += m;
    }
}

void DeclickChannel::estimateAR(const float* x) {
    for (int i = 0; i < N_; ++i) xw_[i] = x[eS_ + i] * win_[i];
    autocorrelation(xw_.data(), N_, p_, r_.data());
    levinson(r_.data(), p_, aD_.data(), tmp_.data());
    if (warp_ != 0.f) {
        // Warped autocorrelation (Härmä et al.): r[k] = Σ x·D^k(x), with
        // D(z) = (z⁻¹ − λ) / (1 − λ z⁻¹). The ordinary model is kept for the repairs.
        const double lam = warp_;
        for (int i = 0; i < N_; ++i) xW_[i] = xw_[i];
        double e0 = 0; for (int i = 0; i < N_; ++i) e0 += double(xw_[i]) * xw_[i];
        rW_[0] = e0;
        for (int k = 1; k <= p_; ++k) {
            double prevIn = 0, prevOut = 0, acc = 0;
            for (int i = 0; i < N_; ++i) {
                const double in = xW_[i];
                const double out = -lam * in + prevIn + lam * prevOut;
                prevIn = in; prevOut = out;
                xW_[i] = float(out);
                acc += double(xw_[i]) * out;
            }
            rW_[k] = acc;
        }
        levinson(rW_.data(), p_, aW_.data(), tmp_.data());
    }
    c_[0] = 1.0;
    cF_[0] = 1.f;
    for (int k = 0; k < p_; ++k) {
        aF_[k] = static_cast<float>(aD_[k]);
        aRevF_[p_ - 1 - k] = aF_[k];
        c_[k + 1] = -aD_[k];
        cF_[k + 1] = -aF_[k];
    }
}

// ef: forward prediction error (one-sided).
// md: matched filter (Vaseghi & Rayner) = ef filtered by the time-reversed
//      error filter. Up to a factor, it is the "two-sided" interpolation
//      error: it peaks ON the damaged samples instead of spreading after
//      them.

// Warped prediction error filter A(D(z)) = 1 − Σ a_k D(z)^k, run forward or
// backward (time-reversed: the matched filter and the backward error).
void DeclickChannel::warpedError(const float* x, int from, int to, float* out, bool backward) {
    const double lam = warp_;
    const int p = p_;
    for (int k = 0; k <= p; ++k) yW_[k] = 0.0;   // y_k at the previous step
    const int step = backward ? -1 : 1;
    int n = backward ? to - 1 : from;
    const int end = backward ? from - 1 : to;
    for (; n != end; n += step) {
        double prevChain = yW_[0];        // y_{k-1} at the previous step
        double cur = x[n];                // y_0 now
        yW_[0] = cur;
        double pred = 0;
        for (int k = 1; k <= p; ++k) {
            const double yk = -lam * cur + prevChain + lam * yW_[k];
            prevChain = yW_[k];
            yW_[k] = yk;
            cur = yk;
            pred += aW_[k - 1] * yk;
        }
        out[n] = float(x[n] - pred);
    }
}

void DeclickChannel::computeErrors(const float* x) {
    if (warp_ != 0.f) {
        // Warm-up of the filters (infinite memory) before the zone used.
        const int w0 = std::max(0, eS_ - 512);
        warpedError(x, w0, B_, ef_.data(), false);
        warpedError(ef_.data(), eS_, B_, md_.data(), true);
        warpedError(x, eS_, B_, eb_.data(), true);
        return;
    }
    const float* ar = aRevF_.data();
    fir(ar, x + eS_ - p_, p_, &ef_[eS_], eE_ + p_ - eS_);
    for (int n = eS_; n < eE_ + p_; ++n) ef_[n] = x[n] - ef_[n];
    fir(cF_.data(), &ef_[eS_], p_ + 1, &md_[eS_], eE_ - eS_);
    fir(aF_.data(), x + eS_ + 1, p_, &eb_[eS_], eE_ - eS_);
    for (int n = eS_; n < eE_; ++n) eb_[n] = x[n] - eb_[n];
}

float DeclickChannel::robustSigma(const float* e) {
    for (int i = 0; i < N_; ++i) absbuf_[i] = std::fabs(e[eS_ + i]);
    const int mid = N_ / 2;
    std::nth_element(absbuf_.begin(), absbuf_.begin() + mid, absbuf_.end());
    const float med = absbuf_[mid];
    const float s = 1.4826f * med;
    return (s > kSigmaMin) ? s : kSigmaMin;  // NaN → floor
}

// Robust standard deviation of md over [a, b) (clamped to the computed zone). 0 if too short.
float DeclickChannel::sideSigma(int a, int b) {
    a = std::max(a, eS_);
    b = std::min(b, eE_);
    const int L = b - a;
    if (L < 32) return 0.f;
    for (int i = 0; i < L; ++i) absbuf_[i] = std::fabs(md_[a + i]);
    std::nth_element(absbuf_.begin(), absbuf_.begin() + L / 2, absbuf_.begin() + L);
    return 1.4826f * absbuf_[L / 2];
}

bool DeclickChannel::isOnset(int s, int e, float ratio) {
    if (!energyReady_) {
        psum_[0] = 0.0;
        psum_[1] = 0.0;
        for (int i = 1; i < B_; ++i) {
            const double d = static_cast<double>(onsetSrc_[i]) - onsetSrc_[i - 1];
            psum_[i + 1] = psum_[i] + d * d;
        }
        energyReady_ = true;
    }
    // Short gap (onsetGap_): a drum hit starts right after the event;
    // a 1 ms gap missed it.
    int be = s - onsetGap_, bs = be - W_;
    int as = e + onsetGap_, ae = as + W_;
    bs = std::max(bs, 1);
    ae = std::min(ae, B_);
    if (be - bs < 8 || ae - as < 8) return false;
    const double before = (psum_[be] - psum_[bs]) / (be - bs);
    const double after  = (psum_[ae] - psum_[as]) / (ae - as);
    return after > ratio * before && after > 1e-12;
}

void DeclickChannel::computePeriodicity() {
    periodReady_ = true;
    periodic_ = false;
    period_ = 0;
    const int M = (eE_ - eS_) / decim_;
    if (M < 16) return;
    double mean = 0.0;
    for (int m = 0; m < M; ++m) {
        float s = 0.f;
        const float* e = &md_[eS_ + m * decim_];
        for (int j = 0; j < decim_; ++j) s += std::fabs(e[j]);
        env_[m] = s;
        mean += s;
    }
    mean /= M;
    // Clips the large impulses (the clicks) so that they do not hide the
    // periodicity of the music.
    const float clip = static_cast<float>(4.0 * mean);
    mean = 0.0;
    for (int m = 0; m < M; ++m) { env_[m] = std::min(env_[m], clip); mean += env_[m]; }
    mean /= M;
    for (int m = 0; m < M; ++m) env_[m] -= static_cast<float>(mean);

    const int mMin = std::max(2, tMin_ / decim_);
    const int mMax = std::min(tMax_ / decim_, M / 2);
    if (mMax <= mMin + 2) return;
    float* rho = absbuf_.data();  // reuse (large enough: mMax < N)
    float rhoMax = 0.f;
    for (int lag = mMin; lag <= mMax; ++lag) {
        const int L = M - lag;
        const float* a = env_.data();
        const float* b = env_.data() + lag;
        const float xy = dot(a, b, L), xx = dot(a, a, L), yy = dot(b, b, L);
        const float den = std::sqrt(xx * yy);
        const float v = (den > 1e-20f) ? xy / den : 0.f;
        rho[lag] = v;
        rhoMax = std::max(rhoMax, v);
    }
    if (!(rhoMax >= pitchRhoMin)) return;
    // First local maximum close to the global maximum (avoids octave errors).
    int best = mMin;
    for (int lag = mMin + 1; lag < mMax; ++lag) {
        if (rho[lag] >= 0.9f * rhoMax && rho[lag] >= rho[lag - 1] && rho[lag] >= rho[lag + 1]) {
            best = lag;
            break;
        }
    }
    periodic_ = true;
    period_ = best * decim_;
}

// Protection of periodic sounds (synth, brass, voice…), LOCAL test: the exact
// period around the event is found by waveform correlation, then we check
// that the impulse has "twins" one period before AND one period after. A
// vinyl click is unique; a musical impulse repeats identically.
bool DeclickChannel::isRepeating(int n0, int cs, int ce) {
    if (n0 < 0) return false;
    // Comparison on the DERIVATIVE of the ORIGINAL signal (raw_): the derivative
    // brings out the clicks (rich in treble) relative to the music, and the
    // original signal prevents a previous repair from erasing the twin.
    if (!d1Ready_) {
        const int i0 = std::max(2, eS_ - tMax_);
        for (int i = i0; i < B_; ++i) d1_[i] = raw_[i] - 2.f * raw_[i - 1] + raw_[i - 2];
        d1Sum_[i0] = 0.0;
        for (int i = i0; i < B_; ++i) d1Sum_[i + 1] = d1Sum_[i] + double(d1_[i]) * d1_[i];
        d1Ready_ = true;
    }
    const int W = repW_;
    // Window of at least ~1 ms: on a window that is too short, a similarity
    // can happen by chance (background noise).
    const int a0 = std::min(cs - W, n0 - repMin_), a1 = std::max(ce + W, n0 + repMin_);
    const int Lw = a1 - a0;
    const float* A = &d1_[a0];
    const float e0 = dot(A, A, Lw);
    if (!(e0 > 1e-16f)) return false;
    // Similarity for each possible period, before and after. A real musical
    // repetition is found at the SAME period on both sides; a chance
    // similarity is not.
    const int T0 = tMin_;  // (the shifted window may overlap the event: a click does not resemble itself shifted)
    if (T0 > tMax_) return false;
    for (int si = 0; si < 2; ++si) {
        const int side = si ? 1 : -1;
        float* R = si ? repR_.data() : repL_.data();
        for (int T = T0; T <= tMax_; ++T) {
            const int b0 = a0 + side * T;
            if (b0 < std::max(2, eS_ - tMax_) || b0 + Lw >= B_) { R[T] = -1.f; continue; }
            const float* Bp = &d1_[b0];
            const float xy = dot(A, Bp, Lw);
            R[T] = (xy > 0.f) ? xy * xy / (e0 * static_cast<float>(d1Sum_[b0 + Lw] - d1Sum_[b0]) + 1e-30f) : 0.f;
        }
    }
    const float thr = repRhoCur_ * repRhoCur_;
    float bestL = 0.f, bestR = 0.f;
    for (int T = T0; T <= tMax_; ++T) {
        bestL = std::max(bestL, repL_[T]);
        bestR = std::max(bestR, repR_[T]);
        if (repL_[T] < thr) continue;
        for (int u = std::max(T0, T - 1); u <= std::min(tMax_, T + 1); ++u)
            if (repR_[u] >= thr) return true;
    }
    // Start or end of a note: the twin only exists on one side. It is accepted
    // if the similarity is very strong (chance cannot produce it over a window
    // of at least 1 ms).
    // (not for the decrackler: a tiny crackle on a held note could pass for a
    // "twin"; the two-sided rule is kept)
    if (crackle_) return false;
    const float one = repOne * repOne;
    return bestL >= one || bestR >= one;
}

bool DeclickChannel::isPitchPulse(int n0, int cs, int ce) {
    // A "musical" impulse (brass, voice…) has similar neighbors one period
    // before AND one period after. A click is isolated.
    if (n0 < 0) return false;
    const int tol = decim_ + 1;
    if (period_ <= (ce - cs) + tol) return false;  // period shorter than the event: no verdict
    // We look at the neighbors at ±1 and ±2 periods: a real musical impulse
    // repeats; at least two of them must be available.
    const float v = std::fabs(md_[n0]);
    float P = -1.f;
    int nSeen = 0;
    for (int mult = -2; mult <= 2; ++mult) {
        if (mult == 0) continue;
        const int c = n0 + mult * period_;
        if (c - tol < eS_ || c + tol >= eE_) continue;  // outside the window
        float m = 0.f;
        for (int n = c - tol; n <= c + tol; ++n)
            if (n < cs || n >= ce) m = std::max(m, std::fabs(md_[n]));
        P = (P < 0.f) ? m : std::min(P, m);
        ++nSeen;
    }
    return nSeen >= 2 && P > 0.f && v < pitchVeto * P;
}

// Band pre-detector (1–4 kHz and 4–12 kHz). A large vinyl click produces a
// very brief burst of energy in these bands, well above the local floor.
// These zones are NOT repaired directly: they are only excluded from the
// estimation of the music model (2nd pass), because a large click
// "contaminates" the AR model, which ends up predicting it (known limit of
// AR methods, Godsill & Rayner). The final decision remains that of the main
// detector, with all its protections.
// Does the burst clearly exceed the level of the surrounding music (peak
// ≥ ampK × local RMS over ± 8 ms)? A large click does; a drum hit is part of
// the music and stays at its level.
bool DeclickChannel::standsOut(int s, int e) {
    float pk = 0.f;
    for (int i = s; i < e; ++i) pk = std::max(pk, std::fabs(raw_[i]));
    const int a0 = std::max(0, s - W_), a1 = std::min(B_, e + W_);
    double sum = 0; int n = 0;
    for (int i = a0; i < a1; ++i) if (i < s || i >= e) { sum += double(raw_[i]) * raw_[i]; ++n; }
    const float rms = n ? float(std::sqrt(sum / n)) : 0.f;
    return pk > ampK * rms;
}

void DeclickChannel::bandCandidates(float k) {
    bandGaps_.clear();
    if (!(bandK > 0.f)) return;
    const int a0 = std::max(2, eS_ - 64), a1 = eE_;
    for (int bnd = 0; bnd < 2; ++bnd) {
        Biquad2 f = bandF_[bnd];
        f.z1 = f.z2 = 0.f;
        float* h = bandAbs_.data();
        for (int i = a0; i < a1; ++i) h[i] = std::fabs(f.tick(raw_[i]));
        // Local floor: (subsampled) median of |h| over ± 4 ms, per block.
        const int nBlk = (dE_ - dS_ + blk_ - 1) / blk_;
        for (int b = 0; b < nBlk; ++b) {
            const int c = dS_ + b * blk_ + blk_ / 2;
            const int w0 = std::max(eS_, c - locHalf_), w1 = std::min(eE_, c + locHalf_);
            int m = 0;
            for (int i = w0; i < w1; i += 4) absbuf_[m++] = h[i];
            std::nth_element(absbuf_.begin(), absbuf_.begin() + m / 2, absbuf_.begin() + m);
            bandBg_[b] = std::max(1.4826f * absbuf_[m / 2], kSigmaMin);
        }
        const float kb = bandK * k;
        int cs = -1, lf = -1;
        for (int n = dS_; n <= dE_; ++n) {
            const bool on = n < dE_ && h[n] > kb * bandBg_[(n - dS_) / blk_];
            if (on) {
                if (cs >= 0 && n - lf > gMerge_) {
                    if (lf + 1 - cs <= lmaxCur_ && bandGaps_.size() < bandGaps_.capacity() && !isOnset(cs, lf + 1, onsetRatio) && standsOut(cs, lf + 1))
                        bandGaps_.push_back({std::max(dS_, cs - 8), std::min(dE_, lf + 9)});
                    cs = -1;
                }
                if (cs < 0) cs = n;
                lf = n;
            } else if (cs >= 0 && (n == dE_ || n - lf > gMerge_)) {
                if (lf + 1 - cs <= lmaxCur_ && bandGaps_.size() < bandGaps_.capacity() && !isOnset(cs, lf + 1, onsetRatio) && standsOut(cs, lf + 1))
                    bandGaps_.push_back({std::max(dS_, cs - 8), std::min(dE_, lf + 9)});
                cs = -1;
            }
        }
    }
}

void DeclickChannel::detect(float k, const DeclickParams& prm) {
    gaps_.clear();
    sig_ = robustSigma(md_.data());
    sigF_ = robustSigma(ef_.data());
    sigB_ = robustSigma(eb_.data());
    const float kx = extentK * (second_ ? kAsked_ : k);   // (extent: the threshold asked for)
    const float thF = std::max(kx * sigF_, kThreshAbs);
    const float thB = std::max(kx * sigB_, kThreshAbs);
    // Dynamic threshold: local robust standard deviation (8 ms window), never
    // below frameFloor × that of the frame. In a dense or noisy passage
    // (cymbal, onset), the threshold rises locally; a click does not raise
    // the median.
    const int nBlk = (dE_ - dS_ + blk_ - 1) / blk_;
    for (int b = 0; b < nBlk; ++b) {
        const int c = dS_ + b * blk_ + blk_ / 2;
        const int a0 = std::max(eS_, c - locHalf_), a1 = std::min(eE_, c + locHalf_);
        const int L = a1 - a0;
        for (int i = 0; i < L; ++i) absbuf_[i] = std::fabs(md_[a0 + i]);
        std::nth_element(absbuf_.begin(), absbuf_.begin() + L / 2, absbuf_.begin() + L);
        const float sl = 1.4826f * absbuf_[L / 2];
        locSig_[b] = std::max(sl, frameFloor * sig_);
        if (!(locSig_[b] > kSigmaMin)) locSig_[b] = kSigmaMin;
    }
    const int allowed = lmaxCur_ + wPre_ + wPost_;
    DeclickStats local;

    // A group of flagged samples (small holes filled) = one click.
    rej_.clear();
    auto reject = [&](int a, int b) { if (rej_.size() < rej_.capacity()) rej_.push_back({a, b}); };
    // Music protection level: 0 = none (aggressive),
    // 1 = normal, 2 = maximum (audiophile).
    const int prot = std::clamp(prm.protect, 0, 1);   // (maximum: normal + the evidence test)
    const float og = onsetGuard;     // threshold × og on an onset
    const float so = strongOnset;    // "sharp onset"
    const float hs = hugeScore;      // obvious click even on an onset
    repRhoCur_ = (prot == 1) ? repRho : 0.85f;
    auto handleCluster = [&](int cs, int ce, float score, int n0) {
        bool hfGap = false;
        // The group [cs, ce) contains the click and a bit of "smear" on each
        // side. Start = first strong forward error (it only smears after the
        // click); end = last strong backward error (it only smears before).
        // Fall back on the peak if nothing is found.
        // Thresholds relative to the click itself: the neighboring music must
        // not widen the zone.
        float pkF = 0.f, pkB = 0.f;
        for (int n = cs; n < ce; ++n) { pkF = std::max(pkF, std::fabs(ef_[n])); pkB = std::max(pkB, std::fabs(eb_[n])); }
        const float tF = std::max(thF, extentRel_ * pkF), tB = std::max(thB, extentRel_ * pkB);
        int s = n0, e = n0 + 1;
        for (int n = std::max(cs, n0 - lmaxCur_); n <= n0; ++n) if (std::fabs(ef_[n]) > tF) { s = n; break; }
        for (int n = std::min(ce, n0 + lmaxCur_) - 1; n >= n0; --n) if (std::fabs(eb_[n]) > tB) { e = n + 1; break; }
        // Zones that start in the core (with a margin on the left) and were
        // not already handled at the previous hop.
        if (s < C0_ - slack_ || s >= C0_ + H_ || cs < doneUntil_) return;
        doneUntil_ = std::max(doneUntil_, ce);
        if (e - s > lmaxCur_ || ce >= dE_) { local.tooLong++; return; }
        // Isolation test: a click is an isolated event; before AND after it,
        // the music returns to its level. The start of a noisy sound (cymbal,
        // plucked attack) leaves a high residual instead.
        const float side = std::max(sideSigma(cs - g1_ - W_, cs - g1_), sideSigma(ce + g1_, ce + g1_ + W_));
        // (score in local units: also valid for the second detector)
        const float slN0 = locSig_[std::clamp((n0 - dS_) / blk_, 0, static_cast<int>(locSig_.size()) - 1)];
        // (at normal protection, a little more lenient for the declicker: measured,
        // more clicks found on the test benches, no more false detections on
        // clean music; the fine repair keeps the original wherever it can)
        if (side > 0.f && score * slN0 < ((!crackle_ && prot == 1) ? isoNormal : 1.f) * k * side) return;
        if (prot == 0) {
            // Aggressive mode: no more onset protection, except that a whole
            // drum attack is not smoothed; the (strict) repetition test is
            // kept: repairing a periodic synth sound removes no click, it only
            // damages the music.
            if (prm.pitchProtect && isRepeating(n0, cs, ce)) { local.protectedHits++; reject(cs, ce); return; }
            // Long event on a sharp onset: it may be the hit itself. It is not
            // smoothed; only its treble (> 3 kHz) is softened, where a click
            // sitting on the onset is audible.
            if (e - s > 2 * longGap_ && score < hugeScore * k && isOnset(s, e, strongOnset)) {
                if (crackle_) { local.protectedHits++; reject(cs, ce); return; }
                hfGap = true;
            }
        }
        if (prot > 0) {
            // Stereo: a click with no "twin" in the other channel is safer,
            // an event with a twin is more suspect (musical).
            const float tw = crackle_ ? -1.f : twinRatio(n0);
            float sf = (tw < 0.f) ? 1.f : (tw < stTwinLo) ? stLoK : (tw > stTwinHi) ? stHiK : 1.f;
            // Never below stFloorK: lower, the noise of the music passes for clicks.
            if (sf < 1.f) sf = std::max(sf, std::min(1.f, stFloorK / k));
            const bool lone = stOnset && prot == 1 && tw >= 0.f && tw < stTwinLo && score >= k * sf;
            const bool onset = isOnset(s, e, onsetRatio);
            // An instrument panned to one side has no twin either: on an
            // onset, the threshold is never lowered.
            if (onset && sf < 1.f) sf = 1.f;
            float req = k * sf;
            if (onset) {
                // On an onset: raised threshold. On a sharp onset, a long event
                // is part of the attack (pluck, drum hit).
                req *= og;
                if (e - s > longGap_ && score < hs * k && isOnset(s, e, so)) {
                    // … except, at normal protection, a single-channel click:
                    // the onset is in both. Only its treble is softened.
                    if (!lone) { local.protectedHits++; reject(cs, ce); return; }
                    hfGap = true; local.stereoOnset++;
                }
            }
            if (!hfGap && score < req) {
                if (!(onset && lone)) { local.protectedHits++; reject(cs, ce); return; }
                hfGap = true; local.stereoOnset++;
            }
            if (isRepeating(n0, cs, ce)) { local.protectedHits++; reject(cs, ce); return; }
        }
        int gs = s - wPre_;
        const int ge = e + wPost_;
        if (!gaps_.empty()) {
            Gap& g = gaps_.back();
            if (gs - g.e < (strict_ ? 3 : mergeDist_)) {  // nearby gaps: merged if possible
                if (ge - g.s <= allowed) { g.e = std::max(g.e, ge); g.hf = g.hf && hfGap; g.z = std::max(g.z, score / k); g.tw = std::min(g.tw, crackle_ ? 0.f : twinCorr(n0)); return; }
                if (gs < g.e) gs = g.e;  // otherwise no overlap
            }
        }
        if (ge - gs <= 0) return;
        if (static_cast<int>(gaps_.size()) >= maxGaps_ * 2) { local.overBudget++; return; }
        gaps_.push_back({gs, ge, hfGap, score / k, crackle_ ? 0.f : twinCorr(n0)});
    };

    const float kScan = (twin_ && !crackle_ && prot == 1) ? std::max(k * std::min(1.f, stLoK), std::min(k, stFloorK)) : k;
    int cs = -1, lf = -1, n0 = -1;
    float best = 0.f;
    for (int n = dS_; n < dE_; ++n) {
        const float a = std::fabs(md_[n]);
        const float sl = locSig_[(n - dS_) / blk_];
        // Second detector: strong FORWARD error AND strong BACKWARD error
        // within a few samples. It catches clicks whose shape (impulse +
        // rebound, typical after RIAA correction) partly cancels the
        // matched filter.
        const float rel = sl / std::max(sig_, kSigmaMin);
        float vc = 0.f;
        if (comboK > 0.f) {
            const float zf = std::fabs(ef_[n]) / std::max(sigF_ * rel, kSigmaMin);
            if (zf > k * comboK) {
                float zb = 0.f;
                for (int j = std::max(eS_, n - 3); j <= std::min(eE_ - 1, n + 3); ++j) zb = std::max(zb, std::fabs(eb_[j]));
                zb /= std::max(sigB_ * rel, kSigmaMin);
                vc = std::min(zf, zb) / comboK;
            }
        }
        if (!(a > std::max(kScan * sl, kThreshAbs)) && !(vc > kScan && a > kThreshAbs)) continue;
        if (cs >= 0) {
            const int hole = n - lf - 1;
            if (!(hole <= gMerge_ || (!strict_ && hole <= gBridge_ && n + 1 - cs <= lmaxCur_ + 2 * p_))) {
                handleCluster(cs, lf + 1, best, n0);
                cs = -1;
            }
        }
        if (cs < 0) { cs = n; best = 0.f; n0 = n; }
        lf = n;
        const float v = std::max(a / sl, vc);
        if (v > best) { best = v; n0 = n; }
    }
    if (cs >= 0) handleCluster(cs, lf + 1, best, n0);

    pending_ = local;  // validated by hop() after the last pass
}

void DeclickChannel::zeroPhaseLP(int b, float* x, int n) {
    Biquad2 f = mbLP_[b];
    f.z1 = f.z2 = 0.f;
    for (int i = 0; i < n; ++i) x[i] = f.tick(x[i]);
    f.z1 = f.z2 = 0.f;
    for (int i = n - 1; i >= 0; --i) x[i] = f.tick(x[i]);
}

// Multiband repair (original work). The gap [gs, ge) has just been
// interpolated; keep_ holds the original. The correction c = interpolation −
// original and the signal are split into 4 complementary bands (< 1 kHz,
// 1–3, 3–7, > 7 kHz) by zero-phase filters. In each band, Wiener gain:
// g = max(0, 1 − β·E_music / E_gap), where E_gap is the energy of the
// original in the gap and E_music that of the music just before and just
// after. Where the click dominates (often the treble), the repair is
// complete; where the music dominates (often the bass), the original is
// kept: the music is no longer re-invented needlessly.
bool DeclickChannel::multibandGate(int gs, int ge, bool hfOnly, float beta, float bassK) {
    const int L = ge - gs;
    const int nb = std::clamp(L, 32, mbNb_);
    const int pad = mbM_ + 24 + nb;
    const int ws = gs - pad, we = ge + pad, n = we - ws;
    if (ws < 0 || we > B_ || n > mbWin_ || L > static_cast<int>(keep_.size())) {
        if (hfOnly) { std::memcpy(&rest_[gs], keep_.data(), sizeof(float) * std::min<int>(L, keep_.size())); return false; }
        return true;  // keeps the full-band repair
    }
    float* x0 = mbX_[kMbCross].data();
    float* c0 = mbC_[kMbCross].data();
    for (int i = 0; i < n; ++i) { x0[i] = rest_[ws + i]; c0[i] = 0.f; }
    for (int i = 0; i < L; ++i) { x0[pad + i] = keep_[i]; c0[pad + i] = rest_[gs + i] - keep_[i]; }
    for (int b = 0; b < kMbCross; ++b) {
        std::memcpy(mbX_[b].data(), x0, sizeof(float) * n);
        std::memcpy(mbC_[b].data(), c0, sizeof(float) * n);
        zeroPhaseLP(b, mbX_[b].data(), n);
        zeroPhaseLP(b, mbC_[b].data(), n);
    }
    // Band k = LP_k − LP_{k−1} (LP_{−1} = 0, LP_3 = full signal).
    auto band = [&](const std::vector<float>* A, int k, int i) {
        const float hi = (k == kMbCross) ? A[kMbCross][i] : A[k][i];
        const float lo = (k == 0) ? 0.f : A[k - 1][i];
        return hi - lo;
    };
    float g[kMbCross + 1];
    bool all1 = true, all0 = true;
    for (int k = 0; k <= kMbCross; ++k) {
        double eg = 0.0, eb = 0.0;
        for (int i = pad; i < pad + L; ++i) { const double v = band(mbX_, k, i); eg += v * v; }
        for (int i = pad - 24 - nb; i < pad - 24; ++i) { const double v = band(mbX_, k, i); eb += v * v; }
        for (int i = pad + L + 24; i < pad + L + 24 + nb; ++i) { const double v = band(mbX_, k, i); eb += v * v; }
        eg /= L; eb /= 2.0 * nb;
        const double bk = (k == 0) ? beta * bassK : beta;
        g[k] = (eg > 0.0) ? static_cast<float>(std::max(0.0, 1.0 - bk * eb / eg)) : 0.f;
        if (hfOnly && k < 2) g[k] = 0.f;   // < 3 kHz: the original is kept
        all1 = all1 && g[k] >= 0.999f;
        all0 = all0 && g[k] <= 0.f;
    }
    if (all1) return true;
    if (all0) { std::memcpy(&rest_[gs], keep_.data(), sizeof(float) * L); return false; }
    // rest_ already holds the full correction: Σ (g_k − 1)·c_k is added
    // over ±mbM_ around the gap.
    const int a = pad - mbM_, z = pad + L + mbM_;
    for (int i = a; i < z; ++i) {
        float d = 0.f;
        for (int k = 0; k <= kMbCross; ++k) d += (g[k] - 1.f) * band(mbC_, k, i);
        rest_[ws + i] += d;
    }
    return true;
}

// Stereo: (normalized) energy of the prediction error of the OTHER channel
// around n0, at the best offset within ±1 ms (spaced microphones), relative
// to its own. Small (< 0.1): nothing similar in the other channel, it is a
// single-channel click; large: a common event, probably musical.
// Stereo: signed similarity of the jumps of the two channels around n0 (best
// offset within ±1 ms). Close to +1: the same sound in both channels (a drum
// of the mix, or its copy in the other channel). A vinyl click is in one
// channel only, or with a different shape in the other one.
float DeclickChannel::twinCorr(int n0) const {
    if (!twin_) return 0.f;
    const int hw = 2 * twinHw_;
    const int a = n0 - hw, b = n0 + hw + 1;
    if (a - twinLag_ < 1 || b + twinLag_ > B_) return 0.f;
    const float* X = raw_.data();
    const float* Y = twin_->raw_.data();
    double xx = 0.0;
    for (int i = a; i < b; ++i) { const double dx = double(X[i]) - X[i - 1]; xx += dx * dx; }
    if (!(xx > 0.0)) return 0.f;
    float best = 0.f;
    for (int l = -twinLag_; l <= twinLag_; ++l) {
        double xy = 0.0, yy = 0.0;
        for (int i = a; i < b; ++i) {
            const double dx = double(X[i]) - X[i - 1], dy = double(Y[i + l]) - Y[i + l - 1];
            xy += dx * dy; yy += dy * dy;
        }
        if (yy > 0.0) {
            const float r = static_cast<float>(xy / std::sqrt(xx * yy));
            if (std::fabs(r) > std::fabs(best)) best = r;
        }
    }
    return best;
}

float DeclickChannel::twinRatio(int n0) const {
    if (!twin_) return -1.f;
    const int a = n0 - twinHw_, b = n0 + twinHw_ + 1;
    if (a < eS_ || b > eE_) return -1.f;
    const double own = e2p_[b] - e2p_[a];
    if (!(own > 0.0)) return -1.f;
    const int lo = std::max(-twinLag_, eS_ - a), hi = std::min(twinLag_, eE_ - b);
    double best = 0.0;
    for (int l = lo; l <= hi; ++l) best = std::max(best, twin_->e2p_[b + l] - twin_->e2p_[a + l]);
    return static_cast<float>(best / own);
}

// Joint interpolation of a long gap (original work): in addition to the AR
// model (LSAR), a cross predictor (filter of 2K+1 coefficients estimated on
// the neighboring music) gives an estimate taken from the other channel. The
// two are combined optimally (least squares weighted by their respective
// errors): T u + λ u = b + λ·prior, λ = σ²(AR error) / σ²(cross error).
bool DeclickChannel::jointInterp(int gs, int L, const double* cc, int order, const DeclickChannel* o) {
    const int K = xK_, n = 2 * K + 1, ge = gs + L;
    if (L > static_cast<int>(xPrior_.size())) return false;
    const float* X = rest_.data();
    const float* R = o->restPre_.data();   // the other channel before its own repairs of this hop
    // Autocorrelation (Toeplitz) method on the neighboring music, with gaps and
    // clicks of either channel set to zero: ≈ 4 times less computation than
    // the full covariance, for an equivalent estimate.
    auto near = [](const std::vector<Gap>& G, int t) {
        for (const Gap& g : G) if (g.ok && t >= g.s - 2 && t < g.e + 2) return true;
        return false;
    };
    const int t0 = std::max(K + 1, gs - xTrain_), t1 = std::min(B_ - K - 1, ge + xTrain_);
    const int W = t1 - t0;
    if (W <= 0 || W > static_cast<int>(xWx_.size())) return false;
    int N = 0;
    for (int i = 0; i < W; ++i) {
        const int t = t0 + i;
        const bool ok = !(t >= gs - 4 && t < ge + 4) && !near(gaps_, t) && !near(o->gaps_, t);
        xWx_[i] = ok ? X[t] : 0.f;
        xWr_[i] = ok ? R[t] : 0.f;
        N += ok;
    }
    if (N < 8 * n) return false;
    double rr[2 * 16 + 1], rx[2 * 16 + 1];
    for (int m = 0; m < n; ++m) {
        double v = 0.0;
        for (int i = 0; i + m < W; ++i) v += double(xWr_[i]) * xWr_[i + m];
        rr[m] = v;
    }
    for (int j = 0; j < n; ++j) {   // rx[j] = Σ x[t] r[t + j − K]
        const int lag = j - K;
        double v = 0.0;
        for (int i = std::max(0, -lag); i < W && i + lag < W; ++i) v += double(xWx_[i]) * xWr_[i + lag];
        rx[j] = v;
    }
    for (int i = 0; i < n; ++i) {
        xb_[i] = rx[i];
        for (int j = 0; j < n; ++j) xA_[i * n + j] = rr[std::abs(i - j)];
    }
    // Cholesky (n ≤ 33) with a small diagonal loading.
    double tr = 0.0;
    for (int i = 0; i < n; ++i) tr += xA_[i * n + i];
    const double load = 1e-6 * tr / n + 1e-30;
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j <= i; ++j) {
            double v = xA_[j * n + i] + (i == j ? load : 0.0);   // upper triangle → A[i][j]
            for (int k = 0; k < j; ++k) v -= xA_[i * n + k] * xA_[j * n + k];
            if (i == j) { if (!(v > 0.0)) return false; xA_[i * n + i] = std::sqrt(v); }
            else xA_[i * n + j] = v / xA_[j * n + j];
        }
    }
    // xA_ now holds L (lower triangle); solve L Lᵀ h = b.
    for (int i = 0; i < n; ++i) { double v = xb_[i]; for (int k = 0; k < i; ++k) v -= xA_[i * n + k] * xb_[k]; xb_[i] = v / xA_[i * n + i]; }
    for (int i = n - 1; i >= 0; --i) { double v = xb_[i]; for (int k = i + 1; k < n; ++k) v -= xA_[k * n + i] * xb_[k]; xb_[i] = v / xA_[i * n + i]; }
    // Residual error of the cross predictor, recomputed on the training zone.
    double ex = 0.0;
    int nx = 0;
    for (int t = std::max(K + 1, gs - 256); t < std::min(B_ - K - 1, ge + 256); ++t) {
        if ((t >= gs - 4 && t < ge + 4) || near(gaps_, t) || near(o->gaps_, t)) continue;
        double p = 0.0;
        for (int i = 0; i < n; ++i) p += xb_[i] * R[t - K + i];
        ex += (X[t] - p) * (X[t] - p);
        ++nx;
    }
    if (nx < 32) return false;
    const double sx = ex / nx;
    // Error of the AR model used (robust: median).
    double se = 0.0;
    if (order == pM_) se = modelSigma(gs, ge);
    else {
        int na = 0;
        const auto err = [&](int t) { double e = 0.0; for (int k = 0; k <= order; ++k) e += cc[k] * X[t - k]; return static_cast<float>(std::fabs(e)); };
        for (int t = std::max(order, gs - 256); t < gs; ++t) if (na < static_cast<int>(absbuf_.size())) absbuf_[na++] = err(t);
        for (int t = ge + order; t < std::min(B_, ge + 256); ++t) if (na < static_cast<int>(absbuf_.size())) absbuf_[na++] = err(t);
        if (na < 32) return false;
        std::nth_element(absbuf_.begin(), absbuf_.begin() + na / 2, absbuf_.begin() + na);
        se = 1.4826 * absbuf_[na / 2];
    }
    const double lambda = (sx > 0.0) ? se * se / sx : 0.0;
    if (!(lambda > 0.0) || !std::isfinite(lambda)) return false;
    for (int i = 0; i < L; ++i) {
        double p = 0.0;
        for (int j = 0; j < n; ++j) p += xb_[j] * R[gs + i - K + j];
        xPrior_[i] = static_cast<float>(p);
    }
    jointLam_ = lambda;
    return lsar_.solve(rest_.data(), gs, L, cc, order, xPrior_.data(), lambda);
}

// Reweighted repair (original work, in the spirit of the "noisy observation"
// models of Godsill & Rayner): the click is additive, x = music + click. After
// the plain interpolation u, the click is estimated by |x − u| (smoothed over
// ±2 samples). Each sample of the gap then gets a weight λ_i = β σe² / c_i²:
// where the click is strong, λ ≈ 0 (plain interpolation); where it is weak
// (the start and the decaying tail of a vinyl click), the original, which still
// carries the music, is kept almost as is. Repeated emIters times.
bool DeclickChannel::reweightedRepair(int gs, int L, int cs, int ce, const double* cc, int order, double lamX, const float* vr) {
    if (L > static_cast<int>(emLam_.size()) || gs - order < 0 || gs + L + order > B_) return false;
    // Prediction error of the model around the gap (robust: median).
    double se = 0.0;
    if (order == pM_) se = modelSigma(gs, gs + L);
    else {
        int na = 0;
        const int nMax = static_cast<int>(absbuf_.size());
        const auto err = [&](int t) { double e = 0.0; for (int k = 0; k <= order; ++k) e += cc[k] * rest_[t - k]; return static_cast<float>(std::fabs(e)); };
        for (int t = std::max(order, gs - 256); t < gs && na < nMax; ++t) absbuf_[na++] = err(t);
        for (int t = gs + L + order; t < std::min(B_, gs + L + order + 256) && na < nMax; ++t) absbuf_[na++] = err(t);
        if (na < 32) return false;
        std::nth_element(absbuf_.begin(), absbuf_.begin() + na / 2, absbuf_.begin() + na);
        se = std::max(1.4826 * absbuf_[na / 2], 1e-9);
    }
    const double se2 = se * se;
    const float* x = &raw_[gs];
    if (!lsar_.prepareGap(rest_.data(), gs, L, cc, order)) return false;
    if (vr) {
        // Close look: the expected power of the defect at each sample (vr) gives the
        // first weights; then what was really removed corrects it.
        constexpr double nu = 0.5, beta = 3.0;   // confidence in the network; fidelity to the recording
        for (int it = 0; it < kLookIters; ++it) {
            if (it > 0) for (int i = 0; i < L; ++i) emAbs_[i] = std::fabs(x[i] - rest_[gs + i]);
            for (int i = 0; i < L; ++i) {
                double v = vr[i];
                if (it > 0) {
                    const float m = std::max({emAbs_[i], i > 0 ? emAbs_[i - 1] : 0.f, i + 1 < L ? emAbs_[i + 1] : 0.f});
                    v = (nu * v + double(m) * m) / (1.0 + nu);
                }
                const double w = beta * se2 / std::max(v, 1e-3 * se2);
                emLam_[i] = w + lamX;
                emPrior_[i] = static_cast<float>((w * x[i] + lamX * xPrior_[i]) / (w + lamX));
            }
            if (!lsar_.solveGap(rest_.data(), gs, emPrior_.data(), emLam_.data())) return it > 0;
        }
        return true;
    }
    for (int it = 0; it < emIters; ++it) {
        for (int i = 0; i < L; ++i) emAbs_[i] = std::fabs(x[i] - rest_[gs + i]);
        // Widening zones: the click there can only be the decaying continuation of
        // the click found (amplitude at the edge × exp(−distance / τ)); |x − u| alone
        // would also count the interpolation error of dense music as "click".
        float aL = 0.f, aR = 0.f;
        for (int i = cs; i < std::min(ce, cs + 4); ++i) aL = std::max(aL, emAbs_[i]);
        for (int i = std::max(cs, ce - 4); i < ce; ++i) aR = std::max(aR, emAbs_[i]);
        for (int i = 0; i < L; ++i) {
            float m = 0.f;
            for (int j = std::max(0, i - 2); j <= std::min(L - 1, i + 2); ++j) m = std::max(m, emAbs_[j]);
            if (emTau_ > 0.f && i < cs) m = std::min(m, aL * std::exp(-(cs - i) / emTau_));
            if (emTau_ > 0.f && i >= ce) m = std::min(m, aR * std::exp(-(i - ce + 1) / emTau_));
            const double c2 = std::max(double(m) * m, se2);
            const double w = emBeta * se2 / c2;
            // With the estimate from the other channel (weight lamX): both pulls
            // add up, towards their weighted mean.
            emLam_[i] = w + lamX;
            emPrior_[i] = (w + lamX > 0.0) ? static_cast<float>((w * x[i] + lamX * xPrior_[i]) / (w + lamX)) : x[i];
        }
        if (!lsar_.solveGap(rest_.data(), gs, emPrior_.data(), emLam_.data())) return it > 0;
    }
    return true;
}

void DeclickChannel::hop(const DeclickParams& prm) {
    hopAnalyze(prm);
    hopDetect(prm, nullptr);
    hopRepair(prm, nullptr);
    hopOutput();
}

void DeclickChannel::hopAnalyze(const DeclickParams& prm) {
    float k = (prm.kOverride > 0.f && prm.intensity > 0.f) ? prm.kOverride : declickThreshold(prm.intensity);
    strict_ = prm.protect >= 2;
    protCur_ = prm.pitchProtect ? std::clamp(prm.protect, 0, 1) : 0;
    if (strict_) std::memcpy(&past_[size_t(pastLen_)], raw_.data(), sizeof(float) * B_);
    // Thresholds balanced against the fine repair (bench/): slightly raised.
    k *= crackle_ ? 1.3f : 1.05f;
    kAsked_ = k;
    second_ = protCur_ == 1 && k > 0.f;
    // Close look: the lower the sensitivity, the surer it must be.
    if (k > 0.f) lookMin_ = std::max(kLookEdge, crackle_ ? 1.0f + 2.f * std::log(k / 11.4f) : 1.5f + 2.f * std::log(k / 10.3f));
    if (second_) {
        // Searched lower, then judged event by event (plausible()): more clicks
        // found AND fewer false detections (bench/). Same meaning of the scale:
        // a lower sensitivity must be surer.
        quickMin_ = crackle_ ? 0.5f + 3.f * std::log(k / 11.4f) : -1.2f + 3.f * std::log(k / 10.3f);
        // (maximum protection: only the surest ones are worth the evidence test)
        if (strict_) quickMin_ = std::max(quickMin_, 0.f) + 1.5f;
        float low = strict_ ? 0.8f : 0.65f;
#ifdef VC_DEV
        if (std::getenv("VC_QCK")) low = 0.5f;
        if (std::getenv("VC_EVD")) { low = 0.65f; quickMin_ = -4.f; }   // (training data)
#endif
        k = std::max(std::min(k, 5.f), k * low);
    }
    kCur_ = k;
    lmaxCur_ = std::clamp(roundi(prm.maxClickMs * 1e-3 * fs_), 1, lmaxMax_);
    mbOn_ = prm.multiband;
    warp_ = prm.warp;

    if (k > 0.f) {
        energyReady_ = false;
        periodReady_ = false;
        d1Ready_ = false;
        onsetSrc_ = rest_.data();
        estimateAR(rest_.data());
        computeErrors(rest_.data());
        // Stereo snapshot: normalized prediction error (1st pass), cumulated,
        // so that the other channel can look for "twins".
        sigA_ = robustSigma(ef_.data());
        e2p_[0] = 0.0;
        for (int i = 0; i < B_; ++i) {
            const double z = (i >= eS_ && i < eE_) ? ef_[i] / sigA_ : 0.0;
            e2p_[i + 1] = e2p_[i] + z * z;
        }
    }
}

void DeclickChannel::hopDetect(const DeclickParams& prm, const DeclickChannel* other) {
    const float k = kCur_;
    twin_ = (other && stereo && prm.stereo && other->kCur_ > 0.f) ? other : nullptr;
    if (twin_) {
        // Mono record (or mono passage): both channels are identical, every
        // click has a perfect twin; the test makes no sense then.
        double xy = 0.0, xx = 0.0, yy = 0.0;
        for (int i = eS_ + 1; i < eE_; ++i) {
            const double a = double(raw_[i]) - raw_[i - 1], b = double(other->raw_[i]) - other->raw_[i - 1];
            xy += a * b; xx += a * a; yy += b * b;
        }
        if (xx * yy > 0.0 && xy / std::sqrt(xx * yy) > monoRho) twin_ = nullptr;
    }
    if (k > 0.f) {
        const int doneSaved = doneUntil_;
        detect(k, prm);
        if (!crackle_) bandCandidates(k);
        if (twoPass && (!gaps_.empty() || !bandGaps_.empty())) {
            doneUntil_ = doneSaved;
            {
                // 2nd pass: model re-estimated without the clicks (Godsill & Rayner),
                // nor the bursts found by the band pre-detector.
                std::memcpy(scratch_.data(), rest_.data(), sizeof(float) * B_);
                auto bridge = [&](const Gap& g) {
                    const float a = scratch_[g.s - 1], b = scratch_[g.e];
                    const int L = g.e - g.s + 1;
                    for (int i = g.s; i < g.e; ++i)
                        scratch_[i] = a + (b - a) * static_cast<float>(i - g.s + 1) / L;
                };
                for (const Gap& g : gaps_) bridge(g);
                for (const Gap& g : bandGaps_) bridge(g);
                gaps1_.assign(gaps_.begin(), gaps_.end());  // reserved capacity: no allocation
                estimateAR(scratch_.data());
                computeErrors(rest_.data());
                periodReady_ = false;
                // Onsets measured without the clicks already found: a nearby click
                // no longer makes another click look like an onset.
                if (onsetClean) { onsetSrc_ = scratch_.data(); energyReady_ = false; }
                detect(k, prm);
                onsetSrc_ = rest_.data();
                // Union: a click found in the 1st pass stays repaired, unless the
                // 2nd pass (better model) judged it musical.
                auto overlaps = [](const Gap& a, const Gap& b) { return a.s < b.e && b.s < a.e; };
                const size_t n2 = gaps_.size();
                for (const Gap& g : gaps1_) {
                    bool skip = false;
                    for (size_t i = 0; i < n2 && !skip; ++i) skip = overlaps(g, gaps_[i]);
                    for (const Gap& r : rej_) if (!skip) skip = overlaps(g, r);
                    if (!skip && gaps_.size() < gaps_.capacity()) gaps_.push_back(g);
                }
                if (gaps_.size() > n2) {
                    std::sort(gaps_.begin(), gaps_.end(), [](const Gap& a, const Gap& b) { return a.s < b.s; });
                    size_t w = 0;
                    for (size_t i = 1; i < gaps_.size(); ++i) {
                        if (gaps_[i].s <= gaps_[w].e) { gaps_[w].e = std::max(gaps_[w].e, gaps_[i].e); gaps_[w].hf = gaps_[w].hf && gaps_[i].hf; gaps_[w].z = std::max(gaps_[w].z, gaps_[i].z); gaps_[w].tw = std::min(gaps_[w].tw, gaps_[i].tw); }
                        else gaps_[++w] = gaps_[i];
                    }
                    gaps_.resize(w + 1);
                }
            }
        }
    }
    if (k > 0.f && !crackle_ && bigOn) bigClicks(kAsked_);
    if (k > 0.f && !second_ && mbOn_) for (Gap& g : gaps_) g.q = opinion(g);   // (read by the close look)
    if (k > 0.f && second_)
        for (size_t i = 0; i < gaps_.size(); ++i) {
            gaps_[i].q = opinion(gaps_[i]);
            // The lower the sensitivity, the surer it must be (and stronger than the old threshold allows).
            gaps_[i].ok = gaps_[i].z > 1e8f || gaps_[i].q > quickMin_;
        }
    // Snapshot read by the other channel during the repairs (identical result
    // whether the two channels are repaired one after the other or in parallel).
    std::memcpy(restPre_.data(), rest_.data(), sizeof(float) * B_);
}

// Obvious big clicks (original work). In a loud, dense passage the AR model
// predicts the music badly, and even a click 5 to 10 times higher than the
// music only reaches a modest score (measured on a real record: dozens of
// such clicks left at sensitivity 3). The ear finds them by their size: a jump
// of the signal far above the jumps of the music around (± 8 ms), a peak far
// above its level, and the music back to the same level just after (no
// sustained sound: not an attack). Such a click is repaired even if the main
// detector or its protections missed it.
void DeclickChannel::bigClicks(float k) {
    const int W = bigW_, g = bigG_;
    const int a0 = 1, a1 = B_;   // the whole input buffer (raw_) is valid
    if (a1 - a0 < 4 * W) return;
    // cumulated squares of the signal and of its jumps (and number of samples counted)
    bigCx_[a0] = 0.0; bigCd_[a0] = 0.0; bigCn_[a0] = 0.0;
    for (int i = a0; i < a1; ++i) {
        const double v = raw_[i], d = double(raw_[i]) - raw_[i - 1];
        bigCx_[i + 1] = bigCx_[i] + v * v;
        bigCd_[i + 1] = bigCd_[i] + d * d;
        bigCn_[i + 1] = bigCn_[i] + 1.0;
    }
    const float kd = std::max(bigKdMin, bigKdRel * k);
    const size_t n0 = gaps_.size();
    const int M = std::max(W, bigIso_);
    const int lo = std::max(C0_ - slack_, a0 + M + g + 2), hi = std::min(C0_ + H_, a1 - M - g - 2);
    // Mean over [a, b) of the squares (only the samples not left out).
    auto meanX = [&](int a, int b) { const double n = bigCn_[b] - bigCn_[a]; return n > 0 ? (bigCx_[b] - bigCx_[a]) / n : 0.0; };
    auto meanD = [&](int a, int b) { const double n = bigCn_[b] - bigCn_[a]; return n > 0 ? (bigCd_[b] - bigCd_[a]) / n : 0.0; };
    auto look = [&](int n, size_t nOld) {
        const float d = std::fabs(raw_[n] - raw_[n - 1]);
        // local maximum of the jumps (± g)
        if (d <= std::fabs(raw_[n - 1] - raw_[n - 2]) || d < std::fabs(raw_[n + 1] - raw_[n])) return -1;
        const double ed = 0.5 * (meanD(n - W, n - g) + meanD(n + g, n + W));
        if (!(d > kd * std::sqrt(ed))) return -1;
        for (int j = n - g; j <= n + g; ++j) if (j != n && std::fabs(raw_[j] - raw_[j - 1]) > d) return -1;
        const double ex = 0.5 * (meanX(n - W, n - g) + meanX(n + g, n + W));
        float px = 0.f;
        for (int j = n - g / 2; j <= n + g / 2; ++j) px = std::max(px, std::fabs(raw_[j]));
        if (!(px > bigKx * std::sqrt(ex))) return -1;
        const int L2 = bigIso_;   // (lo / hi keep these windows inside the buffer)
        if (meanD(n + g, n + g + L2) > 2.0 * meanD(n - g - L2, n - g)) return -1;   // sustained sound after
        if (twin_ && twinCorr(n) > bigTwinMax) return -1;   // the same sound in the other channel: music
        // Extent: where the jumps stay above a quarter of the largest one.
        int s = n - 1, e = n + 1;
        for (int j = n - 1; j > n - lmaxCur_ / 2; --j) if (std::fabs(raw_[j] - raw_[j - 1]) > 0.25f * d) s = j - 1;
        for (int j = n + 1; j < n + lmaxCur_ / 2; ++j) if (std::fabs(raw_[j] - raw_[j - 1]) > 0.25f * d) e = j + 1;
        const int gs = std::max(dS_, s - wPre_), ge = std::min(dE_, e + wPost_);
        if (gs >= ge || gs < doneUntil_ - lmaxCur_) return -1;
        // Next to a gap already there: that gap is widened to take this click too
        // (if it stays short enough); inside it: nothing to do.
        for (size_t i = 0; i < gaps_.size(); ++i) {
            Gap& o = gaps_[i];
            if (gs >= o.s && ge <= o.e) return -1;
            const int dist = i < nOld ? mergeDist_ : 0;
            if (gs < o.e + dist && o.s < ge + dist) {
                const int ns = std::min(o.s, gs), ne = std::max(o.e, ge);
                if (ne - ns > lmaxCur_ + wPre_ + wPost_) return -1;
                o.s = ns; o.e = ne; o.hf = false;
                return ge;
            }
        }
        if (gaps_.size() >= gaps_.capacity()) return -1;
        gaps_.push_back({gs, ge, false});
        return ge;
    };
    for (int n = lo; n < hi; ++n) { const int ge = look(n, n0); if (ge > n) n = ge; }
    // Second look, around every click found (pairs of clicks, a few ms apart):
    // the clicks already found are left out of the statistics, so that one
    // click does not hide its neighbour.
    if (!gaps_.empty()) {
        const size_t n1 = gaps_.size();
        std::sort(gaps_.begin(), gaps_.end(), [](const Gap& a, const Gap& b) { return a.s < b.s; });
        size_t gi = 0;
        for (int i = a0; i < a1; ++i) {
            while (gi < n1 && gaps_[gi].e <= i) ++gi;
            const bool out = gi < n1 && i >= gaps_[gi].s;
            const double v = out ? 0.0 : double(raw_[i]), d = out ? 0.0 : double(raw_[i]) - raw_[i - 1];
            bigCx_[i + 1] = bigCx_[i] + v * v;
            bigCd_[i + 1] = bigCd_[i] + d * d;
            bigCn_[i + 1] = bigCn_[i] + (out ? 0.0 : 1.0);
        }
        const int near = bigNear_;
        for (size_t j = 0; j < n1; ++j) {
            const int b0 = std::max(lo, gaps_[j].s - near), b1 = std::min(hi, gaps_[j].e + near);
            for (int n = b0; n < b1; ++n) {
                if (n >= gaps_[j].s && n < gaps_[j].e) { n = gaps_[j].e - 1; continue; }
                const int ge = look(n, n1);
                if (ge > n) n = ge;
            }
        }
    }
    if (gaps_.size() > n0) std::sort(gaps_.begin(), gaps_.end(), [](const Gap& a, const Gap& b) { return a.s < b.s; });
}

// Maximum protection: inside a repair [gs, gs + L), keeps only the samples where
// the correction clearly exceeds what the interpolation itself does not know
// (its standard deviation, from the inverse of the normal equations); the others
// get the recording back, exactly, and the click is solved again with them as
// known samples.
void DeclickChannel::onlyTheDefect(int gs, int L, const double* cc, int order, const DeclickChannel* other) {
    if (L > static_cast<int>(emLam_.size()) || gs - order < 0 || gs + L + order > B_) return;
    const float* x = &raw_[gs];
    const int bi = std::clamp((gs + L / 2 - dS_) / blk_, 0, static_cast<int>(locSig_.size()) - 1);
    double se = std::max(double(sigF_) * locSig_[bi] / std::max(double(sig_), 1e-12), 1e-9);
    // (sounds made of pulses, brass for instance: their strongest errors count too)
    int na = 0;
    for (int t = std::max(eS_, gs - locHalf_); t < std::min(eE_, gs + L + p_ + locHalf_) && na < static_cast<int>(absbuf_.size()); ++t)
        if (t < gs || t >= gs + L + p_) absbuf_[na++] = std::fabs(ef_[t]);
    if (na > 32) {
        const int at = na * 95 / 100;
        std::nth_element(absbuf_.begin(), absbuf_.begin() + at, absbuf_.begin() + na);
        se = std::max(se, 0.6 * absbuf_[at]);
    }
    float all = 0.f;
    if (!lsar_.solve(rest_.data(), gs, L, cc, order)) return;
    lsar_.inverseDiag(L, order, emLam_.data());
    for (int i = 0; i < L; ++i) { emAbs_[i] = std::fabs(x[i] - rest_[gs + i]); all = std::max(all, emAbs_[i]); }
    // … and only where the recording itself is strange (error of the model): next
    // to a click, a pulse of the music would be drawn into the repair.
    const int reach = roundi(1.2e-4 * fs_);
    auto strange = [&](int i) {
        for (int t = std::max(eS_, gs + i - reach); t <= std::min(eE_ - 1, gs + i + reach); ++t) if (std::fabs(md_[t]) > 3.f * locSig_[bi]) return true;
        return false;
    };
    for (int i = 0; i < L; ++i) emPrior_[i] = emAbs_[i] > 3.0 * se * std::sqrt(std::max(emLam_[i], 0.0)) && emAbs_[i] > 0.04f * all && strange(i);
    for (int i = 0; i < L; ++i) {
        const bool in = emPrior_[i] > 0.f || (i > 0 && emPrior_[i - 1] > 0.f && i + 1 < L && emPrior_[i + 1] > 0.f);
        emLam_[i] = in ? 0.0 : 1e9;
    }
    // Each piece left must be a certain defect by itself.
    const int hole = roundi(0.25e-3 * fs_);
    for (int i = 0; i < L; ++i) {
        if (emLam_[i] != 0.0) continue;
        int last = i;
        for (int j = i; j < L && j - last <= hole; ++j) if (emLam_[j] == 0.0) last = j;
        if (!certain(Gap{gs + i - wPre_, gs + last + 1 + wPost_}, other, i == 0 && last == L - 1 ? 0.f : kNearMargin)) for (int j = i; j <= last; ++j) emLam_[j] = 1e9;
        i = last;
    }
    lsar_.solveWeighted(rest_.data(), gs, L, cc, order, x, emLam_.data());
    // The defect is not infinite: the recording still tells something where it is weak.
    for (int i = 0; i < L; ++i) if (emLam_[i] == 0.0) { const double c = x[i] - rest_[gs + i]; emLam_[i] = se * se / std::max(c * c, se * se); }
    lsar_.solveWeighted(rest_.data(), gs, L, cc, order, x, emLam_.data());
    for (int i = 0; i < L; ++i) if (emLam_[i] >= 1e9) rest_[gs + i] = x[i];
}

// What surrounds the event: a click is stronger than its surroundings, leaves
// them unchanged, and is seldom the same in both channels.
void DeclickChannel::quickLook(const Gap& g, float* f) const {
    const auto lg = [](double v) { return static_cast<float>(std::log(std::max(v, 1e-12))); };
    const int g2 = g1_ / 2, w4 = 4 * g1_, w8 = 8 * g1_;
    const int s = g.s, e = g.e;
    const int b0 = std::max(eS_ + 1, s - g2 - w8), b1 = std::max(b0 + 1, s - g2), a0 = std::min(eE_ - 1, e + g2), a1 = std::max(a0 + 1, std::min(eE_, a0 + w8));
    float P = 0.f;
    for (int i = std::max(eS_, s); i < std::min(eE_, e); ++i) P = std::max(P, std::fabs(md_[i]));
    P = std::max(P, 1e-9f);
    double mB = 0, mA = 0, dB = 0, dA = 0, xB = 0, xA = 0;
    float top = 0.f;
    int many = 0;
    for (int i = b0; i < b1; ++i) { const float v = std::fabs(md_[i]); top = std::max(top, v); many += v > 0.3f * P; }
    for (int i = a0; i < a1; ++i) { const float v = std::fabs(md_[i]); top = std::max(top, v); many += v > 0.3f * P; }
    const int nb0 = std::max(b0, b1 - w4), na1 = std::min(a1, a0 + w4);
    for (int i = nb0; i < b1; ++i) { mB += double(md_[i]) * md_[i]; const double d = double(raw_[i]) - raw_[i - 1]; dB += d * d; xB += double(raw_[i]) * raw_[i]; }
    for (int i = a0; i < na1; ++i) { mA += double(md_[i]) * md_[i]; const double d = double(raw_[i]) - raw_[i - 1]; dA += d * d; xA += double(raw_[i]) * raw_[i]; }
    const double nB = std::max(1, b1 - nb0), nA = std::max(1, na1 - a0);
    mB /= nB; dB /= nB; xB /= nB; mA /= nA; dA /= nA; xA /= nA;
    const float y0 = raw_[s - 1], y1 = raw_[e];
    float bump = 1e-9f;
    for (int i = s; i < e; ++i) bump = std::max(bump, std::fabs(raw_[i] - (y0 + (y1 - y0) * float(i - s + 1) / float(e - s + 1))));
    const int nLoc = static_cast<int>(locSig_.size()) - 1;
    const float sl = locSig_[std::clamp(((s + e) / 2 - dS_) / blk_, 0, nLoc)];
    const float r0 = std::max(sigF_ > 0.f ? sig_ / sigF_ : 1.f, 1e-6f);   // md_ → units of the signal, roughly
    int pk = std::clamp(s, eS_, eE_ - 1);
    for (int i = std::max(eS_, s); i < std::min(eE_, e); ++i) if (std::fabs(md_[i]) > std::fabs(md_[pk])) pk = i;
    f[0] = lg(P / std::max(sl, 1e-9f));
    f[1] = 0.5f * lg(double(P) * P / std::max(std::max(mA, mB), 1e-18));
    f[2] = 0.5f * (lg(mA + 1e-18) - lg(mB + 1e-18));
    f[3] = 0.5f * (lg(dA) - lg(dB));
    f[4] = 0.5f * (lg(xA) - lg(xB));
    f[5] = lg(bump / std::sqrt(std::max({xA, xB, 1e-16})));
    f[6] = lg(double(e - s) / fs_ * 1000.0);
    f[7] = twinCorr(pk);
    const float tr = twinRatio(pk);
    f[8] = tr < 0.f ? 0.f : lg(tr + 1e-3f);
    f[9] = tr < 0.f ? 1.f : 0.f;
    f[10] = lg(P / std::max(top, 1e-9f));
    f[11] = std::log1p(float(many));
    f[12] = lg(std::fabs(y1 - y0) / bump + 0.01f);
    f[13] = 0.25f * lg(bump / 1e-4f);
    f[14] = 0.25f * lg(sl / r0 / 1e-4f);
}

float DeclickChannel::opinion(const Gap& g) const {
    float f[kQuick];
    quickLook(g, f);
#ifdef VC_DEV
    static FILE* dump = std::getenv("VC_QCK") ? std::fopen(std::getenv("VC_QCK"), "wb") : nullptr;
    if (dump) {
        const float h[4] = {float(devId_), float(devPos_ - B_ + g.s), float(devPos_ - B_ + g.e), g.z};
        std::fwrite(h, 4, 4, dump); std::fwrite(f, 4, kQuick, dump);
        return 99.f;
    }
#endif
    const float* w = crackle_ ? qkw::kCrackle : qkw::kClick;
    float out = w[qkw::kHidden * (kQuick + 1) + qkw::kHidden];
    for (int h = 0; h < qkw::kHidden; ++h) {
        const float* r = w + h * (kQuick + 1);
        float v = r[kQuick];
        for (int i = 0; i < kQuick; ++i) v += r[i] * std::clamp(f[i], -12.f, 12.f);
        out += w[qkw::kHidden * (kQuick + 1) + h] * std::tanh(v);
    }
    return out;
}

// (reads only what no phase in progress is writing: the recording of both channels)
bool DeclickChannel::certain(const Gap& g, const DeclickChannel* other, float margin) {
    const int a = pastLen_ + g.s, b = pastLen_ + g.e;
#ifdef VC_DEV
    static FILE* dump = std::getenv("VC_EVD") ? std::fopen(std::getenv("VC_EVD"), "wb") : nullptr;
    if (dump) {
        float f[Evidence::kFeat + 4];
        if (evid_.measure(past_.data(), other ? other->past_.data() : nullptr, pastLen_ + B_, a, b, f + 4)) {
            evid_.comesBack(past_.data(), other ? other->past_.data() : nullptr, pastLen_ + B_, b, f + 4);
            f[0] = float(devId_); f[1] = float(devPos_ - B_ + g.s); f[2] = float(devPos_ - B_ + g.e); f[3] = g.z;
            std::fwrite(f, 4, Evidence::kFeat + 4, dump);
        }
        return true;
    }
#endif
    return evid_.isDefect(past_.data(), other ? other->past_.data() : nullptr, pastLen_ + B_, a, b, margin);
}

// Model of high order for the whole hop (original work, 1.18.0): estimated on the
// signal where every suspect is first bridged by the ordinary model. The best
// single improvement of the repairs (measured on bench/).
void DeclickChannel::hopModel() {
    std::memcpy(bridged_.data(), rest_.data(), sizeof(float) * B_);
    int lo = B_, hi = 0;
    for (const Gap& g : gaps_) {
        const int a = std::max(p_, g.s - 1), b = std::min(B_ - p_, g.e + 1);
        if (b > a && b - a <= static_cast<int>(emLam_.size())) lsar_.solve(bridged_.data(), a, b - a, c_.data(), p_);
        lo = std::min(lo, g.s);
        hi = std::max(hi, g.e);
    }
    // The end of the buffer has not been searched for clicks yet: left out beyond 6 ms
    // (a loud click there would spoil the model).
    std::memcpy(xm_.data(), bridged_.data(), sizeof(float) * B_);
    const int end = std::min(B_, C0_ + H_ + roundi(6.25e-3 * fs_));
    const int t = static_cast<int>(taper_.size());
    for (int i = 0; i < t; ++i) { xm_[i] *= taper_[i]; xm_[end - 1 - i] *= taper_[i]; }
    autocorrelation(xm_.data(), end, pM_, rH_.data());
    levinson(rH_.data(), pM_, aH_.data(), tmpH_.data());
    cM_[0] = 1.0;
    for (int k = 0; k < pM_; ++k) cM_[k + 1] = -aH_[k];
    double g2 = 0.0;
    for (int k = 0; k <= pM_; ++k) { cMf_[k] = float(cM_[k]); cMr_[pM_ - k] = float(cM_[k]); g2 += cM_[k] * cM_[k]; }
    gM_ = static_cast<float>(std::sqrt(g2));
    // Its prediction error, where modelSigma() will read it.
    mS_ = std::clamp(lo - mHalf_, pM_, B_);
    mE_ = std::clamp(hi + mHalf_, mS_, B_);
    fir(cMr_.data(), &bridged_[mS_ - pM_], pM_ + 1, &em_[mS_], mE_ - mS_);
}

// Robust level of the prediction error of the hop model around [s, e).
float DeclickChannel::modelSigma(int s, int e) {
    int n = 0;
    for (int i = std::max(mS_, s - mHalf_); i < std::min(mE_, e + mHalf_) && n < static_cast<int>(absbuf_.size()); ++i) absbuf_[n++] = std::fabs(em_[i]);
    if (n < 16) return kSigmaMin;
    std::nth_element(absbuf_.begin(), absbuf_.begin() + n / 2, absbuf_.begin() + n);
    return std::max(1.4826f * absbuf_[n / 2], kSigmaMin);
}

// What the small network sees of [a, b) (see closelook.h): kFeat lines of b − a values.
void DeclickChannel::lookInputs(int a, int b, float sigma, const DeclickChannel* o, const Gap& g0) {
    const int n = b - a, q = lookW_;
    const float is = 1.f / sigma, im = is / gM_;
    float* f[CloseLook::kFeat];
    for (int k = 0; k < CloseLook::kFeat; ++k) f[k] = &look_[size_t(k) * q];
    // Prediction errors of both recordings by the model of this channel, and matched
    // filter; each sample is computed once per hop (suspects are often neighbours).
    auto errors = [&](const float* x, LookCache& h, float* fe, float* fm) {
        const int eEnd = std::min(b + pM_, B_);
        int t = std::max(a, h.e1);
        for (; t < std::min(eEnd, pM_); ++t) h.e[t] = 0.f;
        if (t < eEnd) fir(cMr_.data(), &x[t - pM_], pM_ + 1, &h.e[t], eEnd - t);
        h.e1 = std::max(h.e1, eEnd);
        t = std::max(a, h.m1);
        const int whole = std::min(b, B_ - pM_);
        if (t < whole) { fir(cMf_.data(), &h.e[t], pM_ + 1, &h.m[t], whole - t); t = whole; }
        for (; t < b; ++t) h.m[t] = dot(cMf_.data(), &h.e[t], B_ - t);
        h.m1 = std::max(h.m1, b);
        for (int i = 0; i < n; ++i) { fe[i] = std::asinh(h.e[a + i] * is); fm[i] = std::asinh(h.m[a + i] * im); }
    };
    errors(rest_.data(), own_, f[0], f[2]);
    if (o) errors(o->raw_.data(), oth_, f[8], f[9]);
    else { std::memcpy(f[8], f[0], sizeof(float) * n); std::memcpy(f[9], f[2], sizeof(float) * n); }
    {
        int t = std::max(a, own_.b1);
        const int whole = std::min(b, B_ - pM_);
        if (t < whole) { fir(cMf_.data(), &rest_[t], pM_ + 1, &own_.b[t], whole - t); t = whole; }
        for (; t < b; ++t) own_.b[t] = 0.f;
    }
    own_.b1 = std::max(own_.b1, b);
    const int nLoc = static_cast<int>(locSig_.size()) - 1;
    for (int i = 0; i < n; ++i) {
        const int t = a + i;
        f[1][i] = std::asinh(own_.b[t] * is);
        f[3][i] = std::asinh((rest_[t] - bridged_[t]) * is * gM_);
        f[4][i] = t >= eS_ && t < eE_ ? std::asinh(ef_[t] / std::max(locSig_[std::clamp((t - dS_) / blk_, 0, nLoc)], kSigmaMin)) : 0.f;
    }
    const float level = 0.25f * std::log(sigma / gM_ / 1e-5f), pure = std::log(gM_);
    const float op = std::clamp(g0.q, -8.f, 8.f) * 0.3f, zz = std::log(std::clamp(g0.z, 0.1f, 1000.f)) * 0.4f;
    std::fill_n(f[5], n, 0.f);
    std::fill_n(f[6], n, level);
    std::fill_n(f[7], n, pure);
    std::fill_n(f[10], n, 0.f);
    std::fill_n(f[11], n, op);
    std::fill_n(f[12], n, zz);
    for (const Gap& g : gaps_) for (int i = std::max(a, g.s); i < std::min(b, g.e); ++i) f[5][i - a] = 1.f;
    for (const Gap& g : (o ? o->gaps_ : gaps_)) for (int i = std::max(a, g.s); i < std::min(b, g.e); ++i) f[10][i - a] = 1.f;
}

// Close look at the suspects (original work, 1.18.0): the small network says if it
// is a defect, exactly where, and how strong at each sample (vr_, for the weights
// of the repair). The surest suspects first when time is short; the others keep the
// decision and the extent of the detector.
double DeclickChannel::closeLook(double budget) {
    const int P = roundi(0.25e-3 * fs_), M = CloseLook::margin();
    const float thr = lookMin_, ext = kLookEdge;
    const int ng = static_cast<int>(gaps_.size());
    // Window of a suspect, and its cost.
    const auto window = [&](int gi, int& a, int& b) {
        const Gap& g = gaps_[gi];
        a = std::max({g.s - P, M, gi > 0 ? std::min((gaps_[gi - 1].e + g.s + 1) / 2, g.s) : 0});   // (half way to the neighbours)
        b = std::min({g.e + P, B_ - M, gi + 1 < ng ? std::max((g.e + gaps_[gi + 1].s) / 2, g.e) : B_});
        return b - a >= 1 && b - a <= lookW_ - 2 * M;
    };
    const auto cost = [&](int n) { return 0.5 * (CloseLook::cost(n) + 6.0 * (n + 2 * M) * (pM_ + 1.0)); };
    double all = 0.0, used = 0.0;
    int a = 0, b = 0;
    for (int i = 0; i < ng; ++i) {
        jd_[i].done = !(sure_[i] && !gaps_[i].hf && window(i, a, b));
        if (!jd_[i].done) all += cost(b - a);
    }
    // (short of time: only the strongest, those that fit)
    if (all > budget) {
        for (;;) {
            int gi = -1;
            for (int i = 0; i < ng; ++i) if (!jd_[i].done && !jd_[i].ok && (gi < 0 || gaps_[i].z > gaps_[gi].z)) gi = i;
            if (gi < 0) break;
            window(gi, a, b);
            if (used + cost(b - a) > budget) jd_[gi].done = true;
            else { jd_[gi].ok = true; used += cost(b - a); }
        }
    } else used = all;
    own_.e1 = own_.m1 = own_.b1 = oth_.e1 = oth_.m1 = 0;
    for (int gi = 0; gi < ng; ++gi) {
        const Gap& g = gaps_[gi];
        Judged& j = jd_[gi];
        j.ok = false;
        if (j.done) continue;
        window(gi, a, b);
        const int n = b - a;
        const float sg = modelSigma(g.s, g.e), u2 = (sg / gM_) * (sg / gM_);
        lookInputs(a - M, b + M, sg, twin_, g);
        const float* z = lookZ_.data();
        net_.run(look_.data(), lookW_, n, crackle_, lookZ_.data(), lookV_.data());
        float top = -99.f;
        for (int i = std::max(0, g.s - 4 - a); i < std::min(n, g.e + 4 - a); ++i) top = std::max(top, z[i]);
        if (!(top > thr)) { sure_[gi] = 0; continue; }
        int lo = n, hi = 0;
        for (int i = 0; i < n; ++i) if (z[i] > ext) { lo = std::min(lo, i); hi = i + 1; }
        if (hi <= lo) { sure_[gi] = 0; continue; }   // (cannot happen: thr ≥ ext)
        j.ok = true;
        // Whatever the network says, a sample of the detected zone further from the
        // prediction than the music around is loud belongs to the click: taken as good
        // music, it would remain, and spoil the repair of the others.
        float far = 1e9f;
        if (!crackle_) {
            far = kThreshAbs;
            for (int i = std::max(0, g.s - W_); i < std::min(B_, g.e + W_); ++i) far = std::max(far, std::fabs(bridged_[i]));
        }
        const auto odd = [&](int i) { return std::fabs(rest_[i] - bridged_[i]) > far; };
        for (int i = std::max(a, g.s); i < std::min(b, g.e); ++i) if (odd(i)) { lo = std::min(lo, i - a); hi = std::max(hi, i - a + 1); }
        j.s = std::max(a, a + lo - 1);
        j.e = std::min(b, a + hi + 1);
        for (int i = j.s; i < j.e; ++i) vr_[i] = std::exp(std::clamp(lookV_[i - a], -5.f, 20.f)) * u2 / (1.f + std::exp(-2.f * (z[i - a] - ext)));
        for (int i = std::max(j.s, g.s); i < std::min(j.e, g.e); ++i) if (odd(i)) { const float d = rest_[i] - bridged_[i]; vr_[i] = std::max(vr_[i], d * d); }
    }
    return used;
}

#ifdef VC_DEV
// Training data of the close look (bench/train/data.py): VC_CLK, with the clean music in VC_TRUTH.
bool DeclickChannel::devLook() const { return std::getenv("VC_CLK") != nullptr; }
void DeclickChannel::devDump() {
    static FILE* dump = std::getenv("VC_CLK") ? std::fopen(std::getenv("VC_CLK"), "wb") : nullptr;
    static const std::vector<float> truth = [] {
        std::vector<float> v; FILE* h = std::getenv("VC_TRUTH") ? std::fopen(std::getenv("VC_TRUTH"), "rb") : nullptr;
        if (h) { std::fseek(h, 0, SEEK_END); v.resize(size_t(std::ftell(h)) / 4); std::rewind(h); if (std::fread(v.data(), 4, v.size(), h) != v.size()) v.clear(); std::fclose(h); }
        return v;
    }();
    if (!dump || truth.empty()) return;
    constexpr int W = 448, X = 129, F = CloseLook::kFeat;
    const long T = long(truth.size() / 2), off = devPos_ - B_ - (crackle_ ? gDevLat : 0);
    std::vector<float> rec(size_t(8 + (F + 1) * W));
    own_.e1 = own_.m1 = own_.b1 = oth_.e1 = oth_.m1 = 0;
    for (const Gap& g : gaps_) for (int c0 = g.s - 32; c0 < g.e + 32; c0 += W - 2 * X) {
        const int len = std::min(W - 2 * X, g.e + 32 - c0), a = std::max(0, len < W - 2 * X ? c0 - X - (W - 2 * X - len) / 2 : c0 - X);
        if (a + W > B_) break;
        const float sg = modelSigma(g.s, g.e);
        lookInputs(a, a + W, sg, twin_, g);
        const float h[8] = {float(devId_), float(off + g.s), float(off + g.e), g.z, float(g.ok), float(off + a), sg / gM_, sg};
        std::memcpy(rec.data(), h, sizeof h);
        for (int k = 0; k < F; ++k) std::memcpy(&rec[size_t(8 + k * W)], &look_[size_t(k) * lookW_], sizeof(float) * W);
        for (int i = 0; i < W; ++i) { const long t = off + a + i; rec[size_t(8 + F * W + i)] = t >= 0 && t < T ? (raw_[a + i] - truth[size_t(2 * t + devId_ % 2)]) / (sg / gM_) : 0.f; }
        std::fwrite(rec.data(), 4, rec.size(), dump);
    }
}
#endif

// Is the repair of [s, e) clearly louder than what it replaces, and than the recording
// around (± 8 ms, suspects bridged)? Then the model does not hold there (typically a
// strong sample of the defect left out of the repair).
bool DeclickChannel::tooLoud(int s, int e) const {
    float in = 0.f, out = kThreshAbs;
    for (int i = s; i < e; ++i) { in = std::max(in, std::fabs(rest_[i])); out = std::max(out, std::fabs(raw_[i])); }
    if (!(in > 1.25f * out)) return false;
    for (int i = std::max(0, s - W_); i < std::min(B_, e + W_); ++i) if (i < s || i >= e) out = std::max(out, std::fabs(bridged_[i]));
    return in > 1.25f * out;
}

void DeclickChannel::hopRepair(const DeclickParams& prm, const DeclickChannel* other) {
    const DeclickChannel* oth = (other && stereo && prm.stereo) ? other : nullptr;
    if (!(kCur_ > 0.f)) return;
    stats_.protectedHits += pending_.protectedHits;
    stats_.tooLong += pending_.tooLong;
    stats_.overBudget += pending_.overBudget;
    stats_.stereoOnset += pending_.stereoOnset;
    // (gaps_ itself is read by the other channel: never modified here)
    bool any = false;
    for (size_t gi = 0; gi < gaps_.size(); ++gi) {
        const Gap& g = gaps_[gi];
        sure_[gi] = g.ok;
        if (strict_) {
            // Near another event (5 ms), the measurements are troubled: be surer still.
            const int close = roundi(5e-3 * fs_);
            bool alone = true;
            for (size_t gj = 0; gj < gaps_.size() && alone; ++gj) alone = gj == gi || !gaps_[gj].ok || gaps_[gj].s > g.e + close || gaps_[gj].e < g.s - close;
            sure_[gi] = g.ok && certain(g, other, alone ? 0.f : kNearMargin);
        }
        stats_.found += g.ok;
        any = any || sure_[gi];
    }
#ifdef VC_DEV
    any = any || (devLook() && !gaps_.empty());
#endif
    if (!any) { stats_.protectedHits += gaps_.size(); return; }
    hopModel();
    // Repair, with a bounded computing budget (guaranteed real time).
    const int budget = H_ / 2;
    int used = 0, count = 0, prevEnd = 0;
    double emUsed = 0.0;
    jd_.assign(gaps_.size(), Judged{});
#ifdef VC_DEV
    devDump();
#endif
    if (!strict_ && mbOn_) emUsed = closeLook(0.5 * emBudget_);
    // The context of a repair must not hold the clicks still to be repaired: all of
    // them are first bridged by the ordinary model (redone properly at their turn).
    for (size_t gi = 0; gi < gaps_.size(); ++gi) {
        const Gap& g = gaps_[gi];
        if (sure_[gi] && !g.hf && g.s > 0) std::memcpy(&rest_[g.s - 1], &bridged_[g.s - 1], sizeof(float) * std::min(g.e - g.s + 2, B_ - g.s + 1));
    }
    for (size_t gi = 0; gi < gaps_.size(); ++gi) {
        Gap g = gaps_[gi];
        if (!sure_[gi]) { stats_.protectedHits++; continue; }
        const bool looked = jd_[gi].ok;
        if (!g.hf) std::memcpy(&rest_[g.s - 1], &raw_[g.s - 1], sizeof(float) * (g.e - g.s + 2));
        if (looked) { g.s = jd_[gi].s; g.e = jd_[gi].e; }
        const int nextStart = (gi + 1 < gaps_.size()) ? gaps_[gi + 1].s : B_;
        const int Lcore = g.e - g.s, coreS = g.s, coreE = g.e;
        // Fine repair (the "multiband" setting): reweighted interpolation, which
        // replaces only the part where the click dominates. Without the close look,
        // the gap is first widened a little (the weights keep the original where
        // there is no click).
        int order = pM_;
        const double* cc = cM_.data();
        bool em = !g.hf && mbOn_ && emIters > 0 && Lcore >= emMin_;
        if (em && !looked && Lcore >= emPadMin_) {
            // (maximum protection: hardly any widening)
            const int pre = strict_ ? emPadPre_ / 6 : emPadPre_, post = strict_ ? emPadPost_ / 2 : emPadPost_;
            g.s = std::min(g.s, std::max(g.s - pre, prevEnd + 1));
            g.e = std::max(g.e, std::min(g.e + post, nextStart - 1));
        }
        int L = g.e - g.s;
        // Within the computing budget, and room for the model on both sides.
        const auto cost = [&](int o) { return LsarInterpolator::cost(L, o, looked ? kLookIters : emIters + 1, false); };
        if (g.s < pM_ || g.e + pM_ > B_ || emUsed + cost(pM_) > emBudget_) { order = p_; cc = c_.data(); }
        if (em && (L > static_cast<int>(emLam_.size()) || emUsed + cost(order) > emBudget_)) { em = false; g.s = coreS; g.e = coreE; L = Lcore; }
        if (count >= maxGaps_ || used + L > budget) { stats_.overBudget++; continue; }
        emUsed += em ? cost(order) : LsarInterpolator::cost(L, order, 1, false);
        if (g.hf && L > static_cast<int>(keep_.size())) continue;
        const int L0 = L, s0 = g.s;
        if ((mbOn_ || g.hf) && L <= static_cast<int>(keep_.size())) std::memcpy(keep_.data(), &rest_[g.s], sizeof(float) * L);
        bool solved = false;
        if (oth && !g.hf && Lcore >= jointMin_) {
            bool clear = true;   // the other channel must be healthy at this spot (or much less damaged)
            for (const Gap& og2 : oth->gaps_) if (og2.ok && og2.z > 0.7f * g.z && og2.s < g.e + xK_ && g.s - xK_ < og2.e) { clear = false; break; }
            if (clear && jointInterp(g.s, L, cc, order, oth)) { solved = true; stats_.joint++; }
        }
        if (!solved && !(looked && em) && !lsar_.solve(rest_.data(), g.s, L, cc, order)) continue;
        if (extendK > 0.f && !g.hf) {
            // Extension: a vinyl click has a decaying "tail" (RIAA correction).
            // After the repair, if the prediction error stays strong just after (or
            // just before) the gap, the tail is not repaired: the gap is enlarged
            // and the repair redone (at most 3 times).
            const int bi = std::clamp((g.s - dS_) / blk_, 0, static_cast<int>(locSig_.size()) - 1);
            const float loc = locSig_[bi] / std::max(sig_, kSigmaMin);
            const float thE = std::max(extendK * kCur_ * sigF_ * loc, kThreshAbs);
            const float thB = std::max(extendK * kCur_ * sigB_ * loc, kThreshAbs);
            const int maxLen = std::min(lmaxCur_ + wPre_ + wPost_, lmaxMax_ + wPre_ + wPost_);
            const float* ar = aRevF_.data();
            const float* af = aF_.data();
            for (int it = 0; it < 3; ++it) {
                int ns = g.s, ne = g.e;
                const int eLim = std::min(g.e + p_, nextStart - 1);
                for (int n = g.e; n < eLim; ++n)
                    if (std::fabs(rest_[n] - dot(ar, &rest_[n - p_], p_)) > thE) ne = n + 1;
                const int sLim = std::max(g.s - p_, prevEnd + 1);
                for (int n = g.s - 1; n >= sLim; --n)
                    if (std::fabs(rest_[n] - dot(af, &rest_[n + 1], p_)) > thB) ns = n;
                if (ne == g.e && ns == g.s) break;
                if (ne > g.e) ne = std::min(ne + wPost_, nextStart - 1);
                if (ns < g.s) ns = std::max(ns - wPre_, prevEnd + 1);
                if (ne - ns > maxLen || ns - order < 0 || ne + order > B_) break;
                if (!lsar_.solve(rest_.data(), ns, ne - ns, cc, order)) break;
                g.s = ns; g.e = ne;
                stats_.extended++;
            }
            L = g.e - g.s;
        }
        if (em && !reweightedRepair(g.s, L, coreS - g.s, coreE - g.s, cc, order, (solved && g.s == s0 && L == L0) ? jointLam_ : 0.0, looked ? &vr_[g.s] : nullptr)) {
            // Not possible here: back to the plain repair of the click alone
            // (the widening zones get the original back).
            for (int i = g.s; i < g.e; ++i) if (i < coreS || i >= coreE) rest_[i] = raw_[i];
            if (!lsar_.solve(rest_.data(), coreS, Lcore, cc, order)) std::memcpy(&rest_[coreS], &raw_[coreS], sizeof(float) * Lcore);
            em = false;
            g.s = coreS; g.e = coreE; L = Lcore;
        }
        if (tooLoud(g.s, g.e)) {
            // A repair louder than all the music around: the model does not hold here.
            const int a = std::max(1, g.s), n = g.e - a;
            std::memcpy(&rest_[a], strict_ ? &raw_[a] : &bridged_[a], sizeof(float) * n);
            if (!strict_ && tooLoud(g.s, g.e)) std::memcpy(&rest_[a], &raw_[a], sizeof(float) * n);
            stats_.overBudget++;
            continue;
        }
        if (hitScore > 0.f && g.z * kCur_ < hitScore && g.tw > hitTwin) {
            // Hit of the music, not a click (original work): the same jumps
            // in both channels, a weak detection, and a repair that would
            // change the sound by more than the level of the music around
            // (drum in a dense mix, at high sensitivity). Left as is.
            float pk = 0.f;
            for (int i = g.s; i < g.e; ++i) pk = std::max(pk, std::fabs(rest_[i] - raw_[i]));
            double e2 = 0.0; int n = 0;
            for (int i = std::max(0, g.s - W_); i < g.s; ++i) { e2 += double(raw_[i]) * raw_[i]; ++n; }
            for (int i = g.e; i < std::min(B_, g.e + W_); ++i) { e2 += double(raw_[i]) * raw_[i]; ++n; }
            if (n > 0 && pk > hitRho * std::sqrt(e2 / n)) {
                std::memcpy(&rest_[g.s], &raw_[g.s], sizeof(float) * L);
                continue;
            }
        }
        // Multiband (without the tail extension, which changes the gap).
        if (g.hf) {
            if (L > static_cast<int>(keep_.size()) || !multibandGate(g.s, g.e, true, mbBeta)) continue;
            stats_.hfOnly++;
        } else if (em) {
            // Safety net: the band gate after the reweighted repair, gentle in
            // the treble, strict below 1 kHz: a vinyl click carries little bass,
            // and the bass of the music is the hardest part to re-invent.
            if (emGate > 0.f && !strict_ && L <= static_cast<int>(keep_.size())) {
                std::memcpy(keep_.data(), &raw_[g.s], sizeof(float) * L);
                if (!multibandGate(g.s, g.e, false, emGate, emGateBass)) continue;
            }
        } else if (mbOn_ && !strict_ && g.s == s0 && L == L0 && !multibandGate(g.s, g.e, false, mbBeta)) continue;
        if (strict_) {
            onlyTheDefect(g.s, L, cc, order, other);
            if (tooLoud(g.s, g.e)) { std::memcpy(&rest_[g.s], &raw_[g.s], sizeof(float) * L); continue; }
        }
        stats_.repaired++;
        used += L;
        ++count;
        prevEnd = g.e;
    }
}

void DeclickChannel::hopOutput() {
    if (strict_) std::memmove(past_.data(), past_.data() + H_, sizeof(float) * size_t(pastLen_));
    std::memcpy(outQRaw_.data(), &raw_[i0_], sizeof(float) * H_);
    std::memcpy(outQRest_.data(), &rest_[i0_], sizeof(float) * H_);
    std::memmove(raw_.data(), raw_.data() + H_, sizeof(float) * (B_ - H_));
    std::memmove(rest_.data(), rest_.data() + H_, sizeof(float) * (B_ - H_));
    doneUntil_ = std::max(0, doneUntil_ - H_);
}

// ---------------------------------------------------------------------------
// Declicker (multichannel, listening modes, crossfade)
// ---------------------------------------------------------------------------

bool Declicker::prepare(double fs, int channels, bool crackle) {
    if (channels < 1 || channels > kMaxChannels || !(fs >= 8000.0 && fs <= 400000.0)) return false;
    ch_.assign(channels, DeclickChannel{});
    for (auto& c : ch_) c.prepare(fs, crackle);
#ifdef VC_DEV
    for (int c = 0; c < channels; ++c) ch_[c].devId_ = c + (crackle ? 2 : 0);
#endif
    raw_.assign(static_cast<size_t>(kChunk) * channels, 0.f);
    rest_.assign(static_cast<size_t>(kChunk) * channels, 0.f);
    fadeLen_ = std::max(1, roundi(0.010 * fs));
    curMode_ = prevMode_ = prm_.mode;
    fadePos_ = 0;
    return true;
}

void Declicker::reset() {
    for (auto& c : ch_) c.reset();
    fadePos_ = 0;
}

void Declicker::process(const float* const* in, float* const* out, int n) {
    DenormalGuard dg;
    const int nch = channels();
    if (prm_.mode != curMode_) {
        prevMode_ = curMode_;
        curMode_ = prm_.mode;
        fadePos_ = fadeLen_;
    }
    auto pick = [](Mode m, float raw, float rest) {
        switch (m) {
            case Mode::Bypass:  return raw;
            case Mode::Removed: return raw - rest;
            default:            return rest;
        }
    };
    for (int off = 0; off < n; off += kChunk) {
        const int m = std::min(kChunk, n - off);
        // All channels advance together, hop by hop: each phase of a hop sees
        // the other channel at the same instant (stereo test, interpolation).
        for (int done = 0; done < m;) {
            const int step = std::min(m - done, ch_[0].hopSize() - ch_[0].fill());
            bool due = false;
            for (int c = 0; c < nch; ++c)
                due = ch_[c].push(in[c] + off + done, &raw_[c * kChunk + done], &rest_[c * kChunk + done], step) || due;
            if (due) {
                auto other = [&](int c) -> const DeclickChannel* { return nch == 2 ? &ch_[1 - c] : nullptr; };
                if (worker_ && nch == 2) {
                    // Channel 1 on the helper thread, channel 0 here, phase by phase.
                    for (int ph = 0; ph < 4; ++ph) {
                        job_ = {&ch_[1], &ch_[0], &prm_, ph, &raw_[kChunk + done + step - 1], &rest_[kChunk + done + step - 1]};
                        worker_->post(&Declicker::runJob, &job_);
                        Job j0{&ch_[0], &ch_[1], &prm_, ph, &raw_[done + step - 1], &rest_[done + step - 1]};
                        runJob(&j0);
                        worker_->wait();
                    }
                } else {
                    for (int c = 0; c < nch; ++c) ch_[c].hopAnalyze(prm_);
                    for (int c = 0; c < nch; ++c) ch_[c].hopDetect(prm_, other(c));
                    for (int c = 0; c < nch; ++c) ch_[c].hopRepair(prm_, other(c));
                    for (int c = 0; c < nch; ++c) {
                        ch_[c].hopOutput();
                        ch_[c].finishHop(&raw_[c * kChunk + done + step - 1], &rest_[c * kChunk + done + step - 1]);
                    }
                }
            }
            done += step;
        }
        const float invFade = 1.f / fadeLen_;
        for (int c = 0; c < nch; ++c) {
            const float* rw = &raw_[c * kChunk];
            const float* rs = &rest_[c * kChunk];
            float* o = out[c] + off;
            if (fadePos_ <= 0) {
                for (int i = 0; i < m; ++i) o[i] = pick(curMode_, rw[i], rs[i]);
            } else {
                for (int i = 0; i < m; ++i) {
                    const int fp = fadePos_ - i;
                    const float vNew = pick(curMode_, rw[i], rs[i]);
                    if (fp > 0) {
                        const float g = fp * invFade;
                        o[i] = g * pick(prevMode_, rw[i], rs[i]) + (1.f - g) * vNew;
                    } else {
                        o[i] = vNew;
                    }
                }
            }
        }
        fadePos_ = std::max(0, fadePos_ - m);
    }
}

void Declicker::runJob(void* p) {
    const Job& j = *static_cast<const Job*>(p);
    DenormalGuard dg;   // the helper thread too
    switch (j.phase) {
        case 0: j.ch->hopAnalyze(*j.prm); break;
        case 1: j.ch->hopDetect(*j.prm, j.other); break;
        case 2: j.ch->hopRepair(*j.prm, j.other); break;
        default: j.ch->hopOutput(); j.ch->finishHop(j.oRaw, j.oRest); break;
    }
}

DeclickStats Declicker::stats() const {
    DeclickStats s;
    for (const auto& c : ch_) {
        const auto& t = c.stats();
        s.repaired += t.repaired;
        s.found += t.found;
        s.protectedHits += t.protectedHits;
        s.tooLong += t.tooLong;
        s.hfOnly += t.hfOnly;
        s.stereoOnset += t.stereoOnset;
        s.joint += t.joint;
        s.overBudget += t.overBudget;
    }
    return s;
}

} // namespace vc
