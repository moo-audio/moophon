# Built-in programs

Each program is made for one job and is ready to play. A new instance starts on program 0 (the constructor applies it, since the MPC names program 0 from the start but does not always apply it), so program 0 is the first-impression sound and sounds the same as when it is selected again. The rules follow common sound-design practice:

- Basses are dry, with no stereo effects on the low end. Velocity mostly changes tone (filter), not level.
- Leads keep delay and reverb at 25 % mix or less, so they sit in front. The mod wheel brings in vibrato depth or brightness.
- Every program does something on the mod wheel and on velocity.
- Levels are matched by measurement. Mono programs aim at about -11 dB RMS over their loudest 300 ms; poly programs sit about 3 dB lower. Peaks stay under -1.5 dBFS. Measured with `host_sim render`, one phrase in each program's register.

Programs 33 to 52 come after Init, so the numbers of 0 to 32 stay what saved projects remember.

| # | Name | Role | How it is built |
|---|------|------|-----------------|
| 0 | Tartarus Reese | reese | two saws 35 cents apart, dark filter, slow cutoff drift, legato glide |
| 1 | Etna Sub | sub bass | VCO 2 triangle, filter open, light S-curve drive for small speakers, legato glide |
| 2 | Echidna Purr | classic analogue bass | square + saw 7 cents apart, 24 dB at 320 Hz, envelope pluck, velocity to cutoff |
| 3 | Orthrus Acid | acid line | one saw, resonance 84, envelope decay ~300 ms with no sustain, strong velocity accent, slide on overlapping notes, drive, dotted-1/8 delay |
| 4 | Chimera Growl | FM growl / wobble | WAVE near FM, an 1/8 LFO on cutoff and wave that restarts with each note, drive |
| 5 | Gaia Rumble | techno rumble | dark triangle, short decay into a long low-cut hall |
| 6 | Kerberos Kick | synth kick | triangle with an ENV modulator pitch drop of 24 to 36 semitones in 40 ms, no sustain |
| 7 | Ouranos Talk | talking wobble bass | an 1/8 filter wobble whose speed swings over 2 bars (M2 on M1's rate), random vowel shifts on WAVE, fold drive |
| 8 | Ladon Pluck | pluck / arp | square-ish wave, short filter and amp envelopes, high key tracking, chorus, dotted-1/8 ping-pong |
| 9 | Sphinx Riddle | sample-and-hold sequence | RANDOM 1/16 steps on cutoff, resonance 55, dotted-1/8 delay |
| 10 | Hydra Steps | one-key arpeggio | STEP modulator: 8 steps 0 12 7 0 3 12 10 7 at 1/16, a gate LFO on VCA |
| 11 | Seq Pentatonic Run | one-key sequence | 16 steps up and down the minor pentatonic (0 3 5 7 10 12 15 ...), 1/16 gate, dotted-1/8 ping-pong |
| 12 | Seq Octave Bass | one-key bass sequence | the disco / house octave bass on root, fourth and fifth (0 12 0 12 ... 5 17 ... 7 19), short 1/16 plucks |
| 13 | Seq Acid Polymeter | one-key acid line | a 16-step acid line, its filter accents on a 7-step loop (a polymeter: the accents land somewhere new each bar), resonance 78 |
| 14 | Seq Minor Progression | one-key chord arpeggio | the i - VI - III - VII minor progression, each chord arpeggiated for a beat, 1/16 gate, chorus, ping-pong |
| 15 | Hundred Heads | fat saw lead | two saws 12 cents apart, delayed vibrato (~5.5 Hz), ping-pong delay |
| 16 | Siren Square | hollow square lead | square with slow wave drift, chorus, 1/4 delay |
| 17 | Medusa Gaze | aggressive FM lead | an ENV modulator sweeps WAVE out of FM on each note, drive |
| 18 | Nyx Whistle | soft lead | triangle, short attack, soft reverb, vibrato on the wheel |
| 19 | Kronos Slide | portamento solo | saw + square, VCO 2 an octave up, glide on every note |
| 20 | Prometheus Rise | riser | a held note climbs for ~10 s: a slow ENV modulator opens filter, resonance and echo while vibrato fades in |
| 21 | Olympus Stab | poly chord stab | POLY on, two saws, quick filter decay, chorus, hall |
| 22 | Typhoeus Pump | poly pumping chords | POLY on, a 1/4 trapezoid on VCA (the sidechain pump), a 4-bar filter ride, ensemble, hall |
| 23 | Hesperides Pad | poly pad | POLY on, slow attack and release, slow filter breathing, ensemble, big hall |
| 24 | Aether Bloom | poly evolving pad | POLY on, VCO 2 a fifth up; each chord blooms open over 4 s, its tone turns over 4 bars, its space breathes against that |
| 25 | Selene Glass | poly glassy FM keys | POLY on, FM with VCO 2 an octave and a fifth up, bright on the strike and softening, a slow detune shimmer |
| 26 | Iris Keys | poly electric keys | POLY on, soft square with a triangle an octave up, a tine-like strike that settles, a free ~4.5 Hz tremolo on VCA, chorus, soft room |
| 27 | Nereid Tide | poly floating pad | POLY on, saws an octave apart through a resonant filter (42), slow attack and release, phaser, cloud reverb |
| 28 | Helios Gate | poly rhythmic chords | POLY on, hold a chord: a 16-step STEP pattern on VCA (negative level) chops it in 1/16s and darkens the shut steps, ensemble, dotted-1/8 ping-pong |
| 29 | Morpheus Tape | poly lo-fi keys | POLY on, soft square, a random tape wow on pitch (~15 cents) and a flutter between the VCOs, light crush, soft room |
| 30 | Pegasus Brass | poly brass | POLY on, two saws, a filter envelope that swells open on each chord (velocity makes it blare), delayed vibrato, ensemble, hall |
| 31 | Erebus Barber | drone | a fifth, an endless phaser, random drift on WAVE |
| 32 | Init | blank starting point | defaults |
| 33 | Scylla Rubber | funk bass | square + saw, resonant envelope snap, an ENV modulator bites the wave on each note, S-curve drive |
| 34 | Atlas Pulse | sub with an octave pulse | square and triangle an octave apart, the wave flips every 1/8 from the note, legato glide |
| 35 | Triton Reed | woody reed bass | triangle + square, a filter-FM blip on each note, legato glide |
| 36 | Cyclops Stomp | folded bass | saw into the fold drive, more fold on each attack (CUSTOM F11), a half-note filter breath |
| 37 | Icarus Scoop | soul lead | each note scoops up from a semitone under, delayed vibrato, dotted-1/8 ping-pong |
| 38 | Orpheus Song | singing lead | square into resonance 55, a 1/4 vowel wah fading in while held, vibrato, soft room |
| 39 | Daedalus Wings | harmony lead | saw doubled +12 and +7 by the pitch shifter, the harmony swelling over 2 bars, 1/4 ping-pong |
| 40 | Eris Unison | wide detuned lead | two saws whose detune breathes over 2 bars, ensemble, dotted-1/8 ping-pong |
| 41 | Pan Pipes | breathy pipe | triangle with a soft attack, a random filter-FM breath, delayed vibrato, Press to VCA, soft room |
| 42 | Calliope Harp | poly harp | POLY, plucked triangle + square with an octave, 1/8 ping-pong whose feedback swells over 2 bars |
| 43 | Thalia Mallet | poly wooden mallet | POLY, a short FM knock an octave up, dry decay, soft room |
| 44 | Euterpe Clav | poly funk clav | POLY, thin pulse through a high-pass, a quick resonant snap, a phaser whose speed sways |
| 45 | Clio Bells | poly bells | POLY, FM two octaves up, a long ring, a slow shimmer, a grain cloud an octave up |
| 46 | Hyperion Shimmer | poly shimmer pad | POLY, saws whose echo climbs octaves through the pitch shifter's feedback, big hall |
| 47 | Lethe Choir | poly choir | POLY, square + saw at resonance 62, a random vowel drift, a voice-like vibrato, ensemble, hall |
| 48 | Asteria Strings | poly strings | POLY, bright saws with a bowed attack, delayed vibrato, deep ensemble, hall |
| 49 | Boreas Wind | poly dark wind pad | POLY, resonant saws, slow random gusts on cutoff and resonance, barber-pole phaser, reversed grains |
| 50 | Hermes Ripple | poly chord ripple | POLY, hold a chord: a STEP line (0 12 7 12 0 19 12 7) ripples it in 1/16s, dotted-1/8 ping-pong |
| 51 | Moirai Thread | rolling bass | hold a note: a 3-step VCA pattern rolls it in 1/16s, accents in threes against the bar |
| 52 | Echo Cave | poly dub chord | POLY, a short stab into a long dotted-1/4 echo, its tone and feedback moving over 2 and 4 bars |

Sources for the recipes: Sound On Sound "Creating usable synth bass" and "Synth Secrets"; Syntorial's 303 bassline tutorial; MusicRadar tutorials on reese, acid and analogue-style kicks; the Steinberg HALion preset guideline (levels, naming, mod wheel on every preset).

## Movement built in

Every program moves on its own, the way a finished part in a track does. Most of the movement follows the MPC's tempo.

| Program | What moves |
|---|---|
| Tartarus Reese | cutoff breathes over 2 bars; the wave and resonance shift over 4 bars; VCO 2 drifts, so the beating never repeats |
| Etna Sub | an 808-style punch: each note starts 12 semitones up and falls in about 20 ms |
| Echidna Purr | each note bites harder (more drive), then relaxes; slight analogue drift |
| Orthrus Acid | the slow cutoff ride over 4 bars; resonance and envelope depth answer over 2 bars |
| Chimera Growl | the 1/8 wobble, grit (FFM) switching every half bar, more drive on the attack |
| Gaia Rumble | the reverb tail pumps in quarters; the low cut moves in sixteenths |
| Ouranos Talk | the wobble speeds up and slows down over 2 bars; WAVE glides to a new random "vowel" each quarter |
| Ladon Pluck | the filter opens and closes over 2 bars; echo throws swell each bar; slight drift |
| Sphinx Riddle | random 1/16 cutoff steps; resonance and cutoff wander over 4 bars |
| Hydra Steps | the 1/16 arpeggio and gate; the filter opens over 4 bars |
| Seq Pentatonic Run, Seq Minor Progression | the line and its 1/16 gate; the filter (and in Minor Progression the wave) swells over 2 bars |
| Seq Octave Bass | the line and its short plucks; the filter rides over 4 bars |
| Seq Acid Polymeter | the line; the 7-step accents drift against the bar; the filter rides over 4 bars while resonance answers |
| Hundred Heads | delayed vibrato; VCO 2 drifts; a hint of square on each attack |
| Siren Square, Medusa Gaze | delayed vibrato and analogue drift |
| Kronos Slide | delayed vibrato and drift; the filter opens and closes over 2 bars |
| Nyx Whistle | delayed vibrato and a random "breath" on pitch and brightness |
| Prometheus Rise | the 10 s climb (filter, resonance, echo), vibrato fading in over 5 s, drift |
| Olympus Stab | the house-stab filter ride over 4 bars; drift |
| Typhoeus Pump | the pump on every beat; the filter ride over 4 bars; the wave moves in dotted whole notes against it |
| Hesperides Pad | slow filter breathing, slow wave motion like pulse-width modulation, drift |
| Aether Bloom | the 4 s bloom on each chord; wave and resonance over 4 bars; space and VCO 2 detune in dotted whole notes |
| Selene Glass | a brighter, grittier strike that softens; VCO 2 shimmers slowly; the filter over 2 bars |
| Iris Keys | the tremolo; the filter wanders over 2 bars; drift |
| Nereid Tide | the cutoff floats on a slow chaos LFO, never the same twice; resonance and wave follow a lagged random; the phaser and VCO 2 swell over 4 bars |
| Helios Gate | the 16-step chop and its filter accents in tempo; the wave over 4 bars; the echo swells over 2 bars |
| Morpheus Tape | the random wow and the flutter between the VCOs; a 1-bar filter sway |
| Pegasus Brass | the swell on each chord; delayed vibrato; a 1-bar filter breath from each chord; drift |
| Erebus Barber | the endless phaser and a random wave drift |
| Scylla Rubber, Triton Reed, Cyclops Stomp | a bite on each note (wave, filter FM or fold); drift |
| Atlas Pulse | the 1/8 octave pulse from each note; the filter over 2 bars |
| Icarus Scoop, Orpheus Song | the scoop or the fading-in wah; delayed vibrato |
| Daedalus Wings, Eris Unison | the harmony or the detune swelling over 2 bars |
| Pan Pipes | a random breath on filter FM; delayed vibrato |
| Calliope Harp, Echo Cave | the echo's feedback (and in Echo Cave its tone) moving in bars |
| Thalia Mallet, Clio Bells | a brighter strike that settles; a slow wave turn or shimmer |
| Euterpe Clav | the phaser's speed swaying over 2 bars |
| Hyperion Shimmer | the octave shimmer rising and falling over 4 bars |
| Lethe Choir, Boreas Wind | random vowels or gusts, lagged so they glide |
| Asteria Strings | delayed vibrato; the tone moving slowly |
| Hermes Ripple, Moirai Thread | the 1/16 ripple or roll in tempo; the filter over 4 bars |

M3 carries the analogue drift in most programs, so M1 and M2 stay free for your own modulation where only M1 is used.

## Pressure and MPE

Every program sets how pressure plays it. With MPE off the pads' pressure (polyphonic aftertouch) or a keyboard's
aftertouch reaches AT>CUT, which most programs set (20 to 35 %). Every program also sets MPE Press and Slide (the
MPE tab), used while MPE is on: Press to CUTOFF in most, to RESO in the acid and burble sounds (it squelches), to
WAVE in the FM ones, to SPACE MIX in the rumble and the drone (pressing floods the space), to VCA in Nyx Whistle
(a breath swell); none in Kerberos Kick. Programs leave the MPE MIDI settings (MPE on, zone, channels, bend range)
alone while MPE is on: turning MPE on with the MPE tab's ON (or by the MPC) also turns MPE Parameter Lock on.

Step sequences: hold one key and the STEP modulator plays a 16-step line above it at 1/16 of the MPC's tempo,
restarting with each key; the steps are on the M1 / M2 tab (STEPS how many, EDIT to pick one, NOTE its pitch in
semitones, RANGE the semitones of the highest note: +24 at a CV level of 100, +12 at 50). Every built-in
sequence plays whole semitones as written.
