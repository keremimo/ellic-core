// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
// Pad FX as the stock MPC Sample 1.4.0.8 app plays them (stock_pad_fx.h). Every step is the stock app's own, in single
// precision with its fused multiply-adds, so a take nulls against the stock app's: the constants and tables here are
// read from its machine code (sample-purist reference/session-1/FINDINGS.md "Pad FX: the effects").
#include "melodee/engine/stock_pad_fx.h"
#include <algorithm>
#include <cmath>

namespace melodee::stock {
namespace {
enum : unsigned { HalfSpeed, Chorus, Flanger, Phaser, Comb, LpFilter, HpFilter, BpFilter, RingMod, LoFi, Color, Granulator,
                  BeatRepeat, RevStepper, Delay, Reverb };
// Speed's eleven choices in cycles a beat (LP / HP / BP Filter, Comb Filter): 2 bars .. 1/64.
constexpr float speeds[] {0.125f, 0.25f, 0.5f, 1.0f, 1.3333334f, 2.0f, 2.6666667f, 4.0f, 5.3333335f, 8.0f, 16.0f};
// Beat Repeat's Division and Rev Stepper's Delay Time in beats (the second, shown "1/4t", plays a dotted eighth).
constexpr float divisions[] {1.0f, 0.75f, 0.5f, 0.375f, 0.25f, 0.1875f, 0.125f, 0.0625f};
// Delay's Time in beats: 1/1 .. 1/64t.
constexpr float times[] {4.0f, 2.0f, 1.5f, 1.0f, 0.6666667f, 0.75f, 0.5f, 0.33333334f, 0.375f, 0.25f, 0.16666667f,
                         0.1875f, 0.125f, 0.083333336f, 0.09375f, 0.0625f, 0.041666668f};
int choice(float v, int choices) { return std::clamp(int(std::lround(v * float(choices - 1))), 0, choices - 1); }
float fma(float a, float b, float c) { return std::fma(a, b, c); }
// A per-frame ramp step toward its target, stopping there.
void glide(float& cur, float target, float step) {
    if (cur == target) return;
    cur += step;
    if (step >= 0 ? cur > target : cur < target) cur = target;
}
// The filters' damping from Resonance (0..1): (1 - 0.75 r^2) / sqrt 2.
float damping(float v) {
    float r = (v * 100.0f) * 0.01f;
    return fma(-(r * r), 0.75f, 1.0f) * 0.70710677f;
}
// The stock app's two-step state-variable filter a frame: returns the two half-steps' low, band and high passes.
struct Svf { float lp1, lp2, bp1, bp2, hp1, hp2; };
Svf svf2(float x, float g, float r, float& lp, float& bp) {
    Svf s;
    s.lp1 = fma(g, bp, lp);
    s.hp1 = fma(-r, bp, x - s.lp1);
    s.bp1 = fma(g, s.hp1, bp);
    s.lp2 = fma(g, s.bp1, s.lp1);
    s.hp2 = fma(-r, s.bp1, x - s.lp2);
    s.bp2 = fma(g, s.hp2, s.bp1);
    lp = s.lp2; bp = s.bp2;
    return s;
}
float denormal(float g) { return (g + 1e-18f) - 1e-18f; }
unsigned pow2_at_least(double n) { unsigned p = 1; while (p < n) p <<= 1; return p; }
} // namespace

// Sized for 96 kHz first, so a later prepare() at a lower rate does not allocate.
PadFxBank::PadFxBank(bool buffers) : buffers(buffers) { set_values(defaults()); prepare(96000); prepare(44100); }

bool PadFxBank::decoded(unsigned fx) {
    switch (fx) {
    case HalfSpeed: case Phaser: case Reverb: case Chorus: case Flanger: case Comb: case LpFilter: case HpFilter: case BpFilter: case RingMod: case LoFi: case BeatRepeat:
    case RevStepper: case Delay: case Color: case Granulator:
        return true;
    default: return false;
    }
}

std::array<std::array<float, 3>, 16> PadFxBank::defaults() {
    return {{{0.5f, 1.0f, 0.5f}, {0.5f, 0.5f, 0.0f}, {0.5f, 0.5f, 0.5f}, {0.5f, 0.4f, 0.5f}, {0.4f, 0.5f, 0.5f},
             {0.5f, 0.4f, 0.5f}, {0.5f, 0.4f, 0.5f}, {0.5f, 0.4f, 0.5f}, {0.0f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f},
             {0.0f, 0.5f, 0.5f}, {0.498327762f, 0.5f, 0.5f}, {0.571428597f, 0.0f, 0.5f}, {0.0f, 0.0f, 0.5f},
             {0.1875f, 0.75f, 0.0f}, {0.25f, 0.75f, 0.5f}}};
}

void PadFxBank::prepare(float r) {
    rate = r;
    frames25 = std::max(1u, unsigned(rate * 25.0f * 0.001f));
    frames10 = std::max(1u, unsigned(rate * 10.0f * 0.001f));
    smooth = float(std::exp(double((1.0f / rate) * 10.0f) * -6.283185307179586));
    phase64 = 0;
    auto lines = [&](Fx& f, unsigned size) {
        f.mask = size - 1;
        for (auto& l : f.line) l.assign(buffers ? size : 0, 0.0f);
    };
    for (unsigned n = 0; n < count; ++n) {
        auto values = fxs[n].value;
        fxs[n] = Fx {};
        fxs[n].value = values;
    }
    lines(fxs[Comb], pow2_at_least(0.0101 * rate + 2));            // the stock app's 4096 at 44.1 kHz
    lines(fxs[Delay], pow2_at_least(8.0 * rate));                  // 4 beats at 30 BPM
    lines(fxs[RevStepper], pow2_at_least(2.0 * rate + 1));         // a beat at 30 BPM
    lines(fxs[BeatRepeat], pow2_at_least(4.0 * rate));             // a beat at 30 BPM and what plays while it repeats
    for (unsigned n = 0; n < count; ++n) set_value(n, 0, fxs[n].value[0]);
    flanger.prepare(rate);
    chorus.prepare(rate);
    reverb.prepare(rate, buffers);
    half.prepare(rate, bpm, buffers);
    if (buffers) {
        color.random().state = 1;
        color.prepare(rate, block);
        gran.random().state = 1;
        gran.prepare(rate);
        for (unsigned n = 0; n < 3; ++n) set_value(Granulator, n, fxs[Granulator].value[n]); // at this rate
    }
    ph.clear();
    ph.gain = {ph.gain.target, ph.gain.target, 0};
    for (auto& w : wet) w.assign(buffers ? block : 0, 0.0f);
    tempo_lengths();
}

void PadFxBank::set_tempo(float b) {
    if (b <= 0 || b == bpm) return;
    bpm = b;
    half.set_tempo(b);
    tempo_lengths();
}

// What follows the tempo: the LFOs' steps, Delay's time and the repeats' lengths.
void PadFxBank::tempo_lengths() {
    // An LFO's step: Speed's cycles a beat, a step a block (the filters) or a frame (Comb Filter); two a cycle.
    auto lfo_step = [&](Fx& f, float speed, float per_step) {
        float s = speeds[choice(speed, 11)] * bpm / 60.0f * per_step * (1.0f / rate);
        f.lfo.inc = s >= 0.5f ? 1.0f : s + s;
    };
    for (unsigned n : {LpFilter, HpFilter, BpFilter}) lfo_step(fxs[n], fxs[n].value[1], 64.0f);
    { // the Phaser's: bpm x Speed / 60 x 64 / rate, twice that a step (1 at most)
        float s = bpm * speeds[choice(fxs[Phaser].value[1], 11)] / 60.0f * 64.0f * (1.0f / rate);
        fxs[Phaser].lfo.inc = s < 0.5f ? s + s : 1.0f;
    }
    lfo_step(fxs[Comb], fxs[Comb].value[0], 1.0f);
    auto frames = [&](float beats) { return int(beats * rate * 60.0f / bpm); };
    auto& d = fxs[Delay];
    d.length = std::min(frames(times[choice(d.value[0], 17)]), int(d.mask));
    auto& rs = fxs[RevStepper];
    rs.length = std::clamp(frames(divisions[choice(rs.value[0], 8)]), 1, int(rs.mask));
    if (rs.state == 0) { rs.left = rs.length; rs.pos = 0; }
    auto& br = fxs[BeatRepeat];
    br.length = std::clamp(frames(divisions[choice(br.value[0], 8)]), 1, int(br.mask / 2));
    br.start = (br.end - unsigned(br.length)) & br.mask;
}

void PadFxBank::set_value(unsigned fx, unsigned n, float v) {
    if (fx >= count || n >= 3) return;
    auto& f = fxs[fx];
    f.value[n] = v;
    if (fx == LpFilter || fx == HpFilter || fx == BpFilter) f.res = damping(f.value[0]);
    if (fx == BeatRepeat) f.res = damping(f.value[2]);
    if (fx == Flanger) flanger.set(n, v);
    if (fx == Phaser && n == 0) { // Feedback 0.98 v; the output x (1 - 0.75 v) / 2, gliding over 10 ms
        float p = (v * 100.0f) * 0.01f, to = fma(-p, 0.75f, 1.0f) * 0.5f;
        ph.feedback = p * 0.98f;
        ph.gain = {ph.gain.target, to, (to - ph.gain.target) / float(frames10)};
    }
    if (fx == Phaser && n == 2) ph.range = (v * 100.0f) * 0.01f * 0.5f;
    if (fx == Chorus) chorus.set(n == 2 ? 3 : n, v); // K3 is its Feedback, 2 its Mix
    if (fx == Reverb) reverb.set(n == 0 ? 0 : n == 1 ? 4 : 3, v); // Pre-Delay, Decay, Diffusion
    if (fx == HalfSpeed && n == 0) half.set(2, choice(v, 3) * 0.5f); // Speed: the part's Mode 0, 0.5, 1
    if (fx == HalfSpeed && n == 1) half.set(9, v);                   // Mix
    // Granulator: Density 1..300 a second, Feedback 0..100 %, Grain Length 10..200 ms (start + (end - start) v, fused)
    if (fx == Granulator && n == 0) gran.set_density(fma(v, 299.0f, 1.0f));
    if (fx == Granulator && n == 1) gran.set_feedback(fma(v, 100.0f, 0.0f));
    if (fx == Granulator && n == 2) gran.set_length(fma(v, 190.0f, 10.0f));
    if (fx == Color && n == 0 && choice(v, 6) != color_mode) {        // Mode: the preset's 64 values (0x29a9290)
        color_mode = choice(v, 6);
        color.load(unsigned(color_mode));
    }
    tempo_lengths();
}

void PadFxBank::set_values(const std::array<std::array<float, 3>, 16>& values) {
    for (unsigned fx = 0; fx < count; ++fx)
        for (unsigned n = 0; n < 3; ++n) set_value(fx, n, values[fx][n]);
}

// As the stock app's: the amount glides from its last target over 25 ms; turned on, the effect starts and its mix
// rises to 1 over 10 ms; let go, the mix falls to 0 over 10 ms (Rev Stepper and Beat Repeat stop at once).
void PadFxBank::set_amount(unsigned fx, float a) {
    if (fx >= count || !decoded(fx)) return;
    auto& f = fxs[fx];
    a = std::clamp(a, 0.0f, 1.0f);
    if (a == f.amount.target && (a > 0) == f.on) return;
    float old = f.amount.target;
    f.amount = {old, a, (a - old) / float(frames25)};
    bool on = a > 0;
    if (on == f.on) return;
    f.on = on;
    float m = f.mix.target;
    f.mix = {m, on ? 1.0f : 0.0f, ((on ? 1.0f : 0.0f) - m) / float(frames10)};
    if (!on && fx == Granulator && buffers) gran.stop();
    if (on) {
        switch (fx) {
        case LpFilter: case HpFilter: case BpFilter: f.jump = true; break;
        case RevStepper: f.state = 0; f.left = f.length; f.pos = 0; break;
        case Phaser: ph.clear(); break;
        case Granulator: gran.start(); break;
        case BeatRepeat:
            f.end = f.at;
            f.start = (f.at - unsigned(f.length)) & f.mask;
            f.read = f.value[1] >= 0.5f ? f.at : f.start;
            f.filled = false;
            f.lp[0] = f.lp[1] = f.bp[0] = f.bp[1] = 0;
            break;
        default: break;
        }
    }
}

void PadFxBank::process(float* l, float* r, unsigned frames) {
    if (!buffers) return;
    while (frames) {
        unsigned n = std::min(frames, block - phase64);
        bool start = phase64 == 0;
        for (unsigned fx = 0; fx < count; ++fx) {
            if (!decoded(fx)) continue;
            auto& f = fxs[fx];
            // The AIR parts and the Phaser run in whole 64-frame calls in the stock app: a change waits for the next.
            if (fx == Flanger || fx == Chorus || fx == Reverb || fx == Phaser || fx == HalfSpeed || fx == Color) {
                if (start) f.live = f.on || f.mix.cur > 0;
                if (f.live) run_air(fx, l, r, n, start);
                continue;
            }
            if (fx == Granulator) { // a call of its own for each piece of the 64-frame grid, while on or its mix falls
                if (f.on || f.mix.cur > 0) granulator(f, l, r, n);
                continue;
            }
            bool runs = f.on || (fx != RevStepper && fx != BeatRepeat && f.mix.cur > 0);
            if (runs) run(fx, l, r, n);
            else idle(fx, l, r, n);
        }
        phase64 = (phase64 + n) % block;
        l += n; r += n; frames -= n;
    }
}

// Not playing: Delay and Beat Repeat keep what comes in (heard from the start when pressed).
void PadFxBank::idle(unsigned fx, float* l, float* r, unsigned n) {
    auto& f = fxs[fx];
    if (fx == Delay)
        for (unsigned i = 0; i < n; ++i) { f.line[0][f.at] = l[i]; f.line[1][f.at] = r[i]; f.at = (f.at + 1) & f.mask; }
    if (fx == BeatRepeat) {
        for (unsigned i = 0; i < n; ++i) { f.line[0][f.at] = l[i]; f.line[1][f.at] = r[i]; f.at = (f.at + 1) & f.mask; }
        f.filled = false;
    }
}

void PadFxBank::run(unsigned fx, float* l, float* r, unsigned n) {
    auto& f = fxs[fx];
    // The amount's glide once a block where the stock app reads it once (each frame in Comb Filter and Delay).
    auto block_glide = [&] {
        if (f.amount.cur == f.amount.target) return;
        f.amount.cur = fma(f.amount.step, float(n), f.amount.cur);
        if (f.amount.step >= 0 ? f.amount.cur > f.amount.target : f.amount.cur < f.amount.target) f.amount.cur = f.amount.target;
    };
    switch (fx) {
    case LoFi: block_glide(); lofi(f, l, r, n); break;
    case LpFilter: block_glide(); lfo_filter(f, 0, l, r, n); break;
    case BpFilter: block_glide(); lfo_filter(f, 1, l, r, n); break;
    case HpFilter: block_glide(); lfo_filter(f, 2, l, r, n); break;
    case RingMod: ring(f, l, r, n); block_glide(); break;
    case Comb: comb(f, l, r, n); break;
    case Delay: delay(f, l, r, n); break;
    case RevStepper: block_glide(); rev_stepper(f, l, r, n); break;
    case BeatRepeat: block_glide(); beat_repeat(f, l, r, n); break;
    default: break;
    }
}

// The AIR parts (PadControlledH3Wrapper), a 64-frame call at a time. Flanger and Chorus: the part's Mix set to the amount's target,
// the amount and the mix glided by the call (the mix only to tell when the effect stops), then the part.
void PadFxBank::run_air(unsigned fx, float* l, float* r, unsigned n, bool start) {
    auto& f = fxs[fx];
    if (fx == Phaser) { phaser(f, l, r, n, start); return; }
    if (fx == HalfSpeed) { // the sound moved to the part's output by the mix alone, gliding a frame
        half.process(l, r, wet[0].data(), wet[1].data(), n, start, phase64 + n == block);
        for (unsigned i = 0; i < n; ++i) {
            glide(f.mix.cur, f.mix.target, f.mix.step);
            l[i] = fma(wet[0][i] - l[i], f.mix.cur, l[i]);
            r[i] = fma(wet[1][i] - r[i], f.mix.cur, r[i]);
        }
        return;
    }
    if (fx == Color) { // the part's output mixed in by amount x mix, both gliding a frame (FINDINGS "Pad FX: the AIR parts")
        std::copy(l, l + n, wet[0].begin());
        std::copy(r, r + n, wet[1].begin());
        color.process(wet[0].data(), wet[1].data(), n);
        for (unsigned i = 0; i < n; ++i) {
            glide(f.amount.cur, f.amount.target, f.amount.step);
            glide(f.mix.cur, f.mix.target, f.mix.step);
            const float g = f.mix.cur * f.amount.cur;
            l[i] = fma(wet[0][i] - l[i], g, l[i]);
            r[i] = fma(wet[1][i] - r[i], g, r[i]);
        }
        return;
    }
    if (fx == Reverb) { // the wet sound added to the sound by amount x mix, both gliding a frame
        reverb.process(l, r, wet[0].data(), wet[1].data(), n, start);
        for (unsigned i = 0; i < n; ++i) {
            glide(f.amount.cur, f.amount.target, f.amount.step);
            glide(f.mix.cur, f.mix.target, f.mix.step);
            float g = f.mix.cur * f.amount.cur;
            l[i] = fma(wet[0][i], g, l[i]);
            r[i] = fma(wet[1][i], g, r[i]);
        }
        return;
    }
    if (start) {
        auto ramp = [&](Ramp& g) {
            if (g.cur == g.target) return;
            g.cur = fma(g.step, float(block), g.cur);
            if (g.step >= 0 ? g.cur > g.target : g.cur < g.target) g.cur = g.target;
        };
        if (fx == Flanger) flanger.set(4, f.amount.target);
        if (fx == Chorus) chorus.set(2, f.amount.target);
        ramp(f.amount);
        ramp(f.mix);
    }
    if (fx == Flanger) flanger.process(l, r, n, start);
    if (fx == Chorus) chorus.process(l, r, n, start);
}

// Granulator (PadControlledGranulator's process 0x29aa310): the amount and the mix glided by the call's frames (the mix
// only to tell when it stops), the engine run with the amount's target as its mix.
void PadFxBank::granulator(Fx& f, float* l, float* r, unsigned n) {
    for (Ramp* g : {&f.amount, &f.mix}) {
        if (g->cur == g->target) continue;
        g->cur = fma(g->step, float(n), g->cur);
        if (g->step >= 0 ? g->cur > g->target : g->cur < g->target) g->cur = g->target;
    }
    gran.process(l, r, n, f.amount.target);
}

// LoFi (PadControlledLoFi): Bitcrush 24 - 22 v bits and Decimator 1 + 31 v frames, both reached by the amount as
// 1 - (1 - a)^3; the input held every so many frames (read between the last two frames), cut to its bits toward 0.
void PadFxBank::lofi(Fx& f, float* l, float* r, unsigned n) {
    float bits = fma(f.value[0], -22.0f, 24.0f), every = fma(f.value[1], 31.0f, 1.0f);
    float s = 1.0f - f.amount.target, k = fma(-s, s * s, 1.0f);
    float steps = std::exp2(fma(k, bits - 24.0f, 24.0f)), inv = 1.0f / steps;
    float hold = fma(k, every - 1.0f, 1.0f);
    for (unsigned i = 0; i < n; ++i) {
        glide(f.mix.cur, f.mix.target, f.mix.step);
        float x[2] {l[i], r[i]};
        f.phase += 1.0f;
        if (f.phase >= 0) {
            float c = 1.0f - f.phase;
            f.held[0] = fma(f.last[0], c, x[0] * f.phase);
            f.held[1] = fma(c, f.last[1], x[1] * f.phase);
            f.phase = 1.0f - hold;
        }
        f.last[0] = x[0]; f.last[1] = x[1];
        float q0 = float(int64_t(steps * f.held[0])), q1 = float(int64_t(steps * f.held[1]));
        l[i] = fma(fma(q0, inv, -x[0]), f.mix.cur, x[0]);
        r[i] = fma(fma(q1, inv, -x[1]), f.mix.cur, x[1]);
    }
}

// LP / BP / HP Filter (PadControlledLfoFilter): a two-step state-variable filter (the mean of its half-steps' outputs)
// whose cutoff an LFO at Speed moves once a block: LP 8000 Hz down to 40, BP 40 up to 10000, HP 0 up to 8000, by
// (amount x (1 - Range / 2 x (1 - lfo)))^2. Coefficient and damping glide to new values at 10 Hz.
void PadFxBank::lfo_filter(Fx& f, unsigned type, float* l, float* r, unsigned n) {
    static const float from[] {8000, 40, 0}, to[] {40, 10000, 8000};
    float range = (f.value[2] * 100.0f) * 0.01f * 0.5f;
    float lfo = f.lfo.next();
    float m = fma(range, lfo - 1.0f, 1.0f) * f.amount.target;
    float sq = m < 0 ? 0 : m > 1 ? 1 : m * m;
    float w = (1.0f / rate) * fma(to[type] - from[type], sq, from[type]);
    float target = fma(-w, w, 3.0f) * w;
    if (f.jump) { f.jump = false; f.g = target; f.damp = f.res; }
    float* io[2] {l, r};
    for (unsigned i = 0; i < n; ++i) {
        f.g = denormal(fma(smooth, f.g - target, target));
        f.damp = denormal(fma(smooth, f.damp - f.res, f.res));
        glide(f.mix.cur, f.mix.target, f.mix.step);
        for (unsigned c = 0; c < 2; ++c) {
            float x = io[c][i];
            Svf s = svf2(x, f.g, f.damp, f.lp[c], f.bp[c]);
            float wet = type == 0 ? fma(s.lp1, 0.5f, s.lp2 * 0.5f) : type == 1 ? fma(s.bp1, 0.5f, s.bp2 * 0.5f)
                                                                     : fma(s.hp1, 0.5f, s.hp2 * 0.5f);
            io[c][i] = fma(wet - x, f.mix.cur, x);
        }
    }
}

// Ring Mod (PadControlledRingModulator): the sound times an LFO 0..1 at 10 Hz up to Max Freq (40 + 360 v) by
// (0.7 amount)^2.
void PadFxBank::ring(Fx& f, float* l, float* r, unsigned n) {
    float a = f.amount.target * 0.7f;
    float sq = a < 0 ? 0 : a > 1 ? 1 : a * a;
    float hz = fma(fma(f.value[0], 360.0f, 40.0f) - 10.0f, sq, 10.0f) * (1.0f / rate);
    f.lfo.inc = hz >= 0.5f ? 1.0f : hz + hz;
    for (unsigned i = 0; i < n; ++i) {
        float lfo = f.lfo.next();
        glide(f.mix.cur, f.mix.target, f.mix.step);
        float gain = fma(f.mix.cur, lfo - 1.0f, 1.0f);
        l[i] *= gain; r[i] *= gain;
    }
}

// Comb Filter (PadControlledCombFilter): a delay of 2.5 to 10 ms an LFO at Speed sweeps, fed back at -0.95 x amount,
// read between frames; the block then through a soft clip, 4 v (1 - 4/27 v^2) of v = x / 4 within +-1.5.
void PadFxBank::comb(Fx& f, float* l, float* r, unsigned n) {
    float* io[2] {l, r};
    for (unsigned i = 0; i < n; ++i) {
        glide(f.amount.cur, f.amount.target, f.amount.step);
        float fb = -(f.amount.cur * 0.95f);
        float lfo = f.lfo.next();
        float del = fma(0.01f - 0.0025f, lfo, 0.0025f) * rate;
        int d = int(del);
        float frac = del - float(d);
        glide(f.mix.cur, f.mix.target, f.mix.step);
        for (unsigned c = 0; c < 2; ++c) {
            float x = io[c][i];
            auto& line = f.line[c];
            line[f.at] = fma(f.out[c], fb, x);
            float a = line[(f.at - unsigned(d)) & f.mask], b = line[(f.at - unsigned(d) - 1) & f.mask];
            float y = fma(frac, b - a, a);
            f.out[c] = y;
            io[c][i] = fma(y - x, f.mix.cur, x);
        }
        f.at = (f.at + 1) & f.mask;
    }
    for (unsigned c = 0; c < 2; ++c)
        for (unsigned i = 0; i < n; ++i) {
            float v = std::clamp(io[c][i] * 0.25f, -1.5f, 1.5f);
            io[c][i] = fma(v * -0.14814815f, v * v, v) * 4.0f;
        }
}

// Delay (PadControlledDelay): Time in beats, Feedback 0.99 x (2 v - 1); the delayed sound mixed in by amount (and the
// mix); Normal, X-Feedback (each side fed the other's) or Ping-Pong (the left fed both halved and the right's echo,
// the right the left's echo).
void PadFxBank::delay(Fx& f, float* l, float* r, unsigned n) {
    float fb = (fma(f.value[1], 2.0f, -1.0f)) * 0.99f;
    int mode = choice(f.value[2], 3);
    for (unsigned i = 0; i < n; ++i) {
        unsigned back = (f.at - unsigned(f.length)) & f.mask;
        float dl = f.line[0][back], dr = f.line[1][back], il = l[i], ir = r[i];
        glide(f.mix.cur, f.mix.target, f.mix.step);
        glide(f.amount.cur, f.amount.target, f.amount.step);
        float g = f.amount.cur * f.mix.cur;
        l[i] = fma(dl - il, g, il);
        r[i] = fma(dr - ir, g, ir);
        switch (mode) {
        case 1: f.line[0][f.at] = fma(fb, dr, il); f.line[1][f.at] = fma(fb, dl, ir); break;
        case 2: f.line[0][f.at] = fma(il + ir, 0.5f, fb * dr); f.line[1][f.at] = dl; break;
        default: f.line[0][f.at] = fma(fb, dl, il); f.line[1][f.at] = fma(fb, dr, ir); break;
        }
        f.at = (f.at + 1) & f.mask;
    }
}

// Rev Stepper (PadControlledRevStepper): a slice of Delay Time let through as it comes and kept, then played
// backwards, forwards, ... Repeats (2..8) times in all, then the next slice; no fades, no amount.
void PadFxBank::rev_stepper(Fx& f, float* l, float* r, unsigned n) {
    int repeats = 2 + int(std::lround(f.value[1] * 6.0f));
    for (unsigned i = 0; i < n; ++i) {
        if (f.state == 0) { f.line[0][unsigned(f.pos)] = l[i]; f.line[1][unsigned(f.pos)] = r[i]; ++f.pos; }
        else if (f.state == 2) { --f.pos; l[i] = f.line[0][unsigned(f.pos)]; r[i] = f.line[1][unsigned(f.pos)]; }
        else { l[i] = f.line[0][unsigned(f.pos)]; r[i] = f.line[1][unsigned(f.pos)]; ++f.pos; }
        if (--f.left <= 0) {
            f.left = f.length;
            if (f.state == 0) { f.state = 2; f.turns = 0; }
            else if (++f.turns >= repeats) { f.state = 0; f.pos = 0; }
            else f.state = f.state == 2 ? 1 : 2;
        }
    }
}

// Beat Repeat (PadControlledBeatRepeat): what came in during the Division before the press, again and again
// (backwards with Reverse) in place of the sound, through a two-step low pass at 10000 - 9960 amount^2 Hz with
// Resonance (the coefficient gliding at 10 Hz); let go, the sound at once. What comes in meanwhile is kept.
void PadFxBank::beat_repeat(Fx& f, float* l, float* r, unsigned n) {
    for (unsigned i = 0; i < n && !f.filled; ++i) { // keep what comes in, short of the slice
        f.line[0][f.at] = l[i]; f.line[1][f.at] = r[i];
        f.at = (f.at + 1) & f.mask;
        if (f.at == f.start) f.filled = true;
    }
    bool reverse = f.value[1] >= 0.5f;
    for (unsigned i = 0; i < n; ++i) {
        l[i] = f.line[0][f.read]; r[i] = f.line[1][f.read];
        if (reverse) { f.read = (f.read - 1) & f.mask; if (f.read == f.start) f.read = f.end; }
        else { f.read = (f.read + 1) & f.mask; if (f.read == f.end) f.read = f.start; }
    }
    float a = f.amount.target;
    float w = fma(a * a, -9960.0f, 10000.0f) * (1.0f / rate);
    float target = fma(-w, w, 3.0f) * w;
    float* io[2] {l, r};
    for (unsigned i = 0; i < n; ++i) {
        f.g = denormal(fma(smooth, f.g - target, target));
        for (unsigned c = 0; c < 2; ++c) {
            Svf s = svf2(io[c][i], f.g, f.res, f.lp[c], f.bp[c]);
            io[c][i] = fma(s.lp1, 0.5f, s.lp2 * 0.5f);
        }
    }
}

// Chorus (Air::H3M::VintageChorus, prepare 0x4159f40, setParameter 0x415a270, process 0x4159690 in the stock app): one
// mono line fed both sides' sum through four one-pole low passes (with the feedback), read 1.75 ms plus 9.8 Depth^2 ms
// x a triangle LFO at 0.4 + 2.8 Rate Hz bent by 0.1 t (t - 1) and smoothed at 200 / rate a frame, between four frames
// (twice Catmull-Rom), times 0.455 + 0.045 x the LFO. Each side: dry x (1 - 0.29 Mix) + that x 0.2175 Mix (1 -
// feedback), feedback 0.44 v (2 - v). Changed values glide by 32 / rate of the way a frame, the steps set once a call;
// the delay's glide waits for another change when it is the only one within 0.1 + 0.001 x the delay.
void PadFxBank::VintageChorus::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    k = inv * 32.0f;
    for (unsigned n = 0; n < 4; ++n) set(n, value[n]);
    for (float& v : s) v = 0;
    phase = 0;
    coef = rate > 64000.0f ? fma(inv, 33290.0f, 0.029f) : fma(inv, 19051.0f, 0.24f);
    coef_lfo = inv * 200.0f;
    length = int(rate * 0.012f);
    line.assign(std::size_t(length) + 3, 0.0f);
    changed = glide = false;
    lfo = 0;
    for (unsigned c = 0; c < 2; ++c) { dry[c] = dry_to[c]; wet[c] = wet_to[c]; }
    at = 0;
    base = rate * 0.00175f;
    depth = depth_to;
    feedback = feedback_to;
}

