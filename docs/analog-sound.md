# How MooPhon emulates analogue sound

This page explains, stage by stage, what MooPhon does to sound like an analogue synthesizer: which analogue
behaviour each stage imitates, which digital technique does it, the actual numbers in the code, and what that
means for the sound. It is written for both musicians and developers. Every value below comes from
`src/MooPhon.cpp`, `src/mods.h`, `src/fx.h` and the SDK's `dsp/` headers; if the code changes, this page should
change with it.

MooPhon is a *behavioural* model, not a circuit simulation. We do not solve the equations of transistors and
capacitors. Instead we copy the things you hear: oscillators that are never quite in tune or in phase, a
4-pole filter whose resonance saturates instead of exploding, an input stage that thickens when pushed,
envelopes with capacitor-shaped curves, and voices that are each a little different. The modelled instrument is
referred to as "the reference hardware"; its circuit has not been published, so nothing here claims to be a
component-accurate copy of it.

## 1. Signal path

```
 per voice (1 in mono, 6 in poly)                                              shared by all voices
 ┌──────────────────────────────────────────────────────────────────────┐
 │ VCO1 square/pulse + saw ─┐                                             │
 │                          ├─ WAVE mix ─ input drive ─ 4-pole ladder ─ VCA ─┼─ x0.6 (poly) ─ FX1 ─ FX2 ─ SPACE ─ VOLUME ─ soft clip
 │ VCO2 triangle + saw ─────┘   (VCO LVL)   (ADAA tanh)   ▲      ▲      │         (HPF+dist) (mod) (echo/rev)
 │      │                                                 │      │      │
 │      └── triangle: FM of VCO1 (WAVE "FM"), FFM of cutoff (audio rate)  │
 │ analogue spread: static trims + slow drift on pitch, cutoff, width   │
 └──────────────────────────────────────────────────────────────────────┘
```

Two clocks run the engine:

- **Audio rate** (every sample): the four oscillators, VCO1's FM, the input drive, the ladder filter including
  audio-rate cutoff FM (FFM), both envelopes, the VCA and all effects.
- **Control rate** (every `kCtrl = 16` samples, about 0.33 ms at 48 kHz, roughly a 3 kHz update): pitch,
  filter coefficients, the three modulators, the per-voice drift and all parameter mapping. 16 samples is far
  faster than any envelope or LFO a person can hear stepping, and it keeps the expensive maths (`pow`, `tan`)
  out of the per-sample loop.

## 2. Oscillators

### What analogue does

An analogue VCO is a capacitor being charged and reset. Its saw and pulse edges are fast but finite, the
oscillator never stops running, and its pitch is set by an exponential converter that is close to, but never
exactly, 1 volt per octave.

### What MooPhon does

- **Band-limited waveforms: PolyBLEP.** A naive digital saw or square has an instantaneous jump, which
  contains harmonics above the Nyquist frequency; they fold back as inharmonic, metallic aliasing. Each
  oscillator uses the polynomial band-limited step (PolyBLEP) correction described by Välimäki and Huovilainen:
  in the one sample before and the one sample after each discontinuity, a two-segment second-order polynomial
  is added that rounds the jump into a short band-limited transition. This removes most audible aliasing at
  ordinary pitches for about 10-16 operations per sample, and also gives the edges a slight softness like a real
  capacitor reset.
- **Saw:** a phase ramp with one PolyBLEP correction at the reset.
- **Square / pulse (VCO1):** two corrected edges, pulse width clamped to 5-95 %. Width is 50 % on most WAVE
  positions and 30 % at the "FM" position, plus the voice's own static trim (see section 3).
- **Triangle (VCO2):** a band-limited 50 % square fed into a *leaky integrator*. Integrating a band-limited
  square gives a band-limited triangle (its corners are smooth, not sharp), and the leak bleeds off any DC.
  The leak slightly lowers the triangle's level at high pitches, much as a real integrator does.
- **Pitch:** exact exponential conversion, `hz = 440 * 2^((note - 69) / 12)`, recomputed at control rate.
  TUNE 2 offsets VCO2 by 0 to +24 semitones.

