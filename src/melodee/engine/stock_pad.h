// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <array>
#include <cmath>
#include <cstdint>

// A pad's sound as the stock MPC Sample 1.4.0.8 app plays it, for sample-purist's Purist (its docs/PLAN.md, "a pad's
// sound"; the stock app's machine code and its takes, reference/session-1/FINDINGS.md "A pad's sound"). Melodee does
// not use it: SamplerEngine::set_stock() and EngineHost::use_stock_pads() switch it on.
//
// The filter is the stock app's pad filter (its FilterS80): the cutoff 0..1 is 20 Hz x 1000^cutoff (to the lower of
// 20 kHz and half the rate) through a table of 1025 points read with a straight line between them. The 2- and 4-pole
// types are a state-variable filter run twice a frame, the input of the first half step for most of them the mean of
// the frame and the half step before; the coefficients glide to a new cutoff frame by frame. Classic is the 2-pole
// low pass with its own Q. The one-pole high pass is the stock app's filter type 6, which its Filter page shows as Off.
// The file's other types (Low 1, 6 and 8, High 6 and 8, Band 6 and 8, Band Stop and Band Boost 2-8) are the same
// state-variable filter in 3 or 4 stages (the Q of each the n-th root of the 2-pole's), or Low 1's own one-pole form.
// Vocal 1-3 are four band passes side by side, each at its own place from the cutoff, summed with their own gains.
// Model 1 and 3 are 4- and 3-stage one-pole ladders with feedback, run twice a frame and clipped at +-1; Model 2 two
// state-variable stages, the second fed the first's low pass through a polynomial.
namespace melodee::stock {

enum class FilterKind : uint8_t { Off, Classic, Lp2, Lp4, Hp2, Hp4, Bp2, Bp4, Hp1,
                                  Lp1, Lp6, Lp8, Hp6, Hp8, Bp6, Bp8, Bs2, Bs4, Bs6, Bs8, Bb2, Bb4, Bb6, Bb8,
                                  Vocal1, Vocal2, Vocal3, Model1, Model2, Model3 };
// The kind a project file's filterType plays as (1-5 Low 1-8, 6-10 High 1-8, 11-14 Band 2-8, 15-18 Band Stop 2-8,
// 19-22 Band Boost 2-8, 23-25 Model 1-3, 26-28 Vocal 1-3, 29 Classic); Off for none.
FilterKind kind_of_type(int type);

struct FilterTables {
    float rate = 0;
    std::array<float, 1025> two_pole {}; // 2 tan(pi f / 2 rate): the state-variable filter's g, run at twice the rate
    std::array<float, 1025> one_pole {}; // (1 - sin w) / cos w, w = 2 pi f / rate: the one-pole high pass
    std::array<float, 1025> low_one {};  // c - 1 + sqrt((3 - c)(1 - c)), c = cos w: Low 1's coefficient
    std::array<float, 1025> ladder {};   // 1 - exp(-pi f / rate): Model 1 and 3's one-pole coefficient
    float glide = 0;                     // the coefficients' glide a frame: exp(-2 pi 1000 / (1.5 rate))
};
// The tables at `rate` (made once a rate, kept; not for the audio thread's first call at a new rate).
const FilterTables& filter_tables(float rate);
// A table read at cutoff 0..1 as the stock app reads it.
float table_at(const std::array<float, 1025>& table, float cutoff);

class Filter {
public:
    // Its type and values, the states cleared and the coefficients at once (a voice's start). `single`: as the stock
    // app's one-channel functions run it (Knob FX's HP, LP and BP Filter), which High 2, Band Stop 2 and Band Boost 2
    // give from the frame where its two-channel ones (a pad's) give from the mean of the frame and the half step before.
    void start(FilterKind kind, float cutoff, float reso, float rate, bool single = false);
    // New values (a control tick): the coefficients glide there.
    void aim(float cutoff, float reso);
    void process(float& left, float& right);
    FilterKind kind() const { return type; }
private:
    struct Side { float a1 = 0, b1 = 0, a2 = 0, b2 = 0, m = 0, x1 = 0, y = 0, y2 = 0; std::array<float, 4> a {}, b {}; };
    void coefficients(float cutoff, float reso, float& g, float& k, float& d) const;
    float run(Side& s, float x, float g, float k, float d) const;
    float cascade(Side& s, float x, float g, float k, float d) const; // the 3- and 4-stage types and Band Stop / Boost
    void vocal_coefficients(float cutoff, float reso);
    void model_coefficients(float cutoff, float reso, float& c0, float& c1, float& c2) const;
    void model(float& left, float& right);
    float mc[3] {}, mc_to[3] {}; // Model 1-3: their three coefficients now (gliding) and where to
    float ms[2][4] {};           // Model 1-3: each side's stages
    float vocal(Side& s, float x) const;
    std::array<float, 4> vg {}, vd {}; // Vocal 1-3: each band's g and 1 / (1 + h (k + h)), h = g / 2
    float vk = 0;
    FilterKind type = FilterKind::Off;
    bool one_channel = false;
    const FilterTables* tables = nullptr;
    float g = 0, k = 0, d = 0, g_to = 0, k_to = 0, d_to = 0; // now (gliding) and where to
    Side sides[2];
};

// The amp and filter envelopes' times: frames at `rate` for a value 0..1 (1 ms x 30000^value).
inline float envelope_frames(float value, float rate) { return rate / 1000.0f * std::pow(30000.0f, value); }
// A stage's curve at its time over its length, x 0..1: the rise (an attack) and the fall (a decay or release).
inline float rise(float x) { return x >= 1.0f ? 1.0f : 8.0f / 7.0f * (1.0f - std::pow(8.0f, -x)); }
inline float fall(float x) { return x >= 1.0f ? 0.0f : (8.0f * std::pow(8.0f, -x) - 1.0f) / 7.0f; }
// The pitch of `semitones` as the stock app reads a sample: in single precision.
inline float pitch_ratio(float semitones) { return std::pow(2.0f, semitones / 12.0f); }
// Pan as the stock app plays it, a balance: -50..50, the far side's gain falling straight to 0, the near one's 1.
inline float pan_left(float pan) { return pan > 0 ? (50.0f - pan) / 50.0f : 1.0f; }
inline float pan_right(float pan) { return pan < 0 ? (pan + 50.0f) / 50.0f : 1.0f; }

} // namespace melodee::stock
