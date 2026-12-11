// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
// Pad FX's Granulator as the stock MPC Sample 1.4.0.8 app plays it (stock_granulator.h). Every step is the stock app's
// own, in single precision with its fused multiply-adds and 32.32 fixed-point places, so it equals the stock code frame
// for frame with the same random numbers (sample-purist reference/session-1/FINDINGS.md "Pad FX: the Granulator").
#include "melodee/engine/stock_granulator.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace melodee::stock {
namespace {
float fma(float a, float b, float c) { return std::fma(a, b, c); }
float bits(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
// fcvtzs x, s, #32: v x 2^32 toward zero, held at the 64-bit ends.
int64_t fixed(float v) {
    const double d = double(v) * 4294967296.0;
    if (!(d > -9223372036854775808.0)) return d != d ? 0 : std::numeric_limits<int64_t>::min();
    if (d >= 9223372036854775808.0) return std::numeric_limits<int64_t>::max();
    return int64_t(d);
}
// fcvtzs w, s: toward zero, held at the 32-bit ends.
int32_t whole(float v) {
    if (v != v) return 0;
    if (v >= 2147483648.0f) return std::numeric_limits<int32_t>::max();
    if (v <= -2147483648.0f) return std::numeric_limits<int32_t>::min();
    return int32_t(v);
}
float frac(int64_t v) { return float(uint32_t(uint64_t(v))) * 0x1p-32f; } // the low 32 bits x 2^-32
} // namespace

// The engine's constructor (0x219a350) with 256 grains, as PadControlledGranulator's (0x29ab160).
PadGranulator::PadGranulator() { grains.reserve(max_grains); window(); }

// The window (0x219a450, 0x2199fc0): 256 points of (4 s (1 - s))^2 x (1 + 9 Shape), s = (1 - Skew) x (2 - x) + Skew x^2 at
// x = i / 254, held at 1. Pad FX's Shape 0 and Skew 0.5 give sin^4-like hump 0..254.
void PadGranulator::window() {
    const float gain = fma(shape, 9.0f, 1.0f), step = bits(0x3b810204); // 1 / 254
    for (unsigned i = 0; i < 256; ++i) {
        const float x = float(int(i)) * step;
        float s = (1.0f - skew) * x;
        const float k = x * skew;
        s = s * (2.0f - x);
        s = fma(x, k, s);
        float v = s * 4.0f * (1.0f - s);
        v = v * v * gain;
        table[i] = v > 1.0f ? 1.0f : v;
    }
}

// PadControlledGranulator's prepare (0x29aa3b0): the engine's block 64 (0x219a5c0), rate (0x219abc0: the DC filter at
// 10 Hz, the lines int(2.06 rate) frames, 0x219a690), pitch 0 semitones (0x219adf0: 2^(0 / 12)), then Trigger
// Randomization, Stereo Spread and Position Randomization 1.
void PadGranulator::prepare(float r) {
    rate = r;
    coef = float(std::exp(double(10.0f / rate) * -6.283185307179586));
    size = whole(rate * bits(0x4003d70a)); // 2.06
    for (unsigned c = 0; c < 2; ++c) {
        line[c].assign(std::size_t(std::max(size, 0)), 0.0f);
        dry[c].assign(std::size_t(std::max(size, 0)), 0.0f);
    }
    grains.clear();
    at = countdown = 0;
    state[0] = state[1] = 0;
    ratio = std::pow(2.0f, (0.0f + 0.0f * 0.01f) / 12.0f);
    trigger_random = spread = place_random = 1.0f;
    pitch_random = 0.0f;
}

void PadGranulator::set_density(float d) { interval = whole(rate / d); }
void PadGranulator::set_feedback(float p) { feedback = (p * bits(0x3c23d70a)) * bits(0xbf7d70a4); } // x 0.01 x -0.99
void PadGranulator::set_length(float ms) {
    length = (rate * bits(0x3a83126f)) * ms; // x 0.001
    inv_length = 1.0f / length;
}

// 0x219ad30 with its flag set: the grains dropped, the DC filter's states, the line's place and the countdown to 0.
void PadGranulator::start() {
    state[0] = state[1] = 0;
    at = 0;
    countdown = 0;
    grains.clear();
}

void PadGranulator::stop() {
    for (unsigned c = 0; c < 2; ++c) {
        std::fill(dry[c].begin(), dry[c].end(), 0.0f);
        std::fill(line[c].begin(), line[c].end(), 0.0f);
    }
}

// The engine's process (0x219ae40): frames up to the countdown, then at most one new grain (256 at most) and the
// rest; the next countdown Density's interval x (1 + Trigger Randomization (r - 0.5)).
void PadGranulator::process(float* l, float* r, unsigned frames, float m) {
    if (size <= 0) return;
    mix = m;
    const int n = int(frames);
    if (countdown > interval) countdown = interval;
    if (n <= countdown) {
        render(l, r, 0, n);
        countdown -= n;
        return;
    }
    render(l, r, 0, countdown);
    if (grains.size() < max_grains) spawn();
    render(l, r, unsigned(countdown), n - countdown);
    const float j = fma(trigger_random, rng.next() - 0.5f, 1.0f);
    countdown = whole(float(interval) * j);
}

// A new grain (0x219a080): pan p = (1 - Spread) / 2 + r Spread, its gains (p / 2) (3 - p^2) right and the same of 1 - p
// left; its step the pitch moved by Pitch Randomization; its start 1 + r x (0.01 + 0.49 Position Randomization) x the
// line back from the place being written, less the grain's own length read.
void PadGranulator::spawn() {
    const float r1 = rng.next();
    float p = (1.0f - spread) * 0.5f;
    p = fma(r1, spread, p);
    const float r2 = rng.next();
    const float back = fma(place_random, bits(0x3efae148), bits(0x3c23d70a)); // 0.49, 0.01
    float step = ratio * fma(-r2, pitch_random, 1.0f);
    step = fma(r2, pitch_random, step);
    const float span = float(size) * back;
    const float r3 = rng.next();
    const float offset = fma(span, r3, 1.0f);
    float from = float(at) - offset;
    from = fma(-step, length, from);
    const float q = 1.0f - p;
    Grain g;
    g.left = whole(length);
    const float left = fma(-q, q, 3.0f);
    g.inc = fixed(step);
    g.pos = fixed(from);
    g.winc = fixed(inv_length * 254.0f);
    g.gain[1] = (p * 0.5f) * fma(-p, p, 3.0f);
    g.gain[0] = (q * 0.5f) * left;
    grains.push_back(g);
}

// 0x2199b70: the grains summed into the wet sound over `count` frames from 0; then a frame at a time from `offset` the
// sound (rounded at 1) kept, the line written with it plus Feedback x wet (its DC taken out at 10 Hz, held within 1.5
// and soft-clipped x - 4/27 x^3), and out the sound moved to the wet sound by the mix.
void PadGranulator::render(float* l, float* r, unsigned offset, int count) {
    for (unsigned c = 0; c < 2; ++c) std::fill(wet[c], wet[c] + std::max(count, 0), 0.0f);
    const int64_t wrap_low = fixed(float(size - 1)), wrap_high = fixed(float(size)), top = int64_t(uint64_t(uint32_t(size)) << 32);
    for (std::size_t i = 0; i < grains.size();) {
        Grain& g = grains[i];
        const int m = count <= g.left ? count : g.left;
        for (int k = 0; k < m; ++k) {
            const int64_t t = g.phase >> 32;
            float w = table[t];
            w = fma(frac(g.phase), table[t + 1] - w, w);
            int64_t p = g.pos;
            int32_t i0;
            if (int32_t(uint32_t(uint64_t(g.pos >> 32))) < 0) {
                p = wrap_low + g.pos;
                i0 = int32_t(uint32_t(uint64_t(p) >> 32));
            } else if (g.pos >= top) {
                p = g.pos - wrap_high;
                i0 = int32_t(uint32_t(uint64_t(p) >> 32));
            } else {
                i0 = int32_t(uint32_t(uint64_t(g.pos >> 32)));
            }
            int32_t i1 = i0 + 1;
            if (size <= i1) i1 -= size;
            const float f = frac(p);
            g.phase = int64_t(uint64_t(g.phase) + uint64_t(g.winc));
            g.pos = int64_t(uint64_t(g.pos) + uint64_t(g.inc));
            const float a0 = line[0][std::size_t(i0)], a1 = line[1][std::size_t(i0)];
            float s0 = fma(f, line[0][std::size_t(i1)] - a0, a0);
            float s1 = fma(f, line[1][std::size_t(i1)] - a1, a1);
            s0 = w * s0;
            s1 = w * s1;
            wet[0][k] = fma(s0, g.gain[0], wet[0][k]);
            wet[1][k] = fma(s1, g.gain[1], wet[1][k]);
        }
        g.left -= m;
        if (g.left == 0) {
            g = grains.back();
            grains.pop_back();
        } else {
            ++i;
        }
    }
    const float tiny = bits(0x219392ef), k3 = bits(0xbe17b426); // 1e-18, -4/27
    for (int k = 0; k < count; ++k) {
        const unsigned o = offset + unsigned(k);
        const float d[2] {(l[o] + 1.0f) - 1.0f, (r[o] + 1.0f) - 1.0f};
        const std::size_t w = std::size_t(at);
        dry[0][w] = d[0];
        dry[1][w] = d[1];
        at = at + 1 == size ? 0 : at + 1;
        for (unsigned c = 0; c < 2; ++c) {
            const float s = fma(feedback, wet[c][k], dry[c][w]);
            float lp = fma(state[c] - s, coef, s);
            lp = (lp + tiny) + -tiny;
            float x = s - lp;
            state[c] = lp;
            x = std::min(1.5f, std::max(-1.5f, x));
            const float x2 = x * x;
            line[c][w] = fma(x * k3, x2, x);
        }
        l[o] = fma(mix, wet[0][k] - d[0], d[0]);
        r[o] = fma(mix, wet[1][k] - d[1], d[1]);
    }
}

} // namespace melodee::stock
