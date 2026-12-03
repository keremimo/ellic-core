// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
// The stock MPC Sample 1.4.0.8 app's AIR parts (stock_air.h). Every step is the stock app's own, in single precision
// with its fused multiply-adds: the constants here are read from its machine code (sample-purist
// reference/session-1/FINDINGS.md "Pad FX: the AIR parts" and "Knob FX: the AIR effects").
#include "melodee/engine/stock_air.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace melodee::stock {
namespace {
float fma(float a, float b, float c) { return std::fma(a, b, c); }
// A choice parameter as the stock app's type reads it: the first of `n + 1` at 0, the last at 1.
int choice(float v, int n) { return std::min(int(double(float(n) * v) + 0.5), n); }
// expf and logf correctly rounded, as the stock app's C library gives them.
float expf_(float x) { return float(std::exp(double(x))); }
float logf_(float x) { return float(std::log(double(x))); }
} // namespace

// Flanger (Air::H3M::VintageFlanger, prepare 0x415bdd0, setParameter 0x415bbf0, process 0x415b6f0 in the stock app):
// one line for both sides read 0.1 + 0.7 (1 - Depth)^2 ms back plus a triangle LFO's sweep of 13.5 - 13.4 (1 -
// Depth)^2 ms at 0.016 x 625^Rate Hz, the delay itself gliding at 25 Hz; fed back through a two-pole low pass at
// 16 kHz of both sides' sum, its first state held at -exp(2.5 Headroom - 4.15) or above, and its DC taken out.
// Feedback 0..0.91 feeds back 1.1 v, above that 1 + 1.5 (v - 0.91); above 0.6 the input drops by 1 - 3.125 (v -
// 0.6)^2. Mix and that input gain glide by 32 / rate of the way a frame, set once a call.
void VintageFlanger::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    k = inv * 32.0f; // the stock app's 64-frame calls: 32 x 64 / rate under 1
    for (unsigned n = 0; n < 5; ++n) set(n, value[n]);
    y1 = y2 = dc = 0;
    coef = inv * 16000.0f;
    length = 2 * int(rate * 0.015f);
    line.assign(std::size_t(length) + 2, 0.0f);
    at = 1;
    phase = 0;
    delay = base;
    gain_cur = gain;
    mix_cur = mix;
    smooth = inv * 25.0f;
}

void VintageFlanger::set(unsigned n, float v) {
    if (n >= 5) return;
    value[n] = v;
    switch (n) {
    case 0: inc = inv * (float(std::exp(double(v * 6.4377518f))) * 0.016f); break;
    case 1: {
        float d = (1.0f - v) * (1.0f - v);
        base = fma(d, 0.0007f, 0.0001f) * rate;
        width = rate * fma(-d, 0.0134f, 0.0135f);
        break;
    }
    case 2:
        feedback = v > 0.91f ? fma(v - 0.91f, 1.5f, 1.0f) : v * 1.1f;
        gain = v >= 0.6f ? fma((v - 0.6f) * 3.125f, 0.6f - v, 1.0f) : 1.0f;
        break;
    case 3: floor = -float(std::exp(double(fma(v, 2.5f, -4.15f)))); break;
    default: mix = v; break;
    }
}

void VintageFlanger::process(float* l, float* r, unsigned n, bool start) {
    if (start) {
        mix_step = (mix - mix_cur) * k;
        if (std::fabs(mix_step) < 1e-6f) { mix_step = 0; mix_cur = mix; }
        gain_step = (gain - gain_cur) * k;
        if (std::fabs(gain_step) < 1e-6f) { gain_step = 0; gain_cur = gain; }
    }
    for (unsigned i = 0; i < n; ++i) {
        dc = fma(smooth, fma(feedback, y1, -dc), dc);
        float fb = fma(feedback, y1, -dc);
        float x0 = l[i], x1 = r[i];
        line[std::size_t(at)] = fma(x1, gain_cur, fb);
        line[std::size_t(at - 1)] = fma(gain_cur, x0, fb);
        gain_cur += gain_step;
        float p = phase + inc;
        if (p > 1.0f) p -= 1.0f;
        phase = p;
        float tri = p > 0.5f ? 1.0f - p : p;
        delay = fma(smooth, fma(width, tri, base - delay), delay);
        float frac = delay - std::trunc(delay);
        int back = at - 1 + 2 * int(delay);
        if (back - length >= 0) back -= length;
        const float* d = &line[std::size_t(back)];
        at -= 2;
        float dl = fma(frac, d[2] - d[0], d[0]), dr = fma(frac, d[3] - d[1], d[1]);
        if (at < 0) { line[std::size_t(length) + 1] = line[1]; line[std::size_t(length)] = line[0]; at = length - 1; }
        float held = std::fmax(y1, floor);
        float s = (((1e-8f - y2) + dl) + dr) - held - held;
        y1 = fma(coef, s, held);
        y2 = fma(coef, y1, y2);
        l[i] = fma(mix_cur, dl - x0, x0);
        r[i] = fma(mix_cur, dr - x1, x1);
        mix_cur += mix_step;
    }
}

// Phaser (Air::H3M::VintagePhaser, ctor 0x415c950, setParameter 0x415ca50, prepare 0x415ce10, process 0x415c150 in the
// stock app). Rate 0.1 x 100^v Hz moves a triangle phase p (-1..1) once every 64 frames; the right side's phase is
// p plus Offset (1 + 2 v, gliding) or, with Offset Type on, a second LFO at 25 x 16^v % of the rate. Each side's
// coefficients are e - 1 (and g e - 1 for the second of a pair) of e = exp(lo + span x shape(phase)), stepped linearly
// over the 64 frames; Depth sets lo and span by Model (ln(2 pi / rate) + 4.605 (c + ...)). Feedback v feeds back
// -0.9 v (2 - v) (Vibe, Ninety: x 0.6 - 0.1); Tron's 0.4 v (1 + v) through a DC trap at 750 / rate. Out = dry x in +
// wet x the last stage, wet (2 - Mix) Mix and dry 1 - Mix^2 gliding at 32 / rate of the way a frame (set a call).
namespace {
constexpr float phaser_den = 1e-8f;   // added to the input: the stock app's 0x7a1b348
constexpr float phaser_eps = 1e-6f;   // a glide shorter than this snaps
constexpr float ln100 = 4.605f;       // 0x40935c29 as the stock app writes it
} // namespace

void VintagePhaser::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    k = inv * 32.0f;
    if (k * 64.0f > 1.0f) k = 1.0f / 64.0f;
    for (unsigned n = 0; n < 7; ++n) set(n, value[n]);
    count = 1;
    phase = 0;
    phase_r = 0;
    a[1] = b[0] = b[1] = 0; // the left's first coefficient is kept, as the stock app keeps it
    a_step[0] = a_step[1] = b_step[0] = b_step[1] = 0;
    for (auto& side : s) for (float& v : side) v = 0;
    dc_coef = inv * 750.0f;
    fb = fb_to;
    fb2 = fb2_to;
    offset = offset_to;
    wet = (2.0f - value[6]) * value[6];
    dry = fma(-value[6], value[6], 1.0f);
}

void VintagePhaser::set(unsigned n, float v) {
    if (n >= 7) return;
    value[n] = v;
    switch (n) {
    case 0: {
        float hz = expf_(v * 4.6051702f) * 0.1f;
        step = (64.0f * hz) * (inv + inv);
        set(3, value[3]);
        break;
    }
    case 1: {
        float s0, s8 = 0, s9 = 0;
        switch (model) {
        case 0:
            s0 = fma(1.0f - v, v * 0.4f, v) * 0.287f;
            s9 = fma(v, 0.44f, s0);
            s8 = (s0 + 0.69f) * ln100;
            break;
        case 1:
            s8 = fma(v, 0.58f, 0.34f);
            s9 = fma(-(1.0f - v), 0.34f, s8);
            s8 = s8 * ln100;
            break;
        case 2:
            s9 = v * 0.82f;
            s8 = fma(v, 0.42f, 0.5f) * ln100;
            break;
        case 3:
            s0 = (2.0f - v) * (v * 0.14f);
            s9 = fma(v, 0.56f, s0);
            s8 = (s0 + 0.77f) * ln100;
            break;
        default: break;
        }
        shape = s9;
        span = s9 * ln100;
        lo = (logf_(inv * 6.2831855f) + s8) + ln100;
        break;
    }
    case 2:
        fb_to = (2.0f - v) * (v * -0.9f);
        fb2_to = (v + 1.0f) * (v * 0.4f);
        break;
    case 3:
        offset_to = fma(v, 2.0f, 1.0f);
        offset_step = (step * 0.01f) * (expf_(v * 2.7725887f) * 25.0f);
        break;
    case 4: {
        bool on = choice(v, 1) != 0;
        if (on != hz_offset) { hz_offset = on; set(3, value[3]); }
        break;
    }
    case 5:
        model = choice(v, 3);
        set(1, value[1]);
        break;
    default: break;
    }
}

// One side's frame. Vibe, Stone, Ninety (`tron` false): four stages, coefficients a, b, a, b, the fourth fed back;
// Tron: six stages of a, the sixth less its DC fed back.
namespace {
float phaser_side(float in, float* st, float a, float b, float fb, float fb2, float wet, float dry, float dc_coef, bool tron) {
    if (!tron) {
        float x = in + phaser_den;
        float y1 = fma(a, x, st[1]);
        float y2 = fma(b, y1, st[2]);
        st[1] = fma(-a, y1, x);
        float u = fma(fb, st[0], y2);
        st[2] = fma(-b, y2, y1);
        float y3 = fma(a, u, st[3]);
        float y4 = fma(b, y3, st[4]);
        st[3] = fma(-a, y3, u);
        st[4] = fma(-b, y4, y3);
        st[0] = y4;
        return fma(dry, x, y4 * wet);
    }
    float u = in + fma(fb2, st[0], phaser_den);
    float y[6];
    float x = u;
    for (unsigned k = 0; k < 6; ++k) {
        y[k] = fma(a, x, st[1 + k]);
        st[1 + k] = fma(-a, y[k], x);
        x = y[k];
    }
    float f = y[5] - st[7];
    st[7] = fma(f, dc_coef, st[7]);
    st[0] = f;
    return fma(dry, in, y[5] * wet);
}
// The LFO's shape at phase p: Vibe and Tron 0.3 x (1 - x) - x (Tron: Depth's share for 0.3) of x = |p|; Stone and
// Ninety (p^2 - 2) p^2.
float phaser_exp(int model, float p, float lo, float span, float c) {
    if (model == 0 || model == 3) {
        float x = std::fabs(p);
        return fma(fma(1.0f - x, x * c, -x), span, lo);
    }
    float q = p * p;
    return fma(q - 2.0f, q * span, lo);
}
} // namespace

void VintagePhaser::process(float* l, float* r, unsigned n, bool start, bool end) {
    const bool tron = model == 3;
    if (start) {
        auto glide = [&](float& cur, float target, float& st) {
            st = (target - cur) * k;
            if (std::fabs(st) < phaser_eps) { st = 0; cur = target; }
        };
        glide(wet, (2.0f - value[6]) * value[6], wet_step);
        glide(dry, fma(-value[6], value[6], 1.0f), dry_step);
        if (tron) glide(fb2, fb2_to, fb_step);
        else glide(fb, model == 1 ? fb_to : fma(fb_to, 0.6f, -0.1f), fb_step);
    }
    // the coefficients' second of a pair: g e - 1 (Vibe 0.03, Stone 1, Ninety 0.39)
    const float g = model == 0 ? 0.03f : model == 1 ? 1.0f : 0.39f;
    for (unsigned i = 0; i < n; ++i) {
        if (--count == 0) { // the LFO's step, every 64 frames
            count = 64;
            float p = phase + step;
            if (p > 1.0f) p -= 2.0f;
            phase = p;
            float pr;
            if (hz_offset) pr = phase_r + offset_step;
            else { offset = fma(step, offset_to - offset, offset); pr = offset + p; }
            if (pr > 1.0f) { float was; do { was = pr; pr -= 2.0f; } while (was > 3.0f); }
            phase_r = pr;
            const float c = tron ? shape : 0.3f;
            float e0 = expf_(phaser_exp(model, p, lo, span, c));
            float e1 = expf_(phaser_exp(model, pr, lo, span, c));
            a_step[0] = ((-1.0f - a[0]) + e0) * 0.015625f;
            a_step[1] = ((-1.0f - a[1]) + e1) * 0.015625f;
            if (!tron) {
                b_step[0] = 0.015625f * fma(g, e0, -1.0f - b[0]);
                b_step[1] = 0.015625f * fma(g, e1, -1.0f - b[1]);
            }
        }
        a[0] += a_step[0]; a[1] += a_step[1];
        if (!tron) { b[0] += b_step[0]; b[1] += b_step[1]; }
        l[i] = phaser_side(l[i], s[0], a[0], b[0], fb, fb2, wet, dry, dc_coef, tron);
        r[i] = phaser_side(r[i], s[1], a[1], b[1], fb, fb2, wet, dry, dc_coef, tron);
        wet += wet_step; dry += dry_step;
        if (tron) fb2 += fb_step; else fb += fb_step;
    }
    if (end) {
        if (tron) fb = fb_to;
        else { s[0][7] = 0; s[1][7] = 0; fb2 = fb2_to; }
    }
}

// Tube Drive (Air::H3M::TubeDrive, ctor 0x4157270, setParameter 0x41572f0, prepare 0x4157530, process 0x4156ee0 in the
// stock app). Drive d = v (v^2 + 0.5); Headroom h sets e = exp(2 - 4 h): drive gain 24 e (0.072 + 2 d h), output
// gain exp(4.6 (Output - 0.5)) x 0.27778 / e x (0.5 - log10(0.072 + d)) (below d 0.028: 0.15 / (0.072 + d));
// Saturation s the one-pole at w = exp(9.9 - 4.38 s) / rate (the stock app's w (2 pi + 17.7 w (w - 1))) and the
// second at that c (0.25 + 0.1599 c + c^2 (c^2 + 0.4452) - 0.862 c^3). Every value glides at 32 / rate of the way a
// frame, the steps set once a call.
namespace {
// The stock app's one-pole coefficient from a frequency in cycles a frame.
float one_pole(float w) { return fma(w - 1.0f, w * 17.7f, 6.2831855f) * w; }
} // namespace

void TubeDrive::prepare(float rate) {
    inv = 1.0f / rate;
    k = inv * 32.0f;
    if (k * 64.0f > 1.0f) k = 1.0f / 64.0f;
    dc_coef = inv * 250.0f;
    lp[0] = lp[1] = lp2[0] = lp2[1] = 0;
    dc[0] = dc[1] = -0.21891f;
    for (unsigned n = 0; n < 4; ++n) set(n, value[n]);
    c = c_to; c2 = c2_to; drive = drive_to; out = out_to;
}

void TubeDrive::set(unsigned n, float v) {
    if (n >= 4) return;
    value[n] = v;
    switch (n) {
    case 0: {
        float d = fma(v, v, 0.5f) * v;
        float base = d + 0.072f;
        float g = expf_((value[3] - 0.5f) * 4.6f) * post;
        g *= d < 0x1.cac088p-6f ? 0.15f / base : 0.5f - float(std::log10(double(base)));
        out_to = g;
        drive_to = pre * fma(value[1], d + d, 0.072f);
        break;
    }
    case 1: {
        float e = expf_(fma(-v, 4.0f, 2.0f));
        pre = e * 24.0f;
        post = 0x1.1c71dp-2f / e;
        set(0, value[0]);
        break;
    }
    case 2: {
        float w = one_pole(expf_(fma(-v, 4.38f, 9.9f)) * inv);
        float w2 = w * w;
        c_to = w;
        c2_to = fma(-w2, w * 0.862f, fma(w2, w2 + 0.4452f, fma(w, 0.1599f, 0.25f))) * w;
        break;
    }
    default: set(0, value[0]); break;
    }
}

void TubeDrive::process(float* l, float* r, unsigned n, bool start) {
    if (start) {
        auto glide = [&](float& cur, float target, float& st) {
            st = (target - cur) * k;
            if (std::fabs(st) < 1e-6f) { st = 0; cur = target; }
        };
        glide(drive, drive_to, drive_step);
        glide(out, out_to, out_step);
        glide(c, c_to, c_step);
        glide(c2, c2_to, c2_step);
    }
    auto side = [&](float in, unsigned ch) {
        float x = in + 1e-8f;
        lp[ch] = fma(x - lp[ch], c, lp[ch]);
        float y = fma(fma(x - lp[ch], 3.0f, x), drive, -0.22f);
        if (std::fabs(y) >= 2.0f) y = std::copysign(2.0f, y); // the stock app: bit 30 of the float set
        float y2 = y * y;
        y = fma(fma(y2, 0.002914f, -0.1025f), y2 * y, y);
        dc[ch] = fma(y - dc[ch], dc_coef, dc[ch]);
        y -= dc[ch];
        lp2[ch] = fma(fma(y, out, -lp2[ch]), c2, lp2[ch]);
        return fma(y, out, fma(-y, out, lp2[ch]) * 0.75f);
    };
    for (unsigned i = 0; i < n; ++i) {
        l[i] = side(l[i], 0);
        r[i] = side(r[i], 1);
        drive += drive_step; out += out_step; c += c_step; c2 += c2_step;
    }
}

