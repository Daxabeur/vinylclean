#!/usr/bin/env python3
"""Trains the neural detector (core/nndetect) on the processor, no graphics card needed.

  python3 bench/train/train_nn.py --pool DIR [DIR ...] --val DIR [DIR ...] --minutes 200 --out core/nn_weights.h
          [--init old.pt] [--resume]

--pool: folders of train_*.npy (bench/train/stream.py fills one while the training runs, or data.py before it).
Every 1000 steps the whole state goes to OUT.state: after a cut, the same command with --resume goes on.
"""
import argparse, glob, os, queue, threading, time
import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as Fn

C, K1, NF, NO = 32, 5, 12, 9                           # width, first filter, inputs of the channel, of the other one
DIL = [1, 2, 4, 8, 16, 32, 64, 128, 256]
M = K1 // 2 + sum(DIL)                                 # context on each side


class Net(nn.Module):
    def __init__(s):
        super().__init__()
        s.i=nn.Conv1d(NF+NO,C,K1); s.l=nn.ModuleList([nn.Conv1d(C,C,3,dilation=d) for d in DIL]); s.o=nn.Conv1d(C,2,1)
        for l in s.l: nn.init.normal_(l.weight,0,0.02); nn.init.zeros_(l.bias)
        nn.init.zeros_(s.o.weight); s.o.bias.data[:]=torch.tensor([-4.,3.])
    def forward(s,x):
        h=Fn.relu(s.i(x))
        for l,d in zip(s.l,DIL): h=h[:,:,d:-d]+Fn.relu(l(h))
        return s.o(h)
def widen(net, sd):
    """Starts from a narrower trained network: the added channels begin small and unused."""
    old = sd["i.weight"].shape[0]
    with torch.no_grad():
        for k, p in net.state_dict().items():
            v = sd[k]
            if v.shape == p.shape:
                p.copy_(v)
            elif k == "i.weight":
                if v.shape[1] == 2 * NO:               # (a network without the inputs 9 to 11: they start unused)
                    p[:old] = 0
                    p[:old, :NO], p[:old, NF:] = v[:, :NO], v[:, NO:]
                else:
                    p[:old] = v
            elif k == "o.weight":
                p[:] = 0
                p[:, :old] = v
            elif k.startswith("l.") and p.dim() == 3:
                p[:old] *= 0.1
                p[:old, :old] = v
            else:
                p[:old] = v


class Pool:
    """The files of the moment. Hard places are seen more often: for each file, the loss of the windows already
    used is remembered, and a part of the batches goes back to the worst ones (missed defects, music taken for one)."""
    def __init__(s, dirs, split, L, hard=0.0):
        s.dirs, s.split, s.L, s.hard, s.files, s.loss, s.t = dirs, split, L, hard, [], {}, 0
        s.refresh()

    def refresh(s):
        f = [f for d in s.dirs for f in sorted(glob.glob(f"{d}/{s.split}_*.npy")) if not f.endswith(".tmp.npy")]
        s.files, s.t = f, time.time()
        keep = set(f)
        s.loss = {k: v for k, v in s.loss.items() if k in keep}

    def batch(s, n, rng):
        L = s.L
        X, Y, where, i = np.empty((n, NF + NO, L + 2 * M), np.float32), np.empty((n, L), np.float32), [], 0
        if time.time() - s.t > 60:
            s.refresh()
        while i < n:
            f = None
            if s.hard and rng.random() < s.hard and len(s.loss) > 20:
                ks = list(s.loss)
                c = [ks[j] for j in rng.integers(len(ks), size=6)]
                f, a, c = max(((k, *max(s.loss[k].items(), key=lambda v: v[1])[0], max(s.loss[k].values())) for k in c if s.loss.get(k)), key=lambda v: v[3], default=(None, 0, 0, 0))[:3]
                if f:
                    s.loss[f][(a, c)] *= 0.3            # (not the same one again and again)
            new = f is None
            if new:
                f = s.files[rng.integers(len(s.files))]
            try:
                m = np.load(f, mmap_mode="r")
            except (FileNotFoundError, ValueError):
                continue
            if len(m) < L + 2 * M:
                continue
            if new:
                a, c = int(rng.integers(len(m) - L - 2 * M + 1)), int(rng.integers(2))
            g = np.asarray(m[a:a + L + 2 * M]).astype(np.float32).transpose(2, 1, 0)
            X[i, :NF], X[i, NF:], Y[i] = g[:NF, c], g[:NO, 1 - c], g[12, c, M:M + L]
            where.append((f, a, c))
            i += 1
        if rng.random() < 0.5:   # polarity
            X[:, [0, 1, 2, 3, 4, 5, 6, NF, NF + 1, NF + 2, NF + 3, NF + 4, NF + 5, NF + 6, 9]] *= -1
        return torch.from_numpy(X), torch.from_numpy(Y), where

    def seen(s, where, losses):
        for (f, a, c), l in zip(where, losses):
            s.loss.setdefault(f, {})[(a, c)] = float(l)


