#!/usr/bin/env python3
"""List of the music pieces and their share: train, val (watching the training) or final (one single test).

  python3 bench/train/pieces.py LIST.json --train DIR [...] --split DIR [...]  [--samples VSCO_DIR --count 240 --out DIR]

--train: pieces already used for training. --split: new pieces, shared by name (22 % final, 6 % val).
--samples: also plays generated scores with real recorded instruments (one file = one score)."""
import argparse, glob, hashlib, json, os, re, sys
import numpy as np
import soundfile as sf
from scipy.signal import resample_poly

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))


def h(s):
    return int(hashlib.md5(s.encode()).hexdigest(), 16)


def songs(d):
    if os.path.isfile(d):
        return [l.strip() for l in open(d) if l.strip()]
    return sorted(f for e in ("ogg", "mp3", "flac", "wav", "opus") for f in glob.glob(f"{d}/**/*.{e}", recursive=True) if os.path.getsize(f) > 300000)


NOTE = {"C": 0, "D": 2, "E": 4, "F": 5, "G": 7, "A": 9, "B": 11}


def bank(files):
    """Samples by MIDI note, from the note in the file name."""
    out = {}
    for f in files:
        m = re.search(r"_([A-G])(#?)(-?\d)(?=[_.])", os.path.basename(f))
        if m:
            out.setdefault(12 * (int(m[3]) + 1) + NOTE[m[1]] + bool(m[2]), []).append(f)
    return out


_cache = {}


def sample(f, fs=48000):
    if f not in _cache:
        x, r = sf.read(f, always_2d=True, dtype="float32")
        x = np.repeat(x, 2, 1) if x.shape[1] == 1 else x[:, :2]
        x = x[: int(5 * r)]
        on = np.flatnonzero(np.abs(x).max(1) > 0.02 * np.abs(x).max())
        x = x[max(0, on[0] - 100):] if len(on) else x
        _cache[f] = resample_poly(x, 160, 147, axis=0).astype(np.float32) if r == 44100 else x
    return _cache[f]


def score(r, banks, hits, sec=20, fs=48000):
    """A few instruments on a random scale; notes keep the real attack of the recorded sample."""
    y = np.zeros((int((sec + 6) * fs), 2))
    step, root = r.uniform(0.11, 0.3), int(r.integers(0, 12))
    for part in range(r.integers(1, 5)):
        g, pan = 10 ** (r.uniform(-16, 0) / 20), r.uniform(0.2, 0.8)
        if r.random() < 0.3:
            kit = [hits[i] for i in r.integers(0, len(hits), r.integers(2, 6))]
            seq = [(t, kit[r.integers(len(kit))], 1.0, 9.0) for t in np.arange(0, sec, step * r.choice([1, 2, 2, 4])) if r.random() < 0.8]
        else:
            b = banks[r.integers(len(banks))]
            keys, seq, pat, d = sorted(b), [], r.integers(0, 15, r.choice([4, 8, 16])), step * r.choice([1, 1, 2, 4])
            lo = keys[0] + r.integers(0, max(1, keys[-1] - keys[0] - 20))
            for j, t in enumerate(np.arange(0, sec, d)):
                q = pat[j % len(pat)] if r.random() < 0.8 else r.integers(0, 15)
                if r.random() < 0.12:
                    continue
                for z in range(3 if r.random() < 0.15 else 1):
                    n = lo - lo % 12 + root + 12 * ((q + 2 * z) // 7) + [0, 2, 3, 5, 7, 8, 10][(q + 2 * z) % 7]
                    k = min(keys, key=lambda a: abs(a - n))
                    seq.append((t + r.normal(0, 0.006), b[k][r.integers(len(b[k]))], 2 ** ((np.clip(n - k, -7, 7)) / 12), d * r.uniform(0.8, 2.5)))
        for t, f, sp, d in seq:
            s = sample(f)
            if abs(sp - 1) > 1e-3:      # played faster or slower: other notes
                i = np.arange(0, len(s) - 2, sp)
                k = i.astype(int)
                w = (i - k)[:, None]
                s = s[k] * (1 - w) + s[k + 1] * w
            n, a = min(len(s), int((d + 0.06) * fs)), max(0, int(t * fs))
            s = s[:n] * (g * 10 ** (r.uniform(-9, 0) / 20) / (np.abs(s[:n]).max() + 1e-9))
            e = min(n, int(0.06 * fs))
            s[-e:] *= np.linspace(1, 0, e)[:, None]
            y[a: a + n] += (s * [2 * (1 - pan), 2 * pan])[: len(y) - a]
    y = y[: int(sec * fs)]
    return (y / (np.abs(y).max() + 1e-9) * 0.8).astype(np.float32)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("list")
    ap.add_argument("--train", nargs="*", default=[])
    ap.add_argument("--split", nargs="*", default=[])
    ap.add_argument("--samples")
    ap.add_argument("--count", type=int, default=240)
    ap.add_argument("--out", default="scores")
    a = ap.parse_args()
    L = dict(train=[], val=[], final=[], scores=[])
    for d in a.train:
        L["train"] += songs(d)
    for d in a.split:
        for f in songs(d):
            u = h(re.sub(r"[^a-z]", "", os.path.basename(f).lower())[:6]) % 100
            L["final" if u < 22 else "val" if u < 28 else "train"].append(f)
    if a.samples:
        os.makedirs(a.out, exist_ok=True)
        dirs = sorted({os.path.dirname(f) for f in glob.glob(a.samples + "/**/*.wav", recursive=True)})
        banks = [b for d in dirs if "Percussion" not in d and len(b := bank(sorted(glob.glob(d + "/*.wav")))) > 3]
        P = sorted(glob.glob(a.samples + "/Percussion/*.wav"))
        banks += [b for w in ("lock", "Marimba", "Xylo", "Timpani") if len(b := bank([f for f in P if w in f])) > 3]
        hits = [f for f in P if not re.search("lock|Marimba|Xylo|zap|alien|rub|scrape|bow", f)]
        print(len(banks), "instruments,", len(hits), "percussion samples")
        for i in range(a.count):
            f = f"{a.out}/score_{i}.flac"
            if not os.path.exists(f):
                sf.write(f, score(np.random.default_rng(7000 + i), banks, hits), 48000, subtype="PCM_24")
            L["scores"].append(os.path.abspath(f))
    json.dump(L, open(a.list, "w"), indent=0)
    print({k: len(v) for k, v in L.items()}, "hours:", round(sum(sf.info(f).duration for k in ("train", "scores") for f in L[k]) / 3600, 1))
