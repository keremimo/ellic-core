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

// ProfiledDistortion (Air::H3M::ProfiledDistortion: ctor 0x411ddb0, prepare 0x4120a30, setParameter 0x4120f30, process
// 0x411eb40, the tube shaper 0x411df60, tube 3 in stereo 0x411e6d0, a tube's gain 0x411e880, tube 3's shelves
// 0x411ea30; models at 0x66a8550, 53 values each for parameters 8-60).

namespace {

const float dist_models[5][53] {
    {1, 0.100000001f, 0.245000005f, 0.74849999f, 0, 1, 1, 1, 0, 1, 0.0500000007f, 0.225001007f, 0.25f, 0, 1, 1, 1, 0, 1, 0.400000006f, 0.245000005f, 0.5f, 0.764998972f, 0.939999998f, 0.88499999f, 0.135499999f, 0.312000006f, 0.303499997f, 0.467999995f, 0.374000013f, 0.502000988f, 0.135001004f, 0.68700403f, 0.29550001f, 0.470499009f, 0.62549597f, 0.504999995f, 0.5f, 0, 0, 0.204999998f, 0, 0, 0, 0, 0, 0, 0.708000004f, 0.245000005f, 0.699999988f, 0, 0, 0.100000001f},
    {1, 0.115000002f, 1, 0.5f, 0, 1, 1, 1, 0, 0, 0, 1, 0.5f, 0, 1, 1, 1, 0, 1, 1, 0.709999979f, 0.5f, 0, 0.86500001f, 0.612001002f, 0.490500003f, 0.5f, 0.303499997f, 0.524500012f, 0.541999996f, 0.501498997f, 0.31099999f, 0.5f, 0.29550001f, 0.564997971f, 0.458999991f, 0.504999995f, 1, 0.75f, 0, 0.189999998f, 1, 0, 0, 0, 0, 0, 0.708000004f, 0.689999998f, 0.699999988f, 0, 0, 0.100000001f},
    {0, 0.74000001f, 0.245000005f, 0.74849999f, 0, 1, 1, 1, 0, 0, 0, 0.600000024f, 0.5f, 0, 0.420001f, 1, 1, 0, 1, 0.970000029f, 0.5f, 0.5f, 0, 0.88499999f, 0.796499014f, 0.419499993f, 0.437000006f, 0.194999993f, 0.400000006f, 0.62549901f, 0.502000988f, 0.421499997f, 0.583999991f, 0.195001006f, 0.370000005f, 0.354499996f, 0.504999995f, 0.5f, 0.5f, 0, 0.200000003f, 0, 0, 0, 0, 0, 0, 0.708000004f, 0.245000005f, 0.699999988f, 0.0344999991f, 0.499998987f, 0.100000001f},
    {0, 0, 0, 0.5f, 0, 1, 1, 1, 0, 0, 0, 0, 0.5f, 0, 1, 1, 1, 0, 1, 0.795000017f, 0, 0.5f, 0, 1, 1, 0, 0.5f, 0.370000005f, 0, 0.5f, 0.5f, 0.2315f, 0.5f, 0.354999989f, 0.232500002f, 0.583333015f, 0.326999992f, 0, 0.625f, 1, 0.204000995f, 1, 0, 0, 0, 0, 0, 0.708000004f, 0, 0.699999988f, 0, 0, 0.0404998995f},
    {0, 0, 0, 0.5f, 0, 1, 1, 1, 0, 0, 0, 0, 0.5f, 0, 1, 1, 1, 0, 1, 0.300000012f, 0, 0.5f, 0.197500005f, 1, 0.500500023f, 0.524999976f, 0.5f, 0.5f, 0.695002019f, 0.5f, 0.5f, 0.232001007f, 0.583499014f, 0.249500006f, 0.644500017f, 0.5f, 0.601999998f, 0.500001013f, 0.125f, 1, 0.200000003f, 0, 0, 0, 0, 0, 0, 0.708000004f, 0, 0.699999988f, 0, 0, 0.100000001f}
};
const float* dist_model(int n) {
    switch (n) {
    case 2: return dist_models[1];
    case 3: return dist_models[2];
    case 5: return dist_models[3];
    case 7: return dist_models[4];
    default: return dist_models[0];
    }
}
float exp_map(float v, float lo, uint32_t k) { return cr_exp(v * bits(k)) * lo; }
float lin_map(float v, float lo, float hi) { return std::fma(hi - lo, v, lo); }
float vol_comp(float v) {
    const float m = 1.0f - v;
    return std::fma(m * 100.0f, m * m, 1.0f);
}
void design_pair(AirBiquad* f, bool reset) {
    if (reset) f[0].clear();
    const float w1 = f[1].w1, w2 = f[1].w2;
    f[1] = f[0];
    f[1].w1 = reset ? 0.0f : w1;
    f[1].w2 = reset ? 0.0f : w2;
}
void run_pair(AirBiquad* f, float& l, float& r) {
    l = f[0].run(l);
    r = f[1].run(r);
}

} // namespace

float ProfiledDistortion::lookup(float v) {
    const auto& t = DoubleVibrato::wave();
    const float x = std::fma(v, 0.25f, 0.5f) * 10000.0f;
    const int i = static_cast<int>(x);
    const float tr = std::trunc(x);
    const float w0 = (1.0f - x) + tr;
    return std::fma(x - tr, t[std::size_t((i + 1) % 10000)], w0 * t[std::size_t(i % 10000)]);
}

