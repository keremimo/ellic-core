// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/engine/stock_flavour.h"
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

// The device's glibc rounds expf, exp2f, sinf, cosf and powf correctly in all but rare cases; these do, on every libm.
float cr_exp(float x) { return static_cast<float>(std::exp(static_cast<double>(x))); }
float cr_exp2(float x) { return static_cast<float>(std::exp2(static_cast<double>(x))); }
float cr_sin(float x) { return static_cast<float>(std::sin(static_cast<double>(x))); }
float cr_cos(float x) { return static_cast<float>(std::cos(static_cast<double>(x))); }
[[maybe_unused]] float cr_pow(float x, float y) { return static_cast<float>(std::pow(static_cast<double>(x), static_cast<double>(y))); }

// The AIR parts' one-pole coefficient for w = Hz / rate (0x40f6800).
float pole(float w) { return std::fma(w - 1.0f, w * bits(0x418d999au), bits(0x40c90fdbu)) * w; }

// The AIR parts' per-call glide: 32 / rate, at most one block.
float glide_of(float inv, unsigned block) {
    const float g = inv * 32.0f;
    return g * static_cast<float>(block) > 1.0f ? 1.0f / static_cast<float>(block) : g;
}

} // namespace

// VolumeMods (Air::H3M::VolumeMods: ctor 0x4162450, prepare 0x4162890, setParameter 0x41625f0, process 0x4161d00).

void VolumeMods::prepare(float r, unsigned block) {
    if (r > 0) {
        rate = r;
        inv = 1.0f / r;
        glide = glide_of(inv, block);
    }
    coef = pole(inv * 10.0f);
    coef_drop = pole(inv * 20.0f);
    phase[0] = phase[1] = 0.75f;
    for (int& t : timer) t = 1;
    for (unsigned n = 0; n < count; ++n) set(n, p[n]);
    fast = fast_to = fast_base;
    slow = slow_to = slow_base;
    stereo[0] = stereo_to[0];
    stereo[1] = stereo_to[1];
    drop[0] = drop[1] = 1.0f;
    drop_left[0] = drop_left[1] = 0;
    balance = balance_to;
    depth = depth_to;
    vary_now = 1.0f;
    vary_step = 0.0f;
}

void VolumeMods::set(unsigned n, float v) {
    if (n > count) return;
    p[n] = v;
    apply(n, v);
}

void VolumeMods::apply(unsigned n, float v) {
    switch (n) {
    case 0: {
        const float d = v * offset;
        depth_to = std::sqrt(d) * d;
        set(8, p[8]);
        break;
    }
    case 1: vary = v * bits(0x3f4ccccdu); break;
    case 2: fast_base = fast_to = std::fma(26.0f, v, 4.0f); break;
    case 3: slow_base = slow_to = std::fma(4.0f - 0.1f, v, 0.1f); break;
    case 4: balance_to = v; break;
    case 5: fast_drift = v * bits(0x3fcccccdu); break;
    case 6: slow_drift = v * bits(0x3fcccccdu); break;
    case 7:
        stereo_raw = v;
        stereo_to[0] = stereo_to[1] = v * 0.5f;
        break;
    case 8: {
        float d = v, amount = 1.0f;
        if (depth_to < bits(0x3ecccccdu)) { // below 0.4 the drop-outs follow the depth
            d = v * 2.5f * depth_to;
            if (depth_to < bits(0x3d4ccccdu)) amount = depth_to * 20.0f;
        }
        drop_len = std::fma(d, bits(0x3ba3d70au), bits(0x358637bdu));
        drop_len_rand = d * bits(0x3dcccccdu);
        drop_gap = std::fma(-d, 0.5f, bits(0x3f0ccccdu));
        drop_gap_rand = std::fma(-d, bits(0x3fa66666u), 1.5f);
        drop_amount_to = amount;
        break;
    }
    case 9:
        offset = v;
        set(0, p[0]);
        break;
    default: break;
    }
}

float VolumeMods::lfo(float ph, bool last) const {
    const auto& t = DoubleVibrato::wave();
    const float x = ph * 10000.0f;
    const int i = static_cast<int>(x);
    const float tr = std::trunc(x);
    const float frac = x - tr;
    const float w0 = last ? (tr + 1.0f) - x : (1.0f - x) + tr;
    const float a = t[std::size_t(i % DoubleVibrato::wave_points)];
    const float b = t[std::size_t((i + 1) % DoubleVibrato::wave_points)];
    return std::max(std::fma(frac, b, std::fma(w0, a, 1.0f)) * 0.5f, 0.0f);
}

