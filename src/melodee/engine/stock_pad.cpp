// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/engine/stock_pad.h"
#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>

namespace melodee::stock {

const FilterTables& filter_tables(float rate) {
    // Found without a lock (the audio thread's voices); made under one, once a rate, and kept for good.
    static std::array<std::atomic<const FilterTables*>, 16> made {};
    for (const auto& m : made)
        if (const FilterTables* t = m.load(std::memory_order_acquire); t && t->rate == rate) return *t;
    static std::mutex lock;
    std::lock_guard<std::mutex> hold(lock);
    for (const auto& m : made)
        if (const FilterTables* t = m.load(std::memory_order_acquire); t && t->rate == rate) return *t;
    auto t = std::make_unique<FilterTables>();
    t->rate = rate;
    const double sr = rate, top = std::min(20000.0, sr * 0.5) / 20.0, two_pi = 6.283185307179586;
    for (unsigned i = 0; i <= 1024; ++i) {
        const double x = double(float(i * (1.0 / 1024))), hz = std::pow(top, x) * 20.0;
        const double half = hz * 0.5 * two_pi / sr; // the 2-pole's angle: half the frame's
        t->two_pole[i] = std::sin(half) == 0 ? 0.0f : float(2.0 * (1.0 - std::cos(half)) / std::sin(half));
        const double w = hz * two_pi / sr;
        t->one_pole[i] = std::cos(w) == 0 ? 0.0f : float((1.0 - std::sin(w)) / std::cos(w));
        const double c = std::cos(w);
        t->low_one[i] = float(1.0 - ((2.0 - c) - std::sqrt((3.0 - c) * (1.0 - c))));
        t->ladder[i] = float(1.0 - std::exp(hz * 0.5 * -two_pi / sr));
    }
    t->glide = float(std::exp(-two_pi * (1000.0 / (sr * 1.5))));
    for (auto& m : made)
        if (!m.load(std::memory_order_relaxed)) { m.store(t.get(), std::memory_order_release); return *t.release(); }
    static FilterTables spare; // more rates than places: the last one asked for (not met in practice)
    spare = *t;
    return spare;
}

float table_at(const std::array<float, 1025>& table, float cutoff) {
    const float at = std::clamp(cutoff, 0.0f, 1.0f) * 1024.0f;
    const int i = int(at);
    const int j = (i + 1) & ~((i >> 10) & 1); // the last point twice
    return table[size_t(i)] + (at - float(i)) * (table[size_t(j)] - table[size_t(i)]);
}

namespace {
using K = FilterKind;
// Stages of a kind's state-variable filter (1 for the 2-pole types).
unsigned stages(K kind) {
    switch (kind) {
    case K::Lp4: case K::Hp4: case K::Bp4: case K::Bs4: case K::Bb4: return 2;
    case K::Lp6: case K::Hp6: case K::Bp6: case K::Bs6: case K::Bb6: return 3;
    case K::Lp8: case K::Hp8: case K::Bp8: case K::Bs8: case K::Bb8: return 4;
    default: return 1;
    }
}
} // namespace

FilterKind kind_of_type(int type) {
    static constexpr K kinds[] {K::Off, K::Lp1, K::Lp2, K::Lp4, K::Lp6, K::Lp8, K::Hp1, K::Hp2, K::Hp4, K::Hp6, K::Hp8,
                                K::Bp2, K::Bp4, K::Bp6, K::Bp8, K::Bs2, K::Bs4, K::Bs6, K::Bs8, K::Bb2, K::Bb4, K::Bb6, K::Bb8,
                                K::Model1, K::Model2, K::Model3, K::Vocal1, K::Vocal2, K::Vocal3};
    if (type == 29) return K::Classic;
    return type > 0 && type < int(std::size(kinds)) ? kinds[type] : K::Off;
}

void Filter::coefficients(float cutoff, float reso, float& g_out, float& k_out, float& d_out) const {
    if (type == FilterKind::Hp1) { g_out = table_at(tables->one_pole, cutoff); k_out = d_out = 0; return; }
    if (type == FilterKind::Lp1) { g_out = table_at(tables->low_one, cutoff); k_out = d_out = 0; return; }
    const float gg = table_at(tables->two_pole, cutoff);
    const unsigned n = stages(type);
    const float q = type == FilterKind::Classic ? reso * 15.0f + 0.8543307185173035f
                  : n == 2 ? std::sqrt(reso * 7.5f + 0.5f) : n == 3 ? std::pow(reso * 7.5f + 0.5f, 1.0f / 3.0f)
                  : n == 4 ? std::pow(reso * 7.5f + 0.5f, 0.25f) : reso * 7.5f + 0.5f;
    const float kk = 1.0f / q, h = gg * 0.5f;
    g_out = gg; k_out = kk; d_out = 1.0f / (h * (kk + h) + 1.0f);
}

namespace {
bool is_vocal(FilterKind kind) { return kind == FilterKind::Vocal1 || kind == FilterKind::Vocal2 || kind == FilterKind::Vocal3; }
bool is_model(FilterKind kind) { return kind == FilterKind::Model1 || kind == FilterKind::Model2 || kind == FilterKind::Model3; }
} // namespace

// Vocal 1-3 (FilterS80's 0x26a4370, 0x26a4520, 0x26a41d0): four bands, band n at cutoff x slope + offset on the
// two-pole table, all with k = 1 / (0.5 + 7.5 reso); a band at 0 takes the band before's values. No glide.
void Filter::vocal_coefficients(float cutoff, float reso) {
    static constexpr float places[3][4][2] {
        {{0x1.07f17ap-1f, 0x1.87df3cp-3f}, {0x1.00e102p-1f, 0x1.5e51fep-2f}, {0x1.a7e7a0p-2f, 0x1.eb4ad0p-2f}, {0, 0}},
        {{0x1.1a458ep-1f, 0}, {0x1.8770b4p-1f, 0x1.7c9772p-4f}, {0x1.5103b4p-1f, 0x1.ee7062p-3f}, {0, 0}},
        {{0x1.29c268p-1f, 0}, {0x1.29c268p-1f, 0x1.45b6fcp-3f}, {0x1.29c268p-1f, 0x1.dd29dcp-3f}, {0x1.29c268p-1f, 0x1.2075ccp-2f}}};
    const auto& p = places[type == FilterKind::Vocal1 ? 0 : type == FilterKind::Vocal2 ? 1 : 2];
    vk = 1.0f / std::fma(reso, 7.5f, 0.5f);
    for (unsigned n = 0; n < 4; ++n) {
        const float place = std::fma(cutoff, p[n][0], p[n][1]);
        if (n == 3 && place == 0) { vg[3] = vg[2]; vd[3] = vd[2]; break; }
        const float at = place * 1024.0f;
        const int i = int(at), j = (i + 1) & ~((i >> 10) & 1);
        const auto& t = tables->two_pole;
        vg[n] = std::fma(at - float(i), t[size_t(j)] - t[size_t(i)], t[size_t(i)]);
        const float h = vg[n] * 0.5f;
        vd[n] = 1.0f / std::fma(h, vk + h, 1.0f);
    }
}

// Vocal 1-3 a frame on one side (0x26a1840): each band two half steps; out the first half step's band passes x gain.
float Filter::vocal(Side& s, float x) const {
    static constexpr float gains[3][4] {{1.0f, 0.4f, 0.2f, 0}, {0.6f, 0.3f, 0.2f, 0}, {0.6f, 0.3f, 0.2f, 0.1f}};
    const auto& gain = gains[type == FilterKind::Vocal1 ? 0 : type == FilterKind::Vocal2 ? 1 : 2];
    float p[4];
    for (unsigned n = 0; n < 4; ++n) {
        const float g = vg[n], dg = vd[n] * g, kg = vk + g;
        float& lp = s.a[n];
        float& bp = s.b[n];
        const float hp1 = std::fma(-kg, bp, x - lp);
        lp = std::fma(g, bp, lp);
        const float bp1 = std::fma(hp1, dg, bp);
        p[n] = bp1 * gain[n];
        const float hp2 = std::fma(-kg, bp1, x - lp);
        lp = std::fma(g, bp1, lp);
        bp = std::fma(hp2, dg, bp1);
    }
    return (p[0] + p[2]) + (p[1] + p[3]);
}

// Model 1-3's coefficients (FilterS80's 0x26a4120, 0x26a47d0, 0x269e990).
void Filter::model_coefficients(float cutoff, float reso, float& c0, float& c1, float& c2) const {
    const float at = cutoff * 1024.0f;
    const int i = int(at), j = (i + 1) & ~((i >> 10) & 1);
    if (type == FilterKind::Model2) { // the 4-pole state-variable filter's g, k and d
        const auto& t = tables->two_pole;
        const float g = std::fma(at - float(i), t[size_t(j)] - t[size_t(i)], t[size_t(i)]);
        const float k = 1.0f / std::sqrt(std::fma(reso, 7.5f, 0.5f)), h = g * 0.5f;
        c0 = g; c1 = k; c2 = 1.0f / std::fma(h, k + h, 1.0f);
        return;
    }
    const auto& t = tables->ladder;
    const float v = std::fma(at - float(i), t[size_t(j)] - t[size_t(i)], t[size_t(i)]), end = t[1024];
    if (type == FilterKind::Model1) { // 4 stages: feedback -4.5 reso (1 + 0.75 v), its loss made up at 0.0125
        const float top = std::fma(end, 0.75f, 1.0f) * -4.5f;
        c0 = float(double(v) * 0.970282516562793);
        c1 = std::fma(v, 0.75f, 1.0f) * (reso * -4.5f);
        c2 = std::fma(-(c1 / top), 0.0125f, 1.0f);
    } else { // Model 3, 3 stages: feedback -9.1 reso (1 + w)^2, w = 0.5537 v, made up at 0.035
        const float e = float(double(end) * 0.553724512128594) + 1.0f;
        const float top = (e * -0x1.233332p+3f) * e;
        c0 = float(double(v) * 0.553724512128594);
        const float w = c0 + 1.0f;
        c1 = (w * (reso * -0x1.233332p+3f)) * w;
        c2 = std::fma(-(c1 / top), 0.035f, 1.0f);
    }
}

// Model 1-3 a frame on both sides (0x26a1ec0, 0x26a1b30, 0x26a1c70); the coefficients glide first.
void Filter::model(float& left, float& right) {
    const float a = tables->glide;
    for (unsigned n = 0; n < 3; ++n) mc[n] = (std::fma(a, mc[n] - mc_to[n], mc_to[n]) + 1e-18f) - 1e-18f;
    float* io[2] {&left, &right};
    constexpr float up = 1073741824.0f, down = 1.0f / 1073741824.0f;
    auto clip = [](float v) { return std::min(1073741824.0f, std::max(-1073741824.0f, v)); };
    for (unsigned side = 0; side < 2; ++side) {
        float* s = ms[side];
        if (type == FilterKind::Model2) {
            const float g = mc[0], kg = -(mc[1] + mc[0]), dg = mc[2] * mc[0], x = *io[side];
            const float c1 = 0x1.633866p-4f, c2 = 0x1.715476p-2f; // 0.0867237, 0.3606738
            float& lpa = s[2]; float& bpa = s[0]; float& lpb = s[3]; float& bpb = s[1];
            const float shaped1 = std::fma(lpa, std::fma(lpa, std::fma(lpa, c1, c2), 1.0f), -lpb);
            const float hpa1 = std::fma(bpa, kg, x - lpa);
            lpa = std::fma(bpa, g, lpa);
            lpb = std::fma(bpb, g, lpb);
            *io[side] = lpb;
            const float hpb1 = std::fma(bpb, kg, shaped1);
            const float shaped2 = std::fma(std::fma(std::fma(lpa, c1, c2), lpa, 1.0f), lpa, -lpb);
            bpb = std::fma(hpb1, dg, bpb);
            bpa = std::fma(hpa1, dg, bpa);
            const float hpb2 = std::fma(bpb, kg, shaped2);
            lpb = std::fma(bpb, g, lpb);
            const float hpa2 = std::fma(bpa, kg, x - lpa);
            lpa = std::fma(bpa, g, lpa);
            bpb = std::fma(hpb2, dg, bpb);
            bpa = std::fma(hpa2, dg, bpa);
            continue;
        }
        const float c0 = mc[0], fb = mc[1], gain = mc[2], one = 1.0f - c0, x = *io[side] * up;
        if (type == FilterKind::Model1) {
            const float p = ((c0 * c0) * c0) * c0, s1 = std::fma(p, fb, one);
            const float sum = (s[1] + s[0]) + s[2];
            const float aa = std::fma(sum, one, x);
            const float b = std::fma(s[3], fb, std::fma(s[0], one, x));
            const float e = std::fma(b, one, x);
            const float f = std::fma(s[1], one, b);
            const float y1 = clip(std::fma(aa, p, s[3] * s1) * gain);
            const float hh = std::fma(s[2], one, f);
            const float v7 = std::fma((f + b) + hh, one, x);
            const float s0 = std::fma(y1, fb, e);
            const float y2 = clip(std::fma(v7, p, y1 * s1) * gain);
            s[0] = s0; s[1] = std::fma(f, one, s0); s[2] = std::fma(hh, one, s[1]); s[3] = y2;
            *io[side] = y2 * down;
        } else {
            const float p = (c0 * c0) * c0, s2 = std::fma(p, fb, one);
            const float sum = s[0] + s[1];
            const float v28 = std::fma(sum, one, x);
            const float v26 = std::fma(s[2], fb, std::fma(s[0], one, x));
            const float v25 = std::fma(v26, one, x);
            const float v27 = v26 + std::fma(s[2], fb, v28);
            const float y1 = clip(std::fma(v28, p, s[2] * s2) * gain);
            const float v4 = std::fma(v27, one, x);
            const float y2 = clip(std::fma(v4, p, y1 * s2) * gain);
            s[0] = std::fma(y1, fb, v25); s[1] = std::fma(y1, fb, v4); s[2] = y2;
            *io[side] = y2 * down;
        }
    }
}

void Filter::start(FilterKind kind, float cutoff, float reso, float rate, bool single) {
    type = kind;
    one_channel = single;
    tables = &filter_tables(rate);
    sides[0] = sides[1] = Side {};
    if (type == FilterKind::Off) return;
    if (is_vocal(type)) { vocal_coefficients(cutoff, reso); return; }
    if (is_model(type)) {
        model_coefficients(cutoff, reso, mc_to[0], mc_to[1], mc_to[2]);
        for (unsigned n = 0; n < 3; ++n) mc[n] = mc_to[n];
        for (auto& s : ms) for (auto& v : s) v = 0;
        return;
    }
    coefficients(cutoff, reso, g_to, k_to, d_to);
    g = g_to; k = k_to; d = d_to;
}

void Filter::aim(float cutoff, float reso) {
    if (is_vocal(type)) vocal_coefficients(cutoff, reso);
    else if (is_model(type)) model_coefficients(cutoff, reso, mc_to[0], mc_to[1], mc_to[2]);
    else if (type != FilterKind::Off) coefficients(cutoff, reso, g_to, k_to, d_to);
}

float Filter::run(Side& s, float x, float gg, float kk, float dd) const {
    const float dg = dd * gg, c = 1.0f - (kk + gg) * dg;
    switch (type) {
    case FilterKind::Classic:
    case FilterKind::Lp2:
    case FilterKind::Bp2:
    case FilterKind::Hp2: { // one stage; the first half step takes the mean of this frame and the last half step's
        s.m = (s.m + x) * 0.5f;
        const float p = s.b1 + gg * s.a1;
        const float a = dg * (s.m - s.b1) + c * s.a1;
        const float out = type == FilterKind::Bp2 ? a : type == FilterKind::Hp2 ? (one_channel ? x - kk * a - p : s.m - p - kk * a) : p;
        s.b1 = p + gg * a;
        s.a1 = dg * (x - p) + c * a;
        return out;
    }
    case FilterKind::Lp4: { // two stages, the second fed the first's low pass; both half steps take the frame
        const float p2 = s.b2 + gg * s.a2, p1 = s.b1 + gg * s.a1;
        const float a2 = dg * (s.b1 - s.b2) + c * s.a2, a1 = dg * (x - s.b1) + c * s.a1;
        s.b1 = a1 * gg + p1; s.b2 = a2 * gg + p2;
        s.a1 = dg * (x - p1) + c * a1; s.a2 = dg * (p1 - p2) + c * a2;
        return p2;
    }
    case FilterKind::Hp4: { // the second stage fed the first's high pass
        s.m = (s.m + x) * 0.5f;
        const float p1 = s.b1 + gg * s.a1, p2 = s.b2 + gg * s.a2;
        const float h1 = s.m - kk * s.a1 - s.b1;
        const float a1 = dg * (s.m - s.b1) + c * s.a1;
        const float a2 = dg * (h1 - s.b2) + c * s.a2;
        const float h2 = x - kk * a1 - p1;
        const float out = h2 - kk * a2 - p2;
        s.a1 = dg * (x - p1) + c * a1; s.b1 = a1 * gg + p1;
        s.a2 = dg * (h2 - p2) + c * a2; s.b2 = a2 * gg + p2;
        return out;
    }
    case FilterKind::Bp4: { // the second stage fed the first's band pass
        s.m = (s.m + x) * 0.5f;
        const float p1 = s.b1 + gg * s.a1, p2 = s.b2 + gg * s.a2;
        const float a1 = dg * (s.m - s.b1) + c * s.a1;
        const float a2 = dg * (s.a1 - s.b2) + c * s.a2;
        s.b1 = a1 * gg + p1; s.a1 = dg * (x - p1) + c * a1;
        s.b2 = a2 * gg + p2; s.a2 = dg * (a1 - p2) + c * a2;
        return a2;
    }
    case FilterKind::Hp1: { // y = c y + (1 + c) / 2 (x - x1)
        s.y = gg * s.y + (x - s.x1) * 0.5f * (gg + 1.0f);
        s.x1 = x;
        return s.y;
    }
    case FilterKind::Lp1: { // y = y2 + g (x + (1 - g) x1 + (g - 2) y2), y2 two frames back
        const float y = s.y2 + (x + (1.0f - gg) * s.x1 + (gg - 2.0f) * s.y2) * gg;
        s.y2 = s.y; s.y = y; s.x1 = x;
        return y;
    }
    case FilterKind::Off: break;
    default: return cascade(s, x, gg, kk, dd);
    }
    return x;
}

// Stage i's band pass a and low pass b, two half steps a frame: the first fed the mean of this frame and the last half
// step's (the low pass: the frame), the second the frame; each stage fed the one before's output of its kind (Band
// Stop and Boost: the input less k times, or plus, the stages' band passes so far).
float Filter::cascade(Side& s, float x, float gg, float kk, float dd) const {
    const unsigned n = stages(type);
    const float dg = dd * gg, c = 1.0f - (kk + gg) * dg;
    std::array<float, 4> p {}, a1 {};
    switch (type) {
    case K::Lp6: case K::Lp8: {
        for (unsigned i = 0; i < n; ++i) p[i] = s.b[i] + gg * s.a[i];
        for (unsigned i = 0; i < n; ++i) a1[i] = dg * ((i ? s.b[i - 1] : x) - s.b[i]) + c * s.a[i];
        for (unsigned i = 0; i < n; ++i) {
            s.b[i] = a1[i] * gg + p[i];
            s.a[i] = dg * ((i ? p[i - 1] : x) - p[i]) + c * a1[i];
        }
        return p[n - 1];
    }
    case K::Hp6: case K::Hp8: {
        s.m = (s.m + x) * 0.5f;
        float u = s.m;
        for (unsigned i = 0; i < n; ++i) {
            p[i] = s.b[i] + gg * s.a[i];
            a1[i] = dg * (u - s.b[i]) + c * s.a[i];
            u = u - kk * s.a[i] - s.b[i];
        }
        float v = x;
        for (unsigned i = 0; i < n; ++i) {
            const float h = v - kk * a1[i] - p[i];
            s.a[i] = dg * (v - p[i]) + c * a1[i];
            s.b[i] = a1[i] * gg + p[i];
            v = h;
        }
        return v;
    }
    case K::Bp6: case K::Bp8: {
        s.m = (s.m + x) * 0.5f;
        for (unsigned i = 0; i < n; ++i) {
            p[i] = s.b[i] + gg * s.a[i];
            a1[i] = dg * ((i ? s.a[i - 1] : s.m) - s.b[i]) + c * s.a[i];
        }
        for (unsigned i = 0; i < n; ++i) {
            s.b[i] = a1[i] * gg + p[i];
            s.a[i] = dg * ((i ? a1[i - 1] : x) - p[i]) + c * a1[i];
        }
        return a1[n - 1];
    }
    default: { // Band Stop (the input less k a) and Band Boost (plus a)
        const bool boost = type == K::Bb2 || type == K::Bb4 || type == K::Bb6 || type == K::Bb8;
        s.m = (s.m + x) * 0.5f;
        float u = s.m;
        for (unsigned i = 0; i < n; ++i) {
            p[i] = s.b[i] + gg * s.a[i];
            a1[i] = dg * (u - s.b[i]) + c * s.a[i];
            u = boost ? u + s.a[i] : u - s.a[i] * kk;
        }
        float v = x, out = n == 1 && !one_channel ? s.m : x; // one stage, two channels: the output from the mean, as High 2's
        for (unsigned i = 0; i < n; ++i) {
            out = boost ? out + a1[i] : out - a1[i] * kk;
            const float next = boost ? v + a1[i] : v - a1[i] * kk;
            s.a[i] = dg * (v - p[i]) + c * a1[i];
            s.b[i] = a1[i] * gg + p[i];
            v = next;
        }
        return out;
    }
    }
}

void Filter::process(float& left, float& right) {
    if (type == FilterKind::Off) return;
    if (is_vocal(type)) { left = vocal(sides[0], left); right = vocal(sides[1], right); return; }
    if (is_model(type)) { model(left, right); return; }
    const float a = tables->glide;
    g = a * (g - g_to) + g_to; k = a * (k - k_to) + k_to; d = a * (d - d_to) + d_to;
    left = run(sides[0], left, g, k, d);
    right = run(sides[1], right, g, k, d);
}

} // namespace melodee::stock
