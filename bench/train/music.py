#!/usr/bin/env python3
"""Clean music for the training: excerpts of freely licensed pieces, synthetic
electronic music (steep edges, on purpose the hardest case) and clipped or
limited copies.   python3 bench/train/music.py WORK --songs DIR [DIR ...]

File names start with train_, val_ or hold_ (hold_: set aside, only to verify)."""
import argparse, glob, hashlib, os
from concurrent.futures import ProcessPoolExecutor
import numpy as np
import soundfile as sf
from scipy.signal import butter, resample_poly, sosfilt

OUT = os.environ.get("VC_WORK", ".") + "/music"


def h(s): return int(hashlib.md5(s.encode()).hexdigest(),16)
def excerpts(f):
    n=os.path.basename(f)[:-4].replace('.hq','')
    base=n.lower().replace('_alt','').replace('_old','').replace('-old','').replace('-louder','').replace('2','')
    u=h(base)%100
    split='hold' if u<18 else 'val' if u<26 else 'train'
    x,r=sf.read(f,always_2d=True,dtype='float32')
    if x.shape[1]==1: x=np.repeat(x,2,1)
    x=x[:,:2]
    k=4 if split=='train' else 2
    out=[]
    L=int(12*r)
    if len(x)<L+r: return []
    rng=np.random.default_rng(h(n)%2**32)
    for i in range(k):
        a=int(((i+rng.random())/k)*(len(x)-L)); y=x[a:a+L]
        if np.sqrt(np.mean(y**2))<1e-3: continue
        fo=48000 if (i%2==0 or r==48000) else r
        if fo not in(44100,48000): fo=48000
        if r!=fo:
            g=np.gcd(r,fo); y=resample_poly(y,fo//g,r//g,axis=0)
        pk=np.abs(y).max(); y=(y/pk*10**(rng.uniform(-12,-1)/20)).astype(np.float32)
        o=f'{OUT}/{split}_{n.replace(" ","")[:40].replace("_","-")}-{i}_{fo}.wav'
        sf.write(o,y,fo,subtype='FLOAT'); out.append(o)
    return out


# Electronic music: raw waveforms, filters, drums.
def note(r,f,n,fs,kind):
    t=np.arange(n)/fs; ph=(f*t+r.random())%1.0
    if kind=='saw': w=2*ph-1
    elif kind=='square': w=np.where(ph<r.uniform(.15,.5),1.,-1.)
    elif kind=='pwm': w=np.where(ph<.5+.4*np.sin(2*np.pi*r.uniform(.2,3)*t),1.,-1.)
    elif kind=='super': w=sum(2*((f*(1+d)*t+r.random())%1)-1 for d in r.normal(0,.006,5))/3
    elif kind=='sync': w=2*((ph*r.uniform(1.3,3.7))%1)-1
    elif kind=='fm': w=np.sin(2*np.pi*f*t+r.uniform(1,8)*np.exp(-t*r.uniform(1,8))*np.sin(2*np.pi*f*r.choice([1,2,3.5,1.41,7])*t))
    else: w=2*np.abs(2*ph-1)-1
    a=int(r.uniform(0,.01)*fs)+1; env=np.minimum(1,np.arange(n)/a)*np.exp(-t*r.choice([0,1,4,10])); rel=min(n,int(r.uniform(.0005,.03)*fs)+1); env[-rel:]*=np.linspace(1,0,rel)
    w=w*env
    if r.random()<.6: w=sosfilt(butter(2,min(.45*fs,f*r.uniform(3,30)),'lp',fs=fs,output='sos'),w)
    return w
def song(seed,fs,sec=9):
    r=np.random.default_rng(seed); os_=r.choice([1,1,4]); F=fs*os_; N=int(sec*F); x=np.zeros((N,2)); step=r.uniform(.09,.2); root=r.uniform(32,65); sc=[0,2,3,5,7,8,10]
    K=['saw','square','pwm','super','sync','fm','tri']
    for L in range(r.integers(1,5)):
        k=r.choice(K); octv=r.integers(0,5); d=step*r.choice([1,1,2,4]); g=10**(r.uniform(-18,-6)/20); pan=r.uniform(0,1) if r.random()<.7 else .5; anti=r.random()<.15; pat=r.integers(0,14,r.choice([4,8,16])); j=0
        for t in np.arange(0,sec-.1,d):
            q=pat[j%len(pat)]; j+=1
            if r.random()<.12: continue
            a=int(t*F); n=min(N-a,int(d*r.uniform(.5,1.1)*F)); f=root*2**(octv+(q//7)+sc[q%7]/12)
            if f>5000 or n<50: continue
            w=note(r,f,n,F,k)*g; x[a:a+n,0]+=w*np.cos(pan*np.pi/2)*1.4; x[a:a+n,1]+=w*np.sin(pan*np.pi/2)*1.4*(-1 if anti else 1)
    if r.random()<.7:
        def hit(kind):
            n=int(.25*F); t=np.arange(n)/F
            if kind=='k': return np.sin(2*np.pi*(45*t+r.uniform(60,200)/40*(1-np.exp(-40*t))))*np.exp(-t*r.uniform(8,20))+(r.random()<.5)*np.exp(-t*3000)*.7
            if kind=='s': return (r.standard_normal(n)*.5+np.sin(2*np.pi*190*t))*np.exp(-t*r.uniform(15,40))
            return sosfilt(butter(2,min(6000,.4*F),'hp',fs=F,output='sos'),r.standard_normal(n))*np.exp(-t*r.uniform(40,150))
        H={k:hit(k) for k in 'ksh'}; g=10**(r.uniform(-8,-2)/20)
        for i,t in enumerate(np.arange(0,sec-.3,step*2)):
            for k,c in(('k',i%4 in(0,2)),('s',i%4==2),('h',True)):
                if c and r.random()<.95: a=int(t*F); n=min(N-a,len(H[k])); x[a:a+n]+=(H[k][:n]*g*(.5 if k=='h' else 1))[:,None]
    if os_>1: x=resample_poly(x,1,os_,axis=0)
    x/=np.abs(x).max()+1e-9
    return master(r,x)
def master(r,x):
    u=r.random(); g=10**(r.uniform(2,11)/20)
    if u<.35: x=np.clip(x*g,-1,1)
    elif u<.55: x=np.tanh(x*g)
    return (x/np.abs(x).max()*10**(r.uniform(-12,-.5)/20)).astype(np.float32)


def electronic(i):
    fs = [44100, 48000][i % 2]
    sf.write(f"{OUT}/{'val' if i % 12 == 11 else 'train'}_syn-{i}_{fs}.wav", song(1000 + i, fs), fs, subtype="FLOAT")


def clipped(f):
    x, fs = sf.read(f, always_2d=True)
    r = np.random.default_rng(h(os.path.basename(f)) % 2 ** 32)
    x = x[:9 * fs] / np.abs(x[:9 * fs]).max()
    g = 10 ** (r.uniform(3, 12) / 20)
    y = np.clip(x * g, -1, 1) if r.random() < .65 else np.tanh(x * g)
    if r.random() < .3:
        y = resample_poly(resample_poly(y, 3, 2, axis=0), 2, 3, axis=0)
    y = y / np.abs(y).max() * 10 ** (r.uniform(-10, -.5) / 20)
    split, name = os.path.basename(f).split("_", 1)
    sf.write(f"{OUT}/{split}_clip-{name}", y.astype(np.float32), fs, subtype="FLOAT")


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("work")
    ap.add_argument("--songs", nargs="+", required=True)
    a = ap.parse_args()
    OUT = a.work + "/music"
    os.environ["VC_WORK"] = a.work
    os.makedirs(OUT, exist_ok=True)
    songs = [f for d in a.songs for e in ("ogg", "flac", "wav") for f in glob.glob(f"{d}/**/*.{e}", recursive=True) if os.path.getsize(f) > 300000]
    with ProcessPoolExecutor() as ex:
        n = sum(map(len, ex.map(excerpts, songs)))
        list(ex.map(electronic, range(168)))
        list(ex.map(clipped, sorted(glob.glob(OUT + "/train_*"))[::5] + sorted(glob.glob(OUT + "/val_*"))[::4]))
    print(len(songs), "pieces,", n, "excerpts")
