// MooPhon.cpp - a monophonic two-oscillator analogue-style synth for the MPC, by Moo.
//
// SPDX-License-Identifier: MIT
//
// Signal flow (docs/design.md):
//
//   VCO1 (square / pulse, saw) ─┐
//                               ├─ WAVE morph ─ VCO LVL ─ 24 dB ladder LPF ─ VCA ─ HPF ─ FX1 ─ FX2 ─ SPACE ─ VOLUME
//   VCO2 (triangle, saw)  ──────┘                   ▲   ▲                    ▲        (dist) (enh)  (refl)
//                                 FFM: VCO2 triangle → cutoff (audio rate)   amp ENV + VCA modulation
//
//   WAVE crossfades through seven oscillator combinations (kWavePoints below). FILTER TIME and AMP TIME scale the
//   four stages of their envelopes from 10x slower to 6x faster. Three modulators (src/mods.h), each LFO / ENV /
//   RANDOM / STEP, reach fixed destinations (CV, CV1, CV2, WAVE, CUT, VCA, FX1, FFM, FX2, SPACE) and three custom
//   targets each. Effects are in src/fx.h. MPE: per-note bend, Press and Slide to selectable destinations.
//
// Realtime: no allocation, locks or I/O in process(). Pitch, cutoff and modulators run at control rate (every
// kCtrl samples); per sample: four PolyBLEP oscillators, the anti-aliased input drive, the ladder (with FFM),
// the VCA and the effects. Each voice has its own analogue spread (static trims and a slow drift, see Spread)
// and its oscillators run free (no phase reset on a new note).

#include "mpc_plugin.h"
#include "dsp/math.h"
#include "dsp/oscillator.h"
#include "dsp/adsr.h"
#include "dsp/smoother.h"
#include "dsp/midi_cc.h"
#include "dsp/mpe.h"

#include "fx.h"
#include "mods.h"

#include <cmath>
#include <cstdio>
#include <functional>

using namespace mpc::dsp;

namespace {

constexpr float kPi = 3.14159265358979f;

// 2^x for |x| <= ~10, accurate to ~0.1 % (per-sample FFM).
inline float fastExp2(float x)
{
    x = mpc::clamp(x, -10.0f, 10.0f);
    const float fi = std::floor(x), f = x - fi;
    const float p = 1.0f + f * (0.6951786f + f * (0.2261204f + f * 0.0781633f));
    return std::ldexp(p, (int)fi);
}

// Zero-delay-feedback 4-pole ladder low-pass with a saturating feedback loop (V. Zavalishin's TPT structure).
class Ladder
{
public:
    void setSampleRate(double sr) { sr_ = (float)sr; }
    void reset() { s_[0] = s_[1] = s_[2] = s_[3] = 0.0f; }

    void set(float cutoffHz, float reso)
    {
        const float fc = mpc::clamp(cutoffHz, 10.0f, 0.45f * sr_);
        g_ = std::tan(kPi * fc / sr_);
        gMax_ = std::tan(kPi * 0.45f);
        k_ = 4.2f * mpc::clamp(reso, 0.0f, 1.05f);
    }

    // fm: octaves of cutoff modulation for this sample (FFM), 0 for none.
    float process(float x, float fm)
    {
        const float g = fm != 0.0f ? mpc::clamp(g_ * fastExp2(fm), 0.0001f, gMax_) : g_;
        const float G = g / (1.0f + g), inv = 1.0f / (1.0f + g);
        const float G2 = G * G, G4 = G2 * G2;
        const float sigma = G2 * G * s_[0] * inv + G2 * s_[1] * inv + G * s_[2] * inv + s_[3] * inv;
        const float y4 = (G4 * x + sigma) / (1.0f + k_ * G4);
        float u = fastTanh(x * (1.0f + 0.35f * k_) - k_ * y4);
        for (int i = 0; i < 4; ++i)
        {
            const float v = (u - s_[i]) * G;
            const float y = v + s_[i];
            s_[i] = flushDenormal(y + v);
            u = y;
        }
        return u;
    }

private:
    float sr_ = 44100.0f, g_ = 0.1f, gMax_ = 3.0f, k_ = 0.0f;
    float s_[4] = {0, 0, 0, 0};
};

// First-order antiderivative anti-aliased tanh (J. Parker, V. Zavalishin, E. Le Bivic, "Reducing the aliasing of
// nonlinear waveshaping using continuous-time convolution", DAFx 2016): y = (F(x) - F(x1)) / (x - x1) with
// F = log cosh, the integral of tanh. Re-implemented from the paper. Adds half a sample of delay.
class AdaaTanh
{
public:
    void reset() { x1_ = 0.0f; f1_ = 0.0f; }
    float process(float x)
    {
        const float f = logCosh(x), dx = x - x1_;
        const float y = std::fabs(dx) > 1.0e-3f ? (f - f1_) / dx : fastTanh(0.5f * (x + x1_));
        x1_ = x; f1_ = f;
        return y;
    }

private:
    static float logCosh(float x)      // log cosh x = |x| + log(1 + e^-2|x|) - log 2, stable for any x
    {
        const float a = std::fabs(x);
        return a + std::log1p(std::exp(-2.0f * a)) - 0.69314718f;
    }
    float x1_ = 0.0f, f1_ = 0.0f;
};

// Small deterministic random source for the voices' analogue spread (no allocation, realtime-safe).
struct Lcg
{
    uint32_t s = 0x1234567u;
    float uni() { s = s * 1664525u + 1013904223u; return (float)(s >> 8) * (1.0f / 16777216.0f); }   // 0..1
    float bi() { return 2.0f * uni() - 1.0f; }                                                         // -1..1
};

// The analogue spread of one voice: what makes six voices of the same patch sound like six circuits.
// Static trims (each voice its own calibration, like trimmers on a real voice card) plus a slow drift.
// Values are semitones (pitch), octaves (cutoff) and pulse width. [ours]
struct Spread
{
    float tune1 = 0.0f, tune2 = 0.0f, cut = 0.0f, pw = 0.0f;          // static trims
    float d1 = 0.0f, d2 = 0.0f, dc = 0.0f;                             // drift now
    float t1 = 0.0f, t2 = 0.0f, tc = 0.0f;                             // drift targets
    float hold = 0.0f;                                                 // seconds until new targets

    void trim(Lcg& r)
    {
        tune1 = 0.03f * r.bi(); tune2 = 0.03f * r.bi();                // +-3 cents
        cut = 0.06f * r.bi();                                          // +-0.06 octave
        pw = 0.015f * r.bi();
    }
    // dt: seconds since the last call (control rate)
    void drift(Lcg& r, float dt)
    {
        hold -= dt;
        if (hold <= 0.0f)
        {
            t1 = 0.015f * r.bi(); t2 = 0.015f * r.bi(); tc = 0.03f * r.bi();   // +-1.5 cents, +-0.03 octave
            hold = 0.4f + 1.6f * r.uni();
        }
        const float a = mpc::clamp(dt / 0.8f, 0.0f, 1.0f);            // ~0.8 s lag: a wander, not a wobble
        d1 += (t1 - d1) * a; d2 += (t2 - d2) * a; dc += (tc - dc) * a;
    }
    float semis1() const { return tune1 + d1; }
    float semis2() const { return tune2 + d2; }
    float octaves() const { return cut + dc; }
};

// One point of the WAVE morph: levels of each oscillator output, VCO1 pulse width, VCO2 -> VCO1 FM depth.
struct WavePoint { float sq1, saw1, pw, tri2, saw2, fm; };

// The order along the knob follows the panel design (glyphs around the WAVE ring).
constexpr WavePoint kWavePoints[] = {
    {1.0f, 0.0f, 0.30f, 0.0f, 0.0f, 1.0f},   // 0  square, FM from VCO2 triangle
    {0.0f, 0.0f, 0.50f, 1.0f, 0.0f, 0.0f},   // 1  VCO2 triangle
    {0.8f, 0.0f, 0.50f, 0.8f, 0.0f, 0.0f},   // 2  square + VCO2 triangle
    {1.0f, 0.0f, 0.50f, 0.0f, 0.0f, 0.0f},   // 3  square (top of the knob)
    {0.8f, 0.0f, 0.50f, 0.0f, 0.8f, 0.0f},   // 4  square + VCO2 saw
    {0.0f, 0.0f, 0.50f, 0.0f, 1.0f, 0.0f},   // 5  VCO2 saw
    {0.0f, 0.75f, 0.50f, 0.0f, 0.75f, 0.0f}, // 6  saw + saw
};
constexpr int kNumWavePoints = (int)(sizeof(kWavePoints) / sizeof(kWavePoints[0]));
const char* const kWaveNames[kNumWavePoints] = {"FM", "TRI 2", "SQR+TRI", "SQR", "SQR+SAW", "SAW 2", "SAW+SAW"};

inline WavePoint wavePoint(float w01)
{
    const float pos = mpc::clamp(w01, 0.0f, 1.0f) * (float)(kNumWavePoints - 1);
    const int i = mpc::clamp((int)pos, 0, kNumWavePoints - 2);
    const float t = pos - (float)i;
    const WavePoint& a = kWavePoints[i]; const WavePoint& b = kWavePoints[i + 1];
    return {a.sq1 + (b.sq1 - a.sq1) * t, a.saw1 + (b.saw1 - a.saw1) * t, a.pw + (b.pw - a.pw) * t,
            a.tri2 + (b.tri2 - a.tri2) * t, a.saw2 + (b.saw2 - a.saw2) * t, a.fm + (b.fm - a.fm) * t};
}

// 0..1 -> 1 ms .. 10 s (envelope stages)
inline float envMs(float t) { return std::pow(10000.0f, mpc::clamp(t, 0.0f, 1.0f)); }
// FILTER TIME / AMP TIME: -1 = 10x slower, +1 = 6x faster
inline float timeScale(float b) { return b < 0.0f ? std::pow(10.0f, -b) : std::pow(6.0f, -b); }

} // namespace

// Values the control rate computes for one voice.
struct Ctl { float hz1, hz2, fmDepth, ffm, vcoGain, vcaMod, amp, sq1, saw1, tri2, saw2; bool rest; };

// One voice: the whole analogue section, VCOs to VCA. Mono mode plays voice 0 only.
struct Voice
{
    PolyBlepOsc sq1, saw1, tri2, saw2;
    Ladder filter;
    AdaaTanh drive;     // the oscillator mix driving the filter input (VCO LVL sets how hard)
    Spread spread;
    ADSR amp, filt;
    Smoother glide, press, slide, vca;
    Smoother gain;      // velocity and VCA LVL: a new note's velocity on a sounding voice must not step the level
    int note = -1, channel = 0;
    float velocity = 1.0f, filtLevel = 0.0f;
    bool held = false, sustained = false, snapGain = true;
    uint32_t age = 0;
    Ctl c{};

    void prepare(double sr)
    {
        for (auto* o : {&sq1, &saw1, &tri2, &saw2}) o->setSampleRate(sr);
        sq1.setWave(Wave::Square); saw1.setWave(Wave::Saw); tri2.setWave(Wave::Triangle); saw2.setWave(Wave::Saw);
        filter.setSampleRate(sr);
        amp.setSampleRate(sr); filt.setSampleRate(sr);
        press.setTime(15.0f, sr); slide.setTime(15.0f, sr);
        vca.setTime(3.0f, sr); gain.setTime(5.0f, sr);
    }
    void reset()
    {
        amp.reset(); filt.reset(); filter.reset(); drive.reset();
        note = -1; channel = 0; velocity = 1.0f; filtLevel = 0.0f; held = sustained = false; age = 0; c = Ctl{};
        glide.snap(60.0f); press.snap(0.0f); slide.snap(0.0f); vca.snap(0.0f); gain.snap(0.0f); snapGain = true;
    }
    // Analogue VCOs run free: a new note starts wherever the oscillators happen to be. VCO1's square and saw
    // share one core, as do VCO2's triangle and saw.
    void startPhases(Lcg& r)
    {
        const float p1 = r.uni(), p2 = r.uni();
        sq1.resetPhase(p1); saw1.resetPhase(p1); tri2.resetPhase(p2); saw2.resetPhase(p2);
        filter.reset(); drive.reset();
        snapGain = true;    // from silence: the first control tick sets the level at once (no slowed attack)
    }
    void release() { amp.noteOff(); filt.noteOff(); }
};

// Output level of each built-in program in dB (VOLUME), in the order addPrograms() adds them. Matched by
// measuring each program's loudness in its own register (see docs/presets.md).
const float kProgramVolume[] = {-4.9f, -5.7f, -6.7f, -0.8f, -4.7f, 3.2f, 2.0f, -4.0f, 4.0f, -0.9f, -2.3f, -5.2f, -2.3f, -4.9f, 0.0f, -2.1f, -6.2f, -3.6f, -2.1f, -4.2f, -4.0f, 1.1f, -4.8f, -4.3f, -1.0f, 0.0f, -0.9f, -1.0f, -1.9f, -2.8f, -4.2f, 2.3f, -4.9f,
                                     -6.4f, -5.8f, -5.9f, -5.5f, -5.0f, -3.8f, 0.2f, -2.4f, -1.7f, -2.1f, -2.4f, -3.3f, -2.6f, -1.0f, -2.4f, -0.9f, -2.5f, -5.3f, -4.3f, 2.5f};

class MooPhon : public mpc::Plugin
{
public:
    // ---- parameters (order and ids are permanent once released) ------------------------------------------------
    enum Params
    {
        kVolume,                                                   // 0: master volume (nudged by the MPC on load)
        kWave, kTune2, kCutoff, kReson, kEgLevel, kFTime, kATime,  // the analogue section, panel order
        kFA, kFD, kFS, kFR, kAA, kAD, kAS, kAR,                    // filter ENV, amp ENV
        kGlide, kVcoLvl, kTrack, kFfm, kVcaLvl, kLegato, kBend,    // SET
        kHpfCut, kHpfRes, kFx1Type, kFx1Gain, kFx1Lvl, kFx1Mix,    // FX1
        kFx2Type, kFx2P1, kFx2P2, kFx2P3, kFx2P4, kFx2Mix,         // FX2
        kFx3Type, kFx3P1, kFx3P2, kFx3P3, kFx3P4, kFx3Mix, kFx3Sync, // SPACE (FX3 in the code)
        kVelCut, kVelVca, kWheelCut, kWheelWave, kAtCut,           // performance (MIDI menu on the reference)
        kPoly,                                                     // ours: mono (the reference) or 6-voice poly
        kModBase,                                                  // M1, M2, M3: kModBlock parameters each
        kModEnd = kModBase + 3 * 40,                               // the first parameter after the modulators
        kWheelVib = kModEnd,                                                 // ours: the mod wheel brings in vibrato
        kNextM1, kNextM2, kNextM3, kNextFx1, kNextFx2, kNextFx3,  // the white type buttons: 1 = step to the next type
        kWheel,                                                    // the mod wheel as a fader; CC1 moves it too
        kViz0,                                                     // read-only, kNumViz: the MPE VIEW tab (updateViz)
        kMidiLed = kViz0 + 9,                                      // read-only: the MIDI LED (0 / 1)
        kEnvView0,                                                 // read-only, 3 per envelope (filter, amp): its picture
        kPopL = kEnvView0 + 6, kPopR,                              // read-only: the panel knob shown in each OLED header
        kTuneView,                                                 // read-only: TUNE 2's range for the WAVE scope
        kStepRange0,                                               // read-only, 3: each STEP modulator's RANGE in semitones (24 = 0)
        kStepPos0 = kStepRange0 + 3,                                // read-only, 3: each STEP modulator's playing step (0..15)
        kPlayNote0 = kStepPos0 + 3,                                // read-only, 3: that playing step in semitones (24 = 0, 49 rest)
        kStepNotes0 = kPlayNote0 + 3,                              // read-only, 3: 1 = a STEP that plays notes (any CV level)
        kNumParams = kStepNotes0 + 3
    };
    // Offsets inside a modulator block.
    enum ModParam { mMode, mP1, mP2, mP3, mKey, mBpm, mDepth, mDest, mLvl0, mCustom0 = mLvl0 + 13, mStep0 = mCustom0 + 3, kModBlock = mStep0 + 16 };
    static_assert(kModBlock == 40, "modulator block size");

    // Fixed destinations (the DEST list) and the custom-target list.
    enum Dest { dCV, dCV1, dCV2, dWave, dCut, dVca, dFx1, dFfm, dFx2, dFx3, dC1, dC2, dC3, kNumDests };
    enum Custom { cOff, cRes, cHpf, cEgl, cVft, cAet, cVco, cF11, cF12, cF21, cF22, cF23, cF24, cF31, cF32, cF33, cF34,
                  cM1R, cM2R, cM3R, kNumCustom };
    enum MpeDest { kDestCutoff, kDestWave, kDestReso, kDestVca, kDestPitch, kDestFx3, kNumMpeDests };

