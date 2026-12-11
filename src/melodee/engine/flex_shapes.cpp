// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/engine/flex_shapes.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace melodee {
namespace {

// The stock app's fifteen shapes as it plays them (sample-purist reference/session-1/FINDINGS.md, "Flex Beat"):
// breakpoints {x quarters, value, tension, mode}, in its order.
constexpr FlexPoint snare_repeat_time[] {{0.0, 1.0f, 0.0f, 2}, {2.0, 0.875f, 0.0f, 2}, {2.75, 0.78125f, 0.0f, 2},
    {3.5, 0.6875f, 0.0f, 2}, {4.0, 0.6875f, 0.0f, 2}};
constexpr FlexPoint snare_repeat_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint scratch_1_time[] {{0.0, 1.0f, 0.0f, 2}, {3.0, 1.0f, -1.0f, 6}, {3.125, 1.0f, -1.0f, 6},
    {3.5, 0.9375f, -1.0f, 6}, {3.625, 0.9375f, -0.03999999910593033f, 0}, {4.0, 0.8828125f, -1.0f, 6}};
constexpr FlexPoint scratch_1_volume[] {{0.0, 1.0f, 0.0f, 2}, {3.125, 0.0f, -1.0f, 2}, {3.25, 1.0f, -1.0f, 2},
    {3.375, 0.0f, -1.0f, 2}, {3.5, 1.0f, -1.0f, 2}, {3.625, 0.0f, -1.0f, 2}, {3.75, 1.0f, -1.0f, 2},
    {3.875, 0.0f, -1.0f, 2}, {4.0, 0.0f, 0.0f, 2}};
constexpr FlexPoint scratch_2_time[] {{0.0, 1.0f, 0.0f, 2}, {0.125, 1.0f, -1.0f, 6}, {1.0, 0.875f, -1.0f, 6},
    {1.1328125, 0.873046875f, -1.0f, 6}, {2.0, 0.75f, -1.0f, 6}, {2.109375, 0.751953125f, -1.0f, 6},
    {3.0, 0.625f, -1.0f, 6}, {3.1328125, 0.623046875f, -1.0f, 6}, {4.0, 0.5f, -1.0f, 6}};
constexpr FlexPoint scratch_2_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint slow_pattern_time[] {{0.0, 1.0f, 0.0f, 2}, {0.75, 0.90625f, 0.0f, 2}, {1.0, 1.0f, 0.0f, 2},
    {1.75, 0.90625f, 0.0f, 2}, {2.5, 0.984375f, 0.0f, 2}, {2.625, 0.96875f, -0.3100001811981201f, 2},
    {2.75, 0.953125f, -0.3100001811981201f, 2}, {2.875, 0.9375f, -0.3100001811981201f, 2}, {3.0, 1.0f, 0.0f, 2},
    {4.0, 0.96875f, -0.3100001811981201f, 0}};
constexpr FlexPoint slow_pattern_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint beat_roll_time[] {{0.0, 1.0f, 0.0f, 2}, {1.125, 0.984375f, 0.0f, 2}, {1.25, 0.96875f, 0.0f, 2},
    {1.5, 0.9375f, 0.0f, 2}, {1.75, 0.90625f, 0.0f, 2}, {2.0, 1.0f, 0.0f, 2}, {2.25, 0.84375f, 0.0f, 2},
    {2.5, 1.0f, 0.0f, 2}, {3.25, 0.9375f, 0.0f, 2}, {3.5, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint beat_roll_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint trance_gate_time[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint trance_gate_volume[] {{0.0, 1.0f, 0.0f, 2}, {0.125, 0.0f, 0.39000046253204346f, 2},
    {0.25, 1.0f, 0.39000046253204346f, 2}, {0.625, 0.0f, 0.39000046253204346f, 2},
    {0.75, 1.0f, 0.39000046253204346f, 2}, {0.875, 0.0f, 0.39000046253204346f, 2},
    {1.0, 1.0f, 0.39000046253204346f, 2}, {1.125, 0.0f, 0.39000046253204346f, 2},
    {1.25, 1.0f, 0.28499990701675415f, 2}, {1.375, 0.0f, 0.28499990701675415f, 2},
    {1.5, 1.0f, 0.39000046253204346f, 2}, {1.875, 0.0f, 0.0f, 2}, {2.0, 1.0f, 0.39000046253204346f, 2},
    {2.125, 0.0f, 0.39000046253204346f, 2}, {2.25, 1.0f, 0.28499990701675415f, 2},
    {2.3125, 0.0f, 0.28499990701675415f, 2}, {2.375, 1.0f, 0.28499990701675415f, 2},
    {2.4375, 0.0f, 0.28499990701675415f, 2}, {2.5, 1.0f, 0.39000046253204346f, 2},
    {2.875, 0.0f, 0.28499990701675415f, 2}, {3.0, 1.0f, 0.39000046253204346f, 2},
    {3.125, 0.0f, 0.39000046253204346f, 2}, {3.25, 1.0f, 0.39000046253204346f, 2},
    {3.375, 0.0f, 0.39000046253204346f, 2}, {3.5, 1.0f, 0.39000046253204346f, 2},
    {3.625, 0.0f, 0.39000046253204346f, 2}, {3.75, 1.0f, 0.0f, 2}, {3.875, 0.0f, 0.0f, 2}, {4.0, 0.0f, 0.0f, 2}};
constexpr FlexPoint rewind_time[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 0.0f, 0.5000004172325134f, 7}};
constexpr FlexPoint rewind_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint juggle_1_time[] {{0.0, 1.0f, 0.0f, 2}, {0.5, 0.9375f, 0.0f, 2}, {1.0, 1.0f, 0.0f, 2},
    {2.5, 1.0f, 0.0f, 2}, {2.5, 0.875f, 0.0f, 2}, {3.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint juggle_1_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint juggle_2_time[] {{0.0, 1.0f, 0.0f, 2}, {0.5, 0.9375f, 0.0f, 2}, {0.75, 0.90625f, 0.0f, 2},
    {1.0, 1.0f, 0.0f, 2}, {1.75, 0.78125f, 0.0f, 2}, {2.25, 1.0f, 0.0f, 2}, {2.75, 0.90625f, 0.0f, 2},
    {3.25, 0.96875f, 0.0f, 2}, {3.5, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint juggle_2_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint juggle_3_time[] {{0.0, 1.0f, 0.0f, 2}, {0.25, 0.96875f, -0.23500001430511475f, 2},
    {0.75, 0.90625f, -0.23500001430511475f, 2}, {1.0, 1.0f, -0.23500001430511475f, 2}, {2.0, 0.9375f, 0.0f, 2},
    {2.5, 1.0f, 0.0f, 2}, {3.5, 0.9375f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint juggle_3_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint juggle_4_time[] {{0.0, 1.0f, 0.0f, 2}, {0.0625, 0.9921875f, -0.23500001430511475f, 2},
    {0.125, 0.984375f, -0.23500001430511475f, 2}, {0.1875, 0.9765625f, -0.23500001430511475f, 2},
    {0.25, 0.96875f, -0.23500001430511475f, 2}, {0.375, 0.953125f, -0.23500001430511475f, 2},
    {0.5, 0.9375f, -0.23500001430511475f, 2}, {0.75, 0.90625f, -0.23500001430511475f, 2},
    {1.0, 1.0f, -0.23500001430511475f, 2}, {1.75, 0.96875f, 0.0f, 2}, {2.0, 1.0f, 0.0f, 2}, {2.5, 1.0f, 0.0f, 2},
    {2.5625, 0.9921875f, 0.0f, 2}, {2.625, 0.984375f, 0.0f, 2}, {2.6875, 0.9765625f, 0.0f, 2},
    {2.75, 0.96875f, 0.0f, 2}, {2.875, 0.953125f, 0.0f, 2}, {3.0, 1.0f, 0.0f, 2}, {3.5, 1.0f, 0.0f, 2},
    {3.5, 0.9375f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint juggle_4_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint scratch_3_time[] {{0.0, 1.0f, 0.0f, 2}, {0.125, 1.0f, -1.0f, 6}, {0.5, 0.9375f, -1.0f, 6},
    {0.625, 0.9375f, -1.0f, 6}, {1.0, 0.875f, -1.0f, 6}, {1.0, 1.0f, 0.0f, 2}, {2.5, 1.0f, 0.0f, 0},
    {2.625, 1.0f, 0.0f, 6}, {3.0, 0.9375f, -1.0f, 6}, {3.0, 1.0f, 0.0f, 6}, {4.0, 1.0f, -1.0f, 0}};
constexpr FlexPoint scratch_3_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint scratch_4_time[] {{0.0, 1.0f, 0.0f, 2}, {1.0, 0.90625f, -0.23500001430511475f, 0},
    {1.0, 1.0f, 0.0f, 0}, {3.0, 0.9375f, -0.24500015377998352f, 2}, {3.5, 1.0f, -0.24500015377998352f, 2},
    {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint scratch_4_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint rev_pattern_time[] {{0.0, 1.0f, 0.0f, 2}, {1.0, 0.75f, 0.0f, 0}, {1.0, 1.0f, 0.0f, 0},
    {3.25, 0.96875f, 0.0f, 2}, {3.5, 0.9375f, 0.0f, 2}, {3.75, 0.90625f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint rev_pattern_volume[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint gate_time[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, -0.19499999284744263f, 0}};
constexpr FlexPoint gate_volume[] {{0.0, 1.0f, 0.0f, 2}, {0.125, 0.0f, 0.0f, 2}, {0.25, 1.0f, 0.0f, 2},
    {0.375, 0.0f, 0.0f, 2}, {0.5, 1.0f, 0.0f, 2}, {0.625, 0.0f, 0.0f, 2}, {0.75, 1.0f, 0.0f, 2},
    {0.875, 0.0f, 0.0f, 2}, {1.0, 1.0f, 0.0f, 2}, {1.375, 0.0f, -1.0f, 2}, {1.5, 1.0f, -1.0f, 2},
    {1.875, 0.0f, -1.0f, 2}, {2.0, 1.0f, -1.0f, 2}, {2.375, 0.0f, -1.0f, 2}, {2.5, 1.0f, -1.0f, 2},
    {2.625, 0.0f, -1.0f, 2}, {2.75, 1.0f, -1.0f, 2}, {2.875, 0.0f, -1.0f, 2}, {3.0, 1.0f, -1.0f, 2},
    {3.125, 0.0f, -1.0f, 2}, {3.25, 1.0f, -1.0f, 2}, {3.625, 0.0f, -1.0f, 2}, {3.75, 1.0f, -1.0f, 2},
    {4.0, 1.0f, 0.0f, 2}};
constexpr FlexPoint flat[] {{0.0, 1.0f, 0.0f, 2}, {4.0, 1.0f, 0.0f, 2}};

#define SHAPE(name, var) {name, var##_time, uint8_t(std::size(var##_time)), var##_volume, uint8_t(std::size(var##_volume))}
const FlexShape shapes[flex_shape_pads] {
    {"Empty", flat, 2, flat, 2},
    SHAPE("Snare Repeat", snare_repeat), SHAPE("Scratch 1", scratch_1), SHAPE("Scratch 2", scratch_2),
    SHAPE("Slow Pattern", slow_pattern), SHAPE("Beat Roll", beat_roll), SHAPE("Trance Gate", trance_gate),
    SHAPE("Rewind", rewind), SHAPE("Juggle 1", juggle_1), SHAPE("Juggle 2", juggle_2), SHAPE("Juggle 3", juggle_3),
    SHAPE("Juggle 4", juggle_4), SHAPE("Scratch 3", scratch_3), SHAPE("Scratch 4", scratch_4),
    SHAPE("Rev Pattern", rev_pattern), SHAPE("Gate", gate),
};
#undef SHAPE

// A breakpoint's curve worked out once, as the stock app works it out from the tension: `sign` 2 a straight line.
struct Curve { float sign = 2, k = 0, c = 0, cycles = 0; };
Curve curve_of(const FlexPoint& p) {
    Curve c;
    const float t = p.tension, a = std::fabs(t);
    c.sign = t > 0 ? 1.0f : t < 0 ? -1.0f : 0.0f;
    switch (p.mode) {
    case 0: case 1: {
        if (t == 0) { c.sign = 2; break; }
        const float e = std::exp(a * 13.81551f) - 1.0f; // e^(|tension| ln 10^6) - 1
        c.c = 1.0f / e;
        c.k = float(std::log(double(e) + 1.0));
        break;
    }
    case 6: {
        const float v = (1.0f - a * 0.6f) * 13.81551f;
        const double n = std::floor(double((std::exp(v) - 1.0f) * 0.001f) + 0.5);
        c.cycles = float(n) + 0.5f;
        if (n == 0 && c.sign > 0) c.sign = 2;
        break;
    }
    case 7:
        c.k = t;
        if (t == 0) c.sign = 2;
        break;
    default: break;
    }
    return c;
}

// How far (0-1) the envelope has come from the breakpoint before to `p`, `t` (0-1) of the way.
double shape_of(const FlexPoint& p, const Curve& c, double t) {
    if (c.sign == 2) return t;
    switch (p.mode) {
    case 2: return 0; // hold
    case 0:
        if (p.tension < 0) return (std::exp(t * double(c.k)) - 1) * double(c.c);
        return 1 - (std::exp((1 - t) * double(c.k)) - 1) * double(c.c);
    case 6: {
        const double z = double(c.cycles) * t;
        if (c.sign < 0) return (std::sin((z + 0.75) * 6.2831854820251465) + 1) * 0.5;
        const double u = z - 0.5;
        return std::fabs((u - std::floor(u)) * 2 - 1);
    }
    case 7: {
        const double u = c.sign > 0 ? 1 - t : t, u3 = u * u * u;
        return t - (u3 * u3 - u) * double(c.k);
    }
    default: return t;
    }
}

// Each shape's breakpoints' curves, worked out once (the first FlexShapes made, off the audio thread).
constexpr unsigned most_points = 32;
struct Curves { std::array<std::array<std::array<Curve, most_points>, 2>, flex_shape_pads> c {}; };
const Curves& curves() {
    static const Curves made = [] {
        Curves k;
        for (unsigned n = 0; n < flex_shape_pads; ++n) {
            for (unsigned i = 0; i < shapes[n].time_count && i < most_points; ++i) k.c[n][0][i] = curve_of(shapes[n].time[i]);
            for (unsigned i = 0; i < shapes[n].volume_count && i < most_points; ++i) k.c[n][1][i] = curve_of(shapes[n].volume[i]);
        }
        return k;
    }();
    return made;
}

// The envelope at x from segment `seg` on (the segment ending at points[seg]); `seg` follows x. `curve`: the
// breakpoints' curves, null to work each out.
float envelope_at(const FlexPoint* points, unsigned count, double x, unsigned& seg, const Curve* curve = nullptr) {
    if (x <= points[0].x) { seg = 1; return points[0].y; }
    if (seg < 1 || seg >= count || x < points[seg - 1].x) seg = 1;
    while (seg < count && x >= points[seg].x) ++seg;
    if (seg >= count) { seg = count - 1; return points[count - 1].y; }
    const FlexPoint& a = points[seg - 1];
    const FlexPoint& b = points[seg];
    const double span = b.x - a.x, t = span > 0 ? (x - a.x) / span : 1;
    return float(a.y + (b.y - a.y) * shape_of(b, curve ? curve[seg] : curve_of(b), t));
}

constexpr int64_t always = std::numeric_limits<int64_t>::min() / 2; // a Loop shape kept from before Play: every bar

} // namespace

const FlexShape& stock_flex_shape(unsigned pad) { return shapes[pad % flex_shape_pads]; }

float flex_envelope(const FlexPoint* points, unsigned count, double x) {
    unsigned seg = 1;
    return envelope_at(points, count, x, seg);
}

FlexShapes::FlexShapes() {
    curves(); // worked out here, not on the audio thread
    size = uint32_t(std::ceil(range_quarters * 2.0 * 96000.0)) + 8; // 8 quarters at 30 BPM at 96 kHz
    left.reset(new float[size]());
    right.reset(new float[size]());
}

void FlexShapes::clear() { fresh = 0; follow1 = follow2 = 1; }

void FlexShapes::pick(unsigned pad) { picked = int(pad % flex_shape_pads); }

unsigned FlexShapes::pad_in_bar(int64_t k) const {
    if (has_next && k >= next_from) return next_pad;
    if (!now_pad || k < now_from) return 0;
    return loop || k == now_from ? now_pad : 0;
}

// The history `back` frames before the newest (fractional), as the stock app reads it: 6 points, 5th order (z-form).
// What is not there yet reads as the newest frame; what came before clear() as silence.
float FlexShapes::read(const float* buffer, double back) const {
    back = std::min(back, double(size - 8));
    const double at = -back, base = std::floor(at), z = at - base - 0.5;
    const int64_t i = int64_t(base);
    auto y = [&](int64_t o) -> double {
        int64_t from_newest = i + o; // 0 the newest, -1 the one before
        if (from_newest > 0) from_newest = 0;
        if (-from_newest >= int64_t(fresh)) return 0;
        int64_t index = int64_t(write) + from_newest;
        if (index < 0) index += size;
        return buffer[size_t(index)];
    };
    const double e1 = y(-2) + y(3), o1 = y(-2) - y(3), e2 = y(-1) + y(2), o2 = y(-1) - y(2), e3 = y(0) + y(1), o3 = y(0) - y(1);
    const double c0 = 3 / 256.0 * e1 - 25 / 256.0 * e2 + 75 / 128.0 * e3;
    const double c1 = -3 / 128.0 * o1 + 61 / 384.0 * o2 - 87 / 64.0 * o3;
    const double c2 = -5 / 96.0 * e1 + 13 / 32.0 * e2 - 17 / 48.0 * e3;
    const double c3 = 5 / 48.0 * o1 - 11 / 16.0 * o2 + 37 / 24.0 * o3;
    const double c4 = 1 / 48.0 * e1 - 1 / 16.0 * e2 + 1 / 24.0 * e3;
    const double c5 = -1 / 24.0 * o1 + 5 / 24.0 * o2 - 5 / 12.0 * o3;
    return float(((((c5 * z + c4) * z + c3) * z + c2) * z + c1) * z + c0);
}

void FlexShapes::process(float* l, float* r, unsigned frames, bool playing, double song, double quarter, double bar, float rate) {
    quarter = std::max(quarter, 1.0);
    bar = std::max(bar, 0.25);
    // The sequencer starting, stopping or going back: a shape kept in Loop plays on from wherever it plays, a One Shot
    // one ends, a pad waiting for its bar is dropped.
    const int64_t bar_now = int64_t(std::floor(song / bar));
    if (playing != was_playing || (playing && bar_now < last_bar)) {
        if (now_pad && loop) now_from = always;
        else now_pad = 0;
        has_next = false;
    }
    was_playing = playing;
    last_bar = bar_now;
    if (picked >= 0) {
        const unsigned p = unsigned(picked);
        picked = -1;
        if (!playing) {
            now_pad = loop ? p : 0;
            now_from = always;
            has_next = false;
        } else if (quantize) {
            next_pad = p; next_from = bar_now + 1; has_next = true; // at the next bar
        } else {
            now_pad = p; now_from = bar_now; has_next = false; // at once, at its place in the bar
        }
    }
    const double up = std::exp(-4.605170185988091 / (2.0 * double(rate) * 0.001 * 0.7071067811865476));
    const double down = std::exp(-4.605170185988091 / (3.7 * double(rate) * 0.001 * 0.7071067811865476));
    const double frames_44k = double(rate) / 44100.0;
    const double lead_t = time_lead * frames_44k / quarter, lead_v = volume_lead * frames_44k / quarter; // in quarters
    const double range = range_quarters * quarter;
    const float dry = 1.0f - mix;
    for (unsigned f = 0; f < frames; ++f) {
        write = write + 1 == size ? 0 : write + 1;
        left[write] = l[f];
        right[write] = r[f];
        if (fresh < size) ++fresh;
        float time = 1, volume = 1;
        if (playing) {
            const double q = song + f / quarter;
            const double qt = q + lead_t, qv = q + lead_v;
            const int64_t kt = int64_t(std::floor(qt / bar)), kv = int64_t(std::floor(qv / bar));
            if (has_next && kt >= next_from) { now_pad = next_pad; now_from = next_from; has_next = false; }
            if (!loop && now_pad && kt > now_from && now_from != always) now_pad = 0; // One Shot: its bar is over
            if (const unsigned pt = pad_in_bar(kt)) {
                const auto& s = shapes[pt];
                time = envelope_at(s.time, s.time_count, (qt - double(kt) * bar) * 4 / bar, time_seg, curves().c[pt][0].data());
            }
            if (const unsigned pv = pad_in_bar(kv)) {
                const auto& s = shapes[pv];
                volume = envelope_at(s.volume, s.volume_count, (qv - double(kv) * bar) * 4 / bar, volume_seg, curves().c[pv][1].data());
            }
        }
        const double c = follow1 < volume ? up : down;
        follow1 = c * (follow1 - volume) + volume;
        follow2 = c * (follow2 - follow1) + follow1;
        if (std::fabs(follow2 - 1) < 1e-7 && volume == 1) follow1 = follow2 = 1;
        if (time == 1 && follow2 == 1) continue; // Empty, or a shape's place that changes nothing
        float wl = l[f], wr = r[f];
        if (time != 1) {
            const double back = (1 - double(time)) * range;
            wl = read(left.get(), back);
            wr = read(right.get(), back);
        }
        const float g = float(follow2) * mix;
        l[f] = l[f] * dry + wl * g;
        r[f] = r[f] * dry + wr * g;
    }
    const unsigned now = playing ? pad_in_bar(bar_now) : 0;
    heard.store(now, std::memory_order_relaxed);
}

} // namespace melodee
