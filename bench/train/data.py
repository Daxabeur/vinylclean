#!/usr/bin/env python3
"""Training data: damages the music and lets a development build (-DVC_DEV) write
what its detectors see.   python3 bench/train/data.py WORK --bin build-dev/vc-file --lib CLICKS.npz

WORK/nn0, WORK/nn1: inputs of the neural detector (first and second pass) + truth.
WORK/quick, WORK/evidence: one line per detected event + truth.
WORK/look: what the close look sees around each suspect + truth."""
import argparse, glob, hashlib, os, re, subprocess, sys, tempfile
from concurrent.futures import ProcessPoolExecutor
import numpy as np
import soundfile as sf
from scipy.signal import butter, sosfilt

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import defects


def seed(*s):
    return int(hashlib.md5("|".join(map(str, s)).encode()).hexdigest()[:8], 16)


def mix(lib, x, fs, rng):
    n=np.zeros_like(x); L=len(x); s=lambda:int(rng.integers(2**31))
    u=rng.random()
    if u>0.08:
        if rng.random()<0.8: n+=defects.make_clicks(lib,L,fs,s(),rate=rng.uniform(2,14))[0]*10**(rng.uniform(-14,3)/20)
        if rng.random()<0.75: n+=defects.make_crackle(lib,x,fs,s(),rate=np.exp(rng.uniform(np.log(10),np.log(400))))*10**(rng.uniform(-10,6)/20)
    if rng.random()<0.3:   # colour of the disc / preamp: gentle filter on the defects
        n=sosfilt(butter(1,rng.uniform(4000,16000),'lp',fs=fs,output='sos'),n,axis=0)
    if rng.random()<0.5:
        g=rng.standard_normal(x.shape)
        g=sosfilt(butter(1,rng.uniform(300,3000),'lp',fs=fs,output='sos'),g,axis=0)*3+g*0.3
        x=x+g/np.sqrt(np.mean(g**2))*10**(rng.uniform(-80,-52)/20)
    if rng.random()<0.1:   # mono record
        x=np.repeat(x.mean(1,keepdims=True),2,1)
    pk=np.abs(n).max()
    if pk>0.9: n*=0.9/pk
    return x.astype(np.float32),n


def mix_light(lib, x, fs, rng):
    """The same with fewer defects, sometimes none: most suspects are then music."""
    y,n=mix(lib,x,fs,rng); L=len(x); s=lambda:int(rng.integers(2**31)); u=rng.random()
    if u<.25: n=n*0
    elif u<.65:
        n=defects.make_clicks(lib,L,fs,s(),rate=rng.uniform(1,10))[0]*10**(rng.uniform(-10,3)/20)
        if rng.random()<.6: n=n+defects.make_crackle(lib,x,fs,s(),rate=np.exp(rng.uniform(np.log(3),np.log(100))))*10**(rng.uniform(-10,3)/20)
        n*=min(1,.9/max(np.abs(n).max(),1e-9))
    return y,n


def binary(a, tmp, x, fs, args, env):
    sf.write(tmp + "/i.wav", x, fs, subtype="FLOAT")
    return subprocess.run([a.bin, tmp + "/i.wav", tmp + "/o.wav"] + args, env={**os.environ, **env}, capture_output=True, text=True, check=True).stdout


def nn(job):
    a, f, p = job
    b = os.path.basename(f)[:-4]
    x, fs = sf.read(f, always_2d=True)
    rng = np.random.default_rng(seed(b, p))
    x, n = (mix if rng.random() < 0.6 else mix_light)(defects.Library(a.lib), x, fs, rng)
    d = (x + n).astype(np.float32)
    n = d.astype(float) - x
    with tempfile.TemporaryDirectory() as tmp:
        binary(a, tmp, d, fs, ["--quality", "max", "--threads", "1", "--sens", str(rng.choice([2, 3, 3, 3, 4, 5]))],
               dict(VC_DUMP=tmp + "/f", VC_DUMP_PASS=str(p)))
        F = np.fromfile(tmp + "/f", np.float32).reshape(len(d), 2, 13)
    F[:, :, 12] = n / F[:, :, 12]        # the defect, in units of the local level
    np.save(f"{a.work}/nn{p}/{b}.npy", np.clip(F, -6e4, 6e4).astype(np.float16))


