> **Disclaimer:** this project was made 100 % by Claude (Anthropic's AI). I only brought the ideas to build.

# vinylclean — real-time vinyl cleaning on a Raspberry Pi

*[Version française : README.fr.md](README.fr.md)*

vinylclean removes clicks and crackles from your records **while you listen**, on a Raspberry Pi placed
between the turntable and the amplifier. It is controlled from a web page on your phone or on a touchscreen.

```
Turntable → (phono preamp) → USB sound card → Pi: vc-live → sound card output → amplifier
                                                  ↑ control page: phone, computer or touchscreen
```

**Features**

- **Declick** (large clicks) and **decrackle** (small, dense crackles), sensitivity **0 to 5** with a single slider
  (separate settings available). In **Auto** mode, the setting suited to the record is applied by itself.
- **Music protection** (none / normal / maximum): drum hits, plucked notes and periodic sounds are left alone.
- **Fine repair**: a click is added to the music, so only the part where it dominates is replaced; at its start, in its
  decaying tail and in the bands where the music is louder, the original is kept.
- **Linked stereo channels**: a click on one side only is easier to recognize, and long clicks are rebuilt with
  help from the other channel.
- **Built-in phono preamp** (digital RIAA correction within ±0.012 dB) for a turntable connected without a preamp.
- **Recording** of your records (raw or cleaned sound) in **FLAC or WAV**, 16 / 24 bits or 32-bit float, at the
  sample rate of your choice, with download and delete buttons. **Automatic mode**: one file per side, started when
  the stylus is dropped and saved when the arm is raised. **USB key** (Pi): copy the recordings onto it, or record
  straight onto it.
- **End-of-side anti-distortion**: enter your tonearm length, alignment (Stevenson, Baerwald, Löfgren B or custom)
  and stylus type; the software computes and removes the playback distortion.
- **Levels**: meters with peak hold and latched clipping, level advice, L/R balance, stereo / mono / phase check,
  background noise between tracks, and the **dynamics of the side** (DR, peak / loudness, loudness) measured on the
  original sound: how "loud" was this record mastered?
- **Two different sound cards** (input on one, output on another): the drift of their clocks is corrected.
- **One core per channel**: the two channels are processed in parallel (same sound, about 1.7× less time per period).
- **Bilingual control page** (English / French), synchronized across all open screens.
- **Desktop version** for Windows (.exe) and Linux (AppImage), with **file cleaning** (WAV / FLAC): one file, several
  files or a whole folder at once, and a **Maximum quality** mode (slower, not real time).
- **VinylClean Studio** for Windows and Linux: see the sound, repair by hand, place the tracks, write the `.cue` and
  export the album.

Original work ("clean-room"): no code from any commercial restoration software was used, decompiled or imitated.
Only published methods are used; the sources are listed at the end of this document.

---

## The tools

| Tool | Purpose |
|---|---|
| `vc-live` | Real-time listening + control page on `http://<pi-name>.local:8080`. |
| `vc-file` | Same processing applied to a WAV file. |
| `vc-bench` | CPU load on **your** Pi (sensitivities 0, 1, 3 and 5). |
| `vc-tests`, `vc-tests-crackle`, `vc-tests-loudness`, `vc-tests-rec`, `vc-tests-riaa`, `vc-tests-antidist`, `vc-tests-side`, `vc-tests-drift`, `vc-tests-check` | Automatic tests. |

---

## Hardware

- **Raspberry Pi 3B+** or newer (64-bit Raspberry Pi OS recommended). A Pi 4 or 5 has more headroom.
- A **USB sound card** with a stereo line input and output (or an input/output HAT).
- A **phono preamp**, or the built-in digital one (see below) if your cartridge is a moving-magnet (MM) type.

---

## Installation on the Pi

On the Pi (in a terminal or over SSH):

```bash
sudo apt-get update && sudo apt-get install -y git
git clone https://github.com/Daxabeur/vinylclean.git
cd vinylclean
./scripts/install.sh --service
```

The script builds and installs the tools, then starts the cleaning **automatically at every boot**.
At the end it prints the address of the control page. It works on any Raspberry Pi without settings: the sound card
is **chosen automatically** (the first card with an input and an output, a USB card first; on a Pi 4 / 5, card 0 is the
headphone output), and chosen again if it moves (other USB port, other number after a reboot). You can still choose
another one in "Sound card and quality".

The automatic tests are not run any more at installation (10 to 30 minutes on a Pi): `./scripts/install.sh --service
--tests` runs them. A quick **Check** is in the page instead (Advanced → System, see below).

**Update** to a new version:

```bash
cd ~/vinylclean
git pull
./scripts/install.sh --service
```

From 1.15.0 the page can do it by itself: **Advanced → System → Update**. Install 1.15.0 once with the commands
above; the following versions then need no command.

Then open **http://\<pi-name\>.local:8080** on your phone (same Wi-Fi network), for example
`http://raspberrypi.local:8080`. If it does not open, use the numeric address printed by the script
(`hostname -I` on the Pi). Tip: "Add to home screen" turns the page into an app icon.

If the `.local` name does not open on your computer, use the numeric address; giving the Pi a fixed address in your
router (static DHCP lease) keeps it from changing.

Only one program can use the sound card at a time: stop any other audio software using it first.

**Network**: the control page has no password: anyone on your network can use it. Do not open its port to the
Internet. Commands sent by another web site open in your browser are refused.

### System buttons and check (Advanced → System)

- **Restart the sound**: the sound card is closed and opened again with the same settings, when the sound stopped
  (what "Apply" in "Sound card and quality" did). The program now also does it **by itself** when no sound has been
  processed for 5 s, or when the output of the card stays stopped for 5 s; the check shows how many times.
- **At start-up**, the card is also reopened by itself 10 s and 30 s after it was first opened (some USB cards run but
  stay silent until then). A very short cut at those two moments is normal.
  During a recording, this waits until the recording is finished.
- **Settings** are saved by themselves about 2 s after a change and found again at the next start, even if the Pi was
  simply unplugged (no button to press).
- **Restart the Pi** / **Shut down the Pi** (two taps to confirm): a recording in progress is saved first. After a
  shutdown, wait until the green light of the Pi stops blinking before unplugging it.
- **Update**: "Check for updates" looks for the latest **published** version on GitHub; "Install" (two taps)
  downloads it, builds it on the Pi and installs it — several minutes, longer on a Pi 3; small sound dropouts are
  possible and the Pi must not be unplugged. The program then restarts by itself (after the recording, if one was
  started meanwhile). Internet is needed. If it fails: `cat /run/vinylclean-update/log`.
- **Check**: in 10 to 30 s, without disturbing the sound — the Pi (model, memory), the **power supply** (under-voltage
  and throttling since start-up: the first cause of skipping sound on a Pi 4), the temperature, the sound card
  (format, dropouts, automatic restarts), the live load, a **speed test with your settings** (and whether 96 kHz would
  fit), a **self-test of the cleaning** (always the same synthetic test: the same result on every machine, otherwise
  the program is damaged), the free space, the USB key and the helpers.
- How: the Restart / Shut down buttons go through a small helper (`/usr/local/lib/vinylclean/vc-power`) that the user
  of the service may run through sudo, and nothing else (installed by `install.sh`, like the one of the USB key).
  The update has its own (`vc-update`): it only installs a published version of this repository, downloaded into a
  folder that only the system can write.

Measure the CPU load in detail on your Pi (stop the service first: `sudo systemctl stop vinylclean-live`):

```bash
vc-bench --rate 48000 --seconds 10
```

---

## The control page

- **Listening**: Original (no processing) / Removed (what is taken out) / Cleaned.
- **Phono preamp**: External / Built-in (RIAA), phono gain, rumble filter.
- **Sensitivity**: clicks and crackles 0 to 5, music protection.
- **Levels** (foldable): meters with peak hold and latched clipping, level advice, balance, stereo / mono, background
  noise, dynamics of the side (DR, peak / loudness, loudness).
- **Recording**: **Manual / Automatic** (one file per side), base of the names (letters A, B…), **raw or cleaned** sound, **FLAC or WAV**, bits, sample rate, record / stop. While
  recording, a red **● REC** badge with the time stays in the top bar (tap it to go to the recording card).
- **My recordings**: one line per recording (format, duration, size, date) with ⬇ download and 🗑 delete (two taps);
  beyond 6 recordings, "Show the other recordings".
- **Anti-distortion**: turntable and cartridge settings, tracking-error graph.
- **Advanced settings**: separate declick / decrackle sensitivities, fine intensities, maximum click length,
  fine / full repair, linked / separate channels.
- **Sound card and quality**: input, output and sample rate among what the cards really accept, with the
  estimated load. Changing the card or the rate cuts the sound for about 1 second; if the new configuration
  fails, the previous one is restored automatically.
- **EN / FR** button in the top bar (the choice is remembered by the browser).
- **Help** card (at the bottom, foldable): what each setting does. The explanations are no longer under the
  settings, so the cards stay short; the small **?** next to a title opens the Help card at the right paragraph.
- The top bar (connection, REC, card format) stays visible while scrolling.
- **⇅ Arrange** button in the top bar: every card folds to its title with **▲ ▼** arrows; move the cards you use most
  to the top. On a computer the page has two columns: ▲ on the first card of the right column moves it to the end of the
  left one (and ▼ the other way). The order is saved by the program: the same on every screen. "Default order" puts
  everything back.

All open screens stay **synchronized**. From the page, only real sound cards (`hw:…`) can be chosen; other ALSA
devices are for the command line. Settings are saved in `~/.config/vinylclean/settings.json` and
reloaded at startup.

The page is read from disk every time it is opened: you can edit `/usr/local/share/vinylclean/index.html`
and simply reload the page. `sudo cmake --install build --prefix /usr/local` restores the original.

**Quality**: always the best native format of the card (24 or 32 bits), with no conversion and no resampling.
Outside the repaired clicks, the signal comes out bit-identical. Rates: 44.1 / 48 / 88.2 / 96 kHz, and
176.4 / 192 kHz if the card accepts them. On a Pi 3B+, **48 kHz is recommended**.

---

## Settings

### Sensitivity 0 to 5

The **Clicks and crackles** slider sets the declicker and the decrackler together. To set them separately:
**Advanced settings** (the main slider then shows "custom").

| Sensitivity | Meaning |
|---|---|
| **0** | Off. |
| **1** | Very light: only obvious clicks. |
| **2** | Light. |
| **3** | Medium (default). |
| **4** | Strong. |
| **5** | Very strong: also removes tiny ticks, at the risk of touching very dense music (distorted guitars). |

**Auto**: the **Auto** button next to 5 lets the program choose the setting suited to the record by itself, from the number of clicks per second found (about:
almost none → 2, a few → 3, many → 4, a very worn record → 5), even with the page closed
(it starts at 3, or keeps the current setting, then adjusts after 45 s of music, and again if the record changes). It
stays gentle on purpose: 5 also touches very dense music a little more, so it is chosen only for very worn records
(more than about 20 clicks per second at setting 3). Next to a threshold the setting does not move. Pressing a number
goes back to manual; the choice is remembered.

### Music protection

| Protection | Meaning |
|---|---|
| **None** | Also repairs on drum hits and notes; on a sharp attack, only the treble (> 3 kHz) is softened. A perfectly periodic synth sound stays protected. Removes the most large clicks. |
| **Normal** (default) | Raises the threshold on attacks and protects periodic sounds. |
| **Maximum** | Repairs only what is **certainly** a defect of the disc. In doubt, nothing is touched: the rest of the sound goes through bit for bit, so many clicks and most of the crackle remain. |

### Advanced settings

- **Declick and decrackle intensity** (0 to 10, in half steps): sensitivities 1 to 5 are precise positions of
  these sliders (declick 2.5 / 4.5 / 6 / 7 / 8; decrackle 2.5 / 4.5 / 6.5 / 7 / 8).
- **Maximum click length** (0.5 to 5 ms, default 2.5 ms).
- **Repair**: Fine (default) or Full.
- **Stereo**: Linked channels (default) or Separate channels.

### Levels

The **Levels** card can be folded (its title then shows the advice only).

- **Meters** with zones (green, then orange above −12 dB, red near 0 dB), marks at −12 and −6 dB, and a **peak hold**
  that stays 2 seconds. A clip (0 dBFS) shows "CLIP" and a red message that **stays until you tap it**.
- **Advice** in plain words from the last 20 seconds: good level, input too weak / too loud (sound card gain), or phono
  gain to change when the built-in preamp is used.
- **Record information** (measured on the turntable signal):
  - **Balance L / R** over the last 30 s of music ("centered", or which side is louder; orange above 2 dB: cartridge
    or cable to check);
  - **Stereo / mono**: Mono, Stereo, Wide stereo, or **Phase?** when the channels are opposed (a cable or the cartridge
    wired backwards on one side);
  - **Background noise**: the quietest moment between two tracks (state of the record);
- **Dynamics of the side** — measured on the **original** sound (turntable after the phono preamp, before any
  cleaning), from the stylus drop to now, for the "loudness war" question:
  - **DR**: the published "DR" method (3 s blocks; second highest peak against the RMS of the loudest 20 % of the
    blocks). **DR 14 and more**: very dynamic (green); **8 to 13**: usual; **7 and less**: strongly compressed (red).
  - **Peak / loudness** (PLR): highest peak minus the integrated loudness.
  - **Loudness** (LUFS): integrated loudness ITU-R BS.1770 (silences between tracks are gated out).
  - Duration since the stylus drop. A **new side** starts by itself when the stylus is dropped after 6 s with the arm
    raised: no surface noise in the treble any more (the hum of a raised arm, even loud, is ignored). Also with the
    **New side** button, or with "I am dropping the stylus" (anti-distortion). The label under the duration says "arm
    raised" when it is detected. DR is shown after 12 s of music. The measurement also starts again when you change
    the phono preamp (External / Built-in) or its gain: before and after would be two different signals mixed.
  - **Previous sides**: every side of at least one minute is kept (newest first, up to 50): DR, loudness, peak /
    loudness, duration, date, and the name of the recording made during it. Handy to compare the mastering of your
    records. The list is kept by the program (file `sides.txt` next to the settings), can be downloaded as a table
    (**CSV**, for a spreadsheet) and cleared. A recording made during a side shows its DR in "My recordings".
  - When the side measurement sees the stylus dropped by itself, the anti-distortion (automatic position) starts
    again from the edge of the record too: its own detection could be fooled by the hum of a raised arm.
  - Clicks are part of the original sound: they can raise the peaks a little (DR uses the second highest peak to
    limit this). Checked against the DR and BS.1770 meters of FFmpeg on real records (±0.4 dB).

---

## Built-in phono preamp (turntable without a preamp)

A turntable does not output a "normal" sound: when a record is cut, the bass is lowered and the treble raised
(**RIAA** curve). A phono preamp does the opposite. If you do not have one, vinylclean can do it.

**Connection**
- Use the **line input** of the sound card (instrument mode off, no 48 V phantom power — never with a turntable).
- Screw the turntable's ground wire to a metal part (sound card or amplifier). If there is hum, try another point.
- **MM** cartridges (moving magnet, most cartridges, about 3 to 7 mV) work well. **MC** cartridges (moving coil,
  0.2 to 0.5 mV) give too little signal for a line input: they need a preamp or a step-up transformer.

**Setting**
1. Control page → **Phono preamp** → **Built-in**.
2. Raise the **sound card input gain** during a loud passage, without ever clipping. The RIAA correction then
   boosts the bass by almost 20 dB, so the input meters may look low: this is normal.
3. Set the **phono gain** so that the **output** reaches −12 to −6 dB on loud passages. If a "phono gain too high"
   warning appears, lower it.
4. **Rumble filter** (recommended): cuts below 15 Hz the rumble of the motor and of warped records, which the RIAA
   curve boosts (only −0.1 dB at 40 Hz).

**Quality**: official curve (IEC 60098, 3180 / 318 / 75 µs) reproduced within **±0.012 dB** at 44.1 kHz,
±0.004 dB at 48 kHz, less than 0.001 dB at 88.2 kHz and above (20 Hz – 20 kHz), checked by `vc-tests-riaa`.
Switching on/off or changing the gain is faded, with no thump. The correction is applied **before** the
declicker, and recordings contain the corrected sound. A good analog phono preamp remains better for **hiss**
(it amplifies before the conversion).

For a file recorded without a preamp: `vc-file raw.wav corrected.wav --riaa --phono-gain 20`.

---

## Recording your records

On the control page, **Recording** card:
1. Type the **base of the names** (for example "Artist - Album - Side").
2. **Record**, then **Stop** at the end of the side: the file is "Artist - Album - Side A". Record again: "… Side B",
   and so on (the first letter not used yet in the folder; the page shows the next name). A name typed with its letter
   ("… Side A") is kept while it is free.

Or let it work by itself: **Automatic** (one file per side). It is never on at start-up: choose it each time.
1. Choose **Automatic** and type the **base of the names** (for example "Artist - Album - Side").
2. Drop the stylus: the recording starts by itself when the groove comes. Raise the arm at the end of the side: after
   6 s without groove, the file is saved by itself ("Artist - Album - Side A"). Turn the record over, drop the stylus:
   "… Side B" starts. The letter is the first one not used yet in the folder.
- The detection is the one of the side measurement: the groove always brings a little noise in the treble, a raised
  arm does not (only hum). The level of a raised arm (the electronics alone) is learned when the program starts, arm
  raised: groove noise stays 10 to 20 dB above it, so **very quiet music or a long gap between two tracks does not cut
  the file**, even on a clean record (before 1.12, a quiet passage of 6 s could). After 30 s of near silence the side
  ends anyway. Changing the phono preamp or its gain makes the program learn that level again at the next raised arm.
- A "side" of a few seconds (record handled, arm moved over the record) is not kept: under 15 s, the file is deleted.
- The silence after the end of the side is not kept: the program needs 6 s to be sure the arm is raised, but those
  seconds are held in memory and dropped when the file is saved. About 1 s of silence remains at the end.
- A side already playing when you choose Automatic is not recorded by itself: press **Record** to record it anyway
  (same automatic name, saved when the arm is raised).

- **Sound to record**: **Raw** (the turntable sound without declick, with the RIAA correction if the built-in preamp
  is selected) or **Cleaned** (after declick, decrackle and anti-distortion, whatever listening mode you choose). The
  choice is shown next to the timer while recording.
- **File format**: **FLAC** (lossless, compressed) or **WAV** (uncompressed), with the title, date and a comment as tags.
- **Bits**: **Maximum** (default) = FLAC 24 bits or WAV **32-bit float**; or 32-bit float (WAV only), 24 bits, 16 bits.
  - Maximum really is the maximum: the sound card gives 24 bits, and the processing works in 32-bit float. FLAC
    24 bits keeps everything the card gives; WAV 32-bit float keeps every value exactly, even above 0 dBFS (built-in
    phono preamp with a lot of gain). A "32-bit integer" file would only add zeros.
  - 16 bits (CD quality): with TPDF dither, so that quiet passages are not distorted. A value already exact in 16 bits
    (16-bit card, raw sound) is kept as is.
- **Sample rate**: the rates your card accepts. The recording is made at the rate of the card (no conversion): choosing
  another rate changes the card's, so the speakers play at that rate too (about 1 s of silence, not during a
  recording).