### Free-running phase

On a real synth the oscillators run all the time, so each note starts wherever the waveform happens to be.
Every note therefore has a slightly different attack, and two oscillators combine differently each time.

To save CPU, MooPhon does not run a silent voice's oscillators. Instead, when a note starts on a silent voice,
each VCO is started at a **random phase** (from the voice's random source). A note that retriggers a voice that is
still sounding (a fast repeat, a legato line, a retrigger in the release) keeps the running phase and does not
restart it. VCO1's square and saw share one phase, as do VCO2's triangle and saw, because on hardware each pair is
one oscillator core with two outputs. The result matches what free-running oscillators do: no two attacks are
identical, and you never hear the "every note starts at zero" click of a reset oscillator.

### WAVE morph and FM

WAVE crossfades through seven oscillator combinations, evenly spaced along the control:

| WAVE | 0 | 17 | 33 | 50 | 67 | 83 | 100 |
|---|---|---|---|---|---|---|---|
| Sound | VCO1 pulse, FM from VCO2 tri | VCO2 tri | square + tri | square | square + VCO2 saw | VCO2 saw | saw + saw |

Between two points every output level, VCO1's pulse width and the FM depth are interpolated linearly, so a
sweep is continuous, like turning a mixer rather than switching waveforms. Levels are not normalised: two
oscillators at 0.8 each sum hotter than one at 1.0, which pushes the input drive harder (section 4), as a
passive analogue mixer would.

At the "FM" end, VCO2's triangle modulates VCO1's pitch **exponentially** at audio rate, up to ±2 octaves at
full depth (`hz1 * 2^(2 * depth * tri)`), recomputed every sample. Exponential FM is what a VCO's pitch input
does when one oscillator drives it, and it gives the familiar slightly out-of-tune, clangorous analogue FM
sound rather than the clean bell tones of digital linear FM.

## 3. Analogue spread: each voice its own circuit

On a polyphonic analogue synth each voice is a separate circuit, hand-trimmed and slowly wandering with
temperature. No two voices are exactly alike, and that is a large part of why chords sound "wide" and alive.
MooPhon gives every voice a `Spread` with two parts.

**Static trims** (drawn once per voice, uniform distribution, like trimmer settings on a voice card):

| What | Range |
|---|---|
| VCO1 pitch | ±3 cents |
| VCO2 pitch | ±3 cents (independent of VCO1) |
| Filter cutoff | ±0.06 octave (about ±4 %) |
| VCO1 pulse width | ±0.015 (49 % to 51 % around a 50 % square) |

**Slow drift** (per voice, while the voice is sounding):

| What | Range |
|---|---|
| VCO1 pitch | ±1.5 cents |
| VCO2 pitch | ±1.5 cents (independent) |
| Filter cutoff | ±0.03 octave (about ±2 %) |

Every 0.4 to 2.0 seconds (random) each drift picks a new random target, and the current value follows it
through a one-pole lag with a time constant of about 0.8 s. The result is a wander, not a wobble: there is no
audible LFO rate, just pitch and brightness that never sit perfectly still.

Because the two VCOs of a voice have independent trims and drift, they are never exactly in unison even with
TUNE 2 at 0: SAW+SAW at zero detune still beats slowly, as it does on hardware. In poly mode, six voices playing
the same chord each sit a few cents apart, which gives the natural chorus of an analogue poly without any
effect.

**Reproducibility.** The random source is a small linear congruential generator (`Lcg`, the classic
1664525 / 1013904223 constants), seeded with a fixed value on every reset. The same project rendered twice
with the same MIDI gives the same output bit for bit, while still sounding "analogue" inside the render.
In mono mode only voice 0 plays, so a mono patch always has the same trim set; only the drift moves.

**Patch-level drift.** Several built-in programs add a deeper, slower drift on top: modulator M3 set to RANDOM
(about 0.18 Hz, with a lag of about 0.7 s) sent to VCO2's pitch by 4-8 cents. This is an ordinary, editable
modulation, not hidden engine behaviour.

## 4. Input drive into the filter

### What analogue does

On many analogue synths the oscillator mixer can be turned up past the point where the filter input stays
clean. The filter's input transistors then saturate softly: the waveform's peaks round off, low-order
harmonics are added, and the sound gets thicker and louder without sounding "distorted".

### What MooPhon does

VCO LVL scales the oscillator mix into a `tanh` saturator before the filter: the gain is `0.5 * 2 * VCO LVL`,
so a single full-scale oscillator reaches the curve at a peak of 0.5 at VCO LVL 50 % (nearly clean) and 1.0 at
100 % (clearly rounded); a two-oscillator mix goes further.

A saturator creates new harmonics, and in a digital system those above Nyquist alias. Instead of oversampling,
MooPhon uses **first-order antiderivative anti-aliasing (ADAA)** from Parker, Zavalishin and Le Bivic (DAFx
2016), re-implemented from the paper. Rather than evaluating `tanh(x)` at each sample, it evaluates the average
of `tanh` over the straight line between the previous and the current input:

```
y[n] = (F(x[n]) - F(x[n-1])) / (x[n] - x[n-1]),    F(x) = log(cosh(x)), the integral of tanh
```

`log cosh` is computed in a numerically stable form (`|x| + log1p(exp(-2|x|)) - log 2`), and when two inputs
are almost equal (difference under 0.001) the formula falls back to `tanh` of their midpoint. ADAA suppresses
aliasing considerably at the cost of half a sample of delay and two transcendental functions, which is much
cheaper than running the stage at 4x or 8x the sample rate.

## 5. The 4-pole ladder filter

### What analogue does

The classic transistor ladder is four one-pole low-pass stages in series, with the output fed back, inverted,
to the input. Turning the feedback (resonance) up creates a peak at the cutoff; at a loop gain of 4 the filter
oscillates on its own and becomes a sine-like source. The feedback passes through the input transistor pair,
which saturates: resonance therefore cannot grow without limit, it squashes into a warm, stable tone, and loud
inputs reduce the resonance. Turning resonance up also thins the bass, because the feedback subtracts low
frequencies.

### What MooPhon does

- **Zero-delay-feedback (TPT) structure.** Following Vadim Zavalishin's topology-preserving transform (as in
  *The Art of VA Filter Design*), each of the four stages is a trapezoidal-integrator one-pole, and the
  feedback loop is solved *instantaneously* in the same sample instead of being delayed by one sample. A
  one-sample delay in the feedback would detune the resonance and shift the self-oscillation point at high
  cutoffs; the TPT version keeps the cutoff and resonance where they should be across the whole range, and stays
  stable under fast modulation. The cutoff is prewarped with `g = tan(pi * fc / fs)`.
