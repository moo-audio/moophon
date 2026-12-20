# MooPhon

**A two-oscillator analogue-style synth for the Akai MPC, by Moo, made for basses and leads with real analogue
character:** deep, warm subs and reese basses, squelchy acid lines, growls, and leads that sing, scream or glide.
Mono when you want a bassline to bite, six voices at the press of POLY when you want chords. Free and open source
(MIT).

![MooPhon on the MPC: the SPACE / IMPACT page](docs/screenshots/space-impact.png)

MooPhon is built like an analogue mono synth: two free-running VCOs with per-voice drift and tolerances, a mixer that
saturates the filter input as you push it, a self-oscillating 24 dB ladder low-pass with audio-rate filter FM, and a
VCA, followed by a three-slot effects chain. Three modulators move it all, in time with the MPC. One knob, WAVE, morphs
through seven oscillator mixes, and a little yellow scope under it shows the wave you are hearing. It runs standalone
on the MPC (MPC OS 3.10.1 or later, External plugins enabled) with a touch panel of its own, Q-Links on every page and
full MPE.

**Highlights**

- Two VCOs, one WAVE knob: FM, triangle, square, saw and their mixes, morphing smoothly; TUNE 2 up to +2 octaves.
- Analogue chain: free-running oscillators, analogue drift and spread per voice, ADAA-smoothed input drive, ZDF
  ladder filter with self-oscillation and FFM.
- MONO / POLY: last-note mono with legato and glide, or six voices.
- Three modulators, each an LFO, envelope, random (sample and hold) or a 16-step sequencer, free or synced to tempo.
- Effects: high-pass and six distortions; chorus, ensemble, flanger, endless barber-pole phaser, granular pitch shifter;
  delay, ping-pong, big, soft and cloud reverbs.
- MPE with Press and Slide routed where you like; polyphonic aftertouch from the MPC's pads.
- 53 programs, level-matched and moving on their own: reese, sub, acid, growl, kick, plucks, leads, pads, strings, choir, bells, poly keys and brass, gated and rippling chords, a riser and
  four one-key step sequences.
- The full MIDI CC map of a well-known two-oscillator desktop synth's manual, so existing controller templates work.

**Keywords:** analog synth, virtual analog, bass synth, mono synth, polysynth, ladder filter, wave morphing, FM,
step sequencer, MPE, MPC plugin, MPC Live III, MPC One, standalone MPC, Akai MPC Plugin SDK.

## In detail

