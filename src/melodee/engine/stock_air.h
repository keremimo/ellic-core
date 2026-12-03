// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/stock_akai.h"
#include "melodee/engine/stock_flavour.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

// The stock MPC Sample 1.4.0.8 app's AIR effect parts (Air::H3M::...) that Purist plays as the stock app does, for
// sample-purist's Purist (its docs/PLAN.md, phase 7c; reference/session-1/FINDINGS.md "Knob FX: the AIR effects").
// Each is the stock part's own steps in single precision with its fused multiply-adds, read from the stock app's
// machine code and checked frame for frame against that code run on the Mac. Pad FX (stock_pad_fx.h) and the Knob FX
// insert (KnobAir below) both use them. Melodee does not.
//
// A part's parameters are 0..1 as the stock app's AIR plug-in keeps them (the insert's state, in its order). The stock
// app calls a part 64 frames at a time and its glides take a step a call, so `start` marks the first frames of a call.
namespace melodee::stock {

// AIR Flanger (Air::H3M::VintageFlanger). Parameters: Rate, Depth, Feedback, Headroom, Mix.
struct VintageFlanger {
    float rate = 44100, inv = 0, k = 0, smooth = 0, coef = 0;
    float value[5] {0.5f, 0.5f, 0.5f, 0.5f, 0.5f};
    float inc = 0, phase = 0, base = 0, width = 0, delay = 0, feedback = 0, floor = 0;
    float gain = 1, gain_cur = 1, mix = 0.5f, mix_cur = 0.5f, y1 = 0, y2 = 0, dc = 0;
    float mix_step = 0, gain_step = 0;
    int length = 0, at = 1;
    std::vector<float> line; // both sides, a frame's pair at a time, written downwards
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n, bool start);
};

// AIR Phaser (Air::H3M::VintagePhaser). Parameters: Rate, Depth, Feedback, Offset, Offset Type, Model, Mix. Models
// Vibe, Stone and Ninety: four first-order all-pass stages a side in pairs of two coefficients, fed back from the
// fourth; Tron: six stages of one coefficient, fed back from the sixth less its DC. A triangle LFO moves the
// coefficients once every 64 frames (linear between).
struct VintagePhaser {
    float rate = 44100, inv = 0, k = 0;
    float value[7] {0.5f, 0.5f, 0.0f, 0.5f, 0.0f, 0.67f, 0.5f};
    int model = 2, count = 1;
    bool hz_offset = false;
    float step = 0, offset_step = 0, offset_to = 1, offset = 1;
    float lo = 0, span = 0, shape = 0;             // the LFO's exponent: lo + span x shape(phase)
    float fb_to = 0, fb2_to = 0, fb = 0, fb2 = 0;   // the feedback (Tron's: fb2)
    float wet = 0, dry = 1, phase = 0, phase_r = 0, dc_coef = 0;
    float a[2] {}, a_step[2] {}, b[2] {}, b_step[2] {};
    float wet_step = 0, dry_step = 0, fb_step = 0;
    float s[2][8] {}; // a side's fed-back value, its stage states (Tron: six), Tron's DC
    void prepare(float rate);
    void set(unsigned n, float v);
    // `start`, `end`: the first and the last frames of one of the stock app's 64-frame calls.
    void process(float* l, float* r, unsigned n, bool start, bool end);
};

