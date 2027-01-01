#!/usr/bin/env python3
"""Runs a vc-file binary on the bench and prints the measurements.

  python3 bench/run.py --bin build/vc-file --music DIR --lib LIB.npz [--split tune|check]
                       [--rates 48000] [--args "--sens 3"] [--json out.json]
"""
import argparse, json, os, shlex, subprocess, sys, tempfile
from concurrent.futures import ProcessPoolExecutor
import numpy as np
import soundfile as sf

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import defects, score


def seed_of(*s):
    return sum((i + 1) * ord(c) for i, c in enumerate("|".join(map(str, s)))) * 7919 % (2 ** 31)


def run_bin(a, x, fs, tmp, tag):
    i, o = os.path.join(tmp, tag + "_in.wav"), os.path.join(tmp, tag + "_out.wav")
    sf.write(i, x.astype(np.float32), fs, subtype="FLOAT")
    subprocess.run([a.bin, i, o, "--float"] + shlex.split(a.args), check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    y, _ = sf.read(o, always_2d=True)
    os.remove(i), os.remove(o)
    return y


def track(z, rng, n, fs):
    """Stretches of groove (bench/train/groove.py), one after the other."""
    from scipy.signal import resample_poly
    k = sorted(a[1:] for a in z.files if a.startswith("g_"))
    D, G, t, w = np.zeros((n, 2)), np.zeros((n, 2)), 0, fs // 50
    while t < n:
        q = k[rng.integers(len(k))]
        d, g = (v if fs == 48000 else resample_poly(v, fs // 300, 160, axis=0) for v in (z["d" + q].astype(float), z["g" + q].astype(float)))
        e = np.minimum(1, np.minimum(np.arange(len(g)), np.arange(len(g))[::-1]) / w)[:, None]
        m = min(len(d), n - t)
        D[t: t + m], G[t: t + m] = (d * (e >= 1))[:m], (g * e)[:m]
        t += len(d)
    return D, G


def one(job):
    a, name, fs = job
    x, _ = sf.read(os.path.join(a.music, f"{name}_{fs}.wav"), always_2d=True)
    lib = defects.Library(a.lib)
    ref = score.Ref(x, fs)
    r = {}
    with tempfile.TemporaryDirectory() as tmp:
        if "clicks" in a.only:
            noise, ev = defects.make_clicks(lib, len(x), fs, seed_of(name, "clicks"))
            d = (x + noise).astype(np.float32).astype(float)
            r["clicks"] = score.clicks(ref, d, run_bin(a, d, fs, tmp, "k"), ev)
        if "crackle" in a.only:
            d = (x + defects.make_crackle(lib, x, fs, seed_of(name, "crackle"))).astype(np.float32).astype(float)
            r["crackle"] = score.crackle(ref, d, run_bin(a, d, fs, tmp, "r"))
        if a.groove:      # real groove: its defects where they really are, over its own noise
            z = np.load(a.groove)
            rng = np.random.default_rng(seed_of(name, "groove"))
            D, G = track(z, rng, len(x), fs)
            c = x + G
            d = (c + D * 10 ** (a.groove_db / 20)).astype(np.float32).astype(float)
            hit = np.flatnonzero(np.abs(D).max(1) > 1e-5)
            ev = [(g[0], g[-1] - g[0] + 1, "groove") for g in np.split(hit, np.flatnonzero(np.diff(hit) > fs // 2000) + 1) if len(g)]
            rc, y = score.Ref(c, fs), run_bin(a, d, fs, tmp, "g")
            r["clicks"], r["crackle"] = score.clicks(rc, d, y, ev), score.crackle(rc, d, y)
        if "clean" in a.only:
            r["clean"] = score.clean(ref, run_bin(a, x, fs, tmp, "c"))
    return name, fs, r


def summary(res):
    rows = []
    tot = dict(total=0, removed=0, worse=0, wm=0.0, false=0, fm=0.0, cr=[])
    for key in sorted(res):
        r = res[key]
        k = r.get("clicks", dict(total=0, removed=0, gain=0, worse=0, minutes=1e-9))
        c = r.get("crackle", dict(e_in=1, e_out=1, t_in=1, t_out=1, worse=0, minutes=1e-9))
        q = r.get("clean", dict(false=0, changed=0, minutes=1e-9))
        db = 10 * np.log10((c["e_in"] + 1e-12) / (c["e_out"] + 1e-12))
        tl = 100 * (1 - c["t_out"] / max(1, c["t_in"]))
        rows.append(f"{key:30s} clicks {100 * k['removed'] / max(1, k['total']):5.1f} % of {k['total']:3d}  gain {k['gain']:5.1f} dB | "
                    f"crackle {db:5.1f} dB (audible time -{tl:4.1f} %) | worse/min {(k['worse'] + c['worse']) / (k['minutes'] + c['minutes']):5.1f} | "
                    f"false/min {q['false'] / q['minutes']:5.1f} changed {100 * q['changed']:5.2f} %")
        tot["total"] += k["total"]
        tot["removed"] += k["removed"]
        tot["worse"] += k["worse"] + c["worse"]
        tot["wm"] += k["minutes"] + c["minutes"]
        tot["false"] += q["false"]
        tot["fm"] += q["minutes"]
        tot["cr"].append((db, tl))
    cr = np.mean(tot["cr"], axis=0)
    rows.append(f"{'ALL':30s} clicks {100 * tot['removed'] / max(1, tot['total']):5.1f} % of {tot['total']}   | crackle {cr[0]:5.2f} dB "
                f"(audible time -{cr[1]:4.1f} %) | worse/min {tot['worse'] / tot['wm']:5.2f} | false/min {tot['false'] / tot['fm']:5.2f}")
    return "\n".join(rows)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    ap.add_argument("--music", required=True)
    ap.add_argument("--lib", required=True)
    ap.add_argument("--split", default="tune")
    ap.add_argument("--rates", type=int, nargs="+", default=[48000])
    ap.add_argument("--styles", nargs="+")
    ap.add_argument("--args", default="--sens 3")
    ap.add_argument("--json")
    ap.add_argument("--jobs", type=int, default=os.cpu_count())
    ap.add_argument("--only", nargs="+", default=["clicks", "crackle", "clean"])
    ap.add_argument("--groove", help="defects of a real groove (bench/train/groove.py), in place of --only clicks crackle")
    ap.add_argument("--groove-db", type=float, default=10)
    ap.add_argument("--brief", action="store_true")
    a = ap.parse_args()
    jobs = []
    for f in sorted(os.listdir(a.music)):
        if f.startswith(a.split + "_") and f.endswith(".wav"):
            name, fs = f[:-4].rsplit("_", 1)
            if int(fs) in a.rates and (not a.styles or name.split("_", 1)[1] in a.styles):
                jobs.append((a, name, int(fs)))
    with ProcessPoolExecutor(a.jobs) as ex:
        res = {f"{n[len(a.split) + 1:]} {fs // 100 / 10:g}k": r for n, fs, r in ex.map(one, jobs)}
    out = summary(res)
    print(out.splitlines()[-1] if a.brief else out)
    if a.json:
        json.dump(res, open(a.json, "w"))


if __name__ == "__main__":
    main()
