// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/dsp.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

// Tones' stretch, as a kit pad (engine/sampler.cpp) and an audio track's clip (engine/audio_player.cpp) both play it:
// taps of 60 ms windows, half overlapped, each starting where it reads most like the one playing (WSOLA), and hits
// found ahead and played whole, once, on time. What differs (where the frames lie, loops, what is pinned) the player
// hands in: `mono(n)` frame n as one side, silent where it may not be read; `inside(q)` whether a tap may start at q.
namespace melodee {

struct TonesTaps {
    static constexpr uint32_t edge = 88;            // frames a tap cut by a hit fades over
    static constexpr double align_seconds = 0.012;  // how far either side of its place a tap may start
    static constexpr double hit_seconds = 0.03;     // the least between two hits
    static constexpr long hit_run = 64;             // frames a hit is looked for in at a time
    // Beats uses taps 0 and 1; Tones up to four (two fading out at a hit while two start on it).
    std::array<double, 4> tap {};
    std::array<uint32_t, 4> tap_age {};
    std::array<bool, 4> tap_on {};
    std::array<double, 4> tap_from {};             // Tones: where each tap began
    std::array<float, 4> tap_gain {1, 1, 1, 1};    // Tones: 1, or falling to 0 after a hit cut it
    // Tones' hits: the next hit ahead of `place` (in its own lap on a kit pad's loop), found by reading
    // ahead to `hit_scan`, and the last one cut on. Taps do not read across a hit ahead of them; when the place
    // reaches it, those playing fade out over a short edge and a tap starts on it at full.
    bool hits = false, hit_ahead = false;
    double hit_at = 0, hit_scan = 0, hit_last = 0;
    float hit_before = 0;
    // Tones: the next tap's start, worked out ahead at `prepare_at` frames into the hop (a voice's own point in it,
    // so a chord's voices do not all search in the same block).
    bool prepared = false;
    uint32_t prepare_at = 0;
    double next_start = 0;
    uint32_t window = 1, hop = 1, since_hop = 0;

    // Tones from `at`, its level there `before` (hit energy): a tap at the top of its window, so it starts at full;
    // `fresh`, the next one fading in under it too, else that one opens on the next frame.
    void begin_tones(double at, double way, float before, bool fresh) {
        tap_on = {};
        tap_gain = {1, 1, 1, 1};
        since_hop = hop; // a tap at once
        hit_ahead = false;
        hit_last = at;
        hit_before = before;
        hit_scan = at + way * double(hit_run);
        prepared = false;
        open_tap(at, window / 2);
        if (fresh) { open_tap(at, 0); since_hop = 0; }
    }

    // The tap the next one overlaps: the youngest at full (-1 none).
    int playing_tap() const {
        int playing = -1;
        for (unsigned t = 0; t < 4; ++t)
            if (tap_on[t] && tap_gain[t] >= 1.0f && (playing < 0 || tap_age[t] < tap_age[unsigned(playing)])) playing = int(t);
        return playing;
    }

    // A tap from `at`, `age` into its window, in a free slot, else the oldest's.
    void open_tap(double at, uint32_t age) {
        unsigned pick = 4;
        for (unsigned t = 0; t < 4 && pick == 4; ++t) if (!tap_on[t]) pick = t;
        if (pick == 4) { pick = 0; for (unsigned t = 1; t < 4; ++t) if (tap_age[t] > tap_age[pick]) pick = t; }
        tap[pick] = tap_from[pick] = at; tap_age[pick] = age; tap_on[pick] = true; tap_gain[pick] = 1.0f;
    }

    // The place reached the hit ahead. The taps playing fade out over the edge; two start on the hit, one at the
    // top of its window and the next fading in under it, as a voice starts.
    void cut_on_hit() {
        for (unsigned t = 0; t < 4; ++t)
            if (tap_on[t] && tap_gain[t] >= 1.0f) tap_gain[t] = 0.999f;
        open_tap(hit_at, window / 2);
        open_tap(hit_at, 0);
        since_hop = 0;
        prepared = false;
        hit_last = hit_at;
        hit_ahead = false;
    }

