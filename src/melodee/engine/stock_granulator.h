// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// Pad FX's Granulator as the stock MPC Sample 1.4.0.8 app plays it, for sample-purist's Purist (its docs/PLAN.md,
// phase 7c; reference/session-1/FINDINGS.md "Pad FX: the Granulator"): PadControlledGranulator (vtable 0x7644150) and
// the native grain engine it holds at +0x50 (0x2199b70..0x219b1c0; the stock app's Knob FX granulator and touch strip
// granulator use the same engine). The sound is recorded into a 2.06 s line; every Density-th of a second a grain
// starts at a random place up to half the line back, a random pan, Grain Length long, read between frames under a
// windowed envelope; the grains are fed back into the line (DC taken out, soft-clipped) and mixed with the sound by the
// effect's amount. Read from the stock app's machine code and equal to it frame for frame when its random numbers come
// from the same generator and seed. Melodee does not use it.
namespace melodee::stock {

// The stock app's generator for its own effects (0x4051340, one a thread, seeded from std::random_device): the state
// x 48271 kept to its low 23 bits, the number that over 2^23 (x 1.0000001). Not the AIR parts' generator.
struct GrainRandom {
    uint64_t state = 1;
    float next() {
        state = (state * 48271u) & 0x7fffffu;
        return float(int64_t(state)) * 0x1.000002p-23f; // 0x34000001
    }
};

class PadGranulator {
public:
    static constexpr unsigned max_grains = 256;
    PadGranulator();
    // The rate: the lines (2.06 s) made silent, the grains dropped, the window and the DC filter's coefficient set.
    void prepare(float rate);
    // K1 Density in grains a second, K2 Feedback in percent, K3 Grain Length in ms (the JUCE parameters' values).
    // As the stock lambdas (0x29a9cd0, 0x29a9cf0, 0x29a9d30), each taken at the rate prepared.
    void set_density(float per_second);
    void set_feedback(float percent);
    void set_length(float ms);
    // A press (0x29a9e80): the grains dropped, the line written from its start again. A release (0x29a9ec0): both
    // lines made silent.
    void start();
    void stop();
    // In place, one call of the stock host's (64 frames at most); `mix` is the effect's amount (its target: the stock
    // process 0x29aa310 hands the engine the amount's target, not its glide).
    void process(float* l, float* r, unsigned frames, float mix);
    GrainRandom& random() { return rng; }

private:
    struct Grain {
        int64_t pos = 0, inc = 0, phase = 0, winc = 0; // 32.32 fixed point: the read place and step, the window's
        float gain[2] {};
        int32_t left = 0;
    };
    void render(float* l, float* r, unsigned offset, int count);
    void spawn();
    void window();
    GrainRandom rng;
    std::vector<Grain> grains;
    std::vector<float> line[2], dry[2]; // the recording the grains read; the sound as it came in
    float wet[2][64] {};
    float table[256] {};
    int32_t size = 0, at = 0, countdown = 0, interval = 0;
    float rate = 0, coef = 0, ratio = 1, length = 1, inv_length = 1, feedback = 0, mix = 1;
    float trigger_random = 0, pitch_random = 0, spread = 0, place_random = 0, shape = 0, skew = 0.5f;
    float state[2] {};
};

} // namespace melodee::stock
