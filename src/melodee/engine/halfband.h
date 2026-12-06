// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <array>
#include <cmath>
#include <cstdint>

namespace melodee {

// Two input frames to one: a 63-tap halfband lowpass (Kaiser-windowed sinc,
// cutoff at the output's Nyquist) for voices rendered at twice the output
// rate, as 88.2 kHz voices into a 44.1 kHz engine. Exactly `count` outputs
// from 2 * `count` inputs, with a fixed delay of `latency` output frames,
// so block sizes never change what comes out. Flat within 0.01 dB up to
// 0.8 of the output's Nyquist (17.6 kHz at 44.1 kHz), at least 70 dB down
// from 1.2 of it (26.5 kHz), which is all that could fold into that band.
// Mono; one per channel. No allocation; safe on the audio thread.
class Halfband {
public:
    static constexpr unsigned half = 16;              // nonzero taps each side of the centre
    static constexpr unsigned length = 4 * half - 1;  // 63 input frames
    static constexpr float latency = float(length - 1) / 4; // output frames: 15.5

    Halfband() noexcept {
        // h[k] = sinc(k/2)/2, only odd k nonzero besides the centre's 1/2.
        constexpr double beta = 7.0, pi = 3.14159265358979323846;
        const auto i0 = [](double x) {
            double sum = 1, term = 1;
            for (int k = 1; k < 40; ++k) { term *= (x / (2 * k)) * (x / (2 * k)); sum += term; }
            return sum;
        };
        const double m = double(2 * half);
        double total = 0;
        std::array<double, half> h {};
        for (unsigned i = 0; i < half; ++i) {
            const double k = double(2 * i + 1);
            const double w = i0(beta * std::sqrt(1 - (k / m) * (k / m))) / i0(beta);
            h[i] = (i % 2 ? -1.0 : 1.0) / (pi * k) * w;
            total += 2 * h[i];
        }
        // Unity at DC: the centre's 1/2 plus the odd taps' 1/2.
        for (unsigned i = 0; i < half; ++i) taps_[i] = float(h[i] * 0.5 / total);
        reset();
    }

    void reset() noexcept { line_.fill(0.0f); at_ = 0; }

    // `in` holds 2 * count frames; `out` gets count frames. May not overlap.
    void process(const float* in, float* out, unsigned count) noexcept {
        for (unsigned m = 0; m < count; ++m) {
            push(in[2 * m]);
            push(in[2 * m + 1]);
            const float* w = line_.data() + at_; // w[0] newest, w[length - 1] oldest
            constexpr unsigned c = length / 2;
            float y = 0.5f * w[c];
            for (unsigned i = 0; i < half; ++i) {
                const unsigned k = 2 * i + 1;
                y += taps_[i] * (w[c - k] + w[c + k]);
            }
            out[m] = y;
        }
    }

private:
    void push(float x) noexcept {
        at_ = at_ == 0 ? length - 1 : at_ - 1;
        line_[at_] = line_[at_ + length] = x; // doubled, so a window never wraps
    }

    std::array<float, half> taps_ {};
    std::array<float, 2 * length> line_ {};
    unsigned at_ = 0;
};

} // namespace melodee
