// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/sampler.h"
#include "melodee/model/pad_params.h"
#include "melodee/model/print.h"
#include "melodee/model/project.h"
#include <algorithm>
#include <array>
#include <cmath>

// Flatten (2026-11-28, the MPC's Flatten Pad): a kit pad's sound baked into a
// sample of its own. A print host plays the pad once at velocity 127 with
// nothing else (engine/print_render.h render_pad()) and keeps it where it
// joins the kit: its layers, region, tune, warp at the tempo now, envelopes,
// filter, Cloud, reverse, Normalize and its own chain, with the kit's Decay
// and Follow. The new sample then plays on the same pad with those values
// back as a new pad has them, its chain empty. What stays live: the pad's
// level, pan, sends, output, velocity, offset, mute group, mono, Pad Link and
// colour, and the kit's tune, level and filter, so the render is made with
// them at rest (0 dB, centred, open). A loop stays a loop, from where its
// second turn starts (render_pad() renders the first pass and two turns), so
// the effects' tails of the turn before ring into it.
namespace melodee {

// The render is centred and a centred pad plays at -3 dB a side (constant power): the file is that much louder, so
// the new pad, through its own pan again, sounds as the old one did.
constexpr float flatten_gain = 1.41421356f;

// The longest region a flatten takes (44.1 kHz frames, at its own speed), and how long its tail may ring after.
constexpr uint32_t flatten_most_frames = 120 * 44100;
constexpr float flatten_most_tail = 10.0f;

// Whether a flatten of `was` bakes Motion lane `p` of its pad (the lane is then dropped: its values would move the
// new sample again). Level, pan, sends, velocity and offset stay live; so does Release on a Note On pad, which the
// render held and never let go.
inline bool flatten_bakes(PadParam p, const PadSound& was) {
    switch (p) {
    case PadParam::Level: case PadParam::Pan: case PadParam::VelocitySense: case PadParam::Offset:
    case PadParam::SendA: case PadParam::SendB: case PadParam::SendC: case PadParam::SendD:
        return false;
    case PadParam::Release: return was.play != PadPlay::Gate;
    default: return unsigned(p) < pad_param_count;
    }
}

// `project` and `bank` (copies) made into what a flatten of kit pad `pad` of track `track` plays: print_project() of
// the pattern the track plays, with no notes in it (the host is not started: the one hit is sent), the kit's own
// chain, strip, tune, level, filter and modulation left out, no arp, Note Repeat, 16 Levels, chords or transpose,
// and the pad alone in the kit: at 0 dB, centred, no sends, offset, Pad Link or mute group, onto the kit. `keep_mix`
// (the stock app's Resample Pad): the pad's own volume and pan stay, as the stock app renders them.
inline void flatten_project(Project& project, PatternBank& bank, unsigned track, unsigned pad, bool keep_mix = false) {
    const unsigned t = track % track_count, k = pad % sampler_pads, p = project.tracks[t].pattern % pattern_count;
    const auto plugins = project.plugins; // the pad's chain's plug-ins (print_project() keeps the kit chain's)
    Track& before = project.tracks[t];
    for (unsigned n = 0; n < sampler_pads; ++n)
        if (n != k) { before.pads[n] = PadSound {}; before.pad_fx.at[n] = Chain {}; before.pad_fx.at[n].size = pad_slots; }
    print_project(project, bank, t, p);
    bank.at[t][p] = Pattern {};
    Track& tr = project.tracks[t];
    tr.fx = Chain {{}, track_slots};
    tr.strip = Strip {};
    tr.mods = {};
    project.modulators = {};
    tr.params[sampler::Tune] = 0;
    tr.params[sampler::Level] = 100;
    tr.params[sampler::Filter] = 100;
    tr.params[sampler::FilterType] = 0;
    tr.levels = false; tr.chord = false; tr.chord_hold = false; tr.arp = false; tr.arp_latch = false; tr.repeat = false;
    tr.transpose = 0;
    tr.pad_mutes = {};
    PadSound& s = tr.pads[k];
    if (!keep_mix) {
        s.level = 100; s.pan = 0;
        s.steps[size_t(StockValue::Volume)] = no_step; // unity, whatever stock step stood near it
    }
    s.sends = {}; s.out = 0; s.offset = 0; s.link = 0; s.group = 0;
    for (const auto& slot : tr.pad_fx.at[k].slots)
        if (slot.kind == plugin_effect_kind && unsigned(slot.params[0]) < max_plugins) project.plugins[unsigned(slot.params[0])] = plugins[unsigned(slot.params[0])];
}

// The tempo (tenths of a BPM) the new sample is at, for Follow: where the old pad followed the tempo (Warp's Seq, or
// Follow on with a tempo of its own) the tempo it was rendered at, `tempo`; else its own tempo moved by what changed
// its speed (Warp's %, a Semi or Fine played by speed); 0 when it had none.
inline uint16_t flatten_tempo(const Track& kit, const PadSound& was, unsigned tempo) {
    const bool percent = was.warp >= warp_min, tape = kit.params[sampler::FollowHow] == 2;
    if (was.warp == warp_seq || (!percent && kit.params[sampler::Follow] && was.own_tempo)) return uint16_t(tempo);
    if (!was.own_tempo) return 0;
    double speed = percent ? 100.0 / was.warp : 1.0;
    const bool keep_length = kit.params[sampler::PitchHow] == 1 || (percent && !tape);
    if (!keep_length && !(percent && tape)) speed *= std::exp2((was.pitch + was.fine / 100.0) / 12.0);
    return uint16_t(std::clamp<long>(std::lround(was.own_tempo * speed), 1, 65535));
}

// Pad `was` of `kit` after its flatten: sample slot `slot`, the whole file; a loop from `loop_start` (44.1 kHz frames)
// when `loop`. The values rendered back as a new pad has them; what stays live kept (above). Warp's Seq stays on,
// from the tempo it was rendered at (`tempo`), so the loop keeps time when the tempo moves, unstretched until then.
inline PadSound flattened_pad(const Track& kit, const PadSound& was, uint16_t slot, bool loop, uint32_t loop_start, unsigned tempo) {
    PadSound s;
    s.sample = slot;
    s.level = was.level; s.pan = was.pan; s.sends = was.sends; s.out = was.out;
    s.velocity_sense = was.velocity_sense; s.offset = was.offset;
    s.group = was.group; s.mono = was.mono; s.link = was.link;
    s.colour = was.colour; s.kit_colour = was.kit_colour;
    s.play = was.play;
    if (was.play == PadPlay::Gate) s.release = was.release; // never let go in the render
    for (StockValue k : {StockValue::Volume, StockValue::VelSense, StockValue::Release}) // with the stock app's steps they had
        if (melodee_value(s, k) == melodee_value(was, k)) { s.steps[size_t(k)] = was.steps[size_t(k)]; s.step_parts[size_t(k)] = was.step_parts[size_t(k)]; }
    s.own_tempo = flatten_tempo(kit, was, tempo);
    if (was.warp == warp_seq) { s.warp = warp_seq; s.beats = 0; }
    s.loop = loop;
    s.loop_lock = !loop || !loop_start;
    s.loop_start = loop ? loop_start : 0;
    s.loop_xfade = loop ? was.loop_xfade : 0;
    return s;
}

// The stock app's Resample Pad (sample-purist reference/session-1/FINDINGS.md, "Chop, Normalize and Flatten"): pad
// `was` on sample slot `slot`, the whole file, with what the render took in back at the stock app's own values: Semi
// and Fine Tune 0, Volume 0 dB, Pan centre, the filter Classic wide open (cutoff 127), both envelopes' Attack 0. The
// rest stays as it was (the stock app left Decay, Release, Reso, Depth and the play values as they were in the run),
// but what the render played that would play again: the layers, Reverse, Warp, Cloud and Loop.
inline PadSound stock_flattened_pad(const PadSound& was, uint16_t slot) {
    PadSound s = was;
    s.sample = slot;
    s.start = 0; s.end = 0;
    s.loop_lock = true; s.loop_start = 0;
    s.layers = {};
    s.reverse = false; s.warp = warp_off; s.beats = 0; s.cloud = false; s.loop = false; // in the render, not played again
    s.pitch = 0; s.fine = 0;
    s.level = 100; s.pan = 0;
    s.steps[size_t(StockValue::Volume)] = no_step; // 0 dB: the stock app's 0.7079, between its hundredths
    s.filter = PadFilter::Classic; s.stock_type = 0;
    s.stock_direct = true; // past Knob FX's insert (destination 2), which the render holds
    set_stock_step(s, StockValue::Cutoff, 127);
    set_stock_step(s, StockValue::Attack, 0);
    set_stock_step(s, StockValue::FAttack, 0);
    s.gain = 0;
    return s;
}

// The Motion lanes of pad `pad` that a flatten of `was` bakes, dropped from every pattern of `motion` (one track's,
// as Pattern::motion keeps them): how many points went.
inline unsigned drop_flattened_lanes(std::array<Pattern, pattern_count>& patterns, unsigned pad, const PadSound& was) {
    unsigned gone = 0;
    for (auto& p : patterns) {
        const size_t before = p.motion.size();
        p.motion.erase(std::remove_if(p.motion.begin(), p.motion.end(), [&](const MotionPoint& m) {
                           const int lane = pad_param_of(m.param);
                           return lane >= 0 && m.pad == pad % sampler_pads && flatten_bakes(PadParam(lane), was);
                       }),
                       p.motion.end());
        gone += unsigned(before - p.motion.size());
    }
    return gone;
}

} // namespace melodee