// AIR Amp Sim (Air::H3M::AmpSimulator). Parameters: Drive, SoftClip, TopBoost, Bias, Bass, Mid, MidFreq, Treble,
// Output, CabModel, Stereo (the plug-in's eleven), then the cabinet's twelve, which CabModel sets from the stock app's
// table of eleven models. Each side (Mode Mono: the left on both): two clipping stages x^3 / 12 within +-2, each in a
// one-pole at 60 Hz and a low pass that Drive and SoftClip close; a peak band at 5.5 kHz (TopBoost) between them;
// a soft clip after; Bass, Mid and Treble; then the cabinet: four 2-pole state-variable filters and two taps of a
// 10 ms line, x Output.
struct AmpSimulator {
    struct Side {
        float c0 = 0, a80 = 0, b120 = 0, b140 = 0, e0 = 0, aa0 = 0, d100 = 0, bass = 0, m1 = 0, m2 = 0, t1 = 0, t2 = 0;
        float h1 = 0, h2 = 0, k1 = 0, k2 = 0, p1 = 0, p2 = 0, last = 0;
    };
    float rate = 44100, inv = 0, k = 0;
    float value[23] {0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.1f, 1.0f};
    bool stereo = true, changed = false, gliding = false;
    float drive_to = 0, drive = 0, top_to = 0, top = 0, a_to = 0, a = 0, b_to = 0, b = 0, out_to = 0, out = 0;
    float lp_to = 0, lp = 0, bias_to = 0, bias = 0, norm = 1, hi = 0, lo = 0;
    float drive_step = 0, top_step = 0, a_step = 0, b_step = 0, out_step = 0, lp_step = 0; // call-wide
    float w60 = 0, w5500 = 0, bass_gain = 0, bass_c = 0, mid_gain = 0, mid_c = 0, treble_c = 0;
    float hp_c = 0, hp_d = 0, cab_c = 0, cab_d = 0, cab_bp = 0, cab_hp = 0, taps_gain = 0, peak_c = 0, peak_d = 0;
    int tap1 = 1, tap2 = 1, size = 0, w = 0;
    Side side[2];
    std::vector<float> ring; // left and right a frame
    void reserve(float rate);
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n, bool start);
};

// AIR Tube Drive (Air::H3M::TubeDrive). Parameters: Drive, Headroom, Saturation, Output. Each side: the input
// with three times its high part above a one-pole (Saturation's cutoff) added, x the drive gain, less 0.22, held
// within +-2 and through x + x^3 (-0.1025 + 0.002914 x^2); its DC taken out at 250 / rate; x the output gain, then a
// quarter of it and three quarters of it through a second one-pole.
struct TubeDrive {
    float inv = 0, k = 0, dc_coef = 0;
    float value[4] {0.0f, 0.5f, 0.5f, 0.5f};
    float pre = 24, post = 1; // Headroom's drive and output scales
    float drive_to = 0, out_to = 0, drive = 0, out = 0, c_to = 0, c = 0, c2_to = 0, c2 = 0;
    float drive_step = 0, out_step = 0, c_step = 0, c2_step = 0;
    float lp[2] {}, dc[2] {}, lp2[2] {};
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n, bool start);
};

// AIR Ensemble (Air::H3M::Ensemble). Parameters: Rate, Depth, Delay, Shimmer, Width, Mix. One mono line of 50 ms fed
// both sides' sum, read by three heads that follow three sine-and-triangle LFOs (their delays 1, 0.9 and 1.1 x Delay)
// a step every 64 frames; out = the heads' sum +- Width x (first - second), plus the dry sound.
struct Ensemble {
    float rate = 44100, inv = 0, k = 0;
    float value[6] {0.5f, 0.5f, 0.0f, 0.5f, 1.0f, 0.75f};
    float step = 0, phase = 0;
    float dry = 1, wet = 0, depth = 0, delay = 0, shimmer = 0, width = 0;           // now
    float dry_to = 1, wet_to = 0, depth_to = 0, delay_to = 0, shimmer_to = 0, width_to = 0;
    float dry_step = 0, wet_step = 0, width_step = 0;
    float frac[3] {}, inc[3] {};
    int read[3] {100, 100, 100}, at = 0, last = 0, count = 1;
    std::vector<float> line;
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n, bool start);
};

// AIR Multi-Chorus (Air::H3M::MultiChorus). Parameters: Rate, Depth, PreDelay, Width, LowCut, Mode (Voices: 2, 4 or
// 6), LfoWave, Mix. Each side into its own line (55 ms) through a 2-pole low cut; two, four or six heads (each side's
// own) read it at PreDelay plus Depth x an LFO shape (a smoothed triangle, or the triangle with LfoWave off), their
// speeds set every 32 frames; the heads' sums through a one-pole at 1.45, spread by Width, under the dry sound.
struct MultiChorus {
    float rate = 44100, inv = 0, k = 0, k32 = 0;
    float value[8] {0.5f, 0.5f, 0.5f, 1.0f, 0.0f, 0.5f, 1.0f, 0.5f};
    int mode = 1, mode_was = 1, count = 1, size = 0, at = 0;
    bool wave = true, wave_was = true, changed = false, gliding = false;
    float depth_to = 0, delay_to = 0, width_to = 0, low_to = 0, dry_to = 1, wet_to = 0; // targets
    float depth = 0, delay = 0, width = 0, low = 0, dry = 1, wet = 0, gain = 0;          // now
    float gain_step = 0, width_step = 0, dry_step = 0, wet_step = 0;                   // call-wide
    float phase = 0, step = 0, offset = 0.4f, inner = 1;
    float lc[4] {}, hs[2] {};
    int read[6] {};
    float frac[6] {}, speed[6] {};
    std::vector<float> line[2];
    void reserve(float rate);
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n, bool start);
};

