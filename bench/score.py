"""Measurements. All signals (frames, 2), aligned.

An error (difference with the clean music) is called audible at an instant when,
in one of six frequency bands, its power over 2 ms is above a quarter (−6 dB) of
the power of the music over 20 ms around, and above −72 dBFS. This is a simple
stand-in for masking, the same for every version compared.
"""
import numpy as np
from scipy.ndimage import uniform_filter1d, maximum_filter1d
from scipy.signal import butter, sosfiltfilt

BANDS = [(100, 400), (400, 1200), (1200, 3000), (3000, 6000), (6000, 12000), (12000, None)]
FLOOR = 10 ** (-72 / 10)


def bands(fs):
    for lo, hi in BANDS:
        if hi is None:
            yield butter(4, lo, "hp", fs=fs, output="sos")
        else:
            yield butter(4, (lo, hi), "bp", fs=fs, output="sos")


class Ref:
    """Masking thresholds of one clean signal."""

    def __init__(self, clean, fs):
        self.fs, self.clean = fs, clean
        self.sos = list(bands(fs))
        self.thr = []
        for s in self.sos:
            m = sosfiltfilt(s, clean, axis=0) ** 2
            self.thr.append((0.25 * uniform_filter1d(m, int(0.020 * fs), axis=0) + FLOOR).astype(np.float32))

    def nmr(self, x):
        """Per sample and channel: highest ratio error / threshold over the bands."""
        err = x - self.clean
        best = np.zeros(err.shape, np.float32)
        for s, t in zip(self.sos, self.thr):
            e = uniform_filter1d((sosfiltfilt(s, err, axis=0) ** 2).astype(np.float32), max(3, int(0.002 * self.fs)), axis=0)
            np.maximum(best, e / t, out=best)
        return best


def clusters(mask, gap):
    idx = np.flatnonzero(mask)
    return 0 if not len(idx) else 1 + int((np.diff(idx) > gap).sum())


def hp_energy(e, fs):
    return float(np.sum(sosfiltfilt(butter(2, 500, "hp", fs=fs, output="sos"), e, axis=0) ** 2))


def clicks(ref, x_in, x_out, events):
    fs = ref.fs
    ni, no = ref.nmr(x_in).max(axis=1), ref.nmr(x_out).max(axis=1)
    hi = sosfiltfilt(butter(2, 500, "hp", fs=fs, output="sos"), x_in - ref.clean, axis=0)
    ho = sosfiltfilt(butter(2, 500, "hp", fs=fs, output="sos"), x_out - ref.clean, axis=0)
    a, b = int(0.0005 * fs), int(0.0012 * fs)
    total = removed = 0
    gains = []
    for s, n, _ in events:
        w = slice(max(0, s - a), s + n + b)
        if ni[w].max() <= 1:
            continue
        total += 1
        removed += bool(no[slice(max(0, s - 2 * a), s + n + 2 * b)].max() <= 1)
        gains.append(10 * np.log10((np.sum(hi[w] ** 2) + 1e-12) / (np.sum(ho[w] ** 2) + 1e-12)))
    worse = (no > 1) & (maximum_filter1d(ni, int(0.002 * fs)) * 4 < no)
    return dict(total=total, removed=removed, gain=float(np.median(gains)) if gains else 0.0,
                worse=clusters(worse, int(0.01 * fs)), minutes=len(x_in) / fs / 60)


def crackle(ref, x_in, x_out):
    fs = ref.fs
    ni, no = ref.nmr(x_in).max(axis=1), ref.nmr(x_out).max(axis=1)
    worse = (no > 1) & (maximum_filter1d(ni, int(0.002 * fs)) * 4 < no)
    return dict(e_in=hp_energy(x_in - ref.clean, fs), e_out=hp_energy(x_out - ref.clean, fs),
                t_in=int((ni > 1).sum()), t_out=int((no > 1).sum()),
                worse=clusters(worse, int(0.01 * fs)), minutes=len(x_in) / fs / 60)


def clean(ref, x_out):
    fs = ref.fs
    no = ref.nmr(x_out).max(axis=1)
    return dict(false=clusters(no > 1, int(0.01 * fs)),
                changed=float(np.mean(np.abs(x_out - ref.clean) > 1e-5)), minutes=len(x_out) / fs / 60)
