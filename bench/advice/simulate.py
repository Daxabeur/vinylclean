"""Simulated records whose clean version is known, cleaned at the five strengths.

python3 bench/advice/simulate.py --bin build/vc-file --music music.txt --lib clicks.npz --groove groove.npz --out runs
music.txt: one file of (freely licensed) music per line. clicks.npz and groove.npz: see bench/train/README.md.
Each record is one piece of music: three excerpts of 6 s (+ 1.5 s before and 1 s after), one kind of wear.
"""
import argparse
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor
from fractions import Fraction

import numpy as np
import soundfile as sf
from scipy.signal import resample_poly

sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "train"), os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")]
import defects  # noqa: E402
import stream  # noqa: E402

BEFORE, LENGTH, AFTER = 1.5, 6.0, 1.0   # as in studio/analyse.h


def record(job):
    a, i, f = job
    out = f"{a.out}/{i:03d}.npz"
    if os.path.exists(out):
        return
    rng = np.random.default_rng([a.seed, i])
    inf = sf.info(f)
    fs = 44100 if inf.samplerate == 44100 else 48000
    lib = stream.Lib(a.lib, a.groove)
    kind = str(rng.choice(["clean", "light", "medium", "heavy"], p=[.15, .28, .32, .25]))
    real, sat = rng.random() < .5, rng.random() < .12        # defects of a real groove, or added one by one; cut peaks
    clicks, crackles = dict(clean=(0, 0), light=(rng.uniform(.1, 1), rng.uniform(0, 15)), medium=(rng.uniform(1, 5), rng.uniform(10, 80)),
                            heavy=(rng.uniform(5, 14), rng.uniform(60, 250)))[kind]        # per second
    gc, gk, gn = rng.uniform(-8, 3), rng.uniform(-9, 4), rng.uniform(-6, 6)
    gd = dict(clean=-99, light=rng.uniform(0, 6), medium=rng.uniform(6, 14), heavy=rng.uniform(13, 22))[kind]
    drive, peak = 10 ** (rng.uniform(4, 11) / 20), 10 ** (rng.uniform(-10, -1) / 20)
    n = int((BEFORE + LENGTH + AFTER) * fs)
    ratio = Fraction(fs / inf.samplerate).limit_denominator(1000)
    need = int(n / float(ratio)) + 64
    res, k, scale = dict(fs=fs, piece=os.path.basename(f), kind=kind), 0, None
    with sf.SoundFile(f) as src:
        for _ in range(40):
            if k == a.excerpts:
                break
            src.seek(int(rng.integers(inf.frames - need)))
            x = src.read(need, always_2d=True)
            if len(x) < need or np.sqrt((x ** 2).mean()) < 2e-3:
                continue
            x = np.repeat(x, 2, 1) if x.shape[1] == 1 else x[:, :2]
            x = resample_poly(x, ratio.numerator, ratio.denominator, axis=0)[:n]
            if len(x) < n:
                continue
            scale = scale or peak / np.abs(x).max()
            x = x * scale
            if sat:
                x = np.clip(x * drive, -peak, peak)
            D, G = stream.groove(lib, rng, n, fs)
            x = x * min(1, .95 / np.abs(x).max()) + G * 10 ** (gn / 20)
            bad = np.zeros_like(x)
            if real:
                bad = D * 10 ** (gd / 20)
            elif kind != "clean":
                bad = defects.make_clicks(lib, n, fs, int(rng.integers(1 << 31)), rate=clicks)[0] * 10 ** (gc / 20)
                if crackles > 1:
                    bad = bad + defects.make_crackle(lib, x, fs, int(rng.integers(1 << 31)), rate=crackles) * 10 ** (gk / 20)
            bad *= min(1, .9 / max(np.abs(bad).max(), 1e-9))
            x = x.astype(np.float32)
            d = (x + bad).astype(np.float32)
            with tempfile.TemporaryDirectory() as t:
                sf.write(t + "/i.wav", d, fs, subtype="FLOAT")
                for s in range(5):
                    subprocess.run([a.bin, t + "/i.wav", t + "/o.wav", "--float", "--quality", "max", "--threads", "1", "--sens", str(s + 1)], check=True, stdout=subprocess.DEVNULL)
                    y = sf.read(t + "/o.wav", always_2d=True, dtype="float32")[0]
                    q = np.flatnonzero(y != d)
                    res[f"i{k}_{s}"], res[f"v{k}_{s}"] = q.astype(np.int32), y.ravel()[q]
            res[f"x{k}"], res[f"c{k}"] = d, x
            k += 1
    res["count"] = k
    np.savez(out + ".part.npz", **res)
    os.rename(out + ".part.npz", out)


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    for o in ("--bin", "--music", "--lib", "--groove", "--out"):
        p.add_argument(o, required=True)
    p.add_argument("--excerpts", type=int, default=3)
    p.add_argument("--seed", type=int, default=2101)
    p.add_argument("--jobs", type=int, default=os.cpu_count())
    a = p.parse_args()
    os.makedirs(a.out, exist_ok=True)
    files = [x.strip() for x in open(a.music) if x.strip()]
    with ProcessPoolExecutor(a.jobs) as ex:
        list(ex.map(record, [(a, i, f) for i, f in enumerate(files)]))
