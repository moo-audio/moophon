# MooPhon design

Status: draft for review. Being built; the first working draft was a plain mono synth.

MooPhon follows the published architecture of a two-VCO desktop mono synth that the author owns and uses as a
reference: the same signal path, the same set of modulators and effect slots, and the same parameter names on its
"screen". All code, DSP and artwork are original. No firmware, sample data or artwork of the reference is used, and
no product or brand names appear in the plugin, its UI or its documentation.

Tags: **[doc]** stated in the reference's public manual, **[ours]** our own choice where the manual says nothing.
Every [ours] value can be calibrated later against recordings of the reference unit.

**Naming.** SPACE is the reference's third effect slot (SPACE); the source calls it fx3 / kFx3 and its parameter ids stay fx3*.

## 1. Signal path

```
VCO1 ─┐                                      ┌─ M1 ─┐
      ├─ WAVE morph ─ VCO LVL ─ 24 dB LPF ─ VCA ─ HPF ─ FX1 ─ FX2 ─ SPACE ─ VOLUME ─ L/R
VCO2 ─┘        ▲                  ▲  ▲      ▲              (dist)  (enh)  (refl)
               │      FFM: VCO2 triangle → cutoff [doc]
            M1/M2/M3, velocity, wheel, aftertouch / MPE press, key track
```

- 2 VCOs, one WAVE knob that crossfades between oscillator combinations [doc]. Combinations named by the
  manual: VCO1 square (with pulse width at the ends of the travel), VCO1 square + VCO2 triangle, VCO1 square +
  VCO2 saw, VCO2 triangle alone, VCO2 saw alone, VCO1 square FM'd by VCO2 triangle, VCO1 saw + VCO2 saw [doc].
  Their order along the knob is **[ours]** until measured on the reference.
- TUNE 2: VCO2 tuning [doc]; range **[ours]**: 0 .. +24 semitones (0, +1, +2 octaves on the panel scale).
- 4-pole 24 dB/oct resonant low-pass, self-oscillating [doc]; ZDF ladder with saturating feedback.
- Filter input drive **[ours]**: VCO LVL drives the oscillator mix into a tanh stage before the filter, clean up to
  about half way, saturating above, as an analogue mixer overdriving the filter input does. Anti-aliased with
  first-order ADAA (Parker, Zavalishin, Le Bivic, DAFx 2016), re-implemented from the paper.
- Analogue spread **[ours]**: VCOs run free (a new note starts at a random phase; VCO1's square and saw share one
  core, VCO2's triangle and saw another). Each voice has its own static trims (pitch +-3 cents per VCO, cutoff
  +-0.06 octave, pulse width +-0.015) and a slow drift (+-1.5 cents, +-0.03 octave, new target every 0.4-2 s,
  0.8 s lag). The spread is seeded, so a render repeats exactly after a reset.
- FILTER ENV and AMP ENV: ADSR each [doc]. FILTER TIME and AMP TIME scale all four stages from 10x slower to
  6x faster [doc].
- VCA LVL (preset level), VCO LVL (oscillator level into the filter), GLIDE, LEGATO, VCF TRACK, VCF FFM [doc].
  VCA LVL and VEL>VCA reach the voice through a 5 ms smoother, so a new note's velocity on a sounding voice (mono
  note change, a key released back to a held note, a stolen poly voice) never steps the level (a click). [ours]
- Digital 2-pole resonant HPF after the VCA, 20 Hz .. 20 kHz, CUT 0 = bypass, no self-oscillation [doc]. It fades
  in and out over ~10 ms when CUT (with modulation) crosses 0, so a modulated HPF never clicks in or out. [ours]
- VOLUME: master level, not stored in programs on the reference [doc]; in the plugin it is parameter 0.

## 2. Modulators M1, M2, M3 [doc]

Each has one SOURCE (LFO / ENV / RANDOM / STEP), three source controls, and a level for every destination.