// Amp Sim (Air::H3M::AmpSimulator, ctor 0x40b0b30, setParameter 0x40b0c20, prepare 0x40b11c0, process 0x40b03e0 in
// the stock app). Drive x and SoftClip s: d = (2 - s) s x, the stages' drive 0.25 + 16 d^2 (its gain after the
// second 1 under 4, else 16 / drive^2), their low pass at 4000 + 18000 (1 - d)^2 Hz; y = x (1 - s / 2): the soft
// clip q (1 - (y / 12) q^2) of q = the second stage x (0.5 + 8 y^2) within +-2 (+-10000 when y is 0.01 or less).
// TopBoost 8 v^2; Bias 0.1 + 0.9 v (gliding at a tenth of the others). Bass above 0.5: 4 v^2 - 1 of the lows under
// 150 Hz, else -1 under 20 + 1000 (0.5 - v)^2 Hz; Mid 4 v^2 - 1 at 250 x 16^MidFreq Hz; Treble a low pass at 2000 +
// 5000 v^2 Hz; Output 0.087 x exp((v - 0.5) 2.7726) x the cabinet's last value. The cabinet's twelve: a high pass at
// 20 + 1000 v^2 Hz (damping 2 - 1.8 v), a filter at 100 + 6000 v^2 Hz (2 - 1.8 v) whose band and high parts it adds
// at 8 v^2 - 2 each, two taps (1 - v)^2 x 10 ms and that x (1 - v) back at v - 0.5, a peak at 2000 + 18000 v^2 Hz
// (damping 1 - 0.8 v), and Output's factor. The 2-pole filters' coefficient from a = 1 - cos(2 pi f / rate) is
// sqrt(h^2 + 2 a) - h with h = a / 2 (the peak's: damping x a / 2). The values glide by 32 / rate of the way a
// frame, set once a call. The input-silent sleep is not made.
namespace {
constexpr float amp_cab[11][12] { // CabModel's twelve values for parameters 11-22, model by model (0x66998c0)
    {0.0f, 0.5f, 1.0f, 0.0f, 0.477f, 0.758f, 1.0f, 1.0f, 0.5f, 0.697f, 0.636f, 0.386f},
    {0.152f, 0.47f, 0.455f, 0.106f, 0.492f, 0.515f, 0.303f, 0.886f, 0.621f, 0.394f, 0.4f, 0.5f},
    {0.235f, 0.886f, 0.318f, 0.409f, 0.0f, 0.477f, 0.735f, 0.705f, 0.697f, 0.477f, 0.697f, 0.55f},
    {0.212f, 0.818f, 0.477f, 0.348f, 0.076f, 0.53f, 0.614f, 0.258f, 0.333f, 0.402f, 0.652f, 0.5f},
    {0.242f, 0.886f, 0.591f, 0.894f, 0.439f, 0.5f, 0.848f, 0.818f, 0.833f, 0.5f, 0.303f, 0.5f},
    {0.205f, 0.689f, 0.455f, 0.0f, 0.379f, 0.561f, 0.697f, 0.598f, 0.697f, 0.5f, 0.303f, 0.5f},
    {0.167f, 0.886f, 0.227f, 0.545f, 0.515f, 0.47f, 0.629f, 0.826f, 0.379f, 0.5f, 0.879f, 0.5f},
    {0.333f, 0.886f, 0.477f, 0.455f, 0.371f, 0.515f, 0.735f, 0.75f, 0.735f, 0.402f, 0.78f, 0.5f},
    {0.212f, 0.6f, 0.045f, 0.523f, 0.53f, 0.386f, 0.659f, 0.326f, 0.53f, 0.417f, 0.182f, 1.0f},
    {0.288f, 0.386f, 0.045f, 0.523f, 0.53f, 0.386f, 0.644f, 0.242f, 0.545f, 0.0f, 0.0f, 1.0f},
    {0.947f, 0.545f, 0.318f, 0.409f, 0.485f, 0.477f, 0.682f, 0.652f, 0.402f, 0.5f, 0.553f, 0.5f},
};
constexpr float twelfth = 0x1.5554fcp-4f; // 0.083333
constexpr float two_pi = 0x1.921fb6p+2f;
float amp_coef(float a, float h) { return std::sqrt(fma(h, h, a + a)) - h; }
} // namespace

void AmpSimulator::reserve(float r) {
    const std::size_t n = 2 * std::size_t(int(r * 0.01f) + 1);
    if (ring.size() < n) ring.assign(n, 0.0f);
}

void AmpSimulator::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    k = inv * 32.0f;
    for (Side& s : side) { s = Side {}; s.c0 = -0x1.f0b630p-1f; s.e0 = -0x1.f55476p-2f; }
    w60 = one_pole(inv * 60.0f);
    w5500 = one_pole(inv * 5500.0f);
    reserve(r);
    size = int(r * 0.01f) + 1;
    std::fill(ring.begin(), ring.begin() + 2 * size, 0.0f);
    w = 0;
    for (unsigned n = 0; n < 23; ++n) set(n, value[n]);
    bias = 0.1f;
    drive = drive_to;
    top = top_to;
    norm = drive > 4.0f ? 1.0f : 16.0f / (drive * drive);
    a = a_to;
    b = b_to;
    lp = lp_to;
    out = out_to;
    gliding = false;
}

void AmpSimulator::set(unsigned n, float v) {
    if (n >= 23) return;
    value[n] = v;
    switch (n) {
    case 0: case 1: {
        const float x = value[0], s = value[1];
        const float d = (2.0f - s) * (s * x), q = 1.0f - d;
        drive_to = fma(d * d, 16.0f, 0.25f);
        lp_to = one_pole(fma(q * q, 18000.0f, 4000.0f) * inv);
        const float y = x * fma(-s, 0.5f, 1.0f);
        hi = y > 0.01f ? 2.0f : 10000.0f;
        lo = 0.0f - hi;
        a_to = fma(y * y, 8.0f, 0.5f);
        b_to = y * twelfth;
        break;
    }
    case 2: top_to = v * v * 8.0f; break;
    case 3: bias_to = fma(v, 0x1.ccccccp-1f, 0.1f); break;
    case 4:
        if (v > 0.5f) { bass_gain = fma(v * v, 4.0f, -1.0f); bass_c = one_pole(150.0f * inv); }
        else { bass_gain = -1.0f; bass_c = one_pole(fma((0.5f - v) * (0.5f - v), 1000.0f, 20.0f) * inv); }
        break;
    case 5: mid_gain = fma(v * v, 4.0f, -1.0f); break;
    case 6: {
        const float c = 1.0f - float(std::cos(double((inv * two_pi) * (expf_(v * 0x1.62e430p+1f) * 250.0f))));
        mid_c = amp_coef(c, c * 0.5f);
        break;
    }
    case 7: {
        const float c = 1.0f - float(std::cos(double(fma(v * v, 5000.0f, 2000.0f) * two_pi * inv)));
        treble_c = amp_coef(c, c * 0.5f);
        break;
    }
    case 8: case 22: out_to = value[22] * 0x1.645a1cp-4f * expf_((value[8] - 0.5f) * 0x1.62e48ep+1f); break;
    case 9: {
        const int model = choice(v, 10);
        for (unsigned m = 11; m < 23; ++m) set(m, amp_cab[model][m - 11]);
        out = out_to;
        break;
    }
    case 10: stereo = choice(v, 1) != 0; break;
    case 11: hp_c = one_pole(fma(v * v, 1000.0f, 20.0f) * inv); break;
    case 12: hp_d = fma(-v, 0x1.ccccccp+0f, 2.0f); break;
    case 13: cab_c = one_pole(fma(v * v, 6000.0f, 100.0f) * inv); break;
    case 14: cab_d = fma(-v, 0x1.ccccccp+0f, 2.0f); break;
    case 15: cab_bp = fma(v * v, 8.0f, -2.0f); break;
    case 16: cab_hp = fma(v * v, 8.0f, -2.0f); break;
    case 17: case 18: {
        const float f = (1.0f - value[17]) * (1.0f - value[17]) * rate, t = f * 0.01f;
        tap1 = f > 150.0f ? int(t + 0.5f) : 1;
        const float u = (1.0f - value[18]) * t;
        tap2 = u > 1.5f ? int(u + 0.5f) : 1;
        break;
    }
    case 19: taps_gain = v - 0.5f; break;
    default: { // 20, 21
        peak_d = fma(-value[21], 0x1.99999ap-1f, 1.0f);
        const float c = 1.0f - float(std::cos(double((inv * two_pi) * fma(value[20] * value[20], 18000.0f, 2000.0f))));
        peak_c = amp_coef(c, (peak_d * 0.5f) * c);
        break;
    }
    }
    changed = true;
}

void AmpSimulator::process(float* l, float* r, unsigned n, bool start) {
    if (start) {
        gliding = false;
        drive_step = top_step = a_step = b_step = out_step = lp_step = 0;
        if (changed) {
            auto step = [this](float to, float& now, float& s) {
                s = (to - now) * k;
                if (std::fabs(s) < 0x1.0c6f7ap-20f) { s = 0; now = to; }
                else gliding = true;
            };
            step(drive_to, drive, drive_step);
            step(top_to, top, top_step);
            step(a_to, a, a_step);
            step(b_to, b, b_step);
            step(out_to, out, out_step);
            step(lp_to, lp, lp_step);
            changed = gliding;
        }
    }
    const float kb = k * 0.1f;
    int i4 = w + tap1, i5 = w + tap2;
    if (i4 >= size) i4 -= size;
    if (i5 >= size) i5 -= size;
    for (unsigned i = 0; i < n; ++i) {
        const float in[2] {l[i], stereo ? r[i] : l[i]};
        if (gliding) {
            drive += drive_step;
            top += top_step;
            norm = drive > 4.0f ? 1.0f : 16.0f / (drive * drive);
            out += out_step;
            a += a_step;
            b += b_step;
            lp += lp_step;
        }
        const float nb = norm * a;
        bias = fma(bias_to - bias, kb, bias);
        if (--w < 0) w = size - 1;
        if (--i4 < 0) i4 = size - 1;
        if (--i5 < 0) i5 = size - 1;
        float o[2];
        for (unsigned j = 0; j < 2; ++j) {
            Side& s = side[j];
            float u = fma(in[j] + in[j], drive, s.c0);
            u = fma(s.c0 + 2.0f, -bias, u);
            u = std::min(2.0f, std::max(-2.0f, u));
            float e = u - fma(u * u * u, twelfth, s.c0);
            s.c0 = fma(e, w60, s.c0);
            s.a80 = fma(e - s.a80, lp, s.a80);
            const float t = s.a80 - (s.b140 + s.b120);
            s.b120 = fma(t, w5500, s.b120);
            s.b140 = fma(s.b120, w5500, s.b140);
            u = fma(fma(s.b120, top, s.a80), drive, -0.5f);
            u = std::min(2.0f, std::max(-2.0f, u));
            e = u - fma(u * u * u, twelfth, s.e0);
            s.e0 = fma(e, w60, s.e0);
            s.aa0 = fma(e - s.aa0, lp, s.aa0);
            const float z = std::min(hi, std::max(lo, s.aa0 * nb));
            const float q = fma(-b, z * z, 1.0f);
            const float y0 = fma(q, z, 0x1.5798eep-27f);
            s.d100 = fma(fma(q, z, -s.d100), w60, s.d100);
            const float y = y0 - s.d100;
            s.bass = fma(y - s.bass, bass_c, s.bass);
            s.m1 = fma(y - (s.m1 + s.m2), mid_c, s.m1);
            s.m2 = fma(s.m1, mid_c, s.m2);
            float v = y - (s.t1 + s.t2);
            v = fma(s.bass, bass_gain, v);
            v = fma(s.m1, mid_gain, v);
            s.t1 = fma(v, treble_c, s.t1);
            s.t2 = fma(s.t1, treble_c, s.t2);
            const float h = fma(s.k1, -cab_d, s.t2 - s.k2);
            s.k1 = fma(h, cab_c, s.k1);
            s.k2 = fma(s.k1, cab_c, s.k2);
            ring[2 * std::size_t(w) + j] = h;
            float x = fma(s.k1, cab_bp, h * cab_hp) + s.t2;
            x = fma(ring[2 * std::size_t(i4) + j] + ring[2 * std::size_t(i5) + j], taps_gain, x);
            const float p = fma(s.p1, -peak_d, (s.last - s.p2) + x);
            s.p1 = fma(p, peak_c, s.p1);
            s.p2 = fma(s.p1, peak_c, s.p2);
            s.last = x;
            const float hp = fma(s.h1, -hp_d, s.p2 - s.h2);
            s.h1 = fma(hp, hp_c, s.h1);
            s.h2 = fma(s.h1, hp_c, s.h2);
            o[j] = hp * out;
        }
        l[i] = o[0];
        r[i] = o[1];
    }
}

// Ensemble (Air::H3M::Ensemble, ctor 0x40e6e70, setParameter 0x40e6f00, prepare 0x40e7070, process 0x40e6670 in the
// stock app). Rate: 1 + 1.98 (v - 0.5) Hz below 0.5, 1 + (v - 0.5)(1.98 + 64.08 (v - 0.5)^2) above; Depth and Delay
// 24 v^2 ms; Shimmer 0.1 v; Width 1.5 v; Mix m: dry 1 - m^2, the line's input 0.3 m - 0.15 m^2. The line (int(0.05
// rate) + 1 frames, written downwards) takes both sides' sum x that gain + 0.2 x the heads' sum. Every 64 frames the
// LFO's triangle phase p (-1..1) moves by 128 Hz / rate; head n aims at Delay x (1, 0.9, 1.1) + Depth x (c_n + Shimmer
// (1 + sin(k_n pi q)) + q (1 - |q|)) frames back (c 0.45, 0.4, 0.35; k 5, 6, 7; q = p, p moved by 0.64, by 1.27, kept
// in -1..1), its speed set to reach it in 64 frames (held there when more than 64 away); each head reads between two
// frames. Depth, Delay and Shimmer glide by 320 / rate of the way a step; Width, dry and the line's gain at 32 / rate a
// frame (set a call).
void Ensemble::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    k = inv * 32.0f;
    if (k * 64.0f > 1.0f) k = 1.0f / 64.0f;
    last = int(r * 0.05f) - 1;
    if (line.size() < std::size_t(last) + 2) line.resize(std::size_t(last) + 2);
    std::fill(line.begin(), line.end(), 0.0f);
    count = 1;
    at = 0;
    for (int& v : read) v = 100;
    frac[0] = frac[1] = frac[2] = 0;
    phase = 0;
    for (unsigned n = 0; n < 6; ++n) set(n, value[n]);
    dry = dry_to;
    wet = 0;
    depth = depth_to; delay = delay_to; shimmer = shimmer_to; width = width_to;
}

void Ensemble::set(unsigned n, float v) {
    if (n >= 6) return;
    value[n] = v;
    switch (n) {
    case 0: {
        float x = v - 0.5f;
        float hz = v < 0.5f ? fma(x, 1.98f, 1.0f) : fma(fma(64.08f, x * x, 1.98f), x, 1.0f);
        step = inv * 128.0f * hz;
        break;
    }
    case 1: depth_to = rate * 0.001f * (24.0f * (v * v)); break;
    case 2: delay_to = fma(rate, 24.0f * (v * v), 1.0f) * 0.001f; break;
    case 3: shimmer_to = v * 0.1f; break;
    case 4: width_to = v * 1.5f; break;
    default: {
        float m2 = v * v;
        dry_to = 1.0f - m2;
        wet_to = fma(v, 0.3f, -(m2 * 0.15f));
        break;
    }
    }
}

void Ensemble::process(float* l, float* r, unsigned n, bool start) {
    if (start) {
        auto glide = [&](float& cur, float target, float& st) {
            st = (target - cur) * k;
            if (std::fabs(st) < 1e-6f) { st = 0; cur = target; }
        };
        glide(width, width_to, width_step);
        glide(dry, dry_to, dry_step);
        glide(wet, wet_to, wet_step);
    }
    const int size = last + 1;
    // a head's speed for the next 64 frames toward `want` frames back (held when more than 64 away)
    auto aim = [&](unsigned h, float want, float mod) {
        int d = read[h] - at;
        if (d < 0) d += size;
        float x = ((want - frac[h]) + mod) - float(d);
        inc[h] = x > 64.0f ? 0.0f : fma(x, 0.015625f, -1.0f);
    };
    for (unsigned i = 0; i < n; ++i) {
        dry += dry_step; wet += wet_step; width += width_step;
        if (--count == 0) {
            count = 64;
            float p = phase + step;
            const float g = k * 10.0f;
            if (p > 1.0f) p -= 2.0f;
            phase = p;
            shimmer = fma(shimmer_to - shimmer, g, shimmer);
            depth = fma(depth_to - depth, g, depth);
            delay = fma(delay_to - delay, g, delay);
            auto mod = [&](float q, float c, float kpi) {
                float s = float(std::sin(double(q * kpi))) + 1.0f;
                return fma(1.0f - std::fabs(q), q, fma(shimmer, s, c)) * depth;
            };
            aim(0, delay, mod(p, 0.45f, 15.707964f));
            float q2 = p > 0.36f ? p - 1.36f : p + 0.64f;
            aim(1, delay * 0.9f, mod(q2, 0.4f, 18.849556f));
            float q3 = p > -0.27f ? p - 0.73f : p + 1.27f;
            aim(2, delay * 1.1f, mod(q3, 0.35f, 21.99115f));
        }
        float tap[3];
        for (unsigned h = 0; h < 3; ++h) {
            const float a = line[std::size_t(read[h])], b = line[std::size_t(read[h]) + 1];
            if (h < 2) tap[h] = fma(b - a, frac[h], a);
            else { const float t = (b - a) * frac[h]; tap[h] = a + t; } // the third unfused, as the stock app's
            float f = frac[h] + inc[h];
            while (f < 0.0f) { f += 1.0f; if (--read[h] < 0) read[h] = last; }
            frac[h] = f;
        }
        const float d12 = tap[0] - tap[1];
        const float sum = (tap[2] + tap[0]) + tap[1];
        const float xl = l[i], xr = r[i];
        l[i] = fma(dry, xl, fma(width, d12, sum));
        r[i] = fma(dry, xr, fma(-width, d12, sum));
        if (--at < 0) { at = last; line[std::size_t(last) + 1] = line[0]; }
        line[std::size_t(at)] = fma(wet, xl + xr, fma(sum, 0.2f, 1e-8f));
    }
}

// Noise Gate (Air::H3M::NoiseGate, ctor 0x4108880, setParameter 0x4108900, prepare 0x4108b80, process 0x41081c0 in the
// stock app), its Denoise Filter off. Threshold -120 + 120 v dB opens the gate; while open (and for Hold, 1000 v ms
// after) the threshold is 6 dB lower. Open: the gain rises by 1 / (Attack's frames) a frame (Attack 0.01 x 100000^v
// ms; one frame or less: at once); closed: x exp(-1000 ln 10 / (Release x rate)) a frame (Release 3000^v ms: -20 dB a
// Release); never under Depth (-120 v dB) or over 1. Both sides x the gain.
void NoiseGate::prepare(float r) {
    rate = r;
    for (unsigned n = 0; n < 7; ++n) set(n, value[n]);
    thr = close;
    count = 0;
    gain = 1;
}

void NoiseGate::set(unsigned n, float v) {
    if (n >= 7) return;
    value[n] = v;
    switch (n) {
    case 0: {
        float db = fma(120.0f, v, -120.0f);
        open = expf_(db * 0.05f * 2.3025851f);
        close = expf_((db - 6.0f) * 0.05f * 2.3025851f);
        break;
    }
    case 1: {
        float f = expf_(v * 11.512925f) * 0.01f * rate;
        attack = f >= 999.99994f ? 999.99994f / f : 1.0f;
        break;
    }
    case 2: hold = int(double(std::floor(rate * 0.001f * fma(1000.0f, v, 0.0f))) + 0.5); break;
    case 3: {
        float f = expf_(v * 8.0063677f) * rate;
        release = f * 0.001f > 0.0f ? expf_(-2302.585f / f) : 0.0f;
        break;
    }
    case 4: floor = expf_(fma(-120.0f, v, 0.0f) * 0x1.d791c6p-4f); break;
    default: break;
    }
}

