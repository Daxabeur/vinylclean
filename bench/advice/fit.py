"""How often is the advice of Studio wrong? And the weights of its two linear models.

python3 bench/advice/fit.py --runs runs --measure ./libmeasure.so [--write studio/analyse_weights.h]

Truth, for each record and strength: audible defects left + places damaged by the cleaning (counted in both, so a
damage costs twice a defect left), per minute, with the masking of bench/score.py. A damage: an error that was not
there, audible and 6 dB above what it was. Clear error: the strength advised leaves at least 6 more per minute than
the best one, and 10 % of the defects of the record. Each record is judged by models fitted without it (10 groups).
"""
import argparse
import ctypes
import glob
import os
import sys
import textwrap

import numpy as np
from scipy.ndimage import maximum_filter1d

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import score  # noqa: E402

LOW, HIGH, SIGNS, ALPHA = 2, 10, 20, 300


def truth_and_signs(f, lib):
    cache = f + ".signs.npy"
    if os.path.exists(cache):
        return np.load(cache, allow_pickle=True).item()
    z = np.load(f)
    fs, n = int(z["fs"]), int(z["count"])
    a, b, m, gap = int(1.5 * fs), int(7.5 * fs), int(.002 * fs), int(.01 * fs)
    inp, left, harm, at = 0, np.zeros(5), np.zeros(5), np.zeros((5, SIGNS + 3))
    for k in range(n):
        d = z[f"x{k}"]
        ref = score.Ref(z[f"c{k}"].astype(float), fs)
        ni = ref.nmr(d).max(1)
        near = maximum_filter1d(ni, 2 * m + 1)
        inp += score.clusters((ni > 1)[a:b], gap)
        ys = []
        for s in range(5):
            y = d.copy().ravel()
            y[z[f"i{k}_{s}"]] = z[f"v{k}_{s}"]
            no = ref.nmr(y.reshape(-1, 2)).max(1)
            left[s] += score.clusters((no > 1)[a:b], gap)
            harm[s] += score.clusters(((no > 1) & (no > 4 * near))[a:b], gap)
            ys.append(y)
        ys, o, fp = np.concatenate(ys).astype(np.float32), np.zeros(5 * (SIGNS + 3)), ctypes.POINTER(ctypes.c_float)
        x = np.ascontiguousarray(d, np.float32)
        lib.measure(x.ctypes.data_as(fp), ys.ctypes.data_as(fp), ctypes.c_long(len(d)), ctypes.c_uint(fs), ctypes.c_long(a), ctypes.c_long(b), o.ctypes.data_as(ctypes.POINTER(ctypes.c_double)))
        at += o.reshape(5, -1)
    r = dict(n=n, inp=inp, left=left, harm=harm, at=at)
    np.save(cache, r, allow_pickle=True)
    return r


def inputs(r):   # as advise() in studio/analyse.cpp
    rate = r["at"][:, 0] * 10 / r["n"]
    mean = np.array([r["at"][s, 1:SIGNS + 1] / max(r["at"][s, 0], 1) * min(1, rate[s] / 25) for s in range(5)])
    return np.array([np.concatenate([mean[s], mean[0], np.log1p(rate), [s]]) for s in range(5)])