void VolumeMods::process(const float* in_l, const float* in_r, float* out_l, float* out_r, unsigned frames) {
    float d_amount = (drop_amount_to - drop_amount) * glide;
    if (std::fabs(d_amount) < eps) {
        d_amount = 0;
        drop_amount = drop_amount_to;
    }
    float d_depth = (depth_to - depth) * glide;
    if (std::fabs(d_depth) < eps) {
        d_depth = 0;
        depth = depth_to;
    }
    for (unsigned n = 0; n < frames; ++n) {
        if (--timer[0] == 0) {
            const float r1 = rng->bipolar();
            const float r = r1 + rng->bipolar();
            const float f = cr_exp2((fast_drift * 0.5f) * r) * fast_base;
            fast_to = f;
            timer[0] = f > 1.0f ? static_cast<int>(rate / f) : static_cast<int>(rate);
        }
        if (--timer[1] == 0) {
            const float r1 = rng->bipolar();
            const float r = r1 + rng->bipolar();
            const float f = cr_exp2((slow_drift * 0.5f) * r) * slow_base;
            slow_to = f;
            timer[1] = f > 0.25f ? static_cast<int>(rate * 0.25f / f) : static_cast<int>(rate);
        }
        if (--timer[2] == 0) {
            const float r1 = rng->unit();
            const float r2 = rng->unit();
            const float len = std::fma(r2, bits(0x3f4ccccdu), bits(0x3ecccccdu)) * rate;
            timer[2] = static_cast<int>(len);
            vary_step = std::fma(-vary, r1, 1.0f - vary_now) / std::trunc(len);
        }
        if (drop_left[0] == 0 && drop_left[1] == 0 && --timer[3] == 0) {
            const float len_l = std::fma(drop_len_rand, rng->unit(), drop_len);
            drop_left[0] = static_cast<int>(rate * len_l);
            if (stereo_raw > 0.5f) {
                const float len_r = std::fma(drop_len_rand, rng->unit(), drop_len);
                drop_left[1] = static_cast<int>(rate * len_r);
            } else {
                drop_left[1] = drop_left[0];
            }
            timer[3] = static_cast<int>(std::fma(drop_gap_rand, rng->unit(), drop_gap) * rate);
        }
        const float f_now = std::fma(coef, fast_to - fast, fast);
        const float s_now = std::fma(coef, slow_to - slow, slow);
        float st_f = std::fma(coef, stereo_to[0] - stereo[0], stereo[0]);
        float st_s = std::fma(coef, stereo_to[1] - stereo[1], stereo[1]);
        float bal = std::fma(coef, balance_to - balance, balance);
        const float dep = d_depth + depth;
        const float var = vary_now + vary_step;
        const float amt = d_amount + drop_amount;
        const float inc_f = f_now * inv, inc_s = s_now * inv;
        fast = f_now;
        slow = s_now;
        stereo[0] = st_f;
        stereo[1] = st_s;
        balance = bal;
        depth = dep;
        vary_now = var;
        drop_amount = amt;
        step[0] = inc_f;
        step[1] = inc_s;
        const float x_l = in_l[n], x_r = in_r[n];
        // drop-outs: each side's gain toward 0 while its count runs, else toward 1
        float to_l = 1.0f, to_r = 1.0f;
        if (drop_left[0] != 0) {
            --drop_left[0];
            if (drop_left[0] != 0) to_l = 0.0f;
        }
        if (drop_left[1] != 0) {
            --drop_left[1];
            if (drop_left[1] != 0) to_r = 0.0f;
        }
        float g_l = std::fma(to_l - drop[0], coef_drop, drop[0]);
        drop[0] = g_l;
        float g_r = std::fma(to_r - drop[1], coef_drop, drop[1]);
        drop[1] = g_r;
        if (eps > std::fabs(fast_to - f_now)) fast = fast_to;
        if (eps > std::fabs(slow_to - s_now)) slow = slow_to;
        if (eps > std::fabs(stereo_to[0] - st_f)) stereo[0] = st_f = stereo_to[0];
        if (eps > std::fabs(stereo_to[1] - st_s)) stereo[1] = st_s = stereo_to[1];
        if (eps > std::fabs(balance_to - bal)) balance = bal = balance_to;
        float a_slow, a_fast;
        if (bal < 0.5f) {
            a_slow = (dep + dep) * bal;
            a_fast = dep;
        } else {
            a_fast = (1.0f - bal) * (dep + dep);
            a_slow = dep;
        }
        float p_f = inc_f + phase[0];
        float p_s = inc_s + phase[1];
        g_l = std::fma(amt, g_l - 1.0f, 1.0f);
        g_r = std::fma(amt, g_r - 1.0f, 1.0f);
        const float vd = var * dep;
        a_slow *= vd;
        a_fast *= vd;
        if (p_f > 1.0f) p_f -= 1.0f;
        float p_fr = st_f + p_f;
        if (p_fr > 1.0f) p_fr -= 1.0f;
        if (p_s > 1.0f) p_s -= 1.0f;
        float p_sr = st_s + p_s;
        if (p_sr > 1.0f) p_sr -= 1.0f;
        phase[0] = p_f;
        phase[1] = p_s;
        const float o_l = g_l * x_l, o_r = g_r * x_r;
        const float fl = std::fma(lfo(p_f, false) - 1.0f, a_fast, 1.0f);
        const float fr = std::fma(lfo(p_fr, false) - 1.0f, a_fast, 1.0f);
        const float sl = std::fma(lfo(p_s, false) - 1.0f, a_slow, 1.0f);
        const float sr = std::fma(lfo(p_sr, true) - 1.0f, a_slow, 1.0f);
        out_l[n] = o_l * (fl * sl);
        out_r[n] = o_r * (fr * sr);
    }
}

