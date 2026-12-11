// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/stock_air.h"
#include "melodee/engine/stock_flavour.h"
#include "melodee/engine/stock_granulator.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

// Pad FX's effects as the stock MPC Sample 1.4.0.8 app plays them (its "Trigger FX", the first insert on the Outputs
// 1/2 track), for sample-purist's Purist (its docs/PLAN.md, phase 7c; reference/session-1/FINDINGS.md "Pad FX"). Read
// from the stock app's machine code (classes PadControlledLoFi, ...LfoFilter, ...RingModulator, ...CombFilter,
// ...Delay, ...RevStepper, ...BeatRepeat, ...Phaser, and the AIR parts PadControlledH3Wrapper runs: Air::H3M::VintageFlanger,
// ...VintageChorus, ...DattorroReverbSimplified, ...HalfSpeed; PadControlledGranulator's grain engine)
// and null-tested against its takes. Melodee does not use it:
// EngineHost::use_stock_pad_fx() switches it on.
//
// The sixteen in the stock app's order (Half Speed, Chorus, Flanger, Phaser, Comb Filter, LP, HP and BP Filter, Ring
// Mod, LoFi, Color, Granulator, Beat Repeat, Rev Stepper, Delay, Reverb; PunchKind's MPC kinds in the same order).
// One of each, as the stock app keeps them: an effect's amount is the pad's pressure 0..1 (velocity / 127 at a press);
// 0 lets it go. The stock app runs its effects in blocks of 64 frames (the LFOs step once a block), so this does too,
// whatever the caller's block. Effects not made here (decoded() false) pass the sound through; their caller plays
// Melodee's stand-in.
namespace melodee::stock {

class PadFxBank {
public:
    static constexpr unsigned count = 16, block = 64;
    // `buffers` false: none made (a print host's): process() then passes everything through.
    explicit PadFxBank(bool buffers = true);
    static bool decoded(unsigned fx);
    // The rate: lengths and coefficients from it, every state cleared.
    void prepare(float rate);
    void set_tempo(float bpm);
    // Trigger FX's "<name> 1..3", 0..1 as the project file keeps them.
    void set_value(unsigned fx, unsigned n, float value);
    void set_values(const std::array<std::array<float, 3>, 16>& values);
    static std::array<std::array<float, 3>, 16> defaults(); // every stock project's (the blank's Trigger FX)
    // The pad's pressure 0..1; 0 lets the effect go.
    void set_amount(unsigned fx, float amount);
    bool active(unsigned fx) const { return fx < count && fxs[fx].on; }
    // For tests: an LFO's phase (-1..1; Flanger's 0..1, Chorus's 0..2) or LoFi's hold count (frames, 0 or below) now.
    void set_phase(unsigned fx, float phase) {
        if (fx < count) fxs[fx].lfo.phase = fxs[fx].phase = phase;
        if (fx == 1) chorus.phase = phase;
        if (fx == 2) flanger.phase = phase;
    }
    void process(float* left, float* right, unsigned frames);

private:
    struct Ramp { float cur = 0, target = 0, step = 0; };
    // An LFO as the stock app's (its shape 3, a sine from two parabolas, 0..1): a phase -1..1 moved by `inc` a step.
    struct Lfo {
        float phase = 0, inc = 0;
        float next() {
            float p = phase;
            if (p >= 1.0f) p -= 2.0f;
            phase = inc + p;
            float q = p > 0 ? (1.0f - p) * p : (p + 1.0f) * p;
            return q * 2.0f + 0.5f;
        }
    };
    struct Fx {
        bool on = false;
        bool live = false; // an AIR part: runs in this 64-frame block (set at its start)
        Ramp amount, mix;
        std::array<float, 3> value {};
        Lfo lfo;
        // the filters' 2x state-variable filter: coefficient and damping now, their states a side
        float g = 0, damp = 0, res = 0;
        bool jump = true;
        float lp[2] {}, bp[2] {};
        // LoFi
        float phase = 0, held[2] {}, last[2] {};
        // Comb Filter, Delay, Rev Stepper and Beat Repeat
        std::vector<float> line[2];
        unsigned at = 0, mask = 0;
        float out[2] {};
        int state = 0, left = 0, pos = 0, turns = 0, length = 0;
        unsigned start = 0, end = 0, read = 0;
        bool filled = false;
    };
    void run(unsigned fx, float* l, float* r, unsigned n);
    void idle(unsigned fx, float* l, float* r, unsigned n);
    void run_air(unsigned fx, float* l, float* r, unsigned n, bool start);
    void lfo_filter(Fx& f, unsigned type, float* l, float* r, unsigned n);
    void lofi(Fx& f, float* l, float* r, unsigned n);
    void ring(Fx& f, float* l, float* r, unsigned n);
    void comb(Fx& f, float* l, float* r, unsigned n);
    void delay(Fx& f, float* l, float* r, unsigned n);
    void rev_stepper(Fx& f, float* l, float* r, unsigned n);
    void beat_repeat(Fx& f, float* l, float* r, unsigned n);
    void tempo_lengths();
    // Chorus: the stock app's Air::H3M::VintageChorus. Its parameters 0..1: Rate, Depth, Mix, Feedback.
    struct VintageChorus {
        float rate = 44100, inv = 0, k = 0, coef = 0, coef_lfo = 0, base = 0;
        float value[4] {0.5f, 0.5f, 0.5f, 0.0f};
        float inc = 0, phase = 0, lfo = 0;
        // gliding values and their targets: the delay's depth, the feedback, each side's dry and wet gain
        float depth = 0, depth_to = 0, feedback = 0, feedback_to = 0, dry[2] {1, 1}, dry_to[2] {1, 1}, wet[2] {}, wet_to[2] {};
        float depth_step = 0, feedback_step = 0, dry_step[2] {}, wet_step[2] {};
        float s[4] {}; // the feedback path's four one-pole stages
        bool changed = false, glide = false;
        int length = 0, at = 0;
        std::vector<float> line; // mono, written downwards
        void prepare(float rate);
        void set(unsigned n, float v);
        void process(float* l, float* r, unsigned n, bool start);
    };
    // Reverb: the stock app's Air::H3M::DattorroReverbSimplified as Pad FX runs it (its Mix 1, Modulation Amount 0, the
    // filters and Stereo Width at their defaults). Its parameters 0..1: 0 Pre-Delay, 3 Diffusion, 4 Decay.
    struct DattorroReverb {
        struct Line {
            std::vector<float> d;
            int at = 0;
            int size() const { return int(d.size()); }
            void step() { at = at + 1 < size() ? at + 1 : 0; }
            float back(int n) const { int r = at - n; return d[std::size_t(r < 0 ? r + size() : r)]; }
            void put(float v) { d[std::size_t(at)] = v; step(); }
        };
        float inv = 0, value[11] {0.25f, 0.5f, 0.5f, 0.5f, 0.75f, 0.5f, 0.5f, 0.0f, 0.0f, 0.5f, 1.0f};
        float g[4] {}, pre_lo = 0, pre_hi = 0, damp_lo = 0, damp_hi = 0, decay = 0;
        float pre_s[2] {}, left_s[2] {}, right_s[2] {};
        int predelay = 1, tap[14] {};
        Line pre, in[4], ap1l, ap2l, dl1, dl2, ap1r, ap2r, dr1, dr2;
        void prepare(float rate, bool buffers);
        void set(unsigned n, float v);
        // `out` the part's own output (the wet sound at its Mix 1).
        void process(const float* l, const float* r, float* out_l, float* out_r, unsigned n, bool start);
    };
    // Half Speed: the stock app's Air::H3M::HalfSpeed as Pad FX sets it (its wrapper's On 1, Loop Length 4 beats, Fade
    // In and Out 0, Smooth 0.3, HPF 0, LPF 1, Band 0). It records into a 14.9 s line and reads it back at Mode's speed
    // (0.25, 0.5, 0.75 a frame); when the read reaches the line's end it starts again from the newest frame, the old
    // read fading out. The reads pass a 20 Hz high pass and a 20 kHz low pass. Parameters: 2 Mode, 9 Mix (0..1).
    struct HalfSpeedPart {
        // The part's second-order filter (float coefficients, double states).
        struct Biquad {
            float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; // y = b0 x + s0; s0 = b1 x + a1 y + s1; s1 = b2 x + a2 y
            double s[2][2] {};
            void set(bool high, float w);
            void run(float* x, unsigned n, unsigned c);
            void flush();
        };
        float rate = 44100, inv = 0, glide = 0, spb = 22050, beats = 4, bpf = 0, tempo_scale = 0, speed = 0.5f;
        float restart_step = 0, smooth_step = 0;
        float wet_to = 0.5f, dry_to = 0, wet = 0.5f, dry = 0, wet_step = 0, dry_step = 0;
        float pos_a = 0, pos_b = 0, fade = 1, fade_step = 0;
        bool loop_late = false, started = false;
        int length = 0, at = 0, count = 0;
        unsigned frame = 0; // the frame in the stock app's 64-frame call
        std::vector<float> line[2]; // length + 3 a side, written downwards; its first two frames copied past its end
        Biquad high, low;
        void prepare(float rate, float bpm, bool buffers);
        void set_tempo(float bpm);
        void set(unsigned n, float v);
        // `start`, `end`: the first and the last frames of one of the stock app's 64-frame calls.
        void process(const float* l, const float* r, float* out_l, float* out_r, unsigned n, bool start, bool end);
    };
    // Phaser (PadControlledPhaser): six first-order all-passes a side whose coefficient an LFO moves once a call.
    struct PhaserState {
        float feedback = 0.49f, range = 0.25f, speed = 1, g = 0, dc = 1e-24f;
        Ramp gain;
        float x[2][6] {}, y[2][6] {};
        bool ramp = false;
        void clear() { for (auto* a : {x, y}) for (unsigned c = 0; c < 2; ++c) for (float& v : a[c]) v = 0; }
    };
    void phaser(Fx& f, float* l, float* r, unsigned n, bool start);
    std::array<Fx, count> fxs {};
    PhaserState ph;
    VintageFlanger flanger; // Flanger: the stock app's Air::H3M::VintageFlanger (stock_air.h)
    VintageChorus chorus;
    DattorroReverb reverb;
    HalfSpeedPart half;
    // Color: the stock app's AIR FlavourMKII (stock_flavour.h) with K1 Mode's preset (PadControlledFlavor).
    FlavourMKII color;
    int color_mode = -1;
    // Granulator: the stock app's PadControlledGranulator (stock_granulator.h), its values as the JUCE ranges give them.
    PadGranulator gran;
    void granulator(Fx& f, float* l, float* r, unsigned n);
    std::vector<float> wet[2]; // the reverb's or Half Speed's output, a 64-frame call at most
    bool buffers = true;
    float rate = 44100, bpm = 120, smooth = 0;
    unsigned frames25 = 1102, frames10 = 441, phase64 = 0;
};

} // namespace melodee::stock
