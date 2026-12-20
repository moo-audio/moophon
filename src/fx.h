// fx.h - MooPhon's three effect slots: FX1 (high-pass + distortion), FX2 (enhancers), SPACE (reflections; FX3 in the code).
//
// SPDX-License-Identifier: MIT
//
// All algorithms are written from scratch from textbook structures:
//   FX1  HPF: 2-pole state-variable high-pass (framework SVF). Distortions: memoryless waveshapers, sample-and-hold
//        decimation with bit reduction.
//   FX2  Chorus / ensemble / flanger: modulated fractional delay lines. Phaser: a frequency shifter (Hilbert
//        transformer built from two 4-stage all-pass chains; the widely published public-domain coefficient set by
//        Olli Niemitalo) inside a positive feedback loop, the classic "barber pole" structure. Pitch: two crossfaded
//        read heads with Hermite (4-point cubic) interpolation.
//   SPACE Delay / ping-pong: stereo delay lines with a filter in the loop. Large / soft reverb: feedback delay
//        networks (8 and 4 lines, Hadamard / Householder mixing). Cloud: up to 12 grains read from a recording
//        buffer.
//
// Realtime: every buffer is sized in prepare(); process() only reads and writes them.
//
// Slot controls are generic (P1..P4 + MIX, 0..1 each) as on the reference hardware; their meaning follows TYPE.

#ifndef MOOPHON_FX_H
#define MOOPHON_FX_H

#include "dsp/math.h"
#include "dsp/svf.h"
#include "dsp/noise.h"

#include <cmath>
#include <cstring>
#include <vector>

namespace moophon {

using namespace mpc::dsp;

constexpr float kTwoPi = 6.28318530718f;

inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
// 0..1 -> lo..hi on a log scale.
inline float logMap(float t, float lo, float hi) { return lo * std::pow(hi / lo, mpc::clamp(t, 0.0f, 1.0f)); }

// ----- small building blocks -------------------------------------------------------------------------------------
class Ring
{
public:
    void prepare(int maxSamples)
    {
        int n = 1;
        while (n < maxSamples + 4) n <<= 1;
        buf_.assign((size_t)n, 0.0f);
        mask_ = n - 1; pos_ = 0;
    }
    void reset() { if (!buf_.empty()) std::memset(buf_.data(), 0, buf_.size() * sizeof(float)); pos_ = 0; }
    int size() const { return mask_ + 1; }
    void write(float x) { buf_[(size_t)pos_] = x; pos_ = (pos_ + 1) & mask_; }
    // d = 1 is the newest sample
    float at(int d) const { return buf_[(size_t)((pos_ - d) & mask_)]; }
    float linear(float d) const
    {
        d = mpc::clamp(d, 1.0f, (float)(mask_ - 2));
        const int i = (int)d; const float f = d - (float)i;
        return lerpf(at(i), at(i + 1), f);
    }
    float hermite(float d) const
    {
        d = mpc::clamp(d, 2.0f, (float)(mask_ - 3));
        const int i = (int)d; const float f = d - (float)i;
        const float xm1 = at(i - 1), x0 = at(i), x1 = at(i + 1), x2 = at(i + 2);
        const float c1 = 0.5f * (x1 - xm1);
        const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
        const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
        return ((c3 * f + c2) * f + c1) * f + x0;
    }
private:
    std::vector<float> buf_;
    int mask_ = 0, pos_ = 0;
};

struct OnePole   // y += a (x - y)
{
    float a = 1.0f, y = 0.0f;
    void setHz(float hz, float sr) { a = 1.0f - std::exp(-kTwoPi * mpc::clamp(hz, 5.0f, 0.45f * sr) / sr); }
    float lp(float x) { y += a * (x - y); y = flushDenormal(y); return y; }
    float hp(float x) { return x - lp(x); }
    void reset() { y = 0.0f; }
};

// DAMP: -1..0 low-pass from 20 kHz down to 400 Hz, 0..1 high-pass from 20 Hz up to 3 kHz.
struct Damp
{
    OnePole f; int mode = 0;
    void set(float bip, float sr)
    {
        if (bip < -0.02f) { mode = -1; f.setHz(logMap(1.0f + bip, 400.0f, 20000.0f), sr); }
        else if (bip > 0.02f) { mode = 1; f.setHz(logMap(bip, 20.0f, 3000.0f), sr); }
        else mode = 0;
    }
    float process(float x) { return mode < 0 ? f.lp(x) : mode > 0 ? f.hp(x) : x; }
    void reset() { f.reset(); }
};

// ----- FX1: high-pass + distortion -------------------------------------------------------------------------------
class Fx1
{
public:
    enum Type { HardClip, Foldback, SCurve, TriClip, Shred, Bitcrush, kNumTypes };