// AIR Noise Gate (Air::H3M::NoiseGate). Parameters: Threshold, Attack, Hold, Release, Depth, Denoise Filter,
// Denoise Threshold. The gain opens while the sides' mean level is above the threshold (then 6 dB lower until Hold
// runs out), rising by a step a frame (Attack), falling by a factor (Release), never under Depth. The Denoise Filter
// (a band-split detector and a high shelf; off in every Knob FX state, no knob sets it) is not made.
struct NoiseGate {
    float rate = 44100;
    float value[7] {0.6f, 0.25f, 0.25f, 0.25f, 1.0f, 0.0f, 0.5f};
    float open = 1, close = 1, attack = 1, release = 0, floor = 0, thr = 1, gain = 1;
    int hold = 0, count = 0;
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n);
};

// AIR Transient (Air::H3M::Transient). Parameters: Attack, AttackLength, Sustain, Output, Limit (the plug-in's five),
// then the part's own FastEnv, SlowEnv, Smooth, HPFilterCutoff, Curve and SustainHPFilterCutoff (at their defaults in
// every Knob FX state). Two level detectors: both sides through two 2-pole high passes (HPFilterCutoff), and through
// one more (SustainHPFilterCutoff's Q), each held at its peak (Smooth) under a fast and a slow envelope. The fast over
// the slow of the first raises (Attack above 0.5) or lowers the gain at a hit; the slow over the fast of the second
// does the same to the tail (Sustain). Output's gain, then Limit clips each side at 1.
struct Transient {
    struct Stage { float s[4] {}; }; // the last input (+ 1e-8) and three states; the output is the third
    float rate = 44100, inv = 0, k = 0;
    float value[11] {0.5f, 0.5f, 0.5f, 0.5f, 1.0f, 0.5f, 0.8f, 0.8f, 0.5f, 0.35f, 0.05f};
    bool lower = false, limit = true; // Attack under 0.5; Limit on
    float amount = 0, sus_to = 0.5f, sus = 0.5f, sus_step = 0, out_to = 1, out = 1, slope = 0.415f, cutoff = 0;
    float a_fast = 0, a_slow = 0, s_fast = 0, s_slow = 0, smooth = 0;
    float hold[2] {1, 1}, env[2] {}, senv[2] {}; // the peak holds; the attack's and the sustain's fast and slow
    float g1 = 0, q1 = 1.5f, k1 = 0, g2 = 0, q2 = 1.5f, k2 = 0;
    Stage hp[4], sh[2]; // HPFilterCutoff's: left, left again, right, right again; SustainHPFilterCutoff's: left, right
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n, bool start);
};

// AIR Pumper (Air::H3M::Pumper). Parameters: Depth, AttackTime, HoldTime, ReleaseTime, ReleaseShape, Shift (Trigger
// Offset), Speed. A gain that drops to (1 - Depth)^2 (Attack), holds, and comes back up on a curve (Release, Release
// Shape), started on the host's beat grid: every 1 / Speed beats of the transport's position (Speed 0.25 .. 12 a
// beat), Shift's -100 .. 100 ms later. The host gives the transport's position in beats.
struct Pumper {
    float rate = 44100, fpb = 22050; // frames a beat
    double bpm = 120, bpf = 120.0 / 60.0 / 44100.0;
    float value[7] {0.8f, 0.05f, 0.1f, 0.6f, 0.1f, 0.5f, 0.3f};
    int state = 3;
    int32_t elapsed = 10000000; // frames since the last pump
    int64_t count = 22050;      // frames to the next look at the beat grid
    float phase = 1, gain = 1, span = 1, base = 0, depth = 0, inc[4] {}, shape = 1, speed = 1, shift = 0;
    float least = 1, from = 0, to = 0, t = 0; // the attack's lowest; the release's step: from, to, the way between
    void prepare(float rate);
    void set(unsigned n, float v);
    void tempo(double bpm);
    void jump(double pos); // the host's position moved (or the transport started): the grid read again
    // `pos`: the position at the start of the stock app's 64-frame call these frames are in, `first` their place in it.
    void process(float* l, float* r, unsigned n, double pos, unsigned first);

private:
    int64_t until(double pos, unsigned i) const;
};