    static int modParam(int m, int off) { return kModBase + m * kModBlock + off; }

    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo i;
        i.name = "MooPhon";
        i.vendor = "Moo";
        i.uniqueId = MPC_FOURCC('M', 'a', 'F', 'j');   // must match "uid" in plugin.json
        i.version = 1000;
        i.isInstrument = true;
        i.numInputs = 0;
        i.numOutputs = 2;
        return i;
    }

    MooPhon() : mpc::Plugin(makeInfo())
    {
        using namespace mpc;
        auto pct = [&](const char* id, const char* name, float def) { add(floatParam(id, name, 0.0f, 100.0f, def, "", 0)); };
        auto bip = [&](const char* id, const char* name, float def) { add(floatParam(id, name, -100.0f, 100.0f, def, "", 0)); };

        add(floatParam("vol", "Volume", -40.0f, 6.0f, -4.0f, "dB", 1));
        pct("wave", "Wave", 50.0f);
        add(floatParam("tune2", "Tune 2", 0.0f, 24.0f, 0.0f, "st", 2));   // 0 .. +2 octaves
        add(logParam("cutoff", "Cutoff", 20.0f, 20000.0f, 750.0f, "Hz", 0));
        pct("reson", "Reson", 20.0f);
        pct("eglevel", "Env Level", 40.0f);   // id kept: "eglevel"
        bip("ftime", "Filter Time", 0.0f);
        bip("atime", "Amp Time", 0.0f);
        pct("fa", "Filt Attack", 0.0f);   pct("fd", "Filt Decay", 45.0f); pct("fs", "Filt Sustain", 30.0f); pct("fr", "Filt Release", 40.0f);
        pct("aa", "Amp Attack", 0.0f);    pct("ad", "Amp Decay", 50.0f);  pct("as", "Amp Sustain", 80.0f);  pct("ar", "Amp Release", 35.0f);
        pct("glide", "Glide", 0.0f);
        pct("vcolvl", "VCO Lvl", 70.0f);
        pct("track", "VCF Track", 50.0f);
        pct("ffm", "VCF FFM", 0.0f);
        pct("vcalvl", "VCA Lvl", 80.0f);
        add(boolParam("legato", "Legato", false));
        add(intParam("bend", "Bend Range", 1, 12, 2, "st"));
        // FX1
        pct("hpfcut", "HPF Cut", 0.0f);
        pct("hpfres", "HPF Res", 0.0f);
        add(choiceParam("fx1type", "FX1 Type", {"Hard Clip", "Foldback", "S-Curve", "Tri Clip", "Shred", "Bitcrush"}, 2));
        pct("fx1gain", "FX1 Gain", 30.0f);
        pct("fx1lvl", "FX1 Lvl", 70.0f);
        pct("fx1mix", "FX1 Mix", 0.0f);
        // FX2: P1..P4 are generic; their meaning follows FX2 Type (formatValue, the UI's labels)
        add(choiceParam("fx2type", "FX2 Type", {"Chorus", "Ensemble", "Flanger", "Phaser", "Pitch"}, 0));
        pct("fx2p1", "FX2 P1", 50.0f); pct("fx2p2", "FX2 P2", 30.0f); pct("fx2p3", "FX2 P3", 60.0f); pct("fx2p4", "FX2 P4", 0.0f);
        pct("fx2mix", "FX2 Mix", 0.0f);
        // SPACE (the reference's FX3)
        add(choiceParam("fx3type", "Space Type", {"Delay", "Ping Pong", "Large Rev", "Soft Rev", "Cloud Rev"}, 2));
        pct("fx3p1", "Space P1", 0.0f); pct("fx3p2", "Space P2", 24.0f); pct("fx3p3", "Space P3", 51.0f); pct("fx3p4", "Space P4", 50.0f);
        pct("fx3mix", "Space Mix", 0.0f);
        add(choiceParam("fx3sync", "Space Sync", {"Free", "BPM"}, 0));
        // Performance
        pct("velcut", "Vel>Cut", 30.0f);
        pct("velvca", "Vel>VCA", 50.0f);
        pct("wheelcut", "Wheel>Cut", 0.0f);
        pct("wheelwave", "Wheel>Wave", 40.0f);
        pct("atcut", "AT>Cut", 30.0f);
        add(boolParam("poly", "Poly", false));
        // M1..M3
        static const char* destIds[kNumDests] = {"cv", "cv1", "cv2", "wave", "cut", "vca", "fx1", "ffm", "fx2", "fx3", "c1", "c2", "c3"};
        static const char* destNames[kNumDests] = {"CV", "CV1", "CV2", "WAVE", "CUT", "VCA", "FX1", "FFM", "FX2", "SPACE", "1", "2", "3"};
        const std::vector<std::string> destList = {"CV", "CV1", "CV2", "WAVE", "CUT", "VCA", "FX1", "FFM", "FX2", "SPACE", "CUSTOM 1", "CUSTOM 2", "CUSTOM 3"};
        const std::vector<std::string> customList = {"OFF", "RES", "HPF", "ENV", "VFT", "AET", "VCO", "F11", "F12", "F21", "F22",
                                                     "F23", "F24", "SP1", "SP2", "SP3", "SP4", "M1R", "M2R", "M3R"};
        for (int m = 0; m < 3; ++m)
        {
            char id[24], name[32];
            const int n = m + 1;
            auto mk = [&](const char* sid, const char* sname) { std::snprintf(id, sizeof id, "m%d%s", n, sid); std::snprintf(name, sizeof name, "M%d %s", n, sname); };
            mk("mode", "Source"); add(choiceParam(strdupKeep(id), strdupKeep(name), {"LFO", "ENV", "RANDOM", "STEP"}, 0));
            mk("p1", "P1"); add(floatParam(strdupKeep(id), strdupKeep(name), 0.0f, 100.0f, 45.0f, "", 0));
            mk("p2", "P2"); add(floatParam(strdupKeep(id), strdupKeep(name), 0.0f, 100.0f, 0.0f, "", 0));
            mk("p3", "P3"); add(floatParam(strdupKeep(id), strdupKeep(name), 0.0f, 100.0f, 50.0f, "", 0));
            mk("key", "Key Sync"); add(boolParam(strdupKeep(id), strdupKeep(name), false));   // restart with each note
            mk("bpm", "BPM Sync"); add(boolParam(strdupKeep(id), strdupKeep(name), false));   // rates are note values
            mk("depth", "Depth"); add(floatParam(strdupKeep(id), strdupKeep(name), 0.0f, 100.0f, 100.0f, "%", 0));   // ours: scales every level
            mk("dest", "Dest"); add(choiceParam(strdupKeep(id), strdupKeep(name), destList, 4));
            for (int d = 0; d < kNumDests; ++d)
            {
                std::snprintf(id, sizeof id, "m%dl%s", n, destIds[d]);
                std::snprintf(name, sizeof name, "M%d>%s", n, destNames[d]);
                add(floatParam(strdupKeep(id), strdupKeep(name), -100.0f, 100.0f, 0.0f, "", 0));
            }
            for (int c = 0; c < 3; ++c)
            {
                std::snprintf(id, sizeof id, "m%dc%d", n, c + 1);
                std::snprintf(name, sizeof name, "M%d Custom %d", n, c + 1);
                add(choiceParam(strdupKeep(id), strdupKeep(name), customList, 0));
            }
            for (int s = 0; s < moophon::Modulator::kMaxSteps; ++s)
            {
                std::snprintf(id, sizeof id, "m%ds%d", n, s + 1);
                std::snprintf(name, sizeof name, "M%d Step %d", n, s + 1);
                add(floatParam(strdupKeep(id), strdupKeep(name), 0.0f, 100.0f, 0.0f, "", 0));
            }
        }
        pct("wheelvib", "Wheel>Vib", 50.0f);
        {
            static const char* const nextIds[6] = {"m1next", "m2next", "m3next", "fx1next", "fx2next", "fx3next"};
            static const char* const nextNames[6] = {"M1 Next", "M2 Next", "M3 Next", "FX1 Next", "FX2 Next", "Space Next"};
            for (int k = 0; k < 6; ++k)
            {
                mpc::Param next = boolParam(nextIds[k], nextNames[k], false);
                next.automatable = false;                          // a press; the type it steps to is what is recorded
                add(next);
            }
        }
        pct("wheel", "Mod Wheel", 0.0f);
        {
            // the MPE VIEW tab's read-outs, written by updateViz(); never recorded
            static const char* const ids[kNumViz] = {"vizpos", "vizpress", "vizslide", "vizbend", "viznote",
                                                     "vizpnow", "vizpbase", "vizsnow", "vizsbase"};
            static const char* const names[kNumViz] = {"Viz Pos", "Viz Press", "Viz Slide", "Viz Bend", "Viz Note",
                                                       "Viz Press Now", "Viz Press Base", "Viz Slide Now", "Viz Slide Base"};
            static const int lo[kNumViz] = {0, 0, 0, -96, 0, 0, 0, 0, 0};
            static const int hi[kNumViz] = {kVizCells * kVizCells, 100, 100, 96, 128, 100, 100, 100, 100};
            for (int k = 0; k < kNumViz; ++k)
            {
                mpc::Param v = intParam(ids[k], names[k], lo[k], hi[k], 0, "");
                v.automatable = false;
                add(v);
            }
        }
        {
            mpc::Param midi = boolParam("midiled", "MIDI LED", false);
            midi.automatable = false;                              // written by the plugin, never recorded
            add(midi);
        }
        {
            // the FILTER / AMP tab's envelope pictures: per envelope the attack (0..7), decay and sustain
            // (decay * 11 + sustain) and release (release * 11 + sustain), see updateEnvViews()
            static const char* const ids[6] = {"fenva", "fenvds", "fenvr", "aenva", "aenvds", "aenvr"};
            static const char* const names[6] = {"Filt Env A", "Filt Env DS", "Filt Env R", "Amp Env A", "Amp Env DS", "Amp Env R"};
            for (int k = 0; k < 6; ++k)
            {
                mpc::Param v = intParam(ids[k], names[k], 0, k % 3 == 0 ? kEnvSteps - 1 : kEnvSteps * 11 - 1, 0, "");
                v.automatable = false;                             // a picture of the envelope, never recorded
                add(v);
            }
        }
        {
            // the OLED's two headers: 0 = the half's own title, k = the panel knob kPopKnobs[k - 1] and its value
            // while it turns (updatePops)
            mpc::Param l = intParam("popl", "Pop Left", 0, kNumPopKnobs, 0, ""), r = intParam("popr", "Pop Right", 0, kNumPopKnobs, 0, "");
            l.automatable = false; r.automatable = false;
            add(l); add(r);
        }
        {
            // the WAVE scope under the WAVE knob: which of its pictures (one per TUNE 2 range) shows (updateTuneView)
            mpc::Param t = intParam("tuneview", "Tune View", 0, kNumTuneView - 1, 0, "");
            t.automatable = false;
            add(t);
        }
        for (int m = 0; m < 3; ++m)
        {
            // a STEP modulator going to pitch: its RANGE in semitones, 24 = 0, which picks the NOTE picture the skin
            // shows for VALUE (that picture is bound to VALUE itself, so the MPC's knob overlay reads VALUE)
            static const char* ids[3] = {"m1range", "m2range", "m3range"};
            static const char* names[3] = {"M1 Range", "M2 Range", "M3 Range"};
            mpc::Param n = intParam(ids[m], names[m], 0, 2 * kNoteRange, kNoteRange, "");
            n.automatable = false;
            add(n);
        }
        for (int m = 0; m < 3; ++m)
        {
            // the running step under a STEP modulator's screen, where SYNC would be (updateStepEdit)
            static const char* ids[3] = {"m1pos", "m2pos", "m3pos"};
            static const char* names[3] = {"M1 Pos", "M2 Pos", "M3 Pos"};
            mpc::Param n = intParam(ids[m], names[m], 0, moophon::Modulator::kMaxSteps - 1, 0, "");
            n.automatable = false;
            add(n);
        }
        for (int m = 0; m < 3; ++m)
        {
            // beside the running step: the semitones it plays, with DEST on CV, CV1 or CV2 (updateStepEdit)
            static const char* ids[3] = {"m1playnote", "m2playnote", "m3playnote"};
            static const char* names[3] = {"M1 Play Note", "M2 Play Note", "M3 Play Note"};
            mpc::Param n = intParam(ids[m], names[m], 0, 2 * kNoteRange + 1, kNoteRange, "");
            n.automatable = false;
            add(n);
        }
        for (int m = 0; m < 3; ++m)
        {
            // a STEP that plays notes (any CV, CV1, CV2 level): always KEY, shown lit and fixed (updateStepEdit)
            static const char* ids[3] = {"m1notes", "m2notes", "m3notes"};
            static const char* names[3] = {"M1 Notes", "M2 Notes", "M3 Notes"};
            mpc::Param n = intParam(ids[m], names[m], 0, 1, 0, "");
            n.automatable = false;
            add(n);
        }
        buildCcMap();
        if (numParams() != kNumParams) mpc::log("MooPhon: parameter count mismatch (%d vs %d)\n", numParams(), (int)kNumParams);

        addPrograms();

        // MPE: the standard parameters, appended LAST.
        mpc::MpeOptions o;
        o.destinations = {"Cutoff", "Wave", "Reso", "VCA", "Pitch", "Space Mix"};   // == MpeDest
        o.pressDest = kDestCutoff; o.pressDepth = 50.0f;
        o.slideDest = kDestWave;   o.slideDepth = 60.0f;
        enableMpe(o);

        // A new instance starts on program 0 itself, not on the parameters' own defaults: the MPC names program 0
        // from the start but does not always apply it, so the first sound would differ from re-selecting it.
        setProgram(0);
    }

    // ---- lifecycle ---------------------------------------------------------------------------------------------
    void prepare(double sampleRate, int /*maxBlockSize*/) override
    {
        sr_ = (float)sampleRate;
        for (auto& v : voices_) v.prepare(sampleRate);
        controllers_.prepare(sampleRate, 10.0f);
        volume_.setTime(10.0f, sampleRate);
        wheel_.setTime(10.0f, sampleRate);
        for (auto& m : mod_) m.prepare(sr_, kCtrl);
        fx1_.prepare(sr_); fx2_.prepare(sr_); fx3_.prepare(sr_);
        reset();
    }

    void reset() override
    {
        for (auto& v : voices_) v.reset();
        rng_ = Lcg{};                                       // the same spread after every reset: renders repeat
        for (auto& v : voices_) { v.spread = Spread{}; v.spread.trim(rng_); }
        controllers_.reset(); mpeIn_.reset();
        for (auto& m : mod_) m.reset();
        midiBlinkLeft_ = getBool(kMidiLed) ? (int)(0.06f * sr_) : 0;   // a loaded state's LED finishes its blink
        popQuiet_ = (int)(0.5f * sr_);                      // loading (and the host's nudge of Volume) shows nothing
        // a loaded state's knob pop-up finishes its hold, as the MIDI LED finishes its blink
        for (int k = 0; k < 2; ++k) popHold_[k] = getInt(k == 0 ? kPopL : kPopR) > 0 ? (int)(kPopHoldMs * 0.001f * sr_) : 0;
        for (int m = 0; m < 3; ++m) { stepSel_[m] = -1; noteShown_[m] = getInt(kStepRange0 + m); posShown_[m] = mod_[m].currentStep(); playShown_[m] = getInt(kPlayNote0 + m); notesShown_[m] = getInt(kStepNotes0 + m); }
        fx1_.reset(); fx2_.reset(); fx3_.reset();
        numHeld_ = 0; sustainPedal_ = false; releasePending_ = false;
        lastNote_ = -1; bend_ = 0.0f; ctrl_ = 0; ageCounter_ = 0;
        for (float& r : modRate_) r = 0.0f;
        vibPhase_ = 0.0f; breath_ = 0.0f;
        for (float& a : polyAt_) a = 0.0f;
        wheel_.snap(get(kWheel) * 0.01f);
        volume_.snap(dbToGain(get(kVolume)));
    }

    // ---- audio -------------------------------------------------------------------------------------------------
    void process(mpc::ProcessContext& ctx) override
    {
        readSettings(ctx);
        int pos = 0;
        for (int e = 0; e < ctx.numMidiEvents; ++e)
        {
            const mpc::MidiEvent& ev = ctx.midi[e];
            const int at = mpc::clamp(ev.sampleOffset, pos, ctx.numFrames);
            if (at > pos) { render(ctx, pos, at); pos = at; }
            handleMidi(ev);
        }
        render(ctx, pos, ctx.numFrames);
        updateMidiLed(ctx.numFrames);
        stepTypes();
        updateViz();
        updateEnvViews();
        updatePops(ctx.numFrames);
        updateTuneView();
        updateStepEdit();
    }

    // ---- value text ------------------------------------------------------------------------------------------
    bool formatValue(int index, float v, std::string& out) override
    {
        char b[48];
        auto num = [&](float x) { std::snprintf(b, sizeof b, "%d", (int)std::lround(x)); out = b; return true; };
        auto signedNum = [&](float x) { std::snprintf(b, sizeof b, "%+d", (int)std::lround(x)); if (std::lround(x) == 0) std::snprintf(b, sizeof b, "0"); out = b; return true; };
        switch (index)
        {
            case kWave:
            {
                const float pos = v / 100.0f * (float)(kNumWavePoints - 1);
                const int i = mpc::clamp((int)std::lround(pos), 0, kNumWavePoints - 1);
                std::snprintf(b, sizeof b, "%d %s", (int)std::lround(v), kWaveNames[i]); out = b; return true;
            }
            case kTune2: std::snprintf(b, sizeof b, "%+.2f st", v); out = b; return true;
            case kFTime: case kATime:
            {
                const float s = timeScale(v / 100.0f);
                std::snprintf(b, sizeof b, s >= 1.0f ? "x%.1f slow" : "x%.1f fast", s >= 1.0f ? s : 1.0f / s); out = b; return true;
            }
            case kFA: case kFD: case kFR: case kAA: case kAD: case kAR: return ms(envMs(v / 100.0f), out);
            case kGlide: return ms(glideMs(v / 100.0f), out);
            case kHpfCut:
                if (v < 0.5f) { out = "OFF"; return true; }
                return hz(moophon::logMap(v / 100.0f, 20.0f, 20000.0f), out);
            case kFx2P1: case kFx2P2: case kFx2P3: case kFx2P4: return fx2Text(index - kFx2P1, v, out);
            case kFx3P1: case kFx3P2: case kFx3P3: case kFx3P4: return fx3Text(index - kFx3P1, v, out);
            default: break;
        }
        if (index >= kModBase && index < kModEnd)
        {
            const int m = (index - kModBase) / kModBlock, off = (index - kModBase) % kModBlock;
            const int mode = getInt(modParam(m, mMode));
            const int dest = getInt(modParam(m, mDest));
            if (off == mP3 && mode == moophon::Modulator::Step && dest <= dCV2)   // NOTE: whole semitones inside RANGE
            {
                const float lv = get(modParam(m, mLvl0 + dest));
                if (stepRest(v * 0.01f, lv)) { out = "--"; return true; }   // a rest: no note
                const int st = (int)stepSemis(v * 0.01f, lv, 1.0f);
                if (st) std::snprintf(b, sizeof b, "%+d st", st); else std::snprintf(b, sizeof b, "0 st");
                out = b; return true;
            }
            if (off == mP1 || off == mP2 || off == mP3) return modText(m, mode, off, v, out);
            if (off >= mLvl0 && off < mLvl0 + 3 && mode == moophon::Modulator::Step)   // RANGE: whole semitones
            {
                const int st = (int)stepRange(v);
                if (st) std::snprintf(b, sizeof b, "%+d st", st); else std::snprintf(b, sizeof b, "0 st");
                out = b; return true;
            }
            if (off >= mLvl0 && off < mLvl0 + 3) { std::snprintf(b, sizeof b, "%.1f st", v * 0.24f); out = b; return true; }
            if (off >= mLvl0 && off < mCustom0) return signedNum(v);
            if (off >= mStep0) return num(v);
        }
        (void)num;
        return false;
    }