    // Tap t's weight `w` under the hits: falling after one cut it, and out before the one ahead, which is the place's
    // to start, not this tap's. `place()`: where the tap reads, on the place's lap. False: the tap is over.
    template <class Place> bool hit_weight(unsigned t, double way, float& w, const Place& place) {
        if (tap_gain[t] < 1.0f) {
            tap_gain[t] -= 1.0f / edge;
            if (tap_gain[t] <= 0.0f) { tap_on[t] = false; return false; }
            w *= tap_gain[t];
        }
        if (hit_ahead && (hit_at - tap_from[t]) * way > 0) {
            const double gap = (hit_at - place()) * way;
            if (gap <= 0) { tap_on[t] = false; return false; }
            if (gap < edge) w *= float(gap / edge);
        }
        return true;
    }

    // Reads on from `hit_scan`, hit_run frames at a time, until a hit (a run four times the level of recent peaks,
    // not quiet, `spacing` or more after the last) or as far as `horizon` and `ready_to` (what may be read) let it.
    // `energy(n)`: the levels of hit_run frames from n on, added up.
    template <class Energy, class Within>
    void scan_hits(double way, double horizon, double ready_to, double spacing, const Energy& energy, const Within& within) {
        while ((horizon - hit_scan) * way > 0 && (ready_to - hit_scan) * way > 0 && within(hit_scan)) {
            const float e = energy(std::lround(hit_scan));
            const bool hit = e > 4.0f * hit_before && e > 64 * 0.02f && (hit_scan - hit_last) * way >= spacing;
            hit_before = std::max(e, hit_before * 0.97f); // the level it rises from: recent peaks, slowly let go
            if (hit) { hit_at = hit_scan; hit_ahead = true; hit_scan += way * 64; return; }
            hit_scan += way * 64;
        }
    }

    struct AlignScratch {
        std::array<float, 384> ref {};      // what the playing tap reads over the overlap, a point every 8 frames
        std::array<float, 8192> span {};    // the mono sound around where it starts, on the same points' grid
    };