// AIR Limiter (Air::H3M::Maximizer in its limiter mode, as the stock app's AirLimiter makes it). Parameters: Gain,
// Ceiling, LookAhead, Release, Knee, LF Mono. The input x Gain (-12 .. 36 dB), its side's lows under 1 Hz moved to the
// mid (LF Mono off), into a ring of 22 ms and a call. Each call, from its last frame back, the larger side's peak held
// with a fall of 1 - exp(-4447 / rate) a frame; the gain 1 / that peak where it is above 1, taken at once when lower
// and followed at Release's rate when higher, on the sound 8 frames back, x Ceiling (-24 .. 0 dB, less 0.1 dB). Made
// as Knob FX sets it: LookAhead, Knee and LF Mono at 0 (no Knob FX knob changes them).
struct Maximizer {
    float inv = 0, k = 0;
    float value[6] {0.25f, 1.0f, 0.0f, 0.5f, 0.0f, 0.0f};
    float gain_to = 1, gain = 1, ceil_to = 1, ceil = 1, gain_step = 0, ceil_step = 0; // targets, now, steps a frame
    float release = 0, rel = 0, cur = 1, fall = 0, lf = 0, lp[2] {}, fade = 0;
    int size = 0, w = 0, ahead = 8, from = 8, to = 8; // the ring's size and write place; the read places
    std::vector<float> bl, br;
    float env[64] {};
    void reserve(float rate);
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n, bool start); // n at most 64: the stock app's call
};

// AIR Soft Clipper (Air::H3M::SoftClipper). Parameters: Drive, Curve (Shape), PostGain, Mix, OutLevel, ADAA,
// StereoLink, ReleaseMode, ReleaseTime, TruePeakLim. Each side x Drive through a tanh, sine or two-segment curve (as a
// gain f(x) / x), then a peak limiter at 1 (an intersample estimate with True Peak). ADAA (anti-aliasing) is not made:
// no Knob FX knob sets it and every Knob FX state has it off.
struct SoftClipper {
    float inv = 0, k = 0;
    float value[10] {0.5f, 0.0f, 1.0f, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f, 0.35f, 0.0f};
    int curve = 0;
    bool link = false, release_mode = false, true_peak = false;
    float knee = 0.5f, release = 0, attack = 0;
    float drive_to = 0, out_to = 0, post_to = 0, wet_to = 0, dry_to = 0;          // targets
    float drive = 0, out = 0, post = 0, wet = 0, dry = 0;                          // now
    float drive_step = 0, out_step = 0, post_step = 0, wet_step = 0, dry_step = 0;
    float gain[2] {1, 1}, limit = 1, last[2] {}, before[2] {};
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n, bool start);
};

// AIR Filter, Knob FX's BP Filter (Air::H3M::SaturationFilter). Parameters: FilterType, FilterAlgorithm,
// DistortionMode, DistortionGain, CutoffFrequency, ResonanceFactor, OutputGain. Made only as Knob FX sets it (Filter
// Mode 0, Filter Type 5 of 0..22: a 4-pole band pass, Saturation Type 5 of 0..5, no drive, Output Gain 1): a ladder of
// four one-pole stages with a soft clip on its input and its fed-back fourth stage, the band pass 2 x2 - 4 x3 + 2 x4,
// x 4 through a DC trap, x 4.15. The stock part fades its output in over 30 ms from its start.
struct SaturationFilter {
    float rate = 44100, inv = 0;
    float value[7] {0.0f, 0.21739131f, 1.0f, 0.0f, 0.5f, 0.5f, 1.0f};
    float g_to = 0, q11 = 0, q = 0, c2c = 0, c30 = 4, c34 = 0, c40 = 1, c44 = 0, c48 = 0, c5c = 0;
    float a4 = 0, a8 = 0, bc = 0, c0 = 0, cc = 0, d0 = 0;
    float fade = 0, fade_step = 0, gain = 1;
    int state = 4;
    bool started = false;
    struct Channel {
        float cut = 0.01f, s[4] {}, fb_prev = 0, fb = 0, mix_prev = 0, hp1 = 0, d4 = 0, d8 = 0;
        float bias = 0, bias2 = 0, held = 0, count = 0;
        bool gliding = false;
    } ch[2];
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n, bool start);
    float tick(Channel& c, float x) const;
};

