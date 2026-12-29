#!/usr/bin/env python3
"""Defects for the bench: real clicks taken from the silent parts of YOUR records
(never stored in the repository) plus synthetic clicks, scratches, pairs,
bursts and dense crackle.

  python3 bench/defects.py LIBRARY.npz record1.wav [record2.wav ...]

Silent groove = stretches where the treble stays near the quietest level of the
recording (lead-in, gaps between tracks). Each click is what a least-squares
autoregressive interpolation of the groove noise removes, both channels kept
(so the real stereo relations, including opposite phase, are preserved).
"""
import sys
import numpy as np
import soundfile as sf
from scipy.linalg import solve_toeplitz, solveh_banded
from scipy.signal import butter, sosfilt, resample_poly


def ar_model(x, p):
    r = np.array([np.dot(x[k:], x[:len(x) - k]) for k in range(p + 1)])
    r[0] = r[0] * (1 + 1e-5) + 1e-20
    return np.concatenate(([1.0], -solve_toeplitz(r[:p], r[1:p + 1])))


def lsar(x, gap, c):
    """Interpolates x[gap] (boolean mask) with the model c = [1, -a1, ...]."""
    p = len(c) - 1
    idx = np.flatnonzero(gap)
    n = len(x)
    A = np.zeros((n - p, len(idx)))
    col = -np.ones(n, int)
    col[idx] = np.arange(len(idx))
    known = np.where(gap, 0.0, x)
    rhs = np.convolve(known, c)[p:n]
    for k in range(p + 1):
        rows = np.arange(n - p)
        cols = col[rows + p - k]
        m = cols >= 0
        A[rows[m], cols[m]] = c[k]
    u = np.linalg.lstsq(A, -rhs, rcond=None)[0]
    y = x.copy()
    y[idx] = u
    return y


