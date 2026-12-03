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

// Air::H3M::ProfiledDistortion: a model's three tube stages (waveshapers, folds, a slew, an integrator) between split
// filters and shelves, its drive wandering at random. Parameters 0..1: DistMasterDrive, DistVary, DistModel (0..9),
// DistMix, DistSplitHP, DistSplitLP, DistSmooth, and 7 the depth offset; 8-60 a model's values (set by DistModel), 61
// DistOversample. Purist carries the models a stock preset reaches (0, 2, 3, 5, 7); the others play model 0. Tube 3's
// modes 3 and 8 (no carried model uses them) play as its mode 0 path.
class ProfiledDistortion {
public:
    static constexpr unsigned count = 7;
    static constexpr unsigned values = 72;
    explicit ProfiledDistortion(AirRandom* random) : rng(random) {}
    void prepare(float rate, unsigned block);
    void set(unsigned n, float v);
    float value(unsigned n) const { return n < values ? p[n] : 0.0f; }
    void process(const float* in_l, const float* in_r, float* out_l, float* out_r, unsigned frames);

private:
    struct Tube {
        bool on = false, soft_off = false, lp_on = false, gliding = false;
        int mode = 0;
        float drive = 0, soft = 0, k1 = 0, k2 = 0, k3 = 0, soft2 = 0, lim = 1, g_to[2] {}, out_to = 0, g[2] {}, out = 0;
        float bias = 0, b44 = 1, b48 = 0, volcomp = 1, thresh = 1, vol = 1, lp_hz = 20000;
        AirBiquad lp[2];
    };
    void load_model();
    void soft_coefs(Tube& t);
    void gains(Tube& t);
    void shelves(bool reset);
    float shape(Tube& t, float x, float* st, int ch);
    void tube3(float& a, float& b);
    static float lookup(float v);
    AirRandom* rng;
    float p[values] {0, 0, 0, 1, 0, 1, 1, 1, 0, 0, 0, 0.5f, 0, 1, 1, 0, 1, 0, 0, 0, 0.5f, 0, 1, 1, 0, 1, 1, 0, 0, 0.5f, 0, 1, 1, 0.5f, 0.5f, 0.5f, 1, 0.5f, 0.27f, 1, 0.5f, 0.27f, 1, 0.5f, 0.27f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.708f, 0, 0.7f, 0, 0, 0, 1};
    float rate = 44100, inv = 1.0f / 44100, glide = 0;
    Tube tube[3];
    int model = 0, model_to = 0, timer = 1, vary_timer = 1, period = 1, state = 0, wait = 0;
    float c78 = 0, c7c = 0, step4 = 0, dc_coef = 0, post_coef = 0, c90 = 0, leak = 0, dc[8] {}, out_gain = 0, mix = 1;
    float st[6][4] {};
    AirBiquad hp_split[2], lp_split[2], pre_hi[2], pre_lo[2], post_hi[2], post_lo[2];
    float split_wet_now = 0, split_wet = 0, hp_now = 30, hp_hz = 30, lp_now = 20000, lp_hz = 20000;
    float addlp_coef = 0, addlp_gain = 0, smooth_to = 0, smooth = 0, sm[2] {}, lp_q = 0.7f;
    float pre_hi_hz = 0, pre_hi_a = 1, pre_hi_q = 0, pre_lo_hz = 0, pre_lo_db = 0, pre_lo_q = 0;
    float post_hi_hz = 0, post_hi_a = 1, post_hi_q = 0, post_lo_hz = 0, post_lo_db = 0, post_lo_q = 0;
    float vary = 0, drive_to = 0, drive_tv = 0, vary_k = 1, drive_now = 0, drive = 0, offset = 1, link = 0;
    bool sine_stereo = false, oversample = true, os_model = true, os = false;
    float diff_coef = 0, master_link = 0, addlp[2] {};
    float fade_step = 0, fade_rate = 0, fade = 0;
    bool hi_dirty = false, lo_dirty = false, tube_dirty = false, soft_dirty = false;
};

// Air::H3M::FlavourMKII: the vibrato (DoubleVibrato), ProfiledDistortion, a digital distortion, VinylNoise, VolumeMods
// and ProfiledEQ in a row, each switched with a 20 ms crossfade, then a gain, a high pass, a low pass and a width.
// Parameters 0..1: VibOn, DistOn, DigitalOn, NoiseOn, VolOn, EQOn, GlobalDepth, GlobalGain, GlobalHP, GlobalLP,
// GlobalWidth, then 11-20 the vibrato's 0-9, 21-27 the distortion's 0-6, 28-38 the digital distortion's (kept, not
// made: no stock preset turns it on), 39-51 VinylNoise's, 52-60 VolumeMods', 61-63 ProfiledEQ's. One generator for
// all the parts, as the stock app's one a thread.
class FlavourMKII {
public:
    static constexpr unsigned count = 64;
    FlavourMKII();
    // The rate and the host's block (the most frames a call; the per-call glides' step). Allocates.
    void prepare(float rate, unsigned block);
    void set(unsigned n, float v);
    float value(unsigned n) const { return n < count ? p[n] : 0.0f; }
    // In place.
    void process(float* left, float* right, unsigned frames);
    AirRandom& random() { return rng; }
    // The stock app's presets: 0-5 Pad FX Color's modes (Cassette, Flutter, Tube Amp, Vinyl, Saturation, Radio), 6 Knob
    // FX's Tape Emulator, 7 its Vinyl Emulator; load() sets their 64 values in order, as the stock hosts do.
    static const float* preset(unsigned k);
    void load(unsigned k);

private:
    struct Slot {
        bool on = false, now = false;
        float fade = 0, step = 0, speed = 0;
    };
    void reset(unsigned slot);
    void run(unsigned slot, const float* in_l, const float* in_r, float* out_l, float* out_r, unsigned frames);
    AirRandom rng;
    DoubleVibrato vib;
    ProfiledDistortion dist;
    VinylNoise noise;
    VolumeMods vol;
    ProfiledEQ eq;
    float p[count] {};
    Slot slot[6];
    float rate = 44100, glide = 0;
    unsigned block = 64;
    std::vector<float> buf[2];
    float gain_to = 1, gain = 1, width_to = 1, width = 1, lp_on_to = 0, lp_on = 0, hp_on_to = 0, hp_on = 0;
    float hp_hz = 20, lp_hz_to = 20000, lp_hz = 20000, lp_glide = 0, ab = 0, ab_step = 0;
    int lp_timer = 1, lp_period = 1;
    AirBiquad hp_a[2], hp_b[2], lp[2];
    float lp_to[5] {}, lp_coef = 0; // the low pass's target coefficients; lp[] hold the current ones
};

} // namespace melodee::stock