void ProfiledDistortion::soft_coefs(Tube& t) {
    if (t.soft_off || !(t.soft2 > 0.0f)) {
        t.soft2 = 0;
        t.lim = 1;
        return;
    }
    const float s = t.soft2, r = 1.0f / s;
    t.lim = std::fma(s, 2.0f, 1.0f);
    t.k1 = r * -0.25f;
    t.k2 = (r + 1.0f) * 0.5f;
    t.k3 = ((2.0f - s) - r) * 0.25f;
}

void ProfiledDistortion::gains(Tube& t) {
    float e = 1.0f;
    const bool t1 = tube[0].on, t2 = tube[1].on, t3 = tube[2].on;
    if (t1) e = t2 ? (t3 ? bits(0x3eaaaaabu) : 0.5f) : (t3 ? 0.5f : 1.0f);
    else if (t2) e = t3 ? 0.5f : 1.0f;
    const float g = cr_pow(drive_now, e) * t.drive;
    if (t.mode == 7) {
        t.g_to[0] = t.g_to[1] = std::fma(g, 50.0f, 1.0f);
    } else {
        const float g2 = g * g, h = g * bits(0x3f866666u);
        t.g_to[0] = std::fma(g * 1200.0f, g2, 1.0f);
        t.g_to[1] = std::fma(h * 1200.0f, h * h, 1.0f);
    }
    float o = 1.0f / t.g_to[0];
    if (t.thresh > o) o = t.thresh * cr_pow(o / t.thresh, 1.0f / t.volcomp);
    t.out_to = t.vol * o;
}

void ProfiledDistortion::shelves(bool reset) {
    lo_dirty = false;
    const float a1 = cr_exp(((link * pre_lo_db) * bits(0x3d4ccccdu)) * bits(0x40135d8eu));
    const float a2 = cr_exp(((link * post_lo_db) * bits(0x3d4ccccdu)) * bits(0x40135d8eu));
    pre_lo[0].shelf_low(pre_lo_hz, a1, pre_lo_q, 1.0f, rate);
    design_pair(pre_lo, reset);
    post_lo[0].shelf_low(post_lo_hz, a2, post_lo_q, 1.0f, rate);
    design_pair(post_lo, reset);
}

void ProfiledDistortion::load_model() {
    const float* m = dist_model(model);
    for (unsigned i = 0; i < 53; ++i) set(8 + i, m[i]);
}

void ProfiledDistortion::prepare(float r, unsigned block) {
    if (r > 0) {
        rate = r;
        inv = 1.0f / r;
        glide = glide_of(inv, block);
    }
    for (unsigned n = 0; n < count; ++n) set(n, p[n]);
    for (Tube& t : tube) {
        t.b44 = 1;
        t.b48 = 0;
    }
    model = model_to;
    load_model();
    os_model = !(model == 4 || model == 5 || model == 8);
    fade_rate = 5.0f / rate;
    fade_step = fade_rate * 4.0f;
    state = 4;
    wait = 0;
    fade = 0;
    sm[0] = sm[1] = 0;
    hi_dirty = false;
    lo_dirty = true;
    pre_hi[0].shelf_high(pre_hi_hz, pre_hi_a, pre_hi_q, 1.0f, rate);
    design_pair(pre_hi, true);
    post_hi[0].shelf_high(post_hi_hz, post_hi_a, post_hi_q, 1.0f, rate);
    design_pair(post_hi, true);
    for (float& d : dc) d = 0;
    shelves(true);
    for (Tube& t : tube) {
        t.lp[0].low_pass(t.lp_hz, lp_q, 1.0f, rate);
        design_pair(t.lp, true);
    }
    hp_now = hp_hz;
    lp_now = lp_hz;
    smooth = smooth_to;
    hp_split[0].high_pass(hp_now, 0.5f, 1.0f, rate);
    design_pair(hp_split, true);
    lp_split[0].low_pass(lp_hz, 0.5f, 1.0f, rate);
    design_pair(lp_split, true);
    split_wet_now = split_wet;
    for (auto& s : st) s[0] = s[1] = s[2] = s[3] = 0;
    drive_now = drive = 0;
    drive_tv = drive_to;
    vary_k = 1;
    for (Tube& t : tube) soft_coefs(t);
    for (Tube& t : tube) gains(t);
    for (Tube& t : tube) {
        t.g[0] = t.g_to[0];
        t.g[1] = t.g_to[1];
        t.out = t.out_to;
        t.gliding = false;
    }
    tube[0].mode = tube[1].mode = 0;
    addlp[0] = addlp[1] = 0;
    timer = vary_timer = 1;
    const float t = rate * bits(0x3a3f5d79u);
    period = static_cast<int>(t);
    const float w = std::trunc(t) / rate;
    c78 = pole(w);
    c7c = pole(inv * 5.0f);
    step4 = inv * 4.0f;
    lo_dirty = true;
    tube_dirty = true;
    soft_dirty = false;
}