private:
    static constexpr int kCtrl = 16;
    static constexpr int kMaxHeld = 16;
    static constexpr int kVoices = 6;
    struct Held { int note, channel, velocity; };

    // ---- parameter helpers -------------------------------------------------------------------------------------
    std::vector<float> defaults_;
    std::vector<std::string> names_;   // keeps id / name strings alive for Param (const char*)

    void add(const mpc::Param& p) { addParam(p); defaults_.push_back(p.def); }
    const char* strdupKeep(const char* s) { names_.reserve(400); names_.emplace_back(s); return names_.back().c_str(); }

    static float glideMs(float t) { return 2000.0f * t * t; }
    // FREE 0, KEY 1, BPM 2, BPM KEY 3 (moophon::Modulator::Sync) from the two sync buttons
    int modSync(int m) const { return (getBool(modParam(m, mKey)) ? 1 : 0) + (getBool(modParam(m, mBpm)) ? 2 : 0); }
    static bool ms(float x, std::string& out)
    {
        char b[24];
        if (x >= 1000.0f) std::snprintf(b, sizeof b, "%.2f s", x / 1000.0f); else std::snprintf(b, sizeof b, "%d ms", (int)std::lround(x));
        out = b; return true;
    }
    static bool hz(float x, std::string& out)
    {
        char b[24];
        if (x >= 1000.0f) std::snprintf(b, sizeof b, "%.1f kHz", x / 1000.0f); else std::snprintf(b, sizeof b, "%d Hz", (int)std::lround(x));
        out = b; return true;
    }

    // FX2 P1..P4 names follow the type: CHORUS/ENSEMBLE/FLANGER DEPTH SPD WIDTH FEED, PHASER - SPD WIDTH FEED,
    // PITCH SEMI L, SEMI R, DAMP, FEED. Screen values: 0..100, -100..100 for SPD (phaser) and DAMP, semitones.
    bool fx2Text(int slot, float v, std::string& out)
    {
        char b[24];
        const int type = getInt(kFx2Type);
        if (type == moophon::Fx2::Pitch && slot < 2) { std::snprintf(b, sizeof b, "%+d", (int)std::floor(v / 100.0f * 24.0f - 12.0f + 0.5f)); }
        else if ((type == moophon::Fx2::Phaser && slot == 1) || (type == moophon::Fx2::Pitch && slot == 2)) std::snprintf(b, sizeof b, "%d", (int)std::lround(v * 2.0f - 100.0f));
        else if (type == moophon::Fx2::Phaser && slot == 0) std::snprintf(b, sizeof b, "-");
        else std::snprintf(b, sizeof b, "%d", (int)std::lround(v));
        out = b; return true;
    }
    // SPACE: DELAY L R FEED DAMP, PING PONG TIME - FEED DAMP, REVERBS PRE SIZE FEED DAMP, CLOUD TUNE SIZE FEED GRAIN.
    bool fx3Text(int slot, float v, std::string& out)
    {
        char b[24];
        const int type = getInt(kFx3Type);
        const bool time = (type == moophon::Fx3::Delay && slot < 2) || (type == moophon::Fx3::PingPong && slot == 0);
        if (time && getInt(kFx3Sync) == 1)
        {
            // the note values of Fx3::delayTime (fx.h)
            static const char* names[] = {"1/32", "1/16T", "1/32.", "1/16", "1/8T", "1/16.", "1/8", "1/4T", "1/8.", "1/4",
                                          "1/2T", "1/4.", "1/2", "1/2.", "1/1"};
            out = names[mpc::clamp((int)(v / 100.0f * 14.999f), 0, 14)]; return true;
        }
        if (time)
        {
            const float ms = std::pow(1000.0f, mpc::clamp(v / 100.0f, 0.0f, 1.0f));   // logMap(p, 1 ms, 1 s)
            if (ms >= 999.5f) out = "1 s";
            else { std::snprintf(b, sizeof b, "%d ms", (int)std::lround(ms)); out = b; }
            return true;
        }
        if (type == moophon::Fx3::Cloud && slot == 3) std::snprintf(b, sizeof b, "%d", (int)std::floor(v / 100.0f * 24.0f - 12.0f + 0.5f));
        else if (type != moophon::Fx3::Cloud && slot == 3) std::snprintf(b, sizeof b, "%d", (int)std::lround(v * 2.0f - 100.0f));
        else if (type == moophon::Fx3::PingPong && slot == 1) std::snprintf(b, sizeof b, "-");
        else std::snprintf(b, sizeof b, "%d", (int)std::lround(v));
        out = b; return true;
    }
    bool modText(int m, int mode, int off, float v, std::string& out)
    {
        char b[24];
        const float t = v / 100.0f;
        const int sync = modSync(m);
        const bool beat = sync == moophon::Modulator::Bpm || sync == moophon::Modulator::BpmKey;
        if (mode == moophon::Modulator::Lfo || mode == moophon::Modulator::Random)
        {
            if (off == mP1)
            {
                if (beat) { out = moophon::Modulator::divisionName(moophon::Modulator::division(t)); return true; }
                std::snprintf(b, sizeof b, "%.2f Hz", moophon::Modulator::freeHz(t)); out = b; return true;
            }
            if (mode == moophon::Modulator::Lfo && off == mP2)
            {
                static const char* w[] = {"TRI", "SQR", "25%", "TRAP", "CHAOS"};
                out = w[moophon::Modulator::wave(t)]; return true;
            }
            if (mode == moophon::Modulator::Lfo && off == mP3) { std::snprintf(b, sizeof b, "%d", (int)std::lround(v * 2.0f - 100.0f)); out = b; return true; }
        }
        if (mode == moophon::Modulator::Step)
        {
            if (off == mP1) { std::snprintf(b, sizeof b, "%d", moophon::Modulator::numSteps(t)); out = b; return true; }
            if (off == mP2) { std::snprintf(b, sizeof b, "%d", moophon::Modulator::stepIndex(t) + 1); out = b; return true; }
        }
        std::snprintf(b, sizeof b, "%d", (int)std::lround(v)); out = b; return true;
    }

    // ---- built-in programs -------------------------------------------------------------------------------------
    // ---- built-in programs ---------------------------------------------------------------------------------
    // Designed from common sound-design practice for each role (sources in docs/presets.md): basses dry and mono
    // in the low end, leads with restrained delay, velocity on the filter, the mod wheel always doing something.
    // Levels are matched by measurement (tools: host_sim render), poly sounds sit about 4 dB under mono ones.
    // Scales: envelope stage t -> 10^(4t/100) ms (25 = 10 ms, 50 = 100 ms, 62 = 300 ms, 75 = 1 s);
    // WAVE 0 FM, 17 TRI 2, 33 SQR+TRI, 50 SQR, 67 SQR+SAW, 83 SAW 2, 100 SAW+SAW; ENV LEVEL 50 = 4 octaves sweep.
    void addPrograms()
    {
        using P = std::vector<float>;
        // Every program carries the MPE parameters too (enableMpe() puts them right after ours): the MIDI section at
        // the MPE defaults (Lock, On, Zone, Channels, Bend Range: the MPC's own, kept while MPE is on, because the MPE
        // tab's ON locks them as it turns MPE on, as the MPC does), then Press and Slide as the sound wants them (default: Press to
        // CUTOFF +50, Slide to WAVE +60). With MPE off the pads' pressure reaches AT>CUT instead.
        auto program = [&](const char* name, const std::function<void(P&)>& edit)
        {
            P p = defaults_;
            p.insert(p.end(), {0.0f, 0.0f, 0.0f, 15.0f, 48.0f, 0.0f, 1.0f, (float)kDestCutoff, 50.0f, 1.0f, (float)kDestWave, 60.0f});
            edit(p);
            for (int m = 0; m < 3; ++m)                     // a STEP modulator's VALUE shows its edited step, as updateStepEdit keeps it
            {
                const float* b = p.data() + modParam(m, 0);
                auto g = [b](int off) { return b[off]; };
                if ((int)g(mMode) == moophon::Modulator::Step)
                    p[(size_t)modParam(m, mP3)] = g(mStep0 + moophon::Modulator::stepIndex(g(mP2) * 0.01f));
                p[(size_t)(kStepRange0 + m)] = (float)(stepRangeOf(g) + kNoteRange);
                p[(size_t)(kPlayNote0 + m)] = (float)noteCode(stepNoteOf(g, (int)p[(size_t)(kStepPos0 + m)]));
                p[(size_t)(kStepNotes0 + m)] = stepPlaysNotes(g) ? 1.0f : 0.0f;
            }
            addProgram(name, p);
        };
        auto press = [&](P& p, int dest, float depth)        // MPE Press: on (depth != 0), destination, depth %
        { p[kNumParams + 6] = depth != 0.0f ? 1.0f : 0.0f; p[kNumParams + 7] = (float)dest; p[kNumParams + 8] = depth; };
        auto slide = [&](P& p, int dest, float depth)        // MPE Slide, the same
        { p[kNumParams + 9] = depth != 0.0f ? 1.0f : 0.0f; p[kNumParams + 10] = (float)dest; p[kNumParams + 11] = depth; };
        // modulator m: source, P1..P3, key / bpm sync
        auto modSrc = [&](P& p, int m, int mode, float p1, float p2, float p3, bool key, bool bpm)
        {
            p[(size_t)modParam(m, mMode)] = (float)mode; p[(size_t)modParam(m, mP1)] = p1; p[(size_t)modParam(m, mP2)] = p2;
            p[(size_t)modParam(m, mP3)] = p3; p[(size_t)modParam(m, mKey)] = key ? 1.0f : 0.0f; p[(size_t)modParam(m, mBpm)] = bpm ? 1.0f : 0.0f;
        };
        // a destination level; the first one set also becomes the screen's DEST
        auto modTo = [&](P& p, int m, int dest, float lvl)
        {
            if (p[(size_t)modParam(m, mLvl0 + dest)] == 0.0f && std::fabs(lvl) > 0.0f)
            {
                bool first = true;
                for (int d = 0; d < kNumDests; ++d) if (p[(size_t)modParam(m, mLvl0 + d)] != 0.0f) first = false;
                if (first) p[(size_t)modParam(m, mDest)] = (float)dest;
            }
            p[(size_t)modParam(m, mLvl0 + dest)] = lvl;
        };
        // a step sequence on modulator m to pitch: semitones above the played note (0..24), one per 1/16, restarting
        // with each note; CV level 100 = 24 semitones for a step at 100
        auto seq = [&](P& p, int m, std::initializer_list<int> semis)
        {
            int k = 0;
            for (int st : semis) p[(size_t)modParam(m, mStep0 + k++)] = stepValue(st, 24);   // RANGE +24 (CV level 100)
            modSrc(p, m, 3, (float)(k - 1) * 100.0f / 15.0f, 0, 50, true, true); modTo(p, m, dCV, 100);
        };
        auto fEnv = [&](P& p, float a, float d, float s, float r) { p[kFA] = a; p[kFD] = d; p[kFS] = s; p[kFR] = r; };
        auto aEnv = [&](P& p, float a, float d, float s, float r) { p[kAA] = a; p[kAD] = d; p[kAS] = s; p[kAR] = r; };
        auto drive = [&](P& p, int type, float gain, float lvl, float mix) { p[kFx1Type] = (float)type; p[kFx1Gain] = gain; p[kFx1Lvl] = lvl; p[kFx1Mix] = mix; };
        // delay / ping-pong: synced times (43 = 1/8, 57 = dotted 1/8, 63 = 1/4), feedback %, damp (50 flat, <50 darker, >50 thinner)
        auto echo = [&](P& p, int type, float tl, float tr, float feed, float damp, float mix) {
            p[kFx3Type] = (float)type; p[kFx3Sync] = 1; p[kFx3P1] = tl; p[kFx3P2] = tr; p[kFx3P3] = feed; p[kFx3P4] = damp; p[kFx3Mix] = mix; };
        auto verb = [&](P& p, int type, float pre, float size, float feed, float damp, float mix) {
            p[kFx3Type] = (float)type; p[kFx3P1] = pre; p[kFx3P2] = size; p[kFx3P3] = feed; p[kFx3P4] = damp; p[kFx3Mix] = mix; };
        auto chorus = [&](P& p, int type, float depth, float rate, float width, float feed, float mix) {
            p[kFx2Type] = (float)type; p[kFx2P1] = depth; p[kFx2P2] = rate; p[kFx2P3] = width; p[kFx2P4] = feed; p[kFx2Mix] = mix; };
        // delayed vibrato on M1: triangle at ~5.5 Hz, fading in over fadeS seconds, depth in cents
        auto vibrato = [&](P& p, float fadeS, float cents) { modSrc(p, 0, 0, 73.5f, 0, 50.0f + fadeS * 10.0f, true, false); modTo(p, 0, dCV, cents / 24.0f); };
        // a custom target (CUSTOM 1..3) on modulator m
        auto custom = [&](P& p, int m, int slot, int target, float lvl) { p[(size_t)modParam(m, mCustom0 + slot)] = (float)target; modTo(p, m, dC1 + slot, lvl); };
        // slow analogue drift on M3: a lagged random walk on VCO 2's pitch, in cents
        auto drift = [&](P& p, float cents) { modSrc(p, 2, 2, 20, 60, 100, false, false); modTo(p, 2, dCV2, cents / 24.0f); };
        // LFO rate values: BPM 4 BAR 8, 2 BAR 14, 1 BAR 26, 1/2 38, 1/4 50, 1/8 66, 1/16 83; free 11 = 0.1 Hz, 28 = 0.3 Hz
        enum { kTri_ = 0, kSqr_ = 25, kPulse_ = 45, kTrap_ = 65, kChaos_ = 90 };   // LFO WAVE values
        enum { kHard, kFold, kSCurve, kTri, kShred, kCrush };
        enum { kChorus, kEnsemble, kFlanger, kPhaser, kPitch };
        enum { kDelay, kPing, kLarge, kSoft, kCloud };
        const float* lv = kProgramVolume;
        int n = 0;

        // Program 0 is what the MPC loads with the plugin, so it is the sound that should make the first impression.
        program("Tartarus Reese", [&](P& p) {     // reese: two saws 35 cents apart beating, slow filter drift
            p[kVolume] = lv[n++];
            p[kWave] = 100; p[kTune2] = 0.35f; p[kCutoff] = 650; p[kReson] = 15; p[kEgLevel] = 12; fEnv(p, 0, 54, 60, 50);
            aEnv(p, 0, 70, 100, 48); p[kGlide] = 20; p[kLegato] = 1; p[kTrack] = 20; p[kVelCut] = 20; p[kVelVca] = 15;
            p[kWheelCut] = 60; p[kWheelWave] = 0; p[kAtCut] = 25;
            press(p, kDestCutoff, 40); slide(p, kDestWave, 40);
            drive(p, kSCurve, 35, 50, 40);
            modSrc(p, 0, 0, 14, kTri_, 50, false, true); modTo(p, 0, dCut, 10);          // filter breathes over 2 bars
            modSrc(p, 1, 0, 8, kTri_, 50, false, true); modTo(p, 1, dWave, -12);          // SAW+SAW leans to SQR+SAW over 4 bars
            custom(p, 1, 0, cRes, 8);
            drift(p, 8); });                                                                // the beating never repeats

        // ---- basses: play around C1..C3, dry, no stereo effects on the low end -----------------------------------
        program("Etna Sub", [&](P& p) {           // sub: VCO2 triangle, a touch of drive for small speakers, legato slides
            p[kVolume] = lv[n++];
            p[kWave] = 20; p[kCutoff] = 1200; p[kReson] = 0; p[kEgLevel] = 8; fEnv(p, 0, 55, 0, 50);
            aEnv(p, 0, 75, 90, 49); p[kGlide] = 17; p[kLegato] = 1; p[kTrack] = 0;
            p[kVelCut] = 10; p[kVelVca] = 15; p[kWheelCut] = 30; p[kWheelWave] = 25;
            drive(p, kSCurve, 22, 55, 30);
            press(p, kDestCutoff, 30); slide(p, kDestWave, 0);                              // a sub keeps its shape
            modSrc(p, 0, 1, 0, 33, 0, true, false); modTo(p, 0, dCV, 50); });               // 808 punch: +12 st falling in ~20 ms
        program("Echidna Purr", [&](P& p) {       // the classic analogue bass: square + saw, 7 cents apart, envelope pluck
            p[kVolume] = lv[n++];
            p[kWave] = 67; p[kTune2] = 0.07f; p[kCutoff] = 320; p[kReson] = 18; p[kEgLevel] = 45; fEnv(p, 0, 60, 20, 50);
            aEnv(p, 0, 62, 85, 48); p[kTrack] = 40; p[kVelCut] = 35; p[kVelVca] = 20; p[kWheelCut] = 40; p[kWheelWave] = 0;
            p[kAtCut] = 20; press(p, kDestCutoff, 35);
            drive(p, kSCurve, 25, 60, 30);
            modSrc(p, 0, 1, 0, 58, 0, true, false); custom(p, 0, 0, cF11, 20);              // each note bites harder, then relaxes
            drift(p, 5); });
        program("Orthrus Acid", [&](P& p) {       // acid line: one saw, high resonance, accent on velocity, slide on overlap
            p[kVolume] = lv[n++];
            p[kWave] = 83; p[kCutoff] = 280; p[kReson] = 84; p[kEgLevel] = 58; fEnv(p, 0, 62, 0, 30);
            aEnv(p, 0, 70, 100, 32); p[kGlide] = 17; p[kLegato] = 1; p[kTrack] = 30;
            p[kVelCut] = 70; p[kVelVca] = 30; p[kWheelCut] = 50; p[kWheelWave] = 0; p[kAtCut] = 30;
            drive(p, kSCurve, 40, 50, 45);
            press(p, kDestReso, 40); slide(p, kDestCutoff, 50);                             // pressing squelches
            echo(p, kDelay, 57, 63, 31, 68, 18);
            modSrc(p, 0, 0, 8, kTri_, 50, false, true); modTo(p, 0, dCut, 14);           // the classic slow cutoff ride, 4 bars
            modSrc(p, 1, 0, 14, kTri_, 50, false, true); custom(p, 1, 0, cRes, -10);     // resonance answers over 2 bars
            custom(p, 1, 1, cEgl, 12); });
        program("Chimera Growl", [&](P& p) {      // FM growl: an 1/8 wobble on cutoff and wave, restarts with each note
            p[kVolume] = lv[n++];
            p[kWave] = 6; p[kCutoff] = 700; p[kReson] = 40; p[kEgLevel] = 25; fEnv(p, 0, 55, 30, 50);
            aEnv(p, 0, 70, 100, 45); p[kGlide] = 12; p[kLegato] = 1; p[kTrack] = 30; p[kVelCut] = 30; p[kVelVca] = 15;
            p[kWheelCut] = 40; p[kWheelWave] = 30; p[kAtCut] = 20;
            press(p, kDestWave, 45);                                                        // pressing pulls it out of FM
            drive(p, kSCurve, 45, 45, 50);
            modSrc(p, 0, 0, 68, 0, 50, true, true); modTo(p, 0, dCut, 25); modTo(p, 0, dWave, 12);
            modSrc(p, 1, 0, 38, kSqr_, 50, true, true); modTo(p, 1, dFfm, 20);           // grit switches every half bar
            modSrc(p, 2, 1, 0, 52, 0, true, false); custom(p, 2, 0, cF11, 25); });       // attack bite
        program("Gaia Rumble", [&](P& p) {        // techno rumble: dark triangle into a long, low-cut hall
            p[kVolume] = lv[n++];
            p[kWave] = 17; p[kCutoff] = 230; p[kReson] = 35; p[kVcaLvl] = 100; p[kVcoLvl] = 85; p[kEgLevel] = 22; fEnv(p, 0, 62, 0, 55);
            aEnv(p, 0, 70, 0, 58); p[kTrack] = 50; p[kVelCut] = 25; p[kVelVca] = 20; p[kWheelCut] = 40; p[kAtCut] = 20;
            press(p, kDestFx3, 50);                                                         // pressing floods the hall
            drive(p, kSCurve, 35, 55, 40);
            verb(p, kLarge, 0, 60, 45, 70, 28);
            modSrc(p, 0, 0, 50, kTrap_, 50, false, true); modTo(p, 0, dFx3, 18);         // the tail pumps in quarters
            modSrc(p, 1, 2, 83, 30, 60, false, true); custom(p, 1, 0, cHpf, 6); });       // restless low-cut, 1/16
        program("Kerberos Kick", [&](P& p) {      // a kick: VCO2 triangle with a 36-semitone pitch drop in 40 ms
            p[kVolume] = lv[n++];
            p[kWave] = 17; p[kCutoff] = 3000; p[kReson] = 0; p[kEgLevel] = 0; p[kTrack] = 0;
            aEnv(p, 0, 64, 0, 64); p[kVelCut] = 0; p[kVelVca] = 40; p[kWheelWave] = 0;
            press(p, kDestCutoff, 0); slide(p, kDestWave, 0);                               // a drum: no expression
            drive(p, kSCurve, 30, 60, 50);
            modSrc(p, 0, 1, 0, 40, 0, true, false); modTo(p, 0, dCV, 100); modTo(p, 0, dCV2, 50); });

        program("Ouranos Talk", [&](P& p) {       // talking wobble bass: a 1/8 filter wobble whose speed itself swings over
            p[kVolume] = lv[n++];                  // 2 bars (M2 on M1's rate), random vowel shifts on WAVE each 1/4
            p[kWave] = 75; p[kTune2] = 0.1f; p[kCutoff] = 380; p[kReson] = 55; p[kEgLevel] = 20; fEnv(p, 0, 58, 40, 50);
            aEnv(p, 0, 70, 100, 46); p[kGlide] = 12; p[kLegato] = 1; p[kTrack] = 30; p[kVelCut] = 25; p[kVelVca] = 15;
            p[kWheelCut] = 50; p[kWheelWave] = 25; p[kAtCut] = 25;
            press(p, kDestReso, 40); slide(p, kDestWave, 50);
            drive(p, kFold, 30, 50, 35);
            modSrc(p, 0, 0, 68, kTri_, 50, true, true); modTo(p, 0, dCut, 28);          // the wobble, 1/8 from each note
            modSrc(p, 1, 0, 15, kTri_, 50, false, true); custom(p, 1, 0, cM1R, 33);      // ... slows and speeds over 2 bars
            modSrc(p, 2, 2, 50, 25, 70, false, true); modTo(p, 2, dWave, 10); });      // vowels: random 1/4, gliding

        // ---- plucks and sequences --------------------------------------------------------------------------------
        program("Ladon Pluck", [&](P& p) {        // arp pluck: square, short envelopes, dotted-1/8 ping-pong
            p[kVolume] = lv[n++];
            p[kWave] = 55; p[kCutoff] = 800; p[kReson] = 30; p[kVcaLvl] = 100; p[kEgLevel] = 60; fEnv(p, 0, 54, 0, 52);
            aEnv(p, 0, 64, 0, 54); p[kTrack] = 70; p[kVelCut] = 45; p[kVelVca] = 30; p[kWheelCut] = 40; p[kWheelWave] = 0;
            p[kAtCut] = 25; press(p, kDestCutoff, 40); slide(p, kDestFx3, 50);
            chorus(p, kChorus, 40, 45, 70, 0, 15);
            echo(p, kPing, 57, 57, 38, 65, 25);
            modSrc(p, 0, 0, 14, kTri_, 50, false, true); modTo(p, 0, dCut, 10);          // arps open and close over 2 bars
            modSrc(p, 1, 0, 26, kTri_, 50, false, true); modTo(p, 1, dFx3, 10);          // echo throws swell each bar
            drift(p, 4); });
        program("Sphinx Riddle", [&](P& p) {      // sample-and-hold burble: random 1/16 steps on cutoff
            p[kVolume] = lv[n++];
            p[kWave] = 83; p[kCutoff] = 700; p[kReson] = 55; p[kVcaLvl] = 95; p[kEgLevel] = 30; fEnv(p, 0, 52, 40, 50);
            aEnv(p, 0, 70, 90, 50); p[kTrack] = 50; p[kVelCut] = 30; p[kWheelCut] = 40; p[kWheelWave] = 0;
            p[kAtCut] = 20; press(p, kDestReso, 40);
            modSrc(p, 0, 2, 85, 4, 100, true, true); modTo(p, 0, dCut, 30);
            echo(p, kDelay, 57, 63, 35, 38, 20);
            modSrc(p, 1, 0, 8, kTri_, 50, false, true); custom(p, 1, 0, cRes, 15); modTo(p, 1, dCut, 6); });
        program("Hydra Steps", [&](P& p) {        // hold one key: an 8-step 1/16 arpeggio (0 12 7 0 3 12 10 7), gated
            p[kVolume] = lv[n++];
            p[kWave] = 67; p[kTune2] = 0.06f; p[kCutoff] = 1100; p[kReson] = 30; p[kEgLevel] = 0;
            aEnv(p, 0, 70, 100, 50); p[kTrack] = 60; p[kVelVca] = 20; p[kWheelCut] = 50; p[kWheelWave] = 0;
            p[kAtCut] = 25; press(p, kDestCutoff, 45);
            modSrc(p, 0, 3, 47, 0, 50, true, true); modTo(p, 0, dCV, 50);
            const int semis[8] = {0, 12, 7, 0, 3, 12, 10, 7};                 // RANGE +12 (CV level 50)
            for (int k = 0; k < 8; ++k) p[(size_t)modParam(0, mStep0 + k)] = stepValue(semis[k], 12);
            modSrc(p, 1, 0, 85, 30, 50, true, true); modTo(p, 1, dVca, 80); modTo(p, 1, dCut, 6);
            echo(p, kPing, 57, 57, 30, 62, 20);
            modSrc(p, 2, 0, 8, kTri_, 50, false, true); modTo(p, 2, dCut, 14); });       // the sequence opens over 4 bars

        // Seq: hold one key; M1 plays a 16-step line at 1/16 above it (restarting with each key), M2 gates or accents
        // the steps. The lines use common moves: a minor-pentatonic run, an octave bass, an acid line against a 7-step
        // accent (a polymeter: the accent lands somewhere new each bar), and the i - VI - III - VII minor progression.
        program("Seq Pentatonic Run", [&](P& p) { // minor pentatonic up and down, a square pluck into a dotted-1/8 echo
            p[kVolume] = lv[n++];
            p[kWave] = 55; p[kCutoff] = 900; p[kReson] = 30; p[kEgLevel] = 0; p[kVcaLvl] = 100;
            aEnv(p, 0, 70, 100, 52); p[kTrack] = 60; p[kVelVca] = 20; p[kWheelCut] = 50; p[kWheelWave] = 0; p[kAtCut] = 25;
            seq(p, 0, {0, 3, 5, 7, 10, 12, 15, 12, 10, 7, 5, 3, 0, 3, 7, 10});
            modSrc(p, 1, 0, 85, kSqr_, 50, true, true); modTo(p, 1, dVca, 100); modTo(p, 1, dCut, 8);   // 1/16 gate
            modSrc(p, 2, 0, 15, kTri_, 50, false, true); modTo(p, 2, dCut, 14);           // opens and closes, 2 bars
            echo(p, kPing, 57, 57, 35, 60, 22);
            drift(p, 4); });
        program("Seq Octave Bass", [&](P& p) {    // the disco / house octave bass, root - fourth - fifth over a bar
            p[kVolume] = lv[n++];
            p[kWave] = 67; p[kTune2] = 0.06f; p[kCutoff] = 420; p[kReson] = 35; p[kEgLevel] = 0; p[kVcaLvl] = 100;
            aEnv(p, 0, 70, 100, 48); p[kTrack] = 50; p[kVelVca] = 20; p[kWheelCut] = 50; p[kWheelWave] = 0; p[kAtCut] = 25;
            press(p, kDestCutoff, 40);
            seq(p, 0, {0, 12, 0, 12, 0, 12, 0, 12, 5, 17, 5, 17, 7, 19, 7, 19});
            modSrc(p, 1, 0, 85, kPulse_, 50, true, true); modTo(p, 1, dVca, 100); modTo(p, 1, dCut, 25);  // short 1/16 plucks
            modSrc(p, 2, 0, 9, kTri_, 50, false, true); modTo(p, 2, dCut, 12);            // the filter ride, 4 bars
            drive(p, kSCurve, 30, 55, 35); });
        program("Seq Acid Polymeter", [&](P& p) { // an acid line over 16 steps, its accents on a 7-step loop: never the same bar
            p[kVolume] = lv[n++];
            p[kWave] = 83; p[kCutoff] = 300; p[kReson] = 78; p[kEgLevel] = 0; p[kVcaLvl] = 100;
            aEnv(p, 0, 70, 100, 45); p[kTrack] = 40; p[kVelCut] = 40; p[kWheelCut] = 50; p[kWheelWave] = 0; p[kAtCut] = 30;
            press(p, kDestReso, 40); slide(p, kDestCutoff, 50);
            seq(p, 0, {0, 0, 12, 0, 3, 0, 15, 0, 0, 10, 0, 12, 7, 0, 5, 3});
            {                                       // M2: a 7-step accent on the filter
                const float acc[7] = {100, 20, 0, 70, 0, 35, 0};
                for (int k = 0; k < 7; ++k) p[(size_t)modParam(1, mStep0 + k)] = acc[k];
                modSrc(p, 1, 3, 40, 0, 50, true, true); modTo(p, 1, dCut, 30);
            }
            modSrc(p, 2, 0, 9, kTri_, 50, false, true); modTo(p, 2, dCut, 16); custom(p, 2, 0, cRes, -8);   // 4-bar ride
            drive(p, kSCurve, 45, 50, 45);
            echo(p, kDelay, 57, 63, 30, 68, 16); });
        program("Seq Minor Progression", [&](P& p) {  // i - VI - III - VII, an arpeggio of each chord, a beat each
            p[kVolume] = lv[n++];
            p[kWave] = 100; p[kTune2] = 0.1f; p[kCutoff] = 1000; p[kReson] = 25; p[kEgLevel] = 0; p[kVcaLvl] = 100;
            aEnv(p, 0, 70, 100, 55); p[kTrack] = 60; p[kVelVca] = 20; p[kWheelCut] = 50; p[kWheelWave] = 0; p[kAtCut] = 25;
            press(p, kDestCutoff, 40); slide(p, kDestFx3, 50);
            seq(p, 0, {0, 3, 7, 3, 8, 12, 15, 12, 3, 7, 10, 7, 10, 14, 17, 14});
            modSrc(p, 1, 0, 85, kSqr_, 50, true, true); modTo(p, 1, dVca, 100); modTo(p, 1, dCut, 10);   // 1/16 gate
            modSrc(p, 2, 0, 15, kTri_, 50, false, true); modTo(p, 2, dCut, 12); modTo(p, 2, dWave, -8);   // 2-bar swell
            chorus(p, kChorus, 40, 40, 80, 0, 20);
            echo(p, kPing, 57, 57, 38, 55, 24); });

        // ---- leads: play around C3..C5 ---------------------------------------------------------------------------
        program("Hundred Heads", [&](P& p) {      // fat saw lead: two saws 12 cents apart, delayed vibrato, ping-pong
            p[kVolume] = lv[n++];
            p[kWave] = 100; p[kTune2] = 0.12f; p[kCutoff] = 2800; p[kReson] = 15; p[kEgLevel] = 22; fEnv(p, 0, 66, 60, 56);
            aEnv(p, 17, 70, 100, 56); p[kGlide] = 14; p[kLegato] = 1; p[kTrack] = 40; p[kVelCut] = 25; p[kAtCut] = 25;
            p[kWheelCut] = 40; p[kWheelWave] = 0;
            vibrato(p, 0.5f, 18);
            press(p, kDestCutoff, 40);
            echo(p, kPing, 57, 57, 30, 40, 18);
            drift(p, 6);
            modSrc(p, 1, 1, 0, 62, 30, true, false); modTo(p, 1, dWave, -10); });         // a hint of square on the attack
        program("Siren Square", [&](P& p) {       // hollow square lead: slow wave drift, chorus, 1/4 echo
            p[kVolume] = lv[n++];
            p[kWave] = 50; p[kCutoff] = 2200; p[kReson] = 10; p[kEgLevel] = 15; fEnv(p, 0, 62, 70, 56);
            aEnv(p, 23, 70, 100, 58); p[kGlide] = 10; p[kLegato] = 1; p[kTrack] = 40; p[kVelCut] = 20; p[kAtCut] = 25;
            p[kWheelCut] = 30; p[kWheelWave] = 25;
            vibrato(p, 0.6f, 16);
            modSrc(p, 1, 0, 37, 0, 50, false, false); modTo(p, 1, dWave, 6);
            press(p, kDestCutoff, 35); slide(p, kDestWave, 50);
            chorus(p, kChorus, 45, 48, 70, 0, 25);
            echo(p, kDelay, 63, 63, 25, 40, 16);
            drift(p, 4); });
        program("Medusa Gaze", [&](P& p) {        // aggressive FM lead: an envelope sweeps WAVE out of FM on each note
            p[kVolume] = lv[n++];
            p[kWave] = 4; p[kCutoff] = 2600; p[kReson] = 25; p[kEgLevel] = 20; fEnv(p, 0, 60, 50, 52);
            aEnv(p, 0, 70, 100, 52); p[kGlide] = 12; p[kLegato] = 1; p[kTrack] = 40; p[kVelCut] = 30; p[kAtCut] = 30;
            p[kWheelCut] = 30; p[kWheelWave] = 30;
            modSrc(p, 1, 1, 0, 62, 0, true, false); modTo(p, 1, dWave, 15);
            vibrato(p, 0.4f, 15);
            press(p, kDestWave, 40); slide(p, kDestCutoff, 50);
            drive(p, kSCurve, 45, 45, 40);
            echo(p, kDelay, 43, 57, 25, 40, 15);
            drift(p, 5); });
        program("Nyx Whistle", [&](P& p) {        // soft triangle lead with a short attack and a soft room
            p[kVolume] = lv[n++];
            p[kWave] = 17; p[kCutoff] = 2000; p[kReson] = 5; p[kEgLevel] = 5;
            aEnv(p, 40, 70, 100, 62); p[kGlide] = 14; p[kLegato] = 1; p[kTrack] = 50; p[kVelVca] = 35; p[kAtCut] = 20;
            p[kWheelCut] = 30; p[kWheelWave] = 30;
            vibrato(p, 0.8f, 16);
            verb(p, kSoft, 12, 50, 49, 60, 28);
            press(p, kDestVca, 35); slide(p, kDestFx3, 40);                                 // breath: pressing swells it
            modSrc(p, 2, 2, 20, 60, 100, false, false); modTo(p, 2, dCV, 0.2f); modTo(p, 2, dCut, 3); });   // breath
        program("Kronos Slide", [&](P& p) {       // portamento solo: octave-stacked saw + square, glide on every note
            p[kVolume] = lv[n++];
            p[kWave] = 67; p[kTune2] = 12.05f; p[kCutoff] = 2400; p[kReson] = 18; p[kEgLevel] = 20; fEnv(p, 0, 66, 60, 56);
            aEnv(p, 10, 70, 100, 58); p[kGlide] = 25; p[kLegato] = 0; p[kTrack] = 40; p[kVelCut] = 25; p[kAtCut] = 25;
            p[kWheelCut] = 30; p[kWheelWave] = 0;
            vibrato(p, 0.5f, 22);
            echo(p, kDelay, 63, 57, 28, 40, 20);
            modSrc(p, 1, 0, 15, kTri_, 50, false, true); modTo(p, 1, dCut, 8);           // the solo opens and closes, 2 bars
            press(p, kDestCutoff, 40);
            drift(p, 6); });

        program("Prometheus Rise", [&](P& p) {    // a riser: hold a note and it climbs for about 10 s, brighter, wider,
            p[kVolume] = lv[n++];                  // more vibrato, more echo, then stays at the top
            p[kWave] = 100; p[kTune2] = 0.15f; p[kCutoff] = 350; p[kReson] = 35; p[kEgLevel] = 0;
            aEnv(p, 30, 70, 100, 62); p[kGlide] = 15; p[kLegato] = 1; p[kTrack] = 40; p[kVelCut] = 20; p[kAtCut] = 30;
            p[kWheelCut] = 40; p[kWheelWave] = 0;
            press(p, kDestCutoff, 45); slide(p, kDestWave, 40);
            modSrc(p, 0, 1, 100, 80, 100, true, false);                                  // a 10 s envelope ...
            modTo(p, 0, dCut, 45); modTo(p, 0, dFx3, 25); custom(p, 0, 0, cRes, 15);    // ... opens the filter and the echo
            modSrc(p, 1, 0, 74, kTri_, 100, true, false); modTo(p, 1, dCV, 0.8f);       // vibrato fading in over 5 s
            drive(p, kSCurve, 35, 50, 35);
            echo(p, kPing, 57, 57, 45, 45, 10);
            drift(p, 6); });

        // ---- poly, pads and drones ------------------------------------------------------------------------------
        program("Olympus Stab", [&](P& p) {       // POLY chord stab: two saws, quick filter decay, chorus and a hall
            p[kVolume] = lv[n++];
            p[kPoly] = 1; p[kWave] = 100; p[kTune2] = 0.08f; p[kCutoff] = 900; p[kVcaLvl] = 100; p[kReson] = 20; p[kEgLevel] = 45; fEnv(p, 0, 58, 15, 55);
            aEnv(p, 0, 68, 10, 58); p[kTrack] = 50; p[kVelCut] = 35; p[kVelVca] = 25; p[kWheelCut] = 40; p[kWheelWave] = 0;
            p[kAtCut] = 25; press(p, kDestCutoff, 45);
            chorus(p, kChorus, 45, 45, 80, 0, 25);
            verb(p, kLarge, 10, 50, 40, 65, 20);
            modSrc(p, 0, 0, 8, kTri_, 50, false, true); modTo(p, 0, dCut, 16);           // the filter ride of a house stab, 4 bars
            drift(p, 6); });
        program("Typhoeus Pump", [&](P& p) {      // POLY chords that duck on every beat (the sidechain pump), a 4-bar ride
            p[kVolume] = lv[n++];
            p[kPoly] = 1; p[kWave] = 92; p[kTune2] = 0.12f; p[kCutoff] = 1300; p[kVcaLvl] = 100; p[kReson] = 15; p[kEgLevel] = 10;
            fEnv(p, 0, 62, 60, 60); aEnv(p, 20, 70, 100, 62); p[kTrack] = 40; p[kVelCut] = 20; p[kVelVca] = 15;
            p[kWheelCut] = 40; p[kWheelWave] = 25; p[kAtCut] = 25;
            press(p, kDestCutoff, 45); slide(p, kDestFx3, 50);
            modSrc(p, 0, 0, 50, kTrap_, 50, false, true); modTo(p, 0, dVca, 45);         // the pump, a 1/4 trapezoid
            modSrc(p, 1, 0, 9, kTri_, 50, false, true); modTo(p, 1, dCut, 18);            // the ride, 4 bars
            modSrc(p, 2, 0, 21, kTri_, 50, false, true); modTo(p, 2, dWave, 8);           // dotted whole notes against it
            chorus(p, kEnsemble, 50, 40, 90, 0, 30);
            verb(p, kLarge, 8, 55, 45, 65, 22); });
        program("Hesperides Pad", [&](P& p) {     // POLY pad: slow attack, slow filter breathing, ensemble and a big hall
            p[kVolume] = lv[n++];
            p[kPoly] = 1; p[kWave] = 67; p[kTune2] = 0.1f; p[kCutoff] = 1100; p[kReson] = 15; p[kEgLevel] = 10; fEnv(p, 70, 75, 60, 80);
            aEnv(p, 73, 75, 100, 83); p[kTrack] = 40; p[kVelCut] = 15; p[kVelVca] = 20; p[kWheelCut] = 40; p[kWheelWave] = 30;
            p[kAtCut] = 30; press(p, kDestCutoff, 60); slide(p, kDestFx3, 50);
            modSrc(p, 0, 0, 17, 0, 50, false, false); modTo(p, 0, dCut, 6);
            chorus(p, kEnsemble, 55, 35, 90, 0, 40);
            verb(p, kLarge, 12, 70, 55, 62, 40);
            modSrc(p, 1, 0, 11, kTri_, 50, false, false); modTo(p, 1, dWave, 10);        // slow pulse-width-like motion
            drift(p, 8); });
        program("Aether Bloom", [&](P& p) {       // POLY evolving pad: each chord blooms open over 4 s, its tone turns over
            p[kVolume] = lv[n++];                  // 4 bars, its space breathes in dotted whole notes against that
            p[kPoly] = 1; p[kWave] = 67; p[kTune2] = 7.08f; p[kCutoff] = 450; p[kReson] = 28; p[kEgLevel] = 0;
            aEnv(p, 70, 75, 100, 82); p[kTrack] = 40; p[kVelCut] = 15; p[kVelVca] = 20; p[kWheelCut] = 40; p[kWheelWave] = 30;
            p[kAtCut] = 35; press(p, kDestCutoff, 60); slide(p, kDestFx3, 50);
            modSrc(p, 0, 1, 90, 85, 70, true, false); modTo(p, 0, dCut, 32);              // bloom: a 4 s envelope on cutoff
            modSrc(p, 1, 0, 9, kTri_, 50, false, true); modTo(p, 1, dWave, 14); custom(p, 1, 0, cRes, 8);
            modSrc(p, 2, 0, 21, kTri_, 50, false, true); modTo(p, 2, dFx3, 12); modTo(p, 2, dCV2, 0.25f);
            chorus(p, kEnsemble, 60, 30, 95, 0, 40);
            verb(p, kLarge, 15, 75, 60, 60, 42); });
        program("Selene Glass", [&](P& p) {       // POLY glassy FM keys: bright and metallic on the strike, softening as it
            p[kVolume] = lv[n++];                  // rings; a slow detune shimmer and a soft room
            p[kPoly] = 1; p[kWave] = 3; p[kTune2] = 19.0f; p[kCutoff] = 3200; p[kVcaLvl] = 100; p[kReson] = 10; p[kEgLevel] = 15;
            fEnv(p, 0, 64, 20, 64); aEnv(p, 0, 74, 0, 72); p[kTrack] = 60; p[kVelCut] = 35; p[kVelVca] = 35;
            p[kWheelCut] = 30; p[kWheelWave] = 40; p[kAtCut] = 20;
            press(p, kDestReso, 35); slide(p, kDestWave, 50);
            modSrc(p, 0, 1, 0, 66, 0, true, false); modTo(p, 0, dWave, 14); modTo(p, 0, dFfm, 10);   // the strike
            modSrc(p, 1, 0, 30, kTri_, 50, false, false); modTo(p, 1, dCV2, 0.4f);       // a slow shimmer on VCO 2
            modSrc(p, 2, 0, 15, kTri_, 50, false, true); modTo(p, 2, dCut, 8);
            chorus(p, kChorus, 35, 35, 90, 0, 20);
            verb(p, kSoft, 15, 60, 55, 55, 32); });
        program("Iris Keys", [&](P& p) {         // POLY electric keys: soft square + an octave triangle, a tine-like strike,
            p[kVolume] = lv[n++];                  // a free tremolo, a filter that wanders over 2 bars
            p[kPoly] = 1; p[kWave] = 33; p[kTune2] = 12.03f; p[kCutoff] = 1700; p[kVcaLvl] = 100; p[kReson] = 10; p[kEgLevel] = 25;
            fEnv(p, 0, 66, 25, 62); aEnv(p, 0, 78, 35, 64); p[kTrack] = 60; p[kVelCut] = 40; p[kVelVca] = 35;
            p[kWheelCut] = 30; p[kWheelWave] = 30; p[kAtCut] = 20;
            press(p, kDestCutoff, 40); slide(p, kDestWave, 40);
            modSrc(p, 0, 0, 70, kTri_, 50, false, false); modTo(p, 0, dVca, 18);          // tremolo, ~4.5 Hz, free
            modSrc(p, 1, 0, 14, kTri_, 50, false, true); modTo(p, 1, dCut, 10);           // the filter wanders, 2 bars
            drift(p, 5);
            chorus(p, kChorus, 40, 40, 90, 0, 30);
            verb(p, kSoft, 10, 45, 45, 60, 22); });
        program("Nereid Tide", [&](P& p) {       // POLY floating pad: an octave of saws through a resonant filter that
            p[kVolume] = lv[n++];                  // never moves the same way twice, a phaser and a cloud
            p[kPoly] = 1; p[kWave] = 100; p[kTune2] = 12.1f; p[kCutoff] = 650; p[kReson] = 42; p[kEgLevel] = 0;
            aEnv(p, 68, 75, 100, 80); p[kTrack] = 40; p[kVelCut] = 15; p[kVelVca] = 20; p[kWheelCut] = 40; p[kWheelWave] = 25;
            p[kAtCut] = 30; press(p, kDestReso, 40); slide(p, kDestCutoff, 50);
            modSrc(p, 0, 0, 16, kChaos_, 50, false, false); modTo(p, 0, dCut, 24);        // the tide: a slow chaos LFO
            modSrc(p, 1, 2, 25, 90, 100, false, false); custom(p, 1, 0, cRes, 12); modTo(p, 1, dWave, 8);  // lagged random
            modSrc(p, 2, 0, 8, kTri_, 50, false, true); modTo(p, 2, dFx2, 20); modTo(p, 2, dCV2, 0.3f);    // 4-bar swell
            chorus(p, kPhaser, 40, 20, 80, 40, 35);
            verb(p, kCloud, 20, 80, 65, 55, 40); });
        program("Helios Gate", [&](P& p) {       // POLY rhythmic chords: hold a chord and a 16-step pattern chops it on
            p[kVolume] = lv[n++];                  // the VCA and accents the filter, the wave turns over 4 bars
            p[kPoly] = 1; p[kWave] = 100; p[kTune2] = 0.1f; p[kCutoff] = 1500; p[kVcaLvl] = 100; p[kReson] = 30; p[kEgLevel] = 10;
            fEnv(p, 0, 62, 60, 60); aEnv(p, 0, 70, 100, 58); p[kTrack] = 40; p[kVelCut] = 25; p[kVelVca] = 15;
            p[kWheelCut] = 40; p[kWheelWave] = 25; p[kAtCut] = 25;
            press(p, kDestCutoff, 45); slide(p, kDestFx3, 50);
            {
                // how far each 1/16 is shut: the VCA level is negative, so 0 lets the chord through, 100 mutes it
                // and darkens it (the VCA modulation adds to the amp envelope, it cannot open past its sustain)
                const float pat[16] = {0, 100, 30, 100, 0, 55, 100, 15, 0, 100, 30, 70, 100, 0, 100, 40};
                for (int k = 0; k < 16; ++k) p[(size_t)modParam(0, mStep0 + k)] = pat[k];
                modSrc(p, 0, 3, 100, 0, 50, true, true); modTo(p, 0, dVca, -95); modTo(p, 0, dCut, -25);
            }
            modSrc(p, 1, 0, 9, kTri_, 50, false, true); modTo(p, 1, dWave, 14);           // 4 bars
            modSrc(p, 2, 0, 14, kTri_, 50, false, true); modTo(p, 2, dFx3, 15);           // the echo swells, 2 bars
            chorus(p, kEnsemble, 40, 40, 90, 0, 25);
            echo(p, kPing, 57, 57, 40, 45, 18); });
        program("Morpheus Tape", [&](P& p) {     // POLY lo-fi keys: a soft square on a worn tape, its pitch wowing at
            p[kVolume] = lv[n++];                  // random, crushed a little, a soft room
            p[kPoly] = 1; p[kWave] = 45; p[kTune2] = 0.05f; p[kCutoff] = 1300; p[kVcaLvl] = 100; p[kReson] = 12; p[kEgLevel] = 20;
            fEnv(p, 0, 66, 30, 62); aEnv(p, 0, 74, 40, 66); p[kTrack] = 50; p[kVelCut] = 35; p[kVelVca] = 30;
            p[kWheelCut] = 30; p[kWheelWave] = 30; p[kAtCut] = 20;
            press(p, kDestCutoff, 40); slide(p, kDestWave, 40);
            modSrc(p, 0, 2, 40, 85, 100, false, false); modTo(p, 0, dCV, 0.6f);          // wow: a lagged random, ~15 cents
            modSrc(p, 1, 0, 28, kTri_, 50, false, false); modTo(p, 1, dCV2, 0.3f);        // flutter between the VCOs
            modSrc(p, 2, 0, 26, kTri_, 50, false, true); modTo(p, 2, dCut, 8);            // a 1-bar filter sway
            drive(p, kCrush, 30, 80, 25);
            chorus(p, kChorus, 30, 30, 70, 0, 20);
            verb(p, kSoft, 8, 40, 40, 70, 20); });
        program("Pegasus Brass", [&](P& p) {     // POLY brass: saws whose filter swells open on each chord, velocity
            p[kVolume] = lv[n++];                  // makes it blare, delayed vibrato, a 1-bar filter breath
            p[kPoly] = 1; p[kWave] = 100; p[kTune2] = 0.1f; p[kCutoff] = 500; p[kVcaLvl] = 100; p[kReson] = 15; p[kEgLevel] = 45;
            fEnv(p, 40, 68, 45, 60); aEnv(p, 10, 70, 90, 58); p[kTrack] = 50; p[kVelCut] = 50; p[kVelVca] = 25;
            p[kWheelCut] = 30; p[kWheelWave] = 0; p[kAtCut] = 30;
            press(p, kDestCutoff, 50); slide(p, kDestWave, 40);
            vibrato(p, 1.0f, 15);
            modSrc(p, 1, 0, 26, kTri_, 50, true, true); modTo(p, 1, dCut, 8);             // breath, 1 bar from each chord
            drift(p, 6);
            chorus(p, kEnsemble, 35, 40, 90, 0, 25);
            verb(p, kLarge, 10, 55, 45, 60, 22); });
        program("Erebus Barber", [&](P& p) {      // drone: a fifth, an endless phaser, random drift on WAVE
            p[kVolume] = lv[n++];
            p[kWave] = 92; p[kTune2] = 7.0f; p[kCutoff] = 1400; p[kReson] = 35; p[kEgLevel] = 0;
            aEnv(p, 60, 70, 100, 75); p[kWheelCut] = 40; p[kWheelWave] = 0; p[kAtCut] = 20;
            press(p, kDestFx3, 45); slide(p, kDestReso, 40);
            chorus(p, kPhaser, 0, 62, 30, 70, 70);
            verb(p, kLarge, 0, 70, 60, 62, 35);
            modSrc(p, 1, 2, 30, 40, 100, false, false); modTo(p, 1, dWave, 25); });
        program("Init", [&](P& p) { p[kVolume] = lv[n++]; });   // a blank starting point

        // ---- the second set, added after Init so the numbers above stay where saved projects expect them -------
        // basses
        program("Scylla Rubber", [&](P& p) {     // rubbery funk bass: square + saw, a resonant envelope snap, the wave
            p[kVolume] = lv[n++];                  // bites on each note, velocity decides how hard
            p[kWave] = 67; p[kTune2] = 0.05f; p[kCutoff] = 300; p[kReson] = 45; p[kEgLevel] = 55; fEnv(p, 0, 56, 0, 50);
            aEnv(p, 0, 66, 70, 45); p[kTrack] = 30; p[kVelCut] = 60; p[kVelVca] = 20; p[kWheelCut] = 40; p[kWheelWave] = 0;
            p[kAtCut] = 25; press(p, kDestReso, 40); slide(p, kDestCutoff, 50);
            modSrc(p, 0, 1, 0, 50, 0, true, false); modTo(p, 0, dWave, -15);              // the bite
            drive(p, kSCurve, 25, 85, 40);
            drift(p, 4); });
        program("Atlas Pulse", [&](P& p) {       // sub with an octave pulse: square and triangle an octave apart, the wave
            p[kVolume] = lv[n++];                  // flips every 1/8 from the note, the filter rides over 2 bars
            p[kWave] = 33; p[kTune2] = 12.0f; p[kCutoff] = 520; p[kReson] = 15; p[kEgLevel] = 20; fEnv(p, 0, 60, 30, 50);
            aEnv(p, 0, 70, 95, 45); p[kGlide] = 12; p[kLegato] = 1; p[kTrack] = 20; p[kVelCut] = 25; p[kVelVca] = 15;
            p[kWheelCut] = 40; p[kWheelWave] = 25; p[kAtCut] = 20;
            modSrc(p, 0, 0, 66, kSqr_, 50, true, true); modTo(p, 0, dWave, -16);          // 1/8 octave pulse
            modSrc(p, 1, 0, 14, kTri_, 50, false, true); modTo(p, 1, dCut, 10);
            drift(p, 4); });
        program("Triton Reed", [&](P& p) {       // woody reed bass: triangle + square, a breathy filter-FM blip on each
            p[kVolume] = lv[n++];                  // note, legato glide
            p[kWave] = 30; p[kTune2] = 0.04f; p[kCutoff] = 600; p[kReson] = 25; p[kEgLevel] = 30; fEnv(p, 10, 60, 40, 50);
            aEnv(p, 5, 68, 90, 47); p[kGlide] = 15; p[kLegato] = 1; p[kTrack] = 40; p[kVelCut] = 35; p[kVelVca] = 20;
            p[kWheelCut] = 30; p[kWheelWave] = 20; p[kAtCut] = 25;
            modSrc(p, 0, 1, 0, 48, 0, true, false); modTo(p, 0, dFfm, 20);                // the blip
            modSrc(p, 1, 0, 26, kTri_, 50, false, true); modTo(p, 1, dWave, 6);
            drift(p, 5); });
        program("Cyclops Stomp", [&](P& p) {     // folded bass: one eye, one fist; the fold grows on each attack and
            p[kVolume] = lv[n++];                  // the filter breathes in half notes
            p[kWave] = 83; p[kCutoff] = 700; p[kReson] = 20; p[kEgLevel] = 35; fEnv(p, 0, 58, 25, 50);
            aEnv(p, 0, 68, 90, 45); p[kTrack] = 30; p[kVelCut] = 40; p[kVelVca] = 20; p[kWheelCut] = 30; p[kWheelWave] = 0;
            p[kAtCut] = 20; press(p, kDestCutoff, 40);
            drive(p, kFold, 30, 75, 55);
            modSrc(p, 0, 1, 0, 52, 0, true, false); custom(p, 0, 0, cF11, 25);             // more fold on the attack
            modSrc(p, 1, 0, 38, kTri_, 50, true, true); modTo(p, 1, dCut, 10);
            drift(p, 4); });
        // leads
        program("Icarus Scoop", [&](P& p) {      // soul lead: each note scoops up a semitone into pitch, delayed
            p[kVolume] = lv[n++];                  // vibrato, a dotted-1/8 echo
            p[kWave] = 67; p[kTune2] = 0.08f; p[kCutoff] = 1500; p[kReson] = 20; p[kEgLevel] = 25; fEnv(p, 0, 62, 50, 55);
            aEnv(p, 0, 70, 95, 52); p[kGlide] = 10; p[kTrack] = 50; p[kVelCut] = 30; p[kVelVca] = 20;
            p[kWheelCut] = 20; p[kWheelWave] = 0; p[kAtCut] = 20;
            vibrato(p, 0.8f, 18);
            modSrc(p, 1, 1, 0, 45, 0, true, false); modTo(p, 1, dCV, -100.0f / 24.0f);   // the scoop, from a semitone under
            drift(p, 5);
            echo(p, kPing, 57, 57, 35, 40, 18); });
        program("Orpheus Song", [&](P& p) {      // singing lead: square into a resonant filter, a vowel wah that fades in
            p[kVolume] = lv[n++];                  // while the note is held, vibrato, soft room
            p[kWave] = 50; p[kCutoff] = 900; p[kReson] = 55; p[kEgLevel] = 20; fEnv(p, 20, 64, 50, 55);
            aEnv(p, 10, 70, 95, 55); p[kGlide] = 8; p[kTrack] = 60; p[kVelCut] = 25; p[kVelVca] = 20;
            p[kWheelCut] = 20; p[kWheelWave] = 0; p[kAtCut] = 25; press(p, kDestCutoff, 45);
            vibrato(p, 0.6f, 15);
            modSrc(p, 1, 0, 50, kTri_, 75, true, true); modTo(p, 1, dCut, 12);           // the wah, 1/4, fading in
            drift(p, 4);
            verb(p, kSoft, 10, 45, 45, 60, 18); });
        program("Daedalus Wings", [&](P& p) {    // harmony lead: a saw doubled an octave and a fifth up by the pitch
            p[kVolume] = lv[n++];                  // shifter, vibrato, a 1/4 ping-pong
            p[kWave] = 83; p[kCutoff] = 1700; p[kReson] = 15; p[kEgLevel] = 20; fEnv(p, 0, 62, 50, 55);
            aEnv(p, 0, 70, 95, 52); p[kTrack] = 50; p[kVelCut] = 30; p[kVelVca] = 20; p[kWheelCut] = 20; p[kWheelWave] = 0;
            p[kAtCut] = 20;
            vibrato(p, 0.7f, 15);
            chorus(p, kPitch, 100, 79.2f, 45, 0, 35);                                     // +12 and +7
            modSrc(p, 1, 0, 14, kTri_, 50, false, true); modTo(p, 1, dFx2, 15);           // the harmony swells, 2 bars
            drift(p, 4);
            echo(p, kPing, 63, 63, 30, 40, 15); });
        program("Eris Unison", [&](P& p) {       // wide detuned lead: two saws drifting apart and back, ensemble, a
            p[kVolume] = lv[n++];                  // dotted-1/8 echo
            p[kWave] = 100; p[kTune2] = 0.18f; p[kCutoff] = 1900; p[kReson] = 10; p[kEgLevel] = 20; fEnv(p, 0, 62, 55, 55);
            aEnv(p, 0, 70, 95, 52); p[kGlide] = 8; p[kTrack] = 50; p[kVelCut] = 30; p[kVelVca] = 20;
            p[kWheelCut] = 30; p[kWheelWave] = 0; p[kAtCut] = 20;
            modSrc(p, 0, 0, 14, kTri_, 50, false, true); modTo(p, 0, dCV2, 0.5f);         // the detune breathes, 2 bars
            chorus(p, kEnsemble, 45, 40, 95, 0, 30);
            echo(p, kPing, 57, 57, 30, 40, 15);
            drift(p, 5); });
        program("Pan Pipes", [&](P& p) {         // breathy pipe: triangle, a soft attack, filter-FM breath that wanders,
            p[kVolume] = lv[n++];                  // delayed vibrato, a soft room
            p[kWave] = 17; p[kCutoff] = 2200; p[kReson] = 10; p[kEgLevel] = 15; fEnv(p, 30, 62, 60, 55);
            aEnv(p, 30, 68, 95, 56); p[kTrack] = 60; p[kVelCut] = 20; p[kVelVca] = 30; p[kWheelCut] = 20; p[kWheelWave] = 0;
            p[kAtCut] = 20; press(p, kDestVca, 35);
            vibrato(p, 0.9f, 12);
            modSrc(p, 1, 2, 70, 60, 100, false, false); modTo(p, 1, dFfm, 8);            // breath
            drift(p, 3);
            verb(p, kSoft, 15, 50, 45, 65, 22); });
        // keys and plucks
        program("Calliope Harp", [&](P& p) {     // POLY harp: plucked triangle + square, bright with velocity, an 1/8
            p[kVolume] = lv[n++];                  // ping-pong whose feedback swells over 2 bars
            p[kPoly] = 1; p[kWave] = 28; p[kTune2] = 12.02f; p[kCutoff] = 1600; p[kVcaLvl] = 100; p[kReson] = 10; p[kEgLevel] = 35;
            fEnv(p, 0, 62, 0, 62); aEnv(p, 0, 74, 0, 70); p[kTrack] = 70; p[kVelCut] = 45; p[kVelVca] = 35;
            p[kWheelCut] = 30; p[kWheelWave] = 25; p[kAtCut] = 20;
            modSrc(p, 0, 0, 14, kTri_, 50, false, true); custom(p, 0, 0, cF33, 12);        // echo feedback, 2 bars
            drift(p, 4);
            echo(p, kPing, 43, 43, 40, 40, 24); });
        program("Thalia Mallet", [&](P& p) {     // POLY wooden mallet: a short FM knock an octave up, a dry decay, a
            p[kVolume] = lv[n++];                  // soft room; the knock softens over 4 bars and back
            p[kPoly] = 1; p[kWave] = 6; p[kTune2] = 12.0f; p[kCutoff] = 2600; p[kVcaLvl] = 100; p[kReson] = 10; p[kEgLevel] = 20;
            fEnv(p, 0, 58, 0, 56); aEnv(p, 0, 66, 0, 62); p[kTrack] = 70; p[kVelCut] = 40; p[kVelVca] = 40;
            p[kWheelCut] = 30; p[kWheelWave] = 30; p[kAtCut] = 15;
            press(p, kDestWave, 40); slide(p, kDestCutoff, 40);
            modSrc(p, 0, 1, 0, 40, 0, true, false); modTo(p, 0, dWave, 10);              // the knock
            modSrc(p, 1, 0, 8, kTri_, 50, false, true); modTo(p, 1, dWave, 6);
            verb(p, kSoft, 5, 40, 40, 60, 22); });
        program("Euterpe Clav", [&](P& p) {      // POLY funky clav: a thin pulse through a high-pass, a quick resonant
            p[kVolume] = lv[n++];                  // snap, a phaser turning over 2 bars
            p[kPoly] = 1; p[kWave] = 50; p[kTune2] = 0.04f; p[kCutoff] = 1200; p[kVcaLvl] = 100; p[kReson] = 40; p[kEgLevel] = 40;
            fEnv(p, 0, 54, 15, 50); aEnv(p, 0, 64, 40, 52); p[kTrack] = 60; p[kVelCut] = 55; p[kVelVca] = 35;
            p[kWheelCut] = 30; p[kWheelWave] = 30; p[kAtCut] = 25; p[kHpfCut] = 20;
            chorus(p, kPhaser, 0, 55, 50, 40, 35);
            modSrc(p, 0, 0, 14, kTri_, 50, false, true); custom(p, 0, 0, cF22, 8);        // the phaser's speed sways
            drift(p, 3); });
        program("Clio Bells", [&](P& p) {        // POLY bells: FM two octaves up, a long ring, a slow shimmer, a grain
            p[kVolume] = lv[n++];                  // cloud an octave up blooming behind them
            p[kPoly] = 1; p[kWave] = 2; p[kTune2] = 24.0f; p[kCutoff] = 4000; p[kVcaLvl] = 100; p[kReson] = 5; p[kEgLevel] = 10;
            fEnv(p, 0, 70, 20, 70); aEnv(p, 0, 80, 0, 78); p[kTrack] = 60; p[kVelCut] = 35; p[kVelVca] = 35;
            p[kWheelCut] = 20; p[kWheelWave] = 40; p[kAtCut] = 15;
            press(p, kDestFx3, 40); slide(p, kDestWave, 40);
            modSrc(p, 0, 0, 30, kTri_, 50, false, false); modTo(p, 0, dCV2, 0.3f);        // shimmer
            modSrc(p, 1, 1, 0, 70, 0, true, false); modTo(p, 1, dWave, 8);               // a brighter strike
            verb(p, kCloud, 30, 60, 45, 79.2f, 28); });
        // pads
        program("Hyperion Shimmer", [&](P& p) {  // POLY shimmer pad: saws whose echo climbs octaves through the pitch
            p[kVolume] = lv[n++];                  // shifter, a big hall, the shimmer rising and falling over 4 bars
            p[kPoly] = 1; p[kWave] = 92; p[kTune2] = 0.1f; p[kCutoff] = 1400; p[kReson] = 10; p[kEgLevel] = 0;
            aEnv(p, 65, 75, 100, 82); p[kTrack] = 40; p[kVelCut] = 15; p[kVelVca] = 20; p[kWheelCut] = 30; p[kWheelWave] = 25;
            p[kAtCut] = 25; press(p, kDestCutoff, 50); slide(p, kDestFx3, 50);
            chorus(p, kPitch, 100, 100, 60, 45, 25);                                      // +12 with feedback
            modSrc(p, 0, 0, 8, kTri_, 50, false, true); modTo(p, 0, dFx2, 18);
            modSrc(p, 1, 0, 11, kTri_, 50, false, false); modTo(p, 1, dCut, 6);
            verb(p, kLarge, 15, 80, 60, 60, 40);
            drift(p, 6); });
        program("Lethe Choir", [&](P& p) {       // POLY choir: square + saw through a high resonance, the vowel drifting
            p[kVolume] = lv[n++];                  // at random, ensemble and a hall
            p[kPoly] = 1; p[kWave] = 67; p[kTune2] = 0.08f; p[kCutoff] = 850; p[kReson] = 62; p[kEgLevel] = 5;
            aEnv(p, 60, 75, 100, 78); p[kTrack] = 20; p[kVelCut] = 10; p[kVelVca] = 20; p[kWheelCut] = 30; p[kWheelWave] = 30;
            p[kAtCut] = 25; press(p, kDestCutoff, 45); slide(p, kDestReso, 40);
            modSrc(p, 0, 2, 22, 90, 100, false, false); modTo(p, 0, dCut, 14);           // the vowel
            modSrc(p, 1, 0, 73.5f, kTri_, 80, true, false); modTo(p, 1, dCV, 0.5f);      // a voice-like vibrato
            chorus(p, kEnsemble, 60, 35, 95, 0, 40);
            verb(p, kLarge, 12, 70, 55, 62, 38); });
        program("Asteria Strings", [&](P& p) {   // POLY string section: bright saws, a bowed attack, ensemble, delayed
            p[kVolume] = lv[n++];                  // vibrato, the tone moving slowly between sections
            p[kPoly] = 1; p[kWave] = 100; p[kTune2] = 0.07f; p[kCutoff] = 2400; p[kReson] = 5; p[kEgLevel] = 10; fEnv(p, 50, 70, 70, 70);
            aEnv(p, 55, 72, 100, 72); p[kTrack] = 50; p[kVelCut] = 25; p[kVelVca] = 30; p[kWheelCut] = 30; p[kWheelWave] = 0;
            p[kAtCut] = 30; press(p, kDestCutoff, 50); slide(p, kDestWave, 40); p[kHpfCut] = 15;
            vibrato(p, 1.2f, 10);
            modSrc(p, 1, 0, 17, kTri_, 50, false, false); modTo(p, 1, dWave, 6);
            chorus(p, kEnsemble, 65, 45, 100, 0, 45);
            verb(p, kLarge, 18, 65, 50, 62, 30);
            drift(p, 6); });
        program("Boreas Wind", [&](P& p) {       // POLY dark wind pad: resonant saws, a slow random gust on cutoff and
            p[kVolume] = lv[n++];                  // resonance, a barber-pole phaser, reversed grains in the space
            p[kPoly] = 1; p[kWave] = 83; p[kTune2] = 0.15f; p[kCutoff] = 500; p[kReson] = 50; p[kEgLevel] = 0;
            aEnv(p, 75, 75, 100, 85); p[kTrack] = 30; p[kVelCut] = 10; p[kVelVca] = 15; p[kWheelCut] = 40; p[kWheelWave] = 20;
            p[kAtCut] = 30; press(p, kDestReso, 40); slide(p, kDestCutoff, 50);
            modSrc(p, 0, 2, 18, 95, 100, false, false); modTo(p, 0, dCut, 26); custom(p, 0, 0, cRes, 10);   // the gusts
            chorus(p, kPhaser, 0, 40, 60, 55, 40);
            verb(p, kCloud, 25, 75, 55, 25, 38); });
        // rhythm and sequence
        program("Hermes Ripple", [&](P& p) {     // POLY: hold a chord and it ripples up an octave and a fifth in 1/16s,
            p[kVolume] = lv[n++];                  // a pluck into a dotted-1/8 ping-pong
            p[kPoly] = 1; p[kWave] = 55; p[kTune2] = 0.05f; p[kCutoff] = 1300; p[kVcaLvl] = 100; p[kReson] = 20; p[kEgLevel] = 30;
            fEnv(p, 0, 58, 20, 55); aEnv(p, 0, 70, 80, 60); p[kTrack] = 60; p[kVelCut] = 35; p[kVelVca] = 25;
            p[kWheelCut] = 40; p[kWheelWave] = 25; p[kAtCut] = 20;
            seq(p, 0, {0, 12, 7, 12, 0, 19, 12, 7});
            modSrc(p, 1, 0, 9, kTri_, 50, false, true); modTo(p, 1, dCut, 12);
            chorus(p, kChorus, 30, 40, 80, 0, 20);
            echo(p, kPing, 57, 57, 35, 45, 18); });
        program("Moirai Thread", [&](P& p) {     // rolling bass: hold a note, a 1/16 roll with accents in threes over
            p[kVolume] = lv[n++];                  // the bar (a 3-against-4), the filter over 4 bars
            p[kWave] = 67; p[kTune2] = 0.05f; p[kCutoff] = 450; p[kReson] = 35; p[kEgLevel] = 15; fEnv(p, 0, 60, 50, 50);
            aEnv(p, 0, 70, 100, 45); p[kTrack] = 30; p[kVelCut] = 25; p[kVelVca] = 15; p[kWheelCut] = 40; p[kWheelWave] = 0;
            p[kAtCut] = 25; press(p, kDestCutoff, 40);
            {
                const float pat[3] = {0, 70, 45};                                          // how far each 1/16 is shut
                for (int k = 0; k < 3; ++k) p[(size_t)modParam(0, mStep0 + k)] = pat[k];
                modSrc(p, 0, 3, 2.0f * 100.0f / 15.0f, 0, 50, true, true); modTo(p, 0, dVca, -90); modTo(p, 0, dCut, -30);
            }
            modSrc(p, 1, 0, 9, kTri_, 50, false, true); modTo(p, 1, dCut, 14);
            drift(p, 4); });
        program("Echo Cave", [&](P& p) {         // POLY dub chord: a short stab into a long 1/4 dotted echo whose tone
            p[kVolume] = lv[n++];                  // darkens and brightens over 2 bars and whose feedback swells over 4
            p[kPoly] = 1; p[kWave] = 67; p[kTune2] = 0.08f; p[kCutoff] = 900; p[kVcaLvl] = 100; p[kReson] = 30; p[kEgLevel] = 30;
            fEnv(p, 0, 56, 0, 52); aEnv(p, 0, 62, 0, 56); p[kTrack] = 40; p[kVelCut] = 35; p[kVelVca] = 25; p[kHpfCut] = 25;
            p[kWheelCut] = 40; p[kWheelWave] = 25; p[kAtCut] = 20; press(p, kDestFx3, 40);
            chorus(p, kChorus, 30, 30, 90, 0, 20);
            echo(p, kPing, 75, 75, 55, 35, 35);                                           // 1/4 dotted
            modSrc(p, 0, 0, 14, kTri_, 50, false, true); custom(p, 0, 0, cF34, 20);        // the echo's tone
            modSrc(p, 1, 0, 8, kTri_, 50, false, true); custom(p, 1, 0, cF33, 10); });     // its feedback
        (void)n;
    }

    // ---- per-block settings ------------------------------------------------------------------------------------
    struct ModSet { int mode, sync; bool notes; float p1, p2, p3; float lvl[kNumDests]; float pitchLvl[3], depth; int custom[3]; float steps[16]; };
    ModSet ms_[3];
    float sr_ = 44100.0f;
    Lcg rng_;
    float vibPhase_ = 0.0f, breath_ = 0.0f;
    double bpm_ = 120.0;

    void readSettings(mpc::ProcessContext& ctx)
    {
        bpm_ = ctx.transport.bpm > 1.0 ? ctx.transport.bpm : 120.0;
        transportPlaying_ = ctx.transport.valid && ctx.transport.playing;
        for (int m = 0; m < 3; ++m)
        {
            ModSet& s = ms_[m];
            s.mode = getInt(modParam(m, mMode)); s.sync = modSync(m);
            s.p1 = get(modParam(m, mP1)) * 0.01f; s.p2 = get(modParam(m, mP2)) * 0.01f; s.p3 = get(modParam(m, mP3)) * 0.01f;
            const float depth = get(modParam(m, mDepth)) * 0.01f;
            for (int d = 0; d < kNumDests; ++d) s.lvl[d] = get(modParam(m, mLvl0 + d)) * 0.01f * depth;
            for (int d = 0; d < 3; ++d) s.pitchLvl[d] = get(modParam(m, mLvl0 + d));   // plain, for a STEP's RANGE
            // a STEP sent to pitch plays notes: always KEY (from step 1 with each note) and only while a note sounds
            s.notes = s.mode == moophon::Modulator::Step && (s.pitchLvl[0] != 0.0f || s.pitchLvl[1] != 0.0f || s.pitchLvl[2] != 0.0f);
            if (s.notes) s.sync |= 1;
            s.depth = depth;
            for (int c = 0; c < 3; ++c) s.custom[c] = getInt(modParam(m, mCustom0 + c));
            for (int k = 0; k < 16; ++k) s.steps[k] = get(modParam(m, mStep0 + k)) * 0.01f;
        }
        const mpc::MpeSettings m = mpe();
        const mpc::MpePerformance perf = mpePerformance();
        mpeIn_.setSettings(m);
        mpeOn_ = m.enabled; pressOn_ = perf.pressOn; slideOn_ = perf.slideOn;
        pressDest_ = perf.pressDest; slideDest_ = perf.slideDest; pressDepth_ = perf.pressDepth; slideDepth_ = perf.slideDepth;

        legato_ = getBool(kLegato);
        const bool poly = getBool(kPoly);
        if (poly != poly_) { allNotesOff(); poly_ = poly; }   // switching modes ends the notes that sound
        const float gms = glideMs(get(kGlide) * 0.01f);
        for (auto& v : voices_) v.glide.setTime(gms, sr_);
        volume_.setTarget(dbToGain(get(kVolume)));
    }

    // ---- MIDI ------------------------------------------------------------------------------------------------------
    // Mono (the reference's behaviour): one voice, last-note priority, legato and glide between held notes.
    // Poly (ours): six voices; a new note takes a free voice, else the oldest released one, else the oldest.
    // Glide in poly slides each new note from the last note played. The modulators are shared by all voices.
    void handleMidi(const mpc::MidiEvent& ev)
    {
        midiBlinkLeft_ = (int)(0.06f * sr_);                       // the MIDI LED
        if (mpeIn_.handle(ev)) return;
        if (ev.isNoteOn())
        {
            if (poly_) polyNoteOn(ev.note(), ev.channel(), ev.velocity());
            else
            {
                pushNote(ev.note(), ev.channel(), ev.velocity());
                monoStart(ev.note(), ev.channel(), ev.velocity(), numHeld_ > 1);
            }
        }
        else if (ev.isNoteOff())
        {
            if (poly_) { polyNoteOff(ev.note(), ev.channel()); return; }
            const bool wasTop = numHeld_ > 0 && held_[numHeld_ - 1].note == ev.note() && (!mpeOn_ || held_[numHeld_ - 1].channel == ev.channel());
            removeNote(ev.note(), mpeOn_ ? ev.channel() : -1);
            if (!wasTop) return;
            if (numHeld_ > 0) { const Held& h = held_[numHeld_ - 1]; monoStart(h.note, h.channel, h.velocity, true); }
            else if (sustainPedal_) releasePending_ = true;
            else monoRelease();
        }
        else if (ev.isAllNotesOff()) allNotesOff();
        else if (ev.isController() && ev.controller() == cc::Sustain)
        {
            sustainPedal_ = ev.controllerValue() >= 64;
            if (sustainPedal_) return;
            if (poly_)
            {
                for (auto& v : voices_) if (v.sustained) { v.sustained = false; v.release(); }
                releaseModsIfIdle();
            }
            else if (releasePending_ && numHeld_ == 0) { releasePending_ = false; monoRelease(); }
        }
        else if (ev.isPitchBend()) bend_ = (float)ev.pitchBend() / 8192.0f;
        else if (ev.status() == 0xA0) polyAt_[ev.note() & 127] = ev.data[2] / 127.0f;
        else
        {
            if (ev.isController() && ev.controller() == 1)        // the mod wheel moves the MOD WHEEL fader
            {
                setNormalised(kWheel, ev.controllerValue() / 127.0f);
                notifyHostParameterChanged(kWheel);
                return;
            }

            if (ev.isController() && handleCc(ev)) return;
            controllers_.handle(ev);
        }
    }

    // ---- MIDI CC map: the reference hardware's published CC list (firmware 4.2), so controller templates made
    // for it work here. The value sets the parameter directly ("overriding", the reference's default handling);
    // 64 is the centre of a bipolar parameter. With MPE on, only the zone's master channel (1 or 16) is mapped:
    // the note channels' pressure, bend and CC74 stay MPE (the MPE input takes them before this). CC1 (mod wheel),
    // CC2 (breath) and CC64 (sustain) are performance controllers, not parameters.
    int16_t ccParam_[128];

    void buildCcMap()
    {
        for (auto& c : ccParam_) c = -1;
        auto map = [&](int cc, int p) { ccParam_[cc] = (int16_t)p; };
        // analogue section (4..12, 67..82)
        map(4, kFfm); map(5, kGlide); map(6, kEgLevel); map(7, kVolume);
        map(8, kFA); map(9, kFD); map(10, kFS); map(11, kFR); map(12, kFTime);
        map(68, kLegato); map(70, kWave); map(71, kReson); map(72, kAR); map(73, kAA); map(74, kCutoff);
        map(75, kTrack); map(76, kVcoLvl); map(77, kTune2); map(78, kATime); map(79, kAS); map(80, kAD);
        // effects (81..93): FX1 P1 / P2 are GAIN / LVL here, FX2 FEED is P4
        map(81, kHpfCut); map(82, kHpfRes); map(83, kFx1Gain); map(84, kFx1Lvl); map(85, kFx1Mix); map(86, kFx1Type);
        map(87, kFx2P1); map(88, kFx2P2); map(89, kFx2P3); map(90, kFx2P4); map(91, kFx2Mix); map(92, kFx2Type);
        map(93, kFx3P1);
        // modulators: P1..P3, MODE, then the ten DEST levels in our DEST order, then the three custom levels
        const int base[3] = {13, 30, 48};
        for (int m = 0; m < 3; ++m)
        {
            const int b = base[m];
            map(b, modParam(m, mP1)); map(b + 1, modParam(m, mP2)); map(m == 1 ? b + 3 : b + 2, modParam(m, mP3));
            map(m == 1 ? b + 4 : b + 3, modParam(m, mMode));
            const int lv = m == 1 ? b + 5 : b + 4;            // M2's list skips 32
            for (int d = 0; d < 10; ++d) map(lv + d, modParam(m, mLvl0 + d));
        }
        map(27, modParam(0, mLvl0 + 10)); map(28, modParam(0, mLvl0 + 11)); map(29, modParam(0, mLvl0 + 12));
        map(45, modParam(1, mLvl0 + 10)); map(46, modParam(1, mLvl0 + 11)); map(47, modParam(1, mLvl0 + 12));
        map(62, modParam(2, mLvl0 + 10)); map(63, modParam(2, mLvl0 + 11)); map(65, modParam(2, mLvl0 + 12));
    }

    bool handleCc(const mpc::MidiEvent& ev)
    {
        const int n = ev.controller();
        if (n == 2) { breath_ = ev.controllerValue() / 127.0f; return true; }
        if (n < 0 || n > 127 || ccParam_[n] < 0) return false;
        if (mpeOn_ && ev.channel() != 0 && ev.channel() != 15) return true;    // a note channel's CC: not ours
        const int p = ccParam_[n];
        const int v = ev.controllerValue();
        const float norm = v <= 64 ? v / 128.0f : 0.5f + (v - 64) / 126.0f;    // 0, 64 -> centre, 127 -> 1
        setNormalised(p, norm);
        notifyHostParameterChanged(p);
        return true;
    }

    void allNotesOff()
    {
        numHeld_ = 0; releasePending_ = false;
        for (auto& v : voices_) { v.held = false; v.sustained = false; v.release(); }
        for (auto& m : mod_) m.release();
    }

    void pushNote(int note, int channel, int velocity)
    {
        removeNote(note, mpeOn_ ? channel : -1);
        if (numHeld_ == kMaxHeld) { for (int i = 1; i < kMaxHeld; ++i) held_[i - 1] = held_[i]; --numHeld_; }
        held_[numHeld_++] = {note, channel, velocity};
    }
    void removeNote(int note, int channel)
    {
        for (int i = 0; i < numHeld_; ++i)
            if (held_[i].note == note && (channel < 0 || held_[i].channel == channel))
            {
                for (int j = i + 1; j < numHeld_; ++j) held_[j - 1] = held_[j];
                --numHeld_; return;
            }
    }

    // Starts (or re-pitches) a voice. glideFrom < 0: no glide.
    void voiceStart(Voice& v, int note, int channel, int velocity, float glideFrom, bool retrigger)
    {
        const bool sounding = v.amp.isActive();
        if (glideFrom >= 0.0f) { if (!sounding) v.glide.snap(glideFrom); v.glide.setTarget((float)note); }
        else v.glide.snap((float)note);
        v.note = note; v.channel = channel; v.held = true; v.sustained = false; v.age = ++ageCounter_;
        v.press.snap(mpeOn_ && pressOn_ ? notePressure(note, channel) : 0.0f);
        v.slide.snap(mpeOn_ && slideOn_ ? mpeIn_.slide(channel) * 2.0f - 1.0f : 0.0f);
        if (retrigger)
        {
            v.velocity = velocity / 127.0f;
            if (!sounding) v.startPhases(rng_);
            v.amp.noteOn(); v.filt.noteOn();
            for (int m = 0; m < 3; ++m)
            {
                mod_[m].trigger(ms_[m].sync);
            }
        }
        lastNote_ = note;
        ctrl_ = 0;   // recompute pitch and filter now
    }

    void monoStart(int note, int channel, int velocity, bool overlapped)
    {
        Voice& v = voices_[0];
        const bool sounding = v.amp.isActive();
        const bool glide = get(kGlide) > 0.0f && lastNote_ >= 0 && sounding && (!legato_ || overlapped);
        const bool retrigger = !(legato_ && overlapped && sounding);
        voiceStart(v, note, channel, velocity, glide ? v.glide.value() : -1.0f, retrigger);
        releasePending_ = false;
    }
    void monoRelease() { voices_[0].held = false; voices_[0].release(); for (auto& m : mod_) m.release(); }

    void polyNoteOn(int note, int channel, int velocity)
    {
        // the same key again (same channel in MPE) re-uses its voice
        Voice* pick = nullptr;
        for (auto& v : voices_) if (v.note == note && v.amp.isActive() && (!mpeOn_ || v.channel == channel)) { pick = &v; break; }
        if (!pick) for (auto& v : voices_) if (!v.amp.isActive()) { pick = &v; break; }
        if (!pick)
            for (auto& v : voices_)
                if (!v.held && !v.sustained && (!pick || v.age < pick->age)) pick = &v;
        if (!pick) for (auto& v : voices_) if (!pick || v.age < pick->age) pick = &v;
        const float from = get(kGlide) > 0.0f && lastNote_ >= 0 ? (float)lastNote_ : -1.0f;
        voiceStart(*pick, note, channel, velocity, from, true);
    }
    void polyNoteOff(int note, int channel)
    {
        for (auto& v : voices_)
            if (v.held && v.note == note && (!mpeOn_ || v.channel == channel))
            {
                v.held = false;
                if (sustainPedal_) v.sustained = true; else v.release();
            }
        releaseModsIfIdle();
    }
    void releaseModsIfIdle()
    {
        for (auto& v : voices_) if (v.held || v.sustained) return;
        for (auto& m : mod_) m.release();
    }

    // ---- modulation and control rate ---------------------------------------------------------------------------
    // Sums of all modulators per destination for the current control tick.
    struct ModSum
    {
        float cv, cv1, cv2, wave, cut, vca, fx1, ffm, fx2, fx3;
        float res, hpf, egl, vft, aet, vco, f[2][4], f1[2];
        bool rest;                                                          // a STEP of notes on a rest
    } sum_{};
    float restCv_[3][3] = {};

    void runModulators()
    {
        sum_ = ModSum();
        float nextRate[3] = {0, 0, 0};
        // a STEP sequence runs only while something plays: a voice sounds or the MPC's transport runs
        bool sounding = false;
        for (const auto& v : voices_) if (v.held || v.amp.isActive()) { sounding = true; break; }
        const bool live = sounding || transportPlaying_;   // a STEP of notes needs a sounding voice (s.notes)
        for (int m = 0; m < 3; ++m)
        {
            const ModSet& s = ms_[m];
            const float y = s.mode == moophon::Modulator::Step && !(s.notes ? sounding : live) ? mod_[m].hold(s.steps)
                          : mod_[m].tick(s.mode, s.p1, s.p2, s.p3, s.sync, modRate_[m], s.steps, bpm_);
            float pcv = y * s.lvl[dCV] * 24.0f, pcv1 = y * s.lvl[dCV1] * 24.0f, pcv2 = y * s.lvl[dCV2] * 24.0f;
            if (s.mode == moophon::Modulator::Step)   // a step sequence plays whole semitones: its NOTE inside its RANGE
            {
                pcv = stepSemis(y, s.pitchLvl[0], s.depth); pcv1 = stepSemis(y, s.pitchLvl[1], s.depth);
                pcv2 = stepSemis(y, s.pitchLvl[2], s.depth);
                // a rest (NOTE "--"): the step plays no note. The VCA closes and the pitch stays where it was.
                bool rest = false;
                for (int d = 0; d < 3; ++d) if (s.pitchLvl[d] != 0.0f && stepRest(y, s.pitchLvl[d])) rest = true;
                if (rest) { pcv = restCv_[m][0]; pcv1 = restCv_[m][1]; pcv2 = restCv_[m][2]; sum_.rest = true; }
                else { restCv_[m][0] = pcv; restCv_[m][1] = pcv1; restCv_[m][2] = pcv2; }
            }
            sum_.cv += pcv; sum_.cv1 += pcv1; sum_.cv2 += pcv2;
            sum_.wave += y * s.lvl[dWave]; sum_.cut += y * s.lvl[dCut] * 5.0f; sum_.vca += y * s.lvl[dVca];
            sum_.fx1 += y * s.lvl[dFx1]; sum_.ffm += y * s.lvl[dFfm]; sum_.fx2 += y * s.lvl[dFx2]; sum_.fx3 += y * s.lvl[dFx3];
            for (int c = 0; c < 3; ++c)
            {
                const float a = y * s.lvl[dC1 + c];
                switch (s.custom[c])
                {
                    case cRes: sum_.res += a; break;
                    case cHpf: sum_.hpf += a; break;
                    case cEgl: sum_.egl += a; break;
                    case cVft: sum_.vft += a; break;
                    case cAet: sum_.aet += a; break;
                    case cVco: sum_.vco += a; break;
                    case cF11: sum_.f1[0] += a; break;
                    case cF12: sum_.f1[1] += a; break;
                    case cF21: case cF22: case cF23: case cF24: sum_.f[0][s.custom[c] - cF21] += a; break;
                    case cF31: case cF32: case cF33: case cF34: sum_.f[1][s.custom[c] - cF31] += a; break;
                    case cM1R: case cM2R: case cM3R:
                    {
                        const int target = s.custom[c] - cM1R;
                        if (target != m) nextRate[target] += a;     // a modulator never modulates its own rate
                        break;
                    }
                    default: break;
                }
            }
        }
        for (int m = 0; m < 3; ++m) modRate_[m] = mpc::clamp(nextRate[m], -1.0f, 1.0f);
    }

    // Applies an MPE expression amount (-1..1) to its destination.
    // A note's pressure with MPE on: its channel's pressure, or its polyphonic aftertouch when the source sends that
    // instead (the MPC's pads on a track whose own MPE is off), whichever is higher.
    float notePressure(int note, int channel) const
    {
        return std::fmax(mpeIn_.pressure(channel), note >= 0 ? polyAt_[note & 127] : 0.0f);
    }

    void applyMpe(int dest, float amt, float& octaves, float& wave, float& reso, float& vca, float& semis, float& fx3)
    {
        switch (dest)
        {
            case kDestCutoff: octaves += 4.0f * amt; break;
            case kDestWave:   wave += 0.5f * amt; break;
            case kDestReso:   reso += 0.5f * amt; break;
            case kDestVca:    vca += 0.5f * amt; break;
            case kDestPitch:  semis += 2.0f * amt; break;
            case kDestFx3:    fx3 += amt; break;
            default: break;
        }
    }

    // Per control tick: everything that changes slowly. Shared values first, then each sounding voice.
    float fxMod_[3] = {0, 0, 0};

    void updateControl()
    {
        runModulators();
        float waveBase = get(kWave) * 0.01f + sum_.wave, resoBase = get(kReson) * 0.01f + sum_.res;
        float octBase = mpc::clamp(sum_.cut, -10.0f, 10.0f);
        wheel_.setTarget(get(kWheel) * 0.01f);
        if (wheel_.target() == 0.0f && wheel_.value() < 1.0e-5f) wheel_.snap(0.0f);   // no denormal tail
        const float wheel = wheel_.value();
        octBase += 4.0f * get(kWheelCut) * 0.01f * wheel;
        // the mod wheel's vibrato: a 5.5 Hz sine, up to +-50 cents at Wheel>Vib 100
        vibPhase_ += 5.5f * (float)kCtrl / sr_;
        vibPhase_ -= std::floor(vibPhase_);
        const float vib = wheel * get(kWheelVib) * 0.005f * std::sin(6.2831853f * vibPhase_);
        // breath (CC2) opens the filter like aftertouch, by AT>Cut
        if (!mpeOn_) octBase += 4.0f * get(kAtCut) * 0.01f * breath_;
        waveBase += get(kWheelWave) * 0.01f * wheel;
        if (!mpeOn_) octBase += 4.0f * get(kAtCut) * 0.01f * controllers_.aftertouch();
        const float egl = mpc::clamp(get(kEgLevel) * 0.01f + sum_.egl, 0.0f, 1.0f);
        const float track = get(kTrack) * 0.01f, velCut = get(kVelCut) * 0.01f, velVca = get(kVelVca) * 0.01f;
        const float cutoff = get(kCutoff), tune2 = get(kTune2), vcaLvl = get(kVcaLvl) * 0.01f;
        const float ffm = mpc::clamp(get(kFfm) * 0.01f + sum_.ffm, 0.0f, 1.0f) * 3.0f;   // up to 3 octaves at audio rate
        const float vcoGain = 2.0f * mpc::clamp(get(kVcoLvl) * 0.01f + sum_.vco, 0.0f, 1.0f);
        const float bendSt = (float)getInt(kBend);
        // envelope time scaling (FILTER TIME / AMP TIME, plus custom VFT / AET modulation)
        const float fs = timeScale(mpc::clamp(get(kFTime) * 0.01f - sum_.vft, -1.0f, 1.0f));
        const float as = timeScale(mpc::clamp(get(kATime) * 0.01f - sum_.aet, -1.0f, 1.0f));
        const float fA = envMs(get(kFA) * 0.01f) * fs, fD = envMs(get(kFD) * 0.01f) * fs, fS = get(kFS) * 0.01f, fR = envMs(get(kFR) * 0.01f) * fs;
        const float aA = envMs(get(kAA) * 0.01f) * as, aD = envMs(get(kAD) * 0.01f) * as, aS = get(kAS) * 0.01f, aR = envMs(get(kAR) * 0.01f) * as;
        float fx3Add = 0.0f;

        for (int i = 0; i < kVoices; ++i)
        {
            Voice& v = voices_[i];
            if (!(poly_ || i == 0)) continue;
            if (!v.amp.isActive() && !v.held && v.vca.value() < 1.0e-5f) continue;
            const float note = v.glide.value();
            float semis = 0.0f, octaves = octBase, wave = waveBase, reso = resoBase, vcaAdd = 0.0f;
            if (mpeOn_)
            {
                semis += mpeIn_.bendSemitones(v.channel) + mpeIn_.masterBend() * bendSt;
                v.press.setTarget(pressOn_ ? notePressure(v.note, v.channel) : 0.0f);
                v.slide.setTarget(slideOn_ ? mpeIn_.slide(v.channel) * 2.0f - 1.0f : 0.0f);
                float fx = 0.0f;
                if (pressOn_) applyMpe(pressDest_, v.press.value() * pressDepth_, octaves, wave, reso, vcaAdd, semis, fx);
                if (slideOn_) applyMpe(slideDest_, v.slide.value() * slideDepth_, octaves, wave, reso, vcaAdd, semis, fx);
                if (v.held) fx3Add = std::fmax(fx3Add, fx);
            }
            else
            {
                semis += bend_ * bendSt;
                v.press.setTarget(0.0f); v.slide.setTarget(0.0f);
                if (v.note >= 0) octaves += 4.0f * get(kAtCut) * 0.01f * polyAt_[v.note & 127];   // a pad's own pressure
            }
            Ctl& c = v.c;
            const WavePoint wp = wavePoint(wave);
            c.sq1 = wp.sq1; c.saw1 = wp.saw1; c.tri2 = wp.tri2; c.saw2 = wp.saw2; c.fmDepth = wp.fm;
            v.spread.drift(rng_, (float)kCtrl / sr_);
            v.sq1.setPulseWidth(mpc::clamp(wp.pw + v.spread.pw, 0.05f, 0.95f));

            const float base = note + semis + sum_.cv + vib;
            c.hz1 = midiToHz(base + sum_.cv1 + v.spread.semis1());
            c.hz2 = midiToHz(base + tune2 + sum_.cv2 + v.spread.semis2());
            v.tri2.setFrequency(c.hz2); v.saw2.setFrequency(c.hz2);
            if (c.fmDepth <= 0.0f) { v.sq1.setFrequency(c.hz1); v.saw1.setFrequency(c.hz1); }

            octaves += egl * v.filtLevel * 8.0f;
            octaves += track * (note - 60.0f) / 12.0f;
            octaves += 3.0f * velCut * (v.velocity - 0.5f);
            octaves += v.spread.octaves();
            v.filter.set(cutoff * std::pow(2.0f, mpc::clamp(octaves, -10.0f, 10.0f)), reso);
            c.ffm = ffm;
            c.vcoGain = vcoGain;
            c.vcaMod = sum_.vca + vcaAdd;
            c.rest = sum_.rest;
            // the VCA opens only with a note: a modulator on VCA, free-running or KEY, shapes the note and never sounds
            // the voice on its own (no drone without a key)
            c.amp = vcaLvl * (1.0f - velVca * (1.0f - v.velocity));
            if (v.snapGain) { v.gain.snap(c.amp); v.snapGain = false; } else v.gain.setTarget(c.amp);
            v.filt.set(fA, fD, fS, fR);
            v.amp.set(aA, aD, aS, aR);
        }
        fxMod_[0] = sum_.fx1; fxMod_[1] = sum_.fx2; fxMod_[2] = sum_.fx3 + fx3Add;
    }

    void updateEffects()
    {
        auto c01 = [](float x) { return mpc::clamp(x, 0.0f, 1.0f); };
        fx1_.set(getInt(kFx1Type), c01(get(kHpfCut) * 0.01f + sum_.hpf), get(kHpfRes) * 0.01f,
                 c01(get(kFx1Gain) * 0.01f + sum_.f1[0]), c01(get(kFx1Lvl) * 0.01f + sum_.f1[1]), c01(get(kFx1Mix) * 0.01f + fxMod_[0]));
        fx2_.set(getInt(kFx2Type), c01(get(kFx2P1) * 0.01f + sum_.f[0][0]), c01(get(kFx2P2) * 0.01f + sum_.f[0][1]),
                 c01(get(kFx2P3) * 0.01f + sum_.f[0][2]), c01(get(kFx2P4) * 0.01f + sum_.f[0][3]), c01(get(kFx2Mix) * 0.01f + fxMod_[1]));
        fx3_.set(getInt(kFx3Type), c01(get(kFx3P1) * 0.01f + sum_.f[1][0]), c01(get(kFx3P2) * 0.01f + sum_.f[1][1]),
                 c01(get(kFx3P3) * 0.01f + sum_.f[1][2]), c01(get(kFx3P4) * 0.01f + sum_.f[1][3]), c01(get(kFx3Mix) * 0.01f + fxMod_[2]),
                 getInt(kFx3Sync) == 1, bpm_);
    }

    // ---- the white type buttons: a press sets "Next" to 1; step the type on and set it back to 0 ----------------
    void stepTypes()
    {
        const int target[6] = {modParam(0, mMode), modParam(1, mMode), modParam(2, mMode), kFx1Type, kFx2Type, kFx3Type};
        const int count[6] = {4, 4, 4, 6, 5, 5};
        for (int k = 0; k < 6; ++k)
        {
            const int n = kNextM1 + k;
            if (!getBool(n)) continue;
            set(target[k], (float)((getInt(target[k]) + 1) % count[k]));
            notifyHostParameterChanged(target[k]);
            set(n, 0.0f);
            notifyHostParameterChanged(n);
        }
    }

    // ---- the FILTER / AMP tab's envelope pictures. Each stage's time as the engine runs it (the stage times scaled
    // by FILTER TIME / AMP TIME; modulation left out so the picture holds still), 1 ms .. 10 s on a log scale in
    // kEnvSteps steps, and the sustain level in 11 steps (one per OLED row). Written only when they change.
    static constexpr int kEnvSteps = 8;
    static int envStep(float ms)
    {
        return mpc::clamp((int)std::lround(std::log10(std::fmax(ms, 1.0f)) / 4.0f * (float)(kEnvSteps - 1)), 0, kEnvSteps - 1);
    }
    void updateEnvViews()
    {
        const int base[2] = {kFA, kAA}, time[2] = {kFTime, kATime};
        for (int e = 0; e < 2; ++e)
        {
            const float sc = timeScale(mpc::clamp(get(time[e]) * 0.01f, -1.0f, 1.0f));
            const int a = envStep(envMs(get(base[e]) * 0.01f) * sc), d = envStep(envMs(get(base[e] + 1) * 0.01f) * sc);
            const int sl = mpc::clamp((int)std::lround(get(base[e] + 2) * 0.1f), 0, 10);
            const int r = envStep(envMs(get(base[e] + 3) * 0.01f) * sc);
            const int v[3] = {a, d * 11 + sl, r * 11 + sl};
            for (int k = 0; k < 3; ++k)
            {
                const int p = kEnvView0 + 3 * e + k;
                if (getInt(p) != v[k]) { set(p, (float)v[k]); notifyHostParameterChanged(p); }
            }
        }
    }

    // ---- the WAVE scope: the skin draws one picture per TUNE 2 value below (skin.py TUNE_VIEW, the same list) and
    // shows the one nearest TUNE 2. A plugin-side index, because the MPC does not apply the skin's own fine
    // RangedEnabling on TUNE 2 (481 steps); IndexedEnabling on a small int parameter works, as for Pop Left / Right.
    static constexpr int kNumTuneView = 32;
    static constexpr float kTuneViewSt[kNumTuneView] = {0.0f, 0.05f, 0.1f, 0.15f, 0.25f, 0.4f, 0.6f, 0.8f,
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24};
    void updateTuneView()
    {
        const float t = get(kTune2);
        int b = 0;
        while (b + 1 < kNumTuneView && t > 0.5f * (kTuneViewSt[b] + kTuneViewSt[b + 1])) ++b;
        if (getInt(kTuneView) != b) { set(kTuneView, (float)b); notifyHostParameterChanged(kTuneView); }
    }

    // ---- STEP: P2 (EDIT) picks the step being edited and P3 (VALUE) is its value. Picking a step (or a program / state
    // bringing new values) shows its value on P3; turning P3 writes the step. With DEST on CV, CV1 or CV2 the
    // OLED names LVL RANGE and VALUE NOTE: RANGE is LVL in whole semitones (100 = +24, 50 = +12, -50 = -12), the
    // pitch of a step at VALUE 100, and NOTE the whole semitones the step plays inside it (VALUE x RANGE x DEPTH,
    // rounded): exactly what runModulators plays (stepSemis). The edited step's NOTE is on the read-only
    // The OLED draws NOTE from VALUE in one of 49 pictures, chosen by the read-only kStepRange0 + m (RANGE + 24);
    // kStepPos0 + m is the step playing now, which the screen runs.
    static constexpr int kNoteRange = 24;
    static float stepRange(float lvl) { return std::round(lvl * 0.24f); }                  // LVL -100..100 -> semitones
    // NOTE's scale: |RANGE| + 2 positions over VALUE 0..100, k = round(VALUE x (|RANGE| + 1)): k = 0 is a rest
    // ("--", no note), k >= 1 is the note k - 1 semitones from the key (down for a negative RANGE). The skin's NOTE
    // pictures have one frame per position, so the MPC picks frame k from VALUE by the same rounding.
    static constexpr int kRest = 1000;
    static int stepK(float step01, float lvl)
    {
        const int n = std::abs((int)stepRange(lvl)) + 1;
        return mpc::clamp((int)std::round(step01 * (float)n), 0, n);
    }
    static bool stepRest(float step01, float lvl) { return stepK(step01, lvl) == 0; }
    static float stepSemis(float step01, float lvl, float depth01)
    {
        const int k = stepK(step01, lvl);
        return k == 0 ? 0.0f : std::round((stepRange(lvl) < 0.0f ? -1.0f : 1.0f) * (float)(k - 1) * depth01);
    }
    static float stepValue(int semis, int range)          // a program's step: the VALUE of that note in that RANGE
    { return (float)(std::abs(semis) + 1) * 100.0f / (float)(std::abs(range) + 1); }
    static int noteCode(int note) { return note == kRest ? 2 * kNoteRange + 1 : note + kNoteRange; }   // Play Note
    template <class G> static bool stepPlaysNotes(G g)
    { return (int)g(mMode) == moophon::Modulator::Step && (g(mLvl0 + dCV) != 0.0f || g(mLvl0 + dCV1) != 0.0f || g(mLvl0 + dCV2) != 0.0f); }
    template <class G> static int stepNoteOf(G g, int step = -1)   // g(offset in the modulator block) -> plain value;
    {                                                                  // step -1: the one being edited (P2)
        if ((int)g(mMode) != moophon::Modulator::Step) return 0;
        const int d = (int)g(mDest);
        if (d > dCV2) return 0;
        if (step < 0) step = moophon::Modulator::stepIndex(g(mP2) * 0.01f);
        const float st = g(mStep0 + mpc::clamp(step, 0, moophon::Modulator::kMaxSteps - 1)) * 0.01f;
        if (g(mLvl0 + d) != 0.0f && stepRest(st, g(mLvl0 + d))) return kRest;
        return mpc::clamp((int)stepSemis(st, g(mLvl0 + d), g(mDepth) * 0.01f), -kNoteRange, kNoteRange);
    }
    static constexpr float kStepEps = 0.01f;               // of VALUE's 0..100
    template <class G> static int stepRangeOf(G g)        // the shown DEST's RANGE, 0 off pitch or off STEP
    {
        const int d = (int)g(mDest);
        if ((int)g(mMode) != moophon::Modulator::Step || d > dCV2) return 0;
        return mpc::clamp((int)stepRange(g(mLvl0 + d)), -kNoteRange, kNoteRange);
    }
    int stepSel_[3] = {-1, -1, -1};
    float stepP3_[3] = {}, stepVal_[3] = {};
    int noteShown_[3] = {kNoteRange, kNoteRange, kNoteRange};
    int posShown_[3] = {};
    bool transportPlaying_ = false;
    int playShown_[3] = {kNoteRange, kNoteRange, kNoteRange};
    int notesShown_[3] = {};
    void updateStepEdit()
    {
        for (int m = 0; m < 3; ++m)
        {
            if (getInt(modParam(m, mMode)) == moophon::Modulator::Step)
            {
                const int i = moophon::Modulator::stepIndex(get(modParam(m, mP2)) * 0.01f);
                const int sp = modParam(m, mStep0 + i), pp = modParam(m, mP3);
                const float st = get(sp), p3 = get(pp);
                // VALUE being turned wins over a step value that comes back from the host (its echo of our own
                // write, a hair off after the round trip): pulling VALUE back to it froze the MPC's value knob.
                // Differences below kStepEps are that echo, not a change.
                const bool turned = std::fabs(p3 - stepP3_[m]) > kStepEps, moved = std::fabs(st - stepVal_[m]) > kStepEps;
                if (i != stepSel_[m] || (moved && !turned))          // another step, or new values: show it
                {
                    if (std::fabs(p3 - st) > kStepEps) { set(pp, st); notifyHostParameterChanged(pp); }
                }
                else if (turned && std::fabs(st - p3) > kStepEps) { set(sp, p3); notifyHostParameterChanged(sp); }   // VALUE turned: write it
                stepSel_[m] = i; stepP3_[m] = get(pp); stepVal_[m] = get(sp);
            }
            else stepSel_[m] = -1;
            const int base = modParam(m, 0);
            const int n = stepRangeOf([this, base](int off) { return get(base + off); }) + kNoteRange;
            if (n != noteShown_[m]) { noteShown_[m] = n; set(kStepRange0 + m, (float)n); notifyHostParameterChanged(kStepRange0 + m); }
            else if (getInt(kStepRange0 + m) != n) set(kStepRange0 + m, (float)n);
            // the playing step, so the screen shows the sequence run (and its speed)
            // (written when the sequence moves, so a loaded state keeps its number until the next step; hidden off STEP)
            if (getInt(modParam(m, mMode)) == moophon::Modulator::Step)
            {
                const int pos = mod_[m].currentStep();
                if (pos != posShown_[m])
                {
                    posShown_[m] = pos;
                    if (getInt(kStepPos0 + m) != pos) { set(kStepPos0 + m, (float)pos); notifyHostParameterChanged(kStepPos0 + m); }
                }
            }
            // the shown step's semitones (from the shown number, so a loaded state stays as it was saved)
            const int pn = noteCode(stepNoteOf([this, base](int off) { return get(base + off); }, getInt(kStepPos0 + m)));
            if (pn != playShown_[m]) { playShown_[m] = pn; set(kPlayNote0 + m, (float)pn); notifyHostParameterChanged(kPlayNote0 + m); }
            else if (getInt(kPlayNote0 + m) != pn) set(kPlayNote0 + m, (float)pn);
            const int nt = stepPlaysNotes([this, base](int off) { return get(base + off); }) ? 1 : 0;   // KEY lit and fixed
            if (nt != notesShown_[m]) { notesShown_[m] = nt; set(kStepNotes0 + m, (float)nt); notifyHostParameterChanged(kStepNotes0 + m); }
            else if (getInt(kStepNotes0 + m) != nt) set(kStepNotes0 + m, (float)nt);
        }
    }

    // ---- the OLED headers show a panel knob while it turns. Each half's header (kPopL, kPopR) shows the knob and
    // its value (the skin binds the picture to the knob's own parameter) until kPopHoldMs after its last move. A knob
    // that starts to turn takes a free header (left first), else the one whose knob moved least recently, so with more
    // than two turning the two newest show. Changes to more than two knobs in one block (a program, a loaded state)
    // and the first half second after a reset show nothing.
    static constexpr int kNumPopKnobs = 8;
    static constexpr float kPopHoldMs = 700.0f;
    static constexpr int kPopKnobs[kNumPopKnobs] = {kCutoff, kTune2, kWave, kReson, kEgLevel, kVolume, kFTime, kATime};
    float popLast_[kNumPopKnobs] = {};
    int popHold_[2] = {0, 0};
    int popQuiet_ = 0;
    void updatePops(int frames)
    {
        int moved[kNumPopKnobs], n = 0;
        for (int k = 0; k < kNumPopKnobs; ++k)
        {
            const float v = get(kPopKnobs[k]);
            if (v != popLast_[k]) { popLast_[k] = v; moved[n++] = k; }
        }
        int slot[2] = {getInt(kPopL), getInt(kPopR)};
        if (popQuiet_ > 0) { popQuiet_ -= frames; n = 0; }
        if (n > 2) n = 0;
        const int hold = (int)(kPopHoldMs * 0.001f * sr_);
        for (int i = 0; i < n; ++i)
        {
            const int id = moved[i] + 1;
            int s = slot[0] == id ? 0 : slot[1] == id ? 1 : -1;
            if (s < 0) s = slot[0] == 0 ? 0 : slot[1] == 0 ? 1 : (popHold_[0] <= popHold_[1] ? 0 : 1);
            slot[s] = id;
            popHold_[s] = hold;
        }
        for (int s = 0; s < 2; ++s)
        {
            if (popHold_[s] > 0) popHold_[s] -= frames;
            else slot[s] = 0;
            const int p = s == 0 ? kPopL : kPopR;
            if (getInt(p) != slot[s]) { set(p, (float)slot[s]); notifyHostParameterChanged(p); }
        }
    }

    // ---- the panel's MIDI LED: lit for 60 ms after any MIDI the plugin receives
    int midiBlinkLeft_ = 0;
    void updateMidiLed(int frames)
    {
        const bool midi = midiBlinkLeft_ > 0;
        midiBlinkLeft_ = std::max(0, midiBlinkLeft_ - frames);
        if (getBool(kMidiLed) != midi) { set(kMidiLed, midi ? 1.0f : 0.0f); notifyHostParameterChanged(kMidiLed); }
    }

    // ---- the MPE VIEW tab: the newest held note, live ---------------------------------------------------------
    // Pos: 0 idle, else 1 + x * kVizCells + y, the press on a kVizCells square grid: x from the note's bend (-1..1,
    // left to right), y from its slide (0..1, bottom to top). Press, Slide 0..100; Bend in semitones as the engine
    // bends the note; Note 0 none, else 1 + note. Press / Slide Now and Base: where the expression's destination
    // sits (0..100 of its own range) with and without the expression. MPE off: the bend wheel, slide in the middle,
    // pressure from channel or polyphonic aftertouch, and no destinations (Now = Base).
    static constexpr int kVizCells = 9;
    enum { vPos, vPress, vSlide, vBend, vNote, vPressNow, vPressBase, vSlideNow, vSlideBase, kNumViz };
    int viz_[kNumViz] = {};
    float destBase(int dest) const
    {
        switch (dest)
        {
            case kDestCutoff: return getNormalised(kCutoff);
            case kDestWave:   return getNormalised(kWave);
            case kDestReso:   return getNormalised(kReson);
            case kDestVca:    return getNormalised(kVcaLvl);
            case kDestPitch:  return 0.5f;
            case kDestFx3:    return getNormalised(kFx3Mix);
            default:          return 0.0f;
        }
    }
    // the destination's move for an amount (applyMpe's units) in 0..1 of the read-out's range
    static float destSpan(int dest, float amt)
    {
        switch (dest)
        {
            case kDestCutoff: return 4.0f * amt / 9.97f;     // octaves over the 20 Hz .. 20 kHz knob
            case kDestPitch:  return 0.25f * amt;            // +-2 semitones over +-8
            case kDestFx3:    return amt;
            default:          return 0.5f * amt;
        }
    }
    void updateViz()
    {
        const Voice* v = nullptr;
        for (int k = 0; k < (poly_ ? kVoices : 1); ++k)
        {
            const Voice& c = voices_[k];
            if ((c.held || c.sustained) && c.note >= 0 && (!v || c.age > v->age)) v = &c;
        }
        int out[kNumViz] = {};
        const float pb = destBase(pressDest_), sb = destBase(slideDest_);
        out[vPressBase] = out[vPressNow] = (int)std::lround(pb * 100.0f);
        out[vSlideBase] = out[vSlideNow] = (int)std::lround(sb * 100.0f);
        if (v)
        {
            float b, sl, z, semis;
            const float bendSt = (float)getInt(kBend);
            if (mpeOn_)
            {
                b = mpeIn_.bend(v->channel); sl = mpeIn_.slide(v->channel); z = notePressure(v->note, v->channel);
                semis = mpeIn_.bendSemitones(v->channel) + mpeIn_.masterBend() * bendSt;
            }
            else
            {
                b = bend_; sl = 0.5f; z = std::fmax(controllers_.aftertouch(), polyAt_[v->note & 127]);
                semis = bend_ * bendSt;
            }
            const int n = kVizCells - 1;
            const int x = mpc::clamp((int)std::lround((b + 1.0f) * 0.5f * n), 0, n);
            const int y = mpc::clamp((int)std::lround(sl * n), 0, n);
            out[vPos] = 1 + x * kVizCells + y;
            out[vPress] = mpc::clamp((int)std::lround(z * 100.0f), 0, 100);
            out[vSlide] = mpc::clamp((int)std::lround(sl * 100.0f), 0, 100);
            out[vBend] = mpc::clamp((int)std::lround(semis), -96, 96);
            out[vNote] = 1 + (v->note & 127);
            if (mpeOn_ && pressOn_)
                out[vPressNow] = mpc::clamp((int)std::lround((pb + destSpan(pressDest_, v->press.value() * pressDepth_)) * 100.0f), 0, 100);
            if (mpeOn_ && slideOn_)
                out[vSlideNow] = mpc::clamp((int)std::lround((sb + destSpan(slideDest_, v->slide.value() * slideDepth_)) * 100.0f), 0, 100);
        }
        for (int k = 0; k < kNumViz; ++k)
        {
            // The host hears only of a real change. A read-out the host itself wrote is put back silently: telling
            // the host about it could start a write-and-notify loop with the MPC every block.
            if (out[k] != viz_[k]) { viz_[k] = out[k]; set(kViz0 + k, (float)out[k]); notifyHostParameterChanged(kViz0 + k); }
            else if (getInt(kViz0 + k) != out[k]) set(kViz0 + k, (float)out[k]);
        }
    }

    // ---- rendering ---------------------------------------------------------------------------------------------
    void render(mpc::ProcessContext& ctx, int from, int to)
    {
        float* L = ctx.outputs[0];
        float* R = ctx.numOutputs > 1 ? ctx.outputs[1] : nullptr;
        if (from == 0) updateEffectsPending_ = true;
        const int nv = poly_ ? kVoices : 1;
        const float polyGain = poly_ ? 0.6f : 1.0f;   // several voices sum: keep chords near a single note's level
        for (int i = from; i < to; ++i)
        {
            controllers_.tick();
            wheel_.process();
            float aenv[kVoices];
            for (int k = 0; k < nv; ++k)
            {
                Voice& v = voices_[k];
                v.filtLevel = v.filt.process();
                aenv[k] = v.amp.process();
                v.press.process(); v.slide.process();
            }
            if ((ctrl_++ % kCtrl) == 0)
            {
                updateControl();
                if (updateEffectsPending_) { updateEffects(); updateEffectsPending_ = false; }
            }
            float sum = 0.0f;
            for (int k = 0; k < nv; ++k)
            {
                Voice& v = voices_[k];
                v.glide.process();
                const Ctl& c = v.c;
                const float vcaMod = v.amp.isActive() ? c.vcaMod : 0.0f;
                v.vca.setTarget(c.rest ? 0.0f : mpc::clamp(aenv[k] + vcaMod, 0.0f, 1.0f));   // a STEP rest: silent
                const float g = v.vca.process();
                if (!v.amp.isActive() && g <= 1.0e-5f) continue;
                const float t2 = v.tri2.process();
                const float s2 = v.saw2.process();
                if (c.fmDepth > 0.0f)
                {
                    const float f = c.hz1 * fastExp2(c.fmDepth * 2.0f * t2);
                    v.sq1.setFrequency(f); v.saw1.setFrequency(f);
                }
                const float mix = v.sq1.process() * c.sq1 + v.saw1.process() * c.saw1 + t2 * c.tri2 + s2 * c.saw2;
                // VCO LVL drives the filter input: clean up to about 50 %, then the mix saturates, as an analogue
                // mixer overdriving the filter's input stage does
                const float y = v.filter.process(v.drive.process(mix * 0.5f * c.vcoGain), c.ffm * t2);
                sum += 1.98f * y * g * v.gain.process();     // 1.8, plus 0.8 dB back for what the input drive rounds off
            }
            float l = sum * polyGain, r = l;
            fx1_.process(l, r);
            fx2_.process(l, r);
            fx3_.process(l, r);
            const float vol = volume_.process();
            L[i] = flushDenormal(sanitize(softClip(l * vol)));   // gentle safety limit; no denormal tails out
            if (R) R[i] = flushDenormal(sanitize(softClip(r * vol)));
        }
    }

    // ---- state -------------------------------------------------------------------------------------------------
    Voice voices_[kVoices];
    MidiControllers controllers_;
    MpeInput mpeIn_;
    Smoother volume_, wheel_;
    float polyAt_[128] = {};                          // polyphonic aftertouch per note : AT>Cut per voice (MPE off), Press (MPE on)
    moophon::Modulator mod_[3];
    moophon::Fx1 fx1_;
    moophon::Fx2 fx2_;
    moophon::Fx3 fx3_;
    float modRate_[3] = {0, 0, 0};

    Held held_[kMaxHeld] = {};
    int numHeld_ = 0;
    bool sustainPedal_ = false, releasePending_ = false, legato_ = false, poly_ = false, updateEffectsPending_ = true;
    int lastNote_ = -1, ctrl_ = 0;
    uint32_t ageCounter_ = 0;
    float bend_ = 0.0f;
    bool mpeOn_ = false, pressOn_ = false, slideOn_ = false;
    int pressDest_ = 0, slideDest_ = 0;
    float pressDepth_ = 1.0f, slideDepth_ = 1.0f;
};

MPC_PLUGIN_ENTRY(MooPhon)
