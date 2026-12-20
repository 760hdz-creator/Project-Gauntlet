# Project Gauntlet: audio audit and HD audio plan

State: 2026-12-19, branch `audio`. The owner approved all 25 listening samples. The full library and the in-game layer are built (section 6). Section 1 describes the game without HD audio.

Marks used below:

- **CONFIRMED**: read in the source code or the game files
- **MEASURED**: a number from a test that was run
- **ASSUMPTION**: likely, not proven
- **NOT TESTED**: open

## 1. How the game's sound works today

| Topic | Finding | Mark |
|---|---|---|
| Platform | Xbox game code turned into C. `runtime/src/dsound.c` stands in for DirectSound and holds the whole mixer. | CONFIRMED |
| Output | 48 kHz stereo, 16 bit. Windows: waveOut with 4 buffers of 20 ms. Linux: SDL3. | CONFIRMED |
| Mixing | Each voice is mixed on its own in float, then summed and cut off hard at full scale. There is no EQ, reverb or limiter. | CONFIRMED |
| Resampling | Linear interpolation from the sound's rate to 48 kHz. It leaves mirror images above the original band and dulls the top of it. | CONFIRMED |
| Codec | Xbox IMA ADPCM, 36-byte blocks of 64 samples, in `.vbk` banks and `.ads` streams. Movies carry WMA in WMV files. | CONFIRMED |
| Decoder | The Python decoder of this project gives the same samples as the game's compiled code: 1,413 channels, 0 differences. | MEASURED |
| Rates | 789 sounds at 12 kHz, 391 at 18 kHz, 38 at 8 kHz or less. Most music is 24 kHz stereo, a few tunes are 44.1 kHz. | MEASURED |
| Music | Two mono rings of 0x1F80 bytes, refilled while they play, hard left and right at -6 dB. One ring lasts about 600 ms at 24 kHz and 325 ms at 44.1 kHz. | MEASURED |
| Loops | Effects: a bit in the bank's command list, the whole sound repeats. Music: the game starts the tune again instead of looping the buffer. | CONFIRMED |
| Gap when a tune starts again | Possible. | NOT TESTED |
| Sound names | `AUDATPS2.ROM` lists each sound's name, bank, command, length and volume. | CONFIRMED |
| Volume | Bank volume 0 to 127. Its exact curve to the mixer has not been traced. | NOT TESTED |
| Volume settings | Separate levels for music, effects and movies, plus a master. Announcer and effects share one level. | CONFIRMED |
| Positional sound, reverb | The mixer has volume and left/right only. Whether the game asks for more 3D or reverb than it gets has not been traced. | NOT TESTED |
| Netplay | The deterministic mode (`GT_DET`) runs the rings from a fixed clock. Guest-visible positions must not change. | CONFIRMED |

## 2. What is in the game

1,333 different sounds and 37 movies, 2,192 copies in all files. Music is about 2.9 hours. `tools/hdaudio/extract.py` writes every sound as WAV with a searchable `manifest.json` and `manifest.csv`.

| Category | Count | Category | Count |
|---|---|---|---|
| Announcer | 378 | Weapons | 62 |
| Enemy voices | 155 | Boss voices | 38 |
| Music | 141 | Movies | 37 |
| Magic | 140 | Footsteps | 20 |
| Environment | 140 | Menu | 20 |
| Hero voices | 122 | Explosions | 15 |
| Boss attacks | 93 | Pickups | 9 |

Categories come from names and banks by rule. They were not checked by ear.

## 3. Which restoration method

Real full-band recordings were brought down to the game's rates and codec, then restored. The numbers are the distance to the real recording in the missing high band, in dB. Lower is better. (MEASURED)

| Material | Game today | By rule | AP-BWE | AudioSR |
|---|---|---|---|---|
| Voice, 12 kHz | 19.1 | **11.1** | 12.9 | 13.3 |
| Voice, 18 kHz | 12.4 | **9.35** | 9.48 | 9.71 |
| Narrator over music, 12 kHz | 13.5 | **12.2** | 13.2 | 14.5 |
| Narrator over music, 24 kHz | 12.5 | **11.9** | 13.2 | 15.2 |
| Music, 24 kHz | 9.47 | **8.76** | 9.07 | 9.08 |
| Effects, 12 kHz | 15.3 | **10.6** | 12.1 | 12.1 |
| Effects, 18 kHz | 10.7 | **10.2** | 10.6 | 10.3 |