def loss(o,y):
    ay=y.abs(); lab=(ay>1.).float()
    z,lv=o[:,0],o[:,1].clamp(-5,20)
    w=torch.where(ay>1.,1+torch.log2(ay.clamp(min=1.)).clamp(max=6)*0.5,torch.where(ay>0.3,torch.full_like(ay,.3),torch.ones_like(ay)))
    e=Fn.binary_cross_entropy_with_logits(z,lab,weight=w,reduction='none')
    m=(ay>0.3).float()
    g=(m*0.5*(lv+(y*y+0.1)*torch.exp(-lv))).sum()/m.sum().clamp(min=1)*m.mean()
    return e.mean()+0.3*g,e.mean(1)


def export(sd, out):
    D, width = DIL, sd['i.weight'].shape[0]
    v=[sd['i.weight'].numpy().ravel(),sd['i.bias'].numpy()]
    for l in range(len(D)): v+=[sd[f'l.{l}.weight'].numpy().ravel(),sd[f'l.{l}.bias'].numpy()]
    w,b=sd['o.weight'].numpy()[:,:,0],sd['o.bias'].numpy()
    for o in range(2): v+=[w[o],b[o:o+1]]
    v=np.concatenate(v)

    body=',\n'.join(','.join('%.4gf'%x if ('.' in '%.4g'%x or 'e' in '%.4g'%x) else '%.4g.f'%x for x in v[i:i+12]) for i in range(0,len(v),12))
    open(out,'w').write(f"""// vinylclean — weights of the neural detector (core/nndetect.h). Generated by
// bench/train/train_nn.py; music and licences: see bench/train/README.md.
#pragma once

namespace vc {{ namespace nnw {{

constexpr int kWidth = {width}, kFirst = {K1}, kLayers = {len(D)};
constexpr int kDilation[] = {{{', '.join(map(str,D))}}};
constexpr float kWeights[{len(v)}] = {{
{body}
}};

}} }} // namespace vc::nnw
""")