void ProfiledDistortion::set(unsigned n, float v) {
    if (n >= values) return;
    p[n] = v;
    if (n >= 8 && n <= 50) {
        const unsigned k = n < 17 ? 0 : n < 26 ? 1 : 2;
        Tube& t = tube[k];
        switch (k == 2 ? n - 26 : n - 8 - 9 * k) {
        case 0: t.on = v > 0.5f; return;
        case 1: t.drive = v; tube_dirty = true; return;
        case 2:
            t.soft = v;
            soft_dirty = true;
            t.soft2 = v * v;
            t.soft_off = v < bits(0x3c23d70au);
            return;
        case 3: t.bias = (v - 0.5f) + (v - 0.5f); return;
        case 4: t.volcomp = vol_comp(v); tube_dirty = true; return;
        case 5:
            t.lp_hz = exp_map(v, 20.0f, 0x40dd0c55u);
            t.lp[0].low_pass(t.lp_hz, lp_q, 1.0f, rate);
            design_pair(t.lp, false);
            t.lp_on = v < 1.0f;
            return;
        case 6: t.vol = v * v; tube_dirty = true; return;
        case 7:
            if (k < 2) t.thresh = cr_exp(lin_map(v, -24.0f, 0.0f) * bits(0x3debc8e3u)), tube_dirty = true;
            else pre_lo_hz = exp_map(v, 100.0f, 0x403fba14u), lo_dirty = true; // 33
            return;
        default: break;
        }
    }
    switch (n) {
    case 0: drive_to = v * offset; break;
    case 1: vary = v * bits(0x3f19999au); break;
    case 2: model_to = std::min(static_cast<int>(static_cast<double>(9.0f * v) + 0.5), 9); break;
    case 3: mix = v; break;
    case 4:
        hp_hz = std::fmax(exp_map(v, 5.0f, 0x4104b46du), 30.0f);
        split_wet = v < bits(0x3d4ccccdu) ? std::fma(-v, 20.0f, 1.0f) : 0.0f;
        break;
    case 5: lp_hz = exp_map(v, 5.0f, 0x4104b46du); break;
    case 6: smooth_to = pole(inv * exp_map(v, 1000.0f, 0x403fba14u)); break;
    case 7:
        offset = v;
        set(0, p[0]);
        break;
    case 34: pre_lo_db = lin_map(v, -24.0f, 24.0f); lo_dirty = true; break;
    case 35: pre_lo_q = lin_map(v, 0.0f, 1.0f); lo_dirty = true; break;
    case 36: pre_hi_hz = exp_map(v, 500.0f, 0x403fba14u); hi_dirty = true; break;
    case 37: pre_hi_a = cr_exp(lin_map(v, -24.0f, 24.0f) * bits(0x3debc8e3u)); hi_dirty = true; break;
    case 38: pre_hi_q = lin_map(v, 0.0f, 1.0f); hi_dirty = true; break;
    case 39:
        post_lo_hz = exp_map(v, 100.0f, 0x403fba14u);
        lo_dirty = true;
        post_coef = pole(inv * exp_map(v, 100.0f, 0x403fba14u));
        break;
    case 40: post_lo_db = lin_map(v, -24.0f, 24.0f); lo_dirty = true; break;
    case 41: post_lo_q = lin_map(v, 0.0f, 1.0f); lo_dirty = true; break;
    case 42: post_hi_hz = exp_map(v, 500.0f, 0x403fba14u); hi_dirty = true; break;
    case 43: post_hi_a = cr_exp(lin_map(v, -24.0f, 24.0f) * bits(0x3debc8e3u)); hi_dirty = true; break;
    case 44: post_hi_q = lin_map(v, 0.0f, 1.0f); hi_dirty = true; break;
    case 45: tube[2].thresh = cr_exp(lin_map(v, -24.0f, 0.0f) * bits(0x3debc8e3u)); tube_dirty = true; break;
    case 46: tube[2].mode = std::min(static_cast<int>(static_cast<double>(8.0f * v) + 0.5), 8); break;
    case 47: sine_stereo = v > 0.5f; tube_dirty = true; break;
    case 48: master_link = v; break;
    case 49: diff_coef = pole(inv * lin_map(v, 10.0f, 200.0f)); break;
    case 55: out_gain = (v * v) + (v * v); break;
    case 56: dc_coef = pole(inv * exp_map(v, 5.0f, 0x403fba14u)); break;
    case 57:
        lp_q = lin_map(v, 0.0f, 1.0f);
        for (Tube& t : tube) {
            t.lp[0].low_pass(t.lp_hz, lp_q, 1.0f, rate);
            design_pair(t.lp, false);
        }
        break;
    case 58: addlp_coef = pole(inv * lin_map(v, 10.0f, 300.0f)); break;
    case 59: addlp_gain = (v * v) + (v * v); break;
    case 60: leak = 1.0f - pole(inv * lin_map(v, 1.0f, 100.0f)); break;
    case 61: oversample = v > 0.5f; break;
    default: break;
    }
}

