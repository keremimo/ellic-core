// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

// The stock MPC Sample 1.4.0.8 app's own Knob FX plug-ins (Akai's insert-effect library run by its AkaiInsertEffect
// host), for sample-purist's Purist (its docs/PLAN.md, phase 7c; reference/session-1/FINDINGS.md "Knob FX: Akai's
// plug-ins"). Each is the stock code's own steps in single precision with its fused multiply-adds, read from the
// stock app's machine code and checked frame for frame against that code run on the Mac. Melodee does not use it.
//
// The library keeps each value as a whole number (its descriptor's minimum to maximum); the host turns the plug-in's
// 0..1 value v into min + floor((max - min + 1) v), at most max. The host runs the effect on 64-frame interleaved
// blocks and plays each block one block later (its output is 64 frames late).
namespace melodee::stock {

// The library's values that follow the sample rate (0xe21c00 sets the rate; 0xe21ab0, 0xe21280 work them out).
struct AkaiRate {
    float rate = 44100;
    float smooth100 = 0; // one-pole coefficients at 100, 10 and 1000 Hz: (2 - c) - sqrt((3 - c)(1 - c)), c = cos(w)
    float smooth10 = 0;
    float smooth1k = 0;
    void prepare(float r);
    // The LFO rate table (1025 entries at 0x7a855e0): 64 / rate x 0.02 x 10000^(k / 1024), per 64-frame block.
    float lfo_table(int k) const;
    // The filters' frequency table (1025 entries at 0x7a865f0): 2 tan(w / 2) of w = pi f / rate (the filters run at
    // twice the rate), f = 0.02 x (top / 0.02)^(k / 1024) Hz, top the lower of 22050 and half the rate.
    float svf_table(int k) const;
    // The envelope follower's coefficients (0xe2b5b0, in double precision): attack at 0.099 and 4 Hz, release 0.01 Hz.
    float env_attack_slow = 0, env_attack_fast = 0, env_release_slow = 0;
    // The bus compressor's: attack at 5.617 and 1001.764 Hz, release at 0.35 and 3.51 Hz (the same way).
    float comp_attack_slow = 0, comp_attack_fast = 0, comp_release_slow = 0, comp_release_fast = 0;
    // Two more frequency tables (0xe21280, 1025 entries each over the same f): the ladder low pass's 1 - e^(-pi f /
    // rate) (0x7a89620, filter type 9) and the one-pole's (1 - sin w) / cos w of w = 2 pi f / rate (0x7a88610, type 3).
    std::array<float, 1025> ladder_table {}, one_pole_table {};
};

// The library's sine (1024 entries at 0x4c908a0, sin(2 pi k / 1024), 0 at the half), read without interpolation
// at the phase's 1024ths.
float akai_sine(float phase);

// Autopan ('Autopan', descriptor 0x75dfd58; init 0xe23ae0, set 0xe23d70, reset 0xe23a80, process 0xe23900).
// Values in the state's order: DryWet (0..100, a hundredth), Rate (0..100).
struct AkaiAutoPan {
    int value[2] {100, 10};
    float wet_to = 1, wet = 1, rate_v = 0.1f;
    float step = 0;             // the LFOs' phase step a sample
    float phase[2] {0, 0.5f};   // left, right
    float gain[2] {0, 0};
    void set(unsigned n, int v, const AkaiRate& lib);
    void reset(const AkaiRate& lib);
    void begin() { wet = wet_to; }
    void process(float* lr, const AkaiRate& lib); // 64 interleaved frames, in place
};

// The library's two-pole state-variable filter at twice the rate (filter type 5; coefficients 0xe1a9b0, a stereo
// frame 0xe0e310), its band-pass output: frequency 0..1 (svf_table), resonance r (k = 1 / (0.5 + 7.5 r)).
struct AkaiSvf {
    float freq = 0, res = 0, g = 0, k = 0, h = 0;
    float band[2] {}, low[2] {}, half[2] {};
    bool dirty = true;
    void clear() { band[0] = band[1] = low[0] = low[1] = half[0] = half[1] = 0; dirty = true; }
    void coefficients(const AkaiRate& lib);
    void frame(float& l, float& r);
    // filter type 2 (a stereo frame 0xe0c260): the input plus c x the first step's low pass, the same steps
    void low_shelf(float& l, float& r, float c);
};

// Auto Wah ('Auto Wah', descriptor 0x75dff88; init 0xe24680, set 0xe24320, reset 0xe24610, process 0xe24480).
// Values in the state's order: Attack, Center, DryWet, Rels, Res, Sens (0..100 each).
struct AkaiAutoWah {
    int value[6] {30, 50, 100, 30, 75, 50};
    float wet_to = 1, wet = 1, attack = 0, release = 0, center = 0, sens = 8.25f, env = 0.01f;
    AkaiSvf svf;
    void set(unsigned n, int v, const AkaiRate& lib);
    void reset(const AkaiRate& lib);
    void begin() { wet = wet_to; }
    void process(float* lr, const AkaiRate& lib);
};

// Bus Compressor ('Bus Compressor', descriptor 0x75e0910; init 0xe2b290, set 0xe2a410, reset 0xe2a590, process
// 0xe2a690). Values in the state's order: Attack (0..100), DryWet (0..100), Oldskool (0..1), Output (-6..24 dB),
// Ratio (1..20), Rels (0..100), Thresh (-50..0).
struct AkaiBusComp {
    int value[7] {50, 100, 0, 0, 1, 50, 0};
    // targets and the values gliding to them a block: DryWet, attack, release, threshold, ratio, output
    float to[6] {1, 0, 0, 0, 0, 1}, cur[6] {1, 0, 0, 0, 0, 1};
    float env = 0.01f;
    void set(unsigned n, int v, const AkaiRate& lib);
    void reset(const AkaiRate& lib);
    void begin() { std::copy(std::begin(to), std::end(to), std::begin(cur)); }
    void process(float* lr, const AkaiRate& lib);
};

// The library's four-pole low pass (filter type 9; coefficients 0xe1a8a0, 64 frames 0xe17890): four one-pole stages
// on the input x 2^30 with the last stage's output kept as a whole number, frequency 0..1 (ladder_table), resonance
// (no Tape Delay value sets it: 0).
struct AkaiLadder {
    float freq = 0, res = 0, a = 0, k = 0, z[4] {};
    bool dirty = true;
    void make(float f) { freq = f; res = 0; z[0] = z[1] = z[2] = z[3] = 0; dirty = true; }
    void coefficients(const AkaiRate& lib);
    void block(float* x, const AkaiRate& lib); // 64 frames in place (coefficients first when dirty)
};

// The library's one-pole (filter type 3, mode 0; coefficient 0xe1a780, 64 frames 0xe09a60): s' = (1 + a) / 2 x + a s,
// out s' - s, frequency 0..1 (one_pole_table).
struct AkaiOnePole {
    float freq = 0, a = 0, s = 0;
    bool dirty = true;
    void make(float f) { freq = f; s = 0; dirty = true; }
    void coefficients(const AkaiRate& lib);
    void block(float* x, const AkaiRate& lib);
};

// Tape Delay ('Delay Tape Sync', descriptor 0x75e4590; init 0xe4fa10, set 0xe4f580, reset 0xe4f7e0, begin 0xe4f6e0,
// process 0xe4fce0). Values in the descriptor's order: DryWet, Time (6..14, a note value of the tempo clock), Feedbk,
// Ramp, Head1-4, Tone, Spread, WowFlut (0..100). Four heads read two 2M-frame lines (written backwards) at the time,
// the time x Spread, x Spread^2 and x Spread^3; the heads' sum through the ladder and the one-pole (Tone) and a
// soft clip is the wet sound and, x Feedbk, goes back into the lines. The time glides a frame by Ramp to the note's
// frames x (1 + WowFlut (0.4 wow + 0.1 flutter)), two sine LFOs read once a block.
struct AkaiTapeDelay {
    static constexpr int line_size = 1 << 21;
    int value[11] {50, 9, 50, 50, 100, 0, 0, 0, 50, 50, 50};
    float v[11] {};   // the values as the library keeps them (+0x528)
    float dry_wet = 0, time = 0, feedback = 0, head[4] {}, tone = 0, spread = 0, wow_flutter = 0; // gliding (+0x554)
    float beat = 22050; // the tempo clock's frames a beat: rate x 60 / bpm
    float lfo_phase[2] {0, 0}, lfo_step[2] {0, 0};
    int write = line_size - 1, bound = line_size - 1; // both lines' write place and the first place written
    AkaiLadder ladder[2];
    AkaiOnePole one_pole[2];
    float* line[2] {nullptr, nullptr};
    void set(unsigned n, int v, const AkaiRate& lib);
    void tempo(double bpm, const AkaiRate& lib);
    float frames(int note) const;
    void tone_filters(float t);
    void reset(const AkaiRate& lib);
    void begin();
    void process(float* lr, const AkaiRate& lib);
};

// Sample Delay (SampleDelayFX, a JUCE processor of its own: prepare 0x299ecb0, process 0x299ef30; not run by
// AkaiInsertEffect, so not late). Values in the state's order: LeftDelay, RightDelay (0..1 of 250 ms), LinkDelay,
// UseSampleUnits (no Knob FX knob or state turns them on: played as off). Each side reads its line
// trunc(rate x v / 4) frames back; a new time crossfades from the old read place over 512 frames (at 44.1 kHz).
struct AkaiSampleDelay {
    static constexpr unsigned most = 24001; // 96 kHz x 0.25 + 1
    float value[2] {0.05f, 0};
    float line[2][most] {};
    int length = 1, write = 0, read[2] {0, 0}, old[2] {0, 0};
    float fade[2] {0, 0}, step = 0, rate = 44100;
    bool moved[2] {false, false};
    void prepare(float r);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n);
};