// AIR Delay (Air::H3M::FinalDelay). Parameters: Time, Sync, L/R Ratio, Feedback, FdbkFilterFreq (Damp),
// FdbkFilterReso, FdbkResoFreq, LowCut, Width, Mix. One interleaved line of 4 s a side; each side's head (Sync: a note
// value at the tempo) through a one-pole low pass (Damp) and a peaking filter (Reso), a level follower holding the
// fed-back sound under 0.7, then fed back into the line: crossed side to side at a ratio of 0.5, both sides from the
// longer head otherwise. The wet sound narrowed by Width, high-passed (LowCut). A new time crossfades over 1 / 32 s.
struct FinalDelay {
    float rate = 44100, inv = 0, k = 0;
    double bpm = 120, frames_per_beat = 22050; // the host's tempo, and frames a beat at it
    float value[10] {0.44f, 1.0f, 0.5f, 0.4f, 1.0f, 0.0f, 0.5f, 0.0f, 1.0f, 0.5f};
    bool sync = true, ratio_on = false;
    int len = 0, at = 0;                                  // the line's length and the write place, in samples
    int time_to[2] {}, time_new[2] {}, time[2] {};        // a side's head, in samples back (set, latched, now)
    unsigned changes = 0, seen = 0;
    float wet_to = 0, dry_to = 1, fb_value = 0, width_to = 0;
    float wet = 0, dry = 1, fb = 0, width = 0, pos = 0, fade = 0;
    float hp[2] {}, hp_c = 0, lp[2] {}, lp_c = 0, side_gain[2] {1, 1}, fb_scale = 1, level = 0, attack = 0, release = 0;
    float peak_hz = 0, peak_a = 1;
    float bq_to[5] {}, bq[5] {}, bq_k = 0, z[4] {};      // the peaking filter: b0 b1 b2 a1 a2, its states
    // call-wide steps (set at a call's start)
    float width_step = 0, dry_step = 0, wet_step = 0, fb_step = 0, fade_step = 0, pos_step = 0;
    bool changing = false, ratio_now = false;
    std::vector<float> line;
    void reserve(float rate);
    void prepare(float rate);
    void set(unsigned n, float v);
    void tempo(double bpm); // the host's tempo change
    // `start`, `end`: the first and the last frames of one of the stock app's 64-frame calls.
    void process(float* l, float* r, unsigned n, bool start, bool end);

private:
    void times();
    void gains();
    void design(bool reset);
};

// AIR Spring Reverb (Air::H3M::SpringReverb). Parameters: PreDelay, RevTime, LowCut, Diffusion, Width, Mix. Both
// sides' sum, pre-delayed, through a spring's impulse response run at a third of the rate (two 4th-order 11 kHz low
// passes around it, the response held between), a low shelf, four all-passes and four 0.2 s lines fed back into each
// other; Width spreads two of their reads. A PreDelay change fades the reverb out and back in.
struct SpringReverb {
    struct Section { // the stock app's 4th-order low pass in double precision (0x4261740, 0x4261790 and its process)
        double s[13] {};
        void start(float cycles); // cutoff in cycles a frame
        double tick(double x);
    };
    float rate = 44100, inv = 0, k = 0;
    float value[6] {0.1f, 0.6f, 0.5f, 1.0f, 0.0f, 0.5f};
    int a_size = 0, a_at = 0, b_size = 0, b_at = 0, predelay = 0, duck = 0, dec = 1, dec_n = 3, hist_at = 1, taps = 0;
    bool pending = false;
    float lp = 0, lc_to = 0, lc_gain_to = 0, lc = 0, lc_gain = 0, diff_a_to = 0, diff_b_to = 0, diff_a = 0, diff_b = 0;
    float tap_c = 0, rt_to = 0, rt = 0, wet_to = 0, dry_to = 1, width_to = 0, wet = 0, dry = 1, width = 0;
    float tap[4] {}, fir_out = 0, b_len = 0;
    const float* ir = nullptr;
    Section aa, post;
    // call-wide steps and read offsets (set at a call's start)
    float diff_a_step = 0, diff_b_step = 0, rt_step = 0, lc_step = 0, lc_gain_step = 0, width_step = 0, dry_step = 0, wet_step = 0;
    int off_38 = 0, off_ap = 0, off[4] {}, off_b[5] {};
    std::vector<float> a, b[4], hist;
    void reserve(float rate);
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n, bool start);
};