float ProfiledDistortion::shape(Tube& t, float x, float* s, int ch) {
    auto blend = [&](float out) {
        if (drive > bits(0x3e4ccccdu)) return out;
        const float k = drive * 5.0f;
        return std::fma(out, k, (1.0f - k) * x);
    };
    const float sign = x >= 0.0f ? 1.0f : -1.0f;
    switch (t.mode) {
    case 1:
    case 2: {
        const float g = (ch && sine_stereo) ? t.g[1] : t.g[0];
        float dry = 0, wet = 1;
        if (!(g > 2.0f)) {
            dry = (2.0f - g) * x;
            wet = g - 1.0f;
        }
        const float a = std::fabs(g * x);
        float v;
        if (t.mode == 1) {
            v = lookup(a);
        } else {
            const float f = std::fmod(a + a, 1.0f);
            v = f > 0.5f ? std::fma(0.5f - f, 2.0f, 1.0f) : f + f;
        }
        return std::fma(v * sign, wet * t.out, dry);
    }
    case 3: {
        const float d = t.drive * drive;
        const float a = std::fabs(x);
        float y = std::fma(std::fma(x * x, 4.0f, -a), std::fma(-t.soft, t.soft, 1.0f), a);
        y = std::fmin(std::fmax(y, -1.0f), 1.0f);
        return std::fma(1.0f - d, x, (d * t.vol) * y);
    }
    case 4: {
        const float a = (s[0] + x) * leak;
        s[0] = a;
        const float sg = a >= 0.0f ? 1.0f : -1.0f;
        const float d = t.drive * drive;
        float q = (1.0f - d) * (1.0f - d);
        q = std::fma(-q, q, 1.0f);
        q = std::fma(-q, 198.0f, 200.0f);
        const float r = std::fabs(a) / q;
        float v = 1.0f;
        if (!(r > 1.0f)) {
            const float v1 = lookup(r);
            const auto& w = DoubleVibrato::wave();
            const float xx = std::fma(v1, 0.25f, 0.5f) * 10000.0f;
            const int i = static_cast<int>(xx);
            const float tr = std::trunc(xx);
            const float v2 = std::fma(xx - tr, w[std::size_t((i + 1) % 10000)], ((tr + 1.0f) - xx) * w[std::size_t(i % 10000)]);
            v = std::fma(1.0f - t.soft, v1, t.soft * v2);
        }
        const float y = (sg * q) * v;
        const float dy = y - s[1];
        s[1] = y;
        const float k = d > 0.5f ? std::fma(d - 0.5f, 2.0f, 1.0f) : 1.0f;
        return blend(k * (dy * t.vol));
    }
    case 5: {
        const float lp = std::fma(diff_coef, x - s[3], s[3]);
        s[3] = lp;
        const float hp = x - lp;
        const float diff = hp - s[0];
        s[0] = hp;
        const float sg = diff >= 0.0f ? 1.0f : -1.0f;
        float q = std::fma(std::fma(-t.drive, drive, 1.0f), std::fma(t.drive, drive, -1.0f), 1.0f);
        q = std::fma(-q, bits(0x3f7fbe77u), 1.0f);
        const float r = std::fabs(diff) / q;
        float v = 1.0f;
        if (!(r > 1.0f)) v = std::fma(t.soft, r, (1.0f - t.soft) * lookup(r));
        const float integ = std::fma(v, sg * q, s[1]);
        const float lo = std::fma(diff_coef, integ - s[2], s[2]);
        s[2] = lo;
        s[1] = leak * integ;
        return ((lp + integ) - lo) * t.vol;
    }
    case 6: {
        float k = drive * t.drive;
        k = k * k;
        const float g = std::fma(k, bits(0x4079999au), bits(0x3dcccccdu));
        const float h = (x * 0.5f) * g;
        float v = 1.0f;
        if (!(h > 0.5f)) {
            v = h + 0.5f;
            if (!(h < -0.5f)) v = lookup(v);
        }
        return blend((((t.vol + t.vol) * v) / g) - 1.0f);
    }
    case 7: {
        const float a = std::fabs(x * t.g[0]);
        const float f = std::fmod(a + 1.0f, (ch && sine_stereo && a > 1.0f) ? bits(0x3ff9999au) : 2.0f);
        return blend((sign * t.out) * (f - 1.0f));
    }
    default: {
        const float u = (x + t.b48) * t.b44;
        const float sg = u >= 0.0f ? 1.0f : -1.0f;
        const float a = std::fabs(u * t.g[0]) * t.lim;
        float y;
        if (t.soft2 + 1.0f < a) y = sg;
        else if (1.0f - t.soft2 >= a || t.soft_off) y = sg * a;
        else y = sg * std::fma(std::fma(t.k1, a, t.k2), a, t.k3);
        return blend(y * t.out);
    }
    }
}

void ProfiledDistortion::tube3(float& a, float& b) {
    Tube& t = tube[2];
    if (os) {
        const float a1 = shape(t, (a + 0.0f) * 0.5f, st[2], 0);
        a = (a1 + shape(t, a, st[2], 0)) * 0.5f;
        const float b1 = shape(t, (b + 0.0f) * 0.5f, st[5], 1);
        b = (b1 + shape(t, b, st[5], 1)) * 0.5f;
    } else {
        a = shape(t, a, st[2], 0);
        b = shape(t, b, st[5], 1);
    }
}