    void prepare(float sr)
    {
        sr_ = sr; for (auto& h : hpf_) h.setSampleRate(sr);
        hpfFadeK_ = 1.0f - std::exp(-1.0f / (0.01f * sr));       // the HPF fades in / out over ~10 ms
        reset();
    }
    void reset() { for (auto& h : hpf_) h.reset(); hpfFade_ = 0.0f; held_[0] = held_[1] = 0.0f; count_ = 0; dc_[0].reset(); dc_[1].reset(); }

    // cut, res, gain, lvl, mix: 0..1
    void set(int type, float cut, float res, float gain, float lvl, float mix)
    {
        type_ = type;
        // HPF CUT at 0 is off. A modulator can move it across 0 (Gaia Rumble's RANDOM): switching it in or out at once
        // steps the signal (a click), so the filter fades in and out and keeps running while it fades.
        hpfOn_ = cut > 0.005f;
        for (auto& h : hpf_) h.set(logMap(std::fmax(cut, 0.005f), 20.0f, 20000.0f), 0.8f * res);   // resonant, no self-osc
        mix_ = mpc::clamp(mix, 0.0f, 1.0f);
        if (type_ == Bitcrush)
        {
            hold_ = (int)logMap(gain, 1.0f, 64.0f);                // GAIN = sample rate (hold length)
            const float bits = 1.0f + 15.0f * lvl;                 // LVL = bit depth
            steps_ = std::pow(2.0f, bits - 1.0f);
            wetGain_ = 1.0f;
        }
        else
        {
            drive_ = logMap(gain, 1.0f, 60.0f);
            wetGain_ = 1.2f * lvl;                                  // LVL 0 = no sound (wet)
        }
        for (auto& d : dc_) d.setHz(10.0f, sr_);
    }

    void process(float& l, float& r)
    {
        if (hpfOn_ || hpfFade_ > 0.0f)
        {
            hpfFade_ += hpfFadeK_ * ((hpfOn_ ? 1.0f : 0.0f) - hpfFade_);
            if (hpfFade_ > 0.9999f) hpfFade_ = 1.0f;
            const float hl = hpf_[0].process(l, SVF::Mode::Highpass), hr = hpf_[1].process(r, SVF::Mode::Highpass);
            l += (hl - l) * hpfFade_; r += (hr - r) * hpfFade_;
            if (!hpfOn_ && hpfFade_ < 1.0e-4f) { hpfFade_ = 0.0f; for (auto& h : hpf_) h.reset(); }   // faded out: start clean next time
        }
        if (mix_ <= 0.0f) return;
        float wl, wr;
        if (type_ == Bitcrush)
        {
            if (count_ <= 0) { held_[0] = l; held_[1] = r; count_ = hold_; }
            --count_;
            wl = std::floor(held_[0] * steps_ + 0.5f) / steps_;
            wr = std::floor(held_[1] * steps_ + 0.5f) / steps_;
        }
        else { wl = shape(l * drive_); wr = shape(r * drive_); }
        if (type_ == Shred) { wl = dc_[0].hp(wl); wr = dc_[1].hp(wr); }
        l = lerpf(l, wl * wetGain_, mix_);
        r = lerpf(r, wr * wetGain_, mix_);
    }

private:
    float shape(float x) const
    {
        switch (type_)
        {
            case HardClip: return mpc::clamp(x, -1.0f, 1.0f);
            case Foldback:                                          // smooth sine folder
                return fastSin01(wrapPhase(x * 0.25f));
            case SCurve:   return fastTanh(x);
            case TriClip:                                           // linear triangle folder
            {
                const float t = x * 0.25f + 0.25f;
                return 4.0f * std::fabs(t - std::floor(t + 0.5f)) - 1.0f;
            }
            case Shred:                                             // rectify, fold the edge, hard clip [ours]
            {
                const float a = std::fabs(x);
                const float y = a > 1.0f ? 2.0f - a : a;
                return mpc::clamp(2.0f * y - 1.0f, -1.0f, 1.0f);
            }
            default: return x;
        }
    }

