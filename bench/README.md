# Measurement bench

Synthetic music (generated MIDI rendered with a free soundfont), damage added to it, and scores against the clean
original. No recording and no click library is stored in the repository.

```bash
apt-get install fluidsynth fluid-soundfont-gm
pip install numpy scipy soundfile
python3 bench/make_music.py /tmp/music                                  # --extra DIR: also freely licensed WAV files
python3 bench/defects.py /tmp/clicks.npz my_record1.wav my_record2.wav  # your own clicks, from silent grooves (48 kHz)
python3 bench/run.py --bin build/vc-file --music /tmp/music --lib /tmp/clicks.npz --args "--sens 3"
python3 bench/run.py ... --args "--sens 3 --quality max"
```

- **tune** set: used while developing. **check** set: other notes and instruments (and real music), only to verify.
  Use different records for the click library of each set.
- **clicks removed**: an audible click is no longer audible (error below a simple per-band masking threshold).
- **crackle**: reduction of the error energy above 500 Hz, dense crackle (250 per second).
- **worse/min**: spots where the output is clearly worse than the damaged input. **false/min**: audible changes of
  clean music.

Maximum protection has its own test (`--match` chooses the files by the start of their name):

```bash
python3 bench/strict.py --bin build/vc-file --music /tmp/music --lib /tmp/clicks.npz --args "--sens 5 --protect 2"
```

It checks that clean music goes through bit for bit, and that on damaged music nothing changes further than 0.25 ms
from a defect that was added. The same two checks, on built-in instruments, are in `tests/test_strict.cpp`.

## 1.17.0, sensitivity 3

| | clicks removed | crackle | worse/min | false/min |
|---|---|---|---|---|
| tune, 48 kHz — 1.15.0 | 33.6 % | 4.4 dB | 7.0 | 8.4 |
| tune, 48 kHz — 1.16.0 real time | 40.4 % | 5.2 dB | 6.8 | 6.6 |
| tune, 48 kHz — **1.17.0 real time** | 44.7 % | 5.9 dB | 6.1 | 4.2 |
| tune, 48 kHz — 1.16.0 maximum quality | 58.2 % | 8.2 dB | 5.9 | 7.5 |
| tune, 48 kHz — **1.17.0 maximum quality** | 68.7 % | 10.2 dB | 6.8 | 4.7 |
| check, 44.1/48 kHz — 1.15.0 | 36.2 % | 4.1 dB | 33.4 | 30.4 |
| check, 44.1/48 kHz — 1.16.0 real time | 40.2 % | 4.9 dB | 29.4 | 25.8 |
| check, 44.1/48 kHz — **1.17.0 real time** | 45.5 % | 5.2 dB | 33.3 | 29.3 |
| check, 44.1/48 kHz — 1.16.0 maximum quality | 49.5 % | 6.0 dB | 28.1 | 24.3 |
| check, 44.1/48 kHz — **1.17.0 maximum quality** | 58.1 % | 7.2 dB | 14.5 | 14.4 |
| check, 96 kHz — 1.16.0 real time | 42.7 % | 4.5 dB | 44.0 | 44.5 |
| check, 96 kHz — **1.17.0 real time** | 44.5 % | 5.1 dB | 24.8 | 27.3 |
| check, 96 kHz — 1.16.0 maximum quality | 53.1 % | 5.5 dB | 56.6 | 59.2 |
| check, 96 kHz — **1.17.0 maximum quality** | 52.5 % | 6.1 dB | 13.9 | 12.5 |

(The 1.16.0 maximum quality rows at 44.1 and 48 kHz were measured again with the published version.)

Check set by style, 44.1 and 48 kHz together (clicks removed % / crackle reduced dB):

| style | 1.16.0 real time | 1.17.0 real time | 1.16.0 max. quality | 1.17.0 max. quality |
|---|---|---|---|---|
| acoustic | 64 / 5.8 | 67 / 6.0 | 85 / 8.1 | 91 / 8.8 |
| brass | 50 / 6.2 | 53 / 7.3 | 75 / 9.2 | 78 / 10.2 |
| electro | 29 / 4.1 | 39 / 4.5 | 30 / 5.0 | 38 / 6.2 |
| harpsi | 43 / 3.0 | 45 / 3.1 | 70 / 4.3 | 68 / 5.2 |
| metal | 20 / 3.2 | 30 / 3.5 | 26 / 3.5 | 40 / 4.3 |
| percussion | 21 / 2.9 | 30 / 3.6 | 23 / 2.8 | 35 / 4.2 |
| quiet | 63 / 7.0 | 65 / 7.2 | 70 / 8.2 | 78 / 9.2 |
| realelectro | 56 / 5.4 | 59 / 5.2 | 48 / 3.6 | 64 / 6.8 |
| realguitar | 32 / 5.8 | 40 / 6.0 | 32 / 7.4 | 67 / 9.0 |
| realsong | 30 / 7.0 | 38 / 7.2 | 31 / 7.8 | 40 / 9.4 |
| realsynth | 7 / 0.5 | 7 / 0.5 | 29 / 1.9 | 11 / 1.1 |
| realvoice | 47 / 5.5 | 51 / 5.8 | 49 / 6.0 | 57 / 7.3 |
| voice | 41 / 7.4 | 48 / 7.6 | 44 / 10.0 | 56 / 11.2 |

Maximum protection, music never used for training or tuning (every float sample is
compared):

| | clean music: places changed | damaged music: places changed outside the defects | added defects reduced by |
|---|---|---|---|
| 1.16.0 real time, sensitivity 3 | 45 /min | 2721 /min | 5.1 dB |
| **1.17.0** real time, sensitivity 5 | **0** in 22 min (and 0 in 82 min of whole tracks) | 0.04 /min | 1.3 dB |
| **1.17.0** maximum quality, sensitivity 5 | **0** in 22 min | 0.49 /min, below −50 dBFS, 96 kHz files only | 1.5 dB |

Known weak points:

- Electronic music, metal, percussion and a very pure synthesizer: gains are smaller; on that synthesizer, maximum
  quality is below 1.16.0 (11 % of the clicks against 29 %).
- Most false detections come from one song that is heavily clipped (its cut-off peaks look like defects); real time also
  has more of them than 1.16.0 on the plucked guitar of the check set.
- The 96 kHz files of the bench are resampled and have nothing above 24 kHz.