def quiet_segments(x, fs):
    hp = sosfilt(butter(4, 1000, "hp", fs=fs, output="sos"), x, axis=0)
    w = fs // 20
    n = len(x) // w
    lev = np.array([np.median([np.sqrt(np.mean(hp[i * w + j * w // 10: i * w + (j + 1) * w // 10] ** 2)) for j in range(10)])
                    for i in range(n)])
    db = 20 * np.log10(lev + 1e-12)
    used = db > -80            # stylus up: nothing there
    if not used.any():
        return []
    floor = np.percentile(db[used], 1)
    q = used & (db < floor + 9)
    out, i = [], 0
    while i < n:
        if q[i]:
            j = i
            while j < n and q[j]:
                j += 1
            if j - i >= 6:
                out.append((i * w, j * w))
            i = j
        else:
            i += 1
    return out


def extract(path):
    x, fs = sf.read(path, always_2d=True)
    assert fs == 48000, "the library is built from 48 kHz recordings"
    if x.shape[1] == 1:
        x = np.repeat(x, 2, axis=1)
    # rumble out (it would hide the small clicks in the noise estimate)
    x = sosfilt(butter(2, 60, "hp", fs=fs, output="sos"), x, axis=0)
    clicks = []
    B = 4096
    for s, e in quiet_segments(x, fs):
        for a in range(s, e - B + 1, B):
            blk = x[a - 64: a + B + 64] if a >= 64 and a + B + 64 <= len(x) else None
            if blk is None:
                continue
            bad = np.zeros(len(blk), bool)
            sigs = []
            for c in range(2):
                v = blk[:, c]
                for _ in range(2):   # second pass: model without the clicks
                    w = np.where(bad, 0, v)
                    m = ar_model(w, 24)
                    res = np.convolve(v, m)[:len(v)]
                    res[:24] = 0
                    sig = 1.4826 * np.median(np.abs(res)) + 1e-12
                    hit = np.abs(res) > 6 * sig
                    for i in np.flatnonzero(hit):
                        bad[max(0, i - 3): i + 8] = True
                sigs.append(sig)
            if not bad.any():
                continue
            # merge zones closer than 0.5 ms
            idx = np.flatnonzero(bad)
            groups = np.split(idx, np.flatnonzero(np.diff(idx) > 24) + 1)
            for g in groups:
                g0, g1 = g[0], g[-1] + 1
                if g0 < 200 or g1 > len(blk) - 200 or g1 - g0 > 480:
                    continue
                lo = g0 - 160
                sub = blk[lo: g1 + 160]
                gap = bad[lo: g1 + 160].copy()
                gap[:] = False
                gap[g0 - lo: g1 - lo] = True
                out = np.zeros((g1 - g0, 2))
                for c in range(2):
                    around = np.where(bad[lo - 40: g1 + 200], 0, blk[lo - 40: g1 + 200, c])
                    y = lsar(sub[:, c], gap, ar_model(around, 16))
                    out[:, c] = (sub[:, c] - y)[g0 - lo: g1 - lo]
                fade = np.ones(len(out))
                k = min(3, len(out) // 3)
                if k:
                    fade[:k] = np.linspace(0.3, 1, k)
                    fade[-k:] = np.linspace(1, 0.3, k)
                out *= fade[:, None]
                if np.abs(out).max() > 12 * max(sigs):   # well above the groove noise
                    clicks.append(out.astype(np.float32))
    return clicks


class Library:
    def __init__(self, path):
        z = np.load(path)
        self.real = [z[k] for k in z.files]
        peaks = np.array([np.abs(c).max() for c in self.real])
        self.strong = [c for c, p in zip(self.real, peaks) if p >= np.percentile(peaks, 60)]
        self.faint = [c for c, p in zip(self.real, peaks) if p < np.percentile(peaks, 60)]

    def real_click(self, rng, fs, strong):
        pool = self.strong if strong else self.faint
        c = pool[rng.integers(len(pool))].astype(float)
        if fs != 48000:
            g = np.gcd(fs, 48000)
            c = resample_poly(c, fs // g, 48000 // g, axis=0)
        return c


def synth_click(rng, fs):
    """Mono shape, peak 1."""
    r = fs / 48000
    u = rng.random()
    n = int(rng.uniform(1, 7) * r) if u < 0.5 else int(rng.uniform(6, 30) * r) if u < 0.85 else int(rng.uniform(30, 96) * r)
    n = max(1, n)
    i = np.arange(n)
    t = rng.integers(3)
    if t == 0:
        s = np.sin(np.pi * (i + 0.5) / n) * (1 + 0.3 * rng.standard_normal(n))
    elif t == 1:
        f, tau = rng.uniform(3000, 9000), rng.uniform(1e-4, 3e-4) * fs
        s = np.exp(-i / tau) * np.cos(2 * np.pi * f * i / fs)
    else:
        s = (1 + 0.2 * rng.standard_normal(n)) * np.where(i < n // 2 + 1, 1.0, 0.7)
    return s / (np.abs(s).max() + 1e-12)


def stereo_shape(rng, mono):
    """Puts a mono shape in one channel, both, or both in opposite phase."""
    out = np.zeros((len(mono), 2))
    u = rng.random()
    if u < 0.6:
        out[:, rng.integers(2)] = mono
    elif u < 0.75:
        out[:, 0] = mono
        out[:, 1] = mono * rng.uniform(0.5, 1.0)
    else:
        out[:, 0] = mono
        out[:, 1] = -mono * rng.uniform(0.5, 1.0)
    return out


def add(noise, pos, c):
    n = min(len(c), len(noise) - pos)
    noise[pos: pos + n] += c[:n]


def make_clicks(lib, frames, fs, seed, rate=8.0):
    """Returns (noise (frames, 2), events). Events: (start, length, kind)."""
    rng = np.random.default_rng(seed)
    noise = np.zeros((frames, 2))
    ev = []
    t = int(0.3 * fs)
    while t < frames - int(0.3 * fs):
        u = rng.random()
        def one(at):
            if rng.random() < 0.65:
                c = lib.real_click(rng, fs, rng.random() < 0.6) * 10 ** (rng.uniform(-6, 9) / 20)
                pk = np.abs(c).max()
                if pk > 0.7:
                    c *= 0.7 / pk
                if rng.random() < 0.5:
                    c = c[:, ::-1]
                if rng.random() < 0.5:
                    c = -c
                kind = "real"
            else:
                c = stereo_shape(rng, synth_click(rng, fs) * 10 ** rng.uniform(-1.9, -0.35))
                kind = "synth"
            add(noise, at, c)
            ev.append((at, len(c), kind))
            return len(c)
        if u < 0.80:
            one(t)
        elif u < 0.87:          # pair a few ms apart
            n = one(t)
            one(t + n + int(rng.uniform(1.5e-3, 8e-3) * fs))
        elif u < 0.93:          # burst: 4 to 8 clicks in a few ms
            at = t
            for _ in range(rng.integers(4, 9)):
                n = one(at)
                at += n + int(rng.uniform(0.3e-3, 1.5e-3) * fs)
        else:                   # scratch: one long damaged stretch, 2 to 5 ms
            n = int(rng.uniform(2e-3, 5e-3) * fs)
            i = np.arange(n)
            body = rng.standard_normal(n) * np.exp(-i / (0.6 * n))
            body = sosfilt(butter(2, 300, "hp", fs=fs, output="sos"), body)
            body[: int(1e-4 * fs) + 1] *= 4
            add(noise, t, stereo_shape(rng, body / (np.abs(body).max() + 1e-12) * 10 ** rng.uniform(-1.2, -0.4)))
            ev.append((t, n, "scratch"))
        t += int(-np.log(max(rng.random(), 1e-6)) / rate * fs) + int(0.04 * fs)
    return noise, ev


def make_crackle(lib, x, fs, seed, rate=250.0):
    """Dense small crackle, scaled to the level of the music."""
    rng = np.random.default_rng(seed)
    noise = np.zeros((len(x), 2))
    rms = np.sqrt(np.mean(x ** 2))
    pool_rms = np.median([np.abs(c).max() for c in lib.faint])
    t = 0
    while True:
        t += int(-np.log(max(rng.random(), 1e-6)) / rate * fs) + 1
        if t >= len(x) - fs // 100:
            break
        level = rms * 10 ** (rng.uniform(-14, 4) / 20)
        if rng.random() < 0.6:
            c = lib.real_click(rng, fs, False)
            n = min(len(c), int(4e-4 * fs))
            c = c[:n] * (level / max(pool_rms, 1e-6))
        else:
            n = int(rng.integers(1, max(2, int(1e-4 * fs))))
            c = stereo_shape(rng, rng.standard_normal(n) * level * 0.7)
        if rng.random() < 0.5:
            c = -c
        add(noise, t, np.clip(c, -0.2, 0.2))
    return noise


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    all_ = []
    for p in sys.argv[2:]:
        c = extract(p)
        print(p, len(c), "clicks")
        all_ += c
    np.savez_compressed(sys.argv[1], *all_)
    pk = [20 * np.log10(np.abs(c).max() + 1e-12) for c in all_]
    print(len(all_), "clicks; peak dBFS percentiles 10/50/90/max:", np.round(np.percentile(pk, [10, 50, 90, 100]), 1),
          "; median length", int(np.median([len(c) for c in all_])), "samples")