void ProfiledDistortion::process(const float* in_l, const float* in_r, float* out_l, float* out_r, unsigned frames) {
    const float thr = eps;
    const float k3c = drive_now > 0.5f ? 1.0f : drive_now + drive_now;
    const float ratio = drive_now <= master_link ? drive_now / master_link : 1.0f;
    if (wait != 0 && --wait == 0) {
        load_model();
        timer = 1;
        lo_dirty = true;
        state = 3;
        os_model = !(model == 4 || model == 5 || model == 8);
    }
    if (hi_dirty) {
        hi_dirty = false;
        pre_hi[0].shelf_high(pre_hi_hz, pre_hi_a, pre_hi_q, 1.0f, rate);
        design_pair(pre_hi, false);
        post_hi[0].shelf_high(post_hi_hz, post_hi_a, post_hi_q, 1.0f, rate);
        design_pair(post_hi, false);
    }
    if (soft_dirty) {
        for (Tube& t : tube) soft_coefs(t);
        soft_dirty = false;
    }
    if (model != model_to && state == 0) {
        model = model_to;
        state = 1;
        fade_step = -fade_rate;
        fade = 1.0f;
    } else if (state == 3) {
        state = 4;
        fade = 0;
        fade_step = fade_rate;
    }
    os = oversample && os_model;
    float d_drive = (drive_to - drive) * step4;
    if (std::fabs(d_drive) < thr * bits(0x3c23d70au)) {
        d_drive = 0;
        drive = drive_to;
    }
    float d_wet = (split_wet - split_wet_now) * glide;
    if (std::fabs(d_wet) < thr) {
        d_wet = 0;
        split_wet_now = split_wet;
    }
    float d_smooth = (smooth_to - smooth) * glide;
    if (std::fabs(d_smooth) < thr * bits(0x3c23d70au)) {
        d_smooth = 0;
        smooth = smooth_to;
    }
    for (unsigned n = 0; n < frames; ++n) {
        split_wet_now = d_wet + split_wet_now;
        smooth = d_smooth + smooth;
        drive = drive + d_drive;
        if (state == 2) {
            for (; n < frames; ++n) {
                out_l[n] = in_l[n];
                out_r[n] = in_r[n];
            }
            return;
        }
        fade = fade + fade_step;
        if (state == 1) {
            if (!(fade > 0.0f)) {
                state = 2;
                wait = 3;
                fade_step = 0;
                fade = 0;
            }
        } else if (state == 4 && fade >= 1.0f) {
            state = 0;
            fade_step = 0;
            fade = 1.0f;
        }
        if (--timer == 0) {
            timer = period;
            bool update = true;
            if (drive_tv != drive_now) {
                const float diff = std::fabs(drive_tv - drive_now);
                const float step = thr > diff ? 0.0f : drive_tv - drive_now;
                const float from = thr > diff ? drive_tv : drive_now;
                drive_now = std::fma(c78, step, from);
                link = ratio;
                shelves(false);
                tube_dirty = true;
            } else if (lo_dirty) {
                drive_now = std::fma(c78, 0.0f, drive_now);
                link = ratio;
                shelves(false);
                tube_dirty = true;
            } else if (!tube_dirty) {
                update = false;
            }
            if (update) {
                const float d4 = (drive_now * drive_now) * (drive_now * drive_now);
                c90 = pole(inv * std::fma(d4, 11500.0f, 500.0f));
                tube_dirty = false;
                for (Tube& t : tube) gains(t);
            }
            if (hp_hz != hp_now) {
                const float diff = std::fabs(hp_hz - hp_now);
                const float step = thr <= diff ? hp_hz - hp_now : 0.0f;
                hp_now = std::fma(c78, step, thr > diff ? hp_hz : hp_now);
                hp_split[0].high_pass(hp_now, 0.5f, 1.0f, rate);
                design_pair(hp_split, false);
            }
            if (lp_hz != lp_now) {
                const float diff = std::fabs(lp_hz - lp_now);
                const float step = thr <= diff ? lp_hz - lp_now : 0.0f;
                lp_now = std::fma(c78, step, thr > diff ? lp_hz : lp_now);
                lp_split[0].low_pass(lp_now, 0.5f, 1.0f, rate);
                design_pair(lp_split, false);
            }
            for (Tube& t : tube) {
                t.gliding = false;
                if (thr <= std::fabs(t.g[0] - t.g_to[0])) t.gliding = true;
                else t.g[0] = t.g_to[0];
                if (thr <= std::fabs(t.g[1] - t.g_to[1])) t.gliding = true;
                else t.g[1] = t.g_to[1];
                if (thr <= std::fabs(t.out - t.out_to)) t.gliding = true;
                else t.out = t.out_to;
            }
        }
        if (--vary_timer == 0) {
            const float r = rng->unit();
            vary_k = std::fma(-vary, r, 1.0f);
            const float r2 = rng->unit();
            vary_timer = static_cast<int>(std::fma(r2, bits(0x3f4ccccdu), bits(0x3ecccccdu)) * rate);
        }
        drive_tv = drive_to * vary_k;
        for (Tube& t : tube) {
            if (!t.gliding) continue;
            t.g[0] = std::fma(t.g_to[0] - t.g[0], c7c, t.g[0]);
            t.g[1] = std::fma(t.g_to[1] - t.g[1], c7c, t.g[1]);
            t.out = std::fma(t.out_to - t.out, c7c, t.out);
        }
        const float x = in_l[n], y = in_r[n];
        addlp[0] = std::fma(x - addlp[0], addlp_coef, addlp[0]);
        addlp[1] = std::fma(y - addlp[1], addlp_coef, addlp[1]);
        float l = x, r = y;
        run_pair(hp_split, l, r);
        const float w = split_wet_now;
        l = std::fma(w, x, (1.0f - w) * l);
        r = std::fma(w, y, (1.0f - w) * r);
        run_pair(lp_split, l, r);
        const float pre_l = l, pre_r = r;
        for (int k = 0; k < 2; ++k) {
            Tube& t = tube[k];
            if (!t.on) continue;
            const float a = shape(t, l, st[k], 0);
            const float b = shape(t, r, st[3 + k], 1);
            dc[2 * k] = std::fma(dc_coef, a - dc[2 * k], dc[2 * k]);
            dc[2 * k + 1] = std::fma(dc_coef, b - dc[2 * k + 1], dc[2 * k + 1]);
            l = a - dc[2 * k];
            r = b - dc[2 * k + 1];
            if (t.lp_on) run_pair(t.lp, l, r);
        }
        if (tube[2].on) {
            Tube& t = tube[2];
            run_pair(pre_lo, l, r);
            run_pair(pre_hi, l, r);
            const float dry = l;
            tube3(l, r);
            dc[4] = std::fma(dc_coef, l - dc[4], dc[4]);
            dc[5] = std::fma(dc_coef, r - dc[5], dc[5]);
            l = l - dc[4];
            r = r - dc[5];
            run_pair(post_hi, l, r);
            run_pair(post_lo, l, r);
            if (t.lp_on) run_pair(t.lp, l, r);
            if (t.mode == 5) {
                const float k = (1.0f - k3c) * dry;
                l = std::fma(l, k3c, k);
                r = std::fma(r, k3c, k);
            }
        }
        sm[0] = std::fma(smooth, l - sm[0], sm[0]);
        sm[1] = std::fma(smooth, r - sm[1], sm[1]);
        const float wl = std::fma(sm[0], out_gain, addlp_gain * addlp[0]);
        const float wr = std::fma(sm[1], out_gain, addlp_gain * addlp[1]);
        float wet = 1.0f, dry_l = 0.0f, dry_r = 0.0f;
        if (!(drive > bits(0x3dcccccdu))) {
            wet = drive * 10.0f;
            dry_l = x * (1.0f - wet);
            dry_r = y * (1.0f - wet);
        }
        const float m = fade * mix;
        out_l[n] = std::fma(std::fma(m, wl - pre_r, x), wet, dry_l);
        out_r[n] = std::fma(std::fma(m, wr - pre_l, y), wet, dry_r);
    }
}

