#!/usr/bin/env python3
"""Maximum protection: does the cleaning leave the music alone?

  python3 bench/strict.py --bin build/vc-file --music DIR [DIR ...] --lib LIB.npz [--match tune_ check_]
                          [--args "--sens 3 --protect 2"] [--only clean damaged]

- clean:   clean music in, music out: every sample must be the same, bit for bit.
- damaged: clicks and crackle added; the output may differ from the input only
  where a defect was added (within --tol ms). Also counts what is left.
All WAV files of the folders are used (float), whatever their rate.
"""
import argparse, json, os, sys, tempfile
from concurrent.futures import ProcessPoolExecutor
import numpy as np
import soundfile as sf
from scipy.ndimage import maximum_filter1d

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import defects, score
from run import run_bin, seed_of


def runs(mask, gap):
    idx = np.flatnonzero(mask)
    if not len(idx):
        return []
    return [(g[0], g[-1] + 1) for g in np.split(idx, np.flatnonzero(np.diff(idx) > gap) + 1)]


def one(job):
    a, path = job
    x, fs = sf.read(path, always_2d=True, dtype="float32")
    r = dict(minutes=len(x) / fs / 60)
    with tempfile.TemporaryDirectory() as tmp:
        if "clean" in a.only:
            y = run_bin(a, x, fs, tmp, "c").astype(np.float32)
            ch = np.any(y != x, axis=1)
            r["clean"] = [(int(s), int(e), float(np.abs(y[s:e] - x[s:e]).max())) for s, e in runs(ch, fs // 200)]
        if "damaged" in a.only:
            lib = defects.Library(a.lib)
            name = os.path.basename(path)[:-4]
            n1, _ = defects.make_clicks(lib, len(x), fs, seed_of(name, "clicks"), rate=4.0)
            n2 = defects.make_crackle(lib, x, fs, seed_of(name, "crackle"), rate=40.0)
            d = (x + n1 + n2).astype(np.float32)
            y = run_bin(a, d, fs, tmp, "d").astype(np.float32)
            out = 0
            stray = []
            for c in range(2):
                near = maximum_filter1d((d[:, c] != x[:, c]).astype(np.uint8), 2 * int(a.tol * 1e-3 * fs) + 1) > 0
                diff = (y[:, c] != d[:, c]) & ~near
                out += int(diff.sum())
                stray += [(int(s), int(e), float(np.abs(y[s:e, c] - d[s:e, c]).max())) for s, e in runs(diff, fs // 200)]
            r["stray"], r["stray_samples"] = stray, out
            n = (d.astype(float) - x)
            r["e_in"], r["e_out"] = score.hp_energy(n, fs), score.hp_energy(y.astype(float) - x, fs)
    return os.path.basename(path)[:-4], r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    ap.add_argument("--music", required=True, nargs="+")
    ap.add_argument("--lib")
    ap.add_argument("--match", nargs="+", default=[""])
    ap.add_argument("--args", default="--sens 3 --protect 2")
    ap.add_argument("--only", nargs="+", default=["clean", "damaged"])
    ap.add_argument("--tol", type=float, default=0.25, help="ms")
    ap.add_argument("--jobs", type=int, default=os.cpu_count())
    ap.add_argument("--json")
    ap.add_argument("--list", type=int, default=12, help="how many failing files to print")
    a = ap.parse_args()
    files = sorted(os.path.join(d, f) for d in a.music for f in os.listdir(d) if f.endswith(".wav") and any(f.startswith(m) for m in a.match))
    with ProcessPoolExecutor(a.jobs) as ex:
        res = dict(ex.map(one, [(a, f) for f in files], chunksize=1))
    if a.json:
        json.dump(res, open(a.json, "w"))
    mn = sum(r["minutes"] for r in res.values())
    print(f"{len(files)} files, {mn:.1f} min, {a.args}")
    ok = True
    for key, title in (("clean", "clean music"), ("stray", "damaged music, outside the defects")):
        if not all(key in r for r in res.values()):
            continue
        bad = {k: r[key] for k, r in res.items() if r[key]}
        n = sum(map(len, bad.values()))
        ok &= n == 0
        print(f"{title}: {n} places changed ({n / mn:.2f}/min) in {len(bad)} files")
        for k, v in sorted(bad.items(), key=lambda kv: -len(kv[1]))[:a.list]:
            print(f"   {k:50s} {len(v):4d}  largest {20 * np.log10(max(p for *_, p in v)):.0f} dBFS")
    if all("e_in" in r for r in res.values()):
        print(f"defects reduced by {np.mean([10 * np.log10((r['e_in'] + 1e-12) / (r['e_out'] + 1e-12)) for r in res.values()]):.2f} dB (mean)")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
