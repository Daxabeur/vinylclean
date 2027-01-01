# Training of the four small detectors

Nothing here is needed to build or use vinylclean: the weights are already in `core/`.

| weights | used by | what it does |
|---|---|---|
| `core/nn_weights.h` | maximum quality (computer) | dilated convolutional network, 31 394 parameters: probability and strength of a defect, for each sample |
| `core/closelook_weights.h` | real time (Raspberry Pi too) | the same idea, much smaller (2 × 5 794 parameters: clicks, crackle): looks at 3 to 6 ms around each suspect only |
| `core/quick_weights.h` | real time (Raspberry Pi too) | 12 hidden units: second opinion on each detected event |
| `core/evidence_weights.h` | maximum protection, and maximum quality | 32 hidden units: "certainly a defect of the disc?" |

They only **detect**. The repair is always done by the autoregressive models. No library: the inference is a few
lines of C++ (`core/nndetect.cpp`, `core/closelook.cpp`, `core/declick.cpp`, `core/evidence.cpp`).

```bash
pip install numpy scipy soundfile torch
cmake -S . -B build-dev -DCMAKE_CXX_FLAGS="-DVC_DEV -march=native" && cmake --build build-dev --target vc-file

# Maximum quality (core/nn_weights.h): examples made without end while the training runs
python3 bench/train/groove.py GROOVE.npz side1.flac side2.flac@8-9.5       # silent grooves of your own records
python3 bench/train/pieces.py PIECES.json --split SONGS_DIR [...] --samples VSCO_DIR
python3 bench/train/stream.py VAL  --split val --count 72 --seed 500 --bin build-dev/vc-file --pieces PIECES.json --lib CLICKS.npz --groove GROOVE.npz
python3 bench/train/stream.py POOL --keep 500             --seed 1   --bin build-dev/vc-file --pieces PIECES.json --lib CLICKS.npz --groove GROOVE.npz &
python3 bench/train/train_nn.py --pool POOL --val VAL --minutes 200 --out core/nn_weights.h          # --resume after a cut

# The three small detectors
python3 bench/train/music.py WORK --songs DIR [DIR ...]          # excerpts of freely licensed music + synthetic + clipped
python3 bench/train/data.py WORK --bin build-dev/vc-file --lib CLICKS.npz --only look quick evidence
python3 bench/train/train_look.py WORK --minutes 35 16 --out core/closelook_weights.h
python3 bench/train/train_events.py WORK --quick core/quick_weights.h --evidence core/evidence_weights.h
```

`CLICKS.npz` comes from `bench/defects.py`, `GROOVE.npz` from `groove.py` (clicks of the silent grooves of your own
records, never published here). `groove.py` also keeps the real places of the defects, their density and their bursts,
and the noise of the groove without them.

## January 2027: ten times more data, not kept

`stream.py` replaced the fixed files: about 2 700 different examples of 10 s, never repeated in the same way, from 24 hours
of music (557 recorded pieces, and 260 generated scores played with real sampled instruments), 613 clicks of older
records and 1 405 clicks of two new ones, with the real places of the defects in the groove.

| same network, same 6 000 steps | error on pieces never heard, defects of the new records |
|---|---|
| weights of 1.18.0 | 0.099 |
| + 70 examples | 0.098 |
| + 700 examples | 0.049 |

Then a wider network (48 channels, 67 826 parameters, about 5 hours on two processor cores), 60 % of it blended with the
weights of 1.18.0. On the sound, measured with programs that differ only by the weights (maximum quality, sensitivity 3):

| | clicks removed | crackle | worse/min | false/min |
|---|---|---|---|---|
| development set — 1.18.0 | 79.8 % | 13.5 dB | 18.3 | 17.1 |
| development set — new | 79.5 % | 13.5 dB | 17.8 | 16.0 |
| check set, 44.1/48 kHz — 1.18.0 | 67.4 % | 7.8 dB | 9.9 | 11.3 |
| check set — new | 68.5 % | 7.7 dB | 6.7 | 8.0 |
| new final set (28 pieces, clicks of a third record, measured once) — 1.18.0 | 70.9 % | 11.2 dB | 26.0 | 23.4 |
| new final set — new | 70.7 % | 11.1 dB | 23.2 | 20.6 |
| real groove of this third record over the same pieces — 1.18.0 | 79.8 % | 1.9 dB | 21.2 | – |
| real groove — new | 81.1 % | 2.1 dB | 20.0 | – |

Fewer mistakes, but hardly more clicks removed and a network 2.2 times larger: not clearly better, the weights of 1.18.0
stay. Detecting better
hardly changes the result any more; what is left depends on the repair.

## Music used (freely licensed, not stored here)

Soundtracks of free games: 0 A.D. (CC BY-SA 3.0), The Battle for Wesnoth (GPL v2+ / CC BY-SA 4.0), SuperTux
(CC BY-SA and GPL, see its music credits), and the example recordings of the librosa project (CC BY / CC0, see its
index). Since 1.18.0 (maximum quality and close look): also Mindustry and Shattered Pixel
Dungeon (GPL v3), Hedgewars (GPL v2), Veloren (GPL v3; the pieces under a non-commercial licence were left out) and Naev
(CC0, CC BY 3.0 / 4.0, CC BY-SA 3.0, GPL v2+; see its `SOUND_LICENSE.yaml`). For the trial of January 2027: also Zero-K (the CC0 tracks of D.700), Xonotic (GPL), Ancient Beast (CC BY-SA 4.0), Flare
(CC BY-SA 3.0), OpenHV (Tim Beek, CC BY 4.0), Tuxemon (the tracks of its `ATTRIBUTIONS.md`, CC BY / BY-SA / CC0), Lugaru
(CC BY-SA 3.0), two CC BY 3.0 tracks of Space Station 14, and the instruments of VSCO 2 Community Edition (CC0).
Plus MIDI pieces rendered with the TimGM6mb soundfont, and electronic music made by `music.py`.
18 % of the pieces were set aside: never used for training or tuning. None of the music of `bench/` was used.
The clicks added to it, and some obvious clicks used as examples for the evidence test, come from private records: only
the resulting weights are published.

The 1.18.0 networks were trained in several steps (each started from the previous one, first with 18 002 parameters, then
wider, then with the inputs that compare the two channels): about 9 hours in all on two processor cores. `train_nn.py`
with `--init` does each step.

Architecture: van den Oord et al., "WaveNet" (2016); Bai, Kolter & Koltun, "An empirical evaluation of generic
convolutional and recurrent networks for sequence modeling" (2018).