void NoiseGate::process(float* l, float* r, unsigned n) {
    for (unsigned i = 0; i < n; ++i) {
        const float level = (std::fabs(r[i]) + std::fabs(l[i])) * 0.5f;
        int w = thr < level ? hold : count;
        if (w < 0) { gain *= release; thr = open; }
        else { gain += attack; thr = close; }
        count = w - 1;
        if (floor > gain) gain = floor;
        if (gain > 1.0f) gain = 1.0f;
        l[i] = gain * l[i];
        r[i] = r[i] * gain;
    }
}

// Transient (Air::H3M::Transient, ctor 0x4155df0, setParameter 0x4155e84, prepare 0x41565b0, process 0x41554d0 in
// the stock app). Its high passes are the stock app's 2-pole filter (type 6, the third state its output; as
// StereoReverb's low cut) at 2000 HPFilterCutoff Hz: g = w - (w^2)(0.0416 w), w = pi f (0.65 in place of the cube from
// f 0.7958 on), Q 1.5 (above g 0.75: 1.5 - 1.25 min(g - 0.75, 1), g at most 1.95 - 0.8 Q). The sustain detector's
// filter takes that cutoff too, its Q 1.5 (1 - f2)^3 (3.2 - 2.2 (1 - f2)) of f2 = 2000 SustainHPFilterCutoff Hz.
// The stock app prepares the part twice, so its filters' coefficients are the type-6 ones (a single prepare computes
// them as type 1 and plays a different sound). Attack (A): 5 |v - 0.5|, lowering under 0.5; AttackLength: the attack
// envelopes' one-poles 1 - exp(-exp(12 a) / rate), a = 0.57 - 0.14 v (fast) and 0.46 - 0.16 v (slow); FastEnv,
// SlowEnv and Smooth the same of 1 - v (under 0.001: 1); Output 100^(v - 0.5); Curve 0.1 + 0.9 v: a ratio above 2
// rises by that slope (the attack's by 1 when lowering). A frame: the gain at a hit 1 + A (fast / slow - 1), the
// tail's 1 + |10 (Sustain - 0.5)| (slow / fast - 1), each inverted when lowering, Sustain gliding by 32 / rate of the
// way a frame (its step set a call, 1e-6 snap) and Output's gain likewise a frame.
void Transient::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    k = inv * 32.0f;
    if (k * 64.0f > 1.0f) k = 1.0f / 64.0f;
    for (unsigned n = 0; n < 11; ++n) set(n, value[n]);
    for (auto& st : hp) for (float& v : st.s) v = 0;
    for (auto& st : sh) for (float& v : st.s) v = 0;
    sus = sus_to;
    sus_step = 0;
    hold[0] = hold[1] = 1.0f;
    senv[0] = senv[1] = 1e-8f;
    env[0] = env[1] = 1e-8f;
    out = out_to;
}

namespace {
// The stock app's 2-pole filter's g at f cycles a frame (setParameter's type-6 path)
float tr_g(float f) {
    const float w = f * 0x1.921fb6p+1f;
    return w - (f < 0x1.976fc8p-1f ? (w * w) * (w * 0x1.54c986p-5f) : 0.65f);
}
float tr_env(float v, float inv) { // the one-pole of 1 - v (FastEnv, SlowEnv, Smooth), under 0.001: 1
    if (v < 0.001f) return 1.0f;
    return 1.0f - expf_(-(inv * expf_((1.0f - v) * 12.0f)));
}
// One stage; its output is its third state. The first stage of a side runs ((s0 - s1) - q s2) + x; the second (`half`)
// fma(x, 1/2, s0 - s1) - q s2.
float tr_stage(Transient::Stage& st, float x, float g, float q, float k, bool half) {
    float* s = st.s;
    float t = s[0] - s[1];
    if (half) { t = fma(x, 0.5f, t); t = fma(-s[2], q, t); s[0] = fma(x, 0.5f, 1e-8f); }
    else { t = fma(-q, s[2], t); t = t + x; s[0] = x + 1e-8f; }
    s[2] = fma(g, t, s[2]);
    s[3] = fma(t - s[3], k, s[3]);
    s[1] = fma(g, s[2], s[1]);
    return s[3];
}
} // namespace

void Transient::set(unsigned n, float v) {
    if (n >= 11) return;
    value[n] = v;
    switch (n) {
    case 0: lower = v < 0.5f; amount = std::fabs((v - 0.5f) * 5.0f); break;
    case 1:
        a_fast = 1.0f - expf_(-inv * expf_(fma(-v, 0.14f, 0.57f) * 12.0f));
        a_slow = 1.0f - expf_(-inv * expf_(fma(-v, 0.16f, 0x1.d70a3cp-2f) * 12.0f));
        break;
    case 2: sus_to = v; break;
    case 3: out_to = expf_((v - 0.5f) * 0x1.26bb1ap+2f); break;
    case 4: limit = v > 0.5f; break;
    case 5: s_fast = tr_env(v, inv); break;
    case 6: s_slow = tr_env(v, inv); break;
    case 7: smooth = tr_env(v, inv); break;
    case 8: {
        cutoff = (v * 2000.0f) / rate;
        float g = tr_g(cutoff), q = 1.5f;
        if (g > 0.75f) {
            q = fma(std::fmin(g - 0.75f, 1.0f), -1.25f, 1.5f);
            const float most = fma(-q, 0.8f, 1.95f);
            if (g > most) g = most;
        }
        g1 = g; q1 = q; k1 = 1.9f - std::fmin(g, 1.0f);
        break;
    }
    case 9: slope = fma(v, 0.9f, 0.1f); break;
    default: { // the sustain detector's filter: HPFilterCutoff's cutoff, its Q from this value
        float g = tr_g(cutoff);
        const float f = std::fmax(std::fmin((v * 2000.0f) / rate, 1.0f), 0.0f);
        const float a = 1.0f - f;
        // (the stock app reads the filter's states when a^3 (3.2 - 2.2 a) is under 0.1333, f above 0.5: not at the
        // rates it runs, not made)
        float q = ((a * fma(a, -2.2f, 3.2f)) * (a * a)) * 1.5f;
        const float q8 = q * 0.8f;
        if (g > 1.95f - q8) {
            const float t = std::fmin((g - 1.95f) + q8, 1.0f);
            q = fma(t, 0.25f - q, q);
            const float most = fma(-q, 0.8f, 1.95f);
            if (g > most) g = most;
        }
        g2 = g; q2 = q; k2 = 1.9f - std::fmin(g, 1.0f);
        break;
    }
    }
}

void Transient::process(float* l, float* r, unsigned n, bool start) {
    if (start) {
        sus_step = (sus_to - sus) * k;
        if (std::fabs(sus_step) < 1e-6f) { sus_step = 0; sus = sus_to; }
    }
    for (unsigned i = 0; i < n; ++i) {
        const float xl = l[i], xr = r[i];
        const float yl = tr_stage(hp[1], tr_stage(hp[0], xl, g1, q1, k1, false), g1, q1, k1, true);
        const float yr = tr_stage(hp[3], tr_stage(hp[2], xr, g1, q1, k1, false), g1, q1, k1, true);
        const float zl = tr_stage(sh[0], xl, g2, q2, k2, false);
        const float zr = tr_stage(sh[1], xr, g2, q2, k2, false);
        const float a = std::fmax(std::fabs(yl * 0.5f) + 1e-8f, std::fabs(yr * 0.5f));
        const float b = std::fmax(std::fabs(zr), std::fabs(zl) + 1e-8f);
        hold[0] = hold[0] < a ? a : fma(a - hold[0], smooth, hold[0]);
        hold[1] = hold[1] < b ? b : fma(b - hold[1], smooth, hold[1]);
        env[0] = fma(hold[0] - env[0], a_fast, env[0]);
        env[1] = fma(hold[0] - env[1], a_slow, env[1]);
        senv[0] = fma(hold[1] - senv[0], s_fast, senv[0]);
        senv[1] = fma(hold[1] - senv[1], s_slow, senv[1]);
        sus = sus + sus_step;
        float ga = 1.0f, gs = 1.0f;
        if (env[1] < env[0]) { // a hit
            float x = env[0] / env[1];
            if (x > 2.0f) x = fma(x - 2.0f, lower ? 1.0f : slope, 2.0f);
            ga = fma(x - 1.0f, amount, 1.0f);
        }
        if (senv[1] > senv[0]) { // a tail
            float x = senv[1] / senv[0];
            if (x > 2.0f) x = fma(x - 2.0f, slope, 2.0f);
            gs = fma(x - 1.0f, std::fabs((sus - 0.5f) * 10.0f), 1.0f);
        }
        if (lower) ga = 1.0f / ga;
        if (sus < 0.5f) gs = 1.0f / gs;
        out = fma(out_to - out, k, out);
        const float g = out * (gs * ga);
        float ol = g * xl, orr = g * xr;
        if (limit) {
            if (std::fabs(ol) > 1.0f) ol = std::copysign(1.0f, ol);
            if (std::fabs(orr) > 1.0f) orr = std::copysign(1.0f, orr);
        }
        l[i] = ol;
        r[i] = orr;
    }
}

// Pumper (Air::H3M::Pumper, ctor 0x4123570, setParameter 0x41238f0, prepare 0x4123ae0, process 0x41230a0, the host's
// position change 0x4123450 in the stock app). Depth: the gain falls to (1 - v)^2; Attack 10 / ((v + 0.01) rate) of
// the way a frame, the gain from where it was down on 0.01^way; Hold 2 / ((v^2 + 0.001) rate) a frame at 1 % of the
// way back; Release 1 / ((v^2 + 0.01) rate) a frame, up on exp(-4.6 (1 - way)^shape) (Release Shape 100^v), worked out
// 20 frames ahead and stepped between. When its count runs out the part reads the position (beats, at the call's start
// plus the frames since at the tempo) and counts to the next multiple of 1 / Speed beats (Speed 0.25, 0.5, 0.75, 1,
// 1.5, 2, 3, 4, 6, 8 or 12 a beat) plus Shift's 100 (2 v - 1)|2 v - 1| ms; a pump starts there when more than 0.1 /
// Speed beats passed since the last. The part starts counting 22050 frames (its ctor's) and as after a pump long ago.
void Pumper::prepare(float r) {
    rate = r;
    tempo(bpm);
    state = 3; phase = 1; elapsed = 10000000; count = 22050;
    least = 1; from = to = t = 0;
    for (unsigned n = 0; n < 7; ++n) set(n, value[n]);
    gain = 1;
    base = depth;
    span = 1.0f - depth;
}

void Pumper::tempo(double b) {
    bpm = b;
    fpb = float(double(rate) * 60.0 / b);
    bpf = b / 60.0 / double(rate);
}

void Pumper::set(unsigned n, float v) {
    if (n >= 7) return;
    value[n] = v;
    switch (n) {
    case 0: depth = (1.0f - v) * (1.0f - v); break;
    case 1: inc[0] = 10.0f / ((v + 0.01f) * rate); break;
    case 2: inc[1] = 2.0f / (fma(v, v, 0.001f) * rate); break;
    case 3: inc[2] = 1.0f / (fma(v, v, 0.01f) * rate); break;
    case 4: shape = expf_(v * 4.6051702f); break;
    case 5: { const float x = 2.0f * v - 1.0f; shift = (x * std::fabs(x)) * 100.0f; break; }
    default: {
        static constexpr float speeds[11] {0.25f, 0.5f, 0.75f, 1, 1.5f, 2, 3, 4, 6, 8, 12};
        speed = speeds[choice(v, 10)];
        break;
    }
    }
}

int64_t Pumper::until(double pos, unsigned i) const {
    float p = float(pos) + float(double(i) * bpf);
    while (p < 0.0f) p += 4.0f; // the bar's beats
    float beats = 0;
    if (p >= 1e-6f) { const float per = 1.0f / speed; beats = per - std::fmod(p, per); }
    const int64_t c = int64_t((shift * rate) * 0.001f) + int64_t(beats * fpb);
    return c > 0 ? c : 1;
}

void Pumper::jump(double pos) {
    elapsed = 1000000;
    count = until(pos, 0);
}

void Pumper::process(float* l, float* r, unsigned n, double pos, unsigned first) {
    constexpr float down = -0x1.af8e82p-4f * 0x1.5dab66p+5f, up = -0x1.af8e8ap-4f;
    for (unsigned i = 0; i < n; ++i) {
        bool pump = false;
        if (count == 0) {
            count = until(pos, first + i);
            pump = double(elapsed) * bpf > double(0.1f / speed);
        }
        float s13 = 1, g = span;
        if (pump) { // from the gain now down to Depth's
            state = 0; elapsed = 0; base = depth; phase = 0;
            span = base <= gain ? gain - base : 0.0f;
            s13 = std::fmin(expf_(down * phase), least);
            g = span * s13;
        } else if (state == 0) {
            s13 = std::fmin(expf_(down * phase), least);
            g = span * s13;
        } else if (state == 1) {
            s13 = 0x1.47ae14p-7f;
            g = span * s13;
        } else if (state == 2) {
            s13 = to;
            if (t < 1.0f) {
                s13 = fma(t, to, (1.0f - t) * from);
                t = t + 0.05f;
            } else {
                from = to;
                float x = fma(inc[2], 20.0f, phase);
                x = x <= 1.0f ? 1.0f - x : 0.0f;
                to = expf_((float(std::pow(double(x), double(shape))) * 0x1.5dab66p+5f) * up);
                t = 0.05f;
            }
            g = span * s13;
        }
        g = g + base;
        least = s13;
        gain = g;
        l[i] = l[i] * g;
        r[i] = g * r[i];
        if (phase < 1.0f) phase = (state < 3 ? inc[state] : 0.0f) + phase;
        else if (state == 0) { state = 1; phase = 0; span = 1.0f - gain; }
        else if (state == 1) { state = 2; phase = 0; from = to = 0x1.47adfcp-7f; t = 1; span = 1.0f - base; }
        else { state = 3; phase = 0; span = 1.0f - base; }
        --count;
        ++elapsed;
    }
}

// Limiter (Air::H3M::Maximizer, ctor 0x40fd5c0, setParameter 0x40fd790, prepare 0x40fdf80, process 0x40fcb00 in the
// stock app; AirLimiter's ctor sends it 'limt' (0x40fda00): the limiter mode, Gain's type -12 .. 36 dB and Ceiling's
// -24 .. 0 dB). Gain 10^(G / 20); Ceiling 10^((C - 0.1) / 20); Release 1 - exp(-exp(4.5 (1 - v)) / rate) a frame;
// LookAhead under 0.1 reads 8 frames back and holds the peak over the call (its other values not made); Knee off;
// LF Mono under 0.01 splits the side at 1 Hz (two one-poles; its other values not made). Gain and Ceiling glide by
// 32 / rate of the way a frame, set once a call. The read place moves to the write place's 8 frames back every 1000
// frames, crossfaded by 0.001 a frame. The meters, the RMS windows and the input-silent sleep are not made.
void Maximizer::reserve(float rate) {
    const std::size_t n = std::size_t(int(rate * 0x1.6872b0p-6f) + 64);
    if (bl.size() < n) { bl.assign(n, 0.0f); br.assign(n, 0.0f); }
}

void Maximizer::prepare(float rate) {
    inv = 1.0f / rate;
    k = inv * 32.0f;
    reserve(rate);
    size = int(rate * 0x1.6872b0p-6f) + 64; // the stock app's 64-frame calls
    std::fill(bl.begin(), bl.begin() + size, 0.0f);
    std::fill(br.begin(), br.begin() + size, 0.0f);
    w = 0;
    cur = 1;
    fade = 0;
    lp[0] = lp[1] = 0;
    fall = 1.0f - expf_(inv * -0x1.15f10ap+12f);
    for (unsigned n = 0; n < 6; ++n) set(n, value[n]);
    rel = release;
    gain = gain_to;
    ceil = ceil_to;
    from = to = ahead;
}

void Maximizer::set(unsigned n, float v) {
    if (n >= 6) return;
    value[n] = v;
    switch (n) {
    case 0: gain_to = expf_(fma(48.0f, v, -12.0f) * 0.05f * 0x1.26bb1cp+1f); break;
    case 1: ceil_to = expf_((fma(24.0f, v, -24.0f) - 0.1f) * 0.05f * 0x1.26bb1cp+1f); break;
    case 3: release = 1.0f - expf_(-(inv * expf_((1.0f - v) * 4.5f))); break;
    case 5: lf = one_pole(1.0f * inv); break;
    default: break; // LookAhead and Knee: as at 0
    }
}

void Maximizer::process(float* l, float* r, unsigned n, bool start) {
    if (start) {
        gain_step = (gain_to - gain) * k;
        if (std::fabs(gain_step) < 0x1.0c6f7ap-20f) { gain_step = 0; gain = gain_to; }
        ceil_step = (ceil_to - ceil) * k;
        if (std::fabs(ceil_step) < 0x1.0c6f7ap-20f) { ceil_step = 0; ceil = ceil_to; }
    }
    constexpr float tiny = 0x1.5798eep-27f;
    for (unsigned i = 0; i < n; ++i) {
        gain += gain_step;
        const float a = gain * l[i], b = gain * r[i];
        const float sum = a + b, side = a - b;
        lp[0] = fma(lf, (tiny - lp[0]) + side, lp[0]);
        const float low = lp[0] + lp[1];
        const float rr = fma(b, 2.0f, low), d = side - low;
        lp[1] = fma(lf, d, lp[1]);
        bl[std::size_t(w)] = (sum + d) * 0.5f;
        br[std::size_t(w)] = rr * 0.5f;
        if (--w < 0) w += size;
    }
    float hold = 0;
    for (unsigned i = n; i-- > 0;) {
        if (++w == size) w = 0;
        hold = fma(fall, tiny - hold, hold);
        hold = std::fmax(std::fmax(std::fabs(br[std::size_t(w)]), std::fabs(bl[std::size_t(w)])), hold);
        env[i] = hold;
    }
    for (unsigned i = 0; i < n; ++i) {
        if (--w < 0) w += size;
        const float e = env[i];
        const float t = e > 1.0f ? 1.0f / e : 1.0f;
        if (cur > t) { rel = release; cur = t; }
        else cur = fma(rel, t - cur, cur);
        ceil += ceil_step;
        const float g = ceil * cur;
        const float l0 = bl[std::size_t(from)], r0 = br[std::size_t(from)];
        l[i] = fma(bl[std::size_t(to)] - l0, fade, l0) * g;
        r[i] = fma(fade, br[std::size_t(to)] - r0, r0) * g;
        if (--to < 0) to += size;
        if (--from < 0) from += size;
        const float f = fade;
        fade = f + 0x1.0624dep-10f;
        if (!(f < 0x1.ff7ceep-1f)) {
            from = to;
            to = w + ahead;
            if (to >= size) to -= size;
            fade = f - 0x1.ff7ceep-1f;
        }
    }
}

