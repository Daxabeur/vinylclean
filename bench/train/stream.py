#!/usr/bin/env python3
"""Makes training examples without end, never twice the same, while the training runs.

  python3 bench/train/stream.py POOL --bin build-dev/vc-file --pieces LIST.json --lib CLICKS.npz --groove GROOVE.npz
          [--keep 800] [--count 0] [--jobs 1] [--seed 0] [--split train]

Each example: 10 s taken anywhere in a piece (speed, level, tone, clipping, mono, surface noise changed at random),
real and synthetic defects at random places, then what the detector sees (first or second pass) + the truth.
Only the last --keep files stay in POOL. --count: stops after that many (a fixed set)."""
import argparse, glob, json, multiprocessing as mp, os, subprocess, sys, tempfile, time
import numpy as np
import soundfile as sf
from fractions import Fraction
from scipy.signal import butter, resample_poly, sosfilt

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
sys.path.insert(0, HERE)
import defects, music
from data import mix, mix_light

SEC = 10


class Lib(defects.Library):
    """Clicks of several files, each record with the same weight whatever its number of clicks."""
    def __init__(s, lib, groove):
        g = np.load(groove)
        rec = {}
        for k in g.files:
            if k.startswith("click_"):
                rec.setdefault(k.split("_")[1], []).append(g[k])
        z = np.load(lib)
        sets = [[z[k] for k in z.files]] * 2 + list(rec.values())
        s.sets, s.faint = [], []
        for c in sets:
            pk = np.array([np.abs(a).max() for a in c])
            m = np.percentile(pk, 60)
            s.sets.append(([a for a, p in zip(c, pk) if p >= m], [a for a, p in zip(c, pk) if p < m]))
            s.faint += s.sets[-1][1]
        s.parts = [(g["d" + k[1:]].astype(float), g["g" + k[1:]].astype(float)) for k in g.files if k.startswith("g_")]
        s.w = np.array([len(d) for d, _ in s.parts], float)
        s.w /= s.w.sum()

    def real_click(s, rng, fs, strong):
        pool = s.sets[rng.integers(len(s.sets))][0 if strong else 1]
        c = pool[rng.integers(len(pool))].astype(float)
        sp = rng.choice([0.84, 0.92, 1, 1, 1, 1.08, 1.2])       # (inner or outer part of the record)
        f = Fraction(fs / 48000 * sp).limit_denominator(60)
        return resample_poly(c, f.numerator, f.denominator, axis=0) if f != 1 else c