| Source | P1 | P2 | P3 |
|---|---|---|---|
| LFO | RATE | WAVE (TRI, SQR, 25%, TRAP, CHAOS) | FADE (-100..100; -100 = one shot) |
| ENV | A | D/R | S |
| RANDOM | RATE | LAG | PROB |
| STEP | STEPS (1..16) | EDIT (the step being edited) | VALUE (that step's value; NOTE with DEST on pitch) |

- Destinations: CV, CV1, CV2, WAVE, CUT, VCA, FX1, FFM, FX2, SPACE, and 3 custom targets chosen from the target
  list (resonance, HPF, ENV level, ENV times, FX parameters, other modulators' levels and rates) [doc].
- LVL: -100..100; for CV/CV1/CV2 0..24 semitones in 0.1 steps below 1 [doc].
- Sync: FREE / KEY / BPM / BPM KEY for LFO and RANDOM [doc]. STEP runs at the sequencer division [doc].
- A modulator may target the previous modulator's levels and rate, never itself [doc].
- VCA as a destination: a modulator shapes the VCA only while a note sounds (the amp envelope runs), KEY or not
  **[ours]**: no sound ever comes without a key, so nothing seems to hang. KEY decides only whether the modulator
  restarts with each note.
- STEP sequences: up to 16 steps **[ours]** (the manual gives no maximum). A sequence moves only while something
  plays (a voice sounds or the MPC's transport runs) and otherwise stands on its step **[ours]**. KEY restarts it
  from step 1 with each note; with KEY off it runs on through the notes. A STEP sent to pitch (any CV, CV1 or CV2
  level) plays notes: it is always KEY and runs only while a voice sounds, so the panel hides KEY for it
  (read-only M1..M3 Notes) **[ours]**. NOTE's lowest position is a rest, "--": that step plays no note (the VCA
  closes, the pitch holds) **[ours]**. NOTE has |RANGE| + 2 positions over VALUE: rest, 0, 1 .. |RANGE|.
  Picking a step with EDIT shows its value on VALUE, and turning VALUE writes it (the plugin keeps P3 and the
  step in step). With DEST on CV, CV1 or CV2 the columns read as notes **[ours]**: LVL is named RANGE and counts
  whole semitones (LVL 100 = +24, 50 = +12, -50 = -12: the pitch of a step at VALUE 100), and VALUE is named NOTE
  and shows the whole semitones the edited step plays inside that range (+7). The NOTE picture is bound to VALUE itself (one strip per RANGE, picked by the read-only
  M1..M3 Range), so the MPC's knob overlay on it reads VALUE; both knobs' overlays show whole semitones.
  The engine plays exactly that: VALUE x RANGE x DEPTH, rounded to whole semitones, so a line stays in tune.
  The playing step (read-only M1..M3 Pos) runs as a small dim number on the bottom line in SYNC's place, which
  STEP leaves free (no lamp), so the sequence's speed is visible **[ours]**. With DEST on CV, CV1 or CV2 the
  semitones that step plays stand beside it ("6 · +7", a dim dot between them; read-only M1..M3 Play Note).

## 3. Effects [doc: names, controls, order; ours: every algorithm]

Chain FX1 → FX2 → SPACE, one algorithm per slot, all stereo. Each slot has a TYPE and up to 4 controls plus MIX.
The controls are generic slots (P1..P4) whose meaning follows TYPE, as on the reference, so a Q-Link stays on
"the same slider" when the type changes.

| Slot | TYPE | P1 | P2 | P3 | P4 | 5th |
|---|---|---|---|---|---|---|
| FX1 | HARD CLIP, FOLDBACK, S-CURVE, TRI CLIP, SHRED, BITCRUSH | HPF CUT | HPF RES | GAIN (bitcrush: RATE) | LVL (bitcrush: BITS) | MIX |
| FX2 | CHORUS, ENSEMBLE, FLANGER | DEPTH | SPD | WIDTH | FEED | MIX |
| FX2 | PHASER (barber pole) | — | SPD (±) | WIDTH | FEED | MIX |
| FX2 | PITCH (granular) | SEMI L | SEMI R | DAMP (±) | FEED | MIX |
| SPACE | DELAY | L | R | FEED | DAMP (±) | MIX |
| SPACE | PING PONG | TIME | — | FEED | DAMP (±) | MIX |
| SPACE | LARGE REV, SOFT REV | PRE | SIZE | FEED | DAMP (±) | MIX |
| SPACE | CLOUD REV | TUNE | SIZE | FEED | GRAIN (-12..12) | MIX |

FX1's HPF on the FX1 page is an inference from the manual ("HPF as found on the FX1 page").

Algorithms (all written from scratch; standard textbook structures):

- HARD CLIP: pre-gain, clamp. FOLDBACK: reflect at the threshold, repeatedly. S-CURVE: tanh. TRI CLIP:
  triangle wavefolder (asin(sin) shape). SHRED: **[ours]** full-wave rectify, then hard clip with a noise-gated
  edge; the manual gives no description. BITCRUSH: sample-and-hold decimation (RATE) and bit depth (BITS).
- CHORUS: 2 modulated taps. ENSEMBLE: 3 taps, LFOs 120° apart, plus a fast vibrato (string-ensemble style).
  FLANGER: short delay with feedback. WIDTH: 0 mono .. 100 = right LFO 180° from left [doc].
- PHASER: frequency shifter (Hilbert IIR all-pass pair, the public-domain coefficient set) inside a positive
  feedback loop, which gives the endless rising or falling sweep; the sign of SPD sets the direction [doc].
- PITCH: two read heads crossfaded, Hermite spline interpolation, ±12 semitones per channel, feedback through
  the shifter, DAMP high-pass (+) or low-pass (-) [doc].
- DELAY / PING PONG: max 1 s [doc], BPM sync option [doc], DAMP filter in the feedback loop [doc].
- LARGE REV: 8-line feedback delay network with modulated lines. SOFT REV: 4-line version [doc: "lite"].
- CLOUD REV: up to 12 grains read from a recording buffer, random size and position, detune per grain, negative
  GRAIN plays grains reversed, feedback [doc].

Screen values are shown as on the reference: 0..100 for amounts, -100..100 for bipolar controls, semitones for
SEMI and TUNE, grain count for GRAIN. Real units (Hz, ms) appear in the MPC's value overlay.

## 3a. POLY (ours; the reference is monophonic)

- POLY off: one voice, last-note priority, LEGATO and GLIDE as on the reference.
- POLY on: six voices. A note takes a free voice, else the oldest released one, else the oldest. LEGATO is ignored; GLIDE slides each new note from the last note played.
- Modulators and effects are shared. Every note-on restarts the KEY-synced modulators.
- The sum of the voices is scaled by 0.6, so a chord sits near the level of one note.
- Switching POLY ends the notes that sound.
- POLY: its own white button right of the OLED, level with the OLED's middle; lit red with POLY under it, dark
  with MONO in yellow.
- White buttons under the OLED: up to three per five, each belonging to its half. A modulator's half: its type
  button (source), SYNC (BPM Sync; shown only for LFO and RANDOM, two copies with IndexedEnabling-style ranges because
  conditions AND) and KEY (Key Sync); an effect's half its type button (SPACE also SYNC, its delay
  times as note values); VOICE / PLAY LEGATO. Halves with nothing to switch have none. Each button is one touch zone over
  its lamp and its name on the OLED's bottom line.
- Choice buttons (types) draw a small down-pointing triangle beside the choice, and their lamp is a film strip bound
  to the choice, one colour per choice from the panel's hues (4: yellow, teal, orange, deep red; 5 adds amber; 6 adds
  amber and a deep teal). On / off buttons keep the red lamp.