- **Saturating feedback.** The loop is first solved linearly to estimate the output, then the signal entering
  the first stage, `input - k * output`, is passed through `tanh` before running the four stages. That single
  saturator is where the ladder's characteristic behaviour comes from: self-oscillation settles at a fixed,
  rounded level, and a hot input visibly tames the resonance. (This is a one-step linearised solution, not an
  iterative solve of the full nonlinear equation; see section 10.)
- **Resonance range.** `k = 4.2 * RESON`, so self-oscillation starts at about 95 % RESON (k = 4) and 100 %
  gives a stable, saturated sine. Modulation may push RESON to 105 %.
- **Bass compensation.** The input is scaled by `1 + 0.35 k` inside the saturator. At full resonance this
  restores about 8 dB of the roughly 14 dB the feedback removes from the low end, so a resonant patch still has
  some body, and it also drives the input harder as resonance rises, which adds grit to high-resonance sounds.
- **Range.** Cutoff from 20 Hz to 20 kHz on the panel; after all modulation the filter is clamped to 10 Hz ..
  45 % of the sample rate.

### What moves the cutoff

All cutoff modulation is summed in **octaves**, then applied exponentially, the way an analogue filter's
exponential CV input works:

| Source | Amount |
|---|---|
| Filter envelope × ENV LEVEL | up to +8 octaves (ENV LEVEL 50 % = 4 octaves) |
| VCF TRACK | 100 % = 1 octave per octave, centred on MIDI note 60 |
| Velocity × VEL>CUT | ±1.5 octaves at 100 % |
| Mod wheel × WHEEL>CUT, aftertouch / breath × AT>CUT | up to +4 octaves each |
| Modulators (CUT destination) | ±5 octaves at level 100 |
| Voice spread | trim ±0.06 + drift ±0.03 octave |