- A WAV file is limited to 4 GB (about 1 h 30 at 96 kHz in 32-bit float): the recording then stops by itself. Its
  header is updated every 10 s: after a power cut, the file is still readable up to the last update.
- You can **listen and adjust the cleaning** while recording: the recording is not affected.
- Files are stored in `~/recordings` on the Pi. Nothing is ever overwritten (after "… Side Z": "(2)", "(3)"…). With an
  empty name: "Recording <date> <time>".
- **My recordings**: list with duration and size, **Download** and **Delete** (two taps to confirm), and the USB key
  (see below).
- Recording stops by itself if the disk is almost full, if the sound card stops, or if the card/rate is changed.

### USB key

Plug a USB key into the Pi (FAT32, exFAT, NTFS or ext4; nothing to do on the Pi: it is opened by itself in a few
seconds). The **My recordings** card then shows it, with its free space:
- **Copy everything onto the key**, or **→🔑** next to one recording: the files are copied into a `vinylclean` folder
  of the key, one after the other, at low priority (the sound is not disturbed). A file already on the key (same name,
  same size) is skipped; another file with the same name gets "(2)": nothing is ever overwritten. **Stop the copy**
  stops after cleaning up the file in progress.
- **Record to**: **SD card** or **USB key**. With the key chosen but missing, the recording goes onto the SD card all the
  same (never lost). The letters A, B… are chosen looking at both places. Pulling the key out during a recording onto it
  stops the recording (what was written is kept, up to the last seconds).