// FlavourMKII (Air::H3M::FlavourMKII: ctor 0x40ee4a0, prepare 0x40ee7e0, setParameter 0x40ed0e0, process 0x40ed6d0).
// Presets: Pad FX Color's six at 0x7644110 (pointers to 64 floats), Knob FX's Tape and Vinyl Emulator JUCE "AIR Flavor
// Pro" states at 0x7ac9b68 and 0x7ac9b78 (base64; 64 floats from byte 0x50).

namespace {

const float flavour_presets[8][64] {
    {1, 1, 0, 1, 1, 0.5f, 1, 0.72727275f, 0, 1, 0.47035572f, 0.4f, 0, 0.158f, 0.064f, 0, 0, 0, 0, 1, 0.549f, 1, 0.15686275f, 0.25f, 0.49011856f, 0.536f, 1, 1, 0, 0, 0.5f, 0.5f, 0.3f, 0.5f, 0, 1, 0.9f, 1, 1, 0.928f, 0.12648222f, 0.419f, 0.431f, 0.04347826f, 0.207f, 0, 0.603f, 0.712f, 0.486166f, 0, 0.353f, 0.45454547f, 0.07114624f, 0.32806325f, 0.4743083f, 0.2307f, 0.5f, 0.15294118f, 0.8f, 0.44313726f, 0.136f, 0.8221344f, 0.4387352f, 0.9354839f}, // Cassette
    {1, 1, 0, 1, 1, 0, 1, 0.6f, 0, 1, 0.817f, 0.152f, 0, 0, 0, 0, 0, 0, 0, 0.192f, 0.392f, 0.52f, 0, 0.25f, 1, 0.4f, 1, 1, 0, 0, 0.5f, 0.5f, 0.3f, 0.5f, 0, 1, 0.9f, 1, 1, 0.24f, 0, 0.592f, 0.608f, 0.128f, 1, 0, 0.104f, 0.664f, 1, 0, 1, 0.2f, 0.248f, 1, 0.007843f, 0.2307f, 0.5f, 0.152941f, 0.8f, 0, 0, 0, 0.533333f, 0.935484f}, // Flutter
    {1, 1, 0, 1, 1, 1, 1, 0.65f, 0, 1, 1, 0.44f, 0, 0, 0.208f, 0, 0.424f, 0, 0, 1, 1, 1, 1, 0.75f, 1, 0.816f, 1, 0, 0, 0, 0.5f, 0.5f, 0.3f, 0.5f, 0, 1, 0.9f, 1, 1, 0.624f, 0.113725f, 0.136f, 0, 0.064f, 0.144f, 0, 0.512f, 1, 1, 0, 0.472f, 0.656f, 0.5f, 0.211765f, 0.007843f, 0.2307f, 0.5f, 0.152941f, 1, 1, 0.048f, 1, 1, 0.935484f}, // Tube Amp
    {1, 1, 0, 1, 1, 1, 1, 0.55f, 0, 1, 1, 0.18f, 0.67451f, 0.266667f, 0.3f, 0.208f, 0.5f, 0, 0, 1, 0, 0.752f, 0.156863f, 0.5f, 0.392157f, 0.52f, 1, 1, 0, 0, 0.5f, 0.5f, 0.3f, 0.5f, 0, 1, 0.9f, 1, 1, 0.524f, 0.113725f, 0.298039f, 0.360784f, 0.341176f, 0.258824f, 0, 0.83004f, 0.704f, 1, 0, 0.592885f, 0.44664f, 0.284f, 0.211765f, 0.007843f, 0.2307f, 0.5f, 0.152941f, 0.8f, 1, 0.184f, 0.128f, 0.533333f, 0.16129f}, // Vinyl
    {1, 1, 0, 1, 1, 0, 0.704f, 0.55f, 0, 1, 0.55336f, 0.092f, 0.67451f, 0.266667f, 0.3f, 1, 0.5f, 0, 1, 1, 0, 1, 0.156863f, 0, 0.6f, 0.368f, 1, 0.872f, 0, 0, 0.5f, 0.5f, 0.3f, 0.5f, 0, 1, 0.9f, 1, 1, 0.212f, 0.113725f, 0.25f, 0.360784f, 0.341176f, 0.258824f, 0, 0.83004f, 0.704f, 1, 0, 1, 0.263f, 0.284f, 0.211765f, 0.007843f, 0.2307f, 0.5f, 0.152941f, 0.8f, 0, 0.184f, 0, 0.533333f, 0.16129f}, // Saturation
    {1, 1, 0, 1, 1, 1, 1, 0.5f, 0, 0.784f, 0.345f, 0.364f, 0.67451f, 0.266667f, 0.3f, 0.208f, 0.5f, 0, 0, 1, 0, 1, 0.156863f, 0.375f, 1, 0.92f, 1, 0, 0, 0, 0.5f, 0.5f, 0.3f, 0.5f, 0, 1, 0.9f, 1, 1, 0.856f, 0.113725f, 0.298039f, 0.360784f, 0.341176f, 0.258824f, 0, 0.83004f, 0.704f, 1, 0, 0.592885f, 0.44664f, 0.284f, 0.211765f, 0.007843f, 0.2307f, 0.5f, 0.152941f, 0.8f, 1, 0.184f, 0.456f, 0, 0.645161f}, // Radio
    {1, 1, 0, 1, 1, 1, 1, 0.70499986f, 0, 0.9859998f, 0.47035572f, 0.466f, 1, 0.158f, 0.336f, 0.02f, 0.342f, 0, 0, 1, 0.549f, 0.054f, 0.15686275f, 0.25f, 0.576f, 0, 1, 0, 0, 0, 0.2313f, 0.5f, 0.3f, 0.5f, 0, 1, 0.9f, 1, 1, 0.386f, 0.12648222f, 0.0843f, 0.2067f, 0.10347825f, 0.207f, 0.272f, 1, 0.65200007f, 0.486166f, 0.2094f, 0.353f, 0.45454547f, 0.406f, 0.32806325f, 0.071f, 0.40199986f, 0.7982f, 0.214f, 0.77399987f, 0.08680001f, 0.4264f, 0.50399977f, 1, 0.9354838f}, // Tape Emulator
    {1, 1, 0, 1, 1, 0, 1, 0.6979999f, 0.011199994f, 0.98f, 0.50600016f, 0.49299994f, 0.376f, 0, 0.488f, 0.096f, 0.32f, 0, 0, 1, 0.264f, 0.19600001f, 0.544f, 0.5f, 0.44f, 0.224f, 1, 0, 0, 1, 0.336f, 0.552f, 0, 0.536f, 1, 1, 0, 1, 0, 0.446f, 1, 0.4556f, 0.5055f, 0.6913f, 0.468f, 0.18f, 1, 0.5990001f, 1, 0.2239f, 0.648f, 0.534f, 0.472f, 0.996f, 0, 0, 1, 0.02f, 0.8f, 1, 0.098f, 0, 0, 0}, // Vinyl Emulator
};

} // namespace