    float sr_ = 44100.0f;
    int type_ = SCurve;
    SVF hpf_[2];
    bool hpfOn_ = false;
    float hpfFade_ = 0.0f, hpfFadeK_ = 0.002f;
    float drive_ = 1.0f, wetGain_ = 1.0f, mix_ = 0.0f, steps_ = 128.0f;
    int hold_ = 1, count_ = 0;
    float held_[2] = {0, 0};
    OnePole dc_[2];
};

// ----- FX2: enhancers --------------------------------------------------------------------------------------------
// Hilbert transformer: two all-pass chains whose outputs are 90 degrees apart over most of the audio band.
class Hilbert
{
public:
    void reset() { std::memset(this, 0, sizeof(*this)); }
    void process(float x, float& re, float& im)
    {
        static const float a[4] = {0.6923878f, 0.9360654322959f, 0.9882295226860f, 0.9987488452737f};
        static const float b[4] = {0.4021921162426f, 0.8561710882420f, 0.9722909545651f, 0.9952884791278f};
        float u = x, v = x;
        for (int i = 0; i < 4; ++i)
        {
            const float aa = a[i] * a[i], bb = b[i] * b[i];
            const float yu = aa * (u + ua2_[i]) - ux2_[i];
            ux2_[i] = ux1_[i]; ux1_[i] = u; ua2_[i] = ua1_[i]; ua1_[i] = yu; u = yu;
            const float yv = bb * (v + va2_[i]) - vx2_[i];
            vx2_[i] = vx1_[i]; vx1_[i] = v; va2_[i] = va1_[i]; va1_[i] = yv; v = yv;
        }
        re = uDelay_; uDelay_ = u;     // one sample delay on the first chain
        im = v;
    }
private:
    float ux1_[4], ux2_[4], ua1_[4], ua2_[4];
    float vx1_[4], vx2_[4], va1_[4], va2_[4];
    float uDelay_;
};

class Fx2
{
public:
    enum Type { Chorus, Ensemble, Flanger, Phaser, Pitch, kNumTypes };

    void prepare(float sr)
    {
        sr_ = sr;
        for (auto& d : line_) d.prepare((int)(0.06f * sr));         // 60 ms
        for (auto& d : pitchBuf_) d.prepare((int)(0.12f * sr));     // 120 ms
        reset();
    }
    void reset()
    {
        for (auto& d : line_) d.reset();
        for (auto& d : pitchBuf_) d.reset();
        for (auto& h : hil_) h.reset();
        fb_[0] = fb_[1] = 0.0f; lfo_ = 0.0f; vib_ = 0.0f; pp_[0] = pp_[1] = 0.0f;
        rotC_[0] = rotC_[1] = 1.0f; rotS_[0] = rotS_[1] = 0.0f;
        for (auto& d : damp_) d.reset();
    }

    // p1..p4, mix: 0..1 (bipolar controls arrive as 0..1 and are centred here)
    void set(int type, float p1, float p2, float p3, float p4, float mix)
    {
        type_ = type; mix_ = mpc::clamp(mix, 0.0f, 1.0f);
        switch (type_)
        {
            case Chorus: case Ensemble: case Flanger:
                depth_ = p1;
                rate_ = logMap(p2, 0.03f, 10.0f);
                width_ = p3 * 0.5f;                                 // right LFO offset, 0..180 degrees
                feed_ = 0.95f * p4;
                break;
            case Phaser:
            {
                const float s = p2 * 2.0f - 1.0f;                  // SPD: -1..1, sign = direction
                const float hz = (s < 0 ? -1.0f : 1.0f) * logMap(std::fabs(s), 0.02f, 4.0f) * (std::fabs(s) > 0.01f ? 1.0f : 0.0f);
                for (int c = 0; c < 2; ++c)
                {
                    const float w = kTwoPi * hz * (c == 0 ? 1.0f : (1.0f - 2.0f * p3)) / sr_;   // WIDTH: right turns the other way
                    stepC_[c] = std::cos(w); stepS_[c] = std::sin(w);
                }
                feed_ = 0.9f * p4;
                break;
            }
            case Pitch:
            {
                semis_[0] = std::floor(p1 * 24.0f - 12.0f + 0.5f);
                semis_[1] = std::floor(p2 * 24.0f - 12.0f + 0.5f);
                for (int c = 0; c < 2; ++c) ratio_[c] = std::pow(2.0f, semis_[c] / 12.0f);
                for (auto& d : damp_) d.set(p3 * 2.0f - 1.0f, sr_);
                feed_ = 0.9f * p4;
                break;
            }
            default: break;
        }
    }