- The recordings of the key are in the list too, marked **USB** (download, delete).
- **Eject the key** before pulling it out: everything is written onto it, then the page says you can remove it. (Not
  possible while a recording or a copy uses it.)
- FAT32 keys cannot hold a file over 4 GB (a WAV of more than about 1 h 30 at 96 kHz): FLAC, exFAT or NTFS have no
  such limit in practice.
- How: Raspberry Pi OS Lite does not open USB keys by itself. `./scripts/install.sh` installs a small helper
  (`/usr/local/lib/vinylclean/vc-usb`, mount and eject of USB disks only) that the user of the service may run through
  sudo, and nothing else (`/etc/sudoers.d/vinylclean-usb`). On a Pi with a desktop that opens keys by itself, the key is
  used where the system opened it.

Get all the files at once from a computer:

```bash
scp "<user>@<pi-name>.local:~/recordings/*.{flac,wav}" .
```

---

## End-of-side anti-distortion

Towards the center of the record, the groove runs **2.5 times slower** than at the edge (21 cm/s against
52 cm/s on an LP): the undulations are tighter and the stylus follows them less well. Two causes, both computable:

1. **Stylus radius** (*tracing distortion*): a round stylus of radius ρ rolls on the groove and reads, to first
   order, the velocity `u + (ρ / v²)·u·du/dt` (v: groove speed). The finer the stylus (elliptical, Shibata,
   micro-line), the smaller this is.