// The library's filter-design code (0xe54a50..0xe58800) is Vinnie Falco's DSPFilters (MIT licence) in double
// precision: its Biquad keeps a1, a2, b0, b1, b2 over a0, and its direct form II runs a section on w = x - a1 v1 - a2 v2
// with a value alternating between -1e-8 and 1e-8 added at a cascade's first section (its denormal guard).
struct AkaiBiquad {
    double a1 = 0, a2 = 0, b0 = 1, b1 = 0, b2 = 0;
};

// A cascade of sections (DSPFilters' Cascade) with each side's states, run in double on one side's 64 frames.
struct AkaiCascade {
    int count = 0;
    AkaiBiquad stage[4];
    double v[2][4][2] {}; // side, section: v1, v2
    double ac[2] {1e-8, 1e-8};
    // DSPFilters' ChebyshevII::LowPass: `order` poles (even, at most 8), the stop band from `cutoff` Hz `stop_db` down.
    void cheby2_low_pass(int order, double rate, double cutoff, double stop_db);
    void block(float* x, unsigned side); // 64 frames of one side, in place; the sections' signal kept in double
};

// One section of DSPFilters' RBJ designs, its output rounded to single precision each frame.
struct AkaiSection {
    AkaiBiquad c;
    double v[2][2] {};
    double ac[2] {1e-8, 1e-8};
    void low_pass(double rate, double cutoff, double q);
    void band_shelf(double rate, double centre, double gain_db, double octaves);
    void block(float* x, unsigned side);
};