const float* FlavourMKII::preset(unsigned k) { return flavour_presets[k < 8 ? k : 0]; }

void FlavourMKII::load(unsigned k) {
    const float* v = preset(k);
    for (unsigned n = 0; n < count; ++n) set(n, v[n]);
}

FlavourMKII::FlavourMKII() : vib(&rng), dist(&rng), noise(&rng), vol(&rng), eq(&rng) {
    const float own[11] {0, 0, 0, 0, 0, 0, 1, 0.707f, 0, 1, 0.5f};
    for (unsigned n = 0; n < 11; ++n) p[n] = own[n];
}

void FlavourMKII::set(unsigned n, float v) {
    if (n >= count) return;
    p[n] = v;
    if (n < 6) {
        slot[n].on = v > 0.5f;
    } else if (n == 6) {
        noise.reduce(false);
        const float d = cr_pow(v, bits(0x3f19999au));
        vib.set(10, d);
        noise.set(13, d);
        dist.set(7, d);
        vol.set(9, d);
        eq.set(3, d);
    } else if (n == 7) {
        gain_to = (v * v) + (v * v);
    } else if (n == 8) {
        hp_hz = exp_map(v, 20.0f, 0x40b68563u);
        hp_on_to = v < bits(0x3c23d70au) ? 0.0f : 1.0f;
    } else if (n == 9) {
        lp_hz_to = exp_map(v, 200.0f, 0x40935d8eu);
        lp_on_to = v > bits(0x3f7d70a4u) ? 0.0f : 1.0f;
    } else if (n == 10) {
        width_to = v + v;
    } else if (n <= 20) {
        vib.set(n - 11, v);
    } else if (n <= 27) {
        if (n == 21) noise.reduce(false);
        if (n == 23) noise.reduce(true);
        dist.set(n - 21, v);
    } else if (n <= 38) {
        // the digital distortion's: kept
    } else if (n <= 51) {
        noise.set(n - 39, v);
    } else if (n <= 60) {
        vol.set(n - 52, v);
    } else {
        eq.set(n - 61, v);
    }
}

void FlavourMKII::reset(unsigned s) {
    switch (s) {
    case 0: vib.prepare(rate, block); break;
    case 1: dist.prepare(0, block); break;
    case 3: noise.prepare(0, block); break;
    case 4: vol.prepare(0, block); break;
    case 5: eq.prepare(0, block); break;
    default: break;
    }
}

void FlavourMKII::run(unsigned s, const float* in_l, const float* in_r, float* out_l, float* out_r, unsigned n) {
    switch (s) {
    case 0:
        if (out_l != in_l) std::memcpy(out_l, in_l, n * sizeof(float));
        if (out_r != in_r) std::memcpy(out_r, in_r, n * sizeof(float));
        vib.process(out_l, out_r, n, true);
        break;
    case 1: dist.process(in_l, in_r, out_l, out_r, n); break;
    case 3: noise.process(in_l, in_r, out_l, out_r, n); break;
    case 4: vol.process(in_l, in_r, out_l, out_r, n); break;
    case 5: eq.process(in_l, in_r, out_l, out_r, n); break;
    default:
        if (out_l != in_l) std::memcpy(out_l, in_l, n * sizeof(float));
        if (out_r != in_r) std::memcpy(out_r, in_r, n * sizeof(float));
        break;
    }
}