// The AIR biquads' designs: RBJ's, w = 2 pi hz / rate, sin and cos in float.

namespace {

struct SinCos {
    float s, c;
};
SinCos angle(float hz, float rate) {
    const float w = (hz * (1.0f / rate)) * bits(0x40c90fdbu);
    return {cr_sin(w), cr_cos(w)};
}

} // namespace

void AirBiquad::low_pass(float hz, float q, float gain, float rate) {
    const SinCos w = angle(hz, rate);
    const float alpha = (w.s * 0.5f) / q;
    const float n = 1.0f / (alpha + 1.0f);
    const float b = ((1.0f - w.c) * gain) * n;
    b1 = b;
    a1 = (w.c * -2.0f) * n;
    a2 = (1.0f - alpha) * n;
    b0 = b2 = b * 0.5f;
}

void AirBiquad::high_pass(float hz, float q, float gain, float rate) {
    const SinCos w = angle(hz, rate);
    const float alpha = (w.s * 0.5f) / q;
    const float n = 1.0f / (alpha + 1.0f);
    const float b = ((w.c + 1.0f) * gain) * n;
    b1 = -b;
    a1 = (w.c * -2.0f) * n;
    a2 = (1.0f - alpha) * n;
    b0 = b2 = b * 0.5f;
}

void AirBiquad::peak(float hz, float a, float q, float gain, float rate) {
    const SinCos w = angle(hz, rate);
    const float alpha = (w.s * 0.5f) / q;
    const float d = alpha / a;
    const float lo = std::fma(-a, alpha, 1.0f);
    const float hi = std::fma(a, alpha, 1.0f) * gain;
    const float n = 1.0f / (d + 1.0f);
    const float cn = w.c * n;
    a2 = (1.0f - d) * n;
    b0 = hi * n;
    b1 = (gain * -2.0f) * cn;
    b2 = (lo * n) * gain;
    a1 = cn * -2.0f;
}

void AirBiquad::shelf_high(float hz, float a, float q, float gain, float rate) {
    const SinCos w = angle(hz, rate);
    const float m = 1.0f - a, root = std::sqrt(a), p1 = a + 1.0f, m1 = a - 1.0f;
    const float u = std::fma(m, w.c, a), v = std::fma(-m, w.c, a);
    const float x = std::fma(p1, w.c, m1) * a, y = std::fma(-p1, w.c, m1);
    const float ag = a * gain;
    const float beta = (w.s * root) / q;
    const float n = 1.0f / ((u + beta) + 1.0f);
    a2 = ((u + 1.0f) - beta) * n;
    b0 = (((beta + v) + 1.0f) * ag) * n;
    b2 = (((v + 1.0f) - beta) * ag) * n;
    b1 = (x * (gain * -2.0f)) * n;
    a1 = (y + y) * n;
}