This sum is evaluated at control rate (every 16 samples).

### FFM: audio-rate filter FM

VCF FFM sends VCO2's triangle to the cutoff **every sample**, up to ±3 octaves at full amount. The filter's
coefficient is multiplied by `2^fm` (computed with a fast polynomial `exp2`, accurate to about 0.1 %) and
clamped below Nyquist. Because the modulator is at audio rate and locked to the oscillator, it produces new
sidebands rather than a sweep: the growling, vocal, metallic tones of analogue filter FM.

## 6. Envelopes and VCA

### What analogue does

Analogue ADSRs charge and discharge a capacitor through resistors, so every stage is an exponential curve.
The attack typically charges towards a voltage *above* the switching point, so it is fairly straight and snaps
into the decay; decay and release fall quickly at first and then slow down.

### What MooPhon does

- **RC-shaped curves.** Each stage is a one-pole recursion towards a target. The attack aims 30 % above full
  level (target 1.3) and switches to decay on reaching 1.0, giving the near-linear, fast-finishing analogue
  attack. Decay and release aim very slightly past their goal (ratio 0.0001), which makes them almost purely
  exponential. Release ends when the level falls below 0.0005 (-66 dB).
- **No click on retrigger.** A new note starts the attack from the envelope's current level, as a capacitor
  would, instead of jumping to zero.
- **Times** run from 1 ms to 10 s on a logarithmic control. FILTER TIME and AMP TIME scale all four stages of
  their envelope together, from 10x slower to 6x faster.
- **VCA.** The amp envelope plus any VCA modulation passes through a 3 ms one-pole smoother before it
  multiplies the signal, like the small time constant of an analogue VCA's control path. It removes clicks from
  very fast attacks and stepped modulation. VCA LVL and velocity (VEL>VCA) set the voice's level.

The filter envelope runs every sample, but its effect on the cutoff is picked up at control rate.

## 7. Glide, vibrato and modulators

- **Glide** is a one-pole lag on the note number (in semitones), up to 2 s. Lagging the pitch *before* the
  exponential conversion is exactly how an analogue portamento works: an RC filter on the keyboard voltage. It
  gives the typical shape, fast at first then easing into the note, and a time that does not depend on the
  interval. The glide runs every sample; the oscillators pick up the new pitch every 16 samples.
- **Mod-wheel vibrato:** a 5.5 Hz sine, up to ±50 cents.
- **Modulators** M1-M3 are digital by design (LFO, ENV, RANDOM, STEP), but two of them behave like analogue
  modules: ENV uses the same RC-shaped envelope as the voice, and RANDOM is a sample-and-hold followed by a lag
  (slew) of up to 2 s, the classic "smoothed random" patch.

## 8. Effects and output

The effects are digital, but several of their details keep the analogue feel:

- **Soft-limited feedback loops.** The chorus, flanger, phaser, delay, ping-pong and cloud reverb pass their
  feedback (or the signal they write into the delay line) through `tanh`. Turning feedback up makes the repeats
  thicken and compress, like a tape or bucket-brigade echo, instead of building up to digital overload.
- **Delay time glides.** When a delay time changes, the read position follows through a slow one-pole, so the
  repeats bend in pitch, as on a tape delay, rather than jumping or clicking.
- **Ensemble** uses three modulated taps 120° apart plus a fast shallow vibrato, the structure of classic
  string-ensemble choruses.
- **FX1** is a resonant 2-pole high-pass (Andy Simper's trapezoidal state-variable filter, resonance kept below
  self-oscillation) followed by memoryless waveshapers (hard clip, sine fold, tanh S-curve, triangle fold,
  rectify-and-fold) and a bit crusher.