- A rate that SYNC changes is one parameter shown two ways: on the OLED two film strips (Hz / note value for the
  modulators' RATE, ms / note value for the SPACE delay times) enabled by the sync parameter (AND-ed with the
  source or type); the plugin's own display text does the same for the Q-Links and overlays. skin.py drops
  replacementStrings for every P1..P4 parameter, because the parameter dump can catch a synced rate and take its
  note values for a list.
- Overlays need their two "version" keys (ui-reference 1.8); skin.py rewrites TUI.json with the generator's
  ordered-pairs writer so they survive.
- No menu overlays. On the MPC (Live III, OS 3.11; also One, XL) the MenuOverlay draws blank items for an external
  plugin: it takes the row count from replacementStrings but not their text (SDK issue 14, open, a firmware
  problem; the host makes no call to the plugin when the list opens). Every choice opens the knob overlay instead,
  which shows the chosen name and steps through the choices; a two-way choice (MPE Zone) flips on a tap.
- A type button is one local definition per type and slot: the label (a film strip bound to Data, the type) and a
  clear press zone bound to "Next" (a press parameter, not automatable: the plugin steps the type on and clears it
  in the same block). Double tap opens the knob overlay on Data, the type. One control per button (not one per
  current value), so a double tap lands on the same control twice.
