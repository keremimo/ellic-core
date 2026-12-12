// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/dsp.h"
#include "melodee/engine/tones.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

// The metronome's sounds (Command::Click's track). The first, Beep, is the engine host's own blip. The others are struck
// or shaken instruments, worked out here from how each rings (its partials and how fast each dies away) and the noise
// of its stroke: no recording. Two hits each, the bar's first beat and the others, made once, off the audio thread.
namespace melodee {

enum class ClickSound : uint8_t { Beep, Woodblock, Claves, Sticks, SideStick, Cowbell, Shaker, Pendulum, Count }; // saved: append
constexpr unsigned click_sound_count = unsigned(ClickSound::Count);
inline const char* click_sound_name(unsigned n) {
    static const char* const names[] {"Beep", "Woodblock", "Claves", "Sticks", "Side stick", "Cowbell", "Shaker", "Pendulum"};
    static_assert(sizeof(names) / sizeof(names[0]) == click_sound_count, "a name a sound");
    return names[n % click_sound_count];
}

struct ClickHit {
    static constexpr double rate = 48000; // its frames a second, at any device rate
    std::vector<float> frames;
    // The hit at `at` frames in, through the four frames round it; silent outside it.
    float read(double at) const {
        const long i = long(at), size = long(frames.size());
        auto frame = [&](long n) { return n < 0 || n >= size ? 0.0f : frames[size_t(n)]; };
        return tones_cubic(float(at - double(i)), frame(i - 1), frame(i), frame(i + 1), frame(i + 2));
    }
};

namespace click_detail {
struct Partial { double hz, level, ms; };                          // `ms`: its fall to 1/e
struct Noise { double low, high, level, ms, rise_ms = 0; };        // a band of noise, rising over `rise_ms` first

inline ClickHit hit(std::initializer_list<Partial> partials, std::initializer_list<Noise> noises, double level) {
    constexpr double two_pi = 6.283185307179586;
    double longest = 0;
    for (const auto& p : partials) longest = std::max(longest, p.ms);
    for (const auto& n : noises) longest = std::max(longest, n.ms + n.rise_ms);
    const size_t size = size_t(ClickHit::rate * longest * 7 / 1000); // e^-7: -61 dB
    std::vector<double> out(size, 0.0);
    for (const auto& p : partials)
        for (size_t f = 0; f < size; ++f) {
            const double t = double(f) / ClickHit::rate;
            out[f] += p.level * std::sin(two_pi * p.hz * t) * std::exp(-t * 1000 / p.ms);
        }
    uint32_t seed = 20011;
    for (const auto& n : noises) {
        const double up = 1 - std::exp(-two_pi * n.high / ClickHit::rate), down = 1 - std::exp(-two_pi * n.low / ClickHit::rate);
        double a = 0, b = 0, c = 0;
        for (size_t f = 0; f < size; ++f) {
            seed = seed * 1664525u + 1013904223u;
            const double white = double(seed >> 8) / 8388608.0 - 1, ms = double(f) * 1000 / ClickHit::rate;
            a += up * (white - a); b += up * (a - b); // under `high`, two poles
            c += down * (b - c);                      // over `low`
            const double shape = ms < n.rise_ms ? ms / n.rise_ms : std::exp(-(ms - n.rise_ms) / n.ms);
            out[f] += n.level * (b - c) * shape;
        }
    }
    // As loud as each other: the loudest 10 ms at the same level, as far as the peak allows.
    const size_t run = std::min(size, size_t(ClickHit::rate / 100));
    double peak = 1e-9, sum = 0, most = 1e-9;
    for (size_t f = 0; f < size; ++f) {
        peak = std::max(peak, std::fabs(out[f]));
        sum += out[f] * out[f];
        if (f >= run) sum -= out[f - run] * out[f - run];
        most = std::max(most, sum / double(run));
    }
    const double gain = std::min(0.28 / std::sqrt(most), 0.9 / peak) * level;
    ClickHit made;
    made.frames.resize(size);
    const size_t fade = size / 8;
    for (size_t f = 0; f < size; ++f) made.frames[f] = float(out[f] * gain * std::min(1.0, double(size - 1 - f) / double(fade)));
    return made;
}
} // namespace click_detail

// Each sound's two hits: [0] the bar's first beat, [1] the others (Beep's empty). Made on the first call: the engine
// host's constructor makes it, so that the audio thread never does.
using ClickHits = std::array<std::array<ClickHit, 2>, click_sound_count>;
inline const ClickHits& click_hits() {
    using click_detail::hit;
    static const ClickHits made {{
        {{{}, {}}},
        // A hollow block of hardwood: its air and its slit, short.
        {{hit({{1080, 1, 20}, {2610, 0.45, 9}, {3890, 0.22, 5}, {5830, 0.1, 3}}, {{1500, 7000, 0.5, 1.5}}, 1),
          hit({{810, 1, 22}, {1960, 0.42, 9}, {2920, 0.2, 5}, {4370, 0.08, 3}}, {{1200, 6000, 0.45, 1.5}}, 0.8)}},
        // Two rosewood rods: a free bar's partials (1, 2.76, 5.4), the first ringing on.
        {{hit({{2650, 1, 26}, {7310, 0.22, 5}, {1330, 0.06, 10}}, {{3000, 11000, 0.3, 0.8}}, 1),
          hit({{2210, 1, 28}, {6100, 0.2, 5}, {1105, 0.06, 10}}, {{2500, 10000, 0.28, 0.8}}, 0.8)}},
        // Two drumsticks: drier, many partials close together.
        {{hit({{1710, 1, 8}, {2480, 0.7, 7}, {3620, 0.5, 5}, {5150, 0.3, 3}}, {{2000, 12000, 0.9, 2}}, 1),
          hit({{1420, 1, 8}, {2090, 0.7, 7}, {3050, 0.45, 5}, {4400, 0.25, 3}}, {{1800, 10000, 0.8, 2}}, 0.8)}},
        // A stick laid across a snare, onto the rim: the shell under the crack.
        {{hit({{420, 0.8, 18}, {1690, 1, 9}, {2540, 0.6, 7}, {4010, 0.3, 4}}, {{1500, 9000, 1.2, 4}}, 1),
          hit({{360, 0.8, 18}, {1480, 0.9, 8}, {2230, 0.5, 6}, {3500, 0.25, 4}}, {{1200, 7500, 1.0, 3.5}}, 0.8)}},
        // Steel, struck on its mouth: two strong partials a fifth or so apart, their overtones, a longer ring.
        {{hit({{587, 0.8, 55}, {878, 1, 48}, {1490, 0.4, 26}, {2230, 0.35, 18}, {3170, 0.25, 12}, {4420, 0.15, 8}}, {{2000, 9000, 0.4, 1.5}}, 1),
          hit({{540, 0.9, 38}, {808, 1, 32}, {1370, 0.3, 18}, {2050, 0.22, 12}, {2910, 0.14, 8}}, {{1500, 7000, 0.3, 1.5}}, 0.8)}},
        // Seeds against the shell: noise alone, rising first.
        {{hit({}, {{4800, 13000, 1, 26, 3}}, 1),
          hit({}, {{5600, 14000, 1, 15, 2}}, 0.8)}},
        // A wind-up metronome: its escapement's tick in a wooden case, a small bell on the bar.
        {{hit({{1180, 0.8, 7}, {2070, 0.6, 5}, {3480, 0.5, 3}, {310, 0.4, 16}, {2960, 0.5, 80}, {5330, 0.2, 45}}, {{2000, 10000, 0.8, 1.2}}, 1),
          hit({{1060, 1, 7}, {1890, 0.7, 5}, {3260, 0.5, 3}, {290, 0.5, 16}}, {{1800, 9000, 0.8, 1.2}}, 0.8)}},
    }};
    return made;
}

} // namespace melodee