def look(job, W=448, F=13, most=260):
    a, f = job
    b = os.path.basename(f)[:-4]
    x, fs = sf.read(f, always_2d=True)
    rng = np.random.default_rng(seed(b, "look"))
    x, n = mix_light(defects.Library(a.lib), x, fs, rng)
    with tempfile.TemporaryDirectory() as tmp:
        x.astype(np.float32).tofile(tmp + "/clean")
        binary(a, tmp, (x + n).astype(np.float32), fs, ["--threads", "1", "--sens", str(rng.choice([2, 3, 3, 3, 4, 5]))],
               dict(VC_TRUTH=tmp + "/clean", VC_CLK=tmp + "/e"))
        if not os.path.exists(tmp + "/e"):
            return   # not a single suspect
        E = np.fromfile(tmp + "/e", np.float32).reshape(-1, 8 + (F + 1) * W)
    E = np.nan_to_num(np.clip(E[np.sort(rng.permutation(len(E))[:most])], -3e4, 3e4))
    # first column: 0 clicks, 1 crackle ; F inputs and the truth, over W samples
    np.savez(f"{a.work}/look/{b}.npz", stage=E[:, 0] // 2, x=E[:, 8:].reshape(-1, F + 1, W).astype(np.float16))


def events(job):
    a, f, kind = job
    var, cols, args = dict(quick=("VC_QCK", 19, [["--sens", "3"]] * 2), evidence=("VC_EVD", 25, [["--protect", "2", "--declick", "10", "--decrackle", "10"],
                                                                                                ["--protect", "2", "--sens", "5"]]))[kind]
    b = os.path.basename(f)[:-4]
    x, fs = sf.read(f, always_2d=True, dtype="float32")
    rng = np.random.default_rng(seed(b, kind))
    mono = rng.random() < 0.15
    if mono:
        x = x[:, :1].copy()

    def run(s, ar):
        with tempfile.TemporaryDirectory() as tmp:
            o = binary(a, tmp, s, fs, ar, {var: tmp + "/e"})
            E = np.fromfile(tmp + "/e", np.float32).reshape(-1, cols) if os.path.exists(tmp + "/e") else np.zeros((0, cols), np.float32)
        E[E[:, 0] >= 2, 1:3] -= int(re.search(r"DCLAT (\d+)", o).group(1))
        return E

    C = run(x, args[0])
    y, n = mix(defects.Library(a.lib), (np.repeat(x, 2, 1) if mono else x).astype(float), fs, rng)
    d = (y + n).astype(np.float32)
    n = d.astype(float) - y
    if mono:
        d, n = d[:, :1], n[:, :1]
    D = run(d, args[1])
    lab, amp, tol = np.zeros(len(D), np.float32), np.zeros(len(D), np.float32), int(0.00025 * fs)
    for i, r in enumerate(D):
        c, s, e = 0 if mono else int(r[0]) % 2, int(r[1]), int(r[2])
        amp[i] = np.abs(n[max(0, s): max(e, 1), c]).max(initial=0)
        near = np.abs(n[max(0, s - tol): max(e + tol, 1), c]).max(initial=0)
        lab[i] = 1 if amp[i] > 1e-5 else 0 if near == 0 else 2      # 2: next to a defect, not used
    np.savez(f"{a.work}/{kind}/{b}.npz", C=C, D=D, lab=lab, amp=amp)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("work")
    ap.add_argument("--bin", required=True)
    ap.add_argument("--lib", required=True)
    ap.add_argument("--only", nargs="+", default=["look", "nn0", "nn1", "quick", "evidence"], help="nn1 needs the weights of a first training")
    a = ap.parse_args()
    files = sorted(glob.glob(a.work + "/music/train_*") + glob.glob(a.work + "/music/val_*"))
    for k in a.only:
        os.makedirs(f"{a.work}/{k}", exist_ok=True)
        with ProcessPoolExecutor() as ex:
            list(ex.map(nn, [(a, f, int(k[2])) for f in files]) if k.startswith("nn") else ex.map(look, [(a, f) for f in files]) if k == "look" else ex.map(events, [(a, f, k) for f in files]))