- MIDI LED (red, read-only, 60 ms after any MIDI event). A loaded state's MIDI LED finishes its blink, so the state
  round-trip test sees it. The clock LED was removed (it could not follow the MPC's transport well enough).
- Knob pop-ups in the OLED headers: two read-only parameters, Pop Left / Pop Right (0 = the half's title, k = the
  panel knob kPopKnobs[k-1]), written by updatePops() per block. A knob whose value changed takes a free header
  (left first) or the one whose knob moved least recently, and holds it 700 ms after its last change; more than two
  knobs changing in one block (a program, a state) and the first 0.5 s after reset() (the host's nudge of Volume)
  are ignored. skin.py draws one film strip per knob (skin.py POP_KNOBS: "NAME: value", the plugin's display
  text worked out per frame, 101..241 frames), bound to the knob's own parameter and shown over each header by
  IndexedEnabling on Pop Left / Pop Right; the frames are opaque, so they hide the title under them.
- OLED value taps: an invisible "mooValTap" over each value shown on the OLED (its column's name and number), bound
  to that value's parameter and enabled by the same condition, whose Mouse Down runs the Q-Link handler and opens
  the knob overlay ("mooValTapBi": the bipolar one, for values centred on 0). No focus ring on the OLED; left out
  of the Q-Link rectangles.
- SPACE's SYNC button is shown only for DELAY and PING PONG (RangedEnabling on Space Type). SPACE's OLED header is
  the effect's name alone (DELAY, PING PONG, BIG REVERB...).
- FILTER / AMP tab (FILTER ENV, VOLUME ENV): each envelope drawn on the OLED's bottom rows from six read-only
  parameters the plugin writes per block ("Filt/Amp Env A" 0..7, "Env DS" decay*11+sustain, "Env R"
  release*11+sustain; times as the engine runs them, 1 ms..10 s log in 8 steps, sustain in 11 rows). Each stage has
  a fixed zone; its curve runs as far as the stage is long, then holds (skin.py ENV_ZONES, env_strip).
  The A / D / R values on the OLED are the "env" film strip: envMs(value) (1 ms..10 s, log) as "NMS" / "N.NS",
  the stage time before FILTER TIME / AMP TIME scale it, matching the plugin's own display text for the Q-Links.
- Lamps: drawn by skin.py's lamp(), flat like the reference's panel lamps: a bezel, an even lens face with a thin
  chamfer and a crescent of light on its top rim, and a glow that fades out inside the picture (LAMP_PAD), so
  nothing is cut at the frame's edge. Choice lamps use the panel's hues only: yellow, teal, amber, orange and a
  deep red that differs from the toggles' red.
- MOD WHEEL [ours] is a parameter: CC1 sets it (and the host hears of it), the engine reads it through a 10 ms
  smoother, so the fader and the wheel are one control.
- Polyphonic aftertouch [ours] adds to each voice's cutoff by AT>CUT, as channel aftertouch does for all (MPE off).
- MPE tab: nine read-only "Viz ..." parameters written by updateViz() once per block, only on a change, from
  the newest held note (any voice, so mono works): Pos (0 idle, else 1 + x*9 + y on a 9 x 9 grid, x the bend,
  y the slide), Press, Slide (0..100), Bend (semitones as the engine bends the note), Note, and for Press and Slide
  the destination's value as set (Base, the knob's normalised value) and as played now (Now, Base plus the
  expression's move scaled to the knob's range). skin.py draws the tab on the bare panel (screws, no knobs, no OLED):
  81 copies of one pressure film strip, one per grid cell, shown by IndexedEnabling on Pos; the rows bind film
  strips and controls to the generated MPE parameters. Every MPE setting is on this tab: lamps with clear Buttons
  (MPE On, Press On, Slide On, both Param Locks), choice cells (local "mooMv..." components: a value film strip; a
  tap runs Q-Link then Show Overlay "knob overlay") for Channels, Dest and Bend Range, Zone flipping on a tap
  (Toggle Switch), and a horizontal film-strip Knob for each Depth (double tap: "knob overlay bipolar"). The
  parameters stay enableMpe()'s; nothing declares them. With MPE off a Button bound to MPE On covers the rows (a
  tap turns MPE on). The SDK's own MPE settings page is not made: ui.json has "mpe": false (gen_ui warns that no
  MPE page follows, which is expected: this tab is it), and the build adds none to a skin with its own "MPE" tab.
  skin.py writes the replacementStrings for Channels and Bend Range (1..15, 0..96, as the SDK's page does) and this
  tab's Q-Links, laid out as on the SDK's page (columns: bend range, channels, zone, MPE on; press depth, dest, on;
  slide depth, dest, on). Press with MPE on is max(channel pressure, the note's polyphonic aftertouch).
- Knob focus rings: each knob's component is the size of its scale plus FOCUS_GAP, the knob inside, so the ring
  runs on the panel outside the coloured scale; WAVE and TUNE 2 have yellow rings, the rest teal. Q1's outline
  takes in whole any knob box it would otherwise cut (ENV LEVEL, RESON).
- MIDI page: the CC map drawn by skin.py over the whole page at the panel's OLED scale, two columns, sections
  ordered by how much they shape the sound; skin.py checks its CC numbers against buildCcMap in the source.
- MPE and MIDI share a function key: MPE is sub-tab 0, MIDI sub-tab 1 (skin.py moves the generator's last tab onto
  MPE's key and its Q-Links to Tab 7 / SubTab 2). Both pages have the same MPE | MIDI switch at the top left
  (SUBSW, in place of their titles): two radio Buttons on the MPC's CurrentSubTab handle (buttonId 0 / 1 of 2), as
  the SDK's own MPE page switches; the function key pressed again also moves between them.
- MPE ON (the header lamp's zone and, with MPE off, the cover over the rows) is a local component with two Mouse Down
  Toggle Switch actions, on Data (MPE On) and on "Lock" (remapped to MPE Parameter Lock): one tap turns both on or
  off, as the MPC does when it turns MPE on, so programs leave the MIDI settings alone while MPE is on. The rows'
  controls are shown only while MPE is on (the cover takes their place). The header's lamps (MPE ON, LOCK MIDI, LOCK EXPR) are dark (unlit, lamp_onoff.png) while off; MPE ON shows OFF
  in grey while MPE is off, red with ON in teal while on; its caption is a picture bound to MPE On (mv_onoff.png). A plugin-side rule (the lock following MPE
  On) was tried and dropped: it broke host_sim's state round trip (a state restored into an instance with MPE on).
- Programs carry all twelve MPE parameters after ours: the MIDI section at the MPE defaults (kept while locked) and
  Press / Slide per program (docs/presets.md "Pressure and MPE").
- Tabs: SPACE / IMPACT (the first, where an instance opens), M1 / M2, M3 / MOD, FX1 / FX2, FILTER / AMP, VOICE / PLAY
  (was SETTINGS), MPE with MIDI (the CC map) as its second page. The PLAY tab and its read-only VIEW / TURNED are
  gone.
- WAVE scope [ours], in place of the WAVE label (skin.py WAVE_VIEW): the summed oscillator signal over two VCO1
  cycles, computed in skin.py from the same morph table (WAVE_POINTS == kWavePoints) and mix as the voice (VCO1
  exponential FM from VCO2's triangle, pulse width, levels), each frame scaled to fill the scope. 32 film strips
  of 37 frames, each bound to Wave directly (so it follows the knob with no plugin round trip; frames 0, 6 .. 36
  are the seven morph points), one per TUNE 2 value 0, 0.05, 0.1, 0.15, 0.25, 0.4, 0.6, 0.8, then every semitone
  1..24, shown by IndexedEnabling on the read-only "Tune View" (0..31), which the plugin sets per block to the value
  nearest TUNE 2 (updateTuneView, kTuneViewSt == skin.py TUNE_VIEW). A first version chose the strip by
  RangedEnabling on Tune 2 at 481 steps: it worked in preview_ui but drew nothing on the Live III. At whole
  semitones VCO2 runs at its true ratio. Under a semitone the beat cannot be seen in two cycles, so VCO2 is drawn
  lagging by the detune (one cycle per semitone), which matches the ratio picture at 1 semitone. Modulation of
  WAVE is not shown. About 39 MB of decoded film strips (160 x 52 px frames; the whole skin about 190 MB).
- Read-outs and the state round trip: every read-only parameter is part of the saved state, and a host may write
  any of them. updateViz rewrites a Viz value whenever the parameter differs from what it computes (not only when
  its own result changes), and reset() lets a loaded state's knob pop-up finish its hold, as the MIDI LED finishes
  its blink; so host_sim's state round trip passes whatever values its random sweep writes.
- ENV, not EG, everywhere on the panel: the knob ENV LEVEL (parameter "Env Level", id still "eglevel"), the custom
  target ENV (was EGL).

## 4. Touch UI

Function keys (pages): **MAIN · M1 · M2 · M3 · FX1 · FX2 · SPACE · SET · EG**, then MPE. A note sequencer page (SEQ) comes in a later version.

- Every page except MAIN and EG has a **screen**: a black panel with white text, the full width of the page and
  the height of two control rows (1238 x 258 px, about 2.5x the reference's display at the MPC's scale), with:
  - a tab strip `M1 M2 M3 FX1 FX2 SPACE SET`, the current page inverted;
  - a title line: the section and the selected type (e.g. `REFLECTIONS — LARGE REVERB`);
  - five columns, one per control: name at the top, a vertical line with a marker, value at the bottom;
  - a status line: program name, tempo, `TYPE`.
- The column names follow TYPE (conditional labels), the values come from the plugin's own value text.
- Below the screen: touch controls for the same five values and TYPE (knobs and a menu), so nothing needs the
  screen to be tapped.
- MAIN: the eight analogue-section controls in the reference's left-panel order.
- Look: asphalt-grey panel, turquoise and yellow circuit traces, silver knobs on turquoise scales; WAVE and
  TUNE 2 on yellow scales.

## 4b. MIDI

- Notes, velocity (VEL>CUT, VEL>VCA), pitch bend (BEND RANGE), aftertouch (AT>CUT), sustain (CC64), MPE.
- Mod wheel (CC1): WHEEL>CUT, WHEEL>WAVE, and **[ours]** WHEEL>VIB, a 5.5 Hz vibrato up to +-50 cents
  (default 50: +-25 cents with the wheel up), so the wheel always does something audible.
- Breath (CC2) opens the filter like aftertouch, by AT>CUT [ours; the reference lets CC2 target anything].
- CC map: the reference hardware's published CC list (firmware 4.2 manual, CCs 1..93), so controller templates
  made for it work. A CC sets its parameter directly (the reference's default "overriding" handling); value 64
  is the centre of a bipolar parameter. FX1 PARAMETER 1 / 2 are GAIN / LVL here, FX2 FEED is P4. Not mapped:
  CC67 GLIDE MODE (no such parameter), and SPACE P2..P4, SPACE MIX, SPACE TYPE (the published list stops at CC93).
  With MPE on, only the master channel (1 or 16) is mapped; note channels keep bend, pressure and CC74 for MPE.

| CC | Parameter | CC | Parameter |
|---|---|---|---|
| 4 | VCF FFM | 68 | LEGATO |
| 5 | GLIDE | 70 | WAVE |
| 6 | ENV LEVEL | 71 | RESON |
| 7 | VOLUME | 72, 73 | amp R, A |
| 8..11 | filter A, D, S, R | 74 | CUTOFF |
| 12 | FILTER TIME | 75 | VCF TRACK |
| 13..15, 16 | M1 P1..P3, SOURCE | 76 | VCO LVL |
| 17..26 | M1 > CV CV1 CV2 WAVE CUT VCA FX1 FFM FX2 SPACE | 77 | TUNE 2 |
| 27..29 | M1 > custom 1..3 | 78, 79, 80 | AMP TIME, amp S, D |
| 30, 31, 33, 34 | M2 P1..P3, SOURCE | 81, 82 | HPF CUT, RES |
| 35..44, 45..47 | M2 levels, customs | 83..86 | FX1 GAIN, LVL, MIX, TYPE |
| 48..50, 51 | M3 P1..P3, SOURCE | 87..92 | FX2 P1..P4, MIX, TYPE |
| 52..61, 62, 63, 65 | M3 levels, customs | 93 | SPACE P1 |

## 5. Tabs and Q-Links

**PLAY** (removed; kept here for the record) holds all six pairs and shows the one named by the read-only parameter VIEW. The plugin
sets VIEW once per block: it compares every parameter with the last block, and when one moved that the shown pair
does not hold, brings up the first pair that holds it (VCA LVL brings up SET). The read-only TURNED (0, or 1 + a
column) boxes the moved control's column name and outlines its fader for 1.5 s. Guards: at most one jump a
second; a block that moves more than four parameters (a program or project loading) never jumps. The plugin
cannot tell a hand from automation, so recorded automation moves the screen as well. The MPC itself does not tell
a plugin which Q-Link bank is selected, and nothing can switch the MPC's tabs, so this is the only way for a
screen to follow the knobs.

Six tabs, each two fives of the reference's screen (see the README table): M1 M2, M3 MOD, FX1 FX2, SPACE MIX, SET, EG.
Each half of the OLED is one subject with its own header (for example "M2 RANDOM", "SPACE SOFT REV"); M3 and SPACE,
having no partner, share their tab with an overview five (MOD: the depths and the expression sends to the timbre;
MIX: the three effect mixes, HPF CUT, VCA LVL).

Q-Links are four banks of four (ui.json order); the MPC outlines the active bank's area.

| Tab | Q2 (left five) | Q3 (right five) | Q4 |
|---|---|---|---|
| M1 M2 | M1 RATE, P2, P3, DEST | M2 RATE, P2, P3, DEST | M1..M3 DEPTH, ENV LEVEL |
| M3 MOD | M3 RATE, P2, P3, DEST | M1..M3 DEPTH, WHEEL>WAVE | ENV LEVEL, RESON, FILTER TIME, AMP TIME |
| FX1 FX2 | HPF CUT, FX1 GAIN, LVL, MIX | FX2 P1..P3, MIX | M1..M3 DEPTH, ENV LEVEL |
| SPACE MIX | SPACE P1..P4 | FX1 MIX, FX2 MIX, HPF CUT, VCA LVL | M1..M3 DEPTH, ENV LEVEL |
| SET | GLIDE, VCO LVL, TRACK, FFM | VEL>CUT, VEL>VCA, WHEEL>CUT, BEND | M1..M3 DEPTH, ENV LEVEL |
| FILTER / AMP | filter A, D, S, R | amp A, D, S, R | M1..M3 DEPTH, ENV LEVEL |

Q1 on every tab: CUTOFF, TUNE 2, WAVE, SPACE MIX (outlined around the three knobs).

## 6. Open questions for calibration on the reference unit

1. WAVE: the order of the combinations along the knob (record a slow sweep, minimum to maximum).
2. TUNE 2 range.
3. Screen number formats (photo of each FX page with a few values).
4. LFO rate range and sync divisions.
5. Envelope time ranges (record a long attack and release at FILTER/AMP TIME centre).
