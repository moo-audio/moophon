// mods.h - MooPhon's modulators M1, M2, M3.
//
// SPDX-License-Identifier: MIT
//
// Each modulator runs one source at a time [reference manual]:
//   LFO     P1 RATE, P2 WAVE (TRI, SQR, 25%, TRAP, CHAOS), P3 FADE (-100 fade out .. +100 fade in; -100 = one shot)
//   ENV     P1 A, P2 D/R, P3 S                         (single shot, triggered by each new note)
//   RANDOM  P1 RATE, P2 LAG, P3 PROB
//   STEP    P1 STEPS (1..16), P2 EDIT (the step being edited, UI only), P3 VALUE (UI only; the step values are their
//           own parameters). Steps advance on 16th notes of the host tempo and, with KEY, restart with each new
//           note. The plugin holds them (hold()) while nothing plays, and a STEP sent to pitch is always KEY and
//           runs only while a voice sounds (the plugin's readSettings / runModulators).
// Sync: FREE, KEY (restart with each new note), BPM (rates are note divisions), BPM KEY.
//
// Runs at control rate: tick() advances by n samples and returns the output (LFO / RANDOM -1..1, ENV / STEP 0..1).

#ifndef MOOPHON_MODS_H
#define MOOPHON_MODS_H

#include "dsp/math.h"
#include "dsp/adsr.h"
#include "dsp/noise.h"

#include <cmath>

namespace moophon {

using namespace mpc::dsp;

class Modulator
{
public:
    enum Mode { Lfo, Env, Random, Step, kNumModes };
    enum Sync { Free, Key, Bpm, BpmKey, kNumSyncs };
    enum LfoWave { Tri, Sqr, Pulse25, Trap, Chaos, kNumWaves };
    static constexpr int kMaxSteps = 16;
    static constexpr int kNumDivs = 17;

    void prepare(float sr, int ctrlInterval)
    {
        sr_ = sr; ctrl_ = ctrlInterval;
        env_.setSampleRate(sr / (float)ctrlInterval);   // the envelope advances once per control tick
        reset();
    }

    void reset()
    {
        phase_ = 0.0f; chaosAmp_ = 1.0f; fadeT_ = 0.0f; oneShotDone_ = false;
        env_.reset(); rnd_ = 0.0f; rndTarget_ = 0.0f; stepIdx_ = 0; stepPhase_ = 0.0;
        out_ = 0.0f;
    }

    // A new note: restarts what follows the key.
    void trigger(int sync)
    {
        if (sync == Key || sync == BpmKey) { phase_ = 0.0f; }
        fadeT_ = 0.0f; oneShotDone_ = false;
        env_.noteOn();
        if (sync == Key || sync == BpmKey) { stepIdx_ = 0; stepPhase_ = 0.0; }   // STEP with KEY off runs on
    }
    void release() { env_.noteOff(); }

    // p1..p3: 0..1. rateMod: -1..1 from another modulator (+-3 octaves). steps: 16 values 0..1.
    float tick(int mode, float p1, float p2, float p3, int sync, float rateMod, const float* steps, double bpm)
    {
        const float dt = (float)ctrl_ / sr_;
        const bool beat = (sync == Bpm || sync == BpmKey) && bpm > 0.0;
        switch (mode)
        {
            case Lfo:
            {
                const float hz = rate(p1, beat, bpm) * std::pow(2.0f, 3.0f * rateMod);
                float ph = phase_ + hz * dt;
                const bool wrapped = ph >= 1.0f;
                ph -= std::floor(ph);
                if (wrapped && chaosCycle()) chaosAmp_ = 0.2f + 0.8f * rng_.nextFloat();
                const float fade = p3 * 2.0f - 1.0f;
                if (fade <= -0.995f && wrapped) oneShotDone_ = true;
                phase_ = ph;
                float y = shape(wave(p2), ph);
                // FADE
                fadeT_ += dt;
                float g = 1.0f;
                if (fade > 0.005f) g = mpc::clamp(fadeT_ / (fade * 5.0f), 0.0f, 1.0f);
                else if (fade <= -0.995f) g = oneShotDone_ ? 0.0f : 1.0f;
                else if (fade < -0.005f) g = 1.0f - mpc::clamp(fadeT_ / (-fade * 5.0f), 0.0f, 1.0f);
                out_ = y * g;
                break;
            }
            case Env:
            {
                const float a = logMap(p1), dr = logMap(p2);
                env_.set(a, dr, p3, dr);
                out_ = env_.process();
                break;
            }
            case Random:
            {
                const float hz = rate(p1, beat, bpm) * std::pow(2.0f, 3.0f * rateMod);
                phase_ += hz * dt;
                if (phase_ >= 1.0f)
                {
                    phase_ -= std::floor(phase_);
                    if (rng_.nextFloat() < p3) rndTarget_ = rng_.nextBipolar();   // PROB
                }
                const float lagS = 2.0f * p2 * p2;                                // LAG: 0..2 s
                const float k = lagS > 0.0005f ? 1.0f - std::exp(-dt / lagS) : 1.0f;
                rnd_ += k * (rndTarget_ - rnd_);
                out_ = rnd_;
                break;
            }
            case Step:
            {
                const int n = numSteps(p1);
                const double spb = 60.0 / (bpm > 0.0 ? bpm : 120.0) / 4.0;         // 16th notes
                stepPhase_ += (double)dt * std::pow(2.0, 3.0 * rateMod);
                while (stepPhase_ >= spb) { stepPhase_ -= spb; stepIdx_ = (stepIdx_ + 1) % n; }
                if (stepIdx_ >= n) stepIdx_ = 0;
                out_ = steps ? steps[stepIdx_] : 0.0f;
                break;
            }
            default: out_ = 0.0f; break;
        }
        return out_;
    }