    void process(float& l, float& r)
    {
        if (mix_ <= 0.0f && type_ != Pitch) { line_[0].write(l); line_[1].write(r); return; }
        float wl = l, wr = r;
        switch (type_)
        {
            case Chorus: case Ensemble: case Flanger: modDelay(l, r, wl, wr); break;
            case Phaser: phaser(l, r, wl, wr); break;
            case Pitch:  pitch(l, r, wl, wr); break;
            default: break;
        }
        l = lerpf(l, wl, mix_);
        r = lerpf(r, wr, mix_);
    }

private:
    static float tri(float ph) { ph = wrapPhase(ph); return ph < 0.5f ? 4.0f * ph - 1.0f : 3.0f - 4.0f * ph; }

    void modDelay(float l, float r, float& wl, float& wr)
    {
        lfo_ = wrapPhase(lfo_ + rate_ / sr_);
        float base, swing;
        if (type_ == Flanger) { base = 0.0012f; swing = 0.0045f * depth_; }
        else if (type_ == Ensemble) { base = 0.0075f; swing = 0.0035f * depth_; }
        else { base = 0.009f; swing = 0.008f * depth_; }
        const float in[2] = {l, r};
        float out[2];
        for (int c = 0; c < 2; ++c)
        {
            const float off = c == 0 ? 0.0f : width_;
            line_[c].write(in[c] + fb_[c]);
            const float norm = 1.0f / (1.0f + feed_);
            if (type_ == Ensemble)
            {
                // three taps 120 degrees apart plus a fast shallow vibrato (string-ensemble style)
                vib_ = wrapPhase(vib_ + (c == 0 ? 6.3f / sr_ : 0.0f));
                float s = 0.0f;
                for (int k = 0; k < 3; ++k)
                {
                    const float ph = lfo_ + off + (float)k / 3.0f;
                    const float d = base + swing * 0.5f * (1.0f + tri(ph)) + 0.0004f * depth_ * tri(vib_ + (float)k / 3.0f);
                    s += line_[c].linear(d * sr_);
                }
                out[c] = s * 0.45f;
            }
            else
            {
                const float d = base + swing * 0.5f * (1.0f + tri(lfo_ + off));
                out[c] = line_[c].linear(d * sr_) * norm;
            }
            fb_[c] = flushDenormal(fastTanh(out[c] * feed_ * (type_ == Flanger ? 1.0f : 0.6f)));
        }
        wl = out[0]; wr = out[1];
    }

    void phaser(float l, float r, float& wl, float& wr)
    {
        const float in[2] = {l, r};
        float out[2];
        for (int c = 0; c < 2; ++c)
        {
            float re, im;
            hil_[c].process(in[c] + fb_[c], re, im);
            // rotate the phasor (frequency shift)
            const float nc = rotC_[c] * stepC_[c] - rotS_[c] * stepS_[c];
            const float ns = rotS_[c] * stepC_[c] + rotC_[c] * stepS_[c];
            rotC_[c] = nc; rotS_[c] = ns;
            const float shifted = re * rotC_[c] - im * rotS_[c];
            fb_[c] = flushDenormal(fastTanh(shifted * feed_));
            out[c] = 0.5f * (in[c] + shifted);
        }
        // keep the phasor on the unit circle
        for (int c = 0; c < 2; ++c)
        {
            const float g = 1.5f - 0.5f * (rotC_[c] * rotC_[c] + rotS_[c] * rotS_[c]);
            rotC_[c] *= g; rotS_[c] *= g;
        }
        wl = out[0]; wr = out[1];
    }