void FlavourMKII::prepare(float r, unsigned b) {
    rate = r;
    block = std::max(1u, b);
    const float inv = 1.0f / r;
    glide = glide_of(inv, block);
    for (auto& v : buf) v.assign(block, 0.0f);
    for (unsigned n = 0; n < 11; ++n) set(n, p[n]);
    hp_a[0].high_pass(hp_hz, bits(0x3f333333u), 1.0f, rate);
    design_pair(hp_a, true);
    hp_b[0] = hp_a[0];
    hp_b[1] = hp_a[1];
    AirBiquad t;
    t.low_pass(lp_hz_to, bits(0x3f333333u), 1.0f, rate);
    lp_to[0] = t.b0, lp_to[1] = t.b1, lp_to[2] = t.b2, lp_to[3] = t.a1, lp_to[4] = t.a2;
    lp[0] = lp[1] = t;
    lp_coef = pole((1.0f / rate) * 10.0f);
    ab = 0;
    ab_step = 100.0f / rate;
    hp_on = hp_on_to;
    lp_on = lp_on_to;
    lp_hz = lp_hz_to;
    lp_period = lp_timer = static_cast<int>(rate * bits(0x3a378034u));
    lp_glide = pole(bits(0x3b656041u));
    for (unsigned s = 0; s < 6; ++s) {
        slot[s].now = slot[s].on;
        slot[s].speed = 50.0f / rate;
        slot[s].fade = slot[s].on ? 1.0f : 0.0f;
        slot[s].step = 0;
        if (s == 0) vib.prepare(rate, block);
        else if (s == 1) dist.prepare(rate, block);
        else if (s == 3) noise.prepare(rate, block);
        else if (s == 4) vol.prepare(rate, block);
        else if (s == 5) eq.prepare(rate, block);
    }
    gain = gain_to;
    width = width_to;
}

void FlavourMKII::process(float* l, float* r, unsigned frames) {
    if (buf[0].size() < frames) return;
    for (unsigned s = 0; s < 6; ++s) {
        Slot& t = slot[s];
        if (t.on != t.now) {
            t.step = t.on ? t.speed : -t.speed;
            run(s, l, r, buf[0].data(), buf[1].data(), frames);
            for (unsigned n = 0; n < frames; ++n) {
                const float v = t.fade + t.step;
                if (v > 1.0f) {
                    t.fade = 1;
                    t.step = 0;
                    t.on = t.now = true;
                } else if (v >= 0.0f) {
                    t.fade = v;
                } else {
                    t.fade = 0;
                    t.step = 0;
                    t.on = t.now = false;
                    reset(s);
                }
                const float w = t.fade;
                l[n] = std::fma(l[n], 1.0f - w, w * buf[0][n]);
                r[n] = std::fma(r[n], 1.0f - w, w * buf[1][n]);
            }
        } else if (t.on) {
            run(s, l, r, l, r, frames);
        }
    }
    auto step_of = [&](float to, float& now) {
        float d = (to - now) * glide;
        if (std::fabs(d) < eps) {
            d = 0;
            now = to;
        }
        return d;
    };
    const float d_gain = step_of(gain_to, gain), d_width = step_of(width_to, width);
    const float d_lp = step_of(lp_on_to, lp_on), d_hp = step_of(hp_on_to, hp_on);
    for (unsigned n = 0; n < frames; ++n) {
        if (--lp_timer == 0) {
            lp_timer = lp_period;
            if (lp_hz != lp_hz_to) {
                const float v = std::fma(lp_glide, lp_hz_to - lp_hz, lp_hz);
                lp_hz = std::fabs(v - lp_hz_to) >= bits(0x3c23d70au) ? v : lp_hz_to;
                AirBiquad t;
                t.low_pass(lp_hz, bits(0x3f333333u), 1.0f, rate);
                lp_to[0] = t.b0, lp_to[1] = t.b1, lp_to[2] = t.b2, lp_to[3] = t.a1, lp_to[4] = t.a2;
            }
        }
        ab += ab_step;
        if (ab > 1.0f) {
            hp_a[0] = hp_b[0];
            hp_a[1] = hp_b[1];
            hp_b[0].high_pass(hp_hz, bits(0x3f333333u), 1.0f, rate);
            design_pair(hp_b, true);
            ab = 0;
        }
        gain = d_gain + gain;
        width = width + d_width;
        lp_on = lp_on + d_lp;
        hp_on = hp_on + d_hp;
        const float lx = gain * l[n], rx = gain * r[n];
        const float a_l = hp_a[0].run(lx), a_r = hp_a[1].run(rx);
        const float b_l = hp_b[0].run(lx), b_r = hp_b[1].run(rx);
        const float x_l = std::fma(ab, b_l, (1.0f - ab) * a_l), x_r = std::fma(ab, b_r, (1.0f - ab) * a_r);
        const float l1 = std::fma(x_l, hp_on, (1.0f - hp_on) * lx), r1 = std::fma(x_r, hp_on, (1.0f - hp_on) * rx);
        float* cur[5] {&lp[0].b0, &lp[0].b1, &lp[0].b2, &lp[0].a1, &lp[0].a2};
        for (int k = 0; k < 4; ++k) *cur[k] = std::fma(lp_to[k] - *cur[k], lp_coef, *cur[k]);
        lp[0].a2 = std::fma(lp_coef, lp_to[4] - lp[0].a2, lp[0].a2);
        lp[1].b0 = lp[0].b0, lp[1].b1 = lp[0].b1, lp[1].b2 = lp[0].b2, lp[1].a1 = lp[0].a1, lp[1].a2 = lp[0].a2;
        const float f_l = lp[0].run(l1), f_r = lp[1].run(r1);
        const float lo = 1.0f - lp_on;
        const float l2 = std::fma(lp_on, f_l, lo * l1), r2 = std::fma(lp_on, f_r, lo * r1);
        const float side = (l2 - r2) * 0.5f, sum = l2 + r2;
        l[n] = std::fma(sum, 0.5f, side * width);
        r[n] = std::fma(sum, 0.5f, -(side * width));
    }
}

} // namespace melodee::stock