2. **Tonearm tracking error** (pivoted arm): the stylus is not exactly tangent to the groove (angle φ). When it
   moves laterally by D, it reads the groove slightly early or late (D·tan φ / v). φ is computed **exactly** from
   the effective arm length and the two null points of the alignment: offset angle sin β = (r1 + r2) / 2L,
   pivot-to-spindle distance d = √(L² − r1·r2), overhang L − d, φ(r) = asin((L² + r² − d²) / 2Lr) − β.

The software recovers the groove velocity (inverse RIAA curve), computes these two terms and removes them at
twice the sample rate (no aliasing), then returns to normal sound.

**Setting** (page → "Anti-distortion" card)
1. **On**.
2. "My turntable and cartridge": **effective arm length** (from the manual), the **alignment** used to set the
   cartridge (Stevenson, Baerwald, Löfgren B, or your two null points), **stylus**, **record** format, **length of a
   side**. The page shows the corresponding overhang, offset angle and pivot-to-spindle distance (to compare with
   your turntable) and the tracking-error curve.
3. **Position**: automatic — press "I am dropping the stylus at the start of the side" (or let the software detect
   the drop: at least 5 s of silence with the arm raised, then music); the radius is estimated from the elapsed
   time. Or manual: enter the radius.
4. **Intensity**: 100 % by default.

**Measured** (`vc-tests-antidist`): the distortion is produced by an **exact physical simulation** (round stylus
rolling on the groove on a grid 32 times finer; exact reading position for the tracking error), independent of
the correction model. Two loud tones, end of side; 2nd and 3rd order distortion products relative to the tone:

| Case | Before | After |
|---|---|---|
| Conical stylus 15.2 µm, 61 mm, 2 × 5 cm/s | −13.6 dB | −24.7 dB |
| Elliptical 0.3 × 0.7, 61 mm, 2 × 5 cm/s | −19.1 dB | −42.9 dB |
| Fine elliptical 0.2 × 0.7 | −22.5 dB | −50.4 dB |
| Shibata | −21.1 dB | −47.9 dB |
| Micro-line | −27.7 dB | −55.5 dB |
| Elliptical 0.3 × 0.7, 65 mm, 2 × 2 cm/s | −27.7 dB | −61.7 dB |
| Tracking error 1.98° (Baerwald, edge), low + high tone | −38.2 dB | −75.9 dB |

**Limitations**
- The **real groove level** (cm/s) is not known to the software: it depends on the cartridge and the gains. It is
  **estimated**: loud passages of a record are cut at about 10 cm/s; the level of the loud passages since the start
  of the side is kept (a quiet passage is still treated as quiet); the correction is active after 20 s of music.
  If the estimate is 2 times too low or 1.5 times too high, the correction only removes about 6 dB; it would take an
  estimate more than 2 times too high to make the distortion worse. Hence the intensity setting.
- Safety: the correction is softly limited (equivalent to 8 cm/s), so a click missed by the declicker or a badly
  estimated level cannot create a pop.
- Stylus radii are usual manufacturer values; a worn stylus is "rounder" than a new one. The real profiles of Shibata
  and micro-line styli are more complex than a circle: the radius given is an approximation.