    void pitch(float l, float r, float& wl, float& wr)
    {
        const float win = 0.07f * sr_;                              // 70 ms grains
        const float in[2] = {l, r};
        float out[2];
        for (int c = 0; c < 2; ++c)
        {
            pitchBuf_[c].write(in[c] + fb_[c]);
            pp_[c] = wrapPhase(pp_[c] + (1.0f - ratio_[c]) / win);
            const float p2 = wrapPhase(pp_[c] + 0.5f);
            const float g1 = 1.0f - std::fabs(2.0f * pp_[c] - 1.0f), g2 = 1.0f - std::fabs(2.0f * p2 - 1.0f);
            const float y = pitchBuf_[c].hermite(3.0f + pp_[c] * win) * g1 + pitchBuf_[c].hermite(3.0f + p2 * win) * g2;
            out[c] = damp_[c].process(y);
            fb_[c] = flushDenormal(out[c] * feed_);
        }
        wl = out[0]; wr = out[1];
    }

    float sr_ = 44100.0f;
    int type_ = Chorus;
    float mix_ = 0.0f, depth_ = 0.5f, rate_ = 0.5f, width_ = 0.25f, feed_ = 0.0f;
    float lfo_ = 0.0f, vib_ = 0.0f, fb_[2] = {0, 0};
    Ring line_[2], pitchBuf_[2];
    Hilbert hil_[2];
    float rotC_[2] = {1, 1}, rotS_[2] = {0, 0}, stepC_[2] = {1, 1}, stepS_[2] = {0, 0};
    float semis_[2] = {0, 0}, ratio_[2] = {1, 1}, pp_[2] = {0, 0};
    Damp damp_[2];
};

// ----- SPACE: reflections ------------------------------------------------------------------------------------------
class Fx3
{
public:
    enum Type { Delay, PingPong, LargeRev, SoftRev, Cloud, kNumTypes };
    static constexpr int kLines = 8;
    static constexpr int kGrains = 12;

    void prepare(float sr)
    {
        sr_ = sr;
        for (auto& d : dly_) d.prepare((int)(1.01f * sr));          // 1 s max [doc]
        for (int i = 0; i < kLines; ++i) fdn_[i].prepare((int)(kBase[i] * 2.0f * sr / 44100.0f) + 64);
        for (auto& d : pre_) d.prepare((int)(0.26f * sr));
        for (int i = 0; i < 4; ++i) diff_[i].prepare(kDiff[i] + 8);
        for (auto& d : cloud_) d.prepare((int)(2.0f * sr));
        reset();
    }
    void reset()
    {
        for (auto& d : dly_) d.reset();
        for (auto& d : fdn_) d.reset();
        for (auto& d : pre_) d.reset();
        for (auto& d : diff_) d.reset();
        for (auto& d : cloud_) d.reset();
        for (auto& d : damp_) d.reset();
        for (auto& d : lineDamp_) d.reset();
        for (auto& g : grain_) g = Grain();
        modPh_ = 0.0f; tl_ = tr_ = 0.0f; tlTarget_ = trTarget_ = 0.0f; cloudFb_[0] = cloudFb_[1] = 0.0f;
        fdnOut_[0] = fdnOut_[1] = 0.0f;
    }