void AirBiquad::shelf_low(float hz, float a, float q, float gain, float rate) {
    const SinCos w = angle(hz, rate);
    const float p1 = a + 1.0f, root = std::sqrt(a), m1 = a - 1.0f, ag = a * gain;
    const float x = std::fma(-p1, w.c, m1) * a, u = std::fma(m1, w.c, a), v = std::fma(-m1, w.c, a);
    const float y = std::fma(p1, w.c, m1) * -2.0f;
    const float beta = (w.s * root) / q;
    const float n = 1.0f / ((u + beta) + 1.0f);
    a2 = ((u + 1.0f) - beta) * n;
    b0 = (((beta + v) + 1.0f) * ag) * n;
    b2 = (((v + 1.0f) - beta) * ag) * n;
    b1 = ((gain + gain) * x) * n;
    a1 = y * n;
}

// ProfiledEQ (Air::H3M::ProfiledEQ: ctor 0x4121d20, prepare 0x4122c60, setParameter 0x4122e30, process 0x4122730, the
// profile 0x4121e30; profiles at 0x66b2a20, 20 values each: high pass 1 and 2 Hz, band 1 type, Hz, dB, Q, bands 2
// and 3 Hz, dB, Q, band 4 type, Hz, dB, Q, low pass 1 and 2 Hz, one unused, the gain in dB).

namespace {

const float eq_profiles[4][20] {
    {1, 1, 0, 100, 0, 0.7f, 2000, 0, 2, 200, 0, 1, 0, 2000, 0, 1, 20000, 20000, 6000, 0},
    {90, 200, 1, 100, 0, 0.7f, 2000, 0, 2, 8500, 6, 1, 1, 8500, 7, 0.9f, 14000, 14000, 5000, -2},
    {600, 600, 0, 535, -15.8f, 6.17f, 1500, -7, 2.1f, 2260, 2.9f, 6.5f, 0, 2000, 0, 1, 2580, 20000, 6000, 7.6f},
    {50, 1, 0, 362, 3.6f, 7.9f, 610, 7.6f, 7.9f, 890, -6.1f, 9.5f, 0, 2000, 0, 1, 7570, 20000, 6000, -0.4f},
};
const float* eq_profile(int n) {
    switch (n) {
    case 5: return eq_profiles[1];
    case 20: return eq_profiles[2];
    case 29: return eq_profiles[3];
    default: return eq_profiles[0];
    }
}
const float db40 = bits(0x3d6bc8e3u); // ln 10 / 40
const float db20 = bits(0x3debc8e3u); // ln 10 / 20

} // namespace

void ProfiledEQ::prepare(float r, unsigned) {
    if (r > 0) rate = r;
    const float t = rate * bits(0x3a3f5d79u);
    period = static_cast<int>(t);
    vary_period = static_cast<int>(rate * bits(0x3e99999au));
    timer[0] = timer[1] = 1;
    coef = pole((std::trunc(t) / rate) * 0.5f);
    for (unsigned n = 0; n < count; ++n) set(n, p[n]);
    depth = depth_to = depth_base;
    apply(true);
}

void ProfiledEQ::set(unsigned n, float v) {
    if (n > count) return;
    p[n] = v;
    switch (n) {
    case 0: depth_base = depth_to = v * offset; break;
    case 1: vary = v * bits(0x3f19999au); break;
    case 2: {
        const int k = static_cast<int>(static_cast<double>(31.0f * v) + 0.5);
        profile = std::min(k, 31);
        break;
    }
    case 3:
        offset = v;
        set(0, p[0]);
        break;
    default: break;
    }
}