- **Oscillators:** two VCOs mixed by one WAVE control that morphs through seven combinations: FM, TRI 2, SQR+TRI, SQR, SQR+SAW, SAW 2 and SAW+SAW. TUNE 2 tunes VCO2 from 0 to +2 octaves.
- **Filter:** a 24 dB self-oscillating ladder low-pass with audio-rate FM from VCO2. The filter and amp envelopes each have a TIME control that scales all four stages.
- **Modulators:** M1 to M3. Each is an LFO, ENV, RANDOM or STEP source, with two sync settings: KEY (restart with each note) and SYNC (rates as note values). Each reaches ten fixed destinations plus three custom targets. A STEP sequence sent to pitch (CV, CV1, CV2) plays notes: EDIT picks a step, NOTE sets it in whole semitones (+7 is a fifth up), and RANGE sets the highest note a step can reach (+12 is an octave, +24 two). Turn NOTE all the way down for a rest (--): that step plays no note. A step melody always starts from step 1 with the note and plays only while it sounds (so there is no KEY button for it); a STEP sent elsewhere keeps KEY as a choice, so with KEY off a filter or VCA pattern runs on through the notes instead of restarting. A small dim number on the bottom line follows the step playing now, with the semitones it plays beside it (6 +7). A modulator sent to VCA shapes the note while it sounds and never makes a sound on its own, with KEY on or off.
- **Effects:** three slots. FX1 is a high-pass filter (HPF, ahead of the distortion) plus six distortions. FX2 is chorus, ensemble, flanger, barber-pole phaser or a granular pitch shifter. SPACE (the reference's third slot) is delay, ping-pong, large or soft reverb, or a cloud reverb.
- **Expression:** MPE, with Press and Slide each sent to a destination you choose.
- **Poly:** the POLY button switches between mono (last-note priority, legato, glide) and six voices. In poly the modulators and effects are shared; each voice has its own oscillators, filter, envelopes and MPE expression.
- **Programs:** 53 built-in programs, each designed for one job, moving on its own and level-matched, among them four one-key step sequences (Seq ...), nineteen POLY sounds (pads, strings, choir, keys, bells, brass, gated, rippling and pumping chords) and a riser; each sets how pressure (aftertouch, or MPE Press and Slide) plays it (see `docs/presets.md`). Presets go through the MPC's own preset system.

## Touch UI

Every tab shows the whole panel. The eight knobs on the left are the same on every tab. The reference hardware shows five values per screen page; each MooPhon tab shows two such fives side by side, each fader under its column of the screen, and each half of the screen keeps to one subject. A small gap splits the screen and the faders into their two fives. A new instance opens on SPACE / IMPACT.

| Tab | Faders 1 to 5 | Faders 6 to 10 |
|---|---|---|
| SPACE / IMPACT | SPACE: P1 to P4, MIX | IMPACT: FX1 MIX, FX2 MIX, MOD WHEEL, HPF CUT, VCA LVL |
| M1 / M2 | M1: RATE, P2, P3 (named by the source), DEST, LVL of the chosen DEST | M2, the same |
| M3 / MOD | M3, the same | MOD: M1, M2, M3 (each modulator's depth), WHEEL>WAVE, AT>CUT |
| FX1 / FX2 | FX1: HPF (high-pass cutoff), HPF R (its resonance), GAIN, LVL, MIX | FX2: P1 to P4, MIX |
| FILTER / AMP | FILTER ENV: A, D, S, R, TIME | VOLUME ENV: A, D, S, R, TIME |
| VOICE / PLAY | GLIDE, VCO LVL, TRACK, FFM, VCA LVL | VEL>CUT, VEL>VCA, WHEEL>CUT, BEND RANGE, WHEEL>VIB |
| MPE | every MPE setting, one live pad, and where each expression goes | |
| MPE / MIDI | MPE: every MPE setting and the live pad; MIDI (its second page): the CC map, read-only | |

The MOD WHEEL fader is the mod wheel: CC1 from the MPC or a controller moves it, and moving it plays the wheel.

**Buttons.** POLY sits right of the screen: lit red with POLY under it for six voices, dark with MONO in yellow for one. Up to three white buttons sit under each half of the screen, and each belongs to that half: a modulator's half has its source, SYNC (only for LFO and RANDOM: ENV has no rate and STEP always runs in 1/16s) and KEY; an effect's half its type (SPACE also SYNC, shown only for DELAY and PING PONG, the types with times); VOICE / PLAY has LEGATO. Halves with nothing to switch have none. The screen's bottom line names each button, and a tap on the name works like a tap on the button.
- **Choice buttons** (a source or a type) show the current choice with a small triangle, and their lamp takes one colour per choice, in the panel's own hues (yellow, teal, amber, orange, deep red). A press steps to the next choice (M1 LFO > ENV > RAND > STEP); a double tap opens a big knob that names the choice and steps through them all.
- **On / off buttons** (SYNC, KEY, LEGATO) light red, and their name turns inverted, while on. SYNC makes rates note values and KEY restarts the modulator with each note.
- **Rates follow SYNC.** A modulator's RATE reads in Hz when free and as a note value (1/4, 1/8T, 2 BAR) when synced; SPACE's delay times (DELAY, PING PONG) read in ms when free and as note values when synced. The control is the same; only its reading changes, on the screen and on the Q-Links.
- **MIDI LED** in the right column flashes red with any MIDI the plugin receives.
- **Panel knobs on the screen.** While a knob left of the screen turns (CUTOFF, TUNE 2, WAVE, RESON, ENV LEVEL, VOLUME, FILTER TIME, AMP TIME), by touch, Q-Link or MIDI, a header of the screen shows its name and value (CUTOFF: 632 HZ) instead of the half's title, and goes back 0.7 s after the knob stops. Two knobs can show at once, one per header; with more turning, the two that moved last show. A program change or a loaded project shows nothing.
- **WAVE scope.** Under the WAVE knob a small yellow scope draws the wave the oscillators make together: two cycles of VCO1 and what VCO2 does in that time, mixed as WAVE mixes them. It follows WAVE smoothly, and TUNE 2 changes it too: tuned a semitone or more apart, VCO2 runs visibly faster; detuned by less, the two waves drift out of phase, and the scope shows how far. It shows the knob's settings, not modulation.
- **A tap on a value** on the screen (its name or number) opens the MPC's big knob for it, and hands the Q-Link and the data wheel to that value's fader, as a touch on the fader does.

**FILTER / AMP** draws both envelopes in pixels along the bottom of the screen, as the engine runs them (FILTER TIME and AMP TIME included): each stage in its own zone, its curve as long as the stage on a log scale from 1 ms to 10 s, the sustain at its level. The screen reads A, D and R as times (1MS to 10S, as at TIME 0; TIME then makes them up to 10x slower or 6x faster) and S in percent.

**MPE** (after VOICE / PLAY), on the bare panel, holds every MPE setting. One big pad shows the newest held note live (mono or poly): where it is pressed (left to right its pitch bend, bottom to top its slide, on a 9 x 9 grid) and how hard (a soft round heat mark that grows to half the pad's height and turns from teal to yellow), with the note's name. The pad's axes are named X AXIS (bend) and Y AXIS (slide). Beside it, PRESS, Y AXIS (slide) and X AXIS (bend) each show the live amount, an arrow to the destination the MPE settings give it (CUTOFF, WAVE, RESO, VCA, PITCH, SPACE MIX), the depth, and the destination's value as set (a white tick, SET) and as played now (the teal fill, NOW). X AXIS (bend) goes to pitch: semitones as played and the bend range. The settings sit where they act: the header has ON (MPE on / off; turning it on also turns LOCK MIDI on, as the MPC does, so browsing programs keeps MPE on), ZONE, CHANNELS and the two parameter locks (LOCK MIDI for the MIDI settings, LOCK EXPR for the expressions); each row has its own on / off lamp, DESTINATION and BEND RANGE (a tap opens a big knob that names the choice; ZONE flips on a tap) and DEPTH (drag it, or double tap). A row whose expression is off is greyed; with MPE off the rows are covered (a tap there turns MPE on) and the pad shows the bend wheel and aftertouch. Press follows a note's MPE pressure or its polyphonic aftertouch, whichever is higher, so the MPC's pads drive it even on a track whose own MPE is off; position (bend and slide) arrives only with MPE on for the MPC's track too, and only from pads that sense it. The Q-Links on this tab are the MPE settings, as the MPC lays them out for its own instruments.

**MIDI** (the MPE tab's second page: the MPE | MIDI switch at the top left of both pages, or press the function key again): the whole CC map on one large screen, the parts that shape the sound most first: filter, oscillators, effects, envelopes and level, then the modulators and the expression controls (mod wheel, breath, sustain, aftertouch, bend, velocity, MPE).

How the analogue sound is made (oscillators, spread and drift, drive, ladder filter) is described in `docs/analog-sound.md`.

Q-Links come in four banks of four. Q1 on every tab: CUTOFF, TUNE 2, WAVE, SPACE MIX. Q2 and Q3 follow the tab's two fives of faders, each without one control (SPACE / IMPACT Q3: FX1 MIX, FX2 MIX, MOD WHEEL, HPF CUT). Q4: M1, M2, M3 DEPTH and ENV LEVEL (on M3 / MOD, where the depths are already in Q3: ENV LEVEL, RESON, FILTER TIME, AMP TIME). Touching a control selects its bank, and the panel outlines the bank's area.

The screen text is drawn in a pixel font as film-strip pictures, because the MPC cannot load fonts.

## Files

- `src/MooPhon.cpp`: parameters, MIDI, the voice and the programs.
- `src/fx.h`: the three effect slots.
- `src/mods.h`: the modulators.
- `skin.py`: draws the panel from `art-src/` (the panel design, knob and fader artwork) and writes `skins/` (TUI.json, Q-Links.json, pictures). Run `py skin.py` after a build, then build again.
- `docs/design.md`: the design notes.

## Build

    py ../sdk/mpcsdk/tools/build.py . --desktop

## Screenshots

The touch panel as the MPC shows it (drawn by the SDK's `preview_ui.py` from the plugin's own skin files).

| M1 / M2: the modulators | FX1 / FX2: the effects |
|---|---|
| ![M1 / M2](docs/screenshots/m1-m2.png) | ![FX1 / FX2](docs/screenshots/fx1-fx2.png) |
| **FILTER / AMP: both envelopes, drawn live** | **MPE: every MPE setting and a live pad** |
| ![FILTER / AMP](docs/screenshots/filter-amp.png) | ![MPE](docs/screenshots/mpe.png) |

## Known limitations

Both are on the MPC's side (its firmware), not in MooPhon, and are reported to the SDK:

- **MPE from the MPC's own pads is only partly there.** On an MPC Live III (MPC OS 3.11) the pads send external
  plugins note on / off and polyphonic aftertouch only: no per-note X / Y position, so Slide and per-note bend do not
  arrive from the pads ([SDK issue #9](https://github.com/inmusic-software/mpc-plugin-builder-sdk/issues/9)). Press
  still works, because MooPhon follows the pads' polyphonic aftertouch as well as MPE pressure. An external MPE
  controller sends full MPE through the MPC, but that has not been tested yet.
- **Drop-down lists show blank items.** The MPC's menu overlay opens with empty rows for an external plugin's choice
  lists ([SDK issue #14](https://github.com/inmusic-software/mpc-plugin-builder-sdk/issues/14)). As a workaround
  MooPhon uses no drop-down lists: a tap or double tap on a choice opens the MPC's big knob instead, which names the
  current choice and steps through them; the type buttons step to the next choice on a tap, and MPE ZONE flips on a
  tap.

## Install

MooPhon runs on standalone MPCs with MPC OS 3.10.1 or later. Turn on External plugins first: Preferences >
Enhancements (Beta) > Enable Enhancements and External Plugin Support. Then either install it from the Open MPC
catalog, or copy the `Moo - VST - MooPhon` folder from a release zip into a `VST2 Plugins` folder on one of the MPC's
drives and restart the MPC. MooPhon is an instrument: it does not run on the MPC Sample.

## Where it was tested

| Version | Where | MPC version | Date |
|---|---|---|---|
| 1.4.0 | MPC Live III (Gen2), standalone | MPC OS 3.11.0 | 2026-12-20 |
| 1.4.0 | MPC One (Gen1), standalone | MPC OS 3.11.0 | 2026-12-20 |
| 1.3.2 | MPC Live III (Gen2), standalone | MPC OS 3.11.0 | 2026-12-20 |
| 1.3.1 | MPC Live III (Gen2), standalone | MPC OS 3.11.0 | 2026-12-20 |
| 1.3.0 | MPC Live III (Gen2), standalone | MPC OS 3.11.0 | 2026-12-20 |
| 1.2.0 | MPC Live III (Gen2), standalone | MPC OS 3.11.0 | 2026-12-20 |
| 1.1.0 | MPC Live III (Gen2), standalone | MPC OS 3.11.0 | 2026-12-20 |
| 1.0.0 | MPC Live III (Gen2), standalone | MPC OS 3.11.0 | 2026-12-19 |

Gen1 MPCs (MPC One, Live, Live II, X, Force) load the 32-bit build: tested on an MPC One from 1.4.0. Gen2 was tested
on an MPC Live III. Other models of the same generation load the same build but were not tried. `tested.json` at the
root of the repo is the same record for the Open MPC catalog.

## Open MPC catalog

MooPhon is listed in the [open-mpc/mpc-vst-plugins](https://github.com/open-mpc/mpc-vst-plugins) catalog as an SDK
build: the catalog repackages it for Gen1 (armv7) and Gen2 (aarch64) itself.

- **Release:** a GitHub release `vX.Y.Z` (not a prerelease) with one file, `moophon-X.Y.Z-mpc-sdk.zip`: the SDK's
  `tools/package.py` output, renamed. Never reuse a tag: the catalog converts each zip once.
- **Catalog entry:** `docs/catalog/moophon.json`; a copy goes by PR to `catalog/plugins/moophon.json`. Its picture
  points at `docs/screenshots/catalog-card.png` by commit, not by branch.
- **New version:** bump `version` in `plugin.json`, test on a device, add a record to `tested.json`, publish a release
  with a new tag.

## License

MIT, see `LICENSE` (a copy ships in the plugin folder as `Content/LICENSE`). All code, DSP and artwork are original; the panel art in `art-src/` is the author's own design.