    // The next tap's start (WSOLA). Within `search` frames of `natural`, where it would start, the start whose read (at
    // `step`, the pitch) is most like what the playing tap reads over the frames they overlap, so the two windows add
    // in phase instead of beating. Hits (scan_hits) are read once each, on time. `from` and `age`: where the playing tap
    // will read, and its age, when the new one starts; `advance`: how fast the place moves.
    template <class Mono, class Inside>
    double align(AlignScratch& s, double from, uint32_t age, double natural, double step, double advance, double way, double search,
                 const Mono& mono, const Inside& inside) const {
        if (age >= window) return natural;
        const unsigned overlap = window - age;
        const double reach = double(overlap) * step; // what the playing tap reads before it is gone
        // A hit ahead that a tap from here would read: it starts as far back as it needs to reach the hit as the place
        // does (a pitch up re-reads what came before it; a pitch down starts nearer). None reads the last hit again.
        double target = natural;
        bool to_hit = false;
        if (hit_ahead && advance > 1e-6) {
            const double ahead = (hit_at - natural) * way;
            if (ahead > 0 && ahead < double(window) * step) { target = hit_at - way * ahead * step / advance; to_hit = true; }
        }
        if (hits && (target - hit_last) * way < 64) target = hit_last + way * 64;
        // The playing tap's read over the overlap, a point every 8 output frames.
        const unsigned points = std::min<unsigned>(unsigned(s.ref.size()), overlap / 8);
        if (points < 16) return natural;
        const double gap = reach / points; // input frames between points
        if (gap <= 1e-6) return natural;
        float heard = 0;
        for (unsigned k = 0; k < points; ++k) { s.ref[k] = mono(std::lround(from + way * k * gap)); heard += s.ref[k] * s.ref[k]; }
        if (heard < 1e-8f) return natural;
        auto allowed = [&](long q) {
            if (hits && (double(q) - hit_last) * way < 64) return false;            // the last hit's start is not read again
            if (to_hit && (double(q) - target) * way > 0) return false;             // nor does it reach the next hit early
            return inside(q);
        };
        // Coarse: starts `gap` apart across the search, read off one grid of points (span), so each candidate is a plain
        // run of it; every `skip`th, so they are 4 or more frames apart.
        const unsigned across = unsigned(2 * search / gap) + 1, skip = std::max(1u, unsigned(std::ceil(4.0 / gap)));
        if (across + points > s.span.size()) return natural;
        const double grid0 = target - way * search;
        for (unsigned n = 0; n < across + points; ++n) s.span[n] = mono(std::lround(grid0 + way * n * gap));
        auto dot = [&](const float* x, float& energy) {
            float c0 = 0, c1 = 0, e0 = 1e-9f, e1 = 0;
            unsigned k = 0;
            for (; k + 1 < points; k += 2) { c0 += x[k] * s.ref[k]; c1 += x[k + 1] * s.ref[k + 1]; e0 += x[k] * x[k]; e1 += x[k + 1] * x[k + 1]; }
            if (k < points) { c0 += x[k] * s.ref[k]; e0 += x[k] * x[k]; }
            energy = e0 + e1;
            return c0 + c1;
        };
        long best = std::lround(target);
        float best_score = -1e30f;
        for (unsigned c = 0; c < across; c += skip) {
            const long q = std::lround(grid0 + way * c * gap);
            if (!allowed(q)) continue;
            float e;
            const float sc = dot(s.span.data() + c, e) / std::sqrt(e);
            if (sc > best_score) { best_score = sc; best = q; }
        }
        if (best_score <= -1e29f) return allowed(std::lround(target)) ? target : natural;
        // Fine: each frame either side of the coarse pick, its points read where they fall.
        const long coarse = best, reach_fine = long(std::ceil(skip * gap));
        for (long q = coarse - reach_fine; q <= coarse + reach_fine; ++q) {
            if (q == coarse || !allowed(q)) continue;
            for (unsigned k = 0; k < points; ++k) s.span[k] = mono(q + std::lround(way * k * gap));
            float e;
            const float sc = dot(s.span.data(), e) / std::sqrt(e);
            if (sc > best_score) { best_score = sc; best = q; }
        }
        return target + double(best - std::lround(target));
    }
};

// A cubic (Hermite) read through four frames, `frac` of the way from b to c: clean of linear reading's dulled,
// folded top. Tones' reads at a frame a frame or slower.
inline float tones_cubic(float frac, float a, float b, float c, float d) {
    const float c1 = 0.5f * (c - a), c2 = a - 2.5f * b + 2.0f * c - 0.5f * d, c3 = 0.5f * (d - a) + 1.5f * (b - c);
    return ((c3 * frac + c2) * frac + c1) * frac + b;
}

// A Kaiser-windowed sinc (beta 7), eight zero crossings either side, 256 points between crossings: Tones' reads
// faster than a frame a frame, its crossings spread by the speed so the band ends below the output's half rate.
struct BandKernel {
    static constexpr int half = 8, per = 256;
    std::array<float, (half + 2) * per> weights {}; // zeros past the last crossing, so a read never checks its end
    BandKernel() {
        auto bessel = [](double x) { double sum = 1, term = 1; for (int k = 1; k < 32; ++k) { term *= (x / (2 * k)) * (x / (2 * k)); sum += term; } return sum; };
        const double beta = 7.0, norm = bessel(beta);
        for (int i = 0; i < half * per; ++i) {
            const double x = double(i) / per, ratio = x / half;
            const double window = bessel(beta * std::sqrt(1 - ratio * ratio)) / norm;
            const double sinc = i == 0 ? 1.0 : std::sin(dsp::pi * x) / (dsp::pi * x);
            weights[size_t(i)] = float(window * sinc);
        }
    }
    float at(float x) const { // x in crossings, |x| < half + 1
        const float place = std::fabs(x) * float(per);
        const int i = int(place);
        const float f = place - float(i);
        return weights[size_t(i)] + (weights[size_t(i) + 1] - weights[size_t(i)]) * f;
    }
};
inline const BandKernel band_kernel; // built at start-up, not on the audio thread

// Tones' band-limited reads, a table a voice for its speed: 33 places between two frames, each a row of weights
// summed to one, over `count` frames from `half` - 1 before the frame read. Worked out again when the speed moves
// more than 0.5 %. On the heap: 10 kB a voice.
struct BandRows {
    static constexpr long reach = 40; // frames a read may take either side of its place, at most
    double step = 0;
    int half = 0, count = 0;
    std::array<float, 33 * 76> weights {};