void ProfiledEQ::apply(bool reset) {
    const float* q = eq_profile(profile);
    on[0] = q[0] > 1.0f;
    on[1] = q[1] > 1.0f;
    on[6] = on[7] = q[0] < 20000.0f;
    on[2] = q[4] != 0.0f;
    on[3] = q[7] != 0.0f;
    on[4] = q[10] != 0.0f;
    on[5] = q[14] != 0.0f;
    const float k = std::fma(depth - 1.0f, 1.0f - depth, 1.0f);
    for (int h = 0; h < 2; ++h) {
        if (!on[h]) continue;
        const float hz = (q[h] - 10.0f) * k;
        float at = hz + 10.0f, wet = 1.0f;
        if (hz < 30.0f) {
            at = 40.0f;
            wet = hz * bits(0x3d088889u);
        }
        hp_wet[h] = wet;
        f[h][0].high_pass(at, 1.0f, 1.0f, rate);
    }
    for (int l = 0; l < 2; ++l)
        if (on[6 + l]) f[6 + l][0].low_pass(std::fma(q[16 + l] - 20000.0f, k, 20000.0f), 1.0f, 1.0f, rate);
    if (on[2]) {
        if (q[2] == 0.0f) f[2][0].peak(q[3], cr_exp((q[4] * k) * db40), q[5], 1.0f, rate);
        else f[2][0].shelf_low(q[3], cr_exp((q[4] * k) * db20), q[5], 1.0f, rate);
    }
    if (on[3]) f[3][0].peak(q[6], cr_exp((q[7] * k) * db40), q[8], 1.0f, rate);
    if (on[4]) f[4][0].peak(q[9], cr_exp((q[10] * k) * db40), q[11], 1.0f, rate);
    if (on[5]) {
        const float a = cr_exp((k * q[14]) * db40);
        if (q[12] == 0.0f) f[5][0].peak(q[13], a, q[15], 1.0f, rate);
        else f[5][0].shelf_high(q[13], a, q[15], 1.0f, rate);
    }
    for (auto& s : f) {
        const float w1 = s[1].w1, w2 = s[1].w2;
        s[1] = s[0];
        s[1].w1 = w1;
        s[1].w2 = w2;
        if (reset) s[0].clear(), s[1].clear();
    }
    profile_now = profile;
    fade = fade_step = 0;
    gain = cr_exp((q[19] * k) * db20);
}

void ProfiledEQ::process(const float* in_l, const float* in_r, float* out_l, float* out_r, unsigned frames) {
    if (fade == 0.0f && profile_now != profile) fade = fade_step = bits(0x3a83126fu);
    for (unsigned n = 0; n < frames; ++n) {
        if (--timer[0] == 0) {
            timer[0] = period;
            if (depth != depth_to && fade == 0.0f) {
                const float d = std::fma(coef, depth_to - depth, depth);
                depth = bits(0x38d1b717u) <= std::fabs(d - depth_to) ? d : depth_to;
                apply(false);
            }
        }
        if (--timer[1] == 0) {
            timer[1] = vary_period;
            const float r = rng->bipolar();
            depth_to = std::fmin(depth_base * std::fma(vary, r, 1.0f), 1.0f);
        }
        const float x = in_l[n], y = in_r[n];
        fade += fade_step;
        if (!(fade < 1.0f)) {
            apply(true);
            fade = bits(0x3f7fbe77u);
            fade_step = -bits(0x3a83126fu);
        } else if (!(fade > 0.0f)) {
            fade = fade_step = 0;
        }
        float l = x, r = y;
        for (int h = 0; h < 2; ++h) {
            if (!on[h]) continue;
            const float w = hp_wet[h];
            l = std::fma(w, f[h][0].run(l), (1.0f - w) * l);
            r = std::fma(w, f[h][1].run(r), (1.0f - w) * r);
        }
        for (int b = 2; b < 8; ++b) {
            if (!on[b]) continue;
            l = f[b][0].run(l);
            r = f[b][1].run(r);
        }
        const float g = (1.0f - fade) * gain;
        out_l[n] = std::fma(l, g, fade * x);
        out_r[n] = std::fma(r, g, fade * y);
    }
}

// VinylNoise (Air::H3M::VinylNoise: ctor 0x415ef10, prepare 0x415fcf0, setParameter 0x4160180, process 0x415f350, the
// tone 0x415f210, messages 0x415ed60).