def ridge(X, y):
    mu, sd = X.mean(0), X.std(0)
    sd[sd < 1e-9] = 1
    Z = (X - mu) / sd
    w = np.linalg.solve(Z.T @ Z + ALPHA * np.eye(Z.shape[1]), Z.T @ (y - y.mean())) / sd
    return np.append(w, y.mean() - (w * mu).sum())


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--runs", required=True)
    p.add_argument("--measure", required=True)
    p.add_argument("--write")
    a = p.parse_args()
    lib = ctypes.CDLL(os.path.abspath(a.measure))
    R = [r for r in (truth_and_signs(f, lib) for f in sorted(glob.glob(a.runs + "/*.npz"))) if r["n"] >= 3]
    n = len(R)
    per = np.array([10 / r["n"] for r in R])[:, None]
    X = np.array([inputs(r) for r in R])                                    # records × strengths × inputs
    harm = np.array([r["harm"] for r in R]) * per
    cost = np.array([r["left"] for r in R]) * per + harm
    unit = 6 + .1 * np.array([r["inp"] for r in R]) * per[:, 0]
    step = np.clip(np.diff(cost, axis=1) / unit[:, None], -5, 5)

    def models(g):
        return ridge(X[g][:, 1:].reshape(-1, X.shape[2]), step[g].ravel()), ridge(X[g].reshape(-1, X.shape[2]), np.log1p(harm[g]).ravel())

    def apply(w, g):
        lo = np.hstack([np.zeros((len(g), 1)), np.cumsum(X[g][:, 1:] @ w[0][:-1] + w[0][-1], 1)])
        return lo, np.expm1(np.clip(np.maximum.accumulate(X[g] @ w[1][:-1] + w[1][-1], 1), 0, 8))

    rows, least = np.arange(n), cost.min(1)

    def wrong(s):
        return cost[rows, s] - least > np.maximum(6, unit - 6)

    for s in range(5):
        print(f"always {s + 1}: clear errors {100 * wrong(s).mean():.0f} %, {(cost[:, s] - least).mean():.0f} too many per minute")
    T = []
    for seed in range(20):   # twenty ways of making the groups
        est, risk = np.zeros((n, 5)), np.zeros((n, 5))
        for te in np.array_split(np.random.default_rng(seed).permutation(n), 10):
            est[te], risk[te] = apply(models(np.setdiff1d(rows, te)), te)
        pick = np.array([np.flatnonzero(u <= u.min() + .05)[0] for u in est])
        bad = wrong(pick)
        nxt = np.array([np.delete(est[i], pick[i]).min() - est[i, pick[i]] for i in rows])
        sure = (nxt >= .4) | (risk[rows, pick] < 1)
        T.append([bad.mean(), (cost[rows, pick] - least).mean() / 100, bad[sure].mean(), bad[~sure].mean(), sure.mean(), (harm[risk < LOW] < HIGH).mean(),
                  (harm[risk >= HIGH] >= HIGH).mean(), (harm[(risk >= LOW) & (risk < HIGH)] < HIGH).mean(), ((risk >= LOW) & (risk < HIGH)).mean(), (bad & (pick < cost.argmin(1))).sum() / bad.sum()])
    m, lo, hi = 100 * np.mean(T, 0), 100 * np.min(T, 0), 100 * np.max(T, 0)
    print(f"advice, {n} records: clear errors {m[0]:.0f} % ({lo[0]:.0f} to {hi[0]:.0f}), {m[1]:.0f} too many per minute; too gentle in {m[9]:.0f} % of the errors")
    print(f"  high confidence ({m[4]:.0f} % of the records): {m[2]:.0f} % of errors; the others: {m[3]:.0f} %")
    print(f"  risk said low: right {m[5]:.0f} %; said high: right {m[6]:.0f} %; not known ({m[8]:.0f} % of the cases): low {m[7]:.0f} %")
    if a.write:
        w = models(rows)
        A = X.reshape(-1, X.shape[2])

        def text(v):
            return "\n".join("    " + x for x in textwrap.wrap(", ".join((q if "." in q or "e" in q else q + ".") + "f" for q in (f"{x:.6g}" for x in v)), 150))
        open(a.write, "w").write(f"""// VinylClean Studio — weights of the two linear models of analyse.cpp. Made by
// bench/advice/fit.py on {n} simulated records (free music + known defects); see
// bench/README.md. Original work.
#pragma once

namespace vcs {{ namespace anw {{

constexpr int kIn = {X.shape[2]};                     // 2 × kSigns + 5 rates + the strength
constexpr double kLow = {LOW}, kHigh = {HIGH};       // damaged places per minute: risk called low below, high above
// Change of the cost from one strength to the next (audible defects left + places damaged, in
// units of 6 per minute + a tenth of the defects of the record).
constexpr float kStep[kIn + 1] = {{
{text(w[0])}}};
// log(1 + places damaged per minute).
constexpr float kHarm[kIn + 1] = {{
{text(w[1])}}};
// Range of each input on those records: nothing is known outside it.
constexpr float kLeast[kIn] = {{
{text(A.min(0))}}};
constexpr float kMost[kIn] = {{
{text(A.max(0))}}};
// Average of each input on those records.
constexpr float kMean[kIn] = {{
{text(A.mean(0))}}};

}} }} // namespace vcs::anw
""")


if __name__ == "__main__":
    main()
