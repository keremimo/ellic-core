// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/engine/stock_vibrato.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace melodee::stock {

namespace {

float bits(uint32_t b) {
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}
constexpr float eps = 1e-6f;

} // namespace

float AirRandom::unit() { return static_cast<float>(next() >> 8) * bits(0x34000001u); }
float AirRandom::bipolar() { return std::fma(static_cast<float>(next() >> 8), bits(0x34800001u), -1.0f); }

std::array<float, DoubleVibrato::wave_points>& DoubleVibrato::wave() {
    // One period, starting at 0 and going down: on each quarter u 0..1 a quintic, the first rising to 1 with slope
    // 32/21 at 0, the second back to 0; the second half the first's mirror image.
    static std::array<float, wave_points> table = [] {
        std::array<float, wave_points> t {};
        const int half = wave_points / 2, quarter = wave_points / 4;
        for (int k = 0; k <= half; ++k) {
            double y;
            if (k < quarter) {
                const double u = double(k) / quarter;
                y = (32 * u + 8 * u * u - 28 * u * u * u + 10 * u * u * u * u - u * u * u * u * u) / 21;
            } else {
                const double u = double(k - quarter) / quarter;
                y = 1 - (u + 26 * u * u - 2 * u * u * u - 5 * u * u * u * u + u * u * u * u * u) / 21;
            }
            t[std::size_t(k)] = static_cast<float>(-y);
            if (k > 0 && k < half) t[std::size_t(wave_points - k)] = static_cast<float>(y);
        }
        t[std::size_t(half)] = 0;
        return t;
    }();
    return table;
}

void DoubleVibrato::prepare(float sample_rate, unsigned block) {
    rate = sample_rate;
    const float inv = 1.0f / rate;
    glide = inv * 32.0f;
    if (glide * static_cast<float>(block) > 1.0f) glide = 1.0f / static_cast<float>(block);
    size = std::max(1, static_cast<int>(rate)); // a second, as the stock app's
    for (auto& l : line) {
        if (l.capacity() < std::size_t(size)) l.reserve(std::max<std::size_t>(std::size_t(size), 192000)); // once up to 192 kHz
        l.assign(std::size_t(size), 0.0f);
    }
    max_delay = rate * 0.02f * bits(0x3f7fbe77u);
    smooth = 1.0f - std::exp(inv * bits(0xc24017f5u));
    const float w = inv * 50.0f;
    lp_coef = std::fma(w * bits(0x418d999au), w - 1.0f, bits(0x40c90fdbu)) * w;
    at = 0;
    lp[0] = lp[1] = 0;
    phase[0] = phase[1] = 0;
    for (int& t : timer) t = 1;
    for (unsigned n = 0; n < count; ++n) apply(n);
    depth_step = 0;
    vary_now = 1;
    vary_step = 0;
    flutter = flutter_to = flutter_base;
    wow = wow_to = wow_base;
    stereo[0] = stereo_to[0];
    stereo[1] = stereo_to[1];
    balance = balance_to;
    depth = depth_to;
    dry = dry_to;
    xa = xa_to;
    xb = xb_to;
    mix = mix_to;
}

void DoubleVibrato::set(unsigned n, float v) {
    if (n >= count) return;
    p[n] = v;
    apply(n);
}

void DoubleVibrato::apply(unsigned n) {
    const float v = p[n];
    switch (n) {
    case 0: {
        const float d = v * depth_offset;
        dry_to = d < 0.05f ? std::fma(-d, 20.0f, 1.0f) : 0.0f;
        depth_to = std::sqrt(d) * d;
        break;
    }
    case 1: vary = v * 0.8f; break;
    case 2: flutter_base = flutter_to = std::fma(19.5f, v, 0.5f); break;
    case 3: drift[0] = drift[1] = v * 4.0f; break;
    case 4: stereo_to[0] = stereo_to[1] = v * v * 0.5f; break;
    case 5: wow_base = wow_to = std::fma(4.0f - 0.1f, v, 0.1f); break;
    case 6:
        if (v > 0.5f) {
            xb_to = 1.0f;
            const float a = (1.0f - v) + (1.0f - v);
            xa_to = a * a;
        } else {
            xa_to = 1.0f;
            xb_to = v * v * 4.0f;
        }
        break;
    case 7: xtype = v > 0.5f; break;
    case 8: mix_to = v; break;
    case 9: balance_to = v; break;
    case 10:
        depth_offset = v;
        apply(0);
        break;
    default: break;
    }
}

