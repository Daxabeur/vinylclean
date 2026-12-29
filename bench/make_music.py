#!/usr/bin/env python3
"""Clean test music, rendered from generated MIDI with FluidSynth (free soundfont).

  apt-get install fluidsynth fluid-soundfont-gm     pip install numpy scipy soundfile
  python3 bench/make_music.py OUTDIR [--rates 44100 48000 96000]

Two sets: "tune" (used while developing) and "check" (other notes and other
instruments, only used to verify). The "check" set also takes the freely
licensed WAV files found in --extra DIR (e.g. a clone of pdx-cs-sound/wavs).
"""
import argparse, os, random, struct, subprocess, sys
import numpy as np
import soundfile as sf

SF2 = "/usr/share/sounds/sf2/FluidR3_GM.sf2"
SECONDS = 16


def vlq(n):
    b = [n & 0x7f]
    n >>= 7
    while n:
        b.append(0x80 | (n & 0x7f))
        n >>= 7
    return bytes(reversed(b))


def write_midi(path, parts):
    """parts: list of (program, channel, pan, [(start_s, dur_s, note, velocity)])."""
    tpq, tempo = 480, 500000            # 120 bpm: 960 ticks per second
    ev = []
    for prog, ch, pan, notes in parts:
        if ch != 9:
            ev.append((0, 0, bytes([0xC0 | ch, prog])))
        else:
            ev.append((0, 0, bytes([0xC9, prog])))
        ev.append((0, 0, bytes([0xB0 | ch, 10, pan])))
        ev.append((0, 0, bytes([0xB0 | ch, 91, 40])))
        for s, d, n, v in notes:
            ev.append((int(s * 960), 2, bytes([0x90 | ch, n, v])))
            ev.append((int((s + d) * 960), 1, bytes([0x80 | ch, n, 0])))
    ev.sort(key=lambda e: (e[0], e[1]))
    trk = vlq(0) + bytes([0xFF, 0x51, 3]) + struct.pack(">I", tempo)[1:]
    last = 0
    for t, _, data in ev:
        trk += vlq(t - last) + data
        last = t
    trk += vlq(960) + bytes([0xFF, 0x2F, 0])
    with open(path, "wb") as f:
        f.write(b"MThd" + struct.pack(">IHHH", 6, 0, 1, tpq) + b"MTrk" + struct.pack(">I", len(trk)) + trk)


SCALE = [0, 2, 3, 5, 7, 8, 10]


