// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/halfband.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

// The 2:1 decimator: unity at DC, its passband and stopband, a fixed delay
// whatever the block sizes.
inline void halfband_tests() {
    const auto check = [](bool ok, const char* message) {
        if (!ok) { std::fprintf(stderr, "halfband: %s\n", message); std::exit(1); }
    };
    using melodee::Halfband;
    constexpr double pi = 3.14159265358979323846;
    // The filter at the input rate, read back through both input phases:
    // an impulse on an even frame gives the even taps, on an odd frame the odd.
    std::vector<double> taps(2 * 128, 0.0);
    for (unsigned phase = 0; phase < 2; ++phase) {
        Halfband h;
        std::vector<float> in(256, 0.0f), out(128);
        in[phase] = 1;
        h.process(in.data(), out.data(), 128);
        for (unsigned m = 0; m < 128; ++m) if (2 * m >= phase) taps[2 * m - phase] = out[m];
    }
    // Gain at `fraction` of the output's Nyquist, in dB.
    const auto gain = [&](double fraction) {
        double re = 0, im = 0;
        const double w = pi * fraction * 0.5;
        for (unsigned n = 0; n < taps.size(); ++n) { re += taps[n] * std::cos(w * n); im -= taps[n] * std::sin(w * n); }
        return 10 * std::log10(std::max(re * re + im * im, 1e-24));
    };
    Halfband dc;
    std::vector<float> ones(400, 1.0f), y(200);
    dc.process(ones.data(), y.data(), 200);
    check(std::fabs(y[199] - 1.0f) < 1e-5f, "unity at DC");
    double worst_pass = 0, worst_stop = -200;
    for (double f = 0; f <= 0.8; f += 0.005) worst_pass = std::max(worst_pass, std::fabs(gain(f)));
    for (double f = 1.2; f <= 2.0; f += 0.005) worst_stop = std::max(worst_stop, gain(f)); // folds onto 0..0.8
    check(worst_pass < 0.01, "flat to 0.8 of the output's Nyquist");
    check(worst_stop < -70, "at least 70 dB down from 1.2 of it");
    check(std::fabs(gain(1.0) + 6.02) < 0.05, "half at the output's Nyquist");
    // Block sizes do not change the output, and an impulse peaks at the stated delay.
    Halfband a, b;
    std::vector<float> imp(256, 0.0f), ya(128), yb(128);
    imp[0] = 1;
    a.process(imp.data(), ya.data(), 128);
    for (unsigned at = 0, k = 0; at < 128; ++k) {
        const unsigned n = std::min(128u - at, 1u + (k * 7) % 13);
        b.process(imp.data() + 2 * at, yb.data() + at, n);
        at += n;
    }
    for (unsigned n = 0; n < 128; ++n) check(ya[n] == yb[n], "any block sizes");
    unsigned peak = 0;
    for (unsigned n = 0; n < 128; ++n) if (std::fabs(ya[n]) > std::fabs(ya[peak])) peak = n;
    check(peak == 15 || peak == 16, "delay of 15.5 output frames");
}