- Out of reach: **mistracking** (the stylus leaves the groove wall), groove wear, cutting defects.
- The automatic position assumes an evenly cut record from the edge to the center; in manual mode it is exact.
- Cost: about 0.7 % of a PC core (check the load shown on the page on your Pi).

---

## Stereo: both channels help each other

Most vinyl clicks touch **only one channel**, while a musical event is almost always present in both channels
(within ±1 ms, spaced microphones). vinylclean uses this:

- a candidate with **no "twin"** in the other channel gets a slightly lower threshold (never on an attack: an
  instrument panned to one side has no twin either);
- a candidate with a **clear twin** gets a slightly higher threshold (probably musical);
- **long clicks** (≥ 0.6 ms) are rebuilt with a cross predictor learned from the other channel, combined with the
  AR model by weighted least squares;
- on a **mono** record (identical channels), the stereo test turns itself off.
- a weakly detected event whose jumps are **the same in both channels** (a drum of the mix, or its copy) and whose
  repair would change the sound by more than the level of the music around is left as is (at sensitivity 5, drum hits
  of dense mixes used to be "repaired").

## Obvious big clicks

In a loud, dense passage the AR model predicts the music badly, so even a click 5 to 10 times higher than the music
only reaches a modest score: on a real record, about fifteen such obvious clicks (4 minutes, sensitivity 3) were left.
A second detector looks for them the way the ear does: a jump of the signal far above the jumps of the music around
(± 8 ms), a peak at least 5 times the level of the music, the music back to its level just after (not an attack), and
not the same jumps in the other channel. On that record, 13 of the 16 are now repaired; on the test benches it adds no
false detection on clean music.

Two clicks less than 10 ms apart used to hide each other (the second one made the first look like an attack); they are
now recognized and repaired together. In a burst of clicks (a long scratch), each click is repaired with the click just
after it already rebuilt, which makes the long scratches about 3 points cleaner on the test benches.

## Fine repair

A vinyl click is **added** to the music: under the click, the original still carries the music, buried. The plain
interpolation (LSAR) throws all the samples of the zone away and re-invents them; in dense music, over 1–2 ms, that
guess is only so-so. The fine repair (original work, in the spirit of the "noisy observation" models of Godsill &
Rayner) keeps what can be kept:

1. The zone is widened a little (0.3 ms before, 0.25 ms after) and interpolated a first time.
2. The click is estimated sample by sample (original − interpolation). In the widening zones it can only be the
   decaying continuation of the click found (exponential decay), so the interpolation error of the music is not taken
   for click.
3. New interpolation where each sample is pulled towards the original with a weight β·σ²/click²: where the click is
   strong, plain interpolation; where it is weak (its start, its tail), the original almost as is. Repeated 4 times.
   For long clicks, the estimate taken from the other channel is combined in the same way.
4. Decrackler only: a band safety net keeps the original in the bands where the music clearly dominates. For the
   declicker, this net and the decay of step 2 were removed in 1.16.0: on the bench they cancelled part of the good
   repairs.

On the test bench (synthetic music + real clicks, truth known), at sensitivity 3: about 18 % more audible clicks
fully removed, a little more crackle removed, and about two times fewer spots where the result is worse than the
input. The computing cost stays bounded per hop (guaranteed real time).

---

## Touchscreen

Official Raspberry Pi screen (DSI), or an HDMI screen with USB touch. After the installation above:

```bash
cd ~/vinylclean
./scripts/kiosk-install.sh
```

The screen shows the same page full screen, in two columns on an 800 × 480 screen. Lightweight browser "cog"
(WPE WebKit) inside "cage", no desktop; Chromium if cog is not available. The screen runs at low priority: it
cannot disturb the sound, which keeps its real-time priority.

- Remove the screen: `./scripts/kiosk-install.sh --remove` (the sound keeps running).
- Upside-down picture (official screen): add `display_lcd_rotate=2` or, with the KMS driver,
  `video=DSI-1:800x480@60,rotate=180` at the end of `/boot/firmware/cmdline.txt`, then reboot.

---

## Keyboard (if you run `vc-live` by hand over SSH)

Stop the service first: `sudo systemctl stop vinylclean-live`, then `vc-live`.

| Key | Effect |
|---|---|
| `3` / `1` / `2` | Cleaned / Original / Removed |
| `+` / `-` | sensitivity (declick and decrackle) |
| `c` / `v` | decrackle only |
| `p` | protection (none → normal → maximum) |
| `[` / `]` | maximum click length |
| `m` | fine / full repair |
| `s` | linked / separate channels |
| `r` | built-in phono preamp (RIAA) on / off |
| `d` | anti-distortion on / off |
| `n` | start of side (stylus dropped) |
| `q` | quit |

---

## Processing a file

```bash
arecord -D hw:0,0 -f S32_LE -r 48000 -c 2 -d 180 side.wav
vc-file side.wav side_s3.wav --sens 3
vc-file side.wav side_removed.wav --sens 3 --mode removed    # what is taken out
vc-file side.wav side_max.wav --sens 3 --quality max          # maximum quality (not real time)
vc-file side.wav side_ad.wav --antidist on --arm-length 222 --align stevenson --stylus elliptical   # whole side, from its start
```

The output is aligned with the input (latency compensated): both files can be compared in an audio editor.
`vc-file --help` lists all the options.

---

## Desktop version (Windows and Linux)

The same cleaning on a computer, with the same control page in its own window, plus a **Clean files** card.

**Download** (Releases page of the GitHub repository):
- **Windows**: `vinylclean-<version>-windows-x64.exe` — a single portable file, nothing to install. Double-click it.
  Windows SmartScreen may warn about an unknown publisher (the program is not signed): "More info" → "Run anyway".
- **Linux**: `vinylclean-<version>-x86_64.AppImage` — make it executable (`chmod +x vinylclean-*.AppImage`) and run it.
  Works on distributions with glibc 2.27 or newer (Ubuntu 18.04+, Debian 10+, Fedora…).

**Real time**: in "Sound card and quality", choose the input (your sound card) and the output (speakers or headphones).
Everything else works like on the Pi: sensitivity, protection, built-in phono preamp, anti-distortion, dynamics of the
side, card order, FLAC / WAV recording (saved in `Music/vinylclean`). Latency is about 60 to 100 ms. Two different
cards for the input and the output: their clock drift is corrected, like on the Pi (a few milliseconds more latency;
the measured drift is shown in "Sound card and quality").