// Soft Clipper (Air::H3M::SoftClipper, ctor 0x4126c90, setParameter 0x4127f20, prepare 0x4128150, process 0x41279e0,
// its curve 0x41274d0 in the stock app). Drive 1 x 10000^v % (x 0.01), Curve tanh(2 |x|) / |x|, sin(pi x / 2) / x or
// (2 - |x|) |x| / x within +-1 (1 / |x| past it) with the knee 0.5, 2 / pi or 1 (1 / knee at 0), Post Level v^2, Mix
// (wet 2 v up to 0.5, dry 1 - 2 (v - 0.5) above), Out Level 4 v^2. Out = Post x Mix x limiter x (x Drive through the
// curve, x knee x max(1, Drive / knee) / Drive) + dry, x Out Level. The limiter at a peak over 1: 1 / peak at once,
// back up by w(1.25 / rate) a frame (w the one-pole coefficient); True Peak adds the peak 0.00104976 past the larger
// of the last two steps. Release Mode (off in Knob FX) lets each side's curve gain rise by w(250 / (Release ms x
// rate)) a frame, Release 0.1 + 99.9 v^2 ms. Stereo Link (off in Knob FX) takes the smaller gain on both sides.
// Gains glide by 32 / rate of the way a frame (steps set a call, 1e-6 snap).
namespace {
constexpr float clip_eps = 1e-6f;
float clip_gain(float x, int curve, float knee) {
    if (x == 0.0f) return 1.0f / knee;
    if (curve == 0) { float a = std::fabs(x); return float(std::tanh(double(a + a))) / a; }
    if (x > 1.0f) return 1.0f / x;
    if (x < -1.0f) return -1.0f / x;
    if (curve == 1) return float(std::sin(double(x * 0x1.921fb6p+0f))) / x;
    return (x > 0.0f ? (2.0f - x) * x : (x + 2.0f) * x) / x;
}
} // namespace

void SoftClipper::prepare(float rate) {
    inv = 1.0f / rate;
    k = inv * 32.0f;
    if (k * 64.0f > 1.0f) k = 1.0f / 64.0f;
    for (unsigned n = 0; n < 10; ++n) set(n, value[n]);
    post = post_to; wet = wet_to; dry = dry_to; drive = drive_to; out = out_to;
    gain[0] = gain[1] = 1.0f;
    limit = 1.0f;
    last[0] = last[1] = before[0] = before[1] = 0.0f;
    attack = one_pole(1.25f * inv);
}

void SoftClipper::set(unsigned n, float v) {
    if (n >= 10) return;
    value[n] = v;
    switch (n) {
    case 0: drive_to = expf_(v * 0x1.26bb1cp+3f) * 0x1.47ae14p-7f; break;
    case 1:
        curve = choice(v, 2);
        knee = curve == 0 ? 0.5f : curve == 1 ? 0x1.45f306p-1f : 1.0f;
        break;
    case 2: post_to = v * v; break;
    case 3:
        if (v > 0.5f) { wet_to = 1.0f; dry_to = fma(0.5f - v, 2.0f, 1.0f); }
        else { wet_to = v + v; dry_to = 1.0f; }
        break;
    case 4: out_to = v * v * 4.0f; break;
    case 6: link = v > 0.5f; break;
    case 7: release_mode = v > 0.5f; break;
    case 8: release = one_pole(0x1.f3fffep+7f / fma(99.9f, v * v, 0.1f) * inv); break;
    case 9: true_peak = v > 0.5f; break;
    default: break; // 5: ADAA, not made
    }
}

void SoftClipper::process(float* l, float* r, unsigned n, bool start) {
    if (start) {
        auto step = [&](float to, float& now) {
            float s = (to - now) * k;
            if (!(std::fabs(s) >= clip_eps)) { s = 0; now = to; }
            return s;
        };
        wet_step = step(wet_to, wet);
        dry_step = step(dry_to, dry);
        drive_step = step(drive_to, drive);
        out_step = step(out_to, out);
        post_step = step(post_to, post);
    }
    for (unsigned i = 0; i < n; ++i) {
        post += post_step;
        out += out_step;
        drive += drive_step;
        wet += wet_step;
        dry += dry_step;
        const float ratio = drive > knee ? drive / knee : 1.0f;
        const float x0 = l[i], x1 = r[i];
        float g0 = clip_gain(drive * x0, curve, knee), g1 = clip_gain(drive * x1, curve, knee);
        if (release_mode) {
            if (!(gain[0] > g0)) g0 = fma(release, g0 - gain[0], gain[0]);
            if (!(gain[1] > g1)) g1 = fma(release, g1 - gain[1], gain[1]);
        }
        gain[0] = g0; gain[1] = g1;
        if (link) gain[0] = gain[1] = g0 = g1 = std::fmin(g0, g1);
        const float scale = knee * ratio;
        const float y0 = x0 * scale * g0, y1 = x1 * scale * g1;
        float p0 = std::fabs(y0), p1 = std::fabs(y1);
        if (true_peak) {
            float d0 = std::fabs(y0 - before[0]) >= std::fabs(y0 - last[0]) ? y0 - before[0] : y0 - last[0];
            float d1 = std::fabs(y1 - before[1]) >= std::fabs(y1 - last[1]) ? y1 - before[1] : y1 - last[1];
            p0 = std::fmax(p0, std::fabs(fma(0x1.133034p-10f, d0, y0)));
            p1 = std::fmax(p1, std::fabs(fma(0x1.133034p-10f, d1, y1)));
        }
        const float peak = std::fmax(p1, p0);
        before[0] = last[0]; before[1] = last[1];
        last[0] = y0; last[1] = y1;
        float g = limit;
        if (peak > 1.0f) {
            float to = 1.0f / peak;
            g = to >= g ? fma(1.0f - g, attack, g) : to;
        }
        limit = fma(1.0f - g, attack, g);
        const float w = post * wet * limit;
        l[i] = out * fma(y0, w, x0 * dry);
        r[i] = out * fma(y1, w, x1 * dry);
    }
}

// BP Filter (Air::H3M::SaturationFilter, ctor 0x4126040, setParameter 0x41263a0, prepare 0x41265d0, process 0x41256a0
// in the stock app; its filter 0x4237460 with set rate 0x42371f0, cutoff 0x4236030, resonance 0x4236150, per call
// 0x4236700 and 0x42361c0, a frame 0x4236420), as Knob FX sets it. Cutoff 55 x (20000 / 55)^v Hz: g = 1.95 f / rate
// (4e-6 under 2.05e-6, 0.99 above 0.5077), followed at 0.05 a frame; Resonance r = 0.8 v: q = (2 - r) r. Each frame
// h = g (3.1416 - 1.16 g^2) / 2, the input x 0.0625 (1 + q) less 0.85 x 1.1 q x the fed-back fourth stage (DC
// trapped at 20 Hz) x ((1 - g)^4 4.5 + (1 - (1 - g)^4)(1.8 - 1.2 g)), soft-clipped ((|u + 0.5| + 0.2 - |u - 0.7|) / 2,
// y (1 + (0.3 - y) y)), through four stages s += h (in - s) as the stock part writes them; out 4.15 x (4 x (2 s2 - 4
// s3 + 2 s4) + a 600 Hz high pass of a bias term gliding from 0 to -0.2 by 1e-4 a frame through c (12 - c^2) 0.015,
// c = |b + 1| - |b - 1|). Each side on its own. Distortion Gain, Output Gain and the other types are not made.
namespace {
// the stock filter's one-pole pair for hz: (k + 1) / 2 or (1 - k) / 2 and k = (cos - sin) / (cos + sin) of pi f / 2
void sat_pair(float x, bool high, float& a, float& b) {
    const double d = double(x);
    if (d < 0.0002) { a = high ? 0x1.4958p-12f : 0x1.ffd6d4p-1f; b = 0x1.ffadaap-1f; }
    else if (d > 0.999) { a = high ? 0x1.ff327p-1f : 0x1.9b1ep-10f; b = -0x1.fe64e2p-1f; }
    else {
        const float v = x * 0x1.921fb6p+0f;
        const float sn = float(std::sin(double(v))), cs = float(std::cos(double(v)));
        b = (cs - sn) / (cs + sn);
        a = high ? (1.0f - b) * 0.5f : (b + 1.0f) * 0.5f;
    }
}
} // namespace

void SaturationFilter::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    for (unsigned n = 0; n < 7; ++n) set(n, value[n]);
    {   // 20 Hz: the fed-back stage's DC trap (0x42370b0)
        const float x = inv * 20.0f;
        if (double(x) < 0.0002) { a4 = 0x1.ffd6d4p-1f; a8 = 0x1.ffadaap-1f; }
        else {
            const float v = x * 0x1.921fb6p+0f;
            const float sn = float(std::sin(double(v))), cs = float(std::cos(double(v)));
            a8 = (cs - sn) / (cs + sn);
            a4 = (a8 + 1.0f) * 0.5f;
        }
    }
    for (auto& c : ch) c = Channel {};
    state = 4;
    fade = 1.0f;
    fade_step = 0;
    started = false;
}

void SaturationFilter::set(unsigned n, float v) {
    if (n >= 7) return;
    value[n] = v;
    if (n == 4) {
        const float f = inv * (expf_(v * 0x1.795a98p+2f) * 55.0f);
        const float x = float(std::cbrt(double((f * f) * f)));
        g_to = x < 0x1.135184p-19f ? 0x1.0c6f7ap-18f : x <= 0x1.03f03ep-1f ? x * 0x1.f33334p+0f : 0x1.fae148p-1f;
    } else if (n == 5) {
        const float r = std::fmax(std::fmin(v, 1.0f), 0.0f) * 0x1.99999ap-1f;
        q = (2.0f - r) * r;
        q11 = q * 0x1.19999ap+0f;
    } else if (n == 6) {
        gain = v;
    }
}

float SaturationFilter::tick(Channel& c, float x) const {
    float b = c.bias, b2 = c.bias2;
    if (c.gliding) {
        b = fma(-0x1.99999ap-3f - b, 0x1.a36e2ep-14f, b);
        b2 = fma(0.0f - b2, 0x1.a36e2ep-14f, b2);
        c.bias = b; c.bias2 = b2;
        if (std::fabs(b - -0x1.99999ap-3f) < 0x1.4f8b58p-17f && std::fabs(b2 - 0.0f) < 0x1.4f8b58p-17f) {
            b = -0x1.99999ap-3f; b2 = 0.0f; c.bias = b; c.bias2 = b2; c.gliding = false;
        }
    }
    const float g = fma(g_to, 0x1.99999ap-5f, c.cut * 0x1.e66666p-1f);
    const float one = 1.0f - g;
    const float k27 = fma(g, -0x1.333334p+0f, 0x1.ccccccp+0f);
    const float g2 = g * g;
    float p = one * one;
    const float a26 = one * 4.5f;
    const float c19 = fma(-g2, 0x1.28f5c2p+0f, 0x1.921ff2p+1f);
    p = p * p;
    c.cut = g;
    const float k9 = q11 * c.fb;
    const float h2 = g * c19;
    float s1 = (1.0f - p) * k27;
    s1 = fma(a26, p, s1);
    const float h = h2 * 0.5f;
    const float m = 1.0f - h2;
    s1 = s1 * 0x1.b33334p-1f;
    const float fbk = c.fb * a8;
    s1 = s1 * k9;
    const float u = fma(c2c, x, -s1);
    float hp = c.hp1 * c0;
    const float y = ((std::fabs(u + 0.5f) + 0x1.99999ap-3f) - std::fabs(u - 0x1.666666p-1f)) * 0.5f;
    const float sat = fma(0x1.333334p-2f - y, y, 1.0f) * y;
    const float t1 = fma(h, sat, c.s[0]);
    const float t2 = fma(h, t1, c.s[1]);
    float o = t1 * 0.0f;                     // the taps of type 5: 0, 0, 2, -4, 2
    const float n0 = fma(h, sat, m * t1);
    o = fma(0.0f, sat, o);
    const float t3 = fma(h, t2, c.s[2]);
    const float n1 = fma(h, t1, m * t2);
    o = fma(2.0f, t2, o);
    const float t4 = fma(h, t3, c.s[3]);
    o = fma(-4.0f, t3, o);
    const float n2 = fma(h, t2, m * t3);
    const float n3 = fma(h, t3, m * t4);
    const float d27 = t4 - c.fb_prev;
    o = fma(2.0f, t4, o);
    c.s[0] = n0; c.s[1] = n1; c.s[2] = n2; c.s[3] = n3;
    c.fb_prev = t4;
    const float v26 = o + c.mix_prev;
    hp = fma(v26, bc, hp);
    c.fb = fma(d27, a4, fbk);
    c.hp1 = hp;
    c.mix_prev = o;
    const float b22 = fma(hp, c34, b2);
    float s1b = std::fabs(hp * c48);
    const float d8m = c.d8 * d0;
    c.count += c5c;
    const float v = b + b22;
    const float k = std::fabs(v + 1.0f) - std::fabs(v - 1.0f);
    s1b = fma(fma(-k, k, 12.0f), k * 0x1.eb851ep-7f, s1b);
    const float dd = s1b - c.d4;
    c.d4 = s1b;
    const float hp2 = fma(dd, cc, d8m);
    const float out = fma(c30, o, hp2);
    c.d8 = hp2;
    if (c.count >= 0.5f) { c.held = out; c.count -= 1.0f; }
    return fma(c40, out, c.held * c44) * 0x1.09999ap+2f;
}

void SaturationFilter::process(float* l, float* r, unsigned n, bool start) {
    if (start) {
        if (state == 4) { state = 5; fade = 0; fade_step = 0x1.0aaaacp+5f / rate; }
        for (auto& c : ch) {
            if (!started) { // the stock filter's first call: Saturation Type 5's bias, its 600 Hz and 1400 Hz pairs
                if (std::fabs(c.bias) > 1.0f) { c.bias = -0x1.99999ap-3f; c.bias2 = 0; }
                sat_pair(inv * 600.0f, false, cc, d0);
                sat_pair(inv * 1400.0f, true, bc, c0);
                c.gliding = true;
            }
            for (float* st : {&c.s[0], &c.s[1], &c.s[2], &c.s[3], &c.fb_prev, &c.fb, &c.hp1, &c.d8})
                if (std::fabs(*st) < 0x1.2725dep-60f) *st = 0;
        }
        started = true;
        const float d = value[3] < 0 ? 0 : value[3] > 1 ? 1 : value[3];
        c2c = ((q + 1.0f) * (d + 1.0f)) * 0.0625f;
        c30 = fma(-d, 2.5f, 4.0f);
        c34 = d * d * 100.0f;
        c40 = 1; c44 = 0; c48 = 0; c5c = 0;
    }
    for (unsigned i = 0; i < n; ++i) {
        fade += fade_step;
        if (fade > 1.0f && state == 5) { state = 0; fade = 1.0f; fade_step = 0; }
        const float w = fade * gain;
        l[i] = w * tick(ch[0], l[i]);
        r[i] = w * tick(ch[1], r[i]);
    }
}

// Delay (Air::H3M::FinalDelay, ctor 0x40eaf00, setParameter 0x40eb260, prepare 0x40eb6e0, process 0x40e9fb0, tempo
// change 0x40eada0, its peaking filter 0x4242c70 and 0x4243be0 in the stock app). Times in samples of the interleaved
// line (two a frame): Sync's note values are a list of 20 from 1/32 to 8/4 (`notes`, in eighths), else 1 + 3999 v^2
// as rate / 2000 a unit (2 s at most); the line holds 4 s. L/R Ratio away from 0.5 shortens one side to 0.5 .. 1 of the
// time and feeds both sides from the longer; at 0.5 the heads read across (L from R, R from L one frame later).
namespace {
constexpr float notes[20] {0.25f, 0x1.555556p-2f, 0.375f, 0.5f, 0x1.555556p-1f, 0.75f, 1.0f, 0x1.555556p+0f, 1.5f, 2.0f,
                           0x1.555556p+1f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f, 10.0f, 12.0f, 16.0f};
int twice(float t) { return 2 * int(t); }
} // namespace

void FinalDelay::reserve(float r) { line.reserve(std::size_t(2 * int(r * 4.0f))); }

void FinalDelay::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    k = inv * 32.0f;
    if (k * 64.0f > 1.0f) k = 1.0f / 64.0f;
    {
        const double per_frame = bpm * 0x1.1111111111111p-6 / double(rate);
        frames_per_beat = per_frame == 0 ? 0 : 1.0 / per_frame;
    }
    hp[0] = hp[1] = lp[0] = lp[1] = 0;
    len = twice(r * 4.0f);
    line.assign(std::size_t(len), 0.0f);
    at = 0;
    for (unsigned n = 0; n < 10; ++n) set(n, value[n]);
    time_new[0] = time[0] = time_to[0];
    time_new[1] = time[1] = time_to[1];
    wet = wet_to;
    dry = dry_to;
    seen = 0;
    fb = fb_value * fb_scale;
    width = width_to;
    changes = 0;
    pos = fade = 0;
    for (unsigned n = 0; n < 10; ++n) set(n, value[n]);
    pos = 0;
    level = 0;
    time[0] = time_new[0];
    time[1] = time_new[1];
    attack = 1.0f - expf_(inv * -0x1.f3fffep+10f);
    release = 1.0f - expf_(inv * -10.0f);
    design(true);
}

// Frames a beat as the stock app's H3 settings keep it (beats a frame, bpm / 60 / rate, inverted).
void FinalDelay::tempo(double b) {
    bpm = b;
    const double per_frame = bpm * 0x1.1111111111111p-6 / double(rate);
    frames_per_beat = per_frame == 0 ? 0 : 1.0 / per_frame;
    if (sync) times(); // the stock app's tempo change: the times again, the side gains as they were
}

// The heads' times (0x40eafc0), a change counted for the process to crossfade to.
void FinalDelay::times() {
    float t;
    int w;
    if (sync) {
        t = float(frames_per_beat) * 0.5f * notes[choice(value[0], 19)];
        w = twice(t);
        if (len != 0) while (len < w) { t *= 0.5f; w = twice(t); }
    } else {
        t = rate * 0.0005f * fma(3999.0f, value[0] * value[0], 1.0f);
        w = twice(t);
    }
    const float ratio = value[2];
    int a, b;
    if (ratio < 0.495f) { b = w - 1; a = twice(t * fma(ratio, 0x1.0295fap+0f, 0.5f)); }
    else if (ratio <= 0.505f) { b = w - 1; a = w; }
    else { b = twice(t * fma(-(ratio - 1.0f), 0x1.0295fap+0f, 0.5f)) - 1; a = w; }
    time_to[0] = ratio_on ? a : b;
    time_to[1] = b;
    ++changes;
}