    float output() const { return out_; }
    int currentStep() const { return stepIdx_; }
    // STEP with nothing playing: the sequence stands on its step (it moves only while something sounds)
    float hold(const float* steps) { if (steps) out_ = steps[stepIdx_ < kMaxSteps ? stepIdx_ : 0]; return out_; }

    static int numSteps(float p1) { return 1 + mpc::clamp((int)std::floor(p1 * 15.0f + 0.5f), 0, kMaxSteps - 1); }
    static int stepIndex(float p2) { return mpc::clamp((int)std::floor(p2 * 15.0f + 0.5f), 0, kMaxSteps - 1); }
    static int wave(float p2) { return mpc::clamp((int)(p2 * 4.999f), 0, kNumWaves - 1); }
    // LFO / RANDOM rate: 0.05 .. 30 Hz free, or a note division.
    static float freeHz(float p1) { return 0.05f * std::pow(600.0f, mpc::clamp(p1, 0.0f, 1.0f)); }
    static int division(float p1) { return mpc::clamp((int)(p1 * ((float)kNumDivs - 0.001f)), 0, kNumDivs - 1); }
    static float divisionBeats(int i)
    {
        static const float beats[kNumDivs] = {32.0f, 16.0f, 8.0f, 6.0f, 4.0f, 3.0f, 2.0f, 1.5f, 1.0f, 0.75f,
                                              0.6667f, 0.5f, 0.375f, 0.3333f, 0.25f, 0.1667f, 0.125f};
        return beats[mpc::clamp(i, 0, kNumDivs - 1)];
    }
    static const char* divisionName(int i)
    {
        static const char* names[kNumDivs] = {"8 BAR", "4 BAR", "2 BAR", "1/1.", "1/1", "1/2.", "1/2", "1/4.", "1/4",
                                              "1/8.", "1/4T", "1/8", "1/16.", "1/8T", "1/16", "1/16T", "1/32"};
        return names[mpc::clamp(i, 0, kNumDivs - 1)];
    }
    // ENV times: 1 ms .. 10 s
    static float logMap(float t) { return 1.0f * std::pow(10000.0f, mpc::clamp(t, 0.0f, 1.0f)); }

private:
    float rate(float p1, bool beat, double bpm) const
    {
        if (beat) return (float)(bpm / 60.0) / divisionBeats(division(p1));
        return freeHz(p1);
    }
    bool chaosCycle() const { return true; }

    float shape(int w, float ph) const
    {
        switch (w)
        {
            case Tri:     return ph < 0.5f ? 4.0f * ph - 1.0f : 3.0f - 4.0f * ph;
            case Sqr:     return ph < 0.5f ? 1.0f : -1.0f;
            case Pulse25: return ph < 0.25f ? 1.0f : -1.0f;
            case Trap:
            {
                const float t = ph < 0.5f ? 4.0f * ph - 1.0f : 3.0f - 4.0f * ph;
                return mpc::clamp(2.0f * t, -1.0f, 1.0f);
            }
            case Chaos:   return (1.0f - 2.0f * ph) * chaosAmp_;     // falling saw, random height per cycle
            default:      return 0.0f;
        }
    }

    float sr_ = 44100.0f;
    int ctrl_ = 16;
    float phase_ = 0.0f, chaosAmp_ = 1.0f, fadeT_ = 0.0f;
    bool oneShotDone_ = false;
    ADSR env_;
    float rnd_ = 0.0f, rndTarget_ = 0.0f;
    int stepIdx_ = 0;
    double stepPhase_ = 0.0;
    float out_ = 0.0f;
    Xorshift32 rng_;
};

} // namespace moophon

#endif // MOOPHON_MODS_H
