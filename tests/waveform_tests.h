// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/waveform_data.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

inline void waveform_tests() {
    using namespace melodee;
    const auto check = [](bool ok, const char* message) {
        if (!ok) { std::fprintf(stderr, "waveform: %s\n", message); std::exit(1); }
    };
    const auto same = [](const SignedWaveBin& a, const SignedWaveBin& b) {
        return a.first == b.first && a.last == b.last && a.min == b.min && a.max == b.max
            && a.min_frame == b.min_frame && a.max_frame == b.max_frame;
    };
    {
        const std::array<float, 8> sound {{0.25f, -2.0f, 1.5f, -2.0f, 1.5f, 0, -0.5f, 0.75f}};
        SignedWaveBin whole, a, b, c;
        check(signed_wave_reduce(sound.data(), 100, sound.size(), 100, 108, &whole, 1) == WaveformError::None, "signed range");
        check(whole.first == 0.25f && whole.last == 0.75f && whole.min == -2 && whole.max == 1.5f
            && whole.min_frame == 101 && whole.max_frame == 102, "signed extrema, absolute positions and earliest ties");
        for (unsigned n = 0; n < sound.size(); ++n)
            check(signed_wave_add(n < 3 ? a : n < 6 ? b : c, sound[n], 100 + n) == WaveformError::None, "incremental sample");
        check(same(signed_wave_merge(signed_wave_merge(a, b), c), whole)
            && same(signed_wave_merge(a, signed_wave_merge(b, c)), whole), "hierarchy merge is associative");
        check(same(signed_wave_merge({}, whole), whole) && same(signed_wave_merge(whole, {}), whole), "empty merge");
    }
    {
        std::vector<float> sound(2001, 0.0f);
        sound[507] = -0.875f; sound[1203] = 0.9375f;
        const auto original = sound;
        std::array<SignedWaveBin, 7> whole {}, split {};
        constexpr uint32_t from = 17, to = 1979;
        check(signed_wave_reduce(sound.data(), 0, sound.size(), from, to, whole.data(), whole.size()) == WaveformError::None, "whole block");
        for (uint32_t at = 0; at < sound.size();) {
            const uint32_t count = std::min<uint32_t>(sound.size() - at, 1 + (at * 7) % 131);
            check(signed_wave_reduce(sound.data() + at, at, count, from, to, split.data(), split.size()) == WaveformError::None, "arbitrary block");
            at += count;
        }
        for (unsigned col = 0; col < whole.size(); ++col) {
            const uint32_t a = from + uint32_t((uint64_t(to - from) * col + whole.size() - 1) / whole.size());
            const uint32_t b = from + uint32_t((uint64_t(to - from) * (col + 1) + whole.size() - 1) / whole.size());
            const auto low = std::min_element(sound.begin() + a, sound.begin() + b);
            const auto high = std::max_element(sound.begin() + a, sound.begin() + b);
            const SignedWaveBin& bin = whole[col];
            check(same(bin, split[col]), "block boundaries do not change results");
            check(bin.first == sound[a] && bin.last == sound[b - 1] && bin.min == *low && bin.max == *high
                && bin.min_frame == uint32_t(low - sound.begin()) && bin.max_frame == uint32_t(high - sound.begin()), "exact bins preserve isolated transients");
        }
        SignedWaveBin excluded;
        check(signed_wave_reduce(sound.data(), 0, sound.size(), 508, 1203, &excluded, 1) == WaveformError::None
            && excluded.min == 0 && excluded.max == 0, "extrema outside interval are excluded");
        check(sound == original, "analysis leaves source unchanged");
    }
    {
        const float left[] {0.25f, -0.75f, 0.5f}, right[] {-0.25f, 0.75f, -0.5f};
        std::array<SignedWaveBin, 5> l {}, r {}, mono {};
        check(signed_wave_reduce(left, 900, 3, 900, 903, l.data(), l.size()) == WaveformError::None
            && signed_wave_reduce(right, 900, 3, 900, 903, r.data(), r.size()) == WaveformError::None
            && signed_wave_reduce(left, 900, 3, 900, 903, mono.data(), mono.size()) == WaveformError::None, "separate channels");
        for (unsigned col = 0; col < l.size(); ++col) {
            check(same(l[col], mono[col]) && l[col].empty() == r[col].empty(), "duplicated mono and stereo share timing");
            if (!l[col].empty()) check(l[col].min_frame == r[col].min_frame && l[col].first == -r[col].first, "anti-phase stays signed");
        }
        check(l[2].empty() && l[4].empty(), "short inputs keep empty bins instead of invented signal");
    }
    {
        const float sound[] {0, 0, 0, 0, 0};
        std::array<SignedWaveBin, 2> bins {};
        check(signed_wave_reduce(sound, 0, 5, 0, 5, bins.data(), bins.size()) == WaveformError::None
            && bins[0].min == 0 && bins[0].max == 0 && bins[0].min_frame == 0 && bins[1].min_frame == 3, "silence is actual zero");
        const float dc[] {-0.25f, -0.25f, -0.25f};
        SignedWaveBin bin;
        check(signed_wave_reduce(dc, 0, 3, 0, 3, &bin, 1) == WaveformError::None
            && bin.min == -0.25f && bin.max == -0.25f && bin.max_frame == 0, "negative DC is not rectified");
    }
    {
        std::array<float, signed_wave_columns + 1> sound {};
        for (unsigned n = 0; n < sound.size(); ++n) sound[n] = float(n) / signed_wave_columns;
        std::array<SignedWaveBin, signed_wave_columns> bins {};
        check(signed_wave_reduce(sound.data(), 0, sound.size(), 0, sound.size(), bins.data(), bins.size()) == WaveformError::None,
              "maximum column count accepted");
        check(bins.front().min_frame == 0 && bins.front().max_frame == 1 && bins.back().max_frame == signed_wave_columns
            && bins.back().last == 1, "ramp covers first and final frames at full width");
    }
    {
        SignedWaveBin bin;
        check(signed_wave_add(bin, 0.5f, 3) == WaveformError::None, "initial bin");
        const auto before = bin;
        const float bad[] {-0.75f, std::numeric_limits<float>::quiet_NaN(), 0.25f};
        check(signed_wave_reduce(bad, 4, 3, 3, 7, &bin, 1) == WaveformError::NonFinite && same(bin, before), "nonfinite chunk is atomic");
        check(signed_wave_add(bin, std::numeric_limits<float>::infinity(), 4) == WaveformError::NonFinite
            && same(bin, before), "nonfinite single sample rejected");
        check(signed_wave_reduce(bad, 4, 3, 6, 7, &bin, 1) == WaveformError::None && bin.last == 0.25f, "only overlap is validated");
        const auto valid = bin;
        check(signed_wave_reduce(nullptr, 0, 1, 0, 1, &bin, 1) == WaveformError::InvalidRange
            && signed_wave_reduce(bad, 0, 3, 1, 1, &bin, 1) == WaveformError::InvalidRange
            && signed_wave_reduce(bad, 0, 3, 0, 3, &bin, 0) == WaveformError::InvalidRange
            && signed_wave_reduce(bad, 0, 3, 0, 3, nullptr, 1) == WaveformError::InvalidRange
            && signed_wave_reduce(bad, 0, 3, 0, 3, &bin, signed_wave_columns + 1) == WaveformError::InvalidRange
            && same(bin, valid), "invalid requests do not mutate bins");
        const uint32_t end = std::numeric_limits<uint32_t>::max();
        check(signed_wave_add(bin, 1, end) == WaveformError::InvalidRange
            && signed_wave_reduce(bad, end - 1, 3, end - 1, end, &bin, 1) == WaveformError::InvalidRange
            && same(bin, valid), "overflow and empty sentinel rejected");
        const float value = 0.125f;
        SignedWaveBin edge;
        check(signed_wave_reduce(&value, end - 1, 1, end - 1, end, &edge, 1) == WaveformError::None
            && edge.min_frame == end - 1, "largest valid source frame");
        check(signed_wave_reduce(nullptr, 0, 0, 1, 2, &edge, 1) == WaveformError::None, "empty block");
    }
}
