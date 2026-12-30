# Training of the three small detectors

Nothing here is needed to build or use vinylclean: the weights are already in `core/`.

| weights | used by | what it does |
|---|---|---|
| `core/nn_weights.h` | maximum quality (computer) | dilated convolutional network, 18 002 parameters: probability and strength of a defect, for each sample |
| `core/quick_weights.h` | real time (Raspberry Pi too) | 12 hidden units: second opinion on each detected event |
| `core/evidence_weights.h` | maximum protection, and maximum quality | 32 hidden units: "certainly a defect of the disc?" |

They only **detect**. The repair is always done by the autoregressive models. No library: the inference is a few
lines of C++ (`core/nndetect.cpp`, `core/declick.cpp`, `core/evidence.cpp`).

```bash
pip install numpy scipy soundfile torch
cmake -S . -B build-dev -DCMAKE_CXX_FLAGS="-DVC_DEV -march=native" && cmake --build build-dev --target vc-file
python3 bench/train/music.py WORK --songs DIR [DIR ...]          # excerpts of freely licensed music + synthetic + clipped
python3 bench/train/data.py WORK --bin build-dev/vc-file --lib CLICKS.npz
python3 bench/train/train_nn.py WORK --minutes 150 --out core/nn_weights.h
python3 bench/train/train_events.py WORK --quick core/quick_weights.h --evidence core/evidence_weights.h
```

`CLICKS.npz` comes from `bench/defects.py` (clicks of the silent grooves of your own records, never published here).

## Music used (freely licensed, not stored here)

Soundtracks of free games: 0 A.D. (CC BY-SA 3.0), The Battle for Wesnoth (GPL v2+ / CC BY-SA 4.0), SuperTux
(CC BY-SA and GPL, see its music credits), and the example recordings of the librosa project (CC BY / CC0, see its
index). Plus MIDI pieces rendered with the TimGM6mb soundfont, and electronic music made by `music.py`.
18 % of the pieces were set aside: never used for training or tuning. None of the music of `bench/` was used.
The clicks added to it, and some obvious clicks used as examples for the evidence test, come from private records: only
the resulting weights are published.

Architecture: van den Oord et al., "WaveNet" (2016); Bai, Kolter & Koltun, "An empirical evaluation of generic
convolutional and recurrent networks for sequence modeling" (2018).