// The sides' gains at a ratio: the shorter side's echoes lowered by its share of Width x (1 - Feedback).
void FinalDelay::gains() {
    if (!ratio_on) { side_gain[0] = side_gain[1] = 1.0f; return; }
    const float q = float(time_to[0]) / float(time_to[1]), s = (1.0f - fb_value) * value[8];
    if (q < 1.0f) { side_gain[0] = 1.0f; side_gain[1] = fma(-(1.0f / q - 1.0f), s, 1.0f); }
    else { side_gain[1] = 1.0f; side_gain[0] = fma(-(q - 1.0f), s, 1.0f); }
}

// The peaking filter at peak_hz, Q 0.8 and gain sqrt(peak_a) (RBJ's), gliding at w(10 / rate) a frame.
void FinalDelay::design(bool reset) {
    const float a = std::sqrt(peak_a), i = 1.0f / rate;
    const float x = peak_hz * i * 6.2831855f;
    const float sn = float(std::sin(double(x))), cs = float(std::cos(double(x)));
    bq_k = one_pole(i * 10.0f);
    const float alpha = sn * 0.5f / 0.8f, d = alpha / a;
    const float e = 1.0f / (d + 1.0f), c = cs * e;
    bq_to[0] = fma(a, alpha, 1.0f) * e;
    bq_to[1] = -2.0f * c;
    bq_to[2] = fma(-a, alpha, 1.0f) * e;
    bq_to[3] = c * -2.0f;
    bq_to[4] = (1.0f - d) * e;
    if (reset) {
        for (float& v : z) v = 0;
        for (unsigned n = 0; n < 5; ++n) bq[n] = bq_to[n];
    }
}

void FinalDelay::set(unsigned n, float v) {
    if (n >= 10) return;
    value[n] = v;
    switch (n) {
    case 0: times(); gains(); break;
    case 1: sync = v > 0.5f; set(0, value[0]); break;
    case 2: ratio_on = std::fabs(v - 0.5f) > 0.01f; set(0, value[0]); break;
    case 3: fb_value = v; gains(); break;
    case 4: lp_c = one_pole(expf_(v * 2.9957323f) * 1000.0f * inv); break;
    case 5:
        peak_a = fma(v * v, 3.0f, 1.0f);
        design(false);
        fb_scale = std::sqrt(1.0f / peak_a);
        fb_scale *= std::sqrt(fb_scale);
        break;
    case 6: peak_hz = expf_(v * 4.6051702f) * 100.0f; design(false); break;
    case 7: hp_c = one_pole(expf_(v * 3.9120231f) * 20.0f * inv); break;
    case 8: width_to = (1.0f - v) * 0.5f; gains(); break;
    default:
        if (v <= 0.5f) { wet_to = (v + v) * (v + v); dry_to = 1.0f; }
        else { const float d = fma(0.5f - v, 2.0f, 1.0f); wet_to = 1.0f; dry_to = d * d; }
        break;
    }
}

void FinalDelay::process(float* l, float* r, unsigned n, bool start, bool end) {
    auto step = [&](float to, float& now) {
        float s = (to - now) * k;
        if (std::fabs(s) < 1e-6f) { s = 0; now = to; }
        return s;
    };
    if (start) {
        changing = changes != seen || pos != 0;
        width_step = step(width_to, width);
        dry_step = step(dry_to, dry);
        wet_step = step(wet_to, wet);
        fb_step = step(fb_value * fb_scale, fb);
        fade_step = step(1.0f, fade);
        ratio_now = ratio_on;
        pos_step = k;
        if (changing) {
            if (fma(64.0f, k, pos) > 1.0f) pos_step = (1.0f - pos) / 64.0f;
            if (pos == 0) { time_new[0] = time_to[0]; time_new[1] = time_to[1]; seen = changes; }
        }
    }
    const int cross = ratio_now ? 0 : 1; // at a ratio of 0.5 the right head reads a sample on: the left side
    auto back = [&](int d) { int i = at - d; return i < 0 ? i + len : i; };
    for (unsigned f = 0; f < n; ++f) {
        float yl, yr;
        const float x0 = l[f], x1 = r[f];
        if (changing) {
            pos += pos_step;
            const float ol = line[std::size_t(back(time[0]))], orr = line[std::size_t(back(time[1] - cross))];
            const float nl = line[std::size_t(back(time_new[0]))], nr = line[std::size_t(back(time_new[1] - cross))];
            lp[0] = fma(lp_c, fma(pos, nl - ol, ol) - lp[0], lp[0]);
            lp[1] = fma(lp_c, (orr - lp[1]) + (nr - orr) * pos, lp[1]);
        } else {
            const float ol = line[std::size_t(back(time[0]))], orr = line[std::size_t(back(time[1] - cross))];
            lp[0] = fma(lp_c, ol - lp[0], lp[0]);
            lp[1] = fma(lp_c, orr - lp[1], lp[1]);
        }
        {   // the peaking filter (0x4243be0): its coefficients glide a step, then direct form II on each side
            for (unsigned c = 0; c < 5; ++c) bq[c] = fma(bq_to[c] - bq[c], bq_k, bq[c]);
            const float wl = lp[0] - fma(z[0], bq[3], z[1] * bq[4]);
            yl = fma(wl, bq[0], fma(z[0], bq[1], bq[2] * z[1]));
            const float wr = lp[1] - fma(bq[3], z[2], z[3] * bq[4]);
            yr = fma(wr, bq[0], fma(z[2], bq[1], z[3] * bq[2]));
            z[1] = z[0]; z[0] = wl; z[3] = z[2]; z[2] = wr;
        }
        const float lvl = std::fmax(std::fabs(yl) + 0.01f, std::fabs(yr));
        level = lvl > level ? fma(attack, lvl - level, level) : fma(release, 0.69f - level, level);
        if (level > 0.7f) { const float g = 0.7f / level; yl *= g; yr *= g; }
        fade += fade_step;
        float wl, wr;
        if (ratio_now) { // both sides fed from the longer head
            const float a = time[1] >= time[0] ? yr : yl;
            const float b = time_new[0] <= time_new[1] ? yr : yl;
            const float sel = changing ? fma(pos, b - a, a) : a;
            wl = fma(fb, sel, x0);
            wr = fma(fb, sel, x1);
        } else {
            wl = fma(fb, yl, x0);
            wr = fma(fb, yr, x1);
        }
        line[std::size_t(at)] = fma(fade, wl, 1e-8f);
        line[std::size_t(at) + 1] = fma(fade, wr, 1e-8f);
        at += 2;
        if (at == len) at = 0;
        width += width_step;
        fb += fb_step;
        wet += wet_step;
        dry += dry_step;
        const float d = yl - yr;
        const float sl = fma(-width, d, yl), sr = fma(width, d, yr);
        hp[0] = fma(hp_c, sl - hp[0], hp[0]);
        hp[1] = fma(hp_c, sr - hp[1], hp[1]);
        const float hl = sl - hp[0], hr = sr - hp[1];
        if (ratio_now) {
            l[f] = fma(dry, x0, hl * side_gain[0] * wet);
            r[f] = fma(dry, x1, side_gain[1] * wet * hr);
        } else {
            l[f] = fma(dry, x0, wet * hl);
            r[f] = fma(dry, x1, hr * wet);
        }
    }
    if (end && changing && pos > 0x1.fae148p-1f) { time[0] = time_new[0]; time[1] = time_new[1]; pos = 0; }
}

// Spring Reverb (Air::H3M::SpringReverb, ctor 0x41304e0, setParameter 0x4130710, prepare 0x4130a00, process 0x412f9e0
// in the stock app). Lines: one of 0.65 s (the input, the pre-delay and four nested all-passes at 0.29 s and on, their
// lengths 0.275 x 0.72^n of the 0.2 s lines), four of 0.2 s read at 1, 0.72, 0.72^2, 0.72^3 of their length (the
// last two through one-poles at 2500 Hz) and at 0.05 x 0.72^3 for the sides. The spring's impulse response
// (stock_spring_ir.inc, from the stock binary) runs on every third frame (sixth above 64 kHz) between two 11 kHz low
// passes of two all-pass sections each (0.1489, 0.6017 and their 2.2978, 3.2034 terms).
namespace {
#include "melodee/engine/stock_spring_ir.inc"
int wrap(int x, int size) { return x >= size ? x - size : x; }
} // namespace

void SpringReverb::Section::start(float cycles) {
    for (double& v : s) v = 0;
    s[7] = -0x1.777a5d003b333p-26; s[8] = -0x1.af62fbb18bb1ep-25; s[9] = -0x1.30f27bb2fec68p-3;
    s[10] = -0x1.2cb3983a1aee2p-24; s[11] = -0x1.341205bc01a3ap-1; s[12] = double(-1e-10f);
    const double d = double(cycles);
    if (d < 0x1.a36e2eb1c432dp-12 || d > 0x1.ff7ced916872bp-1) return; // not reached at 44.1 to 192 kHz
    const double x = d * double(0x1.921fb6p+0f);
    const double sn = std::sin(x), cs = std::cos(x);
    const double a = (cs - sn) / (cs + sn), a2 = a * a;
    const double n1 = 1.0 / std::fma(a2, 0x1.30f27bb2fec57p-3, 1.0), n2 = 1.0 / std::fma(a2, 0x1.341205bc01a37p-1, 1.0);
    s[7] = a;
    s[8] = a * 0x1.261e4f765fd8bp+1 * n1;
    s[9] = -(n1 * (a2 + 0x1.30f27bb2fec57p-3));
    s[10] = a * 0x1.9a0902de00d1cp+1 * n2;
    s[11] = -(n2 * (a2 + 0x1.341205bc01a37p-1));
}

double SpringReverb::Section::tick(double in) {
    const double x = std::fma(in, 0.5, s[12]);
    double t1 = std::fma(s[4] - s[0], s[10], s[1]);
    t1 = std::fma(s[5] - x, s[11], t1);
    double t0 = std::fma(s[2] - s[0], s[8], s[1]);
    t0 = std::fma(s[3] - x, s[9], t0);
    const double u = std::fma(s[7], s[6] - t1, s[4]);
    s[5] = s[4]; s[4] = t1; s[3] = s[2]; s[2] = t0; s[1] = s[0]; s[0] = x; s[6] = u;
    return t0 + u;
}

void SpringReverb::reserve(float r) {
    a.reserve(std::size_t(int(r * 0.65f) + 1));
    for (auto& v : b) v.reserve(std::size_t(int(r * 0.2f) + 1));
    hist.reserve(1000);
}

void SpringReverb::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    k = inv * 32.0f;
    if (k * 64.0f > 1.0f) k = 1.0f / 64.0f;
    a_size = int(r * 0.65f) + 1;
    a_at = 0;
    a.assign(std::size_t(a_size), 0.0f);
    b_size = int(r * 0.2f) + 1;
    b_at = 0;
    for (auto& v : b) v.assign(std::size_t(b_size), 0.0f);
    lp = 0;
    for (float& t : tap) t = 0;
    tap_c = one_pole(inv * 2500.0f);
    post.start(inv * 11000.0f);
    aa.start(inv * 11000.0f);
    fir_out = 0;
    hist.assign(1000, 0.0f);
    dec = 1;
    hist_at = 1;
    dec_n = 3;
    for (float x = r; x > 64000.0f;) { const float was = x; dec_n += dec_n; x *= 0.5f; if (!(was > 128000.0f)) break; }
    if (r > 46000.0f) { ir = spring_ir_48k; taps = 266; } else { ir = spring_ir_44k; taps = 244; }
    for (unsigned n = 0; n < 6; ++n) set(n, value[n]);
    lc = lc_to; lc_gain = lc_gain_to;
    wet = wet_to; dry = dry_to; width = width_to; rt = rt_to; diff_a = diff_a_to; diff_b = diff_b_to;
    pending = false;
    duck = 0;
    b_len = float(b_size - 1);
    predelay = int(rate * 0.001f * (250.0f * (value[0] * value[0])));
}

void SpringReverb::set(unsigned n, float v) {
    if (n >= 6) return;
    const float was = value[n];
    value[n] = v;
    switch (n) {
    case 0: // a new pre-delay: the reverb fades out, takes it, and comes back after 0.1 s
        if (std::fabs(v - was) > 0.001f) { pending = true; duck = int(rate * 0.1f); }
        break;
    case 1: rt_to = fma(v, 0.4f, 0.5f); set(3, value[3]); break;
    case 2:
        lc_to = one_pole(fma(v * v, 1000.0f, 100.0f) * inv);
        lc_gain_to = fma((1.0f - v) * (1.0f - v), 4.0f, -1.0f);
        break;
    case 3: {
        diff_a_to = v * 0.5f;
        const float c = fma(value[1], 0.15f, 0.25f);
        diff_b_to = v * c + c;
        break;
    }
    case 4: width_to = (1.0f - v) * 0.5f; set(5, value[5]); break;
    default: {
        dry_to = 1.0f - v * v;
        wet_to = fma(-value[4], 0.07f, 0.4f) * (v <= 0.5f ? v * v : v * 0.5f);
        break;
    }
    }
}

void SpringReverb::process(float* l, float* r, unsigned n, bool start) {
    auto step = [&](float to, float& now) {
        float s = (to - now) * k;
        if (std::fabs(s) < 1e-6f) { s = 0; now = to; }
        return s;
    };
    if (start) {
        if (pending && wet < 1e-4f) { // faded out: the new pre-delay
            pending = false;
            b_len = float(b_size - 1);
            predelay = int(rate * 0.001f * (250.0f * (value[0] * value[0])));
        }
        if (duck > 0) duck -= 64;
        off_38 = int(rate * 0.038f);
        off_ap = int(rate * 0.29f);
        float t = b_len * 0.275f;
        off[0] = int(t);
        for (unsigned i = 1; i < 4; ++i) { t *= 0.72f; off[i] = int(t); }
        diff_a_step = step(diff_a_to, diff_a);
        diff_b_step = step(diff_b_to, diff_b);
        rt_step = step(rt_to, rt);
        lc_step = step(lc_to, lc);
        lc_gain_step = step(lc_gain_to, lc_gain);
        float u = b_len;
        off_b[0] = int(u);
        u *= 0.72f; off_b[1] = int(u);
        u *= 0.72f; off_b[2] = int(u);
        u *= 0.72f; off_b[3] = int(u);
        off_b[4] = int(u * 0.05f);
        width_step = step(width_to, width);
        dry_step = step(dry_to, dry);
        wet_step = step(pending || duck > 0 ? 0.0f : wet_to, wet);
    }
    for (unsigned f = 0; f < n; ++f) {
        const float x0 = l[f], x1 = r[f];
        const int w = a_at;
        a[std::size_t(w)] = (x0 + x1) + 1e-8f;
        a_at = w == 0 ? a_size - 1 : w - 1;
        const int pd = wrap(w + predelay, a_size);
        const double in = double(fma(a[std::size_t(wrap(pd + off_38, a_size))], 0.5f, a[std::size_t(pd)]));
        const double low = aa.tick(in);
        if (--dec == 0) { // the spring's response, at a third of the rate (as summed in the stock app's four lanes)
            dec = dec_n;
            hist_at = hist_at == 0 ? 999 : hist_at - 1;
            hist[std::size_t(hist_at)] = float(low);
            const int first = std::min(1000 - hist_at, taps);
            auto sum = [&](const float* t, const float* h, int count, float acc, bool table_first) {
                int j = 0;
                if (count > 3) {
                    float lane[4] {};
                    for (; j + 4 <= count; j += 4)
                        for (int q = 0; q < 4; ++q) lane[q] = fma(t[j + q], h[j + q], lane[q]);
                    acc = table_first ? (lane[0] + lane[1]) + (lane[2] + lane[3]) : acc + ((lane[0] + lane[1]) + (lane[2] + lane[3]));
                }
                for (; j < count; ++j) acc = table_first ? fma(t[j], h[j], acc) : fma(h[j], t[j], acc);
                return acc;
            };
            float acc = sum(ir, &hist[std::size_t(hist_at)], first, 0.0f, true);
            if (first < taps) acc = sum(ir + first, hist.data(), taps - first, acc, false);
            fir_out = acc;
        }
        float x = float(post.tick(double(fir_out)));
        {   // the low shelf: Low Cut's one-pole, its part taken out (above) or added (below 0.5)
            const float c = lc, g = lc_gain;
            lc += lc_step;
            lc_gain += lc_gain_step;
            const float d = x - lp;
            const float y = 1e-8f + x;
            lp = fma(c, d, lp);
            x = fma(g, lp, y);
        }
        int p[5];
        p[0] = wrap(w + off_ap, a_size);
        for (unsigned i = 0; i < 4; ++i) p[i + 1] = wrap(p[i] + off[i], a_size);
        float v = x;
        for (unsigned i = 0; i < 4; ++i) { // nested all-passes: each writes where the one before read
            const float c = i < 2 ? diff_a : diff_b;
            const float next = fma(-c, v, a[std::size_t(p[i + 1])]);
            a[std::size_t(p[i])] = fma(c, next, v);
            v = next;
        }
        rt += rt_step;
        diff_a += diff_a_step;
        diff_b += diff_b_step;
        b_at = b_at == 0 ? b_size - 1 : b_at - 1;
        const float y = fma(rt, ((tap[0] + tap[1]) + tap[2]) + tap[3], v);
        for (unsigned i = 0; i < 4; ++i) b[i][std::size_t(b_at)] = fma(y, 0.5f, -(rt * tap[i]));
        auto at = [&](unsigned i, int d) { return b[i][std::size_t(wrap(b_at + d, b_size))]; };
        tap[0] = at(0, off_b[0]);
        const float side0 = at(0, off_b[4]);
        tap[1] = at(1, off_b[1]);
        const float side1 = at(1, off_b[4]);
        tap[2] = fma(tap_c, at(2, off_b[2]) - tap[2], tap[2]);
        tap[3] = fma(tap_c, at(3, off_b[3]) - tap[3], tap[3]);
        width += width_step;
        wet += wet_step;
        dry += dry_step;
        const float d = side1 - side0;
        const float sl = fma(width, d, x + side0), sr = fma(-width, d, x + side1);
        l[f] = fma(dry, x0, wet * sl);
        r[f] = fma(dry, x1, sr * wet);
    }
}

// Diff Delay (Air::H3M::DiffusorDelayMKII, ctor 0x40d02c0, setParameter 0x40d0550, its times 0x40d0370, prepare
// 0x40d0850, process 0x40cfc20, tempo change 0x40d04c0 in the stock app). Sync's 17 note lengths are frames a beat over
// a list (0x669a740: 16 .. 0.25, plain note values but for the binary's rounding of 4/3, 2/3 and 1/3); free Delay 1 +
// 999 v^2 ms; the time halved while 1.5 x it passes the line; Diffusion d spreads the heads by rate x d^2 x 0.04 and
// sets the all-passes' lengths at 0.4 x d^2 x the shorter head x 0.3747, 0.2823, 0.7309, 1.
namespace {
constexpr float diff_notes[17] {16.0f, 8.0f, 6.0f, 0x1.555556p+2f, 4.0f, 3.0f, 0x1.555556p+1f, 2.0f, 1.5f, 0x1.5555p+0f, 1.0f,
                                0.75f, 0x1.5556p-1f, 0.5f, 0.375f, 0x1.55553ep-2f, 0.25f};
} // namespace