void DoubleVibrato::step_start() {
    auto ramp = [this](float to, float& cur) {
        float s = (to - cur) * glide;
        if (std::fabs(s) < eps) {
            s = 0;
            cur = to;
        }
        return s;
    };
    step_mix = ramp(mix_to, mix);
    step_xa = ramp(xa_to, xa);
    step_xb = ramp(xb_to, xb);
    step_dry = ramp(dry_to, dry);
}

float DoubleVibrato::lfo(float ph, bool last) const {
    const auto& t = wave();
    const float x = ph * 10000.0f;
    const int i = static_cast<int>(x);
    const float tr = std::trunc(x);
    const float frac = x - tr;
    const float w0 = last ? (tr + 1.0f) - x : (1.0f - x) + tr;
    const float a = t[std::size_t(i % wave_points)], b = t[std::size_t((i + 1) % wave_points)];
    return std::max(std::fma(frac, b, std::fma(w0, a, 1.0f)), 0.0f);
}

void DoubleVibrato::process(float* left, float* right, unsigned frames, bool start) {
    if (line[0].empty()) return;
    if (start) step_start();
    for (unsigned n = 0; n < frames; ++n) {
        if (--timer[0] == 0) {
            const float r1 = rng->bipolar();
            const float r = r1 + rng->bipolar();
            const float f = std::exp2((drift[0] * 0.5f) * r) * flutter_base;
            flutter_to = f;
            timer[0] = f > 1.0f ? static_cast<int>(rate / f) : static_cast<int>(rate);
        }
        if (--timer[1] == 0) {
            const float r1 = rng->bipolar();
            const float r = r1 + rng->bipolar();
            const float f = std::exp2((drift[1] * 0.5f) * r) * wow_base;
            wow_to = f;
            timer[1] = f > 0.25f ? static_cast<int>(rate * 0.25f / f) : static_cast<int>(rate);
        }
        if (--timer[2] == 0) {
            const float v = vary;
            const float r1 = rng->unit();
            const float r2 = rng->unit();
            const float len = std::fma(r2, 0.8f, 0.4f) * rate;
            const float to = std::fma(-r1, v * bits(0x3f7d70a4u), 1.0f - vary_now);
            timer[2] = timer[3] = static_cast<int>(len);
            vary_step = to / std::trunc(len);
        }
        if (--timer[4] == 0) {
            const float len = rate * 0.1f;
            timer[4] = timer[5] = static_cast<int>(len);
            depth_step = (depth_to - depth) / std::trunc(len);
        }
        const float in_l = left[n], in_r = right[n];
        line[0][std::size_t(at)] = in_l;
        line[1][std::size_t(at)] = in_r;
        // each step's shape over its length: a triangle 0 .. 2 .. 0 (the vary step by the depth's timer, the depth's
        // by the vary timer, as the stock app pairs them)
        float r = static_cast<float>(timer[4]) / static_cast<float>(timer[5]);
        const float sv = r < 0.5f ? vary_step * 4.0f * r : std::fma(0.5f - r, 4.0f, 2.0f) * vary_step;
        r = static_cast<float>(timer[2]) / static_cast<float>(timer[3]);
        vary_now = vary_now + sv;
        const float sd = r < 0.5f ? depth_step * 4.0f * r : std::fma(0.5f - r, 4.0f, 2.0f) * depth_step;
        flutter = std::fma(smooth, flutter_to - flutter, flutter);
        wow = std::fma(smooth, wow_to - wow, wow);
        stereo[0] = std::fma(smooth, stereo_to[0] - stereo[0], stereo[0]);
        stereo[1] = std::fma(smooth, stereo_to[1] - stereo[1], stereo[1]);
        balance = std::fma(smooth, balance_to - balance, balance);
        depth = depth + sd;
        if (eps > std::fabs(flutter_to - flutter)) flutter = flutter_to;
        if (eps > std::fabs(wow_to - wow)) wow = wow_to;
        if (eps > std::fabs(stereo_to[0] - stereo[0])) stereo[0] = stereo_to[0];
        if (eps > std::fabs(stereo_to[1] - stereo[1])) stereo[1] = stereo_to[1];
        if (eps > std::fabs(balance_to - balance)) balance = balance_to;
        // the two LFOs' depths in frames
        float dv = depth * vary_now;
        dv = dv * dv;
        float fast, slow;
        if (balance >= 0.5f) {
            fast = ((1.0f - balance) * dv) * 2.0f;
            slow = dv;
        } else {
            fast = dv;
            slow = (balance + balance) * dv;
        }
        const float amp_fast = max_delay * fast, amp_slow = max_delay * slow;
        const float inv = 1.0f / rate;
        const float a1 = (amp_fast * 0.5f) * (flutter > 6.0f ? 6.0f / flutter : 1.0f);
        const float a2 = (amp_slow * 0.5f) * (wow > 6.0f ? 6.0f / wow : 1.0f);
        float p1 = phase[0] + flutter * inv, p2 = phase[1] + wow * inv;
        if (p1 > 1.0f) p1 = p1 - 1.0f;
        float p1r = p1 + stereo[0];
        phase[0] = p1;
        if (p1r > 1.0f) p1r = p1r - 1.0f;
        if (p2 > 1.0f) p2 = p2 - 1.0f;
        phase[1] = p2;
        float p2r = p2 + stereo[1];
        if (p2r > 1.0f) p2r = p2r - 1.0f;
        const float d_l = std::fma(a1, lfo(p1, false), lfo(p2, false) * a2);
        const float d_r = std::fma(a1, lfo(p1r, false), lfo(p2r, true) * a2);
        auto read = [this](const std::vector<float>& buf, float d) {
            int k = 1;
            float dd = 1.0f;
            if (!(d < 0)) {
                dd = d + 1.0f;
                k = static_cast<int>(dd);
            }
            const float tr = std::trunc(dd);
            const int j = (at - k + size) % size;
            const float frac = dd - tr, om = (tr + 1.0f) - dd;
            return std::fma(frac, buf[std::size_t(j)], om * buf[std::size_t((j + 1) % size)]);
        };
        const float y_l = read(line[0], d_l), y_r = read(line[1], d_r);
        dry = step_dry + dry;
        xa = step_xa + xa;
        xb = step_xb + xb;
        mix = step_mix + mix;
        float c_l, c_r;
        if (xtype) {
            c_l = y_l - in_l;
            c_r = y_r - in_r;
        } else {
            // the cross-modulation through the part's own compressor: its input the side times its delayed self, high
            // passed, x 12 XMod; at XMod 0 (every stock use of this file) it is silent
            lp[0] = std::fma(lp_coef, std::fma(in_l, y_l, -lp[0]), lp[0]);
            lp[1] = std::fma(lp_coef, std::fma(in_r, y_r, -lp[1]), lp[1]);
            const float g = xb * 12.0f;
            c_l = std::fma(in_l, y_l, -lp[0]) * g;
            c_r = std::fma(in_r, y_r, -lp[1]) * g;
            if (g == 0.0f) c_l = c_r = 0.0f;
        }
        const float m_l = std::fma(y_l, xa, c_l), m_r = std::fma(xa, y_r, c_r);
        left[n] = std::fma(1.0f - dry, std::fma(1.0f - mix, in_l, m_l * mix), in_l * dry);
        right[n] = std::fma(1.0f - dry, std::fma(1.0f - mix, in_r, mix * m_r), dry * in_r);
        at = (at + 1) % size;
    }
}

} // namespace melodee::stock