    void tune(double voice_step) { // at most 4x
        const double speed = std::min(voice_step, 4.0);
        if (std::fabs(speed - step) <= speed * 0.005) return;
        const double band = 0.9 / speed; // where the kernel's crossings fall, in input frames
        step = speed;
        half = int(std::ceil(BandKernel::half / band));
        count = (2 * half + 3) / 4 * 4; // whole fours (NEON), the last weights 0
        for (int p = 0; p <= 32; ++p) {
            float* row = weights.data() + size_t(p) * size_t(count);
            const double place = p / 32.0;
            double sum = 0;
            for (int k = 0; k < count; ++k) {
                row[k] = k < 2 * half ? band_kernel.at(float((k - half + 1 - place) * band)) : 0.0f;
                sum += row[k];
            }
            const float scale = sum > 1e-9 ? float(1.0 / sum) : 0.0f;
            for (int k = 0; k < count; ++k) row[k] *= scale;
        }
    }

    // The sound at `at`: two rows, for the places either side of it, blended. `in_row(first, last)`: every frame from
    // `first` to `last` is there to read; else each is read at `place(n)`.
    template <class InRow, class Place>
    void read(const float* l, const float* r, double at, const InRow& in_row, const Place& place, float& out_l, float& out_r) const {
        const long i = long(std::floor(at));
        const float where = float(at - double(i)) * 32.0f;
        const int p = std::min(int(where), 31);
        const float blend = where - float(p);
        const float* a = weights.data() + size_t(p) * size_t(count);
        const float* b = a + count;
        const long first = i - half + 1, last = first + count - 1;
        float sum_l = 0, sum_r = 0;
        if (in_row(first, last)) {
            const float* pl = l + first;
            const float* pr = r + first;
#if defined(__ARM_NEON)
            float32x4_t to_l = vdupq_n_f32(0.0f), to_r = vdupq_n_f32(0.0f);
            const float32x4_t by = vdupq_n_f32(blend);
            for (int k = 0; k < count; k += 4) { // the usual case: every frame there, in a row, four at a time
                const float32x4_t wa = vld1q_f32(a + k);
                const float32x4_t w = vfmaq_f32(wa, vsubq_f32(vld1q_f32(b + k), wa), by);
                to_l = vfmaq_f32(to_l, vld1q_f32(pl + k), w);
                to_r = vfmaq_f32(to_r, vld1q_f32(pr + k), w);
            }
            sum_l = vaddvq_f32(to_l); sum_r = vaddvq_f32(to_r);
#else
            float l4[4] {}, r4[4] {};
            for (int k = 0; k < count; k += 4) // the usual case: every frame there, in a row
                for (int j = 0; j < 4; ++j) {
                    const float w = a[k + j] + (b[k + j] - a[k + j]) * blend;
                    l4[j] += pl[k + j] * w; r4[j] += pr[k + j] * w;
                }
            sum_l = (l4[0] + l4[1]) + (l4[2] + l4[3]); sum_r = (r4[0] + r4[1]) + (r4[2] + r4[3]);
#endif
        } else {
            for (int k = 0; k < count; ++k) { // round a loop's ends, or at the file's
                const float w = a[k] + (b[k] - a[k]) * blend;
                const long m = place(first + k);
                sum_l += l[m] * w; sum_r += r[m] * w;
            }
        }
        out_l = sum_l; out_r = sum_r;
    }
};

} // namespace melodee