void PadFxBank::VintageChorus::set(unsigned n, float v) {
    if (n >= 4) return;
    value[n] = v;
    switch (n) {
    case 0: inc = (inv + inv) * fma(3.2f - 0.4f, v, 0.4f); return;
    case 1: depth_to = (rate * 0.0098f) * (v * v); break;
    case 3: feedback_to = (v * 0.44f) * (2.0f - v); [[fallthrough]];
    default: { // Mix
        float m = value[2];
        wet_to[0] = wet_to[1] = (m * 0.2175f) * (1.0f - feedback_to);
        dry_to[0] = dry_to[1] = fma(-m, 0.29f, 1.0f);
        break;
    }
    }
    changed = true;
}

void PadFxBank::VintageChorus::process(float* l, float* r, unsigned n, bool start) {
    if (start) {
        glide = false;
        if (changed) {
            bool any = false;
            auto step = [&](float& cur, float to, float& st) {
                st = (to - cur) * k;
                if (std::fabs(st) < 1e-6f) { st = 0; cur = to; } else any = true;
            };
            for (unsigned c = 0; c < 2; ++c) step(dry[c], dry_to[c], dry_step[c]);
            for (unsigned c = 0; c < 2; ++c) step(wet[c], wet_to[c], wet_step[c]);
            step(feedback, feedback_to, feedback_step);
            bool keep = any;
            depth_step = (depth_to - depth) * k;
            if (std::fabs(depth_step) < 1e-6f) { depth_step = 0; depth = depth_to; }
            else if (fma(depth, 0.001f, 0.1f) < std::fabs(depth_to - depth)) keep = true;
            changed = glide = keep;
        }
    }
    for (unsigned i = 0; i < n; ++i) {
        int pos = at;
        float p = phase + inc;
        if (glide) {
            depth += depth_step;
            feedback += feedback_step;
            for (unsigned c = 0; c < 2; ++c) { dry[c] += dry_step[c]; wet[c] += wet_step[c]; }
        }
        if (p > 2.0f) p -= 2.0f;
        phase = p;
        float tri = p > 1.0f ? 2.0f - p : p;
        float x0 = l[i], x1 = r[i];
        lfo = fma(coef_lfo, fma(tri - 1.0f, tri * 0.1f, tri - lfo), lfo);
        float d = fma(lfo, depth, base);
        float g = fma(lfo, 0.045f, 0.455f);
        float t = d - std::trunc(d);
        int back = int(d) + pos;
        if (back - length >= 0) back -= length;
        const float* y = &line[std::size_t(back)];
        at = pos - 1;
        float a = fma(y[0], 2.0f, fma(y[2], 4.0f, -y[3]));
        a = fma(-y[1], 5.0f, a);
        a = fma(t, fma(y[1] - y[2], 3.0f, y[3] - y[0]), a);
        float o = fma(t, fma(t, a, y[2] - y[0]), y[1] + y[1]) * g;
        if (at < 0) {
            line[std::size_t(length) + 2] = line[2];
            line[std::size_t(length) + 1] = line[1];
            line[std::size_t(length)] = line[0];
            at = length - 1;
        }
        l[i] = fma(dry[0], x0, o * wet[0]);
        r[i] = fma(dry[1], x1, o * wet[1]);
        float in = fma(feedback, o, ((1e-8f - s[0]) + x0) + x1);
        float n0 = fma(coef, in, s[0]);
        float n1 = fma(coef, n0 - s[1], s[1]);
        float u = (s[1] - (s[2] + s[3])) + n1;
        s[0] = n0;
        s[1] = n1;
        s[2] = fma(coef, u, s[2]);
        s[3] = fma(coef, s[2], s[3]);
        line[std::size_t(at)] = s[3];
    }
}