// AIR Diff Delay (Air::H3M::DiffusorDelayMKII). Parameters: Mix, Delay, Fdbk, HiDamp, Diffusion, Sync, LoCut, Pan,
// Width. One mono line of 1.51 s fed both sides' mean and the longer head through a damping one-pole, then three
// nested all-passes (Diffusion's spread); two heads (the left one longer by Diffusion) high-passed (LoCut), spread by
// Width and panned. A new time fades the delay out, clears the line and fades in.
struct DiffusorDelay {
    float rate = 44100, inv = 0, k = 0, beat = 22050; // beat: frames a beat
    double bpm = 120;
    float value[9] {0.4f, 0.4f, 0.5f, 0.35f, 0.4f, 1.0f, 0.0f, 0.5f, 1.0f};
    bool sync = true, fading_out = false, fading_in = false;
    int size = 0, at = 0, time_to[2] {}, time[2] {};
    unsigned changes = 0, seen = 0;
    float fb = 0, damp_c = 1, damp = 0, lc_c = 0, lc[2] {}, spread_to = 0, spread = 0, fade = 0, width = 1;
    float pan_to[2] {1, 1}, pan[2] {1, 1};
    // call-wide (set at a call's start)
    float pan_step[2] {}, dry = 1, wet = 0, fade_end = 0.001f;
    int head[2] {}, ap[4] {};
    bool from_right = false;
    std::vector<float> line;
    void reserve(float rate);
    void prepare(float rate);
    void set(unsigned n, float v);
    void tempo(double bpm);
    void process(float* l, float* r, unsigned n, bool start);

private:
    void times();
};

// AIR Reverb (Air::H3M::StereoReverb; Knob FX's Reverb Small, Medium and Large are its RoomSize and ER Type).
// Parameters: LowCut, PreDelay, ERGain, RoomSize, RTimeMain, RTimeHigh, RTFreqHigh, HighCut, Mix, InWidth, ERType,
// ERSpread, ReverbDelay, Density, Ambience, RTimeLow, RTFreqLow, OutWidth. A low cut and an input width matrix; early
// reflections (eight taps a side from the ER Type's table) and a pre-delayed send to the late reverb: four tanks of six
// nested all-passes on prime lengths, fed back into each other through low and high shelves; a one-pole high cut and
// an output width matrix. A RoomSize, Density, ER or delay change fades the part out, takes the change and fades back
// in. ER Types other than Knob FX's three (5, 7 and 12) give no reflections here.
struct StereoReverb {
    struct Tank {
        int size = 0, last = 0, at = 0, tap[6] {};
        float c[6] {}, y3 = 0;
        std::vector<float> line[6];
    };
    struct Late {
        float rate = 44100, dens = 1, dens_to = 1, room = 1, room_to = 1, rt = 0.5f, rt_lo = 0.5f, rt_hi = 0.5f;
        float g = 0, g_base = 0, g_scale = 0, m = 0, l = 0, h = 0, amb1 = 0, amb2 = 0, e = 0, e_rate = 0, e_to = 0;
        float lo_a = 0, lo_b = 0, hi_a = 0, hi_b = 0, lo[4][2] {}, hi[4][2] {}, out[4] {};
        bool fade = false, pending = false, prepared = false;
        unsigned changes = 0, taken = 0;
        Tank tank[4];
        void reserve(float rate);
        void prepare(float rate);
        void taps();
        void density(float v);
        void size(float v);
        void ambience(float v);
        void time(float v);
        void time_low(float v);
        void time_high(float v);
        void freq_low(float x);
        void freq_high(float x);
        void process(float* l, float* r, unsigned n, bool end);
    };
    struct Side {
        int pre = 0, off[9] {}, pos[9] {}, size = 0, last = 0, at = 0;
        float gain_to[8] {}, gain[8] {}, sum = 0;
        bool on = false, on_to = false;
        std::vector<float> line;
        int clamp(int d) const { const int x = d >= size ? last : d; return x < 0 ? 0 : x; }
        void take();
    };
    struct Early {
        float rate = 44100, spread = 1, g = 0, g_base = 0, g_scale = 0, e = 0, e_rate = 0, e_to = 0;
        int type = 0;
        bool fade = false, active = true, pending = false, prepared = false;
        unsigned changes = 0, taken = 0;
        Side side[2];
        void reserve(float rate);
        void prepare(float rate);
        void build();
        void changed(); // after a change: counted for the process (prepared) or taken at once
        void set_type(int t);
        void set_spread(float v);
        void predelay(float v2);
        void delay(float v2);
        void process(float* l, float* r, float* el, float* er, unsigned n, bool end);
    };
    float rate = 44100, inv = 0, k = 0;
    float value[18] {0.0f, 0.0f, 0.5f, 1.0f, 0.5f, 0.5f, 0.5f, 0.75f, 0.5f, 0.5f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.5f, 0.5f, 0.5f};
    // the low cut (the stock app's 2-pole filter, its type 6): the cutoff in cycles a frame glides 1 % a millisecond
    float lc_to = 0, lc = 0, lc_g = 0, lc_q = 1.5f, lc_k = 0, lc_s[2][4] {};
    int lc_count = 1, lc_period = 44;
    float in_m[4] {}, out_m[4] {}, hc_a = 0, hc_b = 0, hc_s[2][2] {};
    float dry_to = 1, wet_to = 0, er_to = 0, late_to = 0, dry = 1, wet = 0, er = 0, late = 0;
    float dry_step = 0, wet_step = 0, er_step = 0, late_step = 0; // call-wide
    Early early;
    Late tail;
    float sl[64] {}, sr[64] {}, el[64] {}, erb[64] {};
    void reserve(float rate);
    void prepare(float rate);
    void set(unsigned n, float v);
    void process(float* l, float* r, unsigned n, bool start, bool end);
};