The set is small and this distance is not the same as what a person hears. AI shows no measured gain here, so the presets use the rule-based band. The two AI versions are in the listening test as challengers. AudioSR needs 12.9 GB of video memory at its peak.

Removing ADPCM noise below the old band limit helps only a little: 3.4 to 5.6 dB against 3.9 to 5.9 dB today.

### Licences

| Tool | Code | Model files | Use |
|---|---|---|---|
| AP-BWE | MIT | MIT | possible to ship |
| AudioSR | MIT | Apache-2.0 only as a tag, empty model page | local tests only until cleared |
| DeepFilterNet | MIT / Apache-2.0 | same | removes noise only, not tested |
| Resemble Enhance, Demucs | MIT | not stated | not tested, do not ship |
| FlashSR | not stated | not stated | not tested, do not ship |
| Apollo | CC BY-SA | CC BY-SA | not tested |
| SoX, FFmpeg | GPL / LGPL | none | not needed: the chain is own code |

The rule-based chain needs no model, no Python on the player's PC and no graphics card. It can be ported to C.

## 4. The presets

- **Original**: the game's own mixer, unchanged.
- **Faithful**: better resampling, less codec noise, a restrained high band, light EQ.
- **Remastered**: more body and detail, firmer hits, a little room.
- **Cinematic**: stronger lows and hits, clear dungeon space.

Every sound keeps the loudness it had, so the game's balance stays. In the battle scene music drops by 2 dB (Remastered) or 3 dB (Cinematic) while the announcer speaks; effects drop by 1.5 and 2.5 dB.

## 5. The listening test

`GauntletAudioTest.exe` plays 24 sounds and one battle scene. It switches between versions at the same position, matches loudness, shows waveform and level per pitch, repeats, has a blind test, and saves approve, reject and the chosen version to `choices.tsv`. It contains game audio next to it, so it stays on the owner's PC.

Last measurements, 172 versions (MEASURED):

| Check | Result |
|---|---|
| Time shift | 0.06 ms at most |
| Attack shift | 0.25 ms at most |
| Loop (fire) | no jump |
| Likeness from 60 Hz to 3 kHz, against the original with the same EQ | 0.956 or better (Remastered), 0.898 or better (Cinematic) |
| Peaks of single sounds at the same loudness | up to +6.6 dB over full scale before the mix is turned down |
| Limiter in the battle scene, with the mix 6 dB down | does nothing |
| Flagged | 1: super shot, AI + Remaster, "much spikier" |
| App self test | 25 sounds, 172 versions, 0 problems |

Limits of the test:

- The battle scene is built, not recorded. Its effect levels are an ASSUMPTION (bank volume / 127 x 0.4).
- The original battle scene clips, as the game's mixer would at these levels. Whether the real game clips as often is NOT TESTED.
- The app was tested without being shown: a self test of its mixing code and a muted run on the real sound device (play, pause, switch, seek, blind test, saving).
- The listening test did not look for pre-echo or noise in silent parts. The library build does.
- The likeness check first compared with the plain original and flagged five Cinematic sounds. It now compares with the original after the same EQ, because the EQ's phase alone lowered it. The plain value stays in `quality.csv` (lowest 0.76, barrel explosion).

## 6. HD audio in the game

### What the owner chose

| Sounds | Version |
|---|---|
| Announcer, voices, bosses, enemies, music, weapons, footsteps, explosions, boss attacks | Cinematic |
| Magic, pickups, menu | AI + Remaster |
| Environment | Faithful |
| Thunder hammer | Remastered |
| Super shot | AI only |

Categories without a listening sample (footsteps, boss attacks) got Cinematic by decision of the developer.

### The library

`tools/hdaudio/pack.py` makes every sound and writes one file, `hdaudio.pak`. Each sound is checked: time, attack, peaks, loudness, loop, stereo picture, likeness, noise or pre-echo in silence. One that fails falls back to Remastered or Faithful, then to clean resampling. The file is made from the player's own game files and must not be published.

Result: all 1,333 sounds, 1.97 GB. 1,321 have the chosen version. 12 failed a check and fell back: 10 to Faithful, 1 to Remastered, 1 to clean resampling.

### The runtime