    // p1..p4, mix: 0..1. bpm > 0 with sync: delay times are note divisions.
    void set(int type, float p1, float p2, float p3, float p4, float mix, bool sync, double bpm)
    {
        if (type != type_) reset();
        type_ = type; mix_ = mpc::clamp(mix, 0.0f, 1.0f);
        switch (type_)
        {
            case Delay: case PingPong:
            {
                tlTarget_ = delayTime(p1, sync, bpm);
                trTarget_ = type_ == Delay ? delayTime(p2, sync, bpm) : tlTarget_;
                feed_ = 0.98f * p3;
                for (auto& d : damp_) d.set(p4 * 2.0f - 1.0f, sr_);
                break;
            }
            case LargeRev: case SoftRev:
            {
                preSamples_ = 1.0f + p1 * 0.25f * sr_;
                size_ = 0.35f + 1.6f * p2;
                const float t60 = logMap(p3, 0.3f, type_ == LargeRev ? 25.0f : 8.0f);
                const int n = type_ == LargeRev ? kLines : 4;
                for (int i = 0; i < n; ++i)
                {
                    const float len = kBase[i] * size_ * sr_ / 44100.0f;
                    lineGain_[i] = std::pow(10.0f, -3.0f * len / (t60 * sr_));
                }
                for (auto& d : lineDamp_) d.set(p4 * 2.0f - 1.0f, sr_);
                break;
            }
            case Cloud:
                tune_ = p1;                                          // detune spread, up to +-1 semitone
                grainLen_ = logMap(p2, 0.02f, 0.5f) * sr_;
                feed_ = 0.7f * p3;
                grains_ = (int)std::floor(p4 * 24.0f - 12.0f + 0.5f); // -12..12, negative = reversed
                break;
            default: break;
        }
    }

    void process(float& l, float& r)
    {
        float wl = 0.0f, wr = 0.0f;
        switch (type_)
        {
            case Delay: case PingPong: delay(l, r, wl, wr); break;
            case LargeRev: case SoftRev: reverb(l, r, wl, wr); break;
            case Cloud: cloud(l, r, wl, wr); break;
            default: break;
        }
        l = lerpf(l, wl, mix_);
        r = lerpf(r, wr, mix_);
    }

private:
    static constexpr float kBase[kLines] = {1031.0f, 1327.0f, 1523.0f, 1753.0f, 1949.0f, 2161.0f, 2371.0f, 2593.0f};
    static constexpr int kDiff[4] = {142, 107, 379, 277};

    float delayTime(float p, bool sync, double bpm) const
    {
        if (sync && bpm > 0.0)
        {
            // 1/32 .. 1/1 with dotted and triplet values, capped at 1 s [doc]
            static const float beats[] = {0.125f, 0.1667f, 0.1875f, 0.25f, 0.3333f, 0.375f, 0.5f, 0.6667f, 0.75f,
                                          1.0f, 1.3333f, 1.5f, 2.0f, 3.0f, 4.0f};
            const int i = mpc::clamp((int)(p * 14.999f), 0, 14);
            return std::fmin((float)(beats[i] * 60.0 / bpm), 1.0f) * sr_;
        }
        return logMap(p, 0.001f, 1.0f) * sr_;
    }

    void delay(float l, float r, float& wl, float& wr)
    {
        tl_ += 0.0005f * (tlTarget_ - tl_); tr_ += 0.0005f * (trTarget_ - tr_);   // glide on time changes
        const float yl = dly_[0].linear(tl_), yr = dly_[1].linear(tr_);
        if (type_ == PingPong)
        {
            dly_[0].write(fastTanh(0.5f * (l + r) + damp_[0].process(yr) * feed_));
            dly_[1].write(fastTanh(damp_[1].process(yl) * feed_));
        }
        else
        {
            dly_[0].write(fastTanh(l + damp_[0].process(yl) * feed_));
            dly_[1].write(fastTanh(r + damp_[1].process(yr) * feed_));
        }
        wl = yl; wr = yr;
    }

