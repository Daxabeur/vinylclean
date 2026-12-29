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

## 1.16.0, sensitivity 3

| | clicks removed | crackle | worse/min | false/min |
|---|---|---|---|---|
| tune, 48 kHz — 1.15.0 | 33.6 % | 4.4 dB | 7.0 | 8.4 |
| tune, 48 kHz — 1.16.0 real time | 40.4 % | 5.2 dB | 6.8 | 6.6 |
| tune, 48 kHz — 1.16.0 maximum quality | 58.2 % | 7.8 dB | 6.3 | 8.9 |
| check, 44.1/48 kHz — 1.15.0 | 36.2 % | 4.1 dB | 33.4 | 30.4 |
| check, 44.1/48 kHz — 1.16.0 real time | 40.2 % | 4.9 dB | 29.4 | 25.8 |
| check, 44.1/48 kHz — 1.16.0 maximum quality | 50.3 % | 5.5 dB | 31.3 | 28.7 |
| check, 96 kHz — 1.15.0 | 37.9 % | 4.0 dB | 47.6 | 47.9 |
| check, 96 kHz — 1.16.0 real time | 42.7 % | 4.5 dB | 44.0 | 44.5 |
| check, 96 kHz — 1.16.0 maximum quality | 53.1 % | 5.5 dB | 56.6 | 59.2 |

Known weak points:

- Gains are small on electronic music, metal and percussion.
- On one real electronic piece of the check set, maximum quality reduces crackle less than real time (2.6 dB
  against 5.1 dB).
- The 96 kHz files of the bench are resampled and have nothing above 24 kHz; this favours false detections. With
  −72 dBFS noise added (like a real groove) they almost disappear.
