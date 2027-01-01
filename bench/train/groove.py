#!/usr/bin/env python3
"""Real defects from the silent grooves of YOUR records (lead-in, gaps between tracks): any format.

  python3 bench/train/groove.py OUT.npz  record.flac[@8.0-9.5[,16-18]]  [...]      @: seconds to leave out (music fading)

OUT.npz keeps, for each record: the clicks one by one (as bench/defects.py, both channels), and the whole
stretches split in two: defects only, with their real places, density and bursts ("d"), and the bare noise of
the groove ("g"). Nothing of this belongs in the repository."""
import os, sys
import numpy as np
import soundfile as sf
from scipy.signal import butter, resample_poly, sosfilt

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import defects

FS, B = 48000, 4096


def read(path):
    x, fs = sf.read(path, always_2d=True)
    x = np.repeat(x, 2, 1) if x.shape[1] == 1 else x[:, :2]
    g = np.gcd(fs, FS)
    return x if fs == FS else resample_poly(x, FS // g, fs // g, axis=0)


def zones(blk):
    """Samples that the model of the groove noise does not explain, both channels together."""
    bad, sigs = np.zeros(len(blk), bool), []
    for c in range(2):
        v = blk[:, c]
        for _ in range(2):
            m = defects.ar_model(np.where(bad, 0, v), 24)
            res = np.convolve(v, m)[:len(v)]
            res[:24] = 0
            sig = 1.4826 * np.median(np.abs(res)) + 1e-12
            for i in np.flatnonzero(np.abs(res) > 6 * sig):
                bad[max(0, i - 3): i + 8] = True
        sigs.append(sig)
    i = np.flatnonzero(bad)
    return bad, max(sigs), [(g[0], g[-1] + 1) for g in np.split(i, np.flatnonzero(np.diff(i) > 24) + 1) if len(g)]


def split(path, skip):
    raw = read(path)
    x = sosfilt(butter(2, 60, "hp", fs=FS, output="sos"), raw, axis=0)
    clicks, parts = [], []
    for s, e in defects.quiet_segments(x, FS):
        d, seen = np.zeros((e - s, 2)), np.zeros(e - s, bool)
        for a in range(s, e - B + 1, B):
            if a < 64 + 200 or a + B + 264 > len(x) or any(a + B > p * FS and a < q * FS for p, q in skip):
                continue
            lo = a - 264
            blk = x[lo: a + B + 264]
            bad, sig, groups = zones(blk)
            seen[a - s: a - s + B] = True
            for g0, g1 in groups:
                if g0 < 264 or g0 >= 264 + B or g1 > len(blk) - 60 or g1 - g0 > 480:
                    continue          # (belongs to the next block, or too long to be rebuilt)
                l, r = max(0, g0 - 160), min(len(blk), g1 + 160)
                gap = np.zeros(r - l, bool)
                gap[g0 - l: g1 - l] = True
                out = np.zeros((g1 - g0, 2))
                for c in range(2):
                    l2, r2 = max(0, l - 40), min(len(blk), r + 40)
                    y = defects.lsar(blk[l:r, c], gap, defects.ar_model(np.where(bad[l2:r2], 0, blk[l2:r2, c]), 16))
                    out[:, c] = (blk[l:r, c] - y)[gap]
                k = min(3, len(out) // 3)
                if k:
                    out[:k] *= np.linspace(0.3, 1, k)[:, None]
                    out[-k:] *= np.linspace(1, 0.3, k)[:, None]
                p = lo + g0 - s
                d[p: p + len(out)] += out[: len(d) - p]
                if np.abs(out).max() > 12 * sig:
                    clicks.append(out.astype(np.float32))
        # kept: the stretches really analysed, 1 s or more
        i = np.flatnonzero(np.diff(np.concatenate(([0], seen.astype(int), [0]))))
        for a, b in zip(i[::2], i[1::2]):
            if b - a >= FS:
                parts.append((d[a:b].astype(np.float32), (raw[s + a: s + b] - d[a:b]).astype(np.float32)))
    return clicks, parts


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    out = {}
    for n, a in enumerate(sys.argv[2:]):
        path, _, cut = a.partition("@")
        clicks, parts = split(path, [tuple(map(float, z.split("-"))) for z in cut.split(",") if z])
        out.update({f"click_{n}_{i}": c for i, c in enumerate(clicks)})
        for i, (d, g) in enumerate(parts):
            out[f"d_{n}_{i}"], out[f"g_{n}_{i}"] = d, g
        sec = sum(len(d) for d, _ in parts) / FS
        pk = [20 * np.log10(np.abs(c).max()) for c in clicks]
        anti = np.mean([np.sum(c[:, 0] * c[:, 1]) < -.3 * np.sum(c ** 2) / 2 for c in clicks])
        print(f"record {n + 1}: {len(clicks)} clicks, peaks 10/50/90 % {np.round(np.percentile(pk, [10, 50, 90]), 1)} dBFS, "
              f"{100 * anti:.0f} % in opposite phase; {sec:.1f} s of groove in {len(parts)} stretches")
    np.savez_compressed(sys.argv[1], **out)