// Reverb (Air::H3M::DattorroReverbSimplified, prepare 0x40ccf90, setParameter 0x40ce500, process 0x40cb4c0 in the stock
// app): Dattorro's plate. The sides' mean through a pre-delay (1 + (0.25 s - 1) x Pre-Delay frames), a low pass at
// 1000 x 20^v Hz less one at 20 x 50^v Hz (v 0.5), four all-passes (0.76 / 0.666 + 0.2 (Diffusion - 0.5)), then the
// two-sided tank: an all-pass (0.707 + 0.1 (d - 0.5)), a delay, the same two filters, x decay, an all-pass (0.571 + ...),
// a delay, each side fed the other's end x decay (0.01 + 0.989 v (2 - v)); out seven taps a side as Dattorro's,
// mixed across by 1 - Stereo Width (0.5), x 0.25. Lengths are Dattorro's at 29761 Hz scaled to the rate.
void PadFxBank::DattorroReverb::prepare(float rate, bool buffers) {
    inv = 1.0f / rate;
    auto size = [&](Line& l, int n) { l.d.assign(buffers ? std::size_t(n) : 0, 0.0f); l.at = 0; };
    size(pre, int(unsigned(rate * 0.25f)));
    static const float seconds[12] {0.00477134482935071f, 0.0035953090991824865f, 0.012734786607325077f,
                                    0.009307482279837132f, 0.02257988601922989f, 0.06048183515667915f,
                                    0.14962534606456757f, 0.12499579042196274f, 0.030509725213050842f,
                                    0.0892443060874939f, 0.14169549942016602f, 0.10628002882003784f};
    Line* lines[12] {&in[0], &in[1], &in[2], &in[3], &ap1l, &ap2l, &dl1, &dl2, &ap1r, &ap2r, &dr1, &dr2};
    for (unsigned k = 0; k < 12; ++k) size(*lines[k], int(rate * seconds[k]));
    static const float taps[14] {0.00893787108361721f, 0.09992942959070206f, 0.0642787516117096f, 0.06706763803958893f,
                                 0.06686603277921677f, 0.006283390801399946f, 0.035818688571453094f,
                                 0.011861160397529602f, 0.12187089771032333f, 0.041262052953243256f,
                                 0.08981552720069885f, 0.07093175500631332f, 0.011256341822445393f,
                                 0.0040657236240804195f};
    for (unsigned k = 0; k < 14; ++k) tap[k] = int(taps[k] * rate);
    for (unsigned k = 0; k < 2; ++k) pre_s[k] = left_s[k] = right_s[k] = 0;
    for (unsigned k = 0; k < 11; ++k) set(k, value[k]);
}

