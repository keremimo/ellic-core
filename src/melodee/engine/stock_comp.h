// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <cstdint>
#include <vector>
#include "melodee/engine/stock_vibrato.h"

// The Compressor page's compressor as the stock MPC Sample 1.4.0.8 app plays it (its "Color Compressor", an insert on
// the Outputs 1/2 track after Pad FX and Flex Beat), for sample-purist's Purist (its docs/PLAN.md, "the Compressor as
// stock's"; the stock app's machine code and its takes, reference/session-1/FINDINGS.md "The Compressor"). Melodee does
// not use it: EngineHost::use_stock_comp() switches it on.
//
// Per frame: the In Boost gain; the mean of the two sides into an RMS follower (attack while rising, release while
// falling) read in dB; a gain from threshold, ratio and knee, read back from dB through a rational fit; times the
// makeup (one over the lowest gain of the last half second of blocks); then a polynomial saturator mixed in by Amount
// over 25 % (10 % with Color), driven by Amount with Color. Every value glides to a new one over 256 frames. With Color
// on, then the Color stage: the sound split at 100 Hz (two 2-pole low passes and two 2-pole high passes in a row), the
// lows through a cubic soft clip at 1.05 + 1.25 Amount, added back to the highs, then a tape wow (the stock app's
// Air::H3M::DoubleVibrato, its depth from Amount).
namespace melodee::stock {

// The page's six values as the project file keeps them, 0..1 each (the Color Compressor state block); the defaults are
// the stock app's (80 ms, 180 ms, 40 %, every stock project's).
struct CompValues {
    float attack = 0x1.8e13f4p-1f, release = 0x1.5268f4p-1f, amount = 0x1.030db6p-2f, boost = 0, color = 0, bypass = 0;
    bool same(const CompValues& o) const {
        return attack == o.attack && release == o.release && amount == o.amount && boost == o.boost && color == o.color &&
               bypass == o.bypass;
    }
};
// What the page shows: Attack and Release in ms, Amount and In Boost in percent.
float comp_attack_ms(float value);
float comp_release_ms(float value);
float comp_amount_percent(float value);
float comp_boost_percent(float value);

class ColorCompressor {
public:
    ColorCompressor();
    // The stock app's audio block: its makeup's half second is counted in blocks of this size.
    static constexpr unsigned block = 128;
    // The rate and the block (the makeup's half second is counted in blocks of that size); the state cleared. Allocates
    // only the first time or above 192 kHz.
    void prepare(float rate, unsigned block);
    void set(const CompValues& values);
    const CompValues& values() const { return now; }
    // Frames in place, any number: the makeup counts the stock app's blocks of `block` frames across calls.
    void process(float* left, float* right, unsigned frames);
    // The lowest gain of the last whole block (for the page's meter), 1 = none taken.
    float gain_now() const { return shown; }
    // The gain the stock app's page shows: the last frame's gain from the curve (the makeup not in it), 1 = none taken.
    float gain_last() const { return last_gain; }
    // For tests: the Color stage's wow seeds its random numbers (the stock app's from std::random_device).
    void set_seed(uint64_t seed) { vibrato.random().state = seed; }
private:
    struct Glide {
        float cur = 0, to = 0, step = 0; int64_t count = -1;
        void set(float v);
        float tick();
        void at(float v) { cur = to = v; step = 0; count = -1; }
    };
    void set_attack(float ms);
    void set_release(float ms);
    void set_amount(float percent);
    void set_ratio(float ratio);
    float follow(float x);
    float gain_of(float mid);
    void block_end();
    CompValues now;
    bool started = false;
    float rate = 44100;
    // the follower
    float attack_ms = 0, release_ms = 0, held = 0;
    Glide attack_coef, release_coef;
    // the gain
    Glide threshold, ratio, knee, makeup, drive, mix, boost;
    bool hard_knee = false;
    float block_low = 1, lowest = 1, shown = 1; // this block's lowest gain; the lowest in the ring; the last block's
    unsigned filled = 0, frames_per_block = block; // frames of this block done
    std::vector<float> ring;
    int at = 0, hold = -1;
    float amount = 0;
    bool color_on = false;
    float last_gain = 1;
    // the Color stage: 100 Hz low pass (b0, b1, b2, a1, a2) and high pass; the states (input, A, B, C, D: two frames a
    // side each); the low band's drive, gliding at once to a new value
    void color_filters();
    void color_stage(float& l, float& r);
    float lp[5] {}, hp[5] {};
    float x1[2] {}, x2[2] {}, ya[2][2] {}, yb[2][2] {}, xc[2][2] {}, yc[2][2] {}, xd[2][2] {}, yd[2][2] {};
    float drive_now = 1.5f, drive_to = 1.5f;
    bool drive_moves = false;
    DoubleVibrato vibrato;
};

} // namespace melodee::stock