void DiffusorDelay::reserve(float r) { line.reserve(std::size_t(int(r * 0x1.828f5cp+0f) + 100)); }

void DiffusorDelay::tempo(double b) {
    bpm = b;
    const double per_frame = bpm * 0x1.1111111111111p-6 / double(rate);
    beat = 1.0f / float(per_frame); // the stock app's tempo call: 1 / (beats a frame)
    if (size > 0) times();          // not yet prepared: prepare() takes the tempo
}

void DiffusorDelay::times() {
    float t;
    if (sync) t = beat / diff_notes[choice(value[1], 16)];
    else t = rate * 0.001f * fma(999.0f, value[1] * value[1], 1.0f);
    const float last = float(size - 1);
    while (t * 1.5f > last) t *= 0.5f;
    const int a = int(t), b = int(rate * spread_to * 0.04f);
    const int l = a + b, r = a - b >= 0 ? a - b : a;
    if (l != time_to[0] || r != time_to[1]) ++changes;
    time_to[0] = l;
    time_to[1] = r;
}

void DiffusorDelay::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    {
        const double per_frame = bpm * 0x1.1111111111111p-6 / double(rate);
        beat = float(1.0 / per_frame); // the settings' frames a beat
    }
    k = inv * 32.0f;
    if (k * 64.0f > 1.0f) k = 1.0f / 64.0f;
    size = int(r * 0x1.828f5cp+0f);
    line.assign(std::size_t(size + 100), 0.0f);
    for (unsigned n = 0; n < 9; ++n) set(n, value[n]);
    at = 0;
    damp = 0;
    lc[0] = lc[1] = 0;
    changes = seen = 0;
    fading_in = fading_out = false;
    fade = 0;
    spread = spread_to;
    time[0] = time_to[0];
    time[1] = time_to[1];
    pan[0] = pan_to[0];
    pan[1] = pan_to[1];
}

void DiffusorDelay::set(unsigned n, float v) {
    if (n >= 9) return;
    value[n] = v;
    switch (n) {
    case 1: times(); break;
    case 2: fb = v * 0x1.fd70a4p-1f; break;
    case 3:
        damp_c = 1.0f;
        if (v < 0x1.f5c29p-1f) damp_c = 1.0f - expf_(-(fma(v * v, v * 95000.0f, 5000.0f) * inv));
        break;
    case 4: {
        const float was = spread_to;
        spread_to = v * v;
        times();
        if (spread_to != was) ++changes;
        break;
    }
    case 5: sync = v >= 0.5f; times(); break;
    case 6: lc_c = one_pole(expf_(v * 3.9120231f) * 20.0f * inv); break;
    case 7:
        if (v > 0.5f) { pan_to[1] = 1.0f; pan_to[0] = fma(0.5f - v, 2.0f, 1.0f); }
        else { pan_to[0] = 1.0f; pan_to[1] = v + v; }
        break;
    case 8: width = v; break;
    default: break;
    }
}

void DiffusorDelay::process(float* l, float* r, unsigned n, bool start) {
    if (start) {
        for (unsigned c = 0; c < 2; ++c) {
            pan_step[c] = (pan_to[c] - pan[c]) * k;
            if (std::fabs(pan_step[c]) < 1e-6f) { pan_step[c] = 0; pan[c] = pan_to[c]; }
        }
        head[0] = time[0];
        head[1] = time[1];
        const float d = float(time[0] < time[1] ? time[0] : time[1]) * 0.4f * spread;
        const int o[4] {int(d * 0x1.7fb15cp-2f), int(d * 0x1.21134p-2f), int(d * 0x1.763886p-1f), int(d)};
        ap[0] = 1 + o[0];
        for (unsigned i = 1; i < 4; ++i) ap[i] = ap[i - 1] + 1 + o[i];
        const float m = value[0];
        dry = fma(-m, m, 1.0f);
        wet = fma(-m, m, m + m);
        from_right = time[0] <= time[1];
    }
    auto pos = [&](int off) { return (at + off) % size; };
    for (unsigned f = 0; f < n; ++f) {
        if (!fading_out && !fading_in && changes != seen) { fading_out = true; fade = 0; }
        const float x0 = l[f], x1 = r[f];
        const float hl = line[std::size_t(pos(head[0]))], hr = line[std::size_t(pos(head[1]))];
        pan[1] += pan_step[1];
        pan[0] += pan_step[0];
        lc[0] = fma(lc_c, hl - lc[0], lc[0]);
        lc[1] = fma(lc_c, hr - lc[1], lc[1]);
        const float right = hr - lc[1];
        const float mid = (right - lc[0]) + hl, side = ((lc[0] - hl) + right) * (width * 0.5f);
        float yl = fma(fma(mid, 0.5f, side), pan[0] * wet, dry * x0);
        float yr = fma(fma(mid, 0.5f, -side), pan[1] * wet, dry * x1);
        if (fading_out || fading_in) { yl = fma(fade, x0, (1.0f - fade) * yl); yr = fma(fade, x1, (1.0f - fade) * yr); }
        l[f] = yl;
        r[f] = yr;
        damp = fma(fma(x0 + x1, 0.5f, fma(from_right ? hr : hl, fb, 1e-8f - damp)), damp_c, damp);
        float w = damp;
        if (fading_out || fading_in) w *= 1.0f - fade;
        {   // three nested all-passes at 0.5, writing the line
            const int p0 = pos(ap[0]), p1 = pos(ap[1]), p2 = pos(ap[2]), p3 = pos(ap[3]);
            const float a = line[std::size_t(p0)] - w * 0.5f, ah = a * 0.5f;
            line[std::size_t(at)] = ah + w;
            const float b = line[std::size_t(p1)] - ah, bh = b * 0.5f;
            line[std::size_t(p0)] = a + bh;
            const float c = line[std::size_t(p2)] - bh, ch = c * 0.5f;
            line[std::size_t(p1)] = ch + b;
            const float e = line[std::size_t(p3)] - ch;
            line[std::size_t(p2)] = fma(e, 0.5f, c);
            line[std::size_t(p3)] = e;
        }
        at = at == 0 ? size - 1 : at - 1;
        if (fading_out) {
            fade += k;
            if (fade > 0x1.ff7ceep-1f) { // faded out: the line cleared, the new times taken, fading in
                std::fill(line.begin(), line.end(), 0.0f);
                spread = spread_to;
                time[0] = time_to[0];
                time[1] = time_to[1];
                seen = changes;
                fading_out = false;
                fading_in = true;
                fade = 1.0f;
            }
        } else if (fading_in) {
            const float g = fade - k;
            if (g < 0.001f) { fading_in = false; fade = 0; }
            else fade = g;
        }
    }
}

// Reverb Small / Medium / Large (Air::H3M::StereoReverb, ctor 0x4131f70, setParameter 0x4132310, prepare 0x4132970,
// process 0x4131790 in the stock app; its late reverb at +0x298: process 0x424b3b0, prepare 0x424da90, taps 0x424afe0,
// setters 0x424ab20..0x424aeb0 and 0x424d520; its early reflections at +0xd0: process 0x42595c0, prepare 0x4259d60,
// taps 0x4258810, setters 0x4258270, 0x4258540, 0x4258d70, 0x4258ff0, take 0x42594b0). The late reverb's tanks are
// 3407, 3607, 4603 and 5179 frames at 48 kHz (32 kHz and up), their taps the primes below x (0.01 + 0.99 RoomSize).
namespace {
// ER Types 5, 7 and 12 (Knob FX's Medium, Small and Large): eight tap times a side in seconds (left, then right) and
// their gains (left, then right), the stock binary's tables (0x6739fe0 and 0x4c3ebf0, the type's 64 bytes of each).
struct ErType { int type; float time[16]; float gain[16]; };
constexpr ErType er_types[3] {
    {5, {0x1.4a1272p-6f, 0x1.4dd2f2p-6f, 0x1.78d4fep-6f, 0x1.968944p-6f, 0x1.9ba5e4p-6f, 0x1.e2fbe4p-6f, 0x1.4625eap-5f,
         0x1.58ea7cp-5f, 0x1.3d189p-6f, 0x1.3f24d8p-6f, 0x1.8c4bd4p-6f, 0x1.a9fbe8p-6f, 0x1.ae6c9p-6f, 0x1.f2021p-6f,
         0x1.2278dp-5f, 0x1.5e354p-5f},
        {0x1.0c7bccp-1f, -0x1.e807bcp-2f, 0x1.1ac258p-1f, -0x1.55a964p-1f, -0x1.7ad538p-2f, 0x1.3559b4p-2f, 0x1.36c69cp-2f,
         -0x1.618ce2p-2f, -0x1.5cacd2p-1f, 0x1.c8815ep-2f, -0x1.178a2ap-2f, -0x1.03fbbep-2f, -0x1.5b17cep-2f,
         0x1.5b7e0ap-2f, -0x1.1c1616p-2f, -0x1.c13cacp-3f}},
    {7, {0x1.8f605ap-7f, 0x1.2174c4p-6f, 0x1.343b7p-6f, 0x1.3c6c98p-6f, 0x1.a27aeap-6f, 0x1.b95a2ap-6f, 0x1.ccccccp-6f,
         0x1.2c0832p-5f, 0x1.c12f0ap-7f, 0x1.f9df54p-7f, 0x1.01083ep-6f, 0x1.2220bcp-6f, 0x1.29a5ecp-6f, 0x1.f3061cp-6f,
         0x1.5af6c6p-5f, 0x1.b6c9cp-5f},
        {0x1.71c3acp-2f, 0x1.640d0ap-1f, -0x1.fddc1ep-2f, -0x1.ed1e1p-2f, 0x1.e53a82p-2f, -0x1.cc343cp-2f, -0x1.b6fb9p-2f,
         0x1.75347ap-2f, 0x1.25b5fap-1f, 0x1.25b5fap-1f, -0x1.01958ap-1f, -0x1.1d6064p-1f, -0x1.98bdecp-2f, 0x1.c0b0bp-2f,
         0x1.d660e6p-2f, 0x1.ccbb8p-2f}},
    {12, {0x1.bb0e5ep-6f, 0x1.f40e5ap-6f, 0x1.4d24e2p-5f, 0x1.606d94p-5f, 0x1.7be76cp-5f, 0x1.a0f0a6p-5f, 0x1.b152f4p-5f,
          0x1.d529fep-5f, 0x1.dfeb8ep-6f, 0x1.0b178cp-5f, 0x1.e147aep-6f, 0x1.5db33ap-5f, 0x1.69d0eap-5f, 0x1.a0f0a6p-5f,
          0x1.b0ced4p-5f, 0x1.d58212p-5f},
         {0x1.ab9544p-4f, 0x1.56df0ap-1f, 0x1.1c15ep-1f, 0x1.1dbe56p-2f, -0x1.0fa59p-3f, 0x1.d43f88p-2f, 0x1.2466e8p-2f,
          0x1.415cc2p-3f, 0x1.9d8ef2p-4f, 0x1.8b5d96p-3f, 0x1.3e6164p-1f, 0x1.c809fp-3f, -0x1.173fb8p-3f, 0x1.001f0ap-1f,
          0x1.ad893ap-3f, -0x1.d221ap-3f}},
};
constexpr float rv_tank_len[4] {3407.0f, 3607.0f, 4603.0f, 5179.0f};
constexpr float rv_primes[4][6] {{487, 719, 1069, 1567, 2309, 3407}, {509, 761, 1123, 1657, 2447, 3607},
                                 {659, 971, 1433, 2113, 3119, 4603}, {739, 1093, 1613, 2381, 3511, 5179}};
constexpr float rv_per48k = 0x1.5d867cp-16f; // 1 / 48000
constexpr float rv_bias = 0x1.2725dep-60f;   // 1e-18, added to each tank's input
// The stock app's mix law: 1 + v^2 (0.35 v - 1.35) (1 at 0, 0 at 1)
float rv_law(float v) { return fma(v * v, fma(v, 0.35f, -1.35f), 1.0f); }
// A width matrix: w = v + (v^2 - 1) v 0.49558, a = (1.4601 w + 0.5399) / 2 through the law, scaled by 1 - 0.4044 w
void rv_width(float v, float* m) {
    const float w = fma(fma(v, v, -1.0f), v * 0x1.fb7952p-2f, v);
    const float a = fma(w, 0x1.75c9e6p+0f, 0x1.146c34p-1f) * 0.5f;
    const float g = fma(-w, 0x1.9e1b9p-2f, 1.0f);
    const float b = 1.0f - a;
    const float la = fma(a * a, fma(a, 0.35f, -1.35f), 1.0f), lb = fma(b * b, fma(b, 0.35f, -1.35f), 1.0f);
    m[0] = ((lb - la) + 1.0f) * g;
    m[1] = (la - lb) * g;
    m[2] = (la - lb) * g;
    m[3] = ((lb - la) + 1.0f) * g;
}
// k = (cos - sin) / (cos + sin) of pi x / 2 (x: twice the frequency over the rate)
float rv_k(float x) {
    const float v = x * 0x1.921fb6p+0f;
    const float sn = float(std::sin(double(v))), cs = float(std::cos(double(v)));
    return (cs - sn) / (sn + cs);
}
} // namespace

void StereoReverb::Late::reserve(float r) {
    const float s = std::fmax(r, 32000.0f) * rv_per48k;
    for (unsigned t = 0; t < 4; ++t)
        for (auto& v : tank[t].line) v.reserve(std::size_t(int(s * rv_tank_len[t]) + 3));
}

void StereoReverb::Late::prepare(float r) {
    rate = std::fmax(r, 32000.0f);
    const float s = rate * rv_per48k;
    for (unsigned t = 0; t < 4; ++t) {
        Tank& k = tank[t];
        k.size = int(s * rv_tank_len[t]) + 2;
        k.last = k.size - 1;
        k.at = 0;
        k.y3 = 0;
        for (auto& v : k.line) v.assign(std::size_t(k.size + 1), 0.0f);
        k.c[0] = 0.7f; k.c[1] = 0.6f; k.c[2] = 0.5f; k.c[3] = 0.4f; k.c[4] = 0.3f; k.c[5] = 0.2f;
    }
    e_rate = 0x1.658108p+6f / rate;
    e_to = -0.2f;
    for (float& v : out) v = 0;
    for (unsigned c = 0; c < 4; ++c) lo[c][0] = lo[c][1] = hi[c][0] = hi[c][1] = 0;
    fade = pending = false;
    changes = taken = 0;
    dens = dens_to = room = room_to = 1;
    rt = rt_lo = rt_hi = 0.5f;
    g = g_base = g_scale = e = 0;
    taps();
    m = 0.35f;
    l = h = 0;
    amb1 = amb2 = 0x1.699998p-1f;
    prepared = true;
    lo_a = 0x1.f0299ap-1f; lo_b = 0x1.facccp-7f;
    hi_a = -0x1.73fd62p-1f; hi_b = 0x1.18053cp-3f;
}

// Each tank's six taps: the primes x rate / 48000 x (0.01 + 0.99 RoomSize), + 1, within 1 .. its last frame.
void StereoReverb::Late::taps() {
    const float s = (rate * rv_per48k) * fma(room, 0.99f, 0.01f);
    for (unsigned t = 0; t < 4; ++t)
        for (unsigned j = 0; j < 6; ++j) {
            const int v = std::max(int(s * rv_primes[t][j]) + 1, 1);
            tank[t].tap[j] = std::min(v, tank[t].last);
        }
}

// Density and RoomSize after prepare wait for the process's fade; before it they are taken at once.
void StereoReverb::Late::density(float v) {
    if (prepared) { dens_to = v; ++changes; return; }
    dens = dens_to = v;
    for (Tank& t : tank) {
        t.c[0] = 0.7f * v; t.c[1] = 0.6f * v; t.c[2] = 0.5f * v; t.c[3] = 0.4f * v; t.c[4] = v * 0.3f; t.c[5] = v * 0.2f;
    }
}

void StereoReverb::Late::size(float v) {
    if (prepared) { room_to = v; ++changes; return; }
    room = room_to = v;
    taps();
}

void StereoReverb::Late::ambience(float v) { amb1 = rv_law(v); amb2 = rv_law(1.0f - v); }

// The feedback's gains: 0.7 RTimeMain, and the low and high shelves' 1.4 (RTime or 1 - RTime) x (their time - 0.5);
// each setter in the stock app's own order of operations.
void StereoReverb::Late::time(float v) {
    rt = v;
    m = v * 0.7f;
    l = rt_lo > 0.5f ? ((1.0f - v) * 1.4f) * (rt_lo - 0.5f) : (v * 1.4f) * (rt_lo - 0.5f);
    h = rt_hi > 0.5f ? ((1.0f - v) * 1.4f) * (rt_hi - 0.5f) : (v * 1.4f) * (rt_hi - 0.5f);
}

void StereoReverb::Late::time_low(float v) {
    rt_lo = v;
    const float d = (v - 0.5f) * 1.4f;
    m = rt * 0.7f;
    l = v > 0.5f ? (1.0f - rt) * d : rt * d;
    h = rt_hi > 0.5f ? (1.0f - rt) * ((rt_hi - 0.5f) * 1.4f) : (rt * 1.4f) * (rt_hi - 0.5f);
}

void StereoReverb::Late::time_high(float v) {
    rt_hi = v;
    m = rt * 0.7f;
    l = rt_lo > 0.5f ? (1.0f - rt) * ((rt_lo - 0.5f) * 1.4f) : (rt * 1.4f) * (rt_lo - 0.5f);
    const float d = (v - 0.5f) * 1.4f;
    h = v > 0.5f ? (1.0f - rt) * d : rt * d;
}

void StereoReverb::Late::freq_low(float x) {
    const double d = double(x);
    if (d < 0.0004) { lo_a = 0x1.ff5b66p-1f; lo_b = 0x1.4934p-11f; }
    else if (d > 0.999) { lo_a = -0x1.fe64e2p-1f; lo_b = 0x1.ff327p-1f; }
    else { lo_a = rv_k(x); lo_b = (1.0f - lo_a) * 0.5f; }
}

void StereoReverb::Late::freq_high(float x) {
    const double d = double(x);
    if (d < 0.0004) { hi_a = 0x1.ff5b66p-1f; hi_b = 0x1.ffadb4p-1f; }
    else if (d > 0.999) { hi_a = -0x1.fe64e2p-1f; hi_b = 0x1.9b1ep-10f; }
    else { hi_a = rv_k(x); hi_b = (hi_a + 1.0f) * 0.5f; }
}

