// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <cstddef>
#include <cmath>
#include <cstdint>
#include <vector>

#include "melodee/engine/stock_vibrato.h"

// The stock MPC Sample 1.4.0.8 app's Air::H3M::FlavourMKII and its parts, for sample-purist's Purist (its docs/PLAN.md,
// phase 7c; reference/session-1/FINDINGS.md "Pad FX: the AIR parts", "Knob FX: the emulators"): a tape, vinyl and
// radio colour (wow and flutter, a profiled distortion, crackle and hiss, volume drifts, an EQ). Pad FX's Color and Knob
// FX's Vinyl and Tape Emulator run one. Read from the stock app's machine code and equal to it frame for frame when its
// random numbers come from the same generator and seed. Melodee does not use it.
namespace melodee::stock {

// Air::H3M::VolumeMods: the volume moved by a fast and a slow LFO (the vibrato's wave), their rates wandering at
// random, a vary, stereo offsets and drop-outs. Parameters 0..1: VolDepth, VolVary, VolFastRate, VolSlowRate,
// VolBalance, VolFastDrift, VolSlowDrift, VolStereo, VolDropOuts, and 9 the depth offset FlavourMKII sets.
class VolumeMods {
public:
    static constexpr unsigned count = 9;
    explicit VolumeMods(AirRandom* random) : rng(random) {}
    // The rate and the host's block. Without a rate (0), a reset at the rate it has.
    void prepare(float rate, unsigned block);
    void set(unsigned n, float v);
    float value(unsigned n) const { return n <= count ? p[n] : 0.0f; }
    void process(const float* in_l, const float* in_r, float* out_l, float* out_r, unsigned frames);

private:
    void apply(unsigned n, float v);
    float lfo(float phase, bool last) const;
    AirRandom* rng;
    float p[count + 1] {0.0f, 0.7f, 0.2307f, 0.2307f, 0.5f, 0.0f, 0.8f, 0.0f, 0.0f, 0.0f};
    float glide = 0, rate = 44100, inv = 1.0f / 44100;
    float fast_base = 5, slow_base = 0.5f, fast = 5, slow = 0.5f, fast_to = 5, slow_to = 0.5f;
    float stereo_to[2] {}, stereo_raw = 0, stereo[2] {};
    float drop[2] {1, 1};
    int drop_left[2] {};
    float drop_len = 0, drop_len_rand = 0, drop_gap = 0, drop_gap_rand = 0;
    float fast_drift = 0, slow_drift = 0, balance_to = 0.5f, balance = 0.5f;
    float depth_to = 0, depth = 0, offset = 1, vary_now = 1, vary_step = 0, drop_amount_to = 1, drop_amount = 1;
    float coef = 0, coef_drop = 0;
    float phase[2] {0.75f, 0.75f}, step[2] {};
    float vary = 0;
    int timer[4] {1, 1, 1, 1}; // fast rate, slow rate, vary, next drop-out
};

// The AIR parts' RBJ biquads (0x4242c70..0x4243e40): coefficients b0 b1 b2 a1 a2 (a0 = 1), the direct form II, and the
// current coefficients a stereo filter glides toward its targets by `coef` a frame.
struct AirBiquad {
    float b0 = 0, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float w1 = 0, w2 = 0;
    float run(float x) {
        float t = w2 * a2;
        t = std::fma(a1, w1, t);
        float u = w2 * b2;
        u = std::fma(w1, b1, u);
        const float w0 = x - t;
        const float y = std::fma(w0, b0, u);
        w2 = w1;
        w1 = w0;
        return y;
    }
    void clear() { w1 = w2 = 0; }
    void low_pass(float hz, float q, float gain, float rate);
    void high_pass(float hz, float q, float gain, float rate);
    void peak(float hz, float a, float q, float gain, float rate);
    void shelf_high(float hz, float a, float q, float gain, float rate); // 0x42430e0
    void shelf_low(float hz, float a, float q, float gain, float rate);  // 0x4243230
};

// Air::H3M::ProfiledEQ: one of the stock app's EQ profiles (two high passes, four bands, two low passes, a gain), its
// depth wandering at random. Parameters 0..1: EQDepth, EQVary, EQProfile (0..31), and 3 the depth offset. Purist
// carries the profiles a stock preset reaches (0, 5, 20, 29); the others play profile 0.
class ProfiledEQ {
public:
    static constexpr unsigned count = 3;
    explicit ProfiledEQ(AirRandom* random) : rng(random) {}
    void prepare(float rate, unsigned block);
    void set(unsigned n, float v);
    float value(unsigned n) const { return n <= count ? p[n] : 0.0f; }
    void process(const float* in_l, const float* in_r, float* out_l, float* out_r, unsigned frames);

private:
    void apply(bool reset);
    AirRandom* rng;
    float p[count + 1] {0.0f, 0.0f, 0.0f, 1.0f};
    float rate = 44100;
    AirBiquad f[8][2]; // high pass 1, 2, band 1-4, low pass 1, 2; left, right
    bool on[8] {};
    float hp_wet[2] {1, 1};
    float vary = 0, depth_base = 0, depth = 0, depth_to = 0, offset = 1;
    int profile = 0, profile_now = 0;
    float fade = 0, fade_step = 0, gain = 1, coef = 0;
    int period = 1, vary_period = 1, timer[2] {1, 1};
};

// Air::H3M::VinylNoise: crackle (a delayed copy of filtered noise, at random), clicks through a resonance, pops,
// rumble, hum, hiss, a tone tilt and an envelope follower that ducks it behind the sound. Parameters 0..1: NoiseDepth,
// NoiseVary, NoiseCrackleVol, NoiseClickVol, NoiseCrackleRate, NoisePopsVol, NoiseRumbleVol, NoiseWhiteNoise,
// NoiseTone, NoiseStereo, NoiseHumVol, NoiseEnvFollow, NoiseRelease, and 13 the depth offset.
class VinylNoise {
public:
    static constexpr unsigned count = 13;
    explicit VinylNoise(AirRandom* random) : rng(random) {}
    void prepare(float rate, unsigned block);
    void set(unsigned n, float v);
    float value(unsigned n) const { return n <= count ? p[n] : 0.0f; }
    void process(const float* in_l, const float* in_r, float* out_l, float* out_r, unsigned frames);
    // FlavourMKII's messages: 'redu' (its distortion's or depth's change) and 'red2'.
    void reduce(bool second) { level_to = second ? 50.0f : 20.0f; }

private:
    void tone(float v);
    AirRandom* rng;
    float p[count + 1] {0.0f, 0.0f, 0.5f, 0.5f, 0.7f, 0.5f, 0.5f, 0.5f, 0.5f, 1.0f, 0.5f, 0.7f, 0.8f, 1.0f};
    float rate = 44100, inv = 1.0f / 44100;
    bool dirty = false, crackle_on = false;
    float depth2 = 0, depth2_now = 0, env = 0;
    float crackle_gap = 0, crackle_k = 40, crackle_odds = 0, crackle_click = 0;
    float depth = 0, vary_tone = 0, vary_rate = 0, vary_tilt = 0, tone_v = 0.5f, offset = 1, rate_v = 0.7f;
    int clicks_left = 0;
    float level = 0;
    int pop_timer = 0, pop_half = -1;
    float pop = 0, glide32 = 0, pop_on = 0;
    float release = 1, smooth = 0;
    float pops_vol = 0, crackle_vol = 0, click_vol = 0, rumble_vol = 0, white_vol = 0, stereo = 1;
    int click_left = 0, click_len = 1;
    float click_l = 0, click_r = 0;
    float lp_hz = 2500, lp_odds = 0, lp_coef = 0, white_coef = 0, crackle_k2 = 0;
    float lp_state[2] {}, white_state[2] {};
    AirBiquad reso[2], rumble_lo, rumble_hi, click[2], shelf_hi[2], shelf_lo[2];
    float click_hz = 2500, hum_phase = 0, hum_vol = 0, hum_step = 0, hum_now = 0, hum_coef = 0;
    float follow = 0, attack = 0, env_a = 0, env_b = 0, env_avg = 0, avg_coef = 0;
    std::vector<float> line;
    int at = 0, size = 0, delay = 0;
    float rumble_coef = 0, rumble_state = 0;
    float thresh = 0.008f, thresh_hit = 0.004f, thresh_rest = 0.008f, level_to = 10, level_coef = 0;
    int timer[2] {1, 1}, period[2] {1, 1};
};

} // namespace melodee::stock
