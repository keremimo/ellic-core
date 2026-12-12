// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/engine/audio_player.h"
#include "melodee/engine/dsp.h"
#include <algorithm>
#include <cmath>

namespace melodee {

unsigned AudioPack::hold_take(std::vector<float> left, std::vector<float> right, float rate) {
    auto part = std::make_unique<ZonePart>();
    owned.push_back(std::move(left));
    const float* l = owned.back().data();
    const uint32_t frames = uint32_t(owned.back().size());
    owned.push_back(std::move(right));
    part->left = l;
    part->right = owned.back().data();
    part->rate = rate;
    part->total = frames;
    part->frames.store(frames);
    takes.push_back(std::move(part));
    return unsigned(takes.size() - 1);
}

void RegionPlayer::close(Voice& v) {
    if (v.stream >= 0 && pager) pager->close(v.stream);
    const uint8_t rows = v.rows; // its table stays its own
    v = Voice {};
    v.rows = rows;
}

void RegionPlayer::cut_all() { for (auto& v : voices) close(v); }

void RegionPlayer::fade_all(float rate) {
    for (auto& v : voices) {
        if (!v.clip) continue;
        v.leaving = true;
        v.fade = std::min(v.fade, -1.0f / (fade_seconds * rate));
    }
}

bool RegionPlayer::leaving() const {
    for (const auto& v : voices) if (v.clip && v.leaving) return true;
    return false;
}

bool RegionPlayer::sounding() const {
    for (const auto& v : voices) if (v.clip) return true;
    return false;
}

double RegionPlayer::step_of(const RegionClip& c, float rate) const {
    const double own = double(c.take ? c.take->rate : rate) / std::max(1.0f, rate);
    return c.warp ? own * double(tempo_now) / std::max<double>(c.tempo, 1) : own;
}

void RegionPlayer::steer(Voice& v, float rate) {
    const RegionClip& c = *v.clip;
    v.step = step_of(c, rate);
    v.read = v.step;
    if (!c.warp || c.mode != WarpMode::Stretch || c.reverse) return;
    const double read = double(c.take ? c.take->rate : rate) / std::max(1.0f, rate) * c.pitch;
    // At its own speed and pitch it is read straight; once stretched it stays so, its taps may lie off its place.
    if (v.stretch || std::fabs(v.step - read) > 1e-6) { v.stretch = true; v.read = read; }
}

void RegionPlayer::begin(const RegionClip* clip, double pos, bool fade_in, float rate) {
    auto& m = voices[0];
    if (m.clip) close(m);
    if (!clip || !clip->take || pos >= clip->frames) return;
    m.clip = clip;
    m.pos = std::max(0.0, pos);
    steer(m, rate);
    m.window = std::clamp(uint32_t(window_seconds * rate), 64u, max_window);
    m.hop = m.window / 2;
    if (weights_for != m.window) { // once a rate
        for (uint32_t n = 0; n < m.window; ++n) { const float s = std::sin(dsp::pi * float(n) / float(m.window)); weights[n] = s * s; }
        weights_for = m.window;
    }
    m.prepare_at = m.hop / 8 + m.hop * 3 / 4 * search_turn / search_turns;
    m.ramp = 1.0f / (fade_seconds * rate);
    m.gain = fade_in ? 0.0f : 1.0f;
    m.fade = fade_in ? m.ramp : 0.0f;
    if (clip->resident) return;
    const uint32_t into = uint32_t(m.pos);
    const uint32_t frame = clip->reverse ? clip->offset + clip->frames - 1 - into : clip->offset + into;
    // A region started at its top reads what the pack pinned at once; elsewhere it waits for the pager.
    const uint32_t safe = !clip->reverse && into < clip->held ? clip->held - into : 0;
    const float ahead = float(std::max(1.0, m.step)) * std::max(1.0f, rate / float(stream_chunk)) * 0.75f; // about a second
    m.stream = pager ? pager->open(*clip->take, frame, clip->reverse, ahead, safe) : -1;
    m.seeking = safe == 0;
    if (m.stream < 0) ++underruns; // no stream free: silent until the next start
}

void RegionPlayer::retire_main(float rate) {
    auto& m = voices[0];
    if (!m.clip) return;
    Voice* to = nullptr;
    for (unsigned n = 1; n < voice_count && !to; ++n) if (!voices[n].clip) to = &voices[n];
    if (!to) { to = &voices[1]; close(*to); } // none free: the oldest makes room
    const uint8_t rows = to->rows;
    *to = m; // its table with it
    to->fade = std::min(to->fade, -1.0f / (fade_seconds * rate));
    m = Voice {};
    m.rows = rows;
}

void RegionPlayer::release(float rate) { retire_main(rate); }

void RegionPlayer::follow(const RegionClip* clip, double into, bool top, bool jumped, float rate) {
    auto& m = voices[0];
    if (!clip) { if (m.clip) release(rate); return; }
    const double pos = into * step_of(*clip, rate);
    if (top) { // the pattern starts (again): its take from the top, what still sounds faded out
        if (m.clip) retire_main(rate);
        begin(clip, 0, false, rate);
    } else if (m.clip != clip) { // another pattern's take, or Play inside the pattern: from where the pattern is
        if (m.clip) retire_main(rate);
        begin(clip, pos, pos > slack, rate);
    } else {
        steer(m, rate); // the tempo may have moved: a warped take follows it
        // Somewhere else in it now (a locate); warped, it also keeps to where the pattern is as the tempo moves.
        if ((jumped || clip->warp) && std::fabs(m.pos - pos) > slack * m.step) {
            retire_main(rate);
            begin(clip, pos, true, rate);
        }
    }
}

bool RegionPlayer::advance(Voice& v) {
    v.pos += v.step;
    if (v.fade == 0) return true;
    v.gain = std::clamp(v.gain + v.fade, 0.0f, 1.0f);
    if (v.fade > 0 && v.gain >= 1) v.fade = 0;
    if (v.fade < 0 && v.gain <= 0) { close(v); return false; }
    return true;
}

// Stretch: the take through Tones' taps (TonesTaps), its place `pos` led by the pattern. A block it reads is pinned
// whole; short of that it is silent and keeps its place, and begins again there, fading in, once the pager has it. What
// Tones looks at further ahead (the next hit, where the next window best starts) it only looks at once it is pinned.
void RegionPlayer::render_stretch(Voice& v, float* left, float* right, unsigned frames) {
    const RegionClip& c = *v.clip;
    const ZonePart& part = *c.take;
    const uint32_t limit = c.resident ? part.total : pager->limit(v.stream);
    const float* l = part.left + c.offset;
    const float* r = part.right + c.offset;
    // The region's frames pinned, from its first; all of them, or short of a frame further on.
    const uint32_t ready = limit > c.offset ? std::min(limit - c.offset, c.frames) : 0;
    auto pinned = [&](double to) { return ready == c.frames || to + double(BandRows::reach) < double(ready); };

    double furthest = v.pos + std::max(double(frames) * std::max(v.step, v.read), double(TonesTaps::hit_run));
    if (v.opened && v.prepared) furthest = std::max(furthest, v.next_start + double(frames) * v.read);
    if (v.opened) for (unsigned t = 0; t < 4; ++t) if (v.tap_on[t]) furthest = std::max(furthest, v.tap[t] + double(frames) * v.read);
    if (!pinned(furthest)) {
        (v.seeking ? waits : underruns) += 1;
        v.opened = false; v.gap = true;
        for (unsigned f = 0; f < frames; ++f) {
            if (v.pos >= c.frames) { close(v); return; }
            if (!advance(v)) return;
        }
        return;
    }
    v.seeking = false;

    const double rate = part.rate, spacing = TonesTaps::hit_seconds * rate, search = TonesTaps::align_seconds * rate;
    auto mono = [&](long n) { return n < long(v.low) || n >= long(c.frames) ? 0.0f : 0.5f * (l[n] + r[n]); };
    auto inside = [&](long q) { return q >= long(v.low) && q < long(c.frames); };
    auto energy = [&](long at) {
        float e = 0;
        for (long n = at; n < at + TonesTaps::hit_run; ++n) e += std::fabs(mono(n));
        return e;
    };
    auto look_ahead = [&] { // for the next hit
        if (v.hit_ahead) return;
        const double horizon = v.pos + double(v.window) * v.read + double(v.hop) * v.step + 128;
        const double ready_to = ready == c.frames ? 1e18 : double(ready) - 64;
        v.scan_hits(1.0, horizon, ready_to, spacing, energy, [&](double at) { return at < double(c.frames); });
    };
    auto next_start = [&](int playing, uint32_t left_of_hop) { // where the window that opens then starts
        const double from = v.tap[unsigned(playing)] + left_of_hop * v.read, natural = v.pos + left_of_hop * v.step;
        look_ahead();
        const double most = std::max({from, natural + search, v.hit_last + 64 + search, v.hit_ahead ? v.hit_at + search : 0.0});
        if (!pinned(most + double(v.window + 16) * v.read)) return natural;
        // The search is on whole frames: its pick keeps the playing window's fraction, so the two lie whole frames apart
        // as they were matched, and high notes add up in phase too.
        const double at = v.align(*aligning, from, v.tap_age[unsigned(playing)] + left_of_hop, natural, v.read, v.step, 1.0, search, mono, inside);
        return std::max(double(std::lround(at)) + from - double(std::lround(from)), double(v.low));
    };

    if (!v.opened) {
        if (v.gap && v.fade >= 0) { v.gain = 0; v.fade = v.ramp; }
        v.gap = false;
        const uint32_t at = c.offset + uint32_t(v.pos), chunk = at - at % stream_chunk; // pinned from its chunk on
        v.low = c.resident || chunk <= c.offset ? 0 : chunk - c.offset;
        v.hits = true;
        v.begin_tones(v.pos, 1.0, energy(std::lround(v.pos)), true);
        v.opened = true;
    }
    BandRows* rows = v.read > 1.0 ? &(*band_rows)[v.rows] : nullptr;
    if (rows) rows->tune(v.read);
    const long low = long(v.low), last = long(c.frames) - 1;

    for (unsigned f = 0; f < frames; ++f) {
        if (v.pos >= c.frames) { close(v); return; }
        if (v.hit_ahead && v.pos >= v.hit_at) { v.cut_on_hit(); look_ahead(); }
        if (!v.prepared && v.since_hop == v.prepare_at) // the next window's start, ahead
            if (const int playing = v.playing_tap(); playing >= 0) { v.next_start = next_start(playing, v.hop - v.since_hop); v.prepared = true; }
        if (v.since_hop >= v.hop) {
            double at = v.pos;
            if (v.prepared) at = v.next_start;
            else if (const int playing = v.playing_tap(); playing >= 0) at = next_start(playing, 0);
            v.prepared = false;
            v.since_hop = 0;
            v.open_tap(at, 0);
        }
        ++v.since_hop;
        float sum_l = 0, sum_r = 0;
        for (unsigned t = 0; t < 4; ++t) {
            if (!v.tap_on[t]) continue;
            const double at = v.tap[t];
            if (at < double(low) || at >= double(c.frames) || v.tap_age[t] >= v.window) { v.tap_on[t] = false; continue; }
            float w = v.window == weights_for ? weights[v.tap_age[t]] : 0.5f;
            if (!v.hit_weight(t, 1.0, w, [&] { return at; })) continue;
            float tl, tr;
            if (rows) {
                rows->read(l, r, at, [&](long a, long b) { return a >= low && b <= last; }, [&](long n) { return std::clamp(n, low, last); }, tl, tr);
            } else {
                const long i = long(at), h = std::max(i - 1, low), j = std::min(i + 1, last), k = std::min(i + 2, last);
                const float frac = float(at - double(i));
                tl = tones_cubic(frac, l[h], l[i], l[j], l[k]); tr = tones_cubic(frac, r[h], r[i], r[j], r[k]);
            }
            sum_l += tl * w;
            sum_r += tr * w;
            v.tap[t] += v.read;
            ++v.tap_age[t];
        }
        float g = quiet ? 0.0f : c.gain * v.gain;
        if (c.fade_in && v.pos < c.fade_in) g *= float(v.pos / c.fade_in);
        const double left_in = double(c.frames) - v.pos;
        if (c.fade_out && left_in < c.fade_out) g *= float(left_in / c.fade_out);
        left[f] += sum_l * g;
        right[f] += sum_r * g;
        if (!advance(v)) return;
    }
}

void RegionPlayer::render(float* left, float* right, unsigned frames) {
    for (unsigned n = 0; n < voice_count; ++n) {
        auto& v = voices[n];
        if (!v.clip) continue;
        const RegionClip& c = *v.clip;
        const ZonePart& part = *c.take;
        if (!c.resident && (v.stream < 0 || !pager || pager->dead(v.stream))) { // no stream, or the card went
            close(v);
            continue;
        }
        if (v.stretch) {
            render_stretch(v, left, right, frames);
            if (v.clip && v.stream >= 0) pager->place(v.stream, c.offset + uint32_t(std::min(v.pos, double(c.frames - 1))));
            continue;
        }
        const uint32_t limit = c.resident ? part.total : pager->limit(v.stream);
        const uint32_t first = c.offset, last = c.offset + c.frames - 1; // the region's frames in the take
        const float* l = part.left;
        const float* r = part.right;
        bool late = false;
        unsigned f = 0;
        for (; f < frames; ++f) {
            if (v.pos >= c.frames) { close(v); break; }
            const double x = c.reverse ? double(last) - v.pos : double(first) + v.pos;
            const uint32_t i0 = uint32_t(x);
            const uint32_t i1 = std::min(i0 + 1, last);
            const bool ready = c.resident || (c.reverse ? i0 >= limit : i1 < limit);
            if (ready) {
                v.seeking = false;
                const float t = float(x - double(i0));
                float g = quiet ? 0.0f : c.gain * v.gain;
                if (c.fade_in && v.pos < c.fade_in) g *= float(v.pos / c.fade_in);
                const double left_in = double(c.frames) - v.pos;
                if (c.fade_out && left_in < c.fade_out) g *= float(left_in / c.fade_out);
                left[f] += (l[i0] + (l[i1] - l[i0]) * t) * g;
                right[f] += (r[i0] + (r[i1] - r[i0]) * t) * g;
            } else {
                late = true;
            }
            if (!advance(v)) break;
        }
        if (late) (v.seeking ? waits : underruns) += 1;
        if (v.clip && v.stream >= 0 && pager) {
            const double x = c.reverse ? double(last) - v.pos : double(first) + v.pos;
            pager->place(v.stream, uint32_t(std::clamp(x, double(first), double(last))));
        }
    }
}

} // namespace melodee