def report(net, VB):
    with torch.no_grad():
        R = [(net(x), y) for x, y, _ in VB]
    l = np.mean([loss(o, y)[0].item() for o, y in R])
    k, y = torch.cat([(o[:, 0] > 0).flatten() for o, _ in R]), torch.cat([y.flatten() for _, y in R]).abs()
    r = [k[(y > a) & (y <= b)].float().mean().item() for a, b in ((1, 3), (3, 10), (10, 1e9))]
    return f"{l:.5f} (found: faint {r[0]:.3f}, medium {r[1]:.3f}, strong {r[2]:.3f}; right {(y[k] > .5).float().mean().item():.3f})"


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--pool", nargs="+", required=True)
    ap.add_argument("--val", nargs="+", required=True)
    ap.add_argument("--minutes", type=float, default=200)
    ap.add_argument("--steps", type=int, default=0, help="instead of --minutes")
    ap.add_argument("--out", default="core/nn_weights.h")
    ap.add_argument("--init")
    ap.add_argument("--resume", action="store_true")
    ap.add_argument("--width", type=int, default=32)
    ap.add_argument("--lr", type=float, default=2.5e-3)
    ap.add_argument("--hard", type=float, default=0, help="part of the batches that goes back to the worst places (0.25 was tried: worse)")
    ap.add_argument("--blend", type=float, default=1, help="0.6: keeps 40 %% of the weights of --init (the new data are learned, the old ones not forgotten)")
    ap.add_argument("--threads", type=int, default=0)
    ap.add_argument("--seed", type=int, default=0)
    a = ap.parse_args()
    C = a.width
    if a.threads:
        torch.set_num_threads(a.threads)
    torch.manual_seed(1)
    L, B = 16384, 4
    net = Net()
    if a.init:
        widen(net, torch.load(a.init))
    opt = torch.optim.AdamW(net.parameters(), lr=a.lr, weight_decay=1e-4)
    first = {k: v.clone() for k, v in net.state_dict().items()}
    mean = Net()                   # moving average of the weights: this is what is kept
    mean.load_state_dict(net.state_dict())
    it, before = 0, 0.0
    if a.resume and os.path.exists(a.out + ".state"):
        z = torch.load(a.out + ".state", weights_only=False)   # (our own file)
        net.load_state_dict(z["net"]), mean.load_state_dict(z["mean"]), opt.load_state_dict(z["opt"])
        it, before = z["it"], z["time"]
        print("resumed at", it, flush=True)
    VB = {d: [Pool([d], "val", L).batch(4, r) for r in [np.random.default_rng(5)] for _ in range(30)] for d in a.val}
    for d in a.val:
        print("start", d, report(mean, VB[d]), flush=True)
    pool = Pool(a.pool, "train", L, a.hard)
    todo = queue.Queue(6)          # the data are read by another thread, ahead of the computation

    def feed():
        r = np.random.default_rng([a.seed, it])
        while True:
            todo.put(pool.batch(B, r))
    threading.Thread(target=feed, daemon=True).start()
    t0, acc = time.time(), 0.0
    done = lambda: (it / a.steps) if a.steps else (before + time.time() - t0) / (60 * a.minutes)
    while (u := done()) < 1:
        for g in opt.param_groups:
            g["lr"] = float(a.lr * min(1, it / 300 + 0.01) * (0.5 + 0.5 * np.cos(np.pi * u)) + 1e-5)
        x, y, where = todo.get()
        l, each = loss(net(x), y)
        opt.zero_grad()
        l.backward()
        nn.utils.clip_grad_norm_(net.parameters(), 1.0)
        opt.step()
        pool.seen(where, each.detach())
        it, acc = it + 1, acc + l.item()
        with torch.no_grad():
            torch._foreach_lerp_(list(mean.parameters()), list(net.parameters()), max(0.002, 1 / (it + 1)))
        if it % 1000 == 0:
            s = before + time.time() - t0
            print(it, f"{s / 60:.0f} min, {len(pool.files)} files, train {acc / 1000:.5f};", "; ".join(report(mean, VB[d]) for d in a.val), flush=True)
            acc = 0.0
            torch.save(dict(net=net.state_dict(), mean=mean.state_dict(), opt=opt.state_dict(), it=it, time=s), a.out + ".state.tmp")
            os.replace(a.out + ".state.tmp", a.out + ".state")
            torch.save(mean.state_dict(), a.out + ".pt")
    if a.blend < 1:
        mean.load_state_dict({k: (1 - a.blend) * first[k] + a.blend * v for k, v in mean.state_dict().items()})
    torch.save(mean.state_dict(), a.out + ".pt")
    export(mean.state_dict(), a.out)
    print("end", it, f"{(before + time.time() - t0) / 60:.0f} min", "; ".join(report(mean, VB[d]) for d in a.val), flush=True)