void VinylNoise::prepare(float r, unsigned) {
    if (r > 0) {
        rate = r;
        inv = 1.0f / r;
        size = static_cast<int>(r * bits(0x3dcccccdu));
        delay = static_cast<int>(r * bits(0x3db851ecu));
        if (line.capacity() < std::size_t(std::max(size, 1))) line.reserve(std::max<std::size_t>(std::size_t(size), 19200));
    }
    line.assign(std::size_t(std::max(size, 0)), 0.0f);
    clicks_left = 0;
    at = 0;
    timer[0] = timer[1] = 1;
    period[0] = static_cast<int>(rate * bits(0x3e4ccccdu));
    period[1] = static_cast<int>(rate * bits(0x3eb33333u));
    click_len = static_cast<int>(rate * bits(0x382d03d9u));
    level = depth2 * 0.25f;
    pop_timer = static_cast<int>(rng->unit() * rate);
    pop_on = 0;
    glide32 = inv * 32.0f;
    pop_half = -1;
    pop = 0;
    lp_state[0] = lp_state[1] = white_state[0] = white_state[1] = 0;
    white_coef = pole(inv * 8000.0f);
    click[0].peak(click_hz, 2.0f, 2.0f, 1.0f, rate);
    click[1] = click[0];
    rumble_lo.low_pass(70.0f, bits(0x3f333333u), 1.0f, rate);
    rumble_hi.low_pass(500.0f, bits(0x3f333333u), 1.0f, rate);
    shelf_hi[0].shelf_high(1500.0f, 1.0f, bits(0x3e4ccccdu), 1.0f, rate);
    shelf_hi[1] = shelf_hi[0];
    shelf_lo[0].shelf_low(1500.0f, 1.0f, bits(0x3e4ccccdu), 1.0f, rate);
    shelf_lo[1] = shelf_lo[0];
    lp_hz = 2500.0f;
    lp_coef = pole(inv * 2500.0f);
    reso[0].peak(2500.0f, bits(0x400f4735u), bits(0x3e19999au), 1.0f, rate);
    reso[1] = reso[0];
    for (AirBiquad* b : {&click[0], &click[1], &rumble_lo, &rumble_hi, &shelf_hi[0], &shelf_hi[1], &shelf_lo[0], &shelf_lo[1],
                         &reso[0], &reso[1]})
        b->clear();
    hum_phase = 0;
    hum_step = inv * 60.0f;
    hum_coef = pole(inv * 400.0f);
    hum_now = 0;
    rumble_state = 0;
    rumble_coef = pole(inv * 20.0f);
    env_b = env_avg = 0;
    env = 0;
    attack = 1.0f - cr_exp(inv * bits(0xc1efb67cu));
    env_a = 0;
    avg_coef = pole(inv * 50.0f);
    smooth = 1.0f - cr_exp(bits(0xc099a218u) / rate);
    for (unsigned n = 0; n < count; ++n) set(n, p[n]);
    depth2_now = depth2;
    thresh = bits(0x3c03126fu);
    thresh_hit = bits(0x3b83126fu);
    thresh_rest = bits(0x3c03126fu);
    level_to = 10.0f;
    level_coef = pole(inv * 0.5f);
}

void VinylNoise::set(unsigned n, float v) {
    if (n > count) return;
    p[n] = v;
    switch (n) {
    case 0:
        depth = v * offset;
        dirty = true;
        depth2 = depth * depth;
        break;
    case 1:
        vary_tone = v * bits(0x3e99999au);
        vary_rate = v * bits(0x3f19999au);
        vary_tilt = v * bits(0x3d4ccccdu);
        break;
    case 2: crackle_vol = (v * v) * bits(0x3d4ccccdu); break;
    case 3: click_vol = (v * v) * 2.5f; break;
    case 4: rate_v = v; break;
    case 5: pops_vol = (v * v) * bits(0x3e99999au); break;
    case 6: rumble_vol = (v * v) * 8.0f; break;
    case 7: white_vol = (v * v) * bits(0x3c75c28fu); break;
    case 8: tone_v = v; break;
    case 9: stereo = v; break;
    case 10: hum_vol = (v * v) * bits(0x3f99999au); break;
    case 11: {
        const float s = (v - 0.5f) + (v - 0.5f);
        follow = s > 0.0f ? std::fma(1.0f - s, s - 1.0f, 1.0f) : std::fma(s + 1.0f, s + 1.0f, -1.0f);
        break;
    }
    case 12:
        release = v > bits(0x3f7d70a4u) ? 1.0f : cr_exp(-(cr_exp(std::fma(-v, bits(0x40dd0be1u), bits(0x40ae147bu))) * inv));
        break;
    case 13:
        offset = v;
        set(0, p[0]);
        break;
    default: break;
    }
}

void VinylNoise::tone(float v) {
    float hi = 1.0f, lo = 1.0f, d;
    if (v > 0.5f) {
        d = v - 0.5f;
        hi = cr_exp(d * bits(0x4030d6abu));
    } else {
        d = 0.5f - v;
        if (v < 0.5f) lo = cr_exp(d * bits(0x4030d6abu));
    }
    const float g = cr_exp((d * -12.0f) * bits(0x3debc8e3u));
    for (AirBiquad* b : {&shelf_hi[0], &shelf_lo[0]}) {
        const float w1 = b->w1, w2 = b->w2;
        if (b == &shelf_hi[0]) b->shelf_high(1500.0f, hi, bits(0x3e4ccccdu), g, rate);
        else b->shelf_low(1500.0f, lo, bits(0x3e4ccccdu), g, rate);
        b->w1 = w1;
        b->w2 = w2;
    }
    for (int k = 0; k < 2; ++k) {
        AirBiquad& from = k ? shelf_lo[0] : shelf_hi[0];
        AirBiquad& to = k ? shelf_lo[1] : shelf_hi[1];
        const float w1 = to.w1, w2 = to.w2;
        to = from;
        to.w1 = w1;
        to.w2 = w2;
    }
}