void PadFxBank::DattorroReverb::set(unsigned n, float v) {
    if (n >= 11) return;
    value[n] = v;
    // a one-pole's coefficient for Hz: w (2 pi + 17.7 w (w - 1)), w = Hz / rate
    auto coef = [&](float hz) { float w = hz * inv; return w * fma(w - 1.0f, w * 17.7f, 6.2831855f); };
    auto low = [&](float x) { return float(std::exp(double(x * 3.912023067474365f))) * 20.0f; };    // 20..1000 Hz
    auto high = [&](float x) { return float(std::exp(double(x * 2.995732307434082f))) * 1000.0f; }; // 1000..20000 Hz
    switch (n) {
    case 0: predelay = int(fma(float(pre.size() - 1), v, 1.0f)); break;
    case 1: pre_lo = coef(low(v)); break;
    case 2: pre_hi = coef(high(v)); break;
    case 3: {
        static const float base[4] {0.76f, 0.666f, 0.707f, 0.571f}, span[4] {0.2f, 0.2f, 0.1f, 0.1f};
        for (unsigned k = 0; k < 4; ++k) g[k] = fma(span[k], v - 0.5f, base[k]);
        break;
    }
    case 5: damp_lo = coef(low(v)); break;
    case 6: damp_hi = coef(high(v)); break;
    default: break;
    }
}

