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

## Advice of Studio (1.21.0)

Is the strength advised by "Analyse my record" the right one? Simulated records, whose clean version is known:

```bash
python3 bench/advice/simulate.py --bin build/vc-file --music music.txt --lib clicks.npz --groove groove.npz --out runs
# bench/advice/measure.cpp → libmeasure.so: the command is at its top
python3 bench/advice/fit.py --runs runs --measure ./libmeasure.so --write studio/analyse_weights.h
```

Truth, for each record and strength: audible defects left, plus places damaged (an error that was not there, audible, 6 dB
above what it was), per minute. Clear error: at least 6 more per minute than the best strength, and 10 % of the defects of the record. Each record is
judged by models fitted without it (10 groups, made in 20 ways).

| 192 records | clear errors | too many per minute |
|---|---|---|
| **advice** | **13 %** (11 to 15) | **28** |
| always 1 / 2 / 3 | 59 / 44 / 23 % | 146 / 72 / 74 |
| always 4 / 5 | 20 / 23 % | 91 / 115 |

- High confidence (46 % of the records): 8 % of errors; the others: 18 %.
- Risk for the music: said low, right 95 %; said high, right 88 %; in 37 % of the cases it is not known, and said so.
- The method was chosen on the first 105 records. On the 81 others, never looked at before, fitted on the 105: 11 % of clear
  errors (always 3: 26 %, always 4: 19 %). Six more records came after; the weights published are
  fitted on the 192.
- The errors are more often too gentle than too strong (three out of four).
- Maximum protection was better than the five strengths on 1 record out of 33: it is advised only when music seems in danger even
  at strength 1.
- Many pieces come from the same games. With each game kept whole in one group: 14 % of clear errors, 34 too many per minute, 10 % with a high
  confidence. The clicks of the simulated records were also among those used to train the detector; the music was not.
- The 95 % interval of the repairs per minute held the truth 91 to 95 times out of 100 in a simulated draw of excerpts.
- Limits: mostly music of free games, three to five excerpts of 6 s per record (the program uses 12 to 24), one masking model. The confidence also
  depends on the agreement between the excerpts, which the bench does not measure.
- Mono recordings (both channels the same): the measures that compare the channels are left out. On 28 of these records made mono, 5 clear
  errors; the confidence is never said high.

## 1.18.0, sensitivity 3

| | clicks removed | crackle | worse/min | false/min |
|---|---|---|---|---|
| tune, 48 kHz — 1.17.0 real time | 44.7 % | 5.9 dB | 6.1 | 4.2 |
| tune, 48 kHz — **1.18.0 real time** | 48.7 % | 7.4 dB | 3.8 | 4.7 |
| tune, 48 kHz — 1.17.0 maximum quality | 68.7 % | 10.2 dB | 6.8 | 4.7 |
| tune, 48 kHz — **1.18.0 maximum quality** | 75.4 % | 11.6 dB | 6.6 | 6.6 |
| check, 44.1/48 kHz — 1.17.0 real time | 45.5 % | 5.2 dB | 33.3 | 29.3 |
| check, 44.1/48 kHz — **1.18.0 real time** | 50.2 % | 6.1 dB | 20.8 | 26.8 |
| check, 44.1/48 kHz — 1.17.0 maximum quality | 58.1 % | 7.2 dB | 14.5 | 14.4 |
| check, 44.1/48 kHz — **1.18.0 maximum quality** | 67.4 % | 7.8 dB | 9.9 | 11.3 |
| check, 96 kHz — 1.17.0 real time | 44.5 % | 5.1 dB | 24.8 | 27.3 |
| check, 96 kHz — **1.18.0 real time** | 45.2 % | 5.5 dB | 13.6 | 17.6 |
| check, 96 kHz — 1.17.0 maximum quality | 52.5 % | 6.1 dB | 13.9 | 12.5 |
| check, 96 kHz — **1.18.0 maximum quality** | 63.3 % | 6.8 dB | 6.0 | 6.0 |
| **final** — 1.17.0 real time | 44.2 % | 6.7 dB | 57.3 | 47.3 |
| **final** — **1.18.0 real time** | 52.9 % | 7.8 dB | 23.0 | 15.6 |
| **final** — 1.17.0 maximum quality | 61.5 % | 9.3 dB | 13.3 | 9.0 |
| **final** — **1.18.0 maximum quality** | 72.0 % | 10.5 dB | 10.7 | 8.4 |

The **final** set (20 pieces: another soundfont, other scores, other games, three synthesizers, 131 real clicks never
used before, but from the same record as some of the training clicks) was prepared before the work on 1.18.0 and measured once, at the end. The check set was measured several times
during the work (never used to choose a setting).

Final set, clicks removed % / crackle reduced dB:

| piece | 1.17.0 real time | 1.18.0 real time | 1.17.0 max. quality | 1.18.0 max. quality |
|---|---|---|---|---|
| acoustic | 52 / 8.1 | 67 / 9.7 | 86 / 13.0 | 89 / 16.0 |
| brass | 48 / 9.8 | 50 / 11.4 | 70 / 13.4 | 78 / 14.9 |
| electro | 32 / 6.3 | 42 / 7.2 | 35 / 7.5 | 59 / 9.1 |
| harpsi | 58 / 8.2 | 64 / 9.2 | 73 / 7.9 | 75 / 7.6 |
| metal | 26 / 3.6 | 30 / 4.2 | 31 / 4.6 | 59 / 6.7 |
| percussion | 30 / 4.9 | 31 / 4.8 | 35 / 5.7 | 42 / 7.4 |
| pluck | 66 / 7.2 | 79 / 8.7 | 89 / 10.0 | 95 / 10.8 |
| quiet | 41 / 8.5 | 57 / 10.3 | 73 / 12.6 | 80 / 13.0 |
| game music A | 44 / 7.8 | 52 / 9.1 | 69 / 11.0 | 68 / 11.3 |
| game music B1 | 35 / 10.9 | 53 / 12.1 | 49 / 13.1 | 73 / 15.5 |
| game music B2 | 48 / 11.3 | 62 / 12.5 | 64 / 14.9 | 80 / 15.6 |
| game music B3 | 48 / 9.3 | 53 / 10.3 | 66 / 11.0 | 70 / 12.1 |
| game music C1 | 50 / 8.8 | 66 / 8.9 | 69 / 11.6 | 73 / 11.9 |
| game music C2 | 55 / 6.4 | 64 / 7.1 | 79 / 8.3 | 85 / 9.4 |
| game music C3 | 36 / 5.3 | 46 / 6.5 | 36 / 6.4 | 67 / 8.6 |
| game music C4 | 47 / 9.3 | 60 / 10.8 | 63 / 12.1 | 90 / 15.2 |
| synthesizer 1 | 40 / 3.7 | 36 / 3.3 | 49 / 5.3 | 58 / 5.5 |
| synthesizer 2 | 5 / -1.7 | 3 / -0.4 | 13 / 1.2 | 26 / 1.9 |
| synthesizer 3 | 28 / -2.9 | 36 / -0.2 | 62 / 5.2 | 68 / 6.1 |
| voice | 52 / 8.4 | 58 / 9.6 | 63 / 11.9 | 65 / 12.1 |

Check set by style, 44.1 and 48 kHz together (clicks removed % / crackle reduced dB):

| style | 1.17.0 real time | 1.18.0 real time | 1.17.0 max. quality | 1.18.0 max. quality |
|---|---|---|---|---|
| acoustic | 67 / 6.0 | 76 / 7.2 | 91 / 8.8 | 94 / 9.1 |
| brass | 53 / 7.3 | 56 / 9.1 | 78 / 10.2 | 83 / 11.0 |
| electro | 39 / 4.4 | 40 / 4.8 | 38 / 6.2 | 49 / 7.1 |
| harpsi | 45 / 3.1 | 55 / 3.9 | 68 / 5.2 | 82 / 6.6 |
| metal | 30 / 3.5 | 35 / 4.1 | 40 / 4.4 | 49 / 4.8 |
| percussion | 30 / 3.6 | 37 / 4.0 | 35 / 4.2 | 50 / 4.9 |
| quiet | 65 / 7.3 | 68 / 8.5 | 78 / 9.2 | 79 / 9.4 |
| realelectro | 59 / 5.2 | 64 / 6.8 | 64 / 6.8 | 74 / 8.4 |
| realguitar | 40 / 6.1 | 42 / 6.7 | 67 / 9.0 | 74 / 9.1 |
| realsong | 38 / 7.3 | 42 / 8.1 | 40 / 9.5 | 51 / 9.6 |
| realsynth | 7 / 0.5 | 6 / 0.5 | 11 / 1.2 | 11 / 1.7 |
| realvoice | 51 / 5.7 | 53 / 6.1 | 57 / 7.4 | 76 / 8.7 |
| voice | 48 / 7.6 | 56 / 9.2 | 56 / 11.2 | 82 / 10.8 |

Maximum protection, sensitivity 5, music never used for training or tuning (every float sample is compared):

| | clean music: places changed | damaged music: places changed outside the defects | added defects reduced by |
|---|---|---|---|
| 1.17.0 real time | 0 in 22 min, 0 in 82 min of whole tracks | 0.04 /min | 1.3 dB |
| **1.18.0** real time | **0** in 22 min, **0** in 82 min of whole tracks | **0** | 1.3 dB |
| 1.17.0 maximum quality | 0 in 22 min | 0.49 /min (96 kHz files) | 1.5 dB |
| **1.18.0** maximum quality | **0** in 22 min | **0** | 1.3 dB |

Known weak points:

- A very pure synthesizer (realsynth): still almost nothing gained; 1.16.0 removed 29 % of its clicks in maximum quality.
- Harpsichord in maximum quality: more false detections than 1.17.0 on the piece of the final set (60 against 30 per
  minute; none on the two of the check set).
- Real time, very loud and abrupt clicks: the largest error left can be bigger than in 1.17.0, although it is smaller on
  average.
- Electronic music, metal, percussion: better, but still the smallest gains.
- Most false detections come from one song that is heavily clipped (its cut-off peaks look like defects).
- The 96 kHz files of the bench are resampled and have nothing above 24 kHz.
- The evidence test (maximum protection; small weight in maximum quality) dates from 1.17.0 and was trained with a few
  obvious clicks of the record that also gives the 27 clicks of the check library. The other networks never saw it.
