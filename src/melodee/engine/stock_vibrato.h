// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

// The stock MPC Sample 1.4.0.8 app's Air::H3M::DoubleVibrato, for sample-purist's Purist (its docs/PLAN.md, phase 7c;
// reference/session-1/FINDINGS.md "Pad FX: the AIR parts"): a tape wow and flutter, two LFOs moving a delay of up to
// 20 ms, their rates wandering at random. The Color Compressor's Color stage runs one; Pad FX's Color (FlavourMKII)
// another. Read from the stock app's machine code and equal to it frame for frame (its random numbers from the same
// generator and seed). Melodee does not use it.
namespace melodee::stock {

// The stock app's random numbers: a minimal standard generator (48271, modulo 2^31 - 1), one a thread, seeded once
// from std::random_device; here one per owner, seeded by it.
struct AirRandom {
    uint64_t state = 1;
    uint64_t next() {
        uint64_t x = state * 48271u;
        x = (x & 0x7fffffffu) + (x >> 31);
        x = (x & 0x7fffffffu) + (x >> 31);
        state = x;
        return x;
    }
    float unit();    // 0..1
    float bipolar(); // -1..1
};

class DoubleVibrato {
public:
    // Its parameters, 0..1: VibDepth, VibVary, VibFlutterRate, VibDrift, VibStereo, VibWowRate, VibXMod, VibXModType,
    // VibMix, VibWowFluttBal, VibDepthOffset.
    static constexpr unsigned count = 11;
    // The LFOs' wave, 10000 points (the stock app's table; here from a quintic spline equal to it within 5e-6).
    static constexpr int wave_points = 10000;
    static std::array<float, wave_points>& wave();
    explicit DoubleVibrato(AirRandom* random = nullptr) : rng(random ? random : &own) {}
    DoubleVibrato(const DoubleVibrato&) = delete;
    DoubleVibrato& operator=(const DoubleVibrato&) = delete;
    // The rate and the host's block (the per-call glides' step); every state cleared. Allocates the first time only
    // (up to 192 kHz).
    void prepare(float rate, unsigned block);
    void set(unsigned n, float v);
    float value(unsigned n) const { return n < count ? p[n] : 0.0f; }
    // In place. `start`: the first frames of one of the stock app's calls (the per-call glides' steps are set there).
    void process(float* left, float* right, unsigned frames, bool start = true);
    AirRandom& random() { return *rng; }

private:
    void apply(unsigned n);
    void step_start();
    float lfo(float phase, bool last) const;
    AirRandom own;
    AirRandom* rng;
    float p[count] {0.0f, 0.0f, 0.35f, 0.3f, 0.0f, 0.5f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f};
    float rate = 44100, glide = 0, smooth = 0, max_delay = 0, lp_coef = 0;
    std::vector<float> line[2];
    int size = 1, at = 0;
    float lp[2] {};
    // flutter (fast) and wow (slow): base rate, now, target; stereo offsets now and target; drift
    float flutter_base = 5, wow_base = 0.5f, flutter = 5, wow = 0.5f, flutter_to = 5, wow_to = 0.5f;
    float stereo_to[2] {}, stereo[2] {}, drift[2] {};
    float balance_to = 0.5f, balance = 0.5f;
    float depth_to = 0, depth_offset = 1, depth = 0, depth_step = 0, vary_now = 1, vary_step = 0;
    float dry_to = 0, dry = 0, vary = 0;
    float phase[2] {};
    float xa_to = 1, xb_to = 0, xa = 1, xb = 0, mix_to = 1, mix = 1;
    bool xtype = false;
    int timer[6] {1, 1, 1, 1, 1, 1}; // flutter, wow, vary (left, total), depth (left, total)
    float step_mix = 0, step_xa = 0, step_xb = 0, step_dry = 0;
};

} // namespace melodee::stock