void PadFxBank::DattorroReverb::process(const float* l, const float* r, float* out_l, float* out_r, unsigned n,
                                        bool start) {
    if (start) decay = fma(2.0f - value[4], value[4] * 0.989f, 0.01f);
    const float side = 1.0f - value[9];
    // the tank's all-passes, a frame short of their line (Modulation Amount 0)
    auto ap_in = [](Line& a, float x, float c) { // fed x + d c, out d - that x c
        float d = a.back(a.size() - 1), v = fma(d, c, x);
        a.put(v);
        return fma(-v, c, d);
    };
    auto ap_out = [](Line& a, float x, float c) { // fed x - d c, out d + that x c
        float d = a.back(a.size() - 1), v = fma(-d, c, x);
        a.put(v);
        return fma(v, c, d);
    };
    // a delay, then the low pass less the low pass of that, x decay
    auto damp = [&](Line& d, float x, float* s) {
        d.put(x);
        float o = d.back(d.size());
        float hi = fma(damp_hi, o - s[1], s[1]), lo = fma(damp_lo, hi - s[0], s[0]);
        s[0] = lo;
        s[1] = hi;
        return (hi - lo) * decay;
    };
    for (unsigned i = 0; i < n; ++i) {
        float xl = l[i], xr = r[i];
        pre.put((xl + xr) * 0.5f);
        float p = pre.back(predelay);
        float hi = fma(pre_hi, p - pre_s[1], pre_s[1]), lo = fma(pre_lo, hi - pre_s[0], pre_s[0]);
        pre_s[0] = lo;
        pre_s[1] = hi;
        float x = hi - lo;
        for (unsigned k = 0; k < 4; ++k) {
            float c = g[k < 2 ? 0 : 1], d = in[k].back(in[k].size()), v = fma(-d, c, x);
            in[k].put(v);
            x = fma(v, c, d);
        }
        float end_r = dr2.back(dr2.size() - 1), end_l = dl2.back(dl2.size() - 1);
        float to_l = fma(decay, end_r, x), to_r = fma(decay, end_l, x);
        dl2.put(ap_out(ap2l, damp(dl1, ap_in(ap1l, to_l, g[2]), left_s), g[3]));
        dr2.put(ap_out(ap2r, damp(dr1, ap_in(ap1r, to_r, g[2]), right_s), g[3]));
        float a = dr1.back(tap[0]) + dr1.back(tap[1]);
        a = a - ap2r.back(tap[2]);
        a = a + dr2.back(tap[3]);
        a = a - dl1.back(tap[4]);
        a = a - ap2l.back(tap[5]);
        a = a - dl2.back(tap[6]);
        float b = dl1.back(tap[7]) + dl1.back(tap[8]);
        b = b - ap2l.back(tap[9]);
        b = b + dl2.back(tap[10]);
        b = b - dr1.back(tap[11]);
        b = b - ap2r.back(tap[12]);
        b = b - dr2.back(tap[13]);
        // the part's Mix 1: the sound plus (wet - sound), as its own rounding gives it
        out_l[i] = fma(1.0f, fma(fma(b, side, a), 0.25f, -xl), xl);
        out_r[i] = fma(1.0f, fma(fma(a, side, b), 0.25f, -xr), xr);
    }
}