**Clean files**: choose a WAV or FLAC file, the output format (WAV or FLAC), then **Clean**. The current settings are
used (sensitivity, protection, phono preamp, anti-distortion; the file is treated as one side from its start). When it is
done, listen to **Original / Cleaned** at the same position, then **Download**. A 20-minute side takes about a minute
in normal quality. Everything stays on your computer.
- **Maximum quality**: choose it before **Clean**. Several passes over the whole file, order-240 models, a small neural
  detector, analysis of what comes before and after each instant. Progress bar, time left, **Cancel**. Count about the duration of the music
  on an ordinary PC (less with several cores). Since 1.18.0 the memory needed stays small (well under 1 GB), whatever
  the length of the file. Sensitivity and maximum click length apply; "fine repair" and "linked channels" only concern normal quality.
- **Cleaning strength** (since 1.18.0): the current sensitivity of the page, or 1 (light) to 5 (strong) just for the files.
- **What was removed**: tick the box to also get a "… (removed)" file to listen to.
- **Several files or a whole folder**: select several files (or the folder button). They are cleaned one after the other
  and each one goes straight into the `cleaned` folder next to your recordings (`Music/vinylclean/cleaned`), named
  "… (clean)", never overwritten. **Cancel** stops everything.
- Without the window: `vinylclean --clean INPUT_FOLDER OUTPUT_FOLDER [--fmt wav|flac]` cleans every WAV / FLAC file of
  a folder (or `--clean IN.wav OUT.wav` for one file). Add `--sens 1` to `5` for the strength, `--quality max` for maximum quality, `--removed` for the
  file with what was taken out.