void StereoReverb::Late::process(float* l_, float* r_, unsigned n, bool end) {
    for (unsigned i = 0; i < n; ++i) {
        const float a = out[0], b = out[1], c = out[2], d = out[3];
        const float dc = d + c;
        const float u[4] {a - b, c - d, -dc, b + a};
        float yl[4], yh[4];
        for (unsigned k = 0; k < 4; ++k) {
            yl[k] = fma(lo_b, u[k] + lo[k][0], lo_a * lo[k][1]);
            lo[k][0] = u[k]; lo[k][1] = yl[k];
            yh[k] = fma(hi_b, u[k] - hi[k][0], hi_a * hi[k][1]);
            hi[k][0] = u[k]; hi[k][1] = yh[k];
        }
        const float in_l = l_[i], in_r = r_[i];
        float x[4];
        if (fade) {
            e = std::fmax(fma(e_rate, e_to - e, e), 0.0f);
            g = fma(g_scale, e, g_base);
            for (unsigned k = 0; k < 4; ++k)
                x[k] = fma(fma(m, u[k], fma(l, yl[k], h * yh[k])) + (k & 1 ? in_r : in_l), g, rv_bias);
        } else {
            x[0] = fma(h, yh[0], fma(l, yl[0], rv_bias + fma(m, u[0], in_l)));
            x[1] = (((m * u[1] + in_r) + rv_bias) + l * yl[1]) + h * yh[1];
            x[2] = (((in_l + rv_bias) + -(dc * m)) + l * yl[2]) + h * yh[2];
            x[3] = (((m * u[3] + in_r) + rv_bias) + l * yl[3]) + h * yh[3];
        }
        for (unsigned t = 0; t < 4; ++t) { // six nested all-passes sharing one write place
            Tank& k = tank[t];
            const int w = k.at;
            float v = x[t];
            for (unsigned j = 0; j < 6; ++j) {
                int rd = w + k.tap[j];
                if (rd > k.last) rd -= k.size;
                const float dl = k.line[j][std::size_t(rd)];
                const float y = fade ? fma(dl, g, -(v * k.c[j])) : fma(-v, k.c[j], dl);
                k.line[j][std::size_t(w)] = fma(y, k.c[j], v);
                v = y;
                if (j == 2) k.y3 = y;
            }
            k.at = w == 0 ? k.last : w - 1;
            x[t] = v;
        }
        l_[i] = fma(amb1, tank[0].y3 + tank[2].y3, (c + a) * amb2);
        r_[i] = fma(amb1, tank[1].y3 + tank[3].y3, (d + b) * amb2);
        for (unsigned t = 0; t < 4; ++t) out[t] = x[t];
    }
    if (!end) return;
    if (fade) {
        if (e == 0.0f) {
            if (pending) { // faded out: the new Density and RoomSize, then a fade in
                for (Tank& t : tank) {
                    t.c[0] = 0.7f * dens_to; t.c[1] = 0.6f * dens_to; t.c[2] = 0.5f * dens_to; t.c[3] = 0.4f * dens_to;
                    t.c[4] = dens_to * 0.3f; t.c[5] = dens_to * 0.2f;
                }
                taken = changes;
                dens = dens_to;
                room = room_to;
                taps();
                g_base = 1.0f; g_scale = -0x1.fffebp-1f;
                e = 1.0f;
                pending = false;
            } else {
                fade = false;
            }
        }
    } else if (changes != taken) {
        fade = pending = true;
        g_base = 0x1.4f8b58p-17f; g_scale = 0x1.fffebp-1f;
        e = 1.0f;
    }
    for (unsigned k = 0; k < 4; ++k) {
        if (std::fabs(lo[k][1]) < 0x1.203afap-50f) lo[k][1] = 0;
        if (std::fabs(hi[k][1]) < 0x1.203afap-50f) hi[k][1] = 0;
    }
}

void StereoReverb::Side::take() {
    for (unsigned k = 0; k < 9; ++k) {
        const int p = pre + off[k];
        pos[k] = p < size ? p : last;
    }
    for (unsigned k = 0; k < 8; ++k) gain[k] = gain_to[k];
    sum = 0;
    on = on_to;
}

void StereoReverb::Early::reserve(float r) {
    for (Side& s : side) s.line.reserve(std::size_t(int(std::fmax(r, 32000.0f) * rv_per48k * 24000.0f) + 3));
}

void StereoReverb::Early::prepare(float r) {
    rate = std::fmax(r, 32000.0f);
    const int size = int((rate * rv_per48k) * 24000.0f) + 2;
    for (Side& s : side) {
        s.size = size;
        s.last = size - 1;
        s.line.assign(std::size_t(size + 1), 0.0f);
        s.at = 0;
        s.sum = 0;
        s.pre = s.clamp(0);
        s.off[0] = s.clamp(0);
    }
    type = 0;
    g = g_base = g_scale = e = 0;
    fade = pending = false;
    changes = taken = 0;
    active = true;
    spread = 1;
    e_rate = 0x1.658108p+6f / rate;
    e_to = -0.2f;
    build();
    for (Side& s : side) s.take();
    prepared = true;
}

// The eight taps a side of the ER Type at ERSpread: times x rate x (0.01 + 0.99 v), and their gains.
void StereoReverb::Early::build() {
    const ErType* t = nullptr;
    for (const ErType& x : er_types) if (x.type == type) t = &x;
    const float s = fma(spread, 0.99f, 0.01f) * rate;
    for (unsigned j = 0; j < 2; ++j) {
        for (unsigned k = 0; k < 8; ++k) {
            side[j].off[1 + k] = t ? int(t->time[8 * j + k] * s) : 0;
            side[j].gain_to[k] = t ? t->gain[8 * j + k] : 0.0f;
        }
        side[j].on_to = t != nullptr;
    }
}

void StereoReverb::Early::changed() {
    if (prepared) { ++changes; return; }
    side[0].take();
    side[1].take();
}

void StereoReverb::Early::set_type(int t) { type = t; build(); changed(); }
void StereoReverb::Early::set_spread(float v) { spread = v; build(); changed(); }

void StereoReverb::Early::predelay(float v2) {
    const int d = int((v2 * 0x1.fdf3b6p-3f) * rate);
    for (Side& s : side) s.pre = s.clamp(d);
    changed();
}

void StereoReverb::Early::delay(float v2) {
    const int d = int((v2 * 0x1.fdf3b6p-3f) * rate);
    for (Side& s : side) s.off[0] = s.clamp(d);
    changed();
}

// Each side's line: the reflections' sum (into el / er) and the late reverb's send (back into l / r).
void StereoReverb::Early::process(float* l, float* r, float* el, float* er, unsigned n, bool end) {
    for (unsigned i = 0; i < n; ++i) {
        if (fade) {
            e = std::fmax(fma(e_to - e, e_rate, e), 0.0f);
            g = fma(e, g_scale, g_base);
        }
        for (unsigned j = 0; j < 2; ++j) {
            Side& s = side[j];
            float* io = j ? r : l;
            const int w = s.at;
            s.line[std::size_t(w)] = io[i];
            if (active) {
                auto rd = [&](unsigned k) { // the stock app's remainder: both are under the size, one take-away does
                    const int p = w + s.pos[k];
                    return s.line[std::size_t(p >= s.size ? p - s.size : p)];
                };
                float x = rd(2) * s.gain[1];
                x = fma(rd(1), s.gain[0], x);
                for (unsigned k = 3; k < 9; ++k) x = fma(rd(k), s.gain[k - 1], x);
                s.sum = x;
            }
            int p = w + s.pos[0];
            if (p > s.last) p -= s.size;
            const float send = s.line[std::size_t(p)];
            s.at = w == 0 ? s.last : w - 1;
            io[i] = fade ? g * send : send;
        }
        if (active) {
            el[i] = fade ? side[0].sum * g : side[0].sum;
            er[i] = fade ? side[1].sum * g : side[1].sum;
        }
    }
    if (!end) return;
    if (fade) {
        if (e == 0.0f) {
            if (pending) { // faded out: the new taps, then a fade in
                taken = changes;
                side[0].take();
                side[1].take();
                e = 1.0f;
                active = side[0].on;
                g_base = 1.0f; g_scale = -1.0f;
                pending = false;
            } else {
                fade = false;
            }
        }
    } else if (changes != taken) {
        fade = pending = true;
        g_base = 0.0f; g_scale = 1.0f;
        e = 1.0f;
    }
}

void StereoReverb::reserve(float r) { early.reserve(r); tail.reserve(r); }

void StereoReverb::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    k = inv * 32.0f;
    if (k * 64.0f > 1.0f) k = 1.0f / 64.0f;
    early.prepare(r);
    tail.prepare(r);
    early.prepared = tail.prepared = false;
    for (unsigned n = 0; n < 18; ++n) set(n, value[n]);
    early.prepared = tail.prepared = true;
    dry = dry_to; wet = wet_to; er = er_to; late = late_to;
    lc = lc_to;
    lc_g = 0; lc_q = 1.5f; lc_k = 0;
    for (auto& s : lc_s) for (float& v : s) v = 0;
    for (auto& s : hc_s) s[0] = s[1] = 0;
    lc_count = 1;
    lc_period = int(fma(r, 0.001f, 0.5f));
}

void StereoReverb::set(unsigned n, float v) {
    if (n >= 18) return;
    value[n] = v;
    switch (n) {
    case 0: lc_to = v < 0.001f ? 0.0f : expf_(v * 0x1.ba18aap+2f) / rate; break; // 1 x 1000^v Hz, off under 0.001
    case 1: early.predelay(v * v); break;
    case 2: er_to = rv_law(v); late_to = rv_law(1.0f - v); break;
    case 3: tail.size(v); break;
    case 4: tail.time(v); break;
    case 5: tail.time_high(v); break;
    case 6: tail.freq_high((inv + inv) * (expf_(value[6] * 0x1.26bb1cp+1f) * 2000.0f)); break;
    case 7: { // the output's one-pole low pass at 1000 x 20^v Hz
        const float x = (inv + inv) * (expf_(value[7] * 0x1.7f7428p+1f) * 1000.0f);
        const double d = double(x);
        if (d < 0.0004) { hc_a = 0x1.ff5b66p-1f; hc_b = 0x1.4934p-11f; }
        else if (d > 0.999) { hc_a = -0x1.fe64e2p-1f; hc_b = 0x1.ff327p-1f; }
        else { hc_a = rv_k(x); hc_b = (1.0f - hc_a) * 0.5f; }
        break;
    }
    case 8: dry_to = rv_law(v); wet_to = rv_law(1.0f - v); break;
    case 9: rv_width(v, in_m); break;
    case 10: early.set_type(choice(v, 15)); break;
    case 11: early.set_spread(v); break;
    case 12: early.delay(v * v); break;
    case 13: tail.density(v); break;
    case 14: tail.ambience(v); break;
    case 15: tail.time_low(v); break;
    case 16: tail.freq_low((inv + inv) * (expf_(value[16] * 0x1.26bb1cp+2f) * 20.0f)); break;
    default: rv_width(v, out_m); break;
    }
}

void StereoReverb::process(float* l, float* r, unsigned n, bool start, bool end) {
    for (unsigned i = 0; i < n; ++i) { // the low cut and the input matrix
        if (--lc_count == 0) { // the cutoff 1 % nearer its target, the coefficients again, once a millisecond
            lc_count = lc_period;
            lc = fma(0.01f, lc_to - lc, lc);
            const float w = lc * 0x1.921fb6p+1f;
            float g = w - (lc < 0x1.976fc8p-1f ? (w * w) * (w * 0x1.54c986p-5f) : 0.65f);
            float q = 1.5f;
            if (g > 0.75f) {
                q = fma(std::fmin(g - 0.75f, 1.0f), -1.25f, 1.5f);
                const float most = fma(-q, 0.8f, 1.95f);
                if (g > most) g = most;
            }
            lc_g = g;
            lc_q = q;
            lc_k = 1.9f - std::fmin(g, 1.0f);
        }
        float y[2];
        for (unsigned c = 0; c < 2; ++c) {
            float* s = lc_s[c]; // the last input (+ 1e-8) and three states
            const float x = c ? r[i] : l[i];
            float t = (s[0] - s[1]) + x;
            t = fma(-s[2], lc_q, t);
            s[2] = fma(t, lc_g, s[2]);
            s[3] = fma(lc_k, t - s[3], s[3]);
            s[1] = fma(s[2], lc_g, s[1]);
            s[0] = x + 1e-8f;
            y[c] = s[3] * 0.5f;
        }
        sl[i] = fma(in_m[0], y[0], y[1] * in_m[2]);
        sr[i] = fma(in_m[1], y[0], y[1] * in_m[3]);
    }
    early.process(sl, sr, el, erb, n, end);
    tail.process(sl, sr, n, end);
    auto step = [&](float to, float& now) {
        float s = (to - now) * k;
        if (std::fabs(s) < 1e-6f) { s = 0; now = to; }
        return s;
    };
    if (start) {
        er_step = step(er_to, er);
        late_step = step(late_to, late);
        dry_step = step(dry_to, dry);
        wet_step = step(wet_to, wet);
    }
    if (early.active) {
        for (unsigned i = 0; i < n; ++i) {
            late += late_step;
            er += er_step;
            sl[i] = fma(er, el[i], late * sl[i]);
            sr[i] = fma(er, erb[i], late * sr[i]);
        }
    } else {
        for (unsigned i = 0; i < n; ++i) {
            late += late_step;
            sl[i] = sl[i] * late;
            sr[i] = sr[i] * late;
        }
        er = er_to;
    }
    for (unsigned i = 0; i < n; ++i) { // the high cut, the output matrix, dry and wet
        const float xl = sl[i], xr = sr[i];
        const float yl = fma(xl + hc_s[0][0], hc_b, hc_a * hc_s[0][1]);
        const float yr = fma(xr + hc_s[1][0], hc_b, hc_a * hc_s[1][1]);
        hc_s[0][0] = xl; hc_s[0][1] = yl;
        hc_s[1][0] = xr; hc_s[1][1] = yr;
        const float wl = fma(out_m[0], yl, yr * out_m[2]);
        const float wr = fma(out_m[1], wl, yr * out_m[3]); // the stock app's right side takes the left's result
        l[i] = fma(wl, wet, dry * l[i]);
        r[i] = fma(wr, wet, dry * r[i]);
        dry += dry_step;
        wet += wet_step;
    }
}

// The Knob FX insert's AIR effects, by their list index (stock_knob_fx.h): the part alone, as the stock app's AirEffect
// plays it, on the stock app's 64-frame grid.
// Multi-Chorus (Air::H3M::MultiChorus, ctor 0x4103e40, setParameter 0x4103ef0, prepare 0x41041a0, process 0x4102c30
// in the stock app). Rate as Ensemble's (0.01..10 Hz); Depth and PreDelay 24 v^2 ms (PreDelay at least 1.01 frames);
// Width w: the heads' sides pulled together by (1 - w) / 2; LowCut 20 x 50^v Hz through w(2 f / rate) (under 0.01:
// w(5 / rate)); Mode: 2, 4 or 6 heads; LfoWave on: the shape p^2 (3 - 2 |p|) of the triangle p, off: |p|; Mix m: dry
// (1 - m)(1 + 0.8284 m), wet 0.33 (m + 0.8284 m (1 - m))(1 - 0.293 Width). Each side + 1e-8 less its 2-pole low cut's
// states goes x the line gain (gliding from 0 to 1 at prepare) into its line of int(0.055 rate) + 1 frames (written
// downwards, its first four frames copied past the end at each wrap). Every 32 frames the triangle phase (-1..1) moves
// by 64 Hz / rate; each head's speed is set to reach PreDelay + its depth x its shape in 32 frames (never forwards).
// Heads 1, 2 (one a side) read at the phase p and (Mode 0) p + 2 o or (else) the inverse of p's shape; heads 3, 4 at
// p + o, scaled by 0.5 (Mode 0) or 1; heads 5, 6 (Mode 2) at p + 2 o. Depths: Mode 1's first pair x 20 / 23, Mode 2's
// second x 19 / 23, the third x 17 / 23; o 1 / 3, 0.4, 2 / 7 by Mode (0.5, 1, 1 with LfoWave off). A head reads
// between frames as 2 (a + (f + 1/4)(b - a)), or past f 1/2 (1 - f) a + 1.5 b + (f - 1/2) c. The sums go through a
// one-pole at 1.45, then out = dry x (the input less its low part) + its low part + wet x the sum spread by Width.
// Width, the dry and wet gains and the line gain glide at 32 / rate of the way a frame (set a call; a new Mode or
// LfoWave starts the wet gain at 0); Depth, PreDelay and LowCut at 32 x that every 32 frames.
namespace {
constexpr float mc_den = 0x1.5798eep-27f; // 1e-8, the stock app's 0x7a1b348
float mc_shape(float p, bool wave) {
    const float a = std::fabs(p);
    return wave ? (p * p) * fma(-a, 2.0f, 3.0f) : a;
}
} // namespace

void MultiChorus::reserve(float r) {
    for (auto& v : line) v.reserve(std::size_t(int(r * 0x1.c28f5cp-5f)) + 5);
}

void MultiChorus::prepare(float r) {
    rate = r;
    inv = 1.0f / r;
    k = inv * 32.0f;
    if (k * 64.0f > 1.0f) k = 1.0f / 64.0f;
    size = int(r * 0x1.c28f5cp-5f);
    for (auto& v : line) v.assign(std::size_t(size) + 5, 0.0f);
    at = 0;
    for (int h = 0; h < 6; ++h) { read[h] = 100; frac[h] = 0; speed[h] = -1.0f; }
    phase = 0;
    count = 1;
    k32 = k * 32.0f;
    lc[0] = lc[1] = lc[2] = lc[3] = 0;
    hs[0] = hs[1] = 0;
    for (unsigned n = 0; n < 8; ++n) set(n, value[n]);
    changed = true;
    depth = depth_to; delay = delay_to; width = width_to; low = low_to; dry = dry_to; wet = wet_to;
    mode_was = mode;
    gain = 0;
    wave_was = wave;
}