// Phaser (PadControlledPhaser, process 0x29b6210 in the stock app): once a call the LFO (Speed, as the filters') sets the
// cutoff 40 + 7960 x^2 Hz, x = amount (1 - Range / 2 (1 - lfo)), and the all-passes' coefficient from it by a cubic
// (0.68285 w^3 - 1.3681 w^2 + 1.9266 w - 1, w = Hz / rate, in double precision). Each side: the sound plus the last
// stage's output x Feedback (and a tiny offset that changes sign each frame) through six first-order all-passes, out
// the sound plus the sixth, all x (1 - 0.75 Feedback) / 2. While the 10 ms mix moves (that whole call) each stage is fed
// its last input moved toward its output by the mix, the mix stepping six times a frame.
void PadFxBank::phaser(Fx& f, float* l, float* r, unsigned n, bool start) {
    auto& p = ph;
    if (start) {
        float lfo = f.lfo.next();
        float x = fma(p.range, lfo - 1.0f, 1.0f) * f.amount.target;
        float hz = x < 0 ? 40.0f : x > 1.0f ? 8000.0f : fma(x * x, 7960.0f, 40.0f);
        double w = double(hz * (1.0f / rate));
        p.g = float(std::fma(w, std::fma(w, std::fma(w, 0.68285, -1.3681), 1.9266), -1.0));
        p.ramp = f.mix.cur != f.mix.target;
    }
    float* io[2] {l, r};
    for (unsigned i = 0; i < n; ++i) {
        float in[2] {l[i], r[i]};
        float cur[2] {fma(p.y[0][5], p.feedback, in[0]) + p.dc, p.dc + fma(p.feedback, p.y[1][5], in[1])};
        for (unsigned k = 0; k < 6; ++k) {
            if (k > 0) {
                if (p.ramp) glide(f.mix.cur, f.mix.target, f.mix.step);
                for (unsigned c = 0; c < 2; ++c)
                    cur[c] = p.ramp ? fma(f.mix.cur, p.y[c][k - 1] - p.x[c][k - 1], p.x[c][k - 1]) : p.y[c][k - 1];
            }
            for (unsigned c = 0; c < 2; ++c) {
                p.y[c][k] = fma(cur[c] - p.y[c][k], p.g, p.x[c][k]);
                p.x[c][k] = cur[c];
            }
        }
        if (p.ramp) glide(f.mix.cur, f.mix.target, f.mix.step);
        p.dc = -p.dc;
        for (unsigned c = 0; c < 2; ++c) io[c][i] = in[c] + p.y[c][5];
    }
    for (unsigned i = 0; i < n; ++i) {
        glide(p.gain.cur, p.gain.target, p.gain.step);
        l[i] *= p.gain.cur;
        r[i] *= p.gain.cur;
    }
}