def groove(lib, rng, n, fs):
    """A real stretch of groove repeated without a seam: its defects, and its noise alone."""
    d, g = lib.parts[rng.choice(len(lib.parts), p=lib.w)]
    if fs != 48000:
        d, g = (resample_poly(v, 147, 160, axis=0) for v in (d, g))
    if rng.random() < 0.5:
        d, g = d[:, ::-1], g[:, ::-1]
    s = -1 if rng.random() < 0.5 else 1
    f = min(len(d) // 4, fs // 5)
    w = np.linspace(0, 1, f)[:, None]
    d, g = d.copy(), g - g.mean(0)
    d[:f] *= w > 0.5
    d[-f:] *= w < 0.5
    D, G = np.zeros((n, 2)), np.zeros((n, 2))
    t = -int(rng.integers(len(d) - f))
    while t < n:
        a, b = max(0, t), min(n, t + len(d))
        if b > a:
            e = np.ones((len(d), 1))
            e[:f], e[-f:] = np.sqrt(w), np.sqrt(1 - w)
            D[a:b] += s * d[a - t: b - t]
            G[a:b] += s * (g * e)[a - t: b - t]
        t += len(d) - f
    return D, G


def clean(rng, L):
    """10 s of music."""
    u = rng.random()
    fs = int(rng.choice([44100, 48000]))
    if u < 0.10:
        x = music.song(int(rng.integers(1 << 31)), fs, SEC)
    else:
        for _ in range(50):
            P = L["scores"] if u < 0.24 and L["scores"] else L["pieces"]
            f = P[rng.integers(len(P))]
            i = sf.info(f)
            sp = rng.choice([1, 1, 1, 0.94, 0.97, 1.03, 1.06])
            r = Fraction(fs / (i.samplerate * sp)).limit_denominator(400)
            need = int(SEC * fs / float(r)) + 64
            if i.frames < need:
                continue
            x, _ = sf.read(f, start=int(rng.integers(i.frames - need + 1)), frames=need, always_2d=True)
            if len(x) == need and np.sqrt(np.mean(x ** 2)) > 1e-3:
                break
        x = np.repeat(x, 2, 1) if x.shape[1] == 1 else x[:, :2]
        x = resample_poly(x, r.numerator, r.denominator, axis=0)[:SEC * fs]
        if rng.random() < 0.3:       # tone
            x = x + sosfilt(butter(1, rng.uniform(1500, 8000), "hp", fs=fs, output="sos"), x, axis=0) * rng.uniform(-0.6, 1.0)
        if rng.random() < 0.15:      # cut-off peaks: a trap, they are not defects
            g = 10 ** (rng.uniform(3, 12) / 20) / np.abs(x).max()
            x = np.clip(x * g, -1, 1) if rng.random() < 0.65 else np.tanh(x * g)
    low = rng.random() < 0.15
    x = x / (np.abs(x).max() + 1e-9) * 10 ** ((rng.uniform(-30, -12) if low else rng.uniform(-12, -0.5)) / 20)
    return x, fs


def example(rng, L, lib):
    x, fs = clean(rng, L)
    u = rng.random()
    if u < 0.35:
        x, n = mix(lib, x, fs, rng)
    elif u < 0.6:
        x, n = mix_light(lib, x, fs, rng)
    else:                            # real groove, with the real places of its defects
        D, G = groove(lib, rng, len(x), fs)
        x = x + G * 10 ** (rng.uniform(-14, 8) / 20)
        n = D * 10 ** (rng.uniform(-4, 24) / 20) if rng.random() < 0.85 else D * 0
        if rng.random() < 0.3:
            n = n + defects.make_clicks(lib, len(x), fs, int(rng.integers(1 << 31)), rate=rng.uniform(0.5, 6))[0] * 10 ** (rng.uniform(-10, 3) / 20)
        if rng.random() < 0.1:
            x = np.repeat(x.mean(1, keepdims=True), 2, 1)
        n *= min(1, 0.9 / max(np.abs(n).max(), 1e-9))
    x = np.asarray(x, np.float32).astype(float)
    d = (x + n).astype(np.float32)
    return x, d, d.astype(float) - x, fs


def work(a, k):
    L = json.load(open(a.pieces))
    L = dict(pieces=L[a.split], scores=L["scores"] if a.split == "train" else [])
    lib = Lib(a.lib, a.groove)
    rng = np.random.default_rng([a.seed, k])
    for i in range(k, 1 << 30, a.jobs):
        if a.count and i >= a.count:
            return
        try:
            x, d, n, fs = example(rng, L, lib)
            with tempfile.TemporaryDirectory(dir="/dev/shm" if os.path.isdir("/dev/shm") else None) as t:
                sf.write(t + "/i.wav", d, fs, subtype="FLOAT")
                subprocess.run([a.bin, t + "/i.wav", t + "/o.wav", "--quality", "max", "--threads", "1", "--sens", str(rng.choice([2, 3, 3, 3, 4, 5]))],
                               env={**os.environ, "VC_DUMP": t + "/f", "VC_DUMP_PASS": str(int(rng.random() < 0.55))}, capture_output=True)
                F = np.fromfile(t + "/f", np.float32).reshape(len(d), 2, 13)
        except Exception as e:
            print("skipped:", repr(e)[:200], flush=True)
            continue
        F[:, :, 12] = n / F[:, :, 12]
        c = int(0.7 * fs)
        o = f"{a.pool}/{a.split}_{a.seed}-{i:06d}.npy"
        np.save(o + ".tmp.npy", np.clip(np.nan_to_num(F[c:-c]), -6e4, 6e4).astype(np.float16))
        os.rename(o + ".tmp.npy", o)
        if not a.count:
            for f in sorted(glob.glob(f"{a.pool}/{a.split}_*.npy"), key=lambda f: os.path.getmtime(f) if os.path.exists(f) else 0)[:-a.keep]:
                if not f.endswith("tmp.npy") and os.path.exists(f):
                    os.remove(f)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("pool")
    for k in ("bin", "pieces", "lib", "groove"):
        ap.add_argument("--" + k, required=True)
    ap.add_argument("--keep", type=int, default=800)
    ap.add_argument("--count", type=int, default=0)
    ap.add_argument("--jobs", type=int, default=1)
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--split", default="train")
    a = ap.parse_args()
    os.makedirs(a.pool, exist_ok=True)
    ps = [mp.Process(target=work, args=(a, k)) for k in range(a.jobs)]
    [p.start() for p in ps]
    [p.join() for p in ps]