void VinylNoise::process(const float* in_l, const float* in_r, float* out_l, float* out_r, unsigned frames) {
    if (size <= 0) return;
    const float guard = bits(0x322bcc77u); // 1e-8
    if (crackle_on && dirty) {
        dirty = false;
        clicks_left = 0;
    } else if (static_cast<float>(clicks_left) > crackle_gap * rate) {
        dirty = false;
        clicks_left = 0;
    }
    const float click_amp = crackle_click * click_vol;
    level = std::min(level, depth2_now * bits(0x3ecccccdu));
    for (unsigned n = 0; n < frames; ++n) {
        const float x = guard + in_l[n], y = guard + in_r[n];
        if (--timer[0] == 0) {
            timer[0] = period[0];
            const float r = rng->bipolar();
            const float t = std::fmin(depth * std::fma(vary_tone, r, 1.0f), 1.0f);
            depth2 = std::fma(std::fma(t, t, -depth2), 0.5f, depth2);
            const float r2 = rng->bipolar();
            tone(std::fmin(tone_v * std::fma(vary_tilt, r2, 1.0f), 1.0f));
        }
        if (--timer[1] == 0) {
            timer[1] = period[1];
            const float r = rng->bipolar();
            const float v = std::fmin(rate_v * std::fma(vary_rate, r, 1.0f), 1.0f);
            crackle_gap = cr_exp(std::fma(-v, bits(0x4096147bu), bits(0x3fd851ecu)));
            crackle_on = v > bits(0x3ba3d70au);
            crackle_odds = std::fma(v, bits(0x3dc6a7f0u), bits(0x3b449ba6u));
            crackle_k2 = std::fma(-v, 0.5f, bits(0x3f4ccccdu));
            crackle_click = std::fma(-v, bits(0x3f19999au), 1.0f);
            lp_odds = v >= bits(0x3c23d70au) ? bits(0x3e6147aeu) : 0.0f;
            crackle_k = 40.0f;
        }
        // the envelope follower
        const float e = std::fma(std::fabs(x), 3.0f, std::fabs(y) + guard);
        env_avg = std::fma(avg_coef, e - env_avg, env_avg);
        float d2 = std::fma(smooth, depth2 - depth2_now, depth2_now);
        depth2_now = d2;
        const float tr = e - env_avg;
        env_a = env_a >= tr ? std::fma(tr - env_a, attack, env_a) : tr;
        env_b = std::fma(env_a - env_b, attack, env_b);
        const float e1 = std::fmin(env_b, 1.0f);
        const float duck = follow > 0.0f ? std::fma(follow, e1 - 1.0f, 1.0f) : std::fma(e1, follow, 1.0f);
        level_to = std::fma(level_coef, 1.0f - level_to, level_to);
        if (env_b > level_to * thresh) {
            env = 1.0f;
            if (level < d2 * bits(0x3e4ccccdu)) level = d2 * bits(0x3ecccccdu);
            thresh = thresh_hit;
        } else {
            env = env * release;
            d2 = d2 * env;
            thresh = thresh_rest;
        }
        float r10 = rng->unit(); // after a pop event, that event's draw
        const float ra = rng->bipolar();
        const float rb = rng->bipolar();
        --pop_timer;
        float quarter = pop_on * 0.25f;
        if (crackle_on) {
            auto draw = [&] {
                const float u = rng->unit();
                r10 = u;
                int half = -1;
                bool on = true;
                if (!(u > 0.75f)) {
                    half = static_cast<int>(std::fma(u, rate * bits(0x3d23d70au), bits(0x3ca3d70au)));
                    on = (half & 1) != 0;
                }
                pop_half = half;
                pop_on = on ? 1.0f : 0.0f;
                quarter = on ? 0.25f : 0.0f;
            };
            if (pop_timer < 0) {
                pop = std::fma((r10 - 0.5f) * d2, pops_vol * 4.0f, pop);
                pop_timer = static_cast<int>((rate * crackle_k2) * (r10 + bits(0x3f4ccccdu)));
                draw();
            } else if (pop_timer == pop_half) {
                pop = std::fma((r10 - 0.5f) * d2, pops_vol * 4.0f, pop);
                draw();
            }
        }
        pop = std::fma(glide32, guard - pop, pop);
        const float rum_in = level * std::fma(pop, quarter, ra);
        const float rum = rumble_lo.run(rum_in);
        const float pq = pop * pop_on;
        rumble_state = std::fma(rumble_coef, std::fma(rumble_vol, rum, -rumble_state), rumble_state);
        const float rumble = std::fma(rumble_vol, rum, -rumble_state);
        const float noise = rumble_hi.run(level * std::fma(pq, 0.25f, rb));
        line[std::size_t(at)] = noise;
        at = (at + 1) % size;
        const float old = line[std::size_t(((at - delay) + size) % size)];
        float cr_l = guard, cr_r = guard;
        if (crackle_on && crackle_odds > r10) {
            const float k = (r10 * crackle_k) / crackle_odds;
            const float a = (crackle_vol * old) * k;
            const float b = crackle_vol * noise;
            cr_l = std::fma(b, k, a);
            cr_r = std::fma(-b, k, a);
        }
        const float wl = level * white_vol;
        const float w_l = rng->bipolar() * d2;
        const float w_r = rng->bipolar() * d2;
        white_state[0] = std::fma(white_coef, std::fma(w_l, wl, cr_l - white_state[0]), white_state[0]);
        white_state[1] = std::fma(white_coef, std::fma(w_r, wl, cr_r - white_state[1]), white_state[1]);
        float c_l = 0, c_r = 0;
        if (crackle_on && --clicks_left < 0) {
            lp_coef = pole((lp_hz * inv) * std::fma(lp_odds, r10 - 1.0f, 1.0f));
            click_hz = std::fma(r10, 3000.0f, 500.0f);
            click[0].peak(click_hz, 2.0f, 2.0f, 1.0f, rate);
            click[0].clear();
            click[1] = click[0];
            const float r2 = r10 * r10;
            const float amp = (click_amp * d2) * r2;
            clicks_left = static_cast<int>((crackle_gap * rate) * (r2 * r2));
            level = std::fma(std::fma(r10, d2 * bits(0x3ecccccdu), -level), bits(0x3ea8f5c3u), level);
            const float u1 = rng->unit();
            c_l = (u1 * u1) * amp;
            const float u2 = rng->unit();
            c_r = (u2 * u2) * amp;
            click_l = c_l;
            click_r = c_r;
            click_left = static_cast<int>(static_cast<float>(click_len) * (amp * amp));
        } else if (click_left != 0) {
            c_l = click_l;
            c_r = click_r;
            --click_left;
        }
        const float r3 = rng->unit();
        const float k_l = click[0].run(c_l), k_r = click[1].run(c_r);
        const float pop_part = 1.0f - pop_on;
        float s_l = std::fma(r3, k_l, std::fma(pop, pop_part, white_state[0]));
        float s_r = std::fma(r3, k_r, std::fma(pop, pop_part, white_state[1]));
        s_l = reso[0].run(s_l);
        s_r = reso[1].run(s_r);
        lp_state[0] = std::fma(lp_coef, s_l - lp_state[0], lp_state[0]);
        lp_state[1] = std::fma(lp_coef, s_r - lp_state[1], lp_state[1]);
        const float tri = hum_phase > 0.5f ? std::fma(0.5f - hum_phase, 4.0f, 1.0f) : std::fma(hum_phase, 4.0f, -1.0f);
        const float hum_amp = std::fma(level, bits(0x3f19999au), bits(0x3ecccccdu)) * hum_vol;
        hum_now = std::fma(hum_coef, tri - hum_now, hum_now);
        float ph = hum_phase + hum_step;
        if (ph > 1.0f) ph -= 1.0f;
        hum_phase = ph;
        const float hum = ((tri - hum_now) * d2) * hum_amp;
        float l = (lp_state[0] + rumble) + hum;
        float r = (lp_state[1] + rumble) + hum;
        l = shelf_hi[0].run(shelf_lo[0].run(l));
        r = shelf_hi[1].run(shelf_lo[1].run(r));
        const float diff = l - r, sum = l + r;
        out_l[n] = std::fma(duck, std::fma(stereo, diff, sum), x);
        out_r[n] = std::fma(duck, std::fma(-stereo, diff, sum), y);
    }
}

} // namespace melodee::stock