// Half Speed (Air::H3M::HalfSpeed, ctor 0x40f8440, prepare 0x40f8f60, tempo 0x40f6c50, setParameter 0x40f8b00, process
// 0x40f6f80 in the stock app), as PadControlledH3Wrapper sets it up. The part reads the host's position only through
// a factor nothing in Pad FX moves (its settings' position stays 0), so it plays the same whatever the transport does.
namespace {
constexpr float hs_speeds[3] {0.25f, 0.5f, 0.75f}; // Mode's three choices, frames read a frame
constexpr float hs_beats = 4.0f;                    // Loop Length at the wrapper's 0.785714: the 12th of its 15 choices
// The part's read at `p` frames back from the newest frame `at`: the line's mean over the frames the read passes
// this frame (two at most), times 2.
float hs_read(const std::vector<float>& line, int length, int at, float p, float speed) {
    float whole = std::trunc(p);
    int i = int(p) + at;
    if (length < i) i -= length + 1;
    float frac = p - whole, t = frac + speed;
    float y0 = line[std::size_t(i)], y1 = line[std::size_t(i) + 1];
    if (t <= 1.0f) {
        float v = fma(fma(speed, 0.5f, frac), y1 - y0, y0);
        return v + v;
    }
    float s = (t - 1.0f) * line[std::size_t(i) + 2];
    s = fma(2.0f - speed, y1, s);
    return fma((1.0f - p) + whole, y0, s);
}
} // namespace