// Vintage (VintageEmulationInsert: four of the library's descriptors behind one Type, each run by its own
// AkaiInsertEffect; FINDINGS "Knob FX: the emulators", Vintage).
// MPC3000 ('MPC3000', 0x75e2490; init 0xe3b590, reset 0xe3b550, process 0xe3b4e0): each sample clipped to +-1, else cut
// to 16 bits; then an 8-pole Chebyshev II low pass, 60 dB down from 0.47 x the rate (at most 20700 Hz).
struct AkaiMpc3000 {
    AkaiCascade filter;
    void reset(float rate);
    void process(float* lr);
};
// MPC60 ('MPC60', 0x75e2530; init 0xe3b760, reset 0xe3b720, process 0xe3b640): clipped, else cut to 16 bits with the
// low 2, 3 or 4 bits cleared by the level; then a +3 dB band shelf at 98 Hz (1.4142 octaves), a low pass at 0.47 x the
// rate (at most 17000 Hz, Q 1.41421356) and a 6-pole Chebyshev II low pass 20 dB down from 0.47 x the rate (at most
// 20000 Hz).
struct AkaiMpc60 {
    AkaiSection shelf, low;
    AkaiCascade filter;
    void reset(float rate);
    void process(float* lr);
};
// SP1200 ('SP1200', 0x75e4338; reset 0xe4ed20, process 0xe4ee60): the library's state-variable filter as a low shelf
// (type 2: x - 0.30016 x its low pass, at 85 Hz), the soft clip and 12 bits; four times up (linear, then two two-pole
// low passes at 16 kHz), held at 26000 / rate a step of the four times rate, two more low passes, every fourth kept;
// the soft clip and 12 bits again.
struct AkaiSp1200 {
    AkaiSvf shelf;
    float lp[6] {}; // the low passes' coefficients (0xe31600, a global of the library)
    float up[2][4] {}, down[2][4] {};
    float last[2] {}, in[2] {}, held[2] {}, phase = 0, step = 0;
    void reset(const AkaiRate& lib);
    void process(float* lr, const AkaiRate& lib);
};
// SP1200 ring ('SP1200 ring', 0x75e42c0; init 0xe4ead0, set 0xe4e9d0, reset 0xe4e8a0, process 0xe4e8f0). Values:
// DryWet (0..100), Decim (0..100), BitReduc (4..32). A held sample follows the input at (1 - 0.8 Decim)^4 a frame,
// cut to BitReduc bits.
struct AkaiSpRing {
    int value[3] {92, 6, 8};
    float wet = 0.92f, step = 1, inv = 1, bits = 8, held[2] {}, phase = 0;
    void set(unsigned n, int v);
    void reset();
    void process(float* lr);
};
// The four as the insert holds them, each with its own AkaiInsertEffect (block and place); Type picks the one played.
struct AkaiVintage {
    AkaiMpc3000 mpc3000;
    AkaiMpc60 mpc60;
    AkaiSp1200 sp1200;
    AkaiSpRing ring;
    struct Host {
        float in[128] {}, out[128] {};
        unsigned at = 0;
    } host[4];
    unsigned type = 3; // 0 MPC3000, 1 MPC60, 2 SP1200, 3 SP1200 ring
    void reset(const AkaiRate& lib);
    void process(float* l, float* r, unsigned n, const AkaiRate& lib);
};

// The Knob FX insert's Akai plug-ins as the stock app's AkaiInsertEffect plays them: the effect's list index
// (stock_knob_fx.h) and its state's values (0..1, the state's order).
class KnobAkai {
public:
    KnobAkai(); // Tape Delay's two lines made here (16 MB), not on the audio thread
    static bool decoded(unsigned fx);
    void prepare(float rate);
    void tempo(double bpm); // the host's tempo (Tape Delay's clock)
    void start(unsigned fx, const float* values, unsigned count);
    void set(unsigned n, float v);
    unsigned effect() const { return fx; }
    void process(float* l, float* r, unsigned n);

private:
    unsigned fx = ~0u, at = 0;
    bool first = true;
    AkaiRate lib;
    float in[128] {}, out[128] {};
    AkaiAutoPan pan;
    AkaiAutoWah wah;
    AkaiBusComp comp;
    AkaiSampleDelay sdelay;
    AkaiTapeDelay tape;
    AkaiVintage vintage;
    std::vector<float> tape_lines;
    double bpm = 120;
    void run();
    void set_vintage(unsigned n, float v);
};

} // namespace melodee::stock