**The window**: on Linux the page opens in a real window of the program (WebKitGTK, present on most desktops:
GNOME, Xfce, Cinnamon, MATE…; nothing to install). Without WebKitGTK, and on Windows, it opens in an app window of
Edge / Chromium / Chrome (no tabs, no address bar), otherwise in your default browser. In the Linux window, to clean a
whole folder: open it in the file dialog and press Ctrl+A. Closing the window quits the program; a recording in
progress is stopped and saved first. Options: `--browser` (default browser), `--app-browser` (Linux: Chromium app window
instead of the program's window), `--lan` (open the page from a phone on the same network), `--clean IN OUT` (see above).

The desktop program uses exactly the same DSP code (`core/`); a WAV cleaned on Windows is bit-identical to the same file
cleaned by `vc-file` on a PC. Sound input/output: [miniaudio](https://miniaud.io) (WASAPI on Windows, PulseAudio /
PipeWire / ALSA on Linux). Source code in `desktop/`; `desktop/build.sh` builds both files from Linux. The Raspberry Pi
version is not affected.

**Automatic builds** (GitHub Actions): every push is compiled and tested (Pi version on x86 and on ARM 64-bit, desktop
.exe and AppImage). When a release is published on GitHub, the .exe and the AppImage are built and attached to it by
themselves (`.github/workflows/`).

---

## VinylClean Studio (Windows and Linux)

Another program of the same release, for recordings already made: **see** the sound, clean it, repair by hand, prepare
the album and export it. Not real time. `vinylclean-studio-<version>-windows-x64.exe` or
`vinylclean-studio-<version>-x86_64.AppImage`; put it in the same folder as vinylclean and the button **Advanced
processing** (at the bottom of the "Clean files" card) opens it. It also works alone.

![VinylClean Studio](studio/screenshot.png)

**The original files are never changed.** Everything is a list of steps that can be undone in any order of the history,
kept in a project file (`Music/vinylclean/studio/projects`, saved by itself). A 25-minute side at 96 kHz opens in a few
seconds and needs about 100 MB of memory (the decoded sound is kept on the disk while the program is open).

- **Clean**: clicks and crackle on the side, on all sides or on a selection, with its own strength and protection. It is the
  engine of "Maximum quality" (`core/longclean.h`): same result, bit for bit. Each repair is a red line: look at it, listen
  to it, and undo it if **it was music**. **Protected zones** are never changed by anything but the volume of the export.
- **Analyse my record** (since 1.21): which strength? The real-time engine listens to all the music, then the five strengths are
  tried with the real engine on 12 to 24 excerpts of 6 s, drawn at random in every kind of passage (start, middle, end; quiet, loud, attacks).
  You see the repairs per minute with their 95 % interval, an estimate of the risk for the music, an advised strength and how far to trust it.
  **Let me judge**: the excerpts where the strengths differ the most, in a loop, blind if you like; your votes choose the strength.
  The same file always gives the same advice, and **nothing changes until you choose**. The advice is sometimes wrong: see the measurements.
- **Before / after / removed**: heard together, so changing from one to the other is immediate.
- **Start and end**: the empty groove is found and left out, with short fades; adjustable with the mouse.
- **Repair by hand** (up to 50 ms), **retouch a noise** in the spectrogram (time × frequencies), **hum** at 50 / 60 Hz and its
  harmonics (measured first), **clipped peaks**, **rumble**, left / right **balance**.
- **Tracks**: marks placed from the silences, or from the titles and durations of the edition, chosen on
  **MusicBrainz** or **Discogs** (or by pasting its link). They are flags in the drawing: drag them, add some, listen from there. Doubtful
  marks and missing durations are pointed out. Without Internet, everything can be typed.
  A single file with **all the sides** end to end works too (since 1.19.1): the choice is asked with the edition.
  The `.cue` can also be saved **alone**, next to your files, without exporting anything again (since 1.19.2).
- **`.cue`** written by itself as you work: one file per side, or a single file for the album, with the equipment, the
  processing, the date of the rip and your notes in `REM` lines. The equipment is kept in profiles.
- **Export**: folder "Artist - Album" with FLAC (tags and cover inside) or WAV, `.cue`, `cover.jpg`, and a `.zip` if wanted.
  Volume: the same gain for the whole album (−18 LUFS, never above −1 dB of true peak), or ReplayGain tags, or nothing.
  **Batch**: several projects in a row. Nothing is ever overwritten.

Discogs asks for a personal token (free, with an account) to search and for the covers: type it in the window; it stays
in the settings of your computer. MusicBrainz needs nothing. Only these sites are contacted, and only when you search.
On Linux this uses the libcurl of the system. *This application uses Discogs' API but is not affiliated with, sponsored or
endorsed by Discogs. "Discogs" is a trademark of Zink Media, LLC.*

Methods: least-squares interpolation with an order-1000 model estimated without a window, for the repairs by hand (a gap of
2 ms is rebuilt 10 to 18 dB closer than with the usual estimate, on two test pieces); the same with a consistency constraint
for the clipped peaks; short-time spectral attenuation for the retouching; notches and a 24 dB / octave filter for the hum and the rumble; dynamic
programming between silences and durations for the tracks; ITU-R BS.1770 for the volume. Advice: stratified sampling, bootstrap by excerpt and
ridge regression. Tests: `vinylclean-studio-tests`, `node studio/tests/test_page.js`.

---

## Measurements (bench)

`bench/` makes synthetic music (8 styles), adds damage to it (including real clicks taken from the silent grooves of
records) and measures the result. "Removed" = the click is no longer audible according to a simple masking model.
Sensitivity 3, 48 kHz, tuning music:

| | 1.17.0 real time | 1.18.0 real time | 1.17.0 max. quality | 1.18.0 max. quality |
|---|---|---|---|---|
| Audible clicks removed | 44.7 % | 48.7 % | 68.7 % | 75.4 % |
| Crackle reduced by | 5.9 dB | 7.4 dB | 10.2 dB | 11.6 dB |
| Spots worse than the input, per minute | 6.1 | 3.8 | 6.8 | 6.6 |
| False detections on clean music, per minute | 4.2 | 4.7 | 4.7 | 6.6 |
| *Music kept aside:* clicks removed | 45.5 % | 50.2 % | 58.1 % | 67.4 % |
| *Music kept aside:* crackle reduced by | 5.2 dB | 6.1 dB | 7.2 dB | 7.8 dB |
| *Final set, measured only once:* clicks removed | 44.2 % | 52.9 % | 61.5 % | 72.0 % |
| *Final set:* crackle reduced by | 6.7 dB | 7.8 dB | 9.3 dB | 10.5 dB |
| *Final set:* false detections, per minute | 47.3 | 15.6 | 9.0 | 8.4 |

**Advice of Studio** ("Analyse my record"), on 192 simulated records, each with another piece of free music never used to train the
detector, with real groove and real clicks (these were used for its training); each one is judged by a model fitted without it:

| | Clear errors | Defects and damages too many, per minute |
|---|---|---|
| **Advised strength** | **13 %** | **28** |
| Always strength 3 | 23 % | 74 |
| Always strength 4 (the best fixed one) | 20 % | 91 |

Clear error: the advised strength leaves at least 6 audible defects or damages per minute more than the best one, and 10 % of the
defects of the record. High confidence: 8 % of errors; otherwise 18 %. A risk said low was low 95 times out of 100, a risk said high was high 88
times out of 100; in between, the program does not know and says to listen. These are simulations, measured with a simple masking model: on a real
record, your ears decide. Details: `bench/README.md`.

**Maximum protection**: on 82 minutes of freely licensed music never used for tuning, not one sample of the clean music
is changed (sensitivity 5), and nothing changes outside the added defects. The price: those defects are reduced by 1.3 dB
only. Details and weak points: `bench/README.md`.

```bash
python3 bench/make_music.py /tmp/music
python3 bench/run.py --bin build/vc-file --music /tmp/music --lib my_clicks.npz --args "--sens 3"
```

---

## Troubleshooting

| Problem | Solution |
|---|---|
| The page does not open | `systemctl status vinylclean-live`; try the numeric address (`hostname -I`) |
| I still hear clicks | check "Cleaned" on the page; protection "None", then raise the sensitivity (4 or 5) |
| "The input is clipping" | lower the input gain of the sound card |
| `Device or resource busy` | another program is using the sound card: stop it |
| "dropouts" keep increasing | go back to 48 kHz; check `vcgencmd get_throttled` (0x0) and the power supply |
| Strange behaviour with the two-core processing | add `--threads 1` to `VC_OPTS` in `/etc/default/vinylclean`, then `sudo systemctl restart vinylclean-live` (everything on one core, same sound) |
| Notes are damaged | lower the sensitivity; protection "Maximum" |
| Recording stops by itself | read the message in the Recording card (disk full, rate change…) |
| Very bright, thin sound, no bass | the turntable is connected directly: Phono preamp → **Built-in** |
| Dull sound, huge bass | you have a phono preamp: Phono preamp → **External** |
| Service log | `journalctl -u vinylclean-live -n 50` |

---

## How it works (summary)

**Declick**: autoregressive (AR) model of order 24 of the music, re-estimated every 10.7 ms. Two detectors (the
matched filter, and the forward + backward error), plus a band pre-detector that keeps large clicks out of the model
estimation. Local dynamic threshold, isolation test, protection of attacks and periodic sounds (3 levels), two
passes, a third detector for obvious big clicks (by their size), then the **fine repair** (reweighted LSAR
interpolation, model of order 96 of the whole block since 1.18.0).

**Decrackle**: the same engine with a "crackle" profile: repairs ≤ 0.5 ms with the fine repair.

**Second opinion** (since 1.17.0): the detectors search lower than the chosen sensitivity, then a tiny network (12 hidden
units, a few microseconds) judges each event on 15 measurements of what surrounds it: more clicks found, fewer false
detections, same load.

**Close look** (since 1.18.0): a small convolutional network (5 800 weights) then looks at 3 to 6 ms around each suspect
only. It drops false alarms and says exactly where the defect starts and ends, and how strong it is at each sample, so that
the repair replaces less music. The time it needs was saved elsewhere (faster equation solver).

**Maximum protection** (since 1.17.0): each repair must pass an evidence test (`core/evidence.*`): the event stands out of
everything around it, the sound goes back to what it was, it does not come back like the pulses of an instrument, it is
not the same in both channels, and what remains is ordinary music. Then only the samples where the correction clearly
exceeds the uncertainty of the interpolation are changed.

**Maximum quality** (computer only, since 1.17.0): a small convolutional network (31 000 weights, a few lines of C++, no
library) reads the errors of three order-240 models and gives, for each sample, the probability and the strength of a
defect. It only detects: the repair is done by the autoregressive models. Since 1.18.0, **both channels are repaired
together**: on most records the instruments are common to the two channels and the defects are not, so what the disc added
shows up when the channels are compared. How the network was trained: `bench/train/`.

**Anti-distortion**: groove velocity recovered through the exact inverse RIAA curve; ×2 oversampling (Kaiser-window
half-band filter, with a second filter giving the exact, perfectly aligned derivative); tracing and tracking-error
terms computed and removed (first-order inverse); back to the base rate then RIAA curve.

**Real time**: everything is allocated at startup. In the audio thread: no allocation, no lock, no system call
other than ALSA. Denormals flushed to zero, fixed latency identical in the 3 listening modes, 10 ms crossfade on mode
changes. The web page runs in a low-priority thread and passes its settings to the audio thread through atomic
variables.

---

## Project structure

```
core/       DSP: ar, lsar, declick, decrackle (+ chain), maxclean (maximum quality), nndetect (its neural detector), closelook (real time),
            evidence (maximum protection), antidist, riaa.h, presets.h
tools/      vc_live.cpp, web_server.*, sha1.h, loudness.h, sidemeter.h, autosens.h, drift.h, levels.h, recorder.h,
            usbkey.h, syscheck.h, vc_file.cpp, vc_bench.cpp, wav.h, offline.h
web/        index.html (control page, English / French)
desktop/    Windows / Linux version (vc_desktop.cpp, http_server.*, webview_gtk.h, extra.html, build.sh, packaging/)
studio/     VinylClean Studio (studio.cpp, server.*, session.*, face.*, ops.*, album.*, audio.*, net.h, page/, tests/)
.github/    workflows: tests on every push (ci.yml), .exe + AppImage attached to each release (release.yml)
tests/      test_declick.cpp, test_decrackle.cpp, test_loudness.cpp, test_recorder.cpp, test_riaa.cpp, test_antidist.cpp, test_side.cpp, test_drift.cpp, test_check.cpp, test_strict.cpp (maximum protection), page_test_server.cpp, synth.h
scripts/    install.sh, kiosk-install.sh, vc-usb, vc-power and vc-update (helpers), systemd services, default options
bench/      measurement bench (music, damage, scores), bench/train (training of the detectors) — Python
cmake/      cross-compilation (PC → Pi), optional
```

Build on any Linux PC (ALSA and libFLAC development packages needed for `vc-live`):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cd build && ctest
```

## Sources

- S. J. Godsill, P. J. W. Rayner, *Digital Audio Restoration*, Springer, 1998.
- M. Niedźwiecki, M. Ciołek, "Elimination of impulsive disturbances from archive audio signals using bidirectional
  processing", IEEE TASLP, 2013; M. Ciołek, M. Niedźwiecki, detection with prediction and interpolation errors,
  ICASSP 2017 (maximum quality).
- A. van den Oord et al., "WaveNet", 2016; S. Bai, J. Z. Kolter, V. Koltun, "An empirical evaluation of generic
  convolutional and recurrent networks for sequence modeling", 2018 (dilated convolutions of the neural detector).
- S. V. Vaseghi, P. J. W. Rayner, impulse detection with an AR model, matched filter and LSAR, IEE Proc., 1990.
- A. J. E. M. Janssen, R. N. J. Veldhuis, L. B. Vries, "Adaptive interpolation of discrete-time signals that can be modeled as autoregressive processes", IEEE TASSP, 1986.
- A. Özdoğru, "Comparison of Autoregressive Model Based Perceptible Click Detection Algorithms", POSTER 2022, CTU Prague.
- F. Rund, V. Vencovský, M. Semanský, "An Evaluation of Click Detection Algorithms Against the Results of Listening Tests", JAES 69(7/8), 2021.
- A. Özdoğru, F. Rund, K. Fliegel, "Performance evaluation of perceptible impulsive noise detection methods based on auditory models", EURASIP JASMP, 2025.
- P. Rajmic, J. Klimek, "Removing crackle from an LP record via wavelet analysis", DAFx 2004 (approach tested, not kept).
- J. P. Bello et al., "A Tutorial on Onset Detection in Music Signals", IEEE TSAP 13(5), 2005.
- N. Wiener, optimal filtering; per-band Wiener-type spectral gain.
- R. Bristow-Johnson, "Audio EQ Cookbook" (pre-detector and multiband filters).
- IEC 60098 (RIAA playback curve: 3180, 318 and 75 µs; groove radii 146.05 and 60.325 mm); R. Storn, K. Price, "Differential Evolution", J. Global Optim. 11, 1997 (coefficient optimization).
- E. Löfgren, "On the non-linear distortion in the reproduction of phonograph records caused by angular deviation of the pickup arm", Akustische Zeitschrift, 1938.
- H. G. Baerwald, "Analytic treatment of tracking error and notes on optimal pick-up design", J. SMPE 37, 1941.
- J. K. Stevenson, "Pickup arm design", Wireless World, May 1966.
- M. S. Corrington, "Tracing distortion in phonograph records", RCA Review 12, 1951; J. G. Woodward, E. C. Fox, "Theory of tracing distortion", RCA Review, 1947.
- J. F. Kaiser, Kaiser window (oversampling half-band filter).
- ITU-R BS.1770-4 (K-weighting, integrated loudness of the side); EBU Tech 3341.
- Pleasurize Music Foundation, "DR" dynamic range measurement (published method; FFmpeg `drmeter` used to check).
- J. O. Smith, *Digital Audio Resampling* (bandlimited interpolation, used for the clock drift correction).
- P. Esquef, M. Karjalainen, V. Välimäki, "Detection of clicks in audio signals using warped linear prediction", 2002
  (tried: `vc-file --warp`; not better than the classic prediction on the test benches, so off by default).
- L. Marple, "A new autoregressive spectrum analysis algorithm", IEEE TASSP 28(4), 1980 (Studio: repairs by hand).
- P. Záviška, P. Rajmic, A. Ozerov, L. Rencker, "A Survey and an Extensive Evaluation of Popular Audio Declipping Methods", IEEE JSTSP 15(1), 2021 (Studio: clipped peaks).
- S. F. Boll, "Suppression of acoustic noise in speech using spectral subtraction", IEEE TASSP 27(2), 1979 (Studio: retouching).
- MusicBrainz API and Cover Art Archive (MetaBrainz Foundation); Discogs API; Archivo font (Omnibus-Type, SIL OFL 1.1).
- Xiph.Org, libFLAC (FLAC format, RFC 9639).
- D. Reid, miniaudio (desktop audio input/output, public domain / MIT-0).
- I. Fette, A. Melnikov, RFC 6455 "The WebSocket Protocol", 2011; FIPS 180-1 (SHA-1).
- ARM, FPCR register (AArch64): FZ bit for denormals.

## License

MIT — see `LICENSE`.