- `runtime/src/hdaudio.c` holds all of it; `dsound.c` calls it. The game's own mixer still runs for every voice, so positions, status and netplay timing do not change.
- Bank sounds are known by a hash of their data when they start. All are kept in memory (about 250 MB).
- Music is known by the 36-byte blocks in the game's two rings. A loader thread reads each tune when it is first heard. Until then, and for anything not in the file, the game's own sound plays. The change takes 10 ms.
- Three buses (music, effects, announcer), a room, ducking, and a limiter at -1 dB, 2 ms late.
- Settings page, AUDIO: HD audio (Off, Music only, Sounds only, On), Dungeon echo, Announcer first, Night mode, Announcer volume. Without `hdaudio.pak` nothing changes.
- Movies keep their own sound.

### Tests without the game (`tools/hdaudio/test/mixtest.py`)

The real `dsound.c` and `hdaudio.c` run against the version from before HD audio.

| Check | Result |
|---|---|
| HD off: output | sample for sample the same |
| HD on: positions | the same |
| Every bank sound found by its data | yes |
| Single sounds and tunes against the library | difference below -70 dB |
| Echo against the listening test | difference -76 dB |
| Tune followed past its end | yes |
| Peaks | never over -1 dB |
| Time for 20 ms of sound, 16 voices | 0.5 ms on average |
| Missing, cut off or damaged file | the game's own sound, no crash |

### Tests in the game (muted, second monitor, the mixed sound written to a file)

- Four players in a level, 157 s: 86 sounds started, all in HD, 60 fps, 0 clipped samples, no crash.
- An earlier pair of runs on the same route: 4,973 clipped samples without HD audio, 0 with it. HD was about 1 to 2 dB quieter; the mix was then raised by 1.5 dB. That was a mistake.
- First play test by the owner: too loud and distorted, chests, magic and teleports worst. Cause: single HD sounds peak 3 to 5 dB over the originals, so with that level the limiter worked all the time, and the AI band made 5 to 16 kHz 6 to 11 dB stronger in those sounds. Now the mix is 6 dB down as in the approved battle scene, movies with it; magic and pickups are 3 dB lower, menu 2, boss attacks 1.5, the AI band 5 dB.
- ASSUMPTION: while a level loads, the game stops refilling the music rings, so the last 0.3 s repeats, mostly with the volume down. HD audio follows the rings there. 0.8 s of repeats was measured in the HD run; the original was not compared at the same place.
- HD audio switched through the settings page while playing: the sound changes at once (HD, original, HD).
- NOT TESTED: listening in the game, netplay with HD audio, the Linux and Android builds (the two files compile on Linux).

### Not done

- The other presets as full libraries. The pack holds the owner's choice only.
- A way for players to make the file without Python. The rule-based chain can be ported to C; the AI part cannot ship (video memory, unclear AudioSR weights licence), so players would get Remastered there.
- From the specification: preset switching in the game, HD on or off per category (only music and sounds can be split), Enhanced Bass, Dialogue Clarity, Enhanced Spatial, restore defaults, rebuild cache, a launcher page.
- Movies, separate volumes for hero voices and environment.
- The small gap when a tune starts again comes from the game and is unchanged.

## 7. Reviews by another AI model

ChatGPT reviewed the plan and the first results, numbers only. Taken over: softer 2 to 5 kHz and more body for the announcer, less top on metal hits, more headroom, likeness check with the same EQ, blind test. Not taken over: whole-sound loudness for short effects, because most are far shorter than that measure needs.

## 8. Run it

```
python tools/hdaudio/extract.py <game> <out>
python tools/hdaudio/pack.py prepare <game> <lib>
python tools/hdaudio/audiosr_run.py <lib>/ai <AudioSR model>
python tools/hdaudio/pack.py render <game> <lib>
python tools/hdaudio/pack.py build <game> <lib> hdaudio.pak
python tools/hdaudio/test/mixtest.py <game> <lib> hdaudio.pak <clang> <work>

Listening test:
python tools/hdaudio/poc.py prepare <game> <poc>
python tools/hdaudio/audiosr_run.py <poc>/work <AudioSR model>
python tools/hdaudio/poc.py render <game> <poc> <AP-BWE> <AP-BWE models>
sh tools/hdaudio/compare/build.sh <llvm-mingw bin> <listen>/GauntletAudioTest.exe
```

Copy the sound folders and `samples.tsv` from `<poc>` to `<listen>/data`.