void MultiChorus::set(unsigned n, float v) {
    if (n >= 8) return;
    value[n] = v;
    switch (n) {
    case 0: {
        float x = v - 0.5f;
        float hz = v < 0.5f ? fma(x, 1.98f, 1.0f) : fma(fma(64.08f, x * x, 1.98f), x, 1.0f);
        step = inv * 64.0f * hz;
        return; // the stock app's Rate leaves the glides alone
    }
    case 1: depth_to = rate * 0x1.0624dep-10f * (24.0f * (v * v)); break;
    case 2: delay_to = std::fmax(rate * 0x1.0624dep-10f * (24.0f * (v * v)), 0x1.028f5cp+0f); break;
    case 3: width_to = (1.0f - v) * 0.5f; set(7, value[7]); break;
    case 4: {
        float f = 5.0f; // under 0.01: 5 (the stock app's 2 f left out there)
        if (v >= 0x1.47ae14p-7f) { f = expf_(v * 0x1.f4bd2cp+1f) * 20.0f; f = f + f; }
        low_to = one_pole(f * inv);
        break;
    }
    case 5: {
        mode = choice(v, 2);
        const float lo = mode == 0 ? 0x1.555556p-2f : mode == 1 ? 0x1.99999ap-2f : 0x1.24924ap-2f;
        const float hi = mode == 0 ? 0.5f : 1.0f;
        inner = hi;
        offset = wave ? lo : hi;
        break;
    }
    case 6: wave = choice(v, 1) != 0; set(5, value[5]); break;
    default: {
        const float a = v * 0x1.a8240cp-1f, b = 1.0f - v;
        dry_to = fma(a, b, b);
        wet_to = fma(a, b, v) * 0x1.51eb86p-2f * fma(-value[3], 0x1.2c0832p-2f, 1.0f);
        break;
    }
    }
    changed = true;
}

void MultiChorus::process(float* l, float* r, unsigned n, bool start) {
    if (start) {
        bool glide = changed;
        if (mode != mode_was || wave != wave_was) { mode_was = mode; wave_was = wave; wet = 0; glide = true; }
        if (glide) {
            constexpr float eps = 0x1.0c6f7ap-20f; // 1e-6, the stock app's 0x7a1b338
            bool any = false;
            auto aim = [&](float& cur, float target, float& st) {
                st = (target - cur) * k;
                if (std::fabs(st) < eps) { st = 0; cur = target; }
                else any = true;
            };
            aim(gain, 1.0f, gain_step);
            aim(width, width_to, width_step);
            aim(dry, dry_to, dry_step);
            aim(wet, wet_to, wet_step);
            gliding = changed = any;
        } else gliding = false;
    }
    const float base = wave ? 0.0f : rate * 0x1.47ae14p-8f; // LfoWave off, Mode 1: the second pair's delay
    const int len = size + 1;
    auto dist = [&](int h) { const int d = read[h] - at; return d > 0 ? float(d) : float(d + len); };
    auto speed_to = [&](int h, float x) { speed[h] = std::fmin(fma(x - dist(h), 0.03125f, -1.0f), 0.0f); };
    auto head = [&](int h) {
        const std::vector<float>& v = line[h & 1];
        float f = frac[h] + speed[h];
        while (f < 0.0f) { f += 1.0f; if (--read[h] < 0) read[h] = size; }
        frac[h] = f;
        const std::size_t i = std::size_t(read[h]);
        const float a = v[i], b = v[i + 1];
        if (f > 0.5f) return fma(1.0f - f, a, fma(b, 1.5f, (f - 0.5f) * v[i + 2]));
        const float y = fma(f + 0.25f, b - a, a);
        return y + y;
    };
    for (unsigned i = 0; i < n; ++i) {
        if (gliding) { gain += gain_step; dry += dry_step; wet += wet_step; width += width_step; }
        if (--count == 0) {
            count = 32;
            depth = fma(k32, depth_to - depth, depth);
            delay = fma(k32, delay_to - delay, delay);
            low = fma(k32, low_to - low, low);
            float p = phase + step;
            if (p > 1.0f) p -= 2.0f;
            phase = p;
            const float s0 = mc_shape(p, wave);
            const float d0 = wave && mode == 1 ? depth * 0x1.bd37a6p-1f : depth;
            speed_to(0, fma(d0, s0, delay - frac[0]));
            const float p2 = fma(offset, 2.0f, p);
            const float q2 = p2 > 1.0f ? p2 - 2.0f : p2;
            const float s1 = mode != 0 ? 1.0f - s0 : mc_shape(q2, wave);
            speed_to(1, fma(s1, d0, delay - frac[1]));
            float p3 = p + offset;
            if (p3 > 1.0f) p3 -= 2.0f;
            const float s3 = mc_shape(p3, wave);
            float d1 = depth, at3 = delay;
            if (wave && mode == 2) d1 = depth * 0x1.a6f4dep-1f;
            if (!wave && mode == 1) at3 = fma(delay, 0.5f, base);
            const float m2 = d1 * s3, m3 = mode == 0 ? m2 : (1.0f - s3) * d1;
            speed_to(2, (at3 - frac[2]) + m2);
            speed_to(3, (at3 - frac[3]) + m3);
            const float s2 = mc_shape(q2, wave), d2 = depth * 0x1.7a6f4ep-1f;
            speed_to(4, fma(s2, d2, delay - frac[4]));
            speed_to(5, fma(1.0f - s2, d2, delay - frac[5]));
        }
        // each side less its low cut's states into its line; the low cut's states run on the side as it came
        const float xl = l[i], xr = r[i];
        const float wl = xl + fma(-lc[1], 2.0f, mc_den - lc[0]);
        line[0][std::size_t(at)] = wl * gain;
        lc[1] = fma(low, wl, lc[1]);
        lc[0] = fma(low, lc[1], lc[0]);
        const float wr = xr + fma(-lc[3], 2.0f, mc_den - lc[2]);
        line[1][std::size_t(at)] = gain * wr;
        lc[3] = fma(low, wr, lc[3]);
        lc[2] = fma(low, lc[3], lc[2]);
        const float hl = xl - lc[0], hr = xr - lc[2];
        if (--at < 0) {
            at = size;
            for (auto& v : line) for (int j = 0; j < 4; ++j) v[std::size_t(len + j)] = v[std::size_t(j)];
        }
        float sl = head(0);
        float sr = head(1);
        sl = fma(inner, head(2), sl);
        sr = fma(inner, head(3), sr);
        if (mode == 2) { sl = sl + head(4); sr = sr + head(5); }
        hs[0] = fma(0x1.733334p+0f, (mc_den - hs[0]) + sl, hs[0]);
        hs[1] = fma(0x1.733334p+0f, (mc_den - hs[1]) + sr, hs[1]);
        const float diff = hs[0] - hs[1];
        l[i] = fma(wet, fma(-width, diff, hs[0]), fma(dry, hl, lc[0]));
        r[i] = fma(wet, fma(width, diff, hs[1]), fma(dry, hr, lc[2]));
    }
}

namespace {
enum : unsigned { KnobDelay = 0, KnobDiffDelay = 1, KnobTapeDelay = 2, KnobReverbSmall = 4, KnobReverbMedium = 5, KnobReverbLarge = 6, KnobSpring = 7, KnobBPFilter = 10, KnobLimiter = 12, KnobPumper = 13, KnobTransient = 14, KnobNoiseGate = 15, KnobAmpSim = 16, KnobTubeDrive = 17, KnobSoftClipper = 18, KnobEnsemble = 19, KnobMultiChorus = 20, KnobPhaser = 21, KnobFlanger = 22, KnobVinyl = 26, KnobTapeEmu = 27 };
bool is_reverb(unsigned fx) { return fx == KnobReverbSmall || fx == KnobReverbMedium || fx == KnobReverbLarge; }
} // namespace

bool KnobAir::decoded(unsigned fx) { return KnobAkai::decoded(fx) || is_reverb(fx) || fx == KnobDelay || fx == KnobDiffDelay || fx == KnobSpring || fx == KnobBPFilter || fx == KnobLimiter || fx == KnobAmpSim || fx == KnobPumper || fx == KnobTransient || fx == KnobNoiseGate || fx == KnobSoftClipper || fx == KnobTubeDrive || fx == KnobEnsemble || fx == KnobMultiChorus || fx == KnobPhaser || fx == KnobFlanger || fx == KnobVinyl || fx == KnobTapeEmu; }

// The lines are made and written once here at 96 kHz, so that picking an effect on the audio thread later only clears
// memory already in use (a first write of new pages there took longer than a block).
KnobAir::KnobAir() {
    limiter.reserve(96000); amp.reserve(96000); delay.reserve(96000); spring.reserve(96000); diff.reserve(96000); reverb.reserve(96000); chorus.reserve(96000);
    delay.prepare(96000); spring.prepare(96000); diff.prepare(96000); reverb.prepare(96000);
    emu.prepare(96000, emulator_block);
    prepare(96000); prepare(44100);
}

void KnobAir::prepare(float r) {
    rate = r;
    emu.prepare(r, emulator_block);
    flanger.prepare(r);
    phaser.prepare(r);
    tube.prepare(r);
    ensemble.prepare(r);
    chorus.prepare(r);
    gate.prepare(r);
    transient.prepare(r);
    pumper.prepare(r);
    clipper.prepare(r);
    bp.prepare(r);
    limiter.prepare(r);
    amp.prepare(r);
    akai.prepare(r);
    if (fx == KnobDelay) delay.prepare(r); // their lines only for the effect in use
    if (fx == KnobSpring) spring.prepare(r);
    if (fx == KnobDiffDelay) diff.prepare(r);
    if (is_reverb(fx)) reverb.prepare(r);
    phase64 = 0;
}

void KnobAir::tempo(double bpm) {
    if (!(bpm > 0) || bpm == bpm_) return; // none yet: the last one stays
    bpm_ = bpm;
    delay.tempo(bpm);
    diff.tempo(bpm);
    pumper.tempo(bpm);
    akai.tempo(bpm);
}

void KnobAir::position(double beats) {
    if (std::fabs(beats - pos_) > 0.01 && fx == KnobPumper) pumper.jump(beats);
    pos_ = beats;
}

void KnobAir::start(unsigned f, const float* values, unsigned count) {
    fx = decoded(f) ? f : ~0u;
    akai.start(fx, values, count);
    if (fx == KnobVinyl || fx == KnobTapeEmu) { // a new plug-in: its preset, the knobs, then prepareToPlay
        emu.random().state = 1;
        emu.load(fx == KnobVinyl ? 7 : 6);
        for (unsigned n = 0; n < 3 && n < count; ++n) emulator_set(n, values[n]);
        emu.prepare(rate, emulator_block);
    }
    if (fx == KnobFlanger) {
        for (unsigned n = 0; n < 5 && n < count; ++n) flanger.value[n] = values[n];
        flanger.prepare(rate);
    } else if (fx == KnobPhaser) {
        for (unsigned n = 0; n < 7 && n < count; ++n) phaser.value[n] = values[n];
        phaser.prepare(rate);
    } else if (fx == KnobTubeDrive) {
        for (unsigned n = 0; n < 4 && n < count; ++n) tube.value[n] = values[n];
        tube.prepare(rate);
    } else if (fx == KnobEnsemble) {
        for (unsigned n = 0; n < 6 && n < count; ++n) ensemble.value[n] = values[n];
        ensemble.prepare(rate);
    } else if (fx == KnobMultiChorus) {
        for (unsigned n = 0; n < 8 && n < count; ++n) chorus.value[n] = values[n];
        chorus.prepare(rate);
    } else if (fx == KnobNoiseGate) {
        for (unsigned n = 0; n < 7 && n < count; ++n) gate.value[n] = values[n];
        gate.prepare(rate);
    } else if (fx == KnobPumper) {
        for (unsigned n = 0; n < 7 && n < count; ++n) pumper.value[n] = values[n];
        pumper.bpm = bpm_;
        pumper.prepare(rate);
    } else if (fx == KnobTransient) {
        for (unsigned n = 0; n < 5 && n < count; ++n) transient.value[n] = values[n];
        transient.prepare(rate);
    } else if (fx == KnobSoftClipper) {
        for (unsigned n = 0; n < 10 && n < count; ++n) clipper.value[n] = values[n];
        clipper.prepare(rate);
    } else if (fx == KnobBPFilter) {
        for (unsigned n = 0; n < 7 && n < count; ++n) bp.value[n] = values[n];
        bp.prepare(rate);
    } else if (fx == KnobLimiter) {
        for (unsigned n = 0; n < 6 && n < count; ++n) limiter.value[n] = values[n];
        limiter.prepare(rate);
    } else if (fx == KnobAmpSim) {
        for (unsigned n = 0; n < 11 && n < count; ++n) amp.value[n] = values[n];
        amp.prepare(rate);
    } else if (fx == KnobDelay) {
        for (unsigned n = 0; n < 10 && n < count; ++n) delay.value[n] = values[n];
        delay.bpm = bpm_;
        delay.prepare(rate);
    } else if (fx == KnobSpring) {
        for (unsigned n = 0; n < 6 && n < count; ++n) spring.value[n] = values[n];
        spring.prepare(rate);
    } else if (fx == KnobDiffDelay) {
        for (unsigned n = 0; n < 9 && n < count; ++n) diff.value[n] = values[n];
        diff.bpm = bpm_;
        diff.prepare(rate);
    } else if (is_reverb(fx)) {
        for (unsigned n = 0; n < 18 && n < count; ++n) reverb.value[n] = values[n];
        reverb.prepare(rate);
    }
    phase64 = 0;
}

// The hosts' parameters (VinylEmulatorFX / TapeEmulatorFX ctors 0x28c6f00.. / 0x28c5fd0, setter 0x28c36e0): a value v
// 0..1 sets the part's parameter to min + v (max - min). Vinyl's Tone (0..100, lambda 0x28c6390): t = value / 100;
// GlobalHP a x 0.71783 (1200 Hz on its 20 x 300^v scale) and GlobalLP b, a = 0 and b = 2 t below 0.5, else a = 2 t - 1
// and b = 1.
void KnobAir::emulator_set(unsigned n, float v) {
    if (fx == KnobVinyl) {
        if (n == 0) {
            const float t = (100.0f * v) * 0.01f;
            float a = 0, b = 0;
            if (!(t < 0.0f)) {
                if (t > 0.5f) {
                    a = t > 1.0f ? 1.0f : std::fma(t, 2.0f, -1.0f);
                    b = 1;
                } else {
                    b = t + t;
                }
            }
            float hi;
            const uint32_t hi_bits = 0x3f37c3b0u;
            std::memcpy(&hi, &hi_bits, 4);
            emu.set(8, std::fma(a, hi, 0.0f));
            emu.set(9, std::fma(1.0f, b, 0.0f));
        } else if (n == 1) {
            emu.set(39, std::fma(v, 1.0f, 0.0f));
        } else if (n == 2) {
            emu.set(11, std::fma(v, 1.0f - 0.1f, 0.1f));
        }
    } else if (fx == KnobTapeEmu) {
        if (n == 0) emu.set(52, std::fma(v, 1.0f - 0.1f, 0.1f));
        else if (n == 1) emu.set(39, std::fma(v, 1.0f - 0.1f, 0.1f));
        else if (n == 2) emu.set(11, std::fma(v, 1.0f - 0.2f, 0.2f));
    }
}

void KnobAir::set(unsigned n, float v) {
    if (fx == KnobVinyl || fx == KnobTapeEmu) emulator_set(n, v);
    else if (KnobAkai::decoded(fx)) akai.set(n, v);
    else if (fx == KnobFlanger) flanger.set(n, v);
    else if (fx == KnobPhaser) phaser.set(n, v);
    else if (fx == KnobTubeDrive) tube.set(n, v);
    else if (fx == KnobEnsemble) ensemble.set(n, v);
    else if (fx == KnobMultiChorus) chorus.set(n, v);
    else if (fx == KnobNoiseGate) gate.set(n, v);
    else if (fx == KnobTransient) { if (n < 5) transient.set(n, v); }
    else if (fx == KnobPumper) pumper.set(n, v);
    else if (fx == KnobSoftClipper) clipper.set(n, v);
    else if (fx == KnobBPFilter) bp.set(n, v);
    else if (fx == KnobLimiter) limiter.set(n, v);
    else if (fx == KnobAmpSim) { if (n < 11) amp.set(n, v); }
    else if (fx == KnobDelay) delay.set(n, v);
    else if (fx == KnobSpring) spring.set(n, v);
    else if (fx == KnobDiffDelay) diff.set(n, v);
    else if (is_reverb(fx)) reverb.set(n, v);
}

void KnobAir::process(float* l, float* r, unsigned n) {
    ringing_ = false;
    const double pos = pos_; // the beats at the first frame here
    pos_ += double(n) * (bpm_ / 60.0 / double(rate));
    if (fx == ~0u) return;
    if (fx == KnobVinyl || fx == KnobTapeEmu) { // the JUCE host gives the part the whole buffer
        for (unsigned at = 0; at < n; at += emulator_block) emu.process(l + at, r + at, std::min(n - at, emulator_block));
        return;
    }
    if (KnobAkai::decoded(fx)) {
        akai.process(l, r, n);
        if (fx == KnobTapeDelay) // its echoes (Feedbk up to 1.2) ring on as a delay's
            for (unsigned f = 0; f < n && !ringing_; ++f) ringing_ = std::fabs(l[f]) > 1e-6f || std::fabs(r[f]) > 1e-6f;
        return;
    }
    unsigned at = 0;
    while (at < n) {
        const unsigned m = std::min(n - at, block - phase64);
        const bool start = phase64 == 0, end = phase64 + m == block;
        if (fx == KnobFlanger) flanger.process(l + at, r + at, m, start);
        else if (fx == KnobPhaser) phaser.process(l + at, r + at, m, start, end);
        else if (fx == KnobTubeDrive) tube.process(l + at, r + at, m, start);
        else if (fx == KnobEnsemble) ensemble.process(l + at, r + at, m, start);
        else if (fx == KnobMultiChorus) chorus.process(l + at, r + at, m, start);
        else if (fx == KnobTransient) transient.process(l + at, r + at, m, start);
        else if (fx == KnobPumper) pumper.process(l + at, r + at, m, pos + (double(at) - double(phase64)) * pumper.bpf, phase64);
        else if (fx == KnobSoftClipper) clipper.process(l + at, r + at, m, start);
        else if (fx == KnobBPFilter) bp.process(l + at, r + at, m, start);
        else if (fx == KnobLimiter) limiter.process(l + at, r + at, m, start);
        else if (fx == KnobAmpSim) amp.process(l + at, r + at, m, start);
        else if (fx == KnobDelay) delay.process(l + at, r + at, m, start, end);
        else if (fx == KnobSpring) spring.process(l + at, r + at, m, start);
        else if (fx == KnobDiffDelay) diff.process(l + at, r + at, m, start);
        else if (is_reverb(fx)) reverb.process(l + at, r + at, m, start, end);
        else gate.process(l + at, r + at, m);
        phase64 = end ? 0 : phase64 + m;
        at += m;
    }
    if (fx == KnobDelay || fx == KnobSpring || fx == KnobDiffDelay || is_reverb(fx))
        for (unsigned f = 0; f < n && !ringing_; ++f) ringing_ = std::fabs(l[f]) > 1e-6f || std::fabs(r[f]) > 1e-6f;
}

} // namespace melodee::stock