// The Knob FX insert's AIR effects as the stock app plays them (the stock app's AirEffect plug-in runs the part on its
// own), and Akai's own plug-ins (stock_akai.h, KnobAkai): the effect's list index (stock_knob_fx.h) and its state's
// values. Effects not made here (decoded() false) pass the sound through; their caller plays Melodee's stand-in.
class KnobAir {
public:
    static constexpr unsigned block = 64;
    static constexpr unsigned emulator_block = 4096; // the emulators' H3 settings keep their default block
    static bool decoded(unsigned fx);
    KnobAir(); // sized for 96 kHz: no allocation after
    void prepare(float rate);
    void tempo(double bpm); // the host's tempo (tempo-synced effects)
    // The transport's position in beats at the next frame while it plays (the stock app's AirEffect host gives its
    // playhead each block); otherwise the insert's own count goes on at the tempo. A move of more than 0.01 beats from
    // that count reads the beat grid again (Pumper).
    void position(double beats);
    // The effect and its values (count of them): the part set to them and its state cleared.
    void start(unsigned fx, const float* values, unsigned count);
    void set(unsigned n, float v);
    unsigned effect() const { return fx; }
    void process(float* l, float* r, unsigned n);
    // A delay or reverb whose last block played above 1e-6 (the stock app's silence test, 0x40f6840): its echoes run on.
    bool ringing() const { return ringing_; }

private:
    unsigned fx = ~0u, phase64 = 0;
    float rate = 44100;
    double bpm_ = 120, pos_ = 0; // pos_: the beats at the next frame
    bool ringing_ = false;
    VintageFlanger flanger;
    VintagePhaser phaser;
    TubeDrive tube;
    Ensemble ensemble;
    MultiChorus chorus;
    NoiseGate gate;
    Transient transient;
    Pumper pumper;
    SoftClipper clipper;
    SaturationFilter bp;
    Maximizer limiter;
    AmpSimulator amp;
    FinalDelay delay;
    SpringReverb spring;
    DiffusorDelay diff;
    StereoReverb reverb;
    KnobAkai akai;
    // Vinyl and Tape Emulator: Akai's JUCE hosts around one AIR FlavourMKII (FINDINGS "Knob FX: the emulators").
    void emulator_set(unsigned n, float v);
    FlavourMKII emu;
};

} // namespace melodee::stock
