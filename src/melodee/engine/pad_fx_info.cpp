// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/engine/pad_fx_info.h"
#include <cstdio>
#include <cmath>
#include <algorithm>

namespace melodee {
namespace {
const char* const speeds[] {"2 bars", "1 bar", "1/2", "1/4", "1/4T", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/64"};
const char* const divisions[] {"1/4", "1/4T", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/64"};
const char* const delay_times[] {"1/1", "1/2", "1/4D", "1/4", "1/4T", "1/8D", "1/8", "1/8T", "1/16D", "1/16", "1/16T",
                                 "1/32D", "1/32", "1/32T", "1/64D", "1/64", "1/64T"};
const char* const half_speeds[] {"x1.5", "x2", "x4"};
const char* const colors[] {"Cassette", "Flutter", "Tube Amp", "Vinyl", "Saturation", "Radio"};
const char* const delay_ranges[] {"Normal", "X-Feedback", "Ping-Pong"};
constexpr ParamInfo P(const char* label, int min, int max, int initial, Format format = Format::Percent, const char* const* choices = nullptr) {
    return {label, int16_t(min), int16_t(max), int16_t(initial), format, choices};
}
constexpr ParamInfo none {nullptr, 0, 0, 0, Format::Number, nullptr};
using K = PunchKind;
const PadFxInfo mpc[16] {
    {K::HalfSpeed, "Half Speed", {P("SPEED", 0, 2, 1, Format::Choice, half_speeds), P("MIX", 0, 100, 100), none}},
    {K::Chorus, "Chorus", {P("RATE", 40, 320, 120, Format::CentiHz), P("DEPTH", 0, 100, 60), P("FEEDBACK", 0, 100, 20)}},
    {K::Flanger, "Flanger", {P("RATE", 2, 1000, 50, Format::CentiHz), P("DEPTH", 0, 100, 70), P("FEEDBACK", 0, 100, 60)}},
    {K::Phaser, "Phaser", {P("FEEDBACK", 0, 100, 50), P("SPEED", 0, 10, 3, Format::Choice, speeds), P("RANGE", 0, 100, 70)}},
    {K::Comb, "Comb Filter", {P("SPEED", 0, 10, 2, Format::Choice, speeds), none, none}},
    {K::LpLfo, "LP Filter", {P("RESONANCE", 0, 100, 50), P("SPEED", 0, 10, 3, Format::Choice, speeds), P("RANGE", 0, 100, 70)}},
    {K::HpLfo, "HP Filter", {P("RESONANCE", 0, 100, 50), P("SPEED", 0, 10, 3, Format::Choice, speeds), P("RANGE", 0, 100, 70)}},
    {K::BpLfo, "BP Filter", {P("RESONANCE", 0, 100, 50), P("SPEED", 0, 10, 3, Format::Choice, speeds), P("RANGE", 0, 100, 70)}},
    {K::RingMod, "Ring Mod", {P("MAX FREQ", 40, 400, 180, Format::Hertz), none, none}},
    {K::LoFi, "LoFi", {P("BITCRUSH", 2, 24, 8, Format::Number), P("DECIMATOR", 0, 100, 40), none}},
    {K::Color, "Color", {P("MODE", 0, 5, 0, Format::Choice, colors), none, none}},
    {K::Granulator, "Granulator", {P("DENSITY", 1, 300, 40, Format::Number), P("FEEDBACK", 0, 100, 20), P("GRAIN LEN", 10, 200, 60, Format::Ms)}},
    {K::BeatRepeat, "Beat Repeat", {P("DIVISION", 0, 7, 4, Format::Choice, divisions), P("REVERSE", 0, 1, 0, Format::Switch), P("RESONANCE", 0, 100, 0)}},
    {K::RevStepper, "Rev Stepper", {P("DELAY TIME", 0, 7, 2, Format::Choice, divisions), P("REPEATS", 2, 8, 4, Format::Number), none}},
    {K::Delay, "Delay", {P("TIME", 0, 16, 6, Format::Choice, delay_times), P("FEEDBACK", 0, 100, 45), P("RANGE", 0, 2, 0, Format::Choice, delay_ranges)}},
    {K::Reverb, "Reverb", {P("PRE-DELAY", 0, 250, 20, Format::Ms), P("DECAY", 0, 100, 60), P("DIFFUSION", 0, 100, 70)}},
};
const PadFxInfo plain {K::Loop4, "", {none, none, none}};

const FlexInfo flex[flex_pads] {
    {"Empty", K::Loop4, 0},
    {"Tape Stop", K::Stop, 1}, {"Backspin", K::Backspin, 1}, {"Half Speed", K::Half, 2}, {"Reverse", K::Reverse, 2},
    {"Scratch", K::Scratch, 2}, {"Stutter", K::Stutter, 2}, {"Repeat 1/4", K::Loop4, 0}, {"Repeat 1/8", K::Loop8, 1},
    {"Repeat 1/16", K::Loop16, 2}, {"Gate 1/16", K::Gate, 2}, {"Trance Gate", K::TranceGate, 2}, {"Shuffle", K::Shuffle, 2},
    {"Pitch Down", K::Downer, 1}, {"Pitch Up", K::Upper, 2}, {"Pump", K::Pump, 0},
};
} // namespace

const double pad_fx_speeds[11] {2, 1, 0.5, 0.25, 1.0 / 6, 0.125, 1.0 / 12, 1.0 / 16, 1.0 / 24, 1.0 / 32, 1.0 / 64};
const double pad_fx_divisions[8] {0.25, 1.0 / 6, 0.125, 1.0 / 12, 1.0 / 16, 1.0 / 24, 1.0 / 32, 1.0 / 64};
const double pad_fx_delay_times[17] {1, 0.5, 0.375, 0.25, 1.0 / 6, 0.1875, 0.125, 1.0 / 12, 0.09375, 0.0625, 1.0 / 24,
                                     0.046875, 0.03125, 1.0 / 48, 0.0234375, 0.015625, 1.0 / 96};

const PadFxInfo& mpc_pad_fx(unsigned pad) { return mpc[pad % 16]; }
const PadFxInfo& pad_fx_of(PunchKind kind) { return punch_is_mpc(kind) ? mpc[unsigned(kind) - punch_mpc_first] : plain; }

int punch_on_pad(unsigned bank, unsigned pad) {
    pad %= 16;
    switch (bank % punch_banks) {
    case 0: return int(pad);
    case 1: return pad < 11 ? int(16 + pad) : pad < 15 ? int(unsigned(PunchKind::Backspin) + pad - 11) : -1;
    default: return int(punch_mpc_first + pad);
    }
}

const FlexInfo& flex_beat(unsigned pad) { return flex[pad % flex_pads]; }

namespace {
// How the stock app shows and keeps a Pad FX value: a list of choices, a number from min to max (Rate's on Flanger a
// curve through `mid` at 0.5), as `format` with its unit.
enum class StockKind : uint8_t { None, Choice, Number, Curve, Ints, Switch };
struct StockParam {
    const char* label;
    StockKind kind;
    float min, max, mid;
    const char* format;           // printf of the value
    const char* const* choices;
    unsigned count;
};
const char* const s_speeds[] {"2 bars", "1 bar", "1/2", "1/4", "1/4t", "1/8", "1/8t", "1/16", "1/16t", "1/32", "1/64"};
const char* const s_divisions[] {"1/4", "1/4t", "1/8", "1/8t", "1/16", "1/16t", "1/32", "1/64"};
const char* const s_times[] {"1/1", "1/2", "1/4d", "1/4", "1/4t", "1/8d", "1/8", "1/8t", "1/16d", "1/16", "1/16t",
                             "1/32d", "1/32", "1/32t", "1/64d", "1/64", "1/64t"};
const char* const s_half[] {"x1.5", "x2", "x4"};
const char* const s_colors[] {"Cassette", "Flutter", "Tube Amp", "Vinyl", "Saturation", "Radio"};
const char* const s_modes[] {"Normal", "X-Feedback", "Ping-Pong"};
const char* const s_switch[] {"Off", "On"};
constexpr StockParam S_none {"-", StockKind::None, 0, 0, 0, "", nullptr, 0};
constexpr StockParam pct(const char* label, bool spaced) { return {label, StockKind::Number, 0, 100, 0, spaced ? "%.0f %%" : "%.0f%%", nullptr, 0}; }
constexpr StockParam list(const char* label, const char* const* c, unsigned n) { return {label, StockKind::Choice, 0, 0, 0, "", c, n}; }
const StockParam stock_params[16][3] {
    {list("Speed", s_half, 3), pct("Mix", true), S_none},                                                     // Half Speed
    {{"Rate", StockKind::Number, 0.4f, 3.2f, 0, "%.2f Hz", nullptr, 0}, pct("Depth", true), pct("Feedback", true)}, // Chorus
    {{"Rate", StockKind::Curve, 0.02f, 10.0f, 0.4f, "%.2f Hz", nullptr, 0}, pct("Depth", true), pct("Feedback", true)},
    {pct("Feedback", false), list("Speed", s_speeds, 11), pct("Range", false)},                                // Phaser
    {list("Speed", s_speeds, 11), S_none, S_none},                                                            // Comb Filter
    {pct("Resonance", false), list("Speed", s_speeds, 11), pct("Range", false)},                               // LP Filter
    {pct("Resonance", false), list("Speed", s_speeds, 11), pct("Range", false)},                               // HP Filter
    {pct("Resonance", false), list("Speed", s_speeds, 11), pct("Range", false)},                               // BP Filter
    {{"Max Freq", StockKind::Number, 40, 400, 0, "%.2f Hz", nullptr, 0}, S_none, S_none},                     // Ring Mod
    {{"Bitcrush", StockKind::Number, 24, 2, 0, "%.2f", nullptr, 0}, {"Decimator", StockKind::Number, 1, 32, 0, "%.2f", nullptr, 0}, S_none},
    {list("Mode", s_colors, 6), S_none, S_none},                                                              // Color
    {{"Density", StockKind::Number, 1, 300, 0, "%.1f/s", nullptr, 0}, pct("Feedback", false),
     {"Grain Len", StockKind::Number, 10, 200, 0, "%.1f ms", nullptr, 0}},                                    // Granulator
    {list("Division", s_divisions, 8), {"Reverse", StockKind::Switch, 0, 0, 0, "", s_switch, 2}, pct("Resonance", false)},
    {list("Delay Time", s_divisions, 8), {"Repeats", StockKind::Ints, 2, 8, 0, "%.0f", nullptr, 7}, S_none},  // Rev Stepper
    {list("Time", s_times, 17), {"Feedback", StockKind::Number, -99, 99, 0, "%.2f", nullptr, 0}, list("Mode", s_modes, 3)},
    {{"Pre-Delay", StockKind::Curve, 0, 250, 62.5f, "%.0f ms", nullptr, 0}, pct("Decay", true), pct("Diffusion", true)}, // Reverb
};
const StockParam& stock_param(unsigned pad, unsigned k) { return stock_params[pad % 16][k % 3]; }
// Half to even, as the stock app rounds a choice.
long even(double x) { return std::lrint(x); }
unsigned choice_of(const StockParam& p, float v) {
    const unsigned last = p.count - 1;
    const long c = even(double(v) * last);
    return unsigned(c < 0 ? 0 : c > long(last) ? long(last) : c);
}
// A number from 0..1: straight from min to max, or (Curve) through mid at 0.5, as min + (mid - min)(r^2v - 1)/(r - 1),
// r = (max - mid) / (mid - min): Flanger's Rate; Reverb's Pre-Delay is 250 v^2 (the same with mid 62.5).
double number_of(const StockParam& p, float v) {
    if (p.kind == StockKind::Curve) {
        if (p.min == 0 && p.mid * 4 == p.max) return double(p.max) * v * v;
        const double r = (double(p.max) - p.mid) / (double(p.mid) - p.min);
        return p.min + (double(p.mid) - p.min) * (std::pow(r, 2.0 * v) - 1) / (r - 1);
    }
    return p.min + (double(p.max) - p.min) * v;
}
} // namespace

float stock_pad_fx_from_knob(unsigned pad, unsigned k, int cc) {
    const auto& p = stock_param(pad, k);
    const float v = float(std::lround(std::clamp(cc, 0, 127) * 100.0 / 127.0)) / 100.0f;
    if (p.kind == StockKind::Choice || p.kind == StockKind::Ints) return float(choice_of(p, v)) / float(p.count - 1);
    return v;
}

std::string stock_pad_fx_label(unsigned pad, unsigned k) { return stock_param(pad, k).label; }

std::string stock_pad_fx_text(unsigned pad, unsigned k, float v) {
    const auto& p = stock_param(pad, k);
    char text[32] {};
    switch (p.kind) {
    case StockKind::None: return "";
    case StockKind::Choice: return p.choices[choice_of(p, v)];
    case StockKind::Switch: return p.choices[v >= 0.5f ? 1 : 0];
    case StockKind::Ints: std::snprintf(text, sizeof text, p.format, double(p.min + choice_of(p, v))); return text;
    default: std::snprintf(text, sizeof text, p.format, number_of(p, v)); return text;
    }
}

int16_t stock_pad_fx_value(unsigned pad, unsigned k, float v) {
    const auto& p = stock_param(pad, k);
    const auto& mine = mpc_pad_fx(pad).params[k % 3];
    if (!mine.label) return 0;
    long out = 0;
    switch (p.kind) {
    case StockKind::None: return mine.initial;
    case StockKind::Choice: out = long(choice_of(p, v)); break;
    case StockKind::Switch: out = v >= 0.5f ? 1 : 0; break;
    case StockKind::Ints: out = long(p.min) + long(choice_of(p, v)); break;
    default:
        if (mine.format == Format::Percent || (pad % 16 == 9 && k == 1) || (pad % 16 == 14 && k == 1)) {
            out = std::lround(double(v) * 100); // a percentage (LoFi's Decimator and Delay's Feedback as Melodee's 0..100)
        } else {
            const double n = number_of(p, v);
            out = std::lround(mine.format == Format::CentiHz ? n * 100 : n);
        }
    }
    return int16_t(std::clamp<long>(out, mine.min, mine.max));
}

} // namespace melodee