- **Output.** The voices are summed (scaled by 0.6 in poly so a chord sits near the level of one note), the
  effects run, VOLUME is applied through a 10 ms smoother, and a cubic soft clipper `x - (4/27) x^3` keeps the
  output within ±1. The soft clipper is gentle but not transparent: about -0.3 dB at half scale and -1.4 dB at
  full scale, a slight analogue-style rounding of loud peaks. A fixed makeup gain (×1.98, which includes 0.8 dB
  for what the input drive rounds off) sets the level after the filter.

## 9. Why this combination sounds analogue

Much of what people hear as "analogue" is not one big effect but many small departures from perfection that
change from note to note:

1. **Attacks vary:** random start phases and drifting pitch mean no two notes are identical.
2. **Unisons move:** independent trims and drift make two oscillators, or six voices, beat slowly and
   irregularly.
3. **Loud means thick, not harsh:** the input drive and the ladder's saturating feedback add low-order
   harmonics and compress peaks, and anti-aliasing keeps those harmonics free of digital fold-back.
4. **Resonance behaves:** the zero-delay-feedback ladder resonates where it should, and its saturator holds
   self-oscillation at a musical level.
5. **Everything moves on curves:** envelopes, glide and cutoff modulation follow exponential, capacitor-like
   shapes, and modulation of pitch and cutoff is exponential (in octaves), as with analogue CV.

## 10. What we do not model (limitations)

Honest notes on where MooPhon simplifies:

- **No circuit simulation.** There is no component-level model (no transistor, OTA or diode equations, no
  per-stage component tolerances). The reference hardware's filter topology is not public; we use a ladder
  because it matches the published behaviour (4-pole, 24 dB/oct, self-oscillating).
- **One saturator in the ladder.** Hardware ladders saturate in every stage; ours saturates only at the
  feedback summing point, and the nonlinear loop is solved with a one-step linear estimate, not iteratively.
  The filter's `tanh` itself is not anti-aliased.
- **No oversampling anywhere.** The input drive uses ADAA; the ladder's saturator, the FX1 waveshapers, the bit
  crusher and the output soft clipper run at the base sample rate and can alias when driven hard, especially at
  high pitches.
- **PolyBLEP is a short correction.** It removes most, not all, aliasing; very high notes (and VCO1 under heavy
  FM) still carry some. The triangle loses a little level towards the top of the range.
- **Ideal pitch tracking.** The exponential conversion is exact. There is no high-frequency tracking error, no
  thermal model (drift is random, not temperature-driven), and VCO pulse width does not drift (it only has a
  static trim).
- **Ideal waveform shapes.** No saw reset curvature, overshoot, or pulse droop; no oscillator sync or
  cross-coupling between the two VCOs other than the FM described above.
- **No noise floor.** No hiss, hum, oscillator bleed through a closed VCA, or envelope "pop" is added.
- **Control-rate stepping.** Pitch, cutoff and modulator values update every 16 samples (about 0.33 ms). This is
  inaudible for normal modulation, but it is not continuous like analogue CV; only FFM and VCO1 FM run at
  audio rate.
- **Effects are digital designs.** The chorus and delay do not model bucket-brigade clock noise, companding or
  anti-imaging filters; the reverbs are feedback delay networks and a granular "cloud", not spring or plate
  models.
- **Not yet calibrated.** The spread amounts, drift rates, drive curve and envelope ranges are our own choices
  where the reference's documentation is silent; they can be calibrated later against recordings of the
  reference hardware (see `docs/design.md`, "Open questions").

## References

- V. Välimäki and A. Huovilainen, "Antialiasing oscillators in subtractive synthesis", IEEE Signal Processing
  Magazine, 2007 (polynomial band-limited step).
- V. Zavalishin, *The Art of VA Filter Design* (topology-preserving transform, zero-delay feedback filters).
- J. Parker, V. Zavalishin, E. Le Bivic, "Reducing the aliasing of nonlinear waveshaping using continuous-time
  convolution", DAFx 2016 (antiderivative anti-aliasing).
- A. Simper, technical papers on trapezoidal-integrated state-variable filters (the SDK's SVF, used by FX1's HPF).