def deg(root, d):
    return root + 12 * (d // 7) + SCALE[d % 7]


def melody(r, root, lo, hi, step, vel, legato=0.95, rest=0.1):
    out, t, d = [], 0.05, r.randint(lo, hi)
    while t < SECONDS:
        dur = step * r.choice([1, 1, 1, 2, 2, 4])
        if r.random() > rest:
            out.append((t, dur * legato, deg(root, d), max(1, min(127, vel + r.randint(-14, 14)))))
        d = max(lo, min(hi, d + r.choice([-3, -2, -1, -1, 1, 1, 2, 4])))
        t += dur
    return out


def chords(r, root, step, vel, notes=3, strum=0.0, legato=0.95):
    out, t = [], 0.02
    while t < SECONDS:
        d = r.choice([0, 3, 4, 5])
        for i in range(notes):
            out.append((t + i * strum, step * legato, deg(root, d + 2 * i), max(1, vel + r.randint(-8, 8))))
        t += step
    return out


def bass(r, root, step, vel, legato=0.8):
    out, t = [], 0.02
    while t < SECONDS:
        d = r.choice([0, 0, 3, 4])
        for k in range(4):
            out.append((t, step * legato, deg(root, d + (4 if k == 2 else 0)), vel + r.randint(-6, 6)))
            t += step
    return out


def drums(r, step, vel, kind):
    out, t, i = [], 0.0, 0
    while t < SECONDS:
        v = lambda s=1.0: max(1, min(127, int(vel * s) + r.randint(-8, 8)))
        if i % 8 in (0, 4) or (kind == "metal" and i % 2 == 0):
            out.append((t, 0.05, 36, v()))
        if i % 8 in (2, 6):
            out.append((t, 0.05, 38, v()))
        out.append((t, 0.05, 42 if i % 16 != 14 else 46, v(0.7)))
        if i % 32 == 0:
            out.append((t, 0.5, 49 if kind != "electro" else 57, v(0.9)))
        if kind == "perc":
            out.append((t + step / 2, 0.05, r.choice([60, 62, 64, 75, 76, 54, 70]), v(0.8)))
        t += step
        i += 1
    return out


def style(name, variant):
    r = random.Random(hash_str(name) + variant * 1000)
    b = variant == 1
    root = 48 + r.randint(0, 7)
    if name == "acoustic":
        return [(24 if not b else 25, 0, 40, chords(r, root, 1.0, 80, 4, 0.02)),
                (0 if not b else 73, 1, 88, melody(r, root + 12, 0, 12, 0.25, 85)),
                (32, 2, 64, bass(r, root - 12, 0.5, 80))]
    if name == "electro":
        return [(80 if not b else 88, 0, 30, chords(r, root + 12, 2.0, 70)),
                (81, 1, 90, melody(r, root + 12, 0, 14, 0.125, 90, 0.6)),
                (38 if not b else 39, 2, 64, bass(r, root - 12, 0.25, 100, 0.6)),
                (25 if not b else 24, 9, 64, drums(r, 0.25, 105, "electro"))]
    if name == "metal":
        return [(30, 0, 20, chords(r, root - 12, 0.25 if not b else 0.5, 105, 2, 0, 0.8)),
                (29 if not b else 30, 1, 108, melody(r, root + 12, 0, 14, 0.25, 100)),
                (34, 2, 64, bass(r, root - 12, 0.25, 100)),
                (16, 9, 64, drums(r, 0.125 if not b else 0.25, 110, "metal"))]
    if name == "voice":
        return [(52 if not b else 53, 0, 64, melody(r, root + 12, 0, 9, 0.5, 90, 1.0, 0.05)),
                (53 if not b else 54, 1, 36, chords(r, root, 2.0, 55)),
                (0, 2, 92, melody(r, root, 0, 9, 0.5, 45))]
    if name == "brass":
        return [(56 if not b else 65, 0, 40, melody(r, root + 12, 0, 12, 0.25, 100)),
                (57 if not b else 60, 1, 88, chords(r, root, 1.0, 85, 3, 0, 0.8)),
                (61, 2, 64, chords(r, root - 12, 2.0, 70, 2))]
    if name == "harpsi":
        return [(6, 0, 52, melody(r, root + 12, 0, 16, 0.125, 90, 0.9, 0.05)),
                (6, 1, 76, melody(r, root - 12, 0, 10, 0.25 if not b else 0.125, 85, 0.9, 0.05))]
    if name == "percussion":
        return [(0, 9, 64, drums(r, 0.25, 100, "perc")),
                (12 if not b else 11, 0, 40, melody(r, root + 12, 0, 14, 0.25, 90, 0.5, 0.2))]
    if name == "quiet":
        return [(0 if not b else 46, 0, 50, melody(r, root + 12, 0, 10, 0.5, 30, 1.0, 0.2)),
                (48 if not b else 49, 1, 80, chords(r, root, 4.0, 22))]
    raise ValueError(name)


def hash_str(s):
    return sum((i + 1) * ord(c) for i, c in enumerate(s))


STYLES = ["acoustic", "electro", "metal", "voice", "brass", "harpsi", "percussion", "quiet"]
PEAK_DB = {"quiet": -22.0, "metal": -2.0}


def save(path, x, fs, peak_db):
    x = x / (np.abs(x).max() + 1e-12) * 10 ** (peak_db / 20)
    sf.write(path, x.astype(np.float32), fs, subtype="FLOAT")


def resample(x, fs_in, fs_out):
    from scipy.signal import resample_poly
    g = np.gcd(fs_in, fs_out)
    return x if fs_in == fs_out else resample_poly(x, fs_out // g, fs_in // g, axis=0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--rates", type=int, nargs="+", default=[44100, 48000, 96000])
    ap.add_argument("--extra", help="folder of freely licensed WAV files (check set only)")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    for variant, split in ((0, "tune"), (1, "check")):
        for name in STYLES:
            mid = os.path.join(a.out, f"{split}_{name}.mid")
            write_midi(mid, style(name, variant))
            for fs in a.rates:
                tmp = os.path.join(a.out, "tmp.wav")
                subprocess.run(["fluidsynth", "-ni", "-q", "-g", "0.5", "-r", str(fs), "-F", tmp, SF2, mid],
                               check=True, stdout=subprocess.DEVNULL)
                x, _ = sf.read(tmp, always_2d=True)
                save(os.path.join(a.out, f"{split}_{name}_{fs}.wav"), x[: SECONDS * fs], fs, PEAK_DB.get(name, -5.0))
                os.remove(tmp)
            os.remove(mid)
    if a.extra:
        for f, name, start in (("collectathon.wav", "realelectro", 20), ("hindrance-of-a-fish.wav", "realsong", 25),
                               ("gc.wav", "realguitar", 0), ("voice.wav", "realvoice", 0), ("synth.wav", "realsynth", 0)):
            p = os.path.join(a.extra, f)
            if not os.path.exists(p):
                continue
            x, fs0 = sf.read(p, always_2d=True)
            x = x[start * fs0: (start + SECONDS) * fs0]
            if x.shape[1] == 1:
                x = np.repeat(x, 2, axis=1)
            for fs in a.rates:
                save(os.path.join(a.out, f"check_{name}_{fs}.wav"), resample(x, fs0, fs), fs, -5.0)


if __name__ == "__main__":
    main()