// The stock app's biquad as Half Speed sets it: a second-order low or high pass at w (cutoff / Nyquist) with its Q
// parameter 1.414 (a Q of 0.707), the coefficients worked out in double and kept in single precision.
void PadFxBank::HalfSpeedPart::Biquad::set(bool high_pass, float w) {
    w = std::max(std::min(w, 0.99902f), 0.0001f);
    float a = w * 3.1415927f;
    float sn = float(std::sin(double(a))), cs = float(std::cos(double(a)));
    double k = (double(sn * 1.414f) - 2.0) / (double(sn * 1.414f) + 2.0);
    double m = 1.0 - k, c = double(cs) * m;
    double g = (high_pass ? m + c : m - c) * 0.25;
    b0 = float(g);
    b1 = float(high_pass ? g * -2.0 : g + g);
    b2 = float(g);
    a1 = float(c);
    a2 = float(k);
}

void PadFxBank::HalfSpeedPart::Biquad::run(float* x, unsigned n, unsigned ch) {
    double* st = s[ch];
    for (unsigned i = 0; i < n; ++i) {
        double in = double(x[i]);
        double y = std::fma(in, double(b0), st[0]);
        double s0 = std::fma(in, double(b1), st[1]);
        double s1 = double(a2) * y;
        st[0] = std::fma(y, double(a1), s0);
        st[1] = std::fma(in, double(b2), s1);
        x[i] = float(y);
    }
}

void PadFxBank::HalfSpeedPart::Biquad::flush() {
    for (auto& c : s)
        for (double& v : c)
            if (std::fabs(v) < 1.0000000036274937e-15) v = 0;
}

void PadFxBank::HalfSpeedPart::prepare(float r, float bpm, bool buffers) {
    rate = r;
    inv = 1.0f / r;
    float g = inv * 32.0f;
    glide = g * 64.0f > 1.0f ? 1.0f / 64.0f : g;
    length = int((720.0f / 50.0f + 0.5f) * r);
    for (auto& l : line) l.assign(buffers ? std::size_t(length) + 3 : 0, 0.0f);
    at = 0;
    pos_a = pos_b = 0;
    fade = 1;
    fade_step = 0;
    started = loop_late = false;
    count = int(r);
    // the settings' beat: bpm / 60 / rate, and frames a beat, in double
    double beat = double(bpm) * 0.016666666666666666 / double(r);
    bpf = float(beat);
    spb = float(1.0 / beat);
    smooth_step = 999.99994f / (float(std::exp(double(0.3f * 5.2983174f))) * r); // Smooth 0.3: 1 x 200^0.3 ms
    high = {};
    low = {};
    high.set(true, (inv + inv) * 20.0f);                                               // HPF 0: 20 Hz
    low.set(false, (inv + inv) * (float(std::exp(double(6.9077554f))) * 20.0f));      // LPF 1: 20 kHz
    wet = wet_to;
    dry = dry_to;
    restart_step = 2.0f / (hs_beats * spb);
    set_tempo(bpm);
}

// The wrapper's tempo call: the beat's frames from the tempo (doubled below 50 BPM) and the crossfade's step.
void PadFxBank::HalfSpeedPart::set_tempo(float bpm) {
    bpf = float(double(bpm) * 0.016666666666666666 / double(rate));
    float b = bpm, k = 1.0f;
    while (b < 50.0f) { b += b; k += k; }
    tempo_scale = k;
    spb = (rate * 60.0f) / b;
    restart_step = 2.0f / (spb * hs_beats);
}

void PadFxBank::HalfSpeedPart::set(unsigned n, float v) {
    if (n == 2) speed = hs_speeds[std::min(int(double(2.0f * v) + 0.5), 2)];
    if (n == 9) {
        float sq = v * v;
        wet_to = fma(-sq, 0.5f, v);
        dry_to = 1.0f - sq;
    }
}

void PadFxBank::HalfSpeedPart::process(const float* l, const float* r, float* out_l, float* out_r, unsigned n,
                                       bool start, bool end) {
    if (start) {
        auto step = [&](float& cur, float to) {
            float s = (to - cur) * glide;
            if (std::fabs(s) < 1e-6f) { cur = to; return 0.0f; }
            return s;
        };
        wet_step = step(wet, wet_to);
        dry_step = step(dry, dry_to);
        // Not yet looping: the frames to the loop's next start, a loop on from the host's position (always 0 here).
        int to = 0;
        if (!started) {
            loop_late = false;
            to = int(hs_beats * spb + 0.5f);
        }
        if (count > int(block) || int(block) > to) count = to;
        frame = 0;
    }
    float* out[2] {out_l, out_r};
    for (unsigned i = 0; i < n; ++i, ++frame) {
        if (--at < 0) {
            at = length;
            for (auto& c : line) { c[std::size_t(length) + 1] = c[0]; c[std::size_t(length) + 2] = c[1]; }
        }
        line[0][std::size_t(at)] = l[i];
        line[1][std::size_t(at)] = r[i];
        if (pos_a < float(length)) {
            if (fade_step == 0) {
                for (unsigned c = 0; c < 2; ++c) out[c][i] = hs_read(line[c], length, at, pos_a, speed);
            } else {
                float f = fade_step + fade, wa = 1, wb = 0;
                if (f < 1.0f) { wb = 1.0f - f; fade = f; wa = f; }
                else { fade = 1; fade_step = 0; }
                out_l[i] = fma(hs_read(line[0], length, at, pos_b, speed), wb, hs_read(line[0], length, at, pos_a, speed) * wa);
                out_r[i] = fma(1.0f - fade, hs_read(line[1], length, at, pos_b, speed),
                               hs_read(line[1], length, at, pos_a, speed) * fade);
            }
            --count;
            pos_a += speed;
            pos_b += speed;
            if (count > 0) continue;
        } else {
            out_l[i] = out_r[i] = 0;
            count = -1;
            pos_a += speed;
            pos_b += speed;
        }
        if (fade_step != 0) { started = true; continue; }
        // The loop starts again from the newest frame, the old read fading out; the next start a loop on.
        fade_step = std::max(smooth_step, restart_step);
        pos_b = pos_a;
        pos_a = 0;
        fade = 0;
        loop_late = true;
        started = false;
        float beats = fma(float(frame), bpf, 0.0f) * tempo_scale;
        float whole = spb * hs_beats, s = (hs_beats - std::fmod(beats, hs_beats)) * spb;
        if (s < whole * 0.25f) s += whole;
        else loop_late = false;
        count = int(s + 0.5f);
    }
    for (unsigned c = 0; c < 2; ++c) { high.run(out[c], n, c); low.run(out[c], n, c); }
    if (end) { high.flush(); low.flush(); }
    for (unsigned i = 0; i < n; ++i) {
        out_l[i] = fma(l[i], dry, out_l[i] * wet);
        out_r[i] = fma(r[i], dry, out_r[i] * wet);
        wet += wet_step;
        dry += dry_step;
    }
}

} // namespace melodee::stock