    void reverb(float l, float r, float& wl, float& wr)
    {
        const bool large = type_ == LargeRev;
        const int n = large ? kLines : 4;
        pre_[0].write(l); pre_[1].write(r);
        float x = 0.5f * (pre_[0].linear(preSamples_) + pre_[1].linear(preSamples_));
        if (large)   // input diffusion: 4 Schroeder all-passes
            for (int i = 0; i < 4; ++i)
            {
                const float d = diff_[i].at(kDiff[i]);
                const float v = x + 0.6f * d;
                diff_[i].write(v);
                x = d - 0.6f * v;
            }
        modPh_ = wrapPhase(modPh_ + 0.7f / sr_);
        const float mod = 6.0f * fastSin01(modPh_);
        float y[kLines];
        for (int i = 0; i < n; ++i)
        {
            float len = kBase[i] * size_ * sr_ / 44100.0f;
            if (i == 1) len += mod; else if (i == 4) len -= mod;
            y[i] = lineDamp_[i].process(fdn_[i].linear(len)) * lineGain_[i];
        }
        // Householder mixing: y_i - (2/n) sum(y)
        float sum = 0.0f;
        for (int i = 0; i < n; ++i) sum += y[i];
        const float k = 2.0f / (float)n * sum;
        for (int i = 0; i < n; ++i)
        {
            const float in = (i & 1) ? (x + 0.15f * r) : (x + 0.15f * l);
            fdn_[i].write(flushDenormal(y[i] - k + in * 0.35f));
        }
        float a = 0.0f, b = 0.0f;
        for (int i = 0; i < n; ++i) { if (i & 1) b += y[i]; else a += y[i]; }
        const float g = large ? 0.55f : 0.75f;
        wl = a * g; wr = b * g;
    }

    struct Grain { float pos = 0.0f, len = 1.0f, age = 0.0f, rate = 1.0f, panL = 1.0f, panR = 1.0f; bool on = false; };

    void spawn(Grain& g)
    {
        const bool rev = grains_ < 0;
        g.len = grainLen_ * (0.6f + 0.8f * rng_.nextFloat());
        const float back = g.len + 64.0f + rng_.nextFloat() * (1.5f * sr_ - g.len - 64.0f);
        g.pos = back;                                                // distance behind the write head
        const float det = tune_ * rng_.nextBipolar();                 // up to +-1 semitone
        g.rate = std::pow(2.0f, det / 12.0f) * (rev ? -1.0f : 1.0f);
        const float pan = rng_.nextFloat();
        g.panL = std::sqrt(1.0f - pan); g.panR = std::sqrt(pan);
        g.age = 0.0f; g.on = true;
    }

    void cloud(float l, float r, float& wl, float& wr)
    {
        cloud_[0].write(fastTanh(l + cloudFb_[0]));
        cloud_[1].write(fastTanh(r + cloudFb_[1]));
        const int active = grains_ < 0 ? -grains_ : grains_;
        float sl = 0.0f, sr = 0.0f;
        for (int i = 0; i < kGrains; ++i)
        {
            Grain& g = grain_[i];
            if (i >= active) { g.on = false; continue; }
            if (!g.on) { spawn(g); g.age = rng_.nextFloat() * g.len; }   // first start: staggered
            else if (g.age >= g.len) spawn(g);
            const float t = g.age / g.len;
            const float w = 4.0f * t * (1.0f - t);
            // the grain's read point moves with the write head (distance stays, plus the playback offset)
            const float d = g.pos - g.age * (g.rate - 1.0f);
            const float vl = cloud_[0].linear(d), vr = cloud_[1].linear(d);
            sl += w * (vl * g.panL + vr * (1.0f - g.panL) * 0.5f);
            sr += w * (vr * g.panR + vl * (1.0f - g.panR) * 0.5f);
            g.age += 1.0f;
        }
        const float norm = active > 0 ? 0.6f / std::sqrt((float)active) : 0.0f;
        wl = sl * norm; wr = sr * norm;
        cloudFb_[0] = flushDenormal(fastTanh(wl * feed_));
        cloudFb_[1] = flushDenormal(fastTanh(wr * feed_));
    }

    float sr_ = 44100.0f;
    int type_ = LargeRev;
    float mix_ = 0.0f, feed_ = 0.0f;
    Ring dly_[2];
    float tl_ = 0.0f, tr_ = 0.0f, tlTarget_ = 0.0f, trTarget_ = 0.0f;
    Damp damp_[2];
    Ring fdn_[kLines], pre_[2], diff_[4];
    float lineGain_[kLines] = {}, size_ = 1.0f, preSamples_ = 1.0f, modPh_ = 0.0f, fdnOut_[2] = {0, 0};
    Damp lineDamp_[kLines];
    Ring cloud_[2];
    Grain grain_[kGrains];
    float tune_ = 0.0f, grainLen_ = 4410.0f, cloudFb_[2] = {0, 0};
    int grains_ = 6;
    Xorshift32 rng_;
};

} // namespace moophon

#endif // MOOPHON_FX_H
