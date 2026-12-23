// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/engine/engine_host.h"
#include <chrono>
#include "melodee/engine/dsp.h"
#include "melodee/engine/engine_info.h"
#include "melodee/engine/stock_knob_fx.h"
#include "melodee/model/lane_value.h"
#include "melodee/model/scales.h"
#include <algorithm>
#include <cstring>
#include <cmath>
#if defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace melodee {
namespace {
// Flush denormals to zero on this thread: decaying filters and envelopes
// would otherwise crawl through slow subnormal arithmetic.
void flush_denormals() {
#if defined(__aarch64__)
    uint64_t fpcr;
    asm volatile("mrs %0, fpcr" : "=r"(fpcr));
    asm volatile("msr fpcr, %0" ::"r"(fpcr | (uint64_t(1) << 24)));
#endif
}
float level_gain(int level) { float x = std::clamp(level, 0, 127) / 100.0f; return x * x; }
} // namespace

PlayPatterns copy_patterns(const std::array<Pattern, pattern_count>& from, unsigned speed) {
    PlayPatterns out {};
    for (unsigned p = 0; p < pattern_count; ++p) out[p] = new Pattern(played_pattern(from[p], speed)); // as it plays (roadmap P1: its feel, its track's speed)
    return out;
}
void free_patterns(PlayPatterns& patterns) { for (auto& p : patterns) { delete p; p = nullptr; } }

ProjectPack::ProjectPack(const Project& project, const PatternBank& bank) : project(project) {
    for (unsigned t = 0; t < track_count; ++t) patterns[t] = copy_patterns(bank.at[t], project.tracks[t].speed);
}
ProjectPack::~ProjectPack() { for (auto& t : patterns) free_patterns(t); }
TrackPack::TrackPack(unsigned track, const Track& value, const std::array<Pattern, pattern_count>& from)
    : track(uint8_t(track)), value(value), patterns(copy_patterns(from, value.speed)) {}
TrackPack::~TrackPack() { free_patterns(patterns); }

EngineHost::EngineHost() : EngineHost(false, DelayPool::blocks) {}
EngineHost::EngineHost(Lean lean) : EngineHost(true, lean.delay_blocks) {}

EngineHost::EngineHost(bool lean, unsigned delay_blocks)
    : is_lean(lean), fx_clock(lean ? &own_clock : &effect_clock), take(!lean), recall_ring(!lean), render_out(!lean), audio_in(!lean),
      punch(!lean), live {Live(!lean), Live(!lean), Live(!lean), Live(!lean)}, flex(!lean),
      kept {Kept(!lean), Kept(!lean), Kept(!lean), Kept(!lean)}, pool(delay_blocks), lines(!lean) {
    static_assert(live_slots == 4, "one Live and one Kept a slot above");
    for (auto& t : patterns) for (auto& p : t) p = new Pattern;
    for (auto& s : positions_now) s.store(-1);
    pad_fx = std::make_unique<std::array<SamplerEngine::PadEffects, track_count>>();
    print_frames = std::make_unique<std::array<float, 2 * block * track_count>>();
    for (unsigned t = 0; t < track_count; ++t) {
        slots[t].sampler.set_pad_effects(&(*pad_fx)[t]); slots[t].sampler.set_pager(&pager);
        slots[t].print.set_pager(&pager); // freeze plan F2b
        slots[t].audio.player.set_pager(&pager); slots[t].audio.player.set_turn(t); // freeze plan F3
        slots[t].plugin.set_pool(&pool);   // its performance knobs' echo and reverb (engine/macros.h)
        slots[t].print_l = print_frames->data() + 2 * block * t;
        slots[t].print_r = slots[t].print_l + block;
    }
    // Build every engine's static tables now, not on the audio thread.
    for (unsigned k = 0; k < unsigned(EngineKind::Count); ++k) (void)engine_info(EngineKind(k));
    (void)click_hits();
    knob_in.set_bypass(true); // Rec Input FX rests until a take waits or runs (render())
    { // freeze plan F2b: the centre's pan law worked out as set_pan() works it out at run time
        volatile int held = 0;
        int middle = held;
        float angle = (std::clamp<int>(middle, -50, 50) + 50) / 100.0f * dsp::pi / 2;
        pan_centre = std::cos(angle);
    }
}

EngineHost::~EngineHost() {
    pager.stop(); // freeze plan F2b: no pins taken while the prints' mappings go
    for (auto& slot : slots) {
        slot.print.cut_all();
        delete slot.freeze; delete slot.freeze_leaving;
        slot.audio.player.cut_all();
        delete slot.audio_pack; delete slot.audio_leaving;
    }
    for (auto* pack : audio_limbo) delete pack;
    AudioPack* audio_done = nullptr;
    while (done_audio.pop(audio_done)) delete audio_done;
    for (auto* pack : freeze_next) delete pack;
    for (auto* pack : freeze_limbo) delete pack;
    FreezePack* done = nullptr;
    while (done_freezes.pop(done)) delete done;
    for (auto& t : patterns) free_patterns(t);
    Pattern* p = nullptr;
    while (retired_patterns.pop(p)) delete p;
    for (auto& q : limbo) delete q;
}

// Before the audio thread runs: copies into the patterns it already holds.
void EngineHost::load(const Project& project, const PatternBank& bank) {
    invalidate_playback_views(PlaybackView::State::Stopped);
    for (unsigned t = 0; t < track_count; ++t)
        for (unsigned p = 0; p < pattern_count; ++p) *patterns[t][p] = played_pattern(bank.at[t][p], project.tracks[t].speed);
    for (unsigned n = 0; n < sample_slots; ++n) { // each sample's chop, for slice hits (issue 24); a live host's shell sends them again
        delete chops.at[n];
        chops.at[n] = project.chops[n].used() ? new Slices(project.chops[n].slices) : nullptr;
    }
    load_state(project);
    snap_mix = true; // its levels from the first block, not eased in from the last project's
}

// A whole project switched to at once (a load, a new project, a new rate): the audio thread's Reload, or the
// loader's while the audio thread is parked. The pack takes the old patterns back, to be freed with it.
void EngineHost::reload(ProjectPack& pack, bool keep_loops) {
    apply({Command::Type::Stop});
    for (unsigned t = 0; t < track_count; ++t) { // freeze plan F2b: another project's prints; the shell freezes again
        auto& slot = slots[t];
        slot.print.cut_all();
        retire_freeze(slot.freeze); retire_freeze(slot.freeze_leaving); retire_freeze(freeze_next[t]);
        slot.freeze = slot.freeze_leaving = freeze_next[t] = nullptr;
        slot.print_on = false; slot.hand.reset(); wake(slot);
        slot.audio.player.cut_all(); // freeze plan F3: another project's regions; the shell sends its own
        retire_audio(slot.audio_pack); retire_audio(slot.audio_leaving);
        slot.audio_pack = slot.audio_leaving = nullptr; slot.audio_last = UINT32_MAX;
    }
    for (auto& s : slots) if (s.engine) s.engine->silence();
    pending.waiting = false; punch.clear(); punch_target = 255;
    for (auto& l : live) { l.pending.waiting = false; l.punch.stop(); l.punch.clear(); }
    for (auto& k : kept) { k.punch.clear(); k.target = 255; } // pad-fx C
    flex.clear(); flex_pad = 0; flex_waiting = false; flex_by = flex_mix_by = -1; flex_now.store(0, std::memory_order_relaxed);
    if (stock_flex) { stock_flex->clear(); stock_flex->pick(0); }
    if (!keep_loops) for (auto& s : slots) s.loop_from = s.loop_ticks = 0; // another project: the last one's editor's loop is not its own
    load_state(pack.project, keep_loops);
    snap_mix = true; // its levels from the first block, not eased in from the last project's
    reformatting = false;
    std::swap(patterns, pack.patterns);
    if (!is_parked) return;
    // Parked, there is time the audio thread never has: the delay memory the load took is cleared whole now (each
    // effect plays wet from its first block, not dry while a slice a block is cleared), and so is every free block
    // the last project wrote, ready for the next effect to take.
    for (auto& chain : fx) for (auto& effect : chain) effect.finish_clearing();
    knob.finish_clearing(); knob_in.finish_clearing();
    if (pad_fx) for (auto& pads : *pad_fx) for (auto& pad : pads) for (auto& effect : pad) effect.finish_clearing();
    pool.scrub();
}

uint32_t EngineHost::park() {
    uint32_t serial = ++park_next;
    if (!serial) serial = ++park_next; // 0 is none
    Command c {Command::Type::Park};
    c.position = serial;
    return send(c) ? serial : 0;
}

// Parked: silence out, nothing of the host's state touched (the loader owns it) but the clock MIDI out and timed
// notes are placed by, which runs on with the frames played meanwhile.
void EngineHost::play_parked(int32_t* out, unsigned frames, float* stems) {
    clock.stamp(int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()),
                frame_now + parked_frames);
    frames = std::min(frames, block);
    std::fill(out, out + 2 * frames, 0);
    if (stems) std::fill(stems, stems + size_t(track_count) * block, 0.0f);
    silence_live_stems();
    for (auto* level : {&out_levels[0], &out_levels[1], &in_levels[0], &in_levels[1]}) level->store(0, std::memory_order_relaxed);
    parked_frames += frames;
}

// Everything of a project but its patterns (Reload swaps those in by pointer).
void EngineHost::use_stock_pads() {
    stock_pads = true;
    for (float rate : {44100.0f, 48000.0f, 96000.0f, dsp::sample_rate()}) stock::filter_tables(rate); // made here, not on the audio thread
    for (auto& slot : slots) {
        slot.sampler.set_stock(true);
        slot.stock_knob_io = std::make_unique<Slot::StockKnobBuffer>();
    }
    stock_knob_sum = std::make_unique<Slot::StockKnobBuffer>();
    stock_knob_air = std::make_unique<stock::KnobAir>();
    stock_knob_setup();
}

void EngineHost::use_stock_comp() {
    if (stock_comp) return;
    stock_comp = std::make_unique<stock::ColorCompressor>();
    stock_comp_rate = dsp::sample_rate();
    stock_comp->prepare(stock_comp_rate, stock::ColorCompressor::block);
    stock_comp_apply();
}

void EngineHost::use_stock_pad_fx() {
    if (stock_pad) return;
    stock_pad = std::make_unique<stock::PadFxBank>();
    stock_pad_rate = dsp::sample_rate();
    stock_pad->prepare(stock_pad_rate);
}

void EngineHost::stock_pad_apply(const Project::StockPadFx& values) {
    if (stock_pad) stock_pad->set_values(values.on ? values.values : stock::PadFxBank::defaults());
}

// The project's values into the stock app's Compressor; a project without one (or its insert off) as bypassed.
void EngineHost::stock_comp_apply() {
    if (!stock_comp) return;
    const auto& v = stock_comp_values.values;
    stock::CompValues c;
    if (stock_comp_values.on) c = {v[0], v[1], v[2], v[3], v[4], v[5]};
    if (!stock_comp_values.on || stock_comp_values.insert_off) c.bypass = 1;
    stock_comp->set(c);
}

// The project's Knob FX insert as the project has it, at the device's rate now: a filter (HP, LP or BP Filter) its states
// cleared, one of its AIR effects made from the stock app's code (started again only for another effect or rate), or
// Melodee's stand-in for the effect. None, or bypassed: its pads pass through as they are.
void EngineHost::stock_knob_setup() {
    const bool new_rate = stock_knob_rate != dsp::sample_rate();
    stock_knob_rate = dsp::sample_rate();
    const auto& k = stock_knob;
    const int type = k.on && !k.bypass ? stock_knob_filter_type(k.fx) : 0;
    const auto kind = type ? stock::kind_of_type(type) : stock::FilterKind::Off;
    const bool air = stock::KnobAir::decoded(k.fx);
    const EffectKind effect = k.on && !k.bypass && !type && !air ? stock_knob_fx(k.fx).melodee : EffectKind::None;
    const int f = stock_knob_param(k.fx, 0), r = stock_knob_param(k.fx, 1); // a filter's Frequency and Resonance
    const float cutoff = stock_knob_cutoff(k.fx, f >= 0 ? k.values[size_t(f)] : 1.0f), res = stock_knob_res(k.fx, r >= 0 ? k.values[size_t(r)] : 0.0f);
    if (!stock_knob_sum) return;
    stock_knob_filter.start(kind, cutoff, res, stock_knob_rate, true);
    if (stock_knob_effect.kind() != effect) stock_knob_effect.set_kind(effect, pool);
    if (new_rate || stock_knob_air->effect() != (air ? k.fx : ~0u)) {
        if (new_rate) stock_knob_air->prepare(stock_knob_rate);
        stock_knob_air->start(k.fx, k.values.data(), stock_knob_fx(k.fx).count);
        // it runs from the start, as the stock app's always runs: its glides and heads settle before a pad plays
        stock_knob_tail = uint32_t(10.0f * stock_knob_rate);
    }
    stock_knob_apply();
}

void EngineHost::stock_knob_apply() {
    const auto& k = stock_knob;
    const auto params = stock_knob_melodee(k.fx, k.values);
    const int f = stock_knob_param(k.fx, 0), r = stock_knob_param(k.fx, 1);
    const float cutoff = stock_knob_cutoff(k.fx, f >= 0 ? k.values[size_t(f)] : 1.0f), res = stock_knob_res(k.fx, r >= 0 ? k.values[size_t(r)] : 0.0f);
    if (!stock_knob_sum) return;
    stock_knob_filter.aim(cutoff, res);
    if (stock_knob_effect.kind() != EffectKind::None) stock_knob_effect.set_params(params);
    if (stock_knob_air->effect() == k.fx)
        for (unsigned n = 0; n < stock_knob_fx(k.fx).count && n < k.values.size(); ++n) stock_knob_air->set(n, k.values[n]);
}

// The insert over the block: the kits' pads that go into it (each kit's own buffer, filled on the render workers)
// summed in track order, then through it; the result waits in stock_knob_sum for the first kit track's chain. The
// filter runs every block; Melodee's stand-in rests while it hears silence; the AIR effect runs while its pads play
// and for ten seconds after (and after it starts), a delay or reverb also while its echoes still sound.
void EngineHost::stock_knob_run(unsigned frames) {
    stock_knob_home = -1;
    if (!stock_knob_sum) return;
    auto& io = *stock_knob_sum;
    bool fed = false;
    for (unsigned t = 0; t < track_count; ++t) {
        auto& slot = slots[t];
        if (!slot.stock_knob_io || slot.engine != &slot.sampler) continue;
        auto& in = *slot.stock_knob_io;
        if (stock_knob_home < 0) {
            stock_knob_home = int(t);
            std::copy(in.l, in.l + frames, io.l); std::copy(in.r, in.r + frames, io.r);
        } else {
            for (unsigned f = 0; f < frames; ++f) { io.l[f] += in.l[f]; io.r[f] += in.r[f]; }
        }
        std::fill(in.l, in.l + frames, 0.0f); std::fill(in.r, in.r + frames, 0.0f);
        fed |= slot.stock_knob_fed;
        slot.stock_knob_fed = false;
    }
    if (stock_knob_home < 0) return;
    if (stock_knob_effect.kind() != EffectKind::None) {
        if (fed) stock_knob_effect.process(io.l, io.r, frames);
        else stock_knob_effect.process_silent(io.l, io.r, frames);
    }
    if (stock_knob.on && !stock_knob.bypass && stock_knob_air->effect() == stock_knob.fx) {
        if (fed || stock_knob_air->ringing()) stock_knob_tail = uint32_t(10.0f * stock_knob_rate);
        if (stock_knob_tail) {
            stock_knob_air->tempo(double(tempo) / 10.0);
            if (stock_knob_playing) stock_knob_air->position(double(stock_knob_tick) / double(ticks_per_quarter));
            stock_knob_air->process(io.l, io.r, frames);
            stock_knob_tail = stock_knob_tail > frames ? stock_knob_tail - frames : 0;
        }
    }
    // A card VST2 effect (phase 9): the rack's plug-in for its entry, every block, as the stock app runs it.
    if (stock_knob.on && !stock_knob.bypass && stock_knob.vst2())
        if (PluginRunner* plugin = runner_of(stock_knob.plugin)) plugin->render(io.l, io.r, frames);
    for (unsigned f = 0; f < frames; ++f) stock_knob_filter.process(io.l[f], io.r[f]);
}

void EngineHost::load_state(const Project& project, bool keep_loops) {
    for (unsigned n = track_count; n < mix_chain_count; ++n) { // the buses, master, loops, submixes, input; each track's in load_track()
        const auto& chain = project.chain(n);
        for (unsigned k = 0; k < max_slots; ++k) {
            const auto& s = chain.slots[k];
            fx[n][k].set_kind(EffectKind(s.kind), pool, false); // worked out once, with its values
            fx[n][k].set_params(s.params);
            fx[n][k].set_bypass(s.bypass);
            fx_key[n][k] = s.key < fx_key_count ? s.key : 0;
        }
    }
    for (unsigned n = 0; n < sub_count; ++n) { // the mixer's submixes: level, pan, mute, solo, sends and strip
        const auto& m = project.subs[n].mix;
        apply({Command::Type::SubMix, uint8_t(n), 0, Command::SubLevel, m.level});
        apply({Command::Type::SubMix, uint8_t(n), 0, Command::SubPan, m.pan});
        apply({Command::Type::SubMix, uint8_t(n), 0, Command::SubMute, m.mute});
        submixes[n].solo = m.solo; // as a track's solo is loaded: no notes let go for it
        for (unsigned b = 0; b < bus_count; ++b) apply({Command::Type::SubMix, uint8_t(n), 0, uint16_t(Command::SubSend0 + b), m.sends[b]});
        strips[strip_sub(n)].set(project.subs[n].strip);
        strips[strip_sub(n)].reset();
    }
    for (unsigned b = 0; b < bus_count; ++b) { returns[b] = project.buses[b].level / 100.0f; returns_base[b] = project.buses[b].level; }
    for (unsigned b = 0; b < bus_count; ++b) { // the mixer: the buses' mutes and strips, the master's and the input's
        bus_mute[b] = project.buses[b].mute;
        strips[bus_chain(b)].set(project.buses[b].strip); strips[bus_chain(b)].reset();
    }
    {
        Strip master = project.master_strip;
        master.comp_amount = 0; // the master's compressor is the Compressor
        strips[master_chain].set(master); strips[master_chain].reset();
        strips[strip_input].set(project.input_strip); strips[strip_input].reset();
        input_wet = project.input_wet;
    }
    for (unsigned k = 0; k < max_slots; ++k) master_base[k] = project.master.slots[k].params; // roadmap P4: Motion borrows them
    // Knob FX and the master compressor.
    const auto& k = project.knob_fx;
    knob.set_kind(EffectKind(k.kind), pool, false);
    knob_in.set_kind(EffectKind(k.kind), pool, false);
    knob.set_params(k.params); knob_in.set_params(k.params);
    knob_heard = k.active();
    knob_tracks = k.tracks;
    knob_pads = k.pads;
    comp_settings = project.compressor;
    comp.set(comp_settings);
    // Pad FX's K1-K3 and Flex Beat's settings.
    mpc_params = project.pad_fx_params;
    flex_mode = project.flex.mode; flex_mix = flex_mix_own = project.flex.mix; flex_mix_by = -1; flex_quantize = project.flex.quantize;
    if (stock_flex) { stock_flex->set_loop(flex_mode); stock_flex->set_mix(flex_mix); stock_flex->set_quantize(flex_quantize); }
    stock_knob = project.stock_knob;
    if (stock_pads) stock_knob_setup();
    stock_comp_values = project.stock_comp;
    stock_comp_apply();
    stock_pad_apply(project.stock_pad_fx);
    song = project.song;
    global_tempo = project.tempo; swing = project.swing;
    seq_tempo = project.seq_tempo; pattern_tempo = project.pattern_tempo;
    note_root = project.root; note_scale = project.scale;
    base_bar = bar = project.bar_ticks(); base_beat = beat = project.beat_ticks(); bar_origin = 0;
    pattern_signature = project.pattern_signature;
    for (unsigned t = 0; t < track_count; ++t) load_track(t, project.tracks[t]);
    for (unsigned t = 0; t < track_count; ++t) slots[t].sampler.set_keyed_root(keyed_root(project, project.tracks[t]));
    for (unsigned l = 0; l < loop_tracks; ++l) { // the Looper's tracks
        const auto& m = project.loop_mix[l];
        uint8_t t = uint8_t(track_count + l);
        for (auto type : {Command::Type::Level, Command::Type::Pan, Command::Type::Send, Command::Type::Mute, Command::Type::Solo, Command::Type::SendBus}) {
            int16_t v = type == Command::Type::Level ? m.level : type == Command::Type::Pan ? m.pan : type == Command::Type::Send ? m.send
                      : type == Command::Type::Mute ? m.mute : type == Command::Type::Solo ? m.solo : m.bus;
            loop_strip_command({type, t, 0, 0, v});
        }
    }
    loops.configure(project.looper, keep_loops);
    for (unsigned n = 0; n < modulator_count; ++n) { // roadmap P4: each lane where the project has it
        Modulator m = project.modulators[n];
        for (auto& g : m.targets) if (g.used()) g.own = int16_t(lane_own(project, g.track, g.param, g.pad));
        set_modulator(n, m, false);
    }
    knob_targets();
    lead = project.tracks[0].pattern;
    tempo = 0;
    follow_tempo();
}

void EngineHost::set_audio_format(double frames_a_second, uint64_t latency_frames) {
    clock.set_format(frames_a_second, latency_frames);
    sync.set_rate(frames_a_second);
    float rate = float(frames_a_second);
    if (rate == dsp::sample_rate()) return;
    if (is_lean) { reformatting = true; return; } // the rate is the live host's to set: silent, its print dropped
    dsp::device_rate.store(rate, std::memory_order_relaxed);
    take.set_rate(rate); recall_ring.set_rate(rate); render_out.set_rate(rate); audio_in.set_rate(rate);
    reformatting = true;
    format_serial.fetch_add(1, std::memory_order_release);
}

// Issue 93: under BPM per pattern the lead pattern's own time signature, else the project's; the Song counts in the
// project's. Its bars count from here (the lead pattern's launch, on a bar line of the one before).
void EngineHost::follow_signature() {
    unsigned b = base_bar, q = base_beat;
    const unsigned own = pattern_signature[lead % pattern_count];
    if (seq_tempo && own && !song_mode) {
        const auto sig = time_signatures[(own - 1) % time_signature_count];
        b = bar_ticks_of(sig); q = ticks_per_quarter * 4 / sig.unit;
    }
    if (b == bar && q == beat) return;
    bar_origin = tick_now; // playing: the launch's tick, a bar line of the signature before; stopped: where Play starts
    bar = std::max(b, 1u); beat = std::max(q, 1u);
}

void EngineHost::follow_tempo() {
    follow_signature();
    unsigned own = pattern_tempo[lead % pattern_count];
    // MIDI clock in leads; then the song's tempo lane while the song plays (roadmap P5); then BPM per pattern.
    uint16_t now = uint16_t(ext_on && ext_tempo ? ext_tempo : song_mode && lane_tempo ? lane_tempo : !song_mode && pattern_lane ? pattern_lane
                            : seq_tempo && own ? own : global_tempo);
    if (now == tempo) return;
    tempo = now;
    for (auto& s : slots) s.sampler.set_tempo(tempo);
    tempo_shown.store(tempo, std::memory_order_relaxed);
}

// Roadmap P5: while the song plays, the tempo its lane has where it is now (a ramp worked out a tick at a time).
void EngineHost::follow_lane() {
    if (song_mode && !song.tempo.empty()) {
        double at = double(song_bar_now) + double(tick_now % std::max(bar, 1u)) / std::max(bar, 1u);
        lane_tempo = uint16_t(std::clamp<long>(std::lround(song.tempo.at(at, global_tempo)), 300, 3000));
    } else {
        lane_tempo = 0;
    }
    follow_tempo();
}

// The leading pattern's own tempo changes (Pattern::tempos), where it plays now, under BPM per pattern. Melodee's
// patterns have none: its tempo stays as follow_tempo() has it.
void EngineHost::follow_pattern_tempo() {
    unsigned now = 0;
    if (seq_tempo && !song_mode)
        for (unsigned t = 0; t < track_count; ++t) {
            const auto& slot = slots[t];
            if (slot.silent || slot.pattern != lead || !patterns[t][slot.pattern]) continue;
            const auto& pattern = *patterns[t][slot.pattern];
            if (pattern.tempos.empty()) continue;
            now = pattern_tempo_at(pattern, (tick_now - slot.start) % std::max<uint32_t>(pattern.length, 1));
            break;
        }
    if (now == pattern_lane) return;
    pattern_lane = uint16_t(now);
    follow_tempo();
}

void EngineHost::retire(Pattern* pattern) {
    if (!pattern || retired_patterns.push(pattern)) return;
    for (auto& q : limbo) if (!q) { q = pattern; return; } // tried again each block
    // No room anywhere: it is leaked rather than freed here.
}

// The commands due `offset` frames into this block of `frames`, in the order sent. A timed note (send_at) waits
// for its frame, and whatever came after it waits behind it, so nothing overtakes it. Inside a block only notes
// and values are applied (mid_block); anything else waits for the next block's start, where all of it always was.
// Returns the offset the next command waits for, or `frames`.
unsigned EngineHost::take_commands(unsigned offset, unsigned frames) {
    for (unsigned n = 0; n < 4096; ++n) {
        if (park_wanted) return frames; // a Park taken: what came after it waits for the loader's project
        if (!has_waiting) {
            if (!queue.pop(waiting)) return frames;
            if (handed_waits && waiting.type == Command::Type::NoteOn && drop_handed(waiting)) continue; // played already (hand_note())
            has_waiting = true;
            hand_early = waiting.timed && hand_midi(waiting, offset);
        }
        if (waiting.timed) {
            int32_t due = int32_t(waiting.at - uint32_t(frame_now));
            if (due > timed_reach) due = 0; // the audio clock off (just after an overrun): at once, as before
            if (due > int32_t(offset)) return unsigned(std::min<int32_t>(due, int32_t(frames)));
            // On its frame, or it came after it (the MIDI thread woke late): at once, and counted.
            uint32_t late = uint32_t(int32_t(offset) - due);
            if (!late) timed_on_time.fetch_add(1, std::memory_order_relaxed);
            else {
                timed_late.fetch_add(1, std::memory_order_relaxed);
                if (late > timed_worst.load(std::memory_order_relaxed)) timed_worst.store(late, std::memory_order_relaxed);
            }
        } else if (offset && !mid_block(waiting)) {
            return frames;
        }
        has_waiting = false;
        block_at = offset; // MIDI out of what it plays goes at this frame
        from_hand = by_hand(waiting);
        apply(waiting);
        from_hand = hand_early = false;
    }
    return frames;
}

bool EngineHost::hand_note(unsigned track, uint16_t key, int16_t velocity) {
    if (track >= track_count || velocity <= 0 || handed_plays >= hand_slots || handed_waits >= hand_slots) return false;
    const Handed h {uint8_t(track), key, velocity, blocks_seen.load(std::memory_order_relaxed)};
    handed_play[handed_plays++] = h;
    handed_wait[handed_waits++] = h; // its NoteOn may come before this block is rendered
    handed_total.fetch_add(1, std::memory_order_relaxed);
    return true;
}

// The handed notes, as apply() plays a pad's NoteOn (its MIDI out too), at the block's start; and those whose NoteOn
// never came (the MIDI thread gave the press another job after all) forgotten after a while.
void EngineHost::play_handed() {
    for (unsigned n = 0; n < handed_plays; ++n) {
        const auto& h = handed_play[n];
        block_at = 0;
        from_hand = true;
        apply(Command {Command::Type::NoteOn, h.track, 0, h.key, h.velocity});
        from_hand = false;
    }
    handed_plays = 0;
    const uint64_t now = blocks_seen.load(std::memory_order_relaxed);
    unsigned kept = 0;
    for (unsigned n = 0; n < handed_waits; ++n)
        if (now - handed_wait[n].block < 64) handed_wait[kept++] = handed_wait[n]; // ~0.2 s
    handed_waits = kept;
}

bool EngineHost::drop_handed(const Command& c) {
    for (unsigned n = 0; n < handed_waits; ++n) {
        if (handed_wait[n].track != c.track || handed_wait[n].key != c.index) continue;
        for (unsigned k = n + 1; k < handed_waits; ++k) handed_wait[k - 1] = handed_wait[k];
        --handed_waits;
        handed_dropped.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

// A note played by hand, timed a block after it was played (send_at()) so its sound keeps its spacing to the frame:
// its MIDI out as soon as it is taken instead, in the first block rendered after it came, not the one its frame
// falls in; apply() then leaves the MIDI out (`hand_early`). True for a note (whatever went out), false for the rest.
bool EngineHost::hand_midi(const Command& c, unsigned offset) {
    using Type = Command::Type;
    if (c.type != Type::NoteOn && c.type != Type::NoteOff && c.type != Type::PadNote) return false;
    int32_t due = int32_t(c.at - uint32_t(frame_now)); // its frame, as take_commands() reads it
    if (due > timed_reach || due < int32_t(offset)) due = int32_t(offset);
    const uint64_t at = frame_now + uint64_t(due);
    const unsigned t = c.track % track_count;
    const auto& slot = slots[t];
    if (into_fx(slot, c.type == Type::PadNote ? int(sampler_first_note + c.index) : int(c.index))) return false; // its MIDI FX say what goes out, and when
    const bool deep = slot.freeze && slot.freeze->deep; // freeze plan F2d: a deep-frozen track's pads play nothing
    from_hand = true;
    if (c.type == Type::NoteOn) { if (c.pattern != 1 && !deep) midi_note(t, c.index & 0xff, c.value, at, -1); }
    else if (c.type == Type::NoteOff) { if (c.pattern != 1 && !slot.hand_ended.test(c.index & 0xff)) midi_note_off(t, c.index & 0xff, at); }
    else if (!deep) midi_note(t, int(sampler_first_note + c.index), c.value, at, -1);
    from_hand = false;
    return true;
}

// Played by hand: a pad or key (or MIDI in playing one) and its release, its pressure, the fader's mod wheel, a knob on
// a MIDI track's page, a controller MIDI in echoes on a MIDI track. Their MIDI out goes at once, not when the frame is
// heard (docs/MIDI_TRACKS.md "Timing").
bool EngineHost::by_hand(const Command& c) {
    switch (c.type) {
    case Command::Type::NoteOn: case Command::Type::NoteOff: case Command::Type::PadNote: case Command::Type::Pressure:
    case Command::Type::Wheel: case Command::Type::Param: case Command::Type::MidiEcho:
        return true;
    default:
        return false;
    }
}

bool EngineHost::mid_block(const Command& c) {
    using Type = Command::Type;
    switch (c.type) {
    case Type::NoteFx: return c.pattern < note_fx_bypass; // a parameter
    case Type::NoteOn: case Type::NoteOff: case Type::PadNote: case Type::ArpKey: case Type::RepeatKey: case Type::Pressure: case Type::Audition:
    case Type::Param: case Type::Wheel: case Type::Bend: case Type::Control: case Type::Mod: case Type::Level: case Type::Pan: case Type::FxParam:
    case Type::PadFxParam: case Type::PatternData: case Type::Recorded:
        return true;
    default:
        return false;
    }
}

// Where `track` was when `frame` was rendered: the tick at or before it, or the next when that is nearer, counted
// back from position_of() through the ticks of this run (a jump, Play or Locate, starts a new run).
bool EngineHost::place_at(unsigned track, uint64_t frame, int& position, uint32_t& ticks) const {
    auto entry = [&](uint32_t n) { return tick_ring[n % tick_ring_size].load(std::memory_order_relaxed); };
    const uint32_t f = uint32_t(frame);
    for (unsigned attempt = 0;; ++attempt) {
        uint32_t head = tick_head.load(std::memory_order_acquire);
        int now = position_of(track);
        if (!head || now < 0 || !playing()) return false;
        uint32_t i = head - 1, reach = std::min(head, tick_ring_size - 512); // clear of what the writer may overwrite (a catch-up plays a sixteenth at once)
        uint64_t e = entry(i);
        int back = 0;
        while (int32_t(uint32_t(e) - f) > 0 && uint32_t(back) + 1 < reach) {
            uint64_t before = entry(i - 1);
            if (uint32_t(before >> 32) + 1 != uint32_t(e >> 32)) break; // the run starts here
            --i; e = before; ++back;
        }
        bool next = false; // past that tick: the next one, when it is nearer
        if (int32_t(f - uint32_t(e)) > 0) {
            float span = i == head - 1 ? tick_frames.load(std::memory_order_relaxed) : float(uint32_t(entry(i + 1)) - uint32_t(e));
            next = float(f - uint32_t(e)) * 2 > span;
        }
        if (tick_head.load(std::memory_order_acquire) != head && attempt < 3) continue; // a tick came meanwhile
        Speed sp = speed_of(speeds_now[track % track_count].load(std::memory_order_relaxed)); // a track at a speed: ticks as written
        const int moved = int(std::lround(double(back - (next ? 1 : 0)) * sp.num / sp.den));
        // A track played backward was further on as written that long ago (shuffled, its step's place: near enough).
        const bool reverse = direction_of(directions_now[track % track_count].load(std::memory_order_relaxed)) == PlayDirection::Reverse;
        position = reverse ? now + moved : now - moved;
        ticks = uint32_t(e >> 32) + (next ? 2 : 1); // as ticks() reads just after that tick played
        return true;
    }
}

bool EngineHost::heard_place(unsigned track, uint64_t ns, int& position, uint32_t& ticks) const {
    if (!ns || !clock.known()) return false;
    uint64_t heard = clock.heard_frame(int64_t(ns)), late = compensation(); // roadmap P4: heard that much after it rendered
    return place_at(track, heard > late ? heard - late : 0, position, ticks);
}

// A note Seq Record wrote just ahead of the playhead was heard as it was played: once, not twice.
bool EngineHost::skipped(Slot& slot, unsigned key, uint32_t tick) {
    for (auto& s : slot.skips) {
        if (s.key < 0) continue;
        if (tick_now > s.until) { s.key = -1; continue; }
        if (s.key == int(key) && s.tick == tick && s.pattern == slot.pattern) { s.key = -1; return true; }
    }
    return false;
}

// Everything of one track but its patterns: engine and sound, kit, mix, its
// chain and its pads' chains, the arp. Effects take their delay memory from
// the pool made at start, so this allocates nothing (audio thread for TrackLoad).
void EngineHost::load_track(unsigned t, const Track& track) {
    auto& slot = slots[t % track_count];
    midi_all_off(t, frame_now); // what this track sent ends before it changes
    slot.plugin_entry = track.plugin;
    speeds_now[t % track_count].store(uint8_t(track.speed < speed_count ? track.speed : speed_normal), std::memory_order_relaxed);
    directions_now[t % track_count].store(uint8_t(direction_of(track.direction)), std::memory_order_relaxed);
    select_engine(slot, track.engine);
    const auto& info = engine_info(track.engine);
    slot.note_fx->set(track.note_fx);
    slot.note_fx->silence(); // two effects of one kind that changed places look like new values to it
    give_runners(slot);
    slot.drums = drum_pads(track);
    slot.base = track.params;
    if (slot.engine) for (unsigned r = 0; r < mod_routes; ++r) slot.engine->set_mod(r, track.mods[r]);
    for (unsigned pad = 0; pad < sampler_pads; ++pad) slot.sampler.set_pad(pad, track.pads[pad]);
    slot.sampler.set_trims(track.zone_trims);
    slot.sampler.set_pad_mutes(track.pad_mutes);
    slot.pad_mutes = track.pad_mutes; slot.pad_mutes_moved = false; // issue 32
    if (slot.engine) for (unsigned p = 0; p < info.param_count; ++p) slot.engine->set_param(int(p), track.params[p]);
    apply({Command::Type::Level, uint8_t(t), 0, 0, track.mix.level});
    apply({Command::Type::Pan, uint8_t(t), 0, 0, track.mix.pan});
    strips[t].set(track.strip);
    strips[t].reset(); // as loaded, not glided to from the last project's
    strip_set_by[t] = track.strip; slot.strip_moved = false;
    apply({Command::Type::TrackOut, uint8_t(t), 0, 0, track.mix.out});
    slot.out_was = slot.out; // loaded: no crossing over
    for (unsigned b = 0; b < bus_count; ++b) { slot.sends[b] = track.mix.sends[b] / 100.0f; slot.mix_sends[b] = track.mix.sends[b]; }
    set_track_mute(t, track.mix.mute); slot.solo = track.mix.solo;
    slot.set_pattern(track.pattern);
    slot.before = follow_nothing; slot.heard = false;
    slot.off = track.off; slot.off_queued = false; // sequence links: silent from the next Play
    patterns_now[t].store(slot.pattern, std::memory_order_relaxed);
    for (unsigned k = 0; k < max_slots; ++k) {
        const auto& s = track.fx.slots[k];
        fx[t][k].set_kind(EffectKind(s.kind), pool, false); // worked out once, with its values
        fx[t][k].set_params(s.params);
        fx[t][k].set_bypass(s.bypass);
        fx_key[t][k] = s.key < fx_key_count ? s.key : 0;
        slot.fx_base[k] = s.params;
    }
    slot.fx_moved = false;
    auto& kinds = pad_fx_kinds[t % track_count];
    for (unsigned pad = 0; pad < sampler_pads; ++pad) {
        const auto& chain = track.pad_fx.at[pad];
        for (unsigned k = 0; k < pad_slots; ++k) {
            const auto& s = chain.slots[k];
            unsigned bit = pad * pad_slots + k;
            if (!s.kind && !kinds.test(bit)) continue; // most pads have none, before and after: their effect not read
            auto& effect = (*pad_fx)[t][pad][k];
            effect.set_kind(EffectKind(s.kind), pool, false);
            effect.set_params(s.params);
            effect.set_bypass(s.bypass);
            kinds.set(bit, effect.kind() != EffectKind::None);
        }
    }
    auto& a = slot.arp;
    a.clear(); a.sounding = -1; slot.arp_late.key = -1; slot.arp_played = slot.arp_from = -1;
    a.on = track.arp; a.mode = ArpMode(track.arp_mode % unsigned(ArpMode::Count)); a.rate = track.arp_rate % arp_rates;
    a.octaves = track.engine == EngineKind::Sampler ? 1 : std::clamp<unsigned>(track.arp_octaves, 1, 4); a.gate = std::clamp<unsigned>(track.arp_gate, 5, 100);
    slot.repeat.clear(); slot.repeat_late = -1; slot.sampler.release_layers();
    slot.repeat.on = track.repeat; slot.repeat.rate = track.repeat_rate % arp_rates;
    if (slot.kind == EngineKind::Midi) midi_program(t, frame_now); // the device gets the track's sound as it loads
    follow_note_fx(t % track_count);
}

void EngineHost::select_engine(Slot& slot, EngineKind kind) {
    drop_notes(unsigned(&slot - slots.data())); // on the old engine
    slot.hand_down.reset(); slot.hand_ended.reset();
    if (slot.engine) slot.engine->silence();
    slot.kind = kind;
    slot.engine = kind == EngineKind::Sampler || kind == EngineKind::Keygroup ? static_cast<Engine*>(&slot.sampler)
                : kind == EngineKind::Midi ? static_cast<Engine*>(&slot.midi)
                : kind == EngineKind::Plugin ? static_cast<Engine*>(&slot.plugin)
                : kind == EngineKind::Audio ? static_cast<Engine*>(&slot.audio) : nullptr;
    slot.plugin.attach(kind == EngineKind::Plugin ? runner_of(slot.plugin_entry) : nullptr);
    if (kind != EngineKind::Plugin) slot.plugin.release_macros();
    slot.sampler.set_samples(&samples);
    slot.sampler.set_chops(&chops.at); // slice hits (issue 24)
    slot.sampler.set_keyed(kind == EngineKind::Keygroup); // its notes MIDI notes on pad 1
    slot.arp.top = kind == EngineKind::Sampler ? int(sampler_last_key) : 127; // a kit's notes run past 127
    for (auto& off : slot.offs) off.key = -1;
    slot.held = {};
    slot.midi.audio = midi_track::AudioNone; // the shell says again what it plays (roadmap P4, M5)
    slot.program_sent = -1;
}

bool EngineHost::loop_strip_command(const Command& c) {
    using Type = Command::Type;
    if (c.track < track_count || c.track >= track_count + loop_tracks) return false;
    auto& strip = loop_strips[c.track - track_count];
    switch (c.type) {
    case Type::Level: strip.gain = level_gain(c.value); return true;
    case Type::Pan: {
        float angle = (std::clamp<int>(c.value, -50, 50) + 50) / 100.0f * dsp::pi / 2;
        strip.pan_left = std::cos(angle); strip.pan_right = std::sin(angle);
        return true;
    }
    case Type::Send: strip.send = c.value / 100.0f; return true;
    case Type::Mute: strip.mute = c.value != 0; return true;
    case Type::Solo: strip.solo = c.value != 0; return true;
    case Type::SendBus: strip.bus = uint8_t(c.value % bus_count); return true;
    default: return false;
    }
}

void EngineHost::apply(const Command& c) {
    using Type = Command::Type;
    if (loop_strip_command(c)) return;
    auto& slot = slots[c.track % track_count];
    switch (c.type) {
    case Type::Looper: loops.ask(looper::Do(c.index), c.track, c.value, c.position); break;
    case Type::TrackPlugin:
        if (c.track >= track_count) break;
        slot.plugin_entry = uint8_t(c.value);
        slot.plugin.attach(slot.kind == EngineKind::Plugin ? runner_of(slot.plugin_entry) : nullptr);
        break;
    case Type::NoteOn:
        if (slot.freeze && slot.freeze->deep) break; // freeze plan F2d: a deep-frozen track's pads play nothing
        if (slot.freeze) { wake(slot); slot.hand.set(c.index & 0xff); } // freeze plan F2b: a hand wakes a frozen track's engine
        slot.hand_ended.reset(c.index & 0xff);
        if (into_fx(slot, c.index)) {
            if (!is_kit(slot) && c.index > 127) break;
            NoteEvent note = fx_note(slot, c.index);
            note.velocity = uint8_t(std::clamp<int>(c.value, 1, 127)); note.accent = 1;
            note.midi = c.pattern != 1 && !hand_early; note.hand = from_hand;
            if (is_kit(slot)) { press_pad(slot, note); break; }
            auto& id = slot.hand_ids[c.index];
            if (id) end_note(slot, id, int32_t(block_at), true); // pressed again before its release
            id = start_note(slot, note);
            break;
        }
        slot.hand_down.set(c.index & 0xff);
        if (slot.engine && (c.index <= 127 || slot.kind == EngineKind::Sampler)) engine_note_on(slot, c.index, c.value); // none: nothing to call
        if (c.pattern != 1 && !hand_early) midi_note(c.track % track_count, c.index & 0xff, c.value, frame_now + block_at, -1); // a pad's note (not one from MIDI in)
        break;
    case Type::NoteOff:
        slot.hand.reset(c.index & 0xff);
        slot.hand_down.reset(c.index & 0xff);
        if (into_fx(slot, c.index)) {
            slot.hand_ended.reset(c.index & 0xff);
            if (is_kit(slot)) { if (!release_pad(slot, c.index)) engine_note_off(slot, c.index); break; } // begun without the chain
            if (c.index > 127) break;
            if (slot.hand_ids[c.index]) end_note(slot, slot.hand_ids[c.index], int32_t(block_at), true);
            slot.hand_ids[c.index] = 0;
            break;
        }
        if (slot.hand_ended.test(c.index & 0xff)) { slot.hand_ended.reset(c.index & 0xff); break; }
        if (slot.engine && (c.index <= 127 || slot.kind == EngineKind::Sampler)) engine_note_off(slot, c.index);
        if (c.pattern != 1 && !hand_early) midi_note_off(c.track % track_count, c.index & 0xff, frame_now + block_at);
        break;
    case Type::AllNotesOff:
        midi_all_off(c.track, frame_now);
        for (unsigned t = 0; t < track_count; ++t)
            if ((c.track == 255 || t == c.track) && slots[t].engine) {
                drop_notes(t);
                slots[t].hand_down.reset();
                slots[t].engine->all_notes_off();
                for (auto& off : slots[t].offs) off.key = -1;
                slots[t].held = {};
            }
        break;
    case Type::Engine: midi_all_off(c.track, frame_now); select_engine(slot, EngineKind(c.index)); follow_note_fx(c.track % track_count); break;
    case Type::Sound:
        if (slot.kind == EngineKind::Midi) midi_all_off(c.track, frame_now); // its port or channel may change
        if (slot.engine) {
            std::array<int16_t, max_params> values;
            const auto& info = engine_info(slot.kind);
            sound_values(info, c.index, values);
            for (unsigned p = 0; p < info.param_count; ++p) slot.engine->set_param(int(p), values[p]);
            slot.base = values;
        }
        break;
    case Type::Param:
        // A MIDI track's port or channel: what went out on the old one ends there.
        if (slot.kind == EngineKind::Midi && c.index < midi_track::routing_params && slot.base[c.index] != c.value) midi_all_off(c.track, frame_now);
        if (c.index < max_params) slot.base[c.index] = c.value;
        engine_param(slot, c.index, c.value);
        if (mods_on) mod_note(c.track % track_count, c.index, 0, c.value, true); // roadmap P4
        if (slot.kind == EngineKind::Midi) midi_param(c.track % track_count, c.index, c.value, frame_now);
        break;
    case Type::Mod:
        if (c.index < mod_routes) {
            EngineCall call;
            call.op = EngineCall::Op::Mod; call.a = c.index; call.b = c.route.source; call.c = c.route.destination; call.d = c.route.amount;
            if (!keep_call(slot, call)) make_call(c.track % track_count, slot, call);
        }
        break;
    case Type::MidiAudio: slot.midi.audio = std::clamp<int>(c.value, 0, midi_track::AudioCount - 1); break; // roadmap P4 (M5)
    case Type::MidiEcho: // roadmap P4 (M3): what came in, on the MIDI track's own port and channel
        if (slot.kind == EngineKind::Midi) {
            MidiOutEvent e {MidiOutEvent::Kind::Control, uint8_t(std::clamp<int>(slot.base[midi_track::Channel], 1, 16)), uint8_t(c.position & 0x7f),
                            uint8_t(c.value & 0x7f), 0, frame_now + block_at};
            if (c.index == 0xa0) e.kind = MidiOutEvent::Kind::PolyPressure;
            else if (c.index == 0xd0) { e.kind = MidiOutEvent::Kind::ChannelPressure; e.b = e.a; }
            else if (c.index == 0xc0) e.kind = MidiOutEvent::Kind::Program;
            else if (c.index != 0xb0) break;
            e.dest = midi_track::dest_of(slot.base[midi_track::Port]); e.track = c.track % track_count;
            emit(e);
            if (c.index == 0xb0) note_control(slot, 0xb0, e.a, e.b);
            else if (c.index == 0xd0) note_control(slot, 0xd0, e.b, 0);
        }
        break;
    case Type::Modulator: // roadmap P4
        if (c.track < modulator_count) { Modulator m = mod_runs[c.track].m; unpack_modulator(c, m); set_modulator(c.track, m, true); }
        break;
    case Type::FxKey: // roadmap P4
        if (c.track < mix_chain_count && c.index < max_slots) fx_key[c.track][c.index] = uint8_t(c.value >= 0 && c.value < int(fx_key_count) ? c.value : 0);
        break;
    case Type::FxKind:
        if (c.track < mix_chain_count && c.index < max_slots) {
            fx_key[c.track][c.index] = 0; // a new kind hears itself until told otherwise
            fx[c.track][c.index].set_kind(EffectKind(c.value), pool);
            if (c.track < track_count) { // the track's own values start at the kind's initial ones
                const auto& info = effect_info(EffectKind(c.value));
                for (unsigned q = 0; q < effect_params; ++q) slots[c.track].fx_base[c.index][q] = info.params[q].label ? info.params[q].initial : 0;
            }
        }
        break;
    case Type::FxParam:
        if (c.track < mix_chain_count && c.index < max_slots) {
            fx[c.track][c.index].set_param(c.pattern, c.value);
            if (c.track < track_count && c.pattern < effect_params) slots[c.track].fx_base[c.index][c.pattern] = c.value;
            if (c.track == master_chain && c.pattern < effect_params) master_base[c.index][c.pattern] = c.value; // roadmap P4
            if (mods_on && c.track < track_count) mod_note(c.track, motion_fx_param(c.index, c.pattern), 0, c.value, true);
            if (mods_on && c.track == master_chain) mod_note_any(motion_master_fx(c.index, c.pattern), c.value, true);
        }
        break;
    case Type::FxBypass: if (c.track < mix_chain_count && c.index < max_slots) fx[c.track][c.index].set_bypass(c.value != 0); break;
    case Type::PadFxKind: case Type::PadFxParam: case Type::PadFxBypass: {
        unsigned slot = c.index & 0xff, param = c.index >> 8;
        if (c.track >= track_count || c.pattern >= sampler_pads || slot >= pad_slots) break;
        auto& effect = (*pad_fx)[c.track][c.pattern][slot];
        if (c.type == Type::PadFxKind) {
            effect.set_kind(EffectKind(c.value), pool);
            pad_fx_kinds[c.track].set(c.pattern * pad_slots + slot, effect.kind() != EffectKind::None);
        }
        else if (c.type == Type::PadFxParam) {
            EngineCall call; // inside the sampler's render: at its frame
            call.op = EngineCall::Op::PadFxParam; call.a = c.pattern; call.b = int32_t(slot); call.c = int32_t(param); call.d = c.value;
            if (!keep_call(slots[c.track], call)) effect.set_param(param, c.value);
        }
        else effect.set_bypass(c.value != 0);
        break;
    }
    case Type::SendBus: break; // a track sends into every bus (Send's index), so none is picked
    case Type::Return:
        if (c.index < bus_count) { returns_base[c.index] = int16_t(std::clamp<int>(c.value, 0, 100)); returns[c.index] = returns_base[c.index] / 100.0f; }
        if (mods_on && c.index < bus_count) mod_note_any(motion_return(c.index), returns_base[c.index], true);
        break;
    case Type::Pad:
        slot.sampler.set_pad(c.index, c.pad);
        if (mods_on) for (unsigned p = 0; p < pad_param_count; ++p) mod_note(c.track % track_count, motion_pad_param(PadParam(p)), c.index, pad_param_value(c.pad, PadParam(p)), true);
        break;
    case Type::ZoneTrim: // round 3 "instrument C"
        slot.sampler.set_trim(c.index, c.position, c.micros, int(c.pattern) - 128, c.value);
        break;
    case Type::KeyedRoot: slot.sampler.set_keyed_root(c.value); break;
    case Type::PadMute: { // Mute Notes (issue 27): what the pad plays rings on
        const unsigned t = c.track % track_count;
        bool waits = mute_waits(c.position), changed = false; // issue 40: on the next step of Rec quantize's Q
        for (unsigned pad = 0; pad < sampler_pads; ++pad) {
            if (c.index != 0xffff && pad != c.index) continue;
            const uint64_t bit = uint64_t(1) << (pad % 64);
            auto& set = pad_wait_set[t][pad / 64];
            auto& on = pad_wait_on[t][pad / 64];
            if (waits) {
                on = c.value ? on | bit : on & ~bit;
                const bool now = (slot.pad_mutes[pad / 64] & bit) != 0;
                set = (c.value != 0) != now ? set | bit : set & ~bit; // pressed back before it: nothing waits
                changed = true;
                continue;
            }
            if (set & bit) { set &= ~bit; changed = true; }
            pad_mute_now(slot, pad, c.value != 0);
        }
        if (waits) wait_for(t, c.position);
        if (changed) publish_mute_waits();
        break;
    }
    case Type::TrackLoad:
        if (c.track_pack) {
            const auto& pack = *c.track_pack;
            auto& target = slots[pack.track % track_count];
            if (target.engine) target.engine->all_notes_off();
            { // freeze plan F2b: a new track plays live (the shell freezes it again)
                unsigned t = pack.track % track_count;
                target.print.cut_all();
                retire_freeze(target.freeze); retire_freeze(target.freeze_leaving); retire_freeze(freeze_next[t]);
                target.freeze = target.freeze_leaving = freeze_next[t] = nullptr;
                target.print_on = false; target.hand.reset(); wake(target);
                target.audio.player.cut_all(); // freeze plan F3: the shell sends an audio track's regions again
                retire_audio(target.audio_pack); retire_audio(target.audio_leaving);
                target.audio_pack = target.audio_leaving = nullptr; target.audio_last = UINT32_MAX;
            }
            load_track(pack.track, pack.value);
            std::swap(patterns[pack.track % track_count], c.track_pack->patterns); // the pack takes the old ones back to be freed
            if (running) fit_kept(pack.track % track_count); // pad-fx C: the punches of the pattern it played end with it
            if (!done_tracks.push(c.track_pack)) {} // the MIDI thread frees it; a full queue only leaks one
        }
        break;
    case Type::Reload:
        if (c.pack) {
            reload(*c.pack, c.value == 1);
            if (!done_packs.push(c.pack)) {} // the MIDI thread frees it; a full queue only leaks one
        }
        break;
    case Type::Park: // a project load on the loader's thread: fade out, then silent and still until resume()
        park_wanted = c.position;
        if (park_over()) park_wanted = 0; // called off already (the loader stopped waiting)
        break;
    case Type::SongPunchSet: if (c.index < song_punches) song.punches[c.index] = c.song_punch; break;
    case Type::SongPunchCount: song.punch_count = uint16_t(std::clamp<int>(c.value, 0, song_punches)); break;
    case Type::SongRecord: song_recording = c.value != 0; break;
    case Type::PunchOn: {
        PendingPunch p {true, c.track, PunchKind((c.index & 0xff) % punch_count), punch_depth_of(c.value),
                        unsigned(c.pattern & 3), unsigned((c.pattern >> 4) & 3) % 3};
        unsigned s = c.position ? (c.position - 1) % live_slots : 0;
        live_punch = true;
        if (punch_from_song) { punch.stop(); punch_from_song = false; } // a punch by hand wins over the song's
        if (running && !(c.pattern & 64)) live[s].pending = p; // quantized: from the snap grid's next line
        else { live[s].pending.waiting = false; start_live(s, p); }
        break;
    }
    case Type::PunchOff:
        for (unsigned s = 0; s < live_slots; ++s) {
            if (c.track != 254 && (c.position ? (c.position - 1) % live_slots : 0) != s) continue;
            live[s].pending.waiting = false; // let go before it began
            live[s].punch.stop();
        }
        live_punch = false;
        for (auto& l : live) live_punch |= l.punch.on() || l.pending.waiting;
        break;
    case Type::PunchDepth:
        for (unsigned s = 0; s < live_slots; ++s) {
            if (c.position && (c.position - 1) % live_slots != s) continue; // 0: every slot (K1 depth)
            live[s].punch.set_depth(punch_depth_of(c.value));
            live[s].pending.depth = punch_depth_of(c.value);
        }
        break;
    case Type::PunchParam: {
        if (c.index >= 16 || c.pattern >= punch_params) break;
        mpc_params[c.index][c.pattern] = c.value;
        auto kind = PunchKind(punch_mpc_first + c.index);
        for (auto& l : live) if (l.punch.kind_now() == kind) l.punch.set_params(mpc_params[c.index].data());
        break;
    }
    case Type::FlexBeat:
        if (c.index == 0) flex_by = -1; // the hand's now, not a lane's
        if (c.index == 2) { flex_mix_by = -1; flex_mix_own = uint8_t(std::clamp<int>(c.value, 0, 100)); }
        if (stock_flex) { // the stock app's: its own rules for when a pad takes over
            switch (c.index) {
            case 0: stock_flex->pick(unsigned(c.value) % flex_shape_pads); break;
            case 1: flex_mode = uint8_t(c.value != 0); stock_flex->set_loop(flex_mode); break;
            case 2: flex_mix = uint8_t(std::clamp<int>(c.value, 0, 100)); stock_flex->set_mix(flex_mix); break;
            case 3: flex_quantize = c.value != 0; stock_flex->set_quantize(flex_quantize); break;
            default: break;
            }
            break;
        }
        switch (c.index) {
        case 0:
            flex_pad = uint8_t(c.value % int(flex_pads));
            flex_waiting = false;
            if (!flex_pad) { flex.stop(); flex_now.store(0, std::memory_order_relaxed); break; }
            if (running && flex_quantize) flex_waiting = true; // on the next sixteenth
            else start_flex();
            break;
        case 1: flex_mode = uint8_t(c.value != 0); break;
        case 2: flex_mix = uint8_t(std::clamp<int>(c.value, 0, 100)); flex.set_depth(flex_mix / 100.0f); break;
        case 3: flex_quantize = c.value != 0; break;
        default: break;
        }
        break;
    case Type::Click:
        click = c.value != 0;
        click_level = std::clamp<int>(c.index, 0, 100) / 100.0f;
        click_sound = c.track < click_sound_count ? c.track : 0;
        if (c.pattern && !stock_click && !count_left && !(click && running)) strike_click(true, 0); // Settings' row, unless it is heard already
        break;
    case Type::Arp: {
        auto& a = slot.arp;
        switch (c.index) {
        case 0:
            a.on = c.value != 0;
            if (!a.on) { a.clear(); if (a.sounding >= 0 && slot.engine) slot.engine->note_off(a.sounding); a.sounding = -1; slot.arp_late.key = -1; }
            break;
        case 1: a.mode = ArpMode(c.value % int(ArpMode::Count)); break;
        case 2: a.rate = unsigned(c.value) % arp_rates; break;
        case 3: a.octaves = unsigned(std::clamp<int>(c.value, 1, 4)); break;
        case 4: a.gate = unsigned(std::clamp<int>(c.value, 5, 100)); break;
        case 5: a.pressure_velocity = c.value != 0; break;
        }
        break;
    }
    case Type::ArpKey:
        if (c.value && slot.freeze && slot.freeze->deep) break; // freeze plan F2d
        if (c.value && slot.freeze) wake(slot);
        if (c.value && !running && slot.arp.on && !slot.arp.count && clock_free(slot)) { arp_ticks = 0; until_arp = 0; } // stopped: the first key plays at once
        if (c.value) slot.arp.press(int(c.index) | int(c.position & 0xff) << 16, c.value); else slot.arp.release(c.index); // position: a 16 Levels cutoff + 1
        if (!slot.arp.count) slot.arp.position = 0;
        break;
    case Type::Repeat: {
        auto& r = slot.repeat;
        switch (c.index) {
        case 0:
            r.on = c.value != 0;
            if (!r.on) {
                for (unsigned n = 0; n < r.count; ++n) slot.sampler.hold_layer(unsigned((r.keys[n] & 0xff) - sampler_first_note), false);
                r.clear(); slot.repeat_late = -1;
            }
            break;
        case 2: r.rate = unsigned(c.value) % arp_rates; break;
        case 5: r.pressure_velocity = c.value != 0; break;
        case 6: repeat_swing = uint8_t(std::clamp<int>(c.value, 50, 75)); break; // the stock app's (use_stock_repeat())
        case 7: repeat_shift = int16_t(std::clamp<int>(c.value, -480, 480)); break;
        }
        break;
    }
    case Type::RepeatKey:
        if (c.value && slot.freeze && slot.freeze->deep) break; // freeze plan F2d
        if (c.value && slot.freeze) wake(slot);
        // Stopped, the first pad held plays at once, as on the MPC, unless another track already repeats on the clock.
        if (c.value && !running && slot.repeat.on && !slot.repeat.count && clock_free(slot)) { arp_ticks = 0; until_arp = 0; }
        if (c.value) slot.repeat.press(int(c.index) | int(c.position & 0xff) << 16, c.value); else slot.repeat.release(c.index);
        if (slot.engine == &slot.sampler) // a kit pad held: its per-hold layer kept from the first repeat until let go
            slot.sampler.hold_layer(unsigned((c.index & 0xff) - sampler_first_note), c.value != 0);
        break;
    case Type::RecordArm: {
        if (take.state() != TakeRecorder::State::Idle) break;
        unsigned source = c.track % unsigned(InputSource::Count);
        source_now.store(source, std::memory_order_relaxed); // a new one starts the ring again (its key)
        bool seq = c.pattern == 255;
        uint32_t length = 0;
        cue_track = -1;
        if (seq) { // the pattern's length; while it plays, from where it comes round
            unsigned t = c.position % track_count;
            length = uint32_t(std::max<uint32_t>(patterns[t][slots[t].pattern]->length, 1) * tick_length() + 0.5);
            if (running && !slots[t].silent && slots[t].engine) cue_track = int(t);
        } else if (c.pattern) {
            length = uint32_t(double(c.pattern) * bar * tick_length() + 0.5);
        }
        // The take counts its own (device) frames: the auto end's quiet, kept at the model rate, scaled to them.
        auto quiet = uint32_t(double(auto_quiet) * dsp::sample_rate() / dsp::model_rate + 0.5);
        take.arm(float(c.value), length, c.index, cue_track >= 0, length ? 0 : quiet, auto_silence_db);
        break;
    }
    case Type::RecordSource: {
        if (take.state() != TakeRecorder::State::Idle) break;
        unsigned source = c.track % unsigned(InputSource::Count), track = c.index % track_count;
        bool post = c.value != 0;
        source_now.store(source, std::memory_order_relaxed);
        source_track.store(track, std::memory_order_relaxed);
        source_post.store(post, std::memory_order_relaxed);
        break; // another source starts the ring again (its key)
    }
    case Type::RecallMix: recall_mix.store(c.value != 0, std::memory_order_relaxed); break;
    case Type::StockPadFxValue:
        if (stock_pad && c.index < 16 && c.pattern < 3) {
            float v;
            std::memcpy(&v, &c.position, sizeof v);
            if (v >= 0 && v <= 1) stock_pad->set_value(c.index, c.pattern, v);
        }
        break;
    case Type::RecordAutoEnd: auto_quiet = c.position; auto_silence_db = float(c.value); break;
    case Type::RecordGain: record_gain = std::pow(10.0f, std::clamp<int>(c.value, -24, 24) / 20.0f); break;
    case Type::RecordNow: take.start_now(); break;
    case Type::RecordStop: take.stop(); cue_track = -1; break;
    case Type::Monitor:
        monitor_track = c.index && c.index <= track_count ? int(c.index) - 1 : -1;
        monitor_on.store(c.value != 0, std::memory_order_relaxed);
        break;
    case Type::InputTaken: source_taken.store(c.value != 0, std::memory_order_relaxed); break;
    case Type::Chop: // issue 24: a sample's chop for slice hits; the one it replaces back to the MIDI thread
        if (c.index < sample_slots) {
            const Slices* old = chops.at[c.index];
            chops.at[c.index] = c.chop;
            if (old && !retired_chops.push(old)) {} // the MIDI thread frees it; a full queue only leaks one
        }
        break;
    case Type::LoopMonitor: loop_monitor.store(uint8_t(std::clamp<int>(c.value, 0, int(Monitor::Count) - 1)), std::memory_order_relaxed); break;
    case Type::KnobFx: knob_command(c); break;
    case Type::Compressor: {
        if (c.index >= 16 && c.index < 28) { // the stock app's Compressor (use_stock_comp())
            const unsigned k = (c.index - 16) / 2;
            if ((c.index & 1) == 0) { stock_comp_low = uint16_t(c.value); break; }
            const uint32_t bits = uint32_t(stock_comp_low) | (uint32_t(uint16_t(c.value)) << 16);
            float v;
            std::memcpy(&v, &bits, 4);
            if (v >= 0 && v <= 1) { stock_comp_values.on = true; stock_comp_values.values[k] = v; stock_comp_apply(); }
            break;
        }
        MasterComp settings = comp_settings;
        switch (c.index) {
        case 0: settings.on = c.value != 0; break;
        case 1: settings.color = c.value != 0; break;
        case 2: settings.attack = uint8_t(c.value); break;
        case 3: settings.release = uint8_t(c.value); break;
        case 4: settings.amount = uint8_t(c.value); break;
        case 5: settings.boost = uint8_t(c.value); break;
        case 6: settings.sidechain = c.value != 0; break;
        case 7: settings.key = uint8_t(std::clamp<int>(c.value, 0, track_count - 1)); break;
        case 8: settings.key_pad = c.value < 0 || c.value >= int(sampler_pads) ? MasterComp::whole_kit : uint8_t(c.value); break;
        default: break;
        }
        comp_settings = settings;
        comp.set(settings);
        break;
    }
    case Type::BounceArm:
        if (running) break; // the shell stops first
        render_out.cue();
        bounce_song = c.value == 1;
        bounce_ticks = bounce_song ? 0 : std::max<uint32_t>(c.position, 1);
        if (bounce_song) { // the song's render: chance, S&H and the kits' random picks start again, the same each render
            random = 0x2545F491u;
            mod_seed = 0x9e3779b9u;
            for (auto& s : slots) s.sampler.reseed();
        }
        break;
    case Type::PadNote:
        slot.hand_ended.reset((sampler_first_note + c.index) & 0xff);
        if (slot.freeze && slot.freeze->deep) break; // freeze plan F2d
        if (note_muted(c.track)) break; // Mute Notes (issue 27): no new note, MIDI out's neither
        if (slot.freeze) wake(slot);
        if (is_kit(slot) && into_fx(slot, int(sampler_first_note + c.index))) {
            NoteEvent note = fx_note(slot, pad_note(int(sampler_first_note + c.index), int(c.pattern) - 64, int(c.position) - 1, int(std::min<uint32_t>(c.micros, 255)) - 1));
            note.velocity = uint8_t(std::clamp<int>(c.value, 1, 127)); note.accent = 1;
            note.midi = !hand_early; note.hand = from_hand;
            press_pad(slot, note);
            break;
        }
        if (slot.engine == &slot.sampler) {
            EngineCall call;
            call.op = EngineCall::Op::PlayPad; call.b = c.value; call.c = int(c.pattern) - 64; call.d = int(c.position) - 1;
            call.a = int(c.index & 0xffff) | int(std::min<uint32_t>(c.micros, 255)) << 16; // the pad, a slice + 1 above it (issue 24)
            if (!keep_call(slot, call)) make_call(c.track % track_count, slot, call);
        }
        if (!hand_early) midi_note(c.track % track_count, int(sampler_first_note + c.index), c.value, frame_now + block_at, -1); // 16 Levels: the pad's note
        break;
    case Type::MidiTrack:
        if (!is_midi(c.track)) midi_all_off(c.track, frame_now); // what went out on the old channel ends there (a MIDI track keeps its own)
        out_channel[c.track % track_count] = uint8_t(std::min<unsigned>(c.index, 16));
        out_mode[c.track % track_count] = uint8_t(c.value);
        break;
    case Type::MidiSync:
        if (c.index == 0) sync_clock = c.value != 0;
        else if (c.index == 1) sync_mtc = c.value != 0;
        else if (c.index == 2) { sync_cv = c.value != 0; if (!sync_cv) emit({MidiOutEvent::Kind::CvLow, 1, 0, 0, 0, frame_now}); }
        else if (c.index == 3) sync_ppqn = unsigned(std::max<int>(c.value, 1));
        sync.set(sync_clock, sync_mtc, sync_cv, sync_ppqn);
        break;
    case Type::ExtSync:
        if (c.index == 0) {
            ext_on = c.value != 0;
            if (!ext_on) { ext_gate = false; ext_tempo = 0; ext_head = ext_tail = 0; }
            follow_tempo();
        } else if (c.index == 1) {
            if (ext_gate && (ext_head + 1) % ext_ring.size() != ext_tail) { ext_ring[ext_head] = c.position; ext_head = (ext_head + 1) % ext_ring.size(); }
        } else if (c.index == 2) {
            ext_tempo = uint16_t(std::clamp<int>(c.value, 300, 3000));
            follow_tempo();
        } else if (c.index == 3) {
            ext_gate = ext_on; ext_clocks = 0; ext_base = tick_now; ext_head = ext_tail = 0;
            sync.allow(0);
        } else if (c.index == 4) {
            ext_gate = false; ext_head = ext_tail = 0;
        }
        sync.set_external(ext_gate);
        ext_now.store(ext_gate, std::memory_order_relaxed);
        break;
    case Type::MtcIn: {
        if (c.index == 0) { mtc_off(); break; }
        if (!running) break;
        // Where the master is at this block's first frame: it was at `micros` when frame `position` was heard.
        int32_t ago = int32_t(uint32_t(frame_now) - c.position);
        double master = c.micros / 1e6 + ago / clock.frames_a_second();
        double error = master - mtc_at;
        if (c.index == 1 && !(mtc_on && std::fabs(error) < 0.02)) { mtc_place(master); break; } // the same place: no jump
        if (!mtc_on) break;
        if (std::fabs(error) > 0.1) { // a stray sample, or the song fell far behind (an overload): placed again
            if (++mtc_misses >= 4) mtc_place(master);
            break;
        }
        mtc_misses = 0;
        mtc_error += 0.1 * (error - mtc_error);                 // jitter averaged over about ten quarter frames
        speed = 1 + std::clamp(mtc_error * 2, -0.005, 0.005);  // a millisecond behind: 0.2 % faster until caught up
        mtc_error_now.store(int(mtc_error * 1e6), std::memory_order_relaxed);
        mtc_ppm.store(int(std::lround((speed - 1) * 1e6)), std::memory_order_relaxed);
        break;
    }
    case Type::Audition:
        if (slot.freeze && slot.freeze->deep) break; // freeze plan F2d
        if (slot.freeze) wake(slot);
        if (slot.engine == &slot.sampler) {
            EngineCall call;
            call.op = EngineCall::Op::Audition; call.a = c.pad.sample; call.b = int32_t(c.pad.start); call.c = int32_t(c.pad.end);
            call.d = (c.value & 0xff) | int(c.index & 0xff) << 8 | int(c.pad.reverse) << 16; // velocity; the kit pad + 1 whose speed it takes (0: none); backwards
            call.x = volume_gain(c.pad.level); // its level: the browser's preview level, else 100 (as the file is)
            if (!keep_call(slot, call)) make_call(c.track % track_count, slot, call);
        }
        break;
    case Type::AuditionLevel: // the browser's preview level moved: the audition sounding now glides there
        if (slot.engine == &slot.sampler) slot.sampler.audition_level(volume_gain(std::clamp<int>(c.value, 0, 127)));
        break;
    case Type::Pressure: {
        if (!slot.engine) break;
        press_key(c.track % track_count, slot, c.index, c.value, frame_now + block_at);
        float value = std::clamp<int>(c.value, 0, 127) / 127.0f;
        // The arp's notes follow the pressure of the key they came from, while it is held.
        if (slot.repeat.on) slot.repeat.press_harder(c.index, value); // Note Repeat plays the key itself: its pressure is above
        if (slot.arp.on) {
            slot.arp.press_harder(c.index, value);
            if (slot.arp_from >= 0 && arp_named(slot.arp_from) == int(c.index) && slot.arp_played >= 0 && slot.arp_played != int(c.index))
            {
                if (into_fx(slot, slot.arp_played)) press_note(slot, slot.arp_id, slot.arp_played & 0xff, int(std::lround(value * 127)), false); // heard, not sent
                else engine_pressure(slot, slot.arp_played, value);
            }
        }
        break;
    }
    case Type::Wheel:
        slot.wheel = std::clamp(c.value / 1000.0f, 0.0f, 1.0f);
        engine_wheel(slot, slot.wheel);
        if (slot.kind == EngineKind::Midi) { // roadmap P4 (M2): the fader's or MIDI in's mod wheel as CC 1
            MidiOutEvent e {MidiOutEvent::Kind::Control, uint8_t(std::clamp<int>(slot.base[midi_track::Channel], 1, 16)), 1,
                            uint8_t(std::lround(slot.wheel * 127)), 0, frame_now + block_at};
            e.dest = midi_track::dest_of(slot.base[midi_track::Port]); e.track = c.track % track_count;
            emit(e);
        }
        break;
    case Type::Bend: // the fader's or MIDI in's pitch bend on a PLUGIN track or a kit (a MIDI track's goes out as its BEND)
        slot.bend = std::clamp(c.value / 8192.0f, -1.0f, 1.0f);
        engine_bend(slot, slot.bend);
        break;
    case Type::Control: { // MIDI in's controllers on a PLUGIN track or a kit: the sustain pedal and the rest
        EngineCall call;
        call.op = EngineCall::Op::Control; call.a = c.index & 0x7f; call.b = std::clamp<int>(c.value, 0, 127);
        if (!keep_call(slot, call)) make_call(c.track % track_count, slot, call);
        note_control(slot, 0xb0, call.a, call.b);
        break;
    }
    case Type::Level: slot.mix_level = c.value; set_level(slot, c.value); if (mods_on) mod_note(c.track % track_count, motion_level, 0, c.value, true); break; // roadmap P4: kept, Motion borrows it
    case Type::Pan: slot.mix_pan = c.value; set_pan(slot, c.value); if (mods_on) mod_note(c.track % track_count, motion_pan, 0, c.value, true); break;
    case Type::SubMix: { // the mixer: one value of a submix
        if (c.track >= sub_count) break;
        auto& sub = submixes[c.track];
        if (c.index == Command::SubLevel) { sub.level = int16_t(std::clamp<int>(c.value, 0, 127)); sub.gain = level_gain(sub.level); }
        else if (c.index == Command::SubPan) {
            sub.pan = int16_t(std::clamp<int>(c.value, -50, 50));
            pan_sides(sub.pan, sub.pan_left, sub.pan_right);
        } else if (c.index == Command::SubMute) sub.mute = c.value != 0;
        else if (c.index == Command::SubSolo) { sub.solo = c.value != 0; midi_silenced(); }
        else if (c.index >= Command::SubSend0 && c.index < Command::SubSend0 + bus_count)
            sub.sends[c.index - Command::SubSend0] = std::clamp<int>(c.value, 0, 100) / 100.0f;
        break;
    }
    case Type::BusMute: if (c.index < bus_count) bus_mute[c.index] = c.value != 0; break; // eased with the return
    case Type::InputWet: input_wet = c.value != 0; break;
    case Type::TrackOut: // the mixer: where a track plays; the next block crosses over from where it played (render())
        if (c.track < track_count) slot.out = c.value > 0 && c.value <= int(sub_count) ? uint8_t(c.value) : out_master;
        break;
    case Type::StripValue: // the mixer: one value of a channel's strip, glided to
        if (c.track < strip_channels && c.index < unsigned(StripPart::Count)) {
            Strip v = strips[c.track].values();
            strip_set(v, StripPart(c.index), c.value);
            if (c.track == master_chain) v.comp_amount = 0; // the master's compressor is the Compressor (Shift + Pad 5)
            strips[c.track].set(v);
            if (c.track < track_count) { // as set, apart from what Motion moves; Motion's modulators swing around it
                strip_set(strip_set_by[c.track], StripPart(c.index), c.value);
                const int lane = motion_strip(StripPart(c.index));
                if (mods_on && lane >= 0) mod_note(c.track, unsigned(lane), 0, strip_get(strip_set_by[c.track], StripPart(c.index)), true);
            }
        }
        break;
    case Type::Send: // index: the bus
        slot.mix_sends[c.index % bus_count] = int16_t(std::clamp<int>(c.value, 0, 100));
        slot.sends[c.index % bus_count] = std::clamp<int>(c.value, 0, 100) / 100.0f;
        if (mods_on) mod_note(c.track % track_count, motion_send(c.index), 0, slot.mix_sends[c.index % bus_count], true);
        break;
    case Type::Mute: { // Mute Notes: heard on, its notes ring (issue 27)
        const uint16_t bit = uint16_t(1u << (c.track % track_count));
        scene_mute_set = uint16_t(scene_mute_set & ~bit); // by hand after a scene's: the hand's
        if (mute_waits(c.position)) { // issue 40: on the next step of Rec quantize's Q; pressed back before it, nothing waits
            mute_wait_on = uint16_t(c.value ? mute_wait_on | bit : mute_wait_on & ~bit);
            mute_wait_set = uint16_t((c.value != 0) != slot.mute ? mute_wait_set | bit : mute_wait_set & ~bit);
            if (!(mute_wait_set & bit)) set_track_mute(c.track % track_count, c.value != 0); // as heard (issue 179: Motion may have put it there)
            wait_for(c.track, c.position);
            publish_mute_waits();
            break;
        }
        if (mute_wait_set & bit) { mute_wait_set = uint16_t(mute_wait_set & ~bit); publish_mute_waits(); }
        set_track_mute(c.track % track_count, c.value != 0);
        midi_silenced();
        break;
    }
    case Type::Solo: {
        const uint16_t bit = uint16_t(1u << (c.track % track_count));
        if (mute_waits(c.position)) { // issue 40, as Mute
            solo_wait_on = uint16_t(c.value ? solo_wait_on | bit : solo_wait_on & ~bit);
            solo_wait_set = uint16_t((c.value != 0) != slot.solo ? solo_wait_set | bit : solo_wait_set & ~bit);
            wait_for(c.track, c.position);
            publish_mute_waits();
            break;
        }
        if (solo_wait_set & bit) { solo_wait_set = uint16_t(solo_wait_set & ~bit); publish_mute_waits(); }
        slot.solo = c.value != 0;
        midi_silenced();
        break;
    }

    case Type::PatternData:
        if (c.data) {
            auto& at = patterns[c.track % track_count][c.pattern % pattern_count];
            Pattern* old = at;
            at = c.data;
            // Roadmap P5: the pattern playing changed its follow action or length: what follows is planned again.
            bool replan = running && !song_mode && slot.pattern == c.pattern % pattern_count && !slot.silent && old &&
                          (old->follow != c.data->follow || old->length != c.data->length);
            bool program = old && slot.kind == EngineKind::Midi && slot.pattern == c.pattern % pattern_count && old->program != c.data->program;
            retire(old);
            if (running && slot.pattern == c.pattern % pattern_count) fit_kept(c.track % track_count); // pad-fx C: its punches as it holds them now
            if (slot.pattern == c.pattern % pattern_count) slot.ramps_stale = true; // its lines as the new copy draws them, next tick
            if (replan) plan_follow(c.track % track_count);
            if (program) midi_program(c.track % track_count, frame_now, false); // its own program turned: sent now
        }
        break;
    case Type::Pattern:
        if (c.value < 0) { // off (sequence links): the track stops on its bar (LaunchAt; stopped: from the next Play)
            if (song_mode) break;
            slot.queued = 255;
            if (running) { slot.off_queued = true; slot.launch_when = c.pattern; slot.launch_at = launch_tick(c.track % track_count, c.pattern, tick_now); }
            else slot.off = true;
            break;
        }
        slot.off_queued = false;
        if (running && !song_mode) { // on its bar (LaunchAt), worked out from the pattern playing now
            slot.queued = uint8_t(c.value % pattern_count);
            slot.launch_when = c.pattern;
            slot.launch_at = launch_tick(c.track % track_count, c.pattern, tick_now);
        }
        else if (!song_mode) { leave_pattern(c.track % track_count, unsigned(c.value) % pattern_count); slot.set_pattern(uint8_t(c.value % pattern_count)); slot.queued = 255; slot.off = false; lead = slot.pattern; follow_tempo(); }
        patterns_now[c.track % track_count].store(slot.pattern, std::memory_order_relaxed);
        if (!running && slot.kind == EngineKind::Midi) midi_program(c.track % track_count, frame_now, false); // roadmap P4: its own program
        break;
    case Type::SongClip: if (c.index < song_clips) song.clips[c.index] = c.clip; break;
    case Type::SongCount: song.count = uint16_t(std::clamp<int>(c.value, 0, song_clips)); break;
    case Type::SongLoop: song.loop_start = c.index; song.loop_end = uint16_t(c.value); break;
    case Type::EditLoop:
        slot.loop_from = c.position;
        slot.loop_ticks = uint32_t(c.index) | uint32_t(uint16_t(c.value)) << 16;
        if (running) fit_kept(c.track % track_count); // pad-fx C: its punches in the loop as it is now
        break;
    case Type::Rebase: { // Free length: the take's pattern counts from its own bar, or with the track it fits
        unsigned t = c.track % track_count;
        if (!running || song_mode || slot.pattern != c.pattern % pattern_count || slot.silent) break;
        const auto& other = slots[c.index % track_count];
        if (c.index < track_count && c.index != t && !other.silent) slot.set_start(other.start); // the track it fits: from its top
        else slot.set_start(tick_now - (tick_now - slot.start) % std::max<uint32_t>(patterns[t][slot.pattern]->length, 1));
        fit_kept(t);    // pad-fx C: its punches as it counts now
        plan_follow(t); // roadmap P5: counted from its top again
        break;
    }
    case Type::Chained: // roadmap P5: a chain is its track's order, its patterns' follow actions wait
        slot.chained = c.value != 0;
        if (slot.chained) slot.follow_do = 0;
        else if (running && !song_mode && !slot.silent) plan_follow(c.track % track_count);
        break;
    case Type::SongTempo: // roadmap P5: the song's tempo lane, a point at a time (sync_song)
        if (c.index < song_tempo_points)
            song.tempo.points[c.index] = {uint16_t(std::min<uint32_t>(c.position, song_bars - 1)), uint16_t(std::clamp<int>(c.value, 300, 3000)), c.pattern != 0};
        break;
    case Type::SongTempoCount:
        song.tempo.count = uint8_t(std::clamp<int>(c.value, 0, int(song_tempo_points)));
        follow_lane();
        break;
    case Type::SceneTempo: // roadmap P5: on the bar the scene's patterns launch on; stopped, at once
        if (running && !song_mode) {
            scene_tempo = uint16_t(std::clamp<int>(c.value, 300, 3000));
            scene_when = c.pattern; scene_at = launch_tick(0, c.pattern, tick_now);
        }
        else { global_tempo = uint16_t(std::clamp<int>(c.value, 300, 3000)); scene_tempo = 0; follow_tempo(); }
        break;
    case Type::SceneMutes: { // the mutes a scene keeps: on the bar its patterns launch on; stopped, at once
        const uint16_t tracks = uint16_t(c.index & ((1u << track_count) - 1));
        scene_mute_set = uint16_t(scene_mute_set | tracks);
        scene_mute_on = uint16_t((scene_mute_on & ~tracks) | (uint16_t(c.value) & tracks));
        if (!running || song_mode) scene_mutes_now();
        else { scene_when = c.pattern; scene_at = launch_tick(0, c.pattern, tick_now); }
        break;
    }
    case Type::Play:
        if (running) break;
        invalidate_playback_views(c.track == 1 ? PlaybackView::State::CountingIn : PlaybackView::State::Transition);
        mtc_off(); // MTC in places it right after (MtcIn locate)
        running = true; until_tick = 0;
        drop_hits();
        for (auto& s : slots) { s.weighed = s.went = false; s.keys_weighed = {}; s.keys_went = {}; } // PRE and NEI start afresh
        tick_now = c.value == 1 ? 0 : c.position;
        restart_ahead();
        arp_ticks = 0; until_arp = 0; // the repeats line up with the bar, so their swing falls with the sequencer's
        arp_origin = tick_now;         // and Seq Record writes each where it fell (roadmap P1)
        song_mode = c.value == 1; song_bar_now = c.index;
        bar_origin = 0; follow_signature(); // issue 93: the bars in play (the lead pattern's, the Song's)
        count_left = c.track == 1 ? bar : 0;
        count_beat.store(count_left ? 1 : 0, std::memory_order_relaxed);
        count_rest.store(count_left, std::memory_order_relaxed);
        count_from.store(tick_now, std::memory_order_relaxed);
        tick_count.store(tick_now, std::memory_order_relaxed); // not the last run's count while the count-in plays
        loop_restart = true;
        for (unsigned t = 0; t < track_count; ++t) {
            auto& s = slots[t];
            if (s.off_queued) { s.off = true; s.off_queued = false; }
            if (s.queued != 255) { leave_pattern(t, s.queued); s.set_pattern(s.queued); s.queued = 255; s.off = false; } // a launch ends off
            s.set_start(0); s.clip = -1; s.silent = song_mode || s.off; // off (sequence links): until a launch
            s.heard = !song_mode;
        }
        in_song.store(song_mode, std::memory_order_relaxed);
        {
            uint32_t off = 0;
            for (unsigned t = 0; t < track_count; ++t) if (!song_mode && slots[t].off) off |= 1u << t;
            stopped_now.store(off, std::memory_order_relaxed);
        }
        for (unsigned t = 0; t < track_count; ++t) plan_follow(t); // roadmap P5: from each pattern's top (not in the song)
        follow_lane(); // roadmap P5: the song's tempo where it starts, its count-in too
        if (render_out.cued()) { // a render starts with the first frame played
            if (bounce_song != song_mode || count_left) render_out.cancel();
            else render_out.begin(0);
        }
        break;
    case Type::Stop:
        invalidate_playback_views(PlaybackView::State::Stopped);
        running = false;
        drop_hits(); // a ratchet's hits still to come go with it
        mtc_off();
        sync_stop(frame_now);
        midi_all_off(255, frame_now);
        for (unsigned t = 0; t < track_count; ++t) drop_notes(t); // what MIDI FX play and what they hold back
        render_out.cancel(); // a render stopped by hand is dropped; one in its tail ends there
        if (audio_in.running()) audio_in.finish(0); // freeze plan F3: a take ends here, kept
        else if (audio_in.cued()) audio_in.cancel();
        audio_track.store(-1, std::memory_order_relaxed);
        for (auto& s : slots) if (s.kind == EngineKind::Audio) { s.audio.player.release(dsp::sample_rate()); s.audio_last = UINT32_MAX; }
        if (take.state() == TakeRecorder::State::Cued) take.stop();
        cue_track = -1;
        count_left = 0; count_beat.store(0, std::memory_order_relaxed); count_rest.store(0, std::memory_order_relaxed);
        drop_punches(); // the song's, and the patterns' (pad-fx C)
        song_mode = false;
        follow_signature(); // issue 93: out of the Song, the lead pattern's again
        in_song.store(false, std::memory_order_relaxed);
        if (scene_tempo) { global_tempo = scene_tempo; scene_tempo = 0; } // roadmap P5: a scene's, still waiting for its bar: with its patterns, below
        scene_mutes_now(); // and its mutes
        scene_at = 0;
        mutes_due(); // issue 40: and the hand's still waiting for their beat or bar
        pattern_lane = 0; // a pattern's own tempo changes with it
        follow_lane(); // roadmap P5: the project's tempo again
        for (unsigned t = 0; t < track_count; ++t) {
            positions_now[t].store(-1, std::memory_order_relaxed);
            for (auto& skip : slots[t].skips) skip.key = -1;
            if (slots[t].queued != 255) { leave_pattern(t, slots[t].queued); slots[t].set_pattern(slots[t].queued); slots[t].queued = 255; slots[t].off = false; } // a launch ends off
            if (slots[t].off_queued) { slots[t].off = true; slots[t].off_queued = false; } // off waiting for its bar
            slots[t].silent = false; slots[t].clip = -1;
            slots[t].follow_do = 0; // roadmap P5
            patterns_now[t].store(slots[t].pattern, std::memory_order_relaxed);
        }
        for (auto& s : slots) restore(s);
        for (auto& s : slots) {
            for (auto& off : s.offs) if (off.key >= 0 && s.engine) { s.engine->note_off(off.key); off.key = -1; }
            s.held = {};
            s.print.release(dsp::sample_rate()); s.print_on = s.print_none = false; // freeze plan F2b: a Ring print's tail rings on
        }
        freeze_at_bar(); // stopped: no bar to wait for
        break;
    case Type::Tempo:
        global_tempo = uint16_t(std::clamp<int>(c.value, 300, 3000));
        scene_tempo = 0; // set by hand after a scene's: the hand's
        follow_lane();   // the song's lane starts from it (roadmap P5)
        break;
    case Type::PatternTempo:
        pattern_tempo[c.index % pattern_count] = uint16_t(c.value ? std::clamp<int>(c.value, 300, 3000) : 0);
        follow_tempo();
        break;
    case Type::SeqTempo:
        seq_tempo = c.value != 0; lead = uint8_t(c.index % pattern_count);
        follow_tempo();
        break;
    case Type::Signature:
        base_beat = std::max<unsigned>(c.index, 1); base_bar = std::max<unsigned>(uint16_t(c.value), base_beat);
        follow_signature();
        break;
    case Type::PatternSignature: // issue 93
        pattern_signature[c.index % pattern_count] = uint8_t(std::clamp<int>(c.value, 0, int(time_signature_count)));
        follow_signature();
        break;
    case Type::Locate:
        if (!running || song_mode) break;
        invalidate_playback_views(PlaybackView::State::Transition);
        sync_stop(frame_now); // the clocks go on from the new place: Song Position and Continue
        tick_now = c.position; until_tick = 0; // the new place plays at once
        restart_ahead();
        arp_ticks = 0; until_arp = 0; arp_origin = tick_now; // the repeats from it
        loop_restart = true;
        for (auto& s : slots) { s.set_start(0); for (auto& skip : s.skips) skip.key = -1; }
        for (unsigned t = 0; t < track_count; ++t) fit_kept(t);    // pad-fx C: a kept punch the new place is not in lets go
        for (unsigned t = 0; t < track_count; ++t) plan_follow(t); // roadmap P5: counted from the patterns' top again
        relaunch_waits();
        tick_count.store(tick_now, std::memory_order_relaxed);
        break;
    case Type::Recorded: {
        Speed sp = speed_of(speeds_now[c.track % track_count].load(std::memory_order_relaxed)); // written ticks to played ones
        for (auto& skip : slot.skips)
            if (skip.key < 0 || tick_now > skip.until) {
                skip = {int16_t(c.index), c.pattern, uint32_t(uint64_t(c.position) * sp.den / sp.num), tick_now + 2 * ticks_per_quarter};
                break;
            }
        break;
    }
    case Type::Swing: swing = uint8_t(std::clamp<int>(c.value, 50, 75)); break;
    case Type::Fill: fill = c.value != 0; fill_now.store(fill, std::memory_order_relaxed); break;
    case Type::MuteMode: // issue 27: back to Audio, what muted tracks and kit pads still play goes now
        if (note_mutes == (c.value != 0)) break;
        note_mutes = c.value != 0;
        if (note_mutes) break;
        for (auto& s : slots)
            for (unsigned pad = 0; pad < sampler_pads; ++pad)
                if (s.sampler.pad_muted(pad)) s.sampler.set_pad_mute(pad, true);
        midi_silenced();
        break;
    case Type::SliceFade: SamplerEngine::set_slice_fade(unsigned(std::max<int>(1, c.value))); break;
    case Type::TrackSpeed: speeds_now[c.track % track_count].store(uint8_t(std::clamp<int>(c.value, 0, int(speed_count) - 1)), std::memory_order_relaxed); break;
    case Type::TrackDirection: directions_now[c.track % track_count].store(uint8_t(direction_of(unsigned(std::max<int>(0, c.value)))), std::memory_order_relaxed); break;
    case Type::AudioRegions: // freeze plan F3
        if (c.track >= track_count) retire_audio(c.audio);
        else set_audio(c.track, c.audio);
        break;
    case Type::AudioQuiet: slots[c.track % track_count].audio.player.quiet = c.value != 0; break; // freeze plan F3
    case Type::AudioRecord: // freeze plan F3
        if (c.value == -1) { // let go before it began
            if (audio_in.cued()) { audio_in.cancel(); audio_track.store(-1, std::memory_order_relaxed); }
            break;
        }
        if (c.value == -2) { // ended here, kept
            if (audio_in.running()) audio_in.finish(0);
            else if (audio_in.cued()) audio_in.cancel();
            audio_track.store(-1, std::memory_order_relaxed);
            break;
        }
        if (audio_in.state() != Bounce::State::Idle) break;
        audio_in.cue();
        audio_pattern.store(-1, std::memory_order_relaxed);
        audio_track.store(int(c.track % track_count), std::memory_order_relaxed);
        break;
    case Type::NoteFx: {
        if (c.track >= track_count || c.index >= note_fx_slots) break;
        auto& chain = *slot.note_fx;
        if (c.pattern < note_fx_bypass) { chain.set_value(c.index, c.pattern, c.value); give_runners(slot); break; }
        NoteFxChain next = chain.chain();
        if (c.pattern == note_fx_bypass) next.slots[c.index].bypass = c.value != 0;
        else if (c.pattern == note_fx_kind) {
            const int kind = c.value < 0 ? 0 : c.value & 0xff;
            next.slots[c.index] = new_note_fx(NoteFxKind(std::min(kind, int(NoteFxKind::Count) - 1)));
            next.slots[c.index].bypass = kind && c.value >= note_fx_off && (c.value & note_fx_off);
            if (next.slots[c.index].kind == NoteFxKind::Plugin) next.slots[c.index].params[0] = int16_t(std::min<uint32_t>(c.position, max_plugins - 1));
        }
        else break;
        chain.set(next);
        chain.restart(); // of the same kind too: slots that close up or change places
        give_runners(slot);
        follow_note_fx(c.track);
        break;
    }
    case Type::NoteKey:
        note_root = uint8_t(c.index % 12); note_scale = uint8_t(c.value);
        for (unsigned t = 0; t < track_count; ++t) slots[t].drums = c.position >> t & 1;
        break;
    case Type::Freeze: { // freeze plan F2b
        if (c.track >= track_count) { retire_freeze(c.freeze); break; }
        retire_freeze(freeze_next[c.track]); // a later one wins over one still waiting for its bar
        freeze_next[c.track] = nullptr;
        if (c.freeze && running && c.value) freeze_next[c.track] = c.freeze;
        else set_freeze(c.track, c.freeze);
        break;
    }
    }
}

// --- Freeze plan F2b: prints played instead of a track's engine and chain ---

void EngineHost::retire_freeze(FreezePack* pack) {
    if (!pack) return;
    if (done_freezes.push(pack)) return;
    for (auto& q : freeze_limbo) if (!q) { q = pack; return; }
    // limbo full too: kept (a leak) rather than freed here
}

// The track's prints from now: the voices of the last ones fade out (their pack freed once they have), the engine
// stays awake until it has been quiet a while (its notes ring on), and the print takes over at the next tick.
void EngineHost::set_freeze(unsigned t, FreezePack* pack) {
    auto& slot = slots[t % track_count];
    if (slot.freeze == pack) return;
    if (slot.freeze || slot.print.sounding()) {
        if (slot.freeze_leaving) { slot.print.cut_all(); retire_freeze(slot.freeze_leaving); slot.freeze_leaving = nullptr; }
        slot.print.fade_all(dsp::sample_rate());
        if (slot.freeze) slot.freeze_leaving = slot.freeze;
    }
    slot.freeze = pack;
    if (pack) slot.print_post = pack->tap == PrintTap::PostFx;
    slot.print_on = slot.print_none = false;
    wake(slot);
}

void EngineHost::freeze_at_bar() {
    for (unsigned t = 0; t < track_count; ++t)
        if (freeze_next[t]) { set_freeze(t, freeze_next[t]); freeze_next[t] = nullptr; }
}

double EngineHost::pattern_frames(uint32_t ticks) const {
    const double base = tick_length(), on = base * swing / 50.0, off = base * (100 - swing) / 50.0; // as tick_samples()
    const uint32_t pair = 2 * sixteenth_ticks, pairs = ticks / pair, rest = ticks % pair;
    return double(pairs) * sixteenth_ticks * (on + off) + std::min<uint32_t>(rest, sixteenth_ticks) * on
         + (rest > sixteenth_ticks ? (rest - sixteenth_ticks) * off : 0.0);
}

// On a tick of a frozen track's pattern: its print plays it, where the pattern is, unless it has none, or none that
// fits it now (another rate, or a pass of another length: the tempo moved since it was printed): then it plays live.
void EngineHost::print_tick(unsigned, Slot& slot, uint32_t at, uint32_t length) {
    const float rate = dsp::sample_rate();
    PrintClip* clip = slot.freeze->clips[slot.pattern % pattern_count];
    if (clip && (clip->rate != uint32_t(std::lround(rate)) || std::fabs(double(clip->pass) - pattern_frames(length)) > 64)) clip = nullptr;
    if (!slot.print_on) slot.print_from = window_shifted(slot, 0);
    slot.print_on = clip != nullptr;
    slot.print_none = !clip && !slot.freeze->deep;
    if (!clip && !slot.freeze->deep) wake(slot); // freeze plan F2d: a deep freeze stays asleep (its plug-ins are gone)
    slot.print.follow(clip, at, pattern_frames(at), tick_samples(tick_now), rate);
}

// --- Freeze plan F3: audio tracks' regions (engine/audio_player.h) ---

void EngineHost::retire_audio(AudioPack* pack) {
    if (!pack) return;
    if (done_audio.push(pack)) return;
    for (auto& q : audio_limbo) if (!q) { q = pack; return; }
    // limbo full too: kept (a leak) rather than freed here
}

// The track's takes from now: the voices of the last ones fade out (their pack freed once they have); the next tick
// finds the new ones.
void EngineHost::set_audio(unsigned t, AudioPack* pack) {
    auto& slot = slots[t % track_count];
    if (slot.audio_pack == pack) return;
    auto& player = slot.audio.player;
    if (slot.audio_leaving) { player.cut_all(); retire_audio(slot.audio_leaving); slot.audio_leaving = nullptr; }
    if (player.sounding()) {
        player.fade_all(dsp::sample_rate());
        slot.audio_leaving = slot.audio_pack;
    } else {
        retire_audio(slot.audio_pack);
    }
    slot.audio_pack = pack;
    slot.audio_last = UINT32_MAX; // found afresh on the next tick
}

// On a tick of an audio track's pattern (`at` ticks into it): its take where the pattern is. An armed take starts
// where the pattern comes round and ends where it comes round again: one pass, whatever plays it. It ends too where
// the pattern goes back without reaching its top: made shorter under the playhead (a Free take closed at the bar
// line it just passed, D13-B) or a jump back.
void EngineHost::audio_tick(unsigned t, Slot& slot, uint32_t at) {
    if (int(t) == audio_track.load(std::memory_order_relaxed)) {
        const bool round = at == 0 || (slot.audio_last != UINT32_MAX && at < slot.audio_last);
        if (at == 0 && audio_in.cued()) { audio_in.begin(block_at); audio_pattern.store(int(slot.pattern), std::memory_order_relaxed); }
        else if (round && audio_in.running()) { audio_in.finish(block_at); audio_track.store(-1, std::memory_order_relaxed); }
    }
    const bool jumped = slot.audio_last == UINT32_MAX || at != slot.audio_last + 1;
    slot.audio_last = at;
    const RegionClip* clip = slot.audio_pack ? slot.audio_pack->clips[slot.pattern % pattern_count] : nullptr;
    slot.audio.player.set_tempo(tempo); // a warped take follows the tempo playing
    slot.audio.player.follow(clip, pattern_frames(at), at == 0, jumped, dsp::sample_rate());
}

// --- One dispatch a block (roadmap P2) ---

// A call the sequencing pass makes to a track's engine: kept for the track's job, at its frame, once the pass is past
// the block's first frame; false when it goes straight in (nothing of the block rendered yet, the old way, or no
// engine to play it). A list that fills up goes in whole at the block's start, and the rest of the block's calls
// after it, so their order holds and only their frames are lost (counted).
bool EngineHost::keep_call(Slot& slot, const EngineCall& call) {
    if (!deferring || !block_at || !slot.engine) return false;
    if (slot.call_count == calls_a_block) {
        unsigned t = unsigned(&slot - slots.data());
        for (unsigned k = 0; k < slot.call_count; ++k) make_call(t, slot, slot.calls[k]);
        slot.call_count = calls_a_block + 1; // full: straight in from now on
        calls_full.fetch_add(1, std::memory_order_relaxed);
    }
    if (slot.call_count > calls_a_block) return false;
    auto& kept = slot.calls[slot.call_count++];
    kept = call;
    kept.frame = uint16_t(block_at);
    return true;
}

void EngineHost::make_call(unsigned t, Slot& slot, const EngineCall& c) {
    using Op = EngineCall::Op;
    Engine* e = slot.engine;
    if (!e) return;
    switch (c.op) {
    case Op::NoteOn:
        if (c.flag) e->set_accent(c.x);
        if ((c.c || c.d) && e == &slot.sampler) slot.sampler.step_hit(c.c - 1, unsigned(c.d) & 0xff, unsigned(c.d) >> 8); // step SOUND, PLAY
        e->note_on(c.a, c.b);
        if (c.flag) e->set_accent(1);
        break;
    case Op::NoteOff: e->note_off(c.a); break;
    case Op::Slide: e->set_accent(c.x); e->slide(c.a, c.b, c.c, c.flag); e->set_accent(1); break;
    case Op::Param: e->set_param(c.a, c.b); break;
    case Op::Wheel: e->set_wheel(c.x); break;
    case Op::Bend: e->set_bend(c.x); break;
    case Op::Pressure: e->set_pressure(c.a, c.x); break;
    case Op::Control: e->control(c.a, c.b); break;
    case Op::Mod: e->set_mod(unsigned(c.a), ModRoute {uint8_t(c.b), uint8_t(c.c), int8_t(c.d)}); break;
    case Op::PlayPad: if (e == &slot.sampler) slot.sampler.play_pad(unsigned(c.a & 0xffff), c.b, c.c, c.d, ((c.a >> 16) & 0xff) - 1); break;
    case Op::Audition:
        if (e != &slot.sampler) break;
        slot.sampler.set_accent(c.x); // its level, as a Slide's accent
        slot.sampler.audition(uint16_t(c.a), uint32_t(c.b), uint32_t(c.c), c.d & 0xff, ((c.d >> 8) & 0xff) - 1, (c.d >> 16) & 1);
        slot.sampler.set_accent(1);
        break;
    case Op::MovePad: slot.sampler.move_pad(unsigned(c.a), PadParam(c.b), c.c); break;
    case Op::RestorePad: slot.sampler.restore_pad(unsigned(c.a), PadParam(c.b)); break;
    case Op::RestorePads: slot.sampler.restore_pads(); break;
    case Op::PadMute: slot.sampler.set_pad_mute(unsigned(c.a), c.b != 0, c.flag); break;
    case Op::PadFxParam: (*pad_fx)[t % track_count][unsigned(c.a) % sampler_pads][unsigned(c.b) % pad_slots].set_param(unsigned(c.c), c.d); break;
    case Op::AllOff: e->all_notes_off(); break;
    }
}

// accent < 0: none set around it (a note by hand); else the sequencer's, back to 1 after.
EngineHost::EngineCall EngineHost::note_call(int key, int velocity, float accent, const StepSound& step, uint16_t frame) {
    EngineCall call;
    call.op = EngineCall::Op::NoteOn; call.a = key; call.b = velocity; call.flag = accent >= 0; call.x = accent;
    if (!step.own() || step.pick) { call.c = step.sample + 1; call.d = int32_t(step.play | unsigned(step.pick) << 8); } // step SOUND, PLAY
    call.frame = frame;
    return call;
}

void EngineHost::engine_note_on(Slot& slot, int key, int velocity, float accent, const StepSound& step) {
    if (slot.mute && mutes_notes(slot)) return; // Mute Notes (issue 27): a muted track starts nothing new
    const EngineCall call = note_call(key, velocity, accent, step);
    if (!keep_call(slot, call)) make_call(unsigned(&slot - slots.data()), slot, call);
}

void EngineHost::engine_note_off(Slot& slot, int key) {
    EngineCall call;
    call.op = EngineCall::Op::NoteOff; call.a = key;
    if (!keep_call(slot, call)) make_call(unsigned(&slot - slots.data()), slot, call);
}

void EngineHost::engine_slide(Slot& slot, int from, int to, int velocity, bool glide, float accent) {
    EngineCall call;
    call.op = EngineCall::Op::Slide; call.a = from; call.b = to; call.c = velocity; call.flag = glide; call.x = accent;
    if (!keep_call(slot, call)) make_call(unsigned(&slot - slots.data()), slot, call);
}

void EngineHost::engine_param(Slot& slot, int id, int value) {
    EngineCall call;
    call.op = EngineCall::Op::Param; call.a = id; call.b = value;
    if (!keep_call(slot, call)) make_call(unsigned(&slot - slots.data()), slot, call);
}

void EngineHost::engine_wheel(Slot& slot, float value) {
    EngineCall call;
    call.op = EngineCall::Op::Wheel; call.x = value;
    if (!keep_call(slot, call)) make_call(unsigned(&slot - slots.data()), slot, call);
    note_control(slot, 0xb0, 1, int(std::lround(std::clamp(value, 0.0f, 1.0f) * 127)));
}

void EngineHost::engine_bend(Slot& slot, float value) {
    EngineCall call;
    call.op = EngineCall::Op::Bend; call.x = value;
    if (!keep_call(slot, call)) make_call(unsigned(&slot - slots.data()), slot, call);
    const int wide = std::clamp(int(std::lround((value + 1) * 8192)), 0, 16383); // as PluginEngine::set_bend()
    note_control(slot, 0xe0, wide & 0x7f, wide >> 7);
}

void EngineHost::engine_pressure(Slot& slot, int key, float value) {
    EngineCall call;
    call.op = EngineCall::Op::Pressure; call.a = key; call.x = value;
    if (!keep_call(slot, call)) make_call(unsigned(&slot - slots.data()), slot, call);
}

// A key's pressure (0..127) on the track's sound and, on a MIDI track, out as its PRESSURE says (roadmap P4, M2), at
// frame `at`: a pad's or MIDI in's as played, or its Motion lane's as Seq Record took it.
void EngineHost::press_key(unsigned t, Slot& slot, unsigned key, int value, uint64_t at) {
    if (!slot.engine) return;
    value = std::clamp(value, 0, 127);
    if (slot.fx_notes && key < 128) { // that of the note it plays, on the key MIDI FX play it on
        uint32_t id = is_kit(slot) ? 0 : slot.hand_ids[key];
        if (is_kit(slot)) { // of its pad's, at any pitch, the newest
            uint32_t last = 0;
            auto newer = [&](int voice, const auto& hit) { // a slide keeps its id, so by `made`
                if (hit.id && (voice & 0xff) == int(key) && (!id || int32_t(hit.made - last) > 0)) { id = hit.id; last = hit.made; }
            };
            for (const auto& hand : slot.pad_hands) newer(hand.voice, hand);
            for (const auto& off : slot.offs) if (off.key >= 0 && off.sound) newer(off.key, off);
        }
        for (const auto& off : slot.offs) if (!id && off.key == int(key) && off.sound) id = off.id;
        if (!id) for (const auto& off : slot.offs) { // a silent one's goes out by MIDI; the engine has it as it is
            if (off.key < 0 || (off.key & 0xff) != int(key) || !off.id) continue;
            press_note(slot, off.id, int(key), value);
            engine_pressure(slot, int(key), value / 127.0f);
            return;
        }
        // Of no note yet: as it is, and to one that starts on this frame (a lane comes before its tick's notes).
        if (id || !from_hand) press_note(slot, id, int(key), value);
        if (id) return;
    }
    press_out(t, slot, key, value, at);
    engine_pressure(slot, int(key), value / 127.0f);
}

void EngineHost::press_out(unsigned t, const Slot& slot, unsigned key, int value, uint64_t at) {
    if (slot.kind == EngineKind::Midi && slot.base[midi_track::PressureOut] != midi_track::PressureOff && key < 128) {
        bool poly = slot.base[midi_track::PressureOut] == midi_track::PressurePoly;
        MidiOutEvent e {poly ? MidiOutEvent::Kind::PolyPressure : MidiOutEvent::Kind::ChannelPressure,
                        uint8_t(std::clamp<int>(slot.base[midi_track::Channel], 1, 16)), uint8_t(key), uint8_t(value), 0, at};
        e.dest = midi_track::dest_of(slot.base[midi_track::Port]); e.track = uint8_t(t % track_count);
        emit(e);
    }
}

// --- MIDI FX (engine/note_fx.h): between a track's notes and its sound ---

bool EngineHost::note_fx_on(unsigned t) const {
    const auto& slot = slots[t % track_count];
    return slot.note_fx->active() && note_fx_takes(slot.kind) && one_dispatch() && !note_fx_out;
}

NoteContext EngineHost::note_context(unsigned t) const {
    NoteContext context {tick_length(), double(dsp::sample_rate()), note_root, note_scale, slots[t].drums, t};
    context.kit = is_kit(slots[t]);
    return context;
}

int64_t EngineHost::note_fx_back(unsigned t) const {
    const int64_t early = midi_early(t);
    return early ? std::min(early, int64_t(clock.latency_frames()) - int64_t(block)) : 0;
}

NoteEvent EngineHost::fx_note(const Slot& slot, int note) const {
    NoteEvent event;
    event.key = int16_t(note & 0xff);
    if (is_kit(slot)) event.pad = note;
    return event;
}

// Pressed again at its pitch before its release, a pad sounds over itself: the hit before ends once this one has begun,
// and the sampler lets go of both with this one. No room: the oldest pad held goes.
void EngineHost::press_pad(Slot& slot, NoteEvent note) {
    const int voice = pad_voice(note.pad);
    Slot::PadHand *hand = nullptr, *oldest = &slot.pad_hands[0];
    for (auto& h : slot.pad_hands) {
        if (h.id && h.voice == voice) { hand = &h; break; }
        if (!h.id && !hand) hand = &h;
        if (h.id && int32_t(h.id - oldest->id) < 0) oldest = &h;
    }
    if (!hand) hand = oldest;
    if (hand->id) end_note(slot, hand->id, int32_t(block_at) + (hand->voice == voice), true);
    const uint32_t id = start_note(slot, note);
    *hand = {voice, id, ++slot.notes_made};
}

bool EngineHost::release_pad(Slot& slot, int note) {
    for (auto& hand : slot.pad_hands) {
        if (!hand.id || hand.voice != pad_voice(note)) continue;
        end_note(slot, hand.id, int32_t(block_at), true);
        hand = {};
        return true;
    }
    return false;
}

uint32_t EngineHost::start_note(Slot& slot, NoteEvent note, int32_t length, int64_t shift) {
    if (note.key < 0 || note.key > 127) return 0;
    note.id = slot.note_fx->next_id();
    note.at = note.hand ? int32_t(block_at) : window_shifted(slot, shift);
    slot.notes->push(note);
    return length < 0 || owe_off(slot, note.id, owed_key(note), length, note.sound, note.at) ? note.id : 0;
}

void EngineHost::end_note(Slot& slot, uint32_t id, int32_t at, bool hand, int32_t tail) {
    NoteEvent off;
    off.kind = NoteEvent::Kind::Off; off.id = id; off.at = at; off.hand = hand; off.tail = tail;
    slot.notes->push(off);
    for (auto& owed : slot.offs) if (owed.key >= 0 && owed.id == id) owed.key = -1;
    if (slot.held.id == id) slot.held = {};
}

void EngineHost::end_by(Slot& slot, uint32_t id, int32_t at) {
    for (const auto& off : slot.offs) if (off.key >= 0 && off.id == id) at = std::min(at, int32_t(block_at) + off.samples);
    end_note(slot, id, at);
}

// Note `id`, on `key` now, ends `length` frames from `at`; the one that was to end there before it, at `at`: but one
// that sounds not for one that is silent (a frozen track's clip). A kit's hits sound over each other, each to its own
// end; without a place left, the one of this pad and pitch that ends first goes, once this one has begun, else of those
// with a newer hit of their pad and pitch over them, whose own end is none any more.
bool EngineHost::owe_off(Slot& slot, uint32_t id, int key, int32_t length, bool sound, int32_t at) {
    for (auto& off : slot.offs) {
        if (off.key < 0 || !off.id) continue;
        if (off.id == id) off.key = -1; // a slide: its end moves
        else if (!is_kit(slot) && off.key == key && off.sound == sound) end_by(slot, off.id, at);
    }
    for (auto& off : slot.offs)
        if (off.key < 0) { off = {key, at - int32_t(block_at) + length, id, sound, ++slot.notes_made}; return true; }
    const PendingOff* first = nullptr;
    auto find = [&](auto&& goes) {
        for (const auto& off : slot.offs) if (off.id && (!first || off.samples < first->samples) && goes(off)) first = &off;
    };
    if (is_kit(slot)) find([&](const PendingOff& off) { return off.key == key && off.sound == sound; });
    if (is_kit(slot) && !first) find([&](const PendingOff& off) {
        return std::any_of(slot.offs.begin(), slot.offs.end(), [&](const PendingOff& o) { return o.id && o.key == off.key && o.sound == off.sound && int32_t(o.made - off.made) > 0; });
    });
    if (first) { // its place is free then
        end_note(slot, first->id, at + 1);
        return owe_off(slot, id, key, length, sound, at);
    }
    end_note(slot, id, at); // no room: end it now rather than hang
    return false;
}

void EngineHost::press_note(Slot& slot, uint32_t id, int key, int value, bool midi) {
    NoteEvent press;
    press.kind = NoteEvent::Kind::Pressure; press.id = id; press.key = int16_t(key); press.velocity = uint8_t(std::clamp(value, 0, 127));
    press.hand = from_hand; press.midi = midi; press.at = from_hand ? int32_t(block_at) : window_shifted(slot, midi_shift);
    slot.notes->push(press);
}

void EngineHost::end_owed(Slot& slot, int32_t at) {
    if (slot.fx_notes) slot.cut_at = std::min(slot.cut_at, uint64_t(std::max<int64_t>(0, int64_t(frame_now) - slot.fx_back + at)));
    for (auto& off : slot.offs) {
        if (off.key < 0) continue;
        if (off.id) { end_by(slot, off.id, at); continue; }
        engine_note_off(slot, off.key);
        off.key = -1;
    }
    slot.held = {};
}

void EngineHost::drop_notes(unsigned t, bool said) {
    auto& slot = slots[t];
    if (!slot.fx_notes) return;
    slot.notes->clear(); // not begun
    block_at = 0;
    for (unsigned key = 0; key < slot.hand_ids.size(); ++key) {
        if (!slot.hand_ids[key]) continue;
        end_note(slot, slot.hand_ids[key], 0); // so that the chain knows it no more
        slot.hand_ids[key] = 0;
        slot.hand_ended.set(key);
    }
    for (auto& hand : slot.pad_hands) {
        if (hand.id) end_note(slot, hand.id, 0);
        hand = {};
    }
    for (auto& off : slot.offs) if (off.key >= 0 && off.id) end_note(slot, off.id, 0);
    slot.held = {}; // a line held into its next note starts again there
    slot.arp_id = 0;
    slot.note_fx->silence();
    slot.note_fx->run(*slot.notes, 1, note_context(t));
    if (!said) play_notes(t, slot, true, int64_t(frame_now));
    slot.tail_at = slot.cut_at = UINT64_MAX; // midi_all_off() has ended the tails; said: midi_offs_due() has them now
    slot.notes->clear();
    play_waiting(slot, UINT64_MAX);
    slot.note_out->due[0].fill(INT64_MIN); // a new start is as late as it is; not before what the hand played
}

// What the old way has sent ahead by now (play_ahead()) the chain still holds: it goes out, each note to its own end.
void EngineHost::leave_note_fx(unsigned t) {
    auto& slot = slots[t];
    const int64_t start = int64_t(frame_now) - slot.fx_back;
    slot.notes->clear();
    end_tails(t, UINT64_MAX, uint64_t(std::max<int64_t>(0, start)));
    slot.note_fx->leave(*slot.notes, note_context(t));
    play_notes(t, slot, true, start);
    for (const auto& owed : slot.offs) {
        if (owed.key < 0 || !owed.id || !midi_offs_held) continue;
        for (auto& off : midi_offs)
            if (off.on && off.track == t && off.key == (owed.key & 0xff) && open(off)) off.at = uint64_t(std::max<int64_t>(0, start + owed.samples));
    }
    drop_notes(t, true);
}

void EngineHost::follow_note_fx(unsigned t) {
    auto& slot = slots[t];
    const bool on = slot.note_fx->active() && note_fx_takes(slot.kind) && note_fx_allowed;
    if (on == slot.fx_notes) return;
    if (on) {
        slot.fx_back = int32_t(note_fx_back(t));
        for (auto& due : slot.note_out->due) due.fill(INT64_MIN);
        // What went out ends where the chain's notes begin. A clip's read ahead, from there on, goes on to its own end.
        const int64_t start = int64_t(frame_now) - slot.fx_back, after = due_after(t, false);
        const bool hand = from_hand;
        from_hand = false;
        if (midi_offs_held) for (auto& off : midi_offs) {
            if (!off.on || off.track != t) continue;
            const int64_t begun = off.due - after; // not let go before that, though the track's DELAY has changed since
            const bool ahead = !open(off) && begun >= start;
            const auto at = uint64_t(std::max<int64_t>({0, begun, ahead ? int64_t(off.at) : start}));
            slot.note_out->due[0][off.key] = std::max(slot.note_out->due[0][off.key], ahead ? off.due : int64_t(at) + after);
            if (ahead) { off.at = at; slot.tail_at = std::min(slot.tail_at, at); continue; }
            emit(off_event(off, at));
            off.on = false;
        }
        from_hand = hand;
        end_owed(slot);
        for (unsigned key = 0; key < 128 && !is_kit(slot); ++key) // a kit's goes on: its release goes to the sampler
            if (slot.hand_down.test(key)) engine_note_off(slot, int(key)); // its release finds no note of the chain's
        slot.hand_down.reset();
        slot.notes->clear();
        slot.note_fx->run(*slot.notes, 1, note_context(t)); // it holds nothing: no restart, which would end those read ahead
    } else {
        leave_note_fx(t);
    }
    slot.fx_notes = on;
}

void EngineHost::give_runners(Slot& slot) {
    const auto& chain = slot.note_fx->chain();
    for (unsigned k = 0; k < note_fx_slots; ++k)
        slot.note_fx->set_runner(k, chain.slots[k].kind == NoteFxKind::Plugin ? runner_of(unsigned(chain.slots[k].params[0])) : nullptr);
}

void EngineHost::note_control(Slot& slot, uint8_t status, int a, int b) {
    if (!slot.fx_notes || !slot.note_fx->runs_plugins()) return;
    const unsigned at = deferring ? block_at : 0; // before the pass: the block's start
    note_runners->control({from_hand ? int32_t(at) : window_at(slot, uint64_t(std::max<int64_t>(0, int64_t(frame_now + at) + midi_shift))),
                           uint8_t(&slot - slots.data()), status, uint8_t(a), uint8_t(b)});
}

// With nothing in the list too: what waits in a chain comes when its time does, and a plug-in plays when it likes.
void EngineHost::run_note_fx(unsigned frames) {
    auto& runners_room = *note_runners;
    runners_room.start(frames);
    for (const auto& slot : slots) if (slot.engine == &slot.plugin && slot.plugin.attached()) runners_room.claim(slot.plugin.attached()); // as instruments
    for (unsigned t = 0; t < track_count; ++t) {
        auto& slot = slots[t];
        // Where its print has the plug-ins' notes: all a frozen track's time, stopped too, but where it plays live.
        const bool frozen = slot.freeze && !slot.print_none;
        const int32_t frozen_from = !frozen ? NoteChain::never : slot.was_frozen || !slot.print_on ? 0 : slot.print_from;
        slot.was_frozen = frozen;
        if (!slot.fx_notes) continue;
        auto& list = *slot.notes;
        for (auto& press : list) { // pressure of no note yet (press_key()): of one that starts on its key and frame
            if (press.kind != NoteEvent::Kind::Pressure || press.id) continue;
            for (const auto& e : list)
                if ((e.kind == NoteEvent::Kind::On || e.kind == NoteEvent::Kind::Slide) && e.at == press.at && e.key == press.key) press.id = e.id;
        }
        slot.note_fx->silence_clip(slot.print_on ? slot.print_from : NoteChain::never);
        slot.print_from = 0;
        const int64_t start = int64_t(frame_now) - slot.fx_back;
        if (slot.note_fx->restarting()) { // another chain: the tails end with the rest
            const uint64_t cut = slot.cut_at;
            end_tails(t, UINT64_MAX, uint64_t(std::max<int64_t>(0, start)));
            slot.cut_at = cut;
        }
        NoteContext context = note_context(t);
        context.runners = &runners_room; context.frozen = frozen_from; context.clip_out = out_wanted(t, 60); // any note
        slot.note_fx->run(list, frames, context);
        play_notes(t, slot, false, start);
        list.clear();
        const auto end = uint64_t(std::max<int64_t>(0, start + frames));
        end_tails(t, end);
        play_waiting(slot, end);
        if (const int32_t by = int32_t(note_fx_back(t)) - slot.fx_back) { // DELAY or the latency changed: what waits keeps its time
            slot.fx_back += by;
            slot.note_fx->shift(by);
            for (auto& off : slot.offs) if (off.id) off.samples += by;
            runners_room.shift(t, by);
        }
    }
    runners_room.next_block();
}

// On top of the frame: what emit() adds, and the latency of what goes out when it is heard.
int64_t EngineHost::due_after(unsigned t, bool hand) const {
    const int64_t delay = track_delay(t);
    return hand ? delay - int64_t(block) : delay + pdc.total + int64_t(clock.latency_frames());
}

// DELAY turned, or a jump, can put a note before one that has gone out on its key, whose off would then come before its
// on and leave it sounding: such a note starts at the other's end. One by hand does not wait for the sequencer's.
uint64_t EngineHost::note_at(unsigned t, int key, bool hand, int64_t at) {
    auto& due = slots[t].note_out->due;
    const int64_t after = due_after(t, hand);
    int64_t when = std::max(std::max<int64_t>(at, 0) + after, due[1][size_t(key)]);
    if (!hand) when = std::max(when, due[0][size_t(key)]);
    due[hand][size_t(key)] = when;
    return uint64_t(when - after);
}

void EngineHost::clip_program(unsigned t, uint64_t at, int pattern_index) {
    auto& slot = slots[t % track_count];
    if (slot.fx_notes) slot.program_at = std::min(slot.program_at, at);
    midi_program(t, at, false, pattern_index);
    if (!slot.note_out->count) slot.program_at = UINT64_MAX; // none, or the device has it
}

void EngineHost::end_tails(unsigned t, uint64_t before, uint64_t cut) {
    auto& slot = slots[t];
    if (std::min({slot.tail_at, cut, slot.cut_at}) >= before) return;
    const bool hand = from_hand;
    from_hand = false;
    const uint64_t all = slot.cut_at < before ? slot.cut_at : UINT64_MAX; // else it comes later
    if (std::min(cut, slot.cut_at) < before) slot.cut_at = UINT64_MAX;
    slot.tail_at = UINT64_MAX;
    const int64_t after = due_after(t, false);
    if (midi_offs_held) for (auto& off : midi_offs) {
        if (!off.on || off.track != t || open(off)) continue;
        uint64_t at = std::min(off.at, all);
        const bool ahead = cut != UINT64_MAX && off.due - after >= int64_t(cut); // sent before the chain came: to its own end
        if (!ahead) at = std::min(at, cut);
        if (ahead || at >= before) { off.at = at; slot.tail_at = std::min(slot.tail_at, at); continue; }
        emit(off_event(off, note_at(t, off.key, false, int64_t(at))));
        off.on = false;
    }
    from_hand = hand;
}

void EngineHost::play_waiting(Slot& slot, uint64_t before) {
    auto& out = *slot.note_out;
    if (!out.count || slot.program_at >= before) return;
    const bool hand = from_hand;
    from_hand = false;
    slot.program_at = UINT64_MAX;
    unsigned gone = 0;
    while (gone < out.count && out.waiting[gone].frame < before) emit(out.waiting[gone++]);
    std::copy(out.waiting.begin() + gone, out.waiting.begin() + out.count, out.waiting.begin());
    out.count -= gone;
    if (out.count) slot.program_at = out.waiting[0].frame;
    from_hand = hand;
}

// The list in its own order: at one frame a key's off may follow its on there. MIDI out first, then the engine's calls
// among those the pass kept, after them at one frame, so a value is there before the note it was set for.
void EngineHost::play_notes(unsigned t, Slot& slot, bool now, int64_t start) {
    using Kind = NoteEvent::Kind;
    auto& list = *slot.notes;
    const bool hand = from_hand, muted = note_muted(t), deep = slot.freeze && slot.freeze->deep;
    unsigned count = 0;
    for (auto& e : list) {
        // Mute Notes (issue 27): nothing new, a repeat neither (what goes out by MIDI: out_wanted()).
        if (muted && e.kind == Kind::Slide) { e.kind = Kind::Off; e.key = e.from; e.pad = e.pad_from; }
        if ((muted || deep) && e.kind == Kind::On) e.sound = false;
        if (slot.freeze && !deep && e.sound && (e.kind == Kind::On || e.kind == Kind::Slide)) wake(slot); // a late repeat too
        count += e.sound;
        if (!e.midi) continue;
        const int64_t frame = std::max<int64_t>(0, (e.hand ? int64_t(frame_now) : start) + e.at);
        if (!e.hand) { // what comes before it; on its frame the offs, then a clip's program, then the notes
            const uint64_t before = uint64_t(frame) + (e.kind != Kind::Off);
            end_tails(t, before);
            play_waiting(slot, before);
        }
        from_hand = e.hand;
        const uint64_t at = note_at(t, e.key, e.hand, frame);
        const bool room = !midi_offs_held || std::any_of(midi_offs.begin(), midi_offs.end(), [](const auto& off) { return !off.on; });
        switch (e.kind) {
        case Kind::On: if (room) midi_note(t, e.key, e.velocity, at, -1); break; // else no off would be kept for it
        case Kind::Off:
            if (e.hand || e.tail <= 0) { midi_note_off(t, e.key, at); break; }
            for (auto& off : midi_offs)
                if (off.on && off.track == t && off.key == e.key && open(off)) { off.at = at + uint64_t(e.tail); slot.tail_at = std::min(slot.tail_at, off.at); }
            break;
        case Kind::Slide: // over each other, which a mono synth plays legato; a tie goes on (one that began muted goes out now)
            if (e.from == e.key && midi_hold(t, e.key, INT64_MAX, at)) break;
            if (room) midi_note(t, e.key, e.velocity, at, -1);
            if (e.from == e.key) break;
            if (e.hand || e.tail <= 0) { midi_note_off(t, e.from, note_at(t, e.from, e.hand, int64_t(at))); break; }
            for (auto& off : midi_offs)
                if (off.on && off.track == t && off.key == e.from && open(off)) { off.at = at + uint64_t(e.tail); slot.tail_at = std::min(slot.tail_at, off.at); }
            break;
        case Kind::Pressure: press_out(t, slot, unsigned(e.key), e.velocity, at); break;
        }
    }
    from_hand = hand;

    auto frame_of = [](const NoteEvent& e) { return uint16_t(std::max(e.at, 0)); }; // below 0: a MIDI track's, late
    auto call_of = [&](const NoteEvent& e) {
        EngineCall call;
        call.frame = frame_of(e);
        call.a = e.pad >= 0 && e.kind == Kind::Off ? pad_voice(e.pad) : e.key;
        switch (e.kind) {
        case Kind::On: return note_call(e.pad >= 0 ? e.pad : e.key, e.velocity, e.accent, e.step, call.frame);
        case Kind::Off: call.op = EngineCall::Op::NoteOff; break;
        case Kind::Slide: // a kit's by pad and pitch alone, so that the same of both goes on
            call.op = EngineCall::Op::Slide; call.a = e.pad >= 0 ? pad_voice(e.pad_from) : e.from; call.b = e.pad >= 0 ? pad_voice(e.pad) : e.key;
            call.c = e.velocity; call.flag = e.glide; call.x = e.accent < 0 ? 1 : e.accent; break;
        case Kind::Pressure: call.op = EngineCall::Op::Pressure; call.x = e.velocity / 127.0f; break;
        }
        return call;
    };
    if (now || slot.call_count + count > calls_a_block) {
        // Straight in; or more than the block has room for: all of it at the block's start, in order, as keep_call() does.
        const unsigned kept = now || slot.call_count > calls_a_block ? 0 : slot.call_count;
        unsigned k = 0;
        for (const auto& e : list) {
            if (!e.sound) continue;
            while (k < kept && slot.calls[k].frame <= frame_of(e)) make_call(t, slot, slot.calls[k++]);
            make_call(t, slot, call_of(e));
        }
        while (k < kept) make_call(t, slot, slot.calls[k++]);
        if (now) return;
        if (slot.call_count <= calls_a_block) calls_full.fetch_add(1, std::memory_order_relaxed);
        slot.call_count = calls_a_block + 1;
        return;
    }
    unsigned from = slot.call_count, to = slot.call_count += count; // from the back, in place
    for (const NoteEvent* e = list.end(); e != list.begin();) {
        --e;
        if (!e->sound) continue;
        while (from > 0 && slot.calls[from - 1].frame > frame_of(*e)) slot.calls[--to] = slot.calls[from - 1], --from;
        slot.calls[--to] = call_of(*e);
    }
}

// The engine's frames [at, at + frames) into its buffers; a kit's pads that go apart (Sidechain's key pad, Knob FX)
// into theirs at the same frames.
void EngineHost::render_engine(unsigned t, Slot& slot, unsigned at, unsigned frames) {
    if (slot.engine == &slot.sampler) {
        bool pad_key = keyed_pad == int(t);
        slot.sampler.set_key_pad(pad_key ? int(comp.key_pad()) : -1, pad_key ? key_pad_l + at : nullptr, pad_key ? key_pad_r + at : nullptr);
        slot.sampler.set_knob_out(knob_heard ? slot.knob_pad_l + at : nullptr, knob_heard ? slot.knob_pad_r + at : nullptr);
        for (unsigned b = 0; b < bus_count; ++b) slot.sampler.set_send_out(b, slot.pad_sends->l[b] + at, slot.pad_sends->r[b] + at);
        slot.sampler.set_stem_out(pad_stem_ring ? pad_stem_ring->pad_rows(t) : nullptr, pad_stem_rows.get(), block, at);
        for (unsigned n = 0; n < sub_count; ++n) slot.sampler.set_sub_out(n, slot.pad_subs->l[n] + at, slot.pad_subs->r[n] + at);
        if (slot.stock_knob_io) slot.sampler.set_stock_knob_out(slot.stock_knob_io->l + at, slot.stock_knob_io->r + at);
    }
    if (slot.engine->stereo()) slot.engine->render_stereo(slot.left + at, slot.right + at, frames);
    else slot.engine->render(slot.buffer + at, frames);
    if (slot.engine == &slot.sampler) {
        slot.knob_pad_fed |= slot.sampler.knob_fed(); slot.send_pad_fed |= slot.sampler.sends_fed(); slot.sub_pad_fed |= slot.sampler.subs_fed();
        slot.stock_knob_fed |= slot.sampler.stock_knob_fed();
    }
}

// A track's engine over the whole block (its job): in runs from one kept call to the next, each call made on its frame.
void EngineHost::play_calls(unsigned t, Slot& slot, unsigned frames) {
    unsigned count = slot.call_count > calls_a_block ? 0 : slot.call_count, at = 0, k = 0, cut = 0; // spilled: all made
    if (slot.freeze && !slot.awake) { // freeze plan F2b: a frozen track's engine asleep takes its calls, renders nothing
        while (k < count) make_call(t, slot, slot.calls[k++]);
        slot.call_count = 0;
        return;
    }
    while (at < frames) {
        while (k < count && slot.calls[k].frame <= at) make_call(t, slot, slot.calls[k++]);
        unsigned to = k < count ? std::min<unsigned>(slot.calls[k].frame, frames) : frames;
        if (split_cuts) { // tests: where the old way cut it too
            while (cut < cut_count && cuts[cut] <= at) ++cut;
            if (cut < cut_count) to = std::min<unsigned>(to, cuts[cut]);
        }
        render_engine(t, slot, at, to - at);
        at = to;
    }
    while (k < count) make_call(t, slot, slot.calls[k++]); // none: every call falls inside the block
    slot.call_count = 0;
}

void EngineHost::schedule_off(Slot& slot, int key, int32_t samples) {
    for (auto& off : slot.offs)
        if (off.key == key && !off.id) { off.samples = samples; return; } // a retrigger moves its end
    for (auto& off : slot.offs)
        if (off.key < 0) { off.key = key; off.samples = samples; off.id = 0; return; }
    engine_note_off(slot, key); // no room: end it now rather than hang
}

void EngineHost::cancel_off(Slot& slot, int key) {
    for (auto& off : slot.offs) if (off.key == key && !off.id) off.key = -1;
}

void EngineHost::run_offs(Slot& slot, unsigned frames) {
    for (auto& off : slot.offs) {
        if (off.key < 0) continue;
        if (off.id && is_kit(slot)) { // in its MIDI FX: the sound where it would end without them, the MIDI note on its frame
            if (off.samples > int32_t(frames)) { off.samples -= int32_t(frames); continue; }
            const int32_t at = int32_t(block_at);
            bool again = false; // its pad is hit again on this frame, which takes the end over: after that one's start
            for (const auto& e : *slot.notes)
                again |= e.at == at && e.id != off.id && (e.kind == NoteEvent::Kind::On || e.kind == NoteEvent::Kind::Slide) && pad_voice(e.pad) == off.key;
            end_note(slot, off.id, at + again, false, off.samples - again);
            continue;
        }
        if (off.id) { // in the track's MIDI FX: on its frame, so that a block's length changes nothing
            if (off.samples >= int32_t(frames)) off.samples -= int32_t(frames);
            else end_note(slot, off.id, int32_t(block_at) + off.samples);
            continue;
        }
        // Melodee lets go at the run the end falls in; the stock app (use_stock_pads()) on its frame (a run starts on
        // each tick, so on the tick a note ends).
        if (stock_pads && off.samples > 0) { off.samples -= int32_t(frames); continue; }
        if (!stock_pads) off.samples -= int32_t(frames);
        if (off.samples <= 0) {
            engine_note_off(slot, off.key);
            if (off.key == slot.held.key) slot.held = {}; // nothing took it over
            off.key = -1;
        }
    }
}

namespace {
// Nothing in the block: every sample under Effect::rest_floor (2^-95: a float under it has none of these three bits
// of its exponent set, so the bits of a whole block can be gathered and looked at once). The first that is not
// ends the look, so a sounding block costs a frame or two of it.
bool silent_block(const float* left, const float* right, unsigned frames, uint32_t counted = 0x70000000u) {
    if (!frames) return true;
    { // a sounding block nearly always shows at its ends: four samples, before the whole of it is read
        uint32_t ends[4];
        std::memcpy(&ends[0], left, 4); std::memcpy(&ends[1], right, 4);
        std::memcpy(&ends[2], left + frames - 1, 4); std::memcpy(&ends[3], right + frames - 1, 4);
        if ((ends[0] | ends[1] | ends[2] | ends[3]) & counted) return false;
    }
    unsigned f = 0;
    const uint64_t pairs = uint64_t(counted) << 32 | counted; // two samples to a word
    for (; f + 16 <= frames; f += 16) {
        uint64_t any = 0;
        for (unsigned g = 0; g < 16; g += 2) {
            uint64_t l, r;
            std::memcpy(&l, left + f + g, sizeof l); std::memcpy(&r, right + f + g, sizeof r);
            any |= l | r;
        }
        if (any & pairs) return false;
    }
    for (; f < frames; ++f) {
        uint32_t l, r;
        std::memcpy(&l, left + f, sizeof l); std::memcpy(&r, right + f, sizeof r);
        if ((l | r) & counted) return false;
    }
    return true;
}
// Every sample +0, its bits all clear: what such a block adds to a sum, at any gain that is not negative, is +0, and
// a sum that began at +0 is left as it was to the bit. (A -0 could come out of an effect; such a block is mixed as ever.)
bool zero_block(const float* left, const float* right, unsigned frames) { return silent_block(left, right, frames, 0xffffffffu); }
}

void EngineHost::run_chain(unsigned chain, float* left, float* right, unsigned frames) {
    if (fx[chain][0].kind() == EffectKind::None) return; // slots are packed from the front: nothing in it
    auto& nap = chain_rest[chain];
    // An effect's state was still moving a moment ago (a tail going down, a swing that turns something over): asked
    // again only every rest_retry blocks, as asking costs a copy of each effect.
    const bool waiting = nap.wait > 0;
    if (waiting) --nap.wait;
    bool quiet = chain_rests && !waiting && silent_block(left, right, frames); // so far down the chain: silence, and nothing moved but swings
    if (nap.asleep) {
        if (quiet && nap.stamp == chain_stamp(chain) && nap.quarter == effect_clock_now->quarter && nap.rate == dsp::sample_rate()) {
            for (auto& effect : fx[chain]) {
                if (effect.kind() == EffectKind::None) break;
                effect.rest(frames);
            }
            // What is under the floor is silence from here on: the mixer and the next chain see exactly nothing.
            if (!zero_block(left, right, frames)) { std::fill(left, left + frames, 0.0f); std::fill(right, right + frames, 0.0f); }
            return;
        }
        nap.asleep = false; // sound, or something about it changed: run as ever, and count its silence again
        nap.quiet = 0;
    }
    char why = waiting ? 's' : quiet ? 'q' : 'i';
    for (unsigned k = 0; k < max_slots; ++k) {
        auto& effect = fx[chain][k];
        if (effect.kind() == EffectKind::None) break;
        if (fx_key[chain][k]) { key_effect(chain, k, effect); quiet = false; why = 'p'; } // it hears another track
        if (effect.kind() == EffectKind::Plugin) { // the rack's plug-in for the entry it names; none yet: through
            quiet = false; why = 'p'; // a plug-in rests by its own gate
            auto* runner = runner_of(unsigned(effect.param(0)));
            if (runner && !effect.bypassed()) {
                const float* kl = nullptr; // its sidechain: what keys it, as a keyed Compressor hears it (key_buffers())
                const float* kr = nullptr;
                if (const unsigned key = fx_key[chain][k]; key && key < fx_key_count) key_buffers(chain, key, kl, kr);
                runner->set_key(kl, kr);
                runner->render(left, right, frames);
            }
            continue;
        }
        if (!quiet) { effect.process(left, right, frames); continue; }
        if (!effect.process_silent(left, right, frames)) { quiet = false; why = 's'; nap.wait = rest_retry; }
        else if (!silent_block(left, right, frames)) { quiet = false; why = 'o'; }
    }
    nap.why = why;
    if (!quiet) { nap.quiet = 0; return; }
    nap.quiet += frames;
    if (nap.quiet >= rest_after) {
        nap.asleep = true;
        nap.stamp = chain_stamp(chain); nap.quarter = effect_clock_now->quarter; nap.rate = dsp::sample_rate();
    }
}

// Roadmap P4: the frames chain `chain` holds its sound back: each plug-in's latency (its rate converter's in it) and
// each effect's (a Limiter looking ahead), bypassed ones left out (they pass the sound straight through).
unsigned EngineHost::chain_latency(unsigned chain) const {
    unsigned sum = 0;
    for (const auto& effect : fx[chain % mix_chain_count]) {
        if (effect.kind() == EffectKind::None) break;
        if (effect.kind() == EffectKind::Plugin) {
            const auto* runner = runner_of(unsigned(effect.param(0)));
            if (runner && !effect.bypassed()) sum += runner->latency();
        } else {
            sum += effect.latency();
        }
    }
    return sum;
}

// Roadmap P4, modulators. A new one (or one changed) keeps where its lanes stand when they are the same lanes
// (`keep_centers`: Motion may have them elsewhere); a lane it no longer moves goes back to where it stands.
void EngineHost::set_modulator(unsigned n, const Modulator& m, bool keep_centers) {
    auto& r = mod_runs[n % modulator_count];
    for (unsigned i = 0; i < modulator_targets; ++i) {
        const auto& was = r.m.targets[i];
        const auto& now = m.targets[i];
        bool same = was.used() && now.used() && was.track == now.track && was.param == now.param && was.pad == now.pad;
        if (was.used() && (!same || m.kind == ModKind::Off)) mod_write(was.track, was.param, was.pad, r.center[i]); // let go
        if (now.used()) {
            if (!same || !keep_centers) r.center[i] = now.own;
            r.own[i] = now.own;
            r.fresh[i] = true;
        }
    }
    if (r.m.kind != m.kind || r.m.shape != m.shape) { r.last = 0; r.next = 0; }
    r.m = m;
    mods_on = false;
    for (const auto& run : mod_runs) mods_on |= run.m.kind != ModKind::Off && run.m.target_count();
}

void EngineHost::mod_note(unsigned t, unsigned param, unsigned pad, int value, bool own) {
    bool pad_lane = pad_param_of(param) >= 0;
    for (auto& r : mod_runs)
        for (unsigned i = 0; i < modulator_targets; ++i) {
            const auto& g = r.m.targets[i];
            if (!g.used() || g.track != t || g.param != param || (pad_lane && g.pad != pad)) continue;
            r.center[i] = value;
            if (own) r.own[i] = value;
            r.fresh[i] = true;
        }
}

void EngineHost::mod_note_any(unsigned param, int value, bool own) {
    for (auto& r : mod_runs)
        for (unsigned i = 0; i < modulator_targets; ++i) {
            const auto& g = r.m.targets[i];
            if (!g.used() || g.param != param) continue;
            r.center[i] = value;
            if (own) r.own[i] = value;
            r.fresh[i] = true;
        }
}

void EngineHost::mod_back(unsigned t, int param, unsigned pad) {
    for (auto& r : mod_runs)
        for (unsigned i = 0; i < modulator_targets; ++i) {
            const auto& g = r.m.targets[i];
            if (!g.used() || (g.track != t && !is_master_lane(g.param))) continue;
            if (param >= 0 && (g.param != unsigned(param) || (pad_param_of(g.param) >= 0 && g.pad != pad))) continue;
            r.center[i] = r.own[i];
            r.fresh[i] = true;
        }
}

// A modulated value to its lane, as Motion would write it, telling no modulator (at a block's start: straight in).
void EngineHost::mod_write(unsigned t, unsigned param, unsigned pad, int value) {
    auto& slot = slots[t % track_count];
    if (is_flex_lane(param) || is_mute_lane(param)) return; // Flex Beat's and the track's mute: Motion's only
    if (is_strip_lane(param)) { move_strip(t % track_count, param, value); return; } // a modulator's swing: Stop leaves it
    if (is_mix_lane(param)) {
        bool mix = slot.mix_moved, master = slot.master_moved; // a modulator's swing is not Motion's: Stop leaves it be
        move_mix(t, slot, param, value);
        slot.mix_moved = mix; slot.master_moved = master;
        return;
    }
    if (param == motion_wheel) { if (slot.engine) engine_wheel(slot, std::clamp(value / 127.0f, 0.0f, 1.0f)); return; }
    if (param == motion_bend) { if (slot.engine) engine_bend(slot, std::clamp(value / 64.0f, -1.0f, 1.0f)); return; }
    if (param == motion_cc || param == motion_pressure) return; // issue 66: not a modulator's (nor is pressure)
    if (int which = pad_param_of(param); which >= 0) {
        if (slot.kind == EngineKind::Sampler || slot.kind == EngineKind::Keygroup) slot.sampler.move_pad(pad % sampler_pads, PadParam(which), value);
        return;
    }
    if (param >= motion_fx_base) {
        unsigned k = (param - motion_fx_base) / effect_params, q = (param - motion_fx_base) % effect_params;
        if (k < max_slots) fx[t % track_count][k].set_param(q, value);
        return;
    }
    if (slot.engine && param < max_params) engine_param(slot, int(param), value);
}

// Each block's start: every modulator a step on (an LFO's cycle, free or on the song's clock; a follower's level of
// what its source played the block before), and its lanes written where they stand plus its swing, when that moved.
void EngineHost::run_modulators(unsigned frames) {
    for (unsigned n = 0; n < modulator_count; ++n) {
        auto& r = mod_runs[n];
        const auto& m = r.m;
        if (m.kind == ModKind::Off || !m.target_count()) { mod_now[n].store(0, std::memory_order_relaxed); continue; }
        bool follower = m.kind == ModKind::Follower;
        if (follower) {
            unsigned s = m.source % (track_count + bus_count);
            const float* l = s < track_count ? slots[s].left : bus_l[s - track_count];
            const float* rr = s < track_count ? slots[s].right : bus_r[s - track_count];
            float peak = 0;
            if (s >= track_count || slots[s].engine)
                for (unsigned f = 0; f < frames; ++f) peak = std::max(peak, std::max(std::fabs(l[f]), std::fabs(rr[f])));
            double ms = peak > r.env ? follower_attack_ms(m.attack) : follower_release_ms(m.release);
            float k = float(1 - std::exp(-double(frames) / std::max(1.0, ms * 0.001 * dsp::sample_rate())));
            r.env += (peak - r.env) * k;
            r.value = std::min(1.0f, r.env * 2);
        } else {
            double before = r.phase;
            if (m.sync) r.phase = fx_clock->beats / lfo_division_quarters(m.division);
            else r.phase += lfo_hertz(m.rate) * frames / dsp::sample_rate();
            if (std::floor(r.phase) != std::floor(before)) { // a new cycle: a new random value for S&H and Drift
                mod_seed ^= mod_seed << 13; mod_seed ^= mod_seed >> 17; mod_seed ^= mod_seed << 5;
                r.last = r.next;
                r.next = float(mod_seed % 20001) / 10000.0f - 1.0f;
            }
            if (!m.sync && r.phase >= 1) r.phase -= std::floor(r.phase);
            r.value = lfo_value(m.shape, r.phase, r.last, r.next);
        }
        mod_now[n].store(r.value, std::memory_order_relaxed);
        for (unsigned i = 0; i < modulator_targets; ++i) {
            const auto& g = m.targets[i];
            if (!g.used()) continue;
            int v = modulated(g, r.center[i], r.value, follower);
            if (v == r.written[i] && !r.fresh[i]) continue;
            mod_write(g.track, g.param, g.pad, v);
            r.written[i] = v; r.fresh[i] = false;
        }
    }
}

// Roadmap P4, keyed Compressors and Gates, at each block's start: which tracks wait for the tracks keying them, and
// which sources' outputs are kept for the next block. A track keyed by a track that itself waits hears it a block late.
void EngineHost::plan_keys() {
    keyed_track.fill(false);
    key_sources = 0;
    for (unsigned n = 0; n < mix_chain_count; ++n)
        for (unsigned k = 0; k < max_slots; ++k) {
            if (fx[n][k].kind() == EffectKind::None) break;
            unsigned key = fx_key[n][k];
            if (!key || !fx_key_takes(uint8_t(fx[n][k].kind()))) continue;
            key_sources |= 1u << (key - 1); // tracks 0-15, buses 16-19, submixes 20-27
            if (n < track_count && fx_key_is_track(key) && key - 1 != n) keyed_track[n] = true;
        }
    for (unsigned n = 0; n < track_count; ++n) { // a track's strip whose compressor another channel keys
        if (!strip_keyed(n)) continue;
        const unsigned key = strips[n].values().comp_key;
        key_sources |= 1u << (key - 1);
        if (fx_key_is_track(key)) keyed_track[n] = true;
    }
    for (unsigned s = 0; s < sub_count; ++s) // a submix's strip: after every track, so a track's key is heard at once
        if (strip_keyed(strip_sub(s))) key_sources |= 1u << (strips[strip_sub(s)].values().comp_key - 1);
    for (unsigned b = 0; b < bus_count; ++b) // a bus's strip, and the input's: after the tracks and the submixes too
        if (strip_keyed(bus_chain(b))) key_sources |= 1u << (strips[bus_chain(b)].values().comp_key - 1);
    if (strip_keyed(strip_input)) key_sources |= 1u << (strips[strip_input].values().comp_key - 1);
}

bool EngineHost::strip_keyed(unsigned n) const {
    const Strip& v = strips[n % strip_channels].values();
    const bool itself = (n < track_count && v.comp_key == fx_key_track(n)) || (n >= strip_sub(0) && v.comp_key == fx_key_sub(n - strip_sub(0)))
                     || (n >= track_count && n < master_chain && v.comp_key == fx_key_bus(n - track_count));
    return v.comp_on && v.comp_amount && v.comp_key && v.comp_key < fx_key_count && !itself;
}

// The key effect `slot` of `chain` hears now: a track this block when its chain has run (every track before a bus's or
// the master's chain; one that does not wait before a waiting track's), else that source the block before.
void EngineHost::key_effect(unsigned chain, unsigned slot, Effect& effect) {
    unsigned key = fx_key[chain][slot];
    if (!fx_keyable(uint8_t(effect.kind())) || !key || key >= fx_key_count) return;
    const float* l = nullptr;
    const float* r = nullptr;
    key_buffers(chain, key, l, r);
    effect.set_key(l, r);
}

void EngineHost::key_buffers(unsigned chain, unsigned key, const float*& l, const float*& r) {
    unsigned source = key - 1;
    if (chain == input_chain) {
        if (input_first) { // before the tracks (Monitor through an audio track): what its key played the block before
            const bool none = fx_key_is_track(key) && !slots[source].engine;
            l = none ? silence_block : key_prev_l[source].data(); r = none ? silence_block : key_prev_r[source].data();
            return;
        }
        chain = master_chain; // it runs just before the master's
    }
    if (fx_key_is_track(key)) {
        unsigned t = source;
        bool now = slots[t].engine && ((chain >= track_count && chain <= master_chain) || is_sub_chain(chain)
                                       || (chain < track_count && keyed_track[chain] && !keyed_track[t] && t != chain));
        if (now) { l = slots[t].left; r = slots[t].right; return; }
        if (!slots[t].engine) { l = r = silence_block; return; }
    } else if (fx_key_is_sub(key)) { // the buses' and the master's chains run after the submixes
        if (chain >= track_count && chain <= master_chain) { l = sub_l[key - fx_keys]; r = sub_r[key - fx_keys]; return; }
    } else if (chain == master_chain) {
        unsigned b = source - track_count;
        l = bus_l[b]; r = bus_r[b];
        return;
    }
    l = key_prev_l[source].data(); r = key_prev_r[source].data();
}

// What each key source played this block (a track after its chain, a bus after its chain), for keys a block late.
void EngineHost::keep_keys(unsigned frames) {
    for (unsigned s = 0; s < track_count + bus_count + sub_count; ++s) {
        if (!((key_sources >> s) & 1)) continue;
        const unsigned u = s - track_count - bus_count; // a submix's
        const float* l = s < track_count ? slots[s].left : s < track_count + bus_count ? bus_l[s - track_count] : sub_l[u];
        const float* r = s < track_count ? slots[s].right : s < track_count + bus_count ? bus_r[s - track_count] : sub_r[u];
        bool silent = s < track_count && !slots[s].engine;
        for (unsigned f = 0; f < frames; ++f) { key_prev_l[s][f] = silent ? 0.0f : l[f]; key_prev_r[s][f] = silent ? 0.0f : r[f]; }
    }
}

// Roadmap P4, plug-in delay compensation, at each block's start: every track and loop track meets the latest of them
// as it leaves its chain (a PLUGIN track's instrument and its chain); the direct mix waits for the latest bus or Knob
// FX, and each of those for the latest; the master's chain delays everything alike. Kits' pads into Knob FX and the
// Sidechain's key pad leave their track before its chain, so they wait as long as the latest track. Nothing
// allocates: the lines were made at start and only change where they read.
void EngineHost::plan_compensation() {
    Compensation plan;
    std::array<unsigned, track_count> own {}, through {}; // through: its submix's chain after it (the mixer)
    for (unsigned t = 0; t < track_count; ++t) {
        const auto& slot = slots[t];
        if (!slot.engine) continue;
        if (slot.out) through[t] = chain_latency(sub_chain(slot.out - 1));
        unsigned engine_own = slot.engine == &slot.plugin && slot.plugin.attached() ? slot.plugin.attached()->latency() : 0;
        if (slot.fx_notes && !is_midi(t)) engine_own += slot.note_fx->latency(); // its MIDI FX plug-ins'
        pdc_engines[t].store(engine_own, std::memory_order_relaxed);
        own[t] = chain_latency(t) + engine_own;
        // Freeze plan F2b: a print starts on its pattern's first tick, its track's latency taken out; at Pre FX the
        // chain after it is still late by its own.
        if (slot.freeze && slot.freeze->clips[slot.pattern % pattern_count]) own[t] = slot.freeze->tap == PrintTap::PostFx ? 0 : chain_latency(t);
        plan.tracks = std::max(plan.tracks, own[t] + through[t]);
        if (slot.engine == &slot.sampler) // its pads sent to a submix: that submix's chain late
            for (unsigned routes = slot.sampler.routes(); routes; routes &= routes - 1)
                plan.tracks = std::max(plan.tracks, chain_latency(sub_chain(unsigned(__builtin_ctz(routes)))));
    }
    std::array<unsigned, loop_tracks> loop_own {};
    if (loops.on())
        for (unsigned n = 0; n < loop_tracks; ++n) { loop_own[n] = chain_latency(loop_chain(n)); plan.tracks = std::max(plan.tracks, loop_own[n]); }
    std::array<unsigned, bus_count> bus_own {};
    for (unsigned b = 0; b < bus_count; ++b) { bus_own[b] = chain_latency(bus_chain(b)); plan.returns = std::max(plan.returns, bus_own[b]); }
    unsigned knob_own = knob.kind() != EffectKind::None ? knob.latency() : 0;
    plan.returns = std::max(plan.returns, knob_own);
    plan.master = chain_latency(master_chain);
    constexpr unsigned reach = CompensationLines::most - block;
    plan.tracks = std::min(plan.tracks, reach); plan.returns = std::min(plan.returns, reach);
    plan.total = plan.tracks + plan.returns + plan.master;
    // Every track meets the latest where the master sums them: one going straight there waits for the slowest
    // submix too (a track's own sends and Knob FX's share leave before its submix, so that much early).
    for (unsigned t = 0; t < track_count; ++t) plan.delay[CompensationLines::track0 + t] = plan.tracks - std::min(own[t] + through[t], plan.tracks);
    for (unsigned n = 0; n < loop_tracks; ++n) plan.delay[CompensationLines::loop0 + n] = plan.tracks - std::min(loop_own[n], plan.tracks);
    for (unsigned b = 0; b < bus_count; ++b) plan.delay[CompensationLines::bus0 + b] = plan.returns - std::min(bus_own[b], plan.returns);
    plan.delay[CompensationLines::knob] = plan.returns - knob_own;
    plan.delay[CompensationLines::direct] = plan.delay[CompensationLines::aside] = plan.delay[CompensationLines::key] = plan.returns;
    plan.delay[CompensationLines::knob_pads] = plan.delay[CompensationLines::key_pad] = plan.tracks;
    for (unsigned b = 0; b < bus_count; ++b) plan.delay[CompensationLines::pad_sends0 + b] = plan.tracks; // they leave before the chain
    // Kits' pads sent to a submix leave before their chain too: as late as the tracks that go into that submix.
    for (unsigned n = 0; n < sub_count; ++n) plan.delay[CompensationLines::pad_subs0 + n] = plan.tracks - std::min(chain_latency(sub_chain(n)), plan.tracks);
    // On while anything is late, and for one block after it all came back to none (the lines ease back).
    bool late = plan.tracks || plan.returns;
    plan.on = late || (pdc.on && (pdc.tracks || pdc.returns));
    pdc = plan;
    pdc_total.store(plan.total, std::memory_order_relaxed);
    pdc_master.store(plan.master, std::memory_order_relaxed);
    for (unsigned t = 0; t < track_count; ++t) pdc_tracks[t].store(own[t], std::memory_order_relaxed);
    for (unsigned b = 0; b < bus_count; ++b) pdc_buses[b].store(bus_own[b], std::memory_order_relaxed);
}

// The rack's plug-ins, each into its entry; the one it replaces goes back to be freed (held in limbo while the queue
// is full; with limbo full too the offer waits in its queue for the next block).
void EngineHost::take_plugins() {
    for (auto& q : plugin_limbo) if (q && retired_plugins.push(q)) q = nullptr;
    PluginOffer offer;
    while (true) {
        bool room = false;
        for (auto q : plugin_limbo) room |= q == nullptr;
        if (!room || !plugin_offers.pop(offer)) break;
        if (offer.entry >= max_plugins) continue;
        PluginRunner* old = runners[offer.entry];
        runners[offer.entry] = offer.runner;
        for (auto& slot : slots) { // before the old one may be freed
            give_runners(slot);
            if (slot.kind == EngineKind::Plugin && slot.plugin_entry == offer.entry) slot.plugin.attach(offer.runner);
            else if (slot.plugin.attached() == old && old) slot.plugin.attach(nullptr);
        }
        if (old && !retired_plugins.push(old))
            for (auto& q : plugin_limbo) if (!q) { q = old; break; }
    }
}

// Back to the track's own values once motion has moved them.
void EngineHost::restore(Slot& slot) {
    if (slot.fx_moved) {
        unsigned t = unsigned(&slot - slots.data());
        for (unsigned k = 0; k < max_slots; ++k)
            for (unsigned q = 0; q < effect_params; ++q) fx[t][k].set_param(q, slot.fx_base[k][q]);
        slot.fx_moved = false;
    }
    if (slot.kind == EngineKind::Sampler || slot.kind == EngineKind::Keygroup) { // a kit pad's own values (a keygroup's sound's), if motion moved them
        EngineCall call;
        call.op = EngineCall::Op::RestorePads;
        if (!keep_call(slot, call)) slot.sampler.restore_pads();
    }
    if (slot.pad_mutes_moved) { // issue 32: the kit's pad mutes back as set
        for (unsigned pad = 0; pad < sampler_pads; ++pad) {
            bool own = (slot.pad_mutes[pad / 64] >> (pad % 64)) & 1;
            if (slot.sampler.pad_muted(pad) != own) pad_mute_call(slot, pad, own);
        }
        slot.pad_mutes_moved = false;
    }
    if (slot.mute_moved) put_track_mute(unsigned(&slot - slots.data()), slot.mute_own, false); // issue 179: the track's mute back as set
    for (auto& l : slot.locks) l.param = -1; // locks end with everything they moved
    slot.locks_on = 0;
    for (auto& r : slot.ramps) r.param = -1; // and ramps
    slot.ramps_on = 0;
    if (mods_on) mod_back(unsigned(&slot - slots.data())); // roadmap P4: modulators swing around the values as set again
    if (slot.strip_moved) { // the mixer's strip back as set (it glides there)
        strips[unsigned(&slot - slots.data())].set(strip_set_by[unsigned(&slot - slots.data())]);
        slot.strip_moved = false;
    }
    if (slot.mix_moved) { // roadmap P4: the strip back where it was set
        set_level(slot, slot.mix_level); set_pan(slot, slot.mix_pan);
        for (unsigned b = 0; b < bus_count; ++b) slot.sends[b] = slot.mix_sends[b] / 100.0f;
        slot.mix_moved = false;
    }
    if (slot.master_moved) { // and the master's chain and returns
        for (unsigned k = 0; k < max_slots; ++k) for (unsigned q = 0; q < effect_params; ++q) fx[master_chain][k].set_param(q, master_base[k][q]);
        for (unsigned b = 0; b < bus_count; ++b) returns[b] = returns_base[b] / 100.0f;
        slot.master_moved = false;
    }
    restore_flex(unsigned(&slot - slots.data())); // and Flex Beat
    if (slot.wheel_moved) engine_wheel(slot, slot.wheel); // the mod wheel, back where the fader left it
    slot.wheel_moved = false;
    if (slot.bend_moved) engine_bend(slot, slot.bend); // and the pitch bend
    slot.bend_moved = false;
    if (!slot.moved || !slot.engine) return;
    for (unsigned p = 0; p < max_params; ++p) engine_param(slot, int(p), slot.base[p]);
    slot.moved = false;
}

// Motion at tick `at` of the track's pattern (roadmap P1: the pattern's own, at
// tick resolution): each lane starts the pattern at the track's own value,
// then follows its points; a lock holds for its ticks, then its lane goes
// back to what it holds as recorded there (else the track's own value). A
// ramp moves its lane a little each tick on its way to the lane's next point
// (not while a lock holds the lane). Played from anywhere but the tick after
// the last (a Locate, an edit loop, a track playing its steps in another
// order), the ramps are worked out afresh where it lands.
void EngineHost::play_motion(unsigned t, Slot& slot, const Pattern& pattern, uint32_t from, uint32_t to, bool top) {
    const uint32_t at = from; // a tick of a directed track plays [from, to) of its pattern (directed())
    if (top) {
        // Flex Beat across the loop point: a One Shot this lane began plays its bar out, a Loop only when the lane picks
        // the same pad on the start (then it plays on, not begun again).
        const bool flexing = flex_by == int(t) && !stock_flex && flex_pad && flex.on();
        const MotionPoint* first = from == 0 ? pattern.point_at(0, motion_flex, 0) : nullptr;
        flex_keep = flex_pad && flex.on() && flex_mode && !stock_flex && first && first->value == int(flex_pad);
        const bool held = flexing && (!flex_mode || flex_keep);
        if (held) flex_by = -1;
        restore(slot);
        if (held) flex_by = int(t);
        // A lane whose first point was set by hand holds its value from the start, as planned beforehand (played_pattern()).
        // A pattern not planned (or edited since) plays no ramps: its points hold, as in builds before ramps.
        if (pattern.ramps_planned())
            for (uint32_t n : pattern.ramp_plan.leads)
                if (n < pattern.motion.size()) move_lane(t, slot, pattern.motion[n].param, pattern.motion[n].pad, pattern.motion[n].value);
    }
    if (!top && at != slot.motion_at + 1) slot.ramps_stale = true; // a jump: the ramps where it lands
    slot.motion_at = at;
    if (slot.ramps_stale) reseed_ramps(t, slot, pattern, at);
    unsigned ramps_left = slot.ramps_on; // the ramps playing, no further than the last of them
    for (size_t k = 0; k < slot.ramps.size() && ramps_left; ++k) {
        auto& r = slot.ramps[k];
        if (r.param < 0) continue;
        --ramps_left;
        if (at <= r.from || at > r.to) { r.param = -1; --slot.ramps_on; continue; } // left (on its end tick its point ends it)
        int value = Pattern::ramp_value(r.from, r.a, r.to, r.b, at);
        if (value == r.last) continue;
        bool locked = false;
        for (const auto& l : slot.locks) locked |= l.param == r.param && l.pad == r.pad;
        if (locked) continue;
        r.last = value;
        move_lane(t, slot, unsigned(r.param), r.pad, value);
    }
    if (slot.locks_on)
        for (auto& l : slot.locks) {
            if (l.param < 0 || --l.left > 0) continue;
            unsigned param = unsigned(l.param), pad = l.pad;
            l.param = -1; --slot.locks_on;
            constexpr int none = INT32_MIN;
            int value = pattern.lane_value(at, param, pad, none);
            if (value == none) restore_lane(t, slot, param, pad);
            else move_lane(t, slot, param, pad, value);
            for (auto& r : slot.ramps) // a ramp under the lock goes on from there (not sending that value again)
                if (r.param == int(param) && r.pad == pad) r.last = value;
        }
    for (size_t n = pattern.motion_lower(from); n < pattern.motion.size() && pattern.motion[n].tick < to; ++n) {
        const auto& m = pattern.motion[n];
        bool reached = false; // a ramp on its lane got to its value already (a value spans several ticks): not sent again
        if (!m.lock() && slot.ramps_on) // a point ends any ramp on its lane
            for (auto& r : slot.ramps)
                if (r.param == m.param && r.pad == m.pad) { reached = r.last == m.value; r.param = -1; --slot.ramps_on; }
        if (!reached) move_lane(t, slot, m.param, m.pad, m.value);
        if (!m.lock()) {
            if (!m.ramp || !pattern.ramps_planned()) continue; // a ramp starts another, as planned (played_pattern())
            size_t to = pattern.planned_ramp_end(n);
            if (to >= pattern.motion.size()) continue;
            for (auto& r : slot.ramps)
                if (r.param < 0) { r = {int16_t(m.param), m.pad, m.tick, pattern.motion[to].tick, m.value, pattern.motion[to].value, m.value}; ++slot.ramps_on; break; }
            continue;
        }
        bool again = false; // a lock already on this lane starts over; else a free one
        for (auto& l : slot.locks)
            if (l.param == m.param && l.pad == m.pad) { l.left = m.hold; again = true; }
        if (again) continue;
        for (auto& l : slot.locks)
            if (l.param < 0) { l = {int16_t(m.param), m.pad, m.hold}; ++slot.locks_on; break; }
    }
}

// The pattern playing came again (an edit) while its ramps ran: the ramps the new copy has running at `at` take
// over (from where their lines are now), and a lane whose ramp is gone goes where the new copy has it (as a lock's
// end does). Once per copy, bounded by its points; nothing allocated.
void EngineHost::reseed_ramps(unsigned t, Slot& slot, const Pattern& pattern, uint32_t at) {
    slot.ramps_stale = false;
    const bool ramps = pattern.ramps_planned() && !pattern.ramp_plan.ends.empty(); // the new copy has ramps at all
    if (!ramps && !slot.ramps_on) return; // none ran and none run: nothing to work out (most patterns, every edit)
    std::array<Slot::Ramp, motion_ramps_at_once> was = slot.ramps;
    for (auto& r : slot.ramps) r.param = -1;
    slot.ramps_on = 0;
    for (size_t n = 0; ramps && n < pattern.motion.size() && pattern.motion[n].tick < at; ++n) { // ramps begun before `at`
        const auto& m = pattern.motion[n];
        if (!m.ramp || m.lock()) continue;
        size_t to = pattern.planned_ramp_end(n);
        if (to >= pattern.motion.size() || pattern.motion[to].tick <= at) continue; // over by now (one per lane holds `at`)
        Slot::Ramp next {int16_t(m.param), m.pad, m.tick, pattern.motion[to].tick, m.value, pattern.motion[to].value, INT32_MIN};
        for (const auto& old : was) // the same line as before: where it got to stands (nothing sent again)
            if (old.param == next.param && old.pad == next.pad && old.from == next.from && old.to == next.to && old.a == next.a && old.b == next.b)
                next.last = old.last;
        for (auto& r : slot.ramps)
            if (r.param < 0) { r = next; ++slot.ramps_on; break; }
    }
    for (const auto& old : was) { // a lane that was ramping and is no more: where the new copy has it
        if (old.param < 0) continue;
        bool still = false;
        for (const auto& r : slot.ramps) still |= r.param == old.param && r.pad == old.pad;
        if (still) continue;
        bool locked = false;
        for (const auto& l : slot.locks) locked |= l.param == old.param && l.pad == old.pad;
        if (locked) continue; // the lock's end puts it right
        constexpr int none = INT32_MIN;
        int value = pattern.lane_value(at, unsigned(old.param), old.pad, none);
        if (value == none) restore_lane(t, slot, unsigned(old.param), old.pad);
        else move_lane(t, slot, unsigned(old.param), old.pad, value);
    }
}

void EngineHost::set_level(Slot& slot, int level) { slot.gain = level_gain(level); }
void EngineHost::set_pan(Slot& slot, int pan) { pan_sides(pan, slot.pan_left, slot.pan_right); }

// Melodee's pan: cos and sin of the pan's quarter turn (pan_balance makes the centre about unity). The stock app's
// (use_stock_output()): a balance, the near side 1 and the far side 2 (0.5 - |p - 0.5|) of p 0..1, the centre 1 exactly.
void EngineHost::pan_sides(int pan, float& left, float& right) const {
    if (stock_output) {
        const float p = float(std::clamp<int>(pan, -50, 50) + 50) / 100.0f;
        left = p <= 0.5f ? 1.0f : 2.0f * (1.0f - p);
        right = p >= 0.5f ? 1.0f : 2.0f * p;
        return;
    }
    float angle = (std::clamp<int>(pan, -50, 50) + 50) / 100.0f * dsp::pi / 2;
    left = std::cos(angle); right = std::sin(angle);
}

void EngineHost::use_stock_output() {
    stock_output = true;
    for (auto& slot : slots) set_pan(slot, slot.mix_pan);
    for (auto& sub : submixes) pan_sides(sub.pan, sub.pan_left, sub.pan_right);
}

// Roadmap P4: Motion on the mix. The track's strip eases there as a turned knob does (Ease); the master's chain and
// the returns as set from the shell.
void EngineHost::move_mix(unsigned, Slot& slot, unsigned param, int value) {
    if (param == motion_level) { set_level(slot, value); slot.mix_moved = true; }
    else if (param == motion_pan) { set_pan(slot, value); slot.mix_moved = true; }
    else if (param < motion_master_fx_base) { slot.sends[(param - motion_send(0)) % bus_count] = std::clamp(value, 0, 100) / 100.0f; slot.mix_moved = true; }
    else if (param < motion_return_base) {
        unsigned k = (param - motion_master_fx_base) / effect_params, q = (param - motion_master_fx_base) % effect_params;
        if (k < max_slots) { fx[master_chain][k].set_param(q, value); slot.master_moved = true; }
    } else {
        returns[(param - motion_return_base) % bus_count] = std::clamp(value, 0, 100) / 100.0f;
        slot.master_moved = true;
    }
}

// The mixer: one value of track `t`'s strip moved by Motion (or a modulator), or back as set. It glides there as a
// turned knob does (ChannelStrip).
void EngineHost::move_strip(unsigned t, unsigned param, int value) {
    Strip v = strips[t].values();
    strip_set(v, strip_lane_part(param), value);
    strips[t].set(v);
}

void EngineHost::restore_strip(unsigned t, unsigned param) {
    move_strip(t, param, strip_get(strip_set_by[t], strip_lane_part(param)));
}

void EngineHost::restore_mix(Slot& slot, unsigned param) {
    if (param == motion_level) set_level(slot, slot.mix_level);
    else if (param == motion_pan) set_pan(slot, slot.mix_pan);
    else if (param < motion_master_fx_base) { unsigned b = (param - motion_send(0)) % bus_count; slot.sends[b] = slot.mix_sends[b] / 100.0f; }
    else if (param < motion_return_base) {
        unsigned k = (param - motion_master_fx_base) / effect_params, q = (param - motion_master_fx_base) % effect_params;
        if (k < max_slots) fx[master_chain][k].set_param(q, master_base[k][q]);
    } else {
        unsigned b = (param - motion_return_base) % bus_count;
        returns[b] = returns_base[b] / 100.0f;
    }
}

void EngineHost::move_lane(unsigned t, Slot& slot, unsigned param, unsigned pad, int value) {
    if (is_flex_lane(param)) { move_flex(t, param, value); return; }
    if (is_mute_lane(param)) { put_track_mute(t, value != 0, true); return; } // issue 179
    if (mods_on) { if (is_master_lane(param)) mod_note_any(param, value, false); else mod_note(t, param, pad, value, false); } // roadmap P4: modulated around it
    if (is_strip_lane(param)) { move_strip(t, param, value); slot.strip_moved = true; return; } // the mixer
    if (is_mix_lane(param)) { move_mix(t, slot, param, value); return; } // roadmap P4
    if (param == motion_wheel) { // the mod wheel's lane (parity phase 8)
        if (slot.engine) { engine_wheel(slot, std::clamp(value / 127.0f, 0.0f, 1.0f)); slot.wheel_moved = true; }
        return;
    }
    if (param == motion_bend) { // a plug-in track's pitch bend lane
        if (slot.engine) { engine_bend(slot, std::clamp(value / 64.0f, -1.0f, 1.0f)); slot.bend_moved = true; }
        return;
    }
    if (param == motion_pad_mute) { // issue 32: a kit pad's mute
        if (slot.kind == EngineKind::Sampler || slot.kind == EngineKind::Keygroup) { pad_mute_call(slot, pad % sampler_pads, value != 0); slot.pad_mutes_moved = true; }
        return;
    }
    if (param == motion_cc) { // issue 66: a controller, as MIDI in's (in order with the notes)
        if (slot.kind == EngineKind::Sampler || slot.kind == EngineKind::Keygroup) {
            EngineCall call;
            call.op = EngineCall::Op::Control; call.a = int32_t(pad & 0x7f); call.b = std::clamp(value, 0, 127);
            if (!keep_call(slot, call)) make_call(t, slot, call);
            note_control(slot, 0xb0, call.a, call.b);
        }
        return;
    }
    if (param == motion_pressure) { press_key(t, slot, pad, value, seq_frame()); return; } // a held note's pressure, as taken
    if (param >= motion_pad_base) { // a kit pad's own value (a keygroup's sound's)
        if (slot.kind == EngineKind::Sampler || slot.kind == EngineKind::Keygroup) {
            EngineCall call;
            call.op = EngineCall::Op::MovePad; call.a = int32_t(pad); call.b = int32_t(param - motion_pad_base); call.c = value;
            if (!keep_call(slot, call)) slot.sampler.move_pad(pad, PadParam(param - motion_pad_base), value);
        }
        return;
    }
    if (param >= motion_fx_base) { // one of the track's effects
        unsigned k = (param - motion_fx_base) / effect_params, q = (param - motion_fx_base) % effect_params;
        if (k < max_slots) { fx[t][k].set_param(q, value); slot.fx_moved = true; }
        return;
    }
    if (!slot.engine) return;
    engine_param(slot, int(param), value);
    if (slot.kind == EngineKind::Midi) midi_param(t, int(param), value, seq_frame()); // a CC lane plays out
    slot.moved = true;
}

void EngineHost::restore_lane(unsigned t, Slot& slot, unsigned param, unsigned pad) {
    if (param == motion_flex) { if (flex_by == int(t)) { pick_flex(0); flex_by = -1; } return; }
    if (param == motion_flex_mix) { if (flex_mix_by == int(t)) { set_flex_mix(flex_mix_own); flex_mix_by = -1; } return; }
    if (is_mute_lane(param)) { put_track_mute(t, slot.mute_own, false); return; } // issue 179
    if (mods_on) mod_back(t, int(param), pad); // roadmap P4: modulated around its own again
    if (is_strip_lane(param)) { restore_strip(t, param); return; } // the mixer
    if (is_mix_lane(param)) { restore_mix(slot, param); return; } // roadmap P4
    if (param == motion_wheel) { engine_wheel(slot, slot.wheel); return; }
    if (param == motion_bend) { engine_bend(slot, slot.bend); return; }
    if (param == motion_cc) return; // issue 66: the controller stays where the lane left it, as a knob would
    if (param == motion_pressure) { press_key(t, slot, pad, 0, seq_frame()); return; } // the key let go
    if (param == motion_pad_mute) { // issue 32: the pad's mute as set
        if (slot.kind == EngineKind::Sampler || slot.kind == EngineKind::Keygroup) pad_mute_call(slot, pad % sampler_pads, (slot.pad_mutes[pad % sampler_pads / 64] >> (pad % 64)) & 1);
        return;
    }
    if (param >= motion_pad_base) {
        if (slot.kind == EngineKind::Sampler || slot.kind == EngineKind::Keygroup) {
            EngineCall call;
            call.op = EngineCall::Op::RestorePad; call.a = int32_t(pad); call.b = int32_t(param - motion_pad_base);
            if (!keep_call(slot, call)) slot.sampler.restore_pad(pad, PadParam(param - motion_pad_base));
        }
        return;
    }
    if (param >= motion_fx_base) {
        unsigned k = (param - motion_fx_base) / effect_params, q = (param - motion_fx_base) % effect_params;
        if (k < max_slots) fx[t][k].set_param(q, slot.fx_base[k][q]);
        return;
    }
    if (!slot.engine || param >= max_params) return;
    engine_param(slot, int(param), slot.base[param]);
    if (slot.kind == EngineKind::Midi) midi_param(t, int(param), slot.base[param], seq_frame());
}

// A MIDI track muted here lets its notes go with this tick's, early by its DELAY as they are.
void EngineHost::put_track_mute(unsigned t, bool on, bool moved) {
    auto& slot = slots[t];
    const bool was = slot.mute;
    slot.mute = on; slot.mute_moved = moved;
    const uint32_t bits = (moved ? 0x10000u : 0u) | (moved && on ? 1u : 0u);
    track_mutes_now.store((track_mutes_now.load(std::memory_order_relaxed) & ~(0x10001u << t)) | bits << t, std::memory_order_relaxed);
    if (on && !was && is_midi(t) && !heard(t)) midi_all_off(t, seq_frame());
    if (on && !was && slot.fx_notes) slot.note_fx->end_made(window_shifted(slot, midi_shift)); // a plug-in may never end them
}

void EngineHost::pad_mute_call(Slot& slot, unsigned pad, bool on) {
    EngineCall call;
    call.op = EngineCall::Op::PadMute; call.a = int32_t(pad); call.b = on; call.flag = !mutes_notes(slot);
    if (!keep_call(slot, call)) slot.sampler.set_pad_mute(pad, on, call.flag);
}

// Swing stretches the first sixteenth of every eighth and shortens the second.
uint64_t EngineHost::tick_frame(uint32_t ticks) const {
    double until = 0;
    uint64_t frame = 0;
    for (uint32_t k = 0; k < ticks; ++k) {
        until += tick_samples(k); // as tick() adds each tick's length
        double run = std::ceil(until); // and render() plays up to the next one, until_tick going to 0 or just below
        frame += uint64_t(run);
        until -= run;
    }
    return frame;
}

double EngineHost::tick_samples(uint32_t at) const {
    double base = tick_length();
    return (at % (2 * sixteenth_ticks)) < sixteenth_ticks ? base * swing / 50.0 : base * (100 - swing) / 50.0;
}

// The frames from tick `from` to tick `to` (from <= to): tick_samples() of each between, without a walk.
double EngineHost::ticks_frames(uint32_t from, uint32_t to) const {
    auto firsts = [](uint32_t t) { // ticks before t in the first sixteenth of their pair (the swing's long half)
        constexpr uint32_t pair = 2 * sixteenth_ticks;
        return uint64_t(t / pair) * sixteenth_ticks + std::min(t % pair, sixteenth_ticks);
    };
    const uint64_t first = firsts(to) - firsts(from), second = uint64_t(to - from) - first;
    return tick_length() * (double(first) * swing + double(second) * (100 - swing)) / 50.0;
}

void EngineHost::bar_start() {
    if (!song_mode) {
        for (unsigned t = 0; t < track_count; ++t) {
            auto& slot = slots[t];
            if (slot.off_queued) { // off (sequence links), on its bar
                if (tick_now >= slot.launch_at) { slot.off_queued = false; slot.off = true; stop_track(t); }
                continue;
            }
            if (slot.queued == 255 || !launch_due(t, tick_now)) continue;
            // A MIDI track that read this launch ahead (play_ahead()) sent these already, ahead of the notes it sent.
            const bool sent = slot.kind == EngineKind::Midi && slot.ahead_bar == tick_now && slot.ahead_queued == slot.queued;
            if (slot.kind == EngineKind::Midi && slot.queued != slot.pattern && !sent) { // the old pattern's notes end
                if (slot.fx_notes) end_owed(slot, window_at(slot, early_frame(t))); else midi_all_off(t, early_frame(t));
            }
            leave_pattern(t, slot.queued);
            slot.set_pattern(slot.queued, tick_now); slot.queued = 255;
            drop_kept(t); // pad-fx C: the old pattern's punches end here
            if (slot.kind == EngineKind::Midi && !sent) clip_program(t, early_frame(t)); // roadmap P4: a pattern's own program, ahead of its notes
            patterns_now[t].store(slot.pattern, std::memory_order_relaxed);
            lead = slot.pattern;
            slot.off = false; // a launch ends off (sequence links)
            if (slot.silent) { slot.silent = false; stopped_now.fetch_and(~(1u << t), std::memory_order_relaxed); } // after a STOP (roadmap P5)
            plan_follow(t);
        }
        if (tick_now >= scene_at) { // roadmap P5: a scene's tempo and mutes, with its patterns
            if (scene_tempo) { global_tempo = scene_tempo; scene_tempo = 0; }
            scene_mutes_now();
        }
        follow_tempo(); // BPM per pattern: the one launched last leads
        return;
    }
    if (tick_now) { ++song_bar_now; clip_ends(); }
    bool rendering = bounce_song && render_out.running(); // the mixdown plays the song once, loop or not
    if (!rendering && song.looping() && song_bar_now == song.loop_end) song_bar_now = song.loop_start;
    // The end of the song; played from past the loop's end (issue 60), the loop never comes round: it ends too.
    if ((rendering || !song.looping() || song_bar_now > song.loop_end) && !song_recording && song_bar_now >= std::max(song.length(), 1u)) {
        running = false;
        bar_now.store(song_bar_now, std::memory_order_relaxed); // the song's end: the playhead stays on its last bar line
        if (rendering && stock_song_tail) render_out.tail_for(uint32_t(uint64_t(stock_song_tail) * render_out.rate() / uint32_t(dsp::model_rate)), block_at);
        else if (rendering) render_out.tail(); // on until the mix falls silent
        for (unsigned t = 0; t < track_count; ++t) end_owed(slots[t], window_at(slots[t], early_frame(t)));
        drop_punches(); // no tick comes to end them
        return;
    }
    clips_at_bar(false);
}

uint32_t EngineHost::pattern_end(unsigned t, uint32_t now) const {
    const auto& slot = slots[t % track_count];
    const Pattern* pattern = patterns[t % track_count][slot.pattern];
    if (!running || song_mode || slot.silent || slot.off || !pattern || pattern->empty()) return 0;
    return pass_end_bar(now, slot.start, pattern->length, bar);
}

uint32_t EngineHost::sequence_end(uint32_t now) const {
    uint32_t longest = 0, at = 0;
    for (unsigned t = 0; t < track_count; ++t) {
        const uint32_t end = pattern_end(t, now);
        if (!end) continue;
        const uint32_t length = patterns[t][slots[t].pattern]->length;
        if (length > longest || (length == longest && end > at)) { longest = length; at = end; }
    }
    return at;
}

uint32_t EngineHost::launch_tick(unsigned t, uint8_t when, uint32_t now) const {
    if (stock_launch) return 0; // the stock app's: launch_due() asks each track's own pattern at each bar line
    switch (LaunchAt(when)) {
    case LaunchAt::PatternEnd: return pattern_end(t, now);
    case LaunchAt::SequenceEnd: return sequence_end(now);
    default: return 0;
    }
}

bool EngineHost::launch_due(unsigned t, uint32_t tick) const {
    const auto& slot = slots[t % track_count];
    const Pattern* pattern = patterns[t % track_count][slot.pattern];
    if (stock_launch && running && pattern) return (tick - slot.start) % std::max<uint32_t>(pattern->length, 1) == 0;
    return tick >= slot.launch_at;
}

// From a tick on: a pattern on its top at the new place has its pass still to play, not one just ended.
void EngineHost::relaunch_waits() {
    for (unsigned t = 0; t < track_count; ++t)
        if (slots[t].queued != 255 || slots[t].off_queued) slots[t].launch_at = launch_tick(t, slots[t].launch_when, tick_now + 1);
    if (scene_tempo || scene_mute_set) scene_at = launch_tick(0, scene_when, tick_now + 1);
}

// A follow action's STOP, or off (sequence links): what the track holds lets go, and its pattern is silent until a
// launch or Play (off: a launch).
void EngineHost::stop_track(unsigned t) {
    auto& slot = slots[t % track_count];
    end_owed(slot, window_shifted(slot, 0));
    if (slot.kind == EngineKind::Midi && !slot.fx_notes) midi_all_off(t % track_count, frame_now + block_at);
    slot.silent = true;
    slot.follow_do = 0;
    positions_now[t % track_count].store(-1, std::memory_order_relaxed);
    stopped_now.fetch_or(1u << (t % track_count), std::memory_order_relaxed);
}

// Roadmap P5: what follows the pattern track t plays, from where it started (patterns, not the song; not a chained
// or stopped track): the dice say which action and after how many stretches (model/follow.h). A plan already passed
// (Play from a place, Locate) comes at the next stretch from here.
void EngineHost::plan_follow(unsigned t) {
    auto& slot = slots[t % track_count];
    slot.follow_do = 0;
    if (song_mode || slot.chained || slot.silent) return;
    const Pattern& pattern = *patterns[t % track_count][slot.pattern % pattern_count];
    unsigned action = 0, stretches = 0;
    if (!follow_plan(pattern.follow, dice, action, stretches)) return;
    uint64_t after = follow_after(pattern.follow, std::max<uint32_t>(pattern.length, 1), bar);
    uint64_t at = uint64_t(slot.start) + stretches * after;
    if (at <= tick_now) at += ((tick_now - at) / after + 1) * after;
    slot.follow_at = uint32_t(std::min<uint64_t>(at, UINT32_MAX));
    slot.follow_do = uint8_t(action);
}

// What a Return on the next pattern goes back to (issue 156): the pattern left, or silence where the track was off or
// stopped. A pattern that returns itself (a fill) is passed over, so a fill launched from a fill still goes back to
// the pattern before both; the same pattern again and one that never played change nothing.
void EngineHost::leave_pattern(unsigned t, unsigned to) {
    auto& slot = slots[t % track_count];
    const bool silent = slot.silent || slot.off;
    if (to == slot.pattern && !silent) return;
    const bool heard = slot.heard;
    slot.heard = running;
    if (!heard) return;
    if (silent) slot.before = follow_silence;
    else if (!patterns[t % track_count][slot.pattern % pattern_count]->follow.returns()) slot.before = slot.pattern;
}

// Its follow action comes, on this tick: another of the track's patterns from its top (one with notes, or a silent one
// with a follow action of its own: issue 190; NEXT and PREV: or one a scene keeps beside other tracks' notes: issue
// 212), the same again, or the track stops (silent until a launch or Play). The
// shell follows by follows_of().
void EngineHost::follow(unsigned t) {
    auto& slot = slots[t % track_count];
    unsigned action = slot.follow_do;
    slot.follow_do = 0;
    PatternSet filled;
    for (unsigned p = 0; p < pattern_count; ++p) if (!patterns[t][p]->empty() || patterns[t][p]->follow.on()) filled.set(p);
    if (action == unsigned(FollowAction::Next) || action == unsigned(FollowAction::Previous))
        for (unsigned p = 0; p < pattern_count; ++p)
            if (scene_clips_now[t][p / 64].load(std::memory_order_relaxed) >> (p % 64) & 1) filled.set(p);
    int to = follow_target(action, slot.pattern, filled, dice, slot.before);
    follows_now[t].store(follows_now[t].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    if (to < 0) { stop_track(t); return; } // STOP
    if (slot.kind == EngineKind::Midi && unsigned(to) != slot.pattern) { // as a launch
        if (slot.fx_notes) end_owed(slot, window_at(slot, early_frame(t))); else midi_all_off(t, early_frame(t));
    }
    leave_pattern(t, unsigned(to));
    slot.set_pattern(uint8_t(to), tick_now);
    drop_kept(t); // pad-fx C: the old pattern's punches end here
    if (slot.kind == EngineKind::Midi) clip_program(t, early_frame(t));
    patterns_now[t].store(slot.pattern, std::memory_order_relaxed);
    lead = slot.pattern;
    follow_tempo();
    plan_follow(t);
}

// Issue 85: a clip cut short, one that ends before its pattern comes round (a clip placed over its tail, a length
// shorter than its pattern), lets go of what it plays where it ends, whatever comes after it on the lane: its kit's
// one-shots and its held notes do not play on into the next clip. One that ends where its pattern comes round rings
// on, as a pattern into the next one does. song_bar_now is the bar after the one that played, before the loop's turn.
void EngineHost::clip_ends() {
    for (unsigned t = 0; t < track_count; ++t) {
        auto& slot = slots[t];
        if (slot.silent || slot.clip < 0 || unsigned(slot.clip) >= song.count) continue;
        const Clip& clip = song.clips[size_t(slot.clip)];
        if (clip.track != t || clip.end() != song_bar_now) continue; // plays on, or changed under it: left as it is
        const uint32_t length = std::max<uint32_t>(patterns[t][slot.pattern % pattern_count]->length, 1);
        if ((tick_now - slot.start) % length) let_go(t);
    }
}

// What track t plays lets go now, as a double Stop has it: the notes still owed an off end, the engine's voices go to
// their release (a kit's one-shots too, a plug-in hears All Notes Off), the track's MIDI out notes end.
void EngineHost::let_go(unsigned t) {
    t %= track_count;
    auto& slot = slots[t];
    end_owed(slot, window_at(slot, early_frame(t)));
    if (slot.engine) {
        EngineCall call;
        call.op = EngineCall::Op::AllOff;
        if (!keep_call(slot, call)) make_call(t, slot, call);
    }
    if (!slot.fx_notes) midi_all_off(t, early_frame(t));
}

void EngineHost::clips_at_bar(bool force) {
    bar_now.store(song_bar_now, std::memory_order_relaxed);
    uint32_t bar_tick = tick_now - tick_now % bar; // the tick this bar began on
    for (unsigned t = 0; t < track_count; ++t) {
        auto& slot = slots[t];
        int index = song.clip_at(t, song_bar_now);
        // Issue 85: a muted clip stops what played on the bar before it (a clip muted while it plays too).
        if (index >= 0 && song.clips[size_t(index)].muted && slot.clip >= 0 && !slot.silent) let_go(t);
        slot.silent = index < 0 || song.clips[size_t(index)].muted;
        if (slot.silent) { slot.clip = -1; positions_now[t].store(-1, std::memory_order_relaxed); continue; }
        const auto& clip = song.clips[size_t(index)];
        // Where the clip's pattern began, the song being on this bar: the same bar after bar while the clip plays on.
        const uint32_t start = bar_tick - (song_bar_now - clip.bar) * bar;
        if (force || index != slot.clip || clip.pattern != slot.pattern || start != slot.start) {
            // A clip starts, the loop came back (to its first bar, or inside it), or the clip was changed while it
            // played: its pattern from where the clip says.
            slot.clip = index;
            slot.set_pattern(clip.pattern);
            drop_kept(t); // pad-fx C: the clip before's punches end here
            if (slot.kind == EngineKind::Midi) clip_program(t, early_frame(t)); // roadmap P4
            slot.set_start(start);
            patterns_now[t].store(slot.pattern, std::memory_order_relaxed);
        }
    }
}

void EngineHost::mtc_off() {
    mtc_on = false; speed = 1; mtc_error = 0; mtc_misses = 0;
    mtc_now.store(false, std::memory_order_relaxed);
    mtc_error_now.store(0, std::memory_order_relaxed); mtc_ppm.store(0, std::memory_order_relaxed);
}

// MTC in: time to the song through the tempo playing now (BPM per pattern: the lead pattern's; in the song, the one it
// plays at). Patterns: every track from the patterns' start, as Locate (the tick since Play, each track's pattern round
// as many times as fits). Song: the bar and the tick in it, round the loop as the song plays it; past its end, it stops.
void EngineHost::mtc_place(double seconds) {
    invalidate_playback_views(running ? PlaybackView::State::Transition : PlaybackView::State::Stopped);
    double ticks = std::max(0.0, seconds) * tempo / 10.0 / 60.0 * ticks_per_quarter;
    if (song_mode && !song.tempo.empty()) // roadmap P5: through the song's tempo lane, bar by bar
        ticks = song.tempo.bars_at(std::max(0.0, seconds), double(bar) / ticks_per_quarter, global_tempo) * bar;
    auto at = uint32_t(std::ceil(ticks - 1e-9));
    sync_stop(frame_now); // the clocks out go on from the new place
    count_left = 0; count_beat.store(0, std::memory_order_relaxed); count_rest.store(0, std::memory_order_relaxed);
    until_tick = (at - ticks) * tick_length(); // the tick after the place, to the sample
    for (auto& s : slots) for (auto& skip : s.skips) skip.key = -1;
    if (punch_from_song) { punch.stop(); punch_from_song = false; } // the song's punch was the old place's
    if (song_mode) {
        unsigned b = at / bar, offset = at % bar;
        if (song.looping() && b >= song.loop_end) b = song.loop_start + (b - song.loop_start) % (song.loop_end - song.loop_start);
        tick_now = b * bar + offset;
        for (auto& s : slots) s.clip = -1; // every clip from the new place
        if (offset == 0) {
            song_bar_now = b ? b - 1 : 0; // the first tick's bar_start() moves it on to b (and finds its end)
        } else if (!song.looping() && !song_recording && b >= std::max(song.length(), 1u)) {
            running = false; // past the song's end
            for (unsigned t = 0; t < track_count; ++t) end_owed(slots[t], window_at(slots[t], early_frame(t)));
            drop_punches();
        } else {
            song_bar_now = b;
            clips_at_bar(true);
        }
    } else {
        tick_now = at;
        for (auto& s : slots) s.set_start(0);
        for (unsigned t = 0; t < track_count; ++t) fit_kept(t); // pad-fx C: as Locate
        relaunch_waits();
    }
    tick_count.store(tick_now, std::memory_order_relaxed);
    restart_ahead();
    if (!running) invalidate_playback_views(PlaybackView::State::Stopped);
    mtc_on = running; mtc_at = seconds; mtc_error = 0; speed = 1; mtc_misses = 0;
    mtc_now.store(mtc_on, std::memory_order_relaxed);
    mtc_placed.fetch_add(1, std::memory_order_relaxed);
}

void EngineHost::arp_tick() {
    for (auto& slot : slots) {
        unsigned t = unsigned(&slot - slots.data());
        auto& r = slot.repeat;
        if (!r.on || !r.count || !slot.engine) continue;
        unsigned rate = arp_rate_ticks(r.rate);
        if (stock_repeat) { stock_repeat_tick(t, slot, rate); continue; }
        if (arp_ticks % rate) continue;
        if (song_recording && running && !count_left && !slot.silent) // Seq Record: each repeat goes into the pattern as a note
            for (unsigned n = 0; n < r.count; ++n) arp_write(t, slot, r.keys[n], r.velocity_of(n), rate, NoteRepeat::gate);
        auto length = std::max<int32_t>(64, int32_t(arp_tick_length() * rate * NoteRepeat::gate / 100.0));
        double late = arp_swing_ticks(r.rate, (arp_ticks % (4 * arp_ticks_per_quarter)) / rate, swing); // every second straight step, as the project swings
        if (late > 0) { slot.repeat_late = int32_t(arp_tick_length() * late); slot.repeat_length = length; continue; }
        repeat_step(slot, length);
    }
    for (auto& slot : slots) {
        unsigned t = unsigned(&slot - slots.data());
        auto& a = slot.arp;
        if (!a.on || !slot.engine) continue;
        unsigned rate = arp_rate_ticks(a.rate);
        if (arp_ticks % rate) continue;
        int velocity = 0, key = a.next(velocity);
        if (key < 0) continue;
        velocity = a.velocity_of(a.from, velocity); // a held pad's pressure, as on the MPC (roadmap P1)
        if (song_recording && running && !count_left && !slot.silent) arp_write(t, slot, key, velocity, rate, a.gate); // Seq Record: the note into the pattern
        auto length = std::max<int32_t>(64, int32_t(arp_tick_length() * rate * a.gate / 100.0));
        double late = arp_swing_ticks(a.rate, (arp_ticks % (4 * arp_ticks_per_quarter)) / rate, swing); // every second straight note, as the project swings
        if (late > 0) { slot.arp_late = {key, int16_t(velocity), a.from, int32_t(arp_tick_length() * late), length}; continue; }
        arp_note(slot, key, velocity, a.from, length);
    }
    ++arp_ticks;
}

// The stock app's Note Repeat (use_stock_repeat(), sample-purist's Purist): a hit on each step of the rate counted
// from the pattern's start, every second step of a straight rate late by Time Correct's swing, every hit moved by its
// shift (early too), each 75 % of a step long; one falling inside this arp tick plays (and is written) where it falls.
void EngineHost::stock_repeat_tick(unsigned t, Slot& slot, unsigned rate) {
    auto& r = slot.repeat;
    const int64_t step = int64_t(rate) * arp_tick_ticks, shift = repeat_shift;
    const int64_t now = int64_t(int32_t(arp_origin + arp_ticks * arp_tick_ticks - slot.start)); // the arp's clock in the sequencer's ticks
    const double late = arp_rate_triplet(r.rate) ? 0 : double(step) * (double(repeat_swing) - 50) / 50;
    auto floor_div = [](int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
    int64_t hit = -1;
    for (int64_t s = floor_div(now - shift - int64_t(late) - step, step); s <= floor_div(now - shift, step) + 1 && hit < 0; ++s) {
        const int64_t at = s * step + ((s & 1) ? int64_t(late + 0.5) : 0) + shift;
        if (at >= now && at < now + int64_t(arp_tick_ticks)) hit = at - now;
    }
    if (hit < 0) return;
    constexpr unsigned gate = 75;
    if (song_recording && running && !count_left && !slot.silent)
        for (unsigned n = 0; n < r.count; ++n) arp_write(t, slot, r.keys[n], r.velocity_of(n), rate, gate, int32_t(hit));
    const auto length = std::max<int32_t>(64, int32_t(arp_tick_length() * rate * gate / 100.0));
    if (hit > 0) { slot.repeat_late = int32_t(arp_tick_length() * double(hit) / arp_tick_ticks); slot.repeat_length = length; return; }
    repeat_step(slot, length);
}

// Seq Record: an arp or Note Repeat note written into the track's pattern at the step it plays, counted as tick()
// counts it: from where the pattern started (a clip's start may lie before tick 0), in an editor's loop, or round
// its kit lane's own. `offset`: ticks after the arp's tick it plays at.
void EngineHost::arp_write(unsigned t, Slot& slot, int key, int velocity, unsigned rate, unsigned gate, int32_t offset) {
    const auto& p = *patterns[t][slot.pattern];
    const int64_t elapsed = int32_t(arp_origin + arp_ticks * arp_tick_ticks - slot.start) + int64_t(offset); // the arp's clock in the sequencer's ticks
    auto in = [&](uint32_t loop) { int64_t n = elapsed % int64_t(loop); return uint32_t(n < 0 ? n + int64_t(loop) : n); };
    const uint32_t length = std::max<uint32_t>(p.length, 1), lane = p.lane_length(unsigned(key) & 0xff);
    uint32_t at = in(length), from = 0, span = 0, loop = length, end = length, base = 0;
    unsigned lane_key = 0;
    if (edit_loop(t, length, from, span)) { at = from + in(span); loop = span; end = from + span; base = slot.loop_from; }
    if (lane && lane < length) { at = in(lane); loop = end = lane; base = 0; lane_key = (unsigned(key) & 0xff) + 1; }
    at = directed(t, p, at, end, base, elapsed >= 0 ? uint32_t(elapsed / loop) : 0, lane_key).from; // where a direction plays it
    ArpWritten w;
    w.track = uint8_t(t); w.pattern = slot.pattern; w.key = uint16_t(key); w.cutoff = uint8_t(key >> 16); w.velocity = uint8_t(std::clamp(velocity, 1, 127));
    Speed sp = speed_of(speeds_now[t].load(std::memory_order_relaxed)); // its pattern plays scaled: written as it reads
    w.tick = uint32_t(uint64_t(at) * sp.num / sp.den); w.length = note_ticks(uint64_t(rate) * arp_tick_ticks * gate * sp.num / sp.den / 100);
    if (!arp_written.push(w)) {}
}

bool EngineHost::clock_free(const Slot& slot) const {
    for (const auto& s : slots) if (&s != &slot && ((s.arp.on && s.arp.count) || (s.repeat.on && s.repeat.count))) return false;
    return true;
}

void EngineHost::repeat_step(Slot& slot, int32_t length) {
    auto& r = slot.repeat;
    for (unsigned n = 0; n < r.count; ++n) {
        if (into_fx(slot, r.keys[n])) {
            NoteEvent note = fx_note(slot, r.keys[n]);
            note.velocity = uint8_t(std::clamp(r.velocity_of(n), 1, 127)); note.accent = 1;
            start_note(slot, note, length);
            continue;
        }
        engine_note_on(slot, r.keys[n], r.velocity_of(n));
        schedule_off(slot, r.keys[n], length);
        midi_note(unsigned(&slot - slots.data()), r.keys[n] & 0xff, r.velocity_of(n), frame_now + block_at, length); // a kit pad's note, its semitones off
    }
}

// A swung step plays at the start of the run its frame begins (next_late() ends the run before at it), then the
// run counts down the ones still to come.
void EngineHost::run_late(Slot& slot, unsigned frames) {
    if (slot.repeat_late >= 0) {
        if (slot.repeat_late == 0) { slot.repeat_late = -1; if (slot.engine && slot.repeat.on) repeat_step(slot, slot.repeat_length); } // the pads held now
        else slot.repeat_late = std::max(0, slot.repeat_late - int32_t(frames));
    }
    auto& late = slot.arp_late;
    if (late.key < 0) return;
    if (late.samples <= 0) {
        if (slot.engine && slot.arp.on) arp_note(slot, late.key, late.velocity, late.from, late.length);
        late.key = -1;
        return;
    }
    late.samples = std::max(0, late.samples - int32_t(frames));
}

unsigned EngineHost::next_late() const {
    unsigned n = ~0u;
    for (const auto& slot : slots) {
        if (slot.repeat_late > 0) n = std::min(n, unsigned(slot.repeat_late));
        if (slot.arp_late.key >= 0 && slot.arp_late.samples > 0) n = std::min(n, unsigned(slot.arp_late.samples));
    }
    return n;
}

bool EngineHost::arp_live() const {
    for (const auto& slot : slots)
        if ((slot.repeat.on && slot.repeat.count) || (slot.arp.on && slot.arp.count) || slot.repeat_late >= 0 || slot.arp_late.key >= 0) return true;
    return false;
}

void EngineHost::run_hits(unsigned t, Slot& slot, unsigned frames) {
    if (!slot.hits_waiting) return;
    for (auto& h : slot.hits) {
        if (h.key < 0) continue;
        if (h.samples > 0) { h.samples -= int32_t(frames); continue; } // its frame comes later in or after this run
        PendingHit hit = h;
        h.key = -1;
        --slot.hits_waiting;
        play_hit(t, slot, hit, frame_now + block_at);
    }
}

void EngineHost::play_hit(unsigned t, Slot& slot, const PendingHit& hit, uint64_t at) {
    if (into_fx(slot, hit.key)) {
        NoteEvent note = fx_note(slot, hit.key);
        note.velocity = hit.velocity; note.accent = hit.accent ? accent_gain : 1.0f; note.step = hit.step;
        note.sound = hit.sound; note.place = hit.place;
        if (note.sound || out_wanted(t, note.key)) start_note(slot, note, hit.length, hit.shift);
        hits_played.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (slot.engine && hit.sound) { // a frozen track's sequenced hits sound in its print (freeze plan F2b)
        engine_note_on(slot, hit.key, hit.velocity, hit.accent ? accent_gain : 1.0f, hit.step);
        schedule_off(slot, hit.key, hit.length);
    }
    if (hit.midi >= 0) midi_note(t, hit.midi, hit.velocity, uint64_t(std::max<int64_t>(0, int64_t(at) + hit.shift)), hit.length);
    hits_played.fetch_add(1, std::memory_order_relaxed);
}

bool EngineHost::trig_plays(unsigned t, Slot& slot, const Event& e, uint32_t pass) {
    random = random * 1664525u + 1013904223u;
    bool chance = e.chance >= 100 || (random >> 8) % 100 < e.chance;
    if (e.condition == trig_always) return chance;
    // PRE: the last weighed note of its lane (a kit's key; else the track's); NEI: of the lane before (a kit's key
    // below, its first the track before's; else the track before). Nothing weighed there yet: counted as played.
    bool kit = slot.kind == EngineKind::Sampler;
    auto bit = [](const std::array<uint64_t, 4>& set, unsigned key) { return ((set[(key / 64) % 4] >> (key % 64)) & 1) != 0; };
    unsigned key = e.key;
    bool pre = kit ? bit(slot.keys_went, key) : slot.went;
    bool nei = true;
    const unsigned first = sampler_first_note;
    if (kit && key > first && bit(slot.keys_weighed, key - 1)) nei = bit(slot.keys_went, key - 1);
    else if ((!kit || key <= first) && t > 0 && slots[t - 1].weighed) nei = slots[t - 1].went;
    bool go = trig_met(e.condition, pass, fill, pre, nei) && chance;
    (go ? trig_kept : trig_dropped).fetch_add(1, std::memory_order_relaxed);
    return go;
}

unsigned EngineHost::next_hit() const {
    int32_t next = INT32_MAX;
    for (const auto& slot : slots) {
        if (!slot.hits_waiting) continue;
        for (const auto& h : slot.hits) if (h.key >= 0 && h.samples > 0) next = std::min(next, h.samples);
    }
    return unsigned(next);
}

void EngineHost::drop_hits() {
    for (auto& slot : slots) {
        for (auto& h : slot.hits) h.key = -1;
        slot.hits_waiting = 0;
    }
}

void EngineHost::arp_note(Slot& slot, int key, int velocity, int from, int32_t length) {
    if (into_fx(slot, key)) {
        NoteEvent note = fx_note(slot, key);
        note.velocity = uint8_t(std::clamp(velocity, 1, 127)); note.accent = 1;
        slot.arp_id = start_note(slot, note, length);
        if (const float pressure = slot.arp.pressure_of(from); pressure > 0) press_note(slot, slot.arp_id, key & 0xff, int(std::lround(pressure * 127)), false); // heard, not sent
        slot.arp_played = key; slot.arp_from = from;
        return;
    }
    engine_note_on(slot, key, velocity);
    float pressure = slot.arp.pressure_of(from);
    if (pressure > 0) engine_pressure(slot, key, pressure);
    slot.arp_played = key; slot.arp_from = from;
    schedule_off(slot, key, length);
    midi_note(unsigned(&slot - slots.data()), key & 0xff, velocity, frame_now + block_at, length); // a kit pad's note, its semitones off
}

// --- MIDI out and sync (parity phase 9) ---

// Pad MIDI Out: Always, or Empty for a note nothing here would sound (a kit
// pad without a sample, a track without an engine). Past 127 is no MIDI note.
bool EngineHost::out_wanted(unsigned t, int key) const {
    t %= track_count;
    if (key < 0 || key > 127) return false;
    if (note_muted(t)) return false; // Mute Notes (issue 27): no new note goes out; the offs owed still do
    if (is_midi(t)) return heard(t); // a MIDI track: always, unless muted (docs/MIDI_TRACKS.md)
    if (!out_channel[t] || !out_mode[t]) return false;
    if (out_mode[t] == 1) return true;
    const auto& slot = slots[t];
    if (!slot.engine) return true;
    if (slot.kind == EngineKind::Sampler) return key < int(sampler_first_note) || !slot.sampler.pad_used(unsigned(key) - sampler_first_note);
    return false;
}

bool EngineHost::heard(unsigned t) const {
    const auto& slot = slots[t % track_count];
    return !(slot.mute && !mutes_notes(slot)) && !(solo_on() && !soloed(slot));
}

bool EngineHost::sub_soloing(unsigned s) const {
    if (!submixes[s % sub_count].solo) return false;
    for (const auto& slot : slots)
        if (slot.kind != EngineKind::None && (slot.out == out_sub(s) || ((slot.pad_routes >> (s % sub_count)) & 1))) return true;
    return false;
}

bool EngineHost::solo_on() const {
    for (const auto& slot : slots) if (slot.soloing()) return true;
    for (unsigned s = 0; s < sub_count; ++s) if (sub_soloing(s)) return true;
    return false;
}

// A scene's mutes, kept for its bar (Type::SceneMutes), set now.
void EngineHost::pad_mute_now(Slot& slot, unsigned pad, bool on) {
    pad %= sampler_pads;
    slot.sampler.set_pad_mute(pad, on, !mutes_notes(slot));
    const uint64_t bit = uint64_t(1) << (pad % 64);
    slot.pad_mutes[pad / 64] = on ? slot.pad_mutes[pad / 64] | bit : slot.pad_mutes[pad / 64] & ~bit; // as set (issue 32)
}

void EngineHost::wait_for(unsigned t, uint32_t grid) {
    t %= track_count;
    grid = std::max<uint32_t>(grid, 1);
    const uint32_t due = (tick_now / grid + 1) * grid; // the next step: a press on it waits for the one after
    if (!(waits_on(t) && wait_due[t] > tick_now && wait_due[t] <= due)) { wait_due[t] = due; wait_grid[t] = grid; }
}

void EngineHost::mutes_due(int track) {
    if (!(mute_wait_set | solo_wait_set | pad_waits)) return;
    for (unsigned t = 0; t < track_count; ++t) {
        if (track >= 0 && t != unsigned(track)) continue;
        auto& slot = slots[t];
        const uint16_t bit = uint16_t(1u << t);
        if (mute_wait_set & bit) set_track_mute(t, (mute_wait_on & bit) != 0);
        if (solo_wait_set & bit) slot.solo = (solo_wait_on & bit) != 0;
        mute_wait_set = uint16_t(mute_wait_set & ~bit);
        solo_wait_set = uint16_t(solo_wait_set & ~bit);
        for (unsigned w = 0; w < pad_wait_words; ++w) {
            for (uint64_t set = pad_wait_set[t][w]; set; set &= set - 1) {
                const unsigned b = unsigned(__builtin_ctzll(set));
                pad_mute_now(slot, w * 64 + b, (pad_wait_on[t][w] >> b & 1) != 0);
            }
            pad_wait_set[t][w] = 0;
        }
    }
    midi_silenced();
    publish_mute_waits();
}

void EngineHost::publish_mute_waits() {
    pad_waits = 0;
    for (unsigned t = 0; t < track_count; ++t)
        for (unsigned w = 0; w < pad_wait_words; ++w) {
            if (pad_wait_set[t][w]) pad_waits = uint16_t(pad_waits | 1u << t);
            pad_waits_now[t][w].store(pad_wait_set[t][w], std::memory_order_relaxed);
        }
    mute_waits_now.store(uint32_t(mute_wait_set | solo_wait_set), std::memory_order_relaxed);
}

void EngineHost::scene_mutes_now() {
    if (!scene_mute_set) return;
    for (unsigned t = 0; t < track_count; ++t)
        if (scene_mute_set >> t & 1) set_track_mute(t, (scene_mute_on >> t & 1) != 0);
    scene_mute_set = scene_mute_on = 0;
    midi_silenced();
}

void EngineHost::midi_silenced() {
    for (unsigned t = 0; t < track_count; ++t)
        if (is_midi(t) && !heard(t)) midi_all_off(t, frame_now);
}

void EngineHost::midi_note(unsigned t, int key, int velocity, uint64_t at, int64_t length) {
    if (!out_wanted(t, key)) return;
    t %= track_count;
    // A MIDI track's own port and channel (its first two parameters), else Pad MIDI Out's channel on MIDI Config's port.
    bool own = is_midi(t);
    uint8_t channel = own ? uint8_t(std::clamp<int>(slots[t].base[midi_track::Channel], 1, 16)) : out_channel[t];
    MidiDest dest = own ? midi_track::dest_of(slots[t].base[midi_track::Port]) : MidiDest::Config;
    auto event = [&](MidiOutEvent::Kind kind, uint8_t b, uint64_t when) {
        MidiOutEvent e {kind, channel, uint8_t(key), b, 0, when};
        e.dest = dest;
        if (own) e.track = uint8_t(t);
        emit(e);
    };
    if (midi_offs_held)
        for (auto& off : midi_offs) // a retrigger ends the note it replaces first
            if (off.on && off.channel == channel && off.key == key && off.dest == dest) { event(MidiOutEvent::Kind::NoteOff, 0, at); off.on = false; }
    event(MidiOutEvent::Kind::NoteOn, uint8_t(std::clamp(velocity, 1, 127)), at);
    for (auto& off : midi_offs)
        if (!off.on) {
            off = {true, channel, uint8_t(key), uint8_t(t), length >= 0 ? at + uint64_t(length) : ~uint64_t(0), dest, int64_t(at) + due_after(t, from_hand)};
            midi_offs_held = true;
            return;
        }
    if (length >= 0) event(MidiOutEvent::Kind::NoteOff, 0, at + uint64_t(length)); // no room: its off now, timed
}

void EngineHost::midi_param(unsigned t, int id, int value, uint64_t at) {
    using namespace midi_track;
    t %= track_count;
    if (!is_midi(t)) return;
    const auto& base = slots[t].base;
    if (is_program(id) || (id >= PatternProgram0 && id < PatternProgram0 + 16)) { midi_program(t, at, false); return; }
    if (id == Bend) { // pitch bend: -64..63 around the centre
        MidiOutEvent e {MidiOutEvent::Kind::PitchBend, uint8_t(std::clamp<int>(base[Channel], 1, 16)), 0, 0, uint32_t(std::clamp((value + 64) * 128, 0, 16383)), at};
        e.dest = dest_of(base[Port]); e.track = uint8_t(t);
        emit(e);
        note_control(slots[t], 0xe0, int(e.value & 0x7f), int(e.value >> 7));
        return;
    }
    if (!is_cc(id)) return;
    midi_slot(t, id - Cc1, value, at);
}

// Roadmap P4 (docs/MIDI_TRACKS.md M2): a slot's value as its address says, at most one message a slot every 2 ms (the
// latest waits for its time; DIN carries about a thousand a second and a turn must not starve the notes).
void EngineHost::midi_slot(unsigned t, int slot, int value, uint64_t at) {
    using namespace midi_track;
    auto& s = slots[t % track_count];
    if (slot < 0 || slot >= midi_track::slots) return;
    auto& thin = s.thin[size_t(slot)];
    uint64_t gap = uint64_t(dsp::sample_rate() * 0.002);
    if (thin.last && at < thin.last + gap) {
        if (thin.pending >= 0) cc_thinned.fetch_add(1, std::memory_order_relaxed);
        thin.pending = value;
        return;
    }
    thin.last = std::max<uint64_t>(at, 1);
    thin.pending = -1;
    int address = s.base[size_t(slot_address(slot))];
    uint8_t channel = uint8_t(std::clamp<int>(s.base[Channel], 1, 16));
    MidiOutEvent e {MidiOutEvent::Kind::Control, channel, 0, 0, 0, at};
    int v = std::clamp(value, 0, 127), wide = std::min(v * 129, 16383); // a knob's 0-127 over 14 bits, ends to ends
    switch (slot_kind(address)) {
    case SlotKind::Off: return;
    case SlotKind::Cc: e.a = uint8_t(slot_number(address)); e.b = uint8_t(v); break;
    case SlotKind::Cc14: e.kind = MidiOutEvent::Kind::Cc14; e.a = uint8_t(slot_number(address)); e.value = uint32_t(wide); break;
    case SlotKind::PitchBend: e.kind = MidiOutEvent::Kind::PitchBend; e.value = uint32_t(std::min(v * 128, 16383)); break; // 64: the centre
    case SlotKind::ChannelPressure: e.kind = MidiOutEvent::Kind::ChannelPressure; e.b = uint8_t(v); break;
    case SlotKind::Nrpn: e.kind = MidiOutEvent::Kind::Nrpn; e.value = uint32_t(slot_number(address)) << 14 | uint32_t(wide); break;
    }
    e.dest = dest_of(s.base[Port]); e.track = uint8_t(t % track_count);
    emit(e);
    switch (e.kind) { // to the plug-ins in its MIDI FX too
    case MidiOutEvent::Kind::Control: note_control(s, 0xb0, e.a, e.b); break;
    case MidiOutEvent::Kind::Cc14: note_control(s, 0xb0, e.a, int(e.value >> 7)); note_control(s, 0xb0, e.a + 32, int(e.value & 0x7f)); break;
    case MidiOutEvent::Kind::PitchBend: note_control(s, 0xe0, int(e.value & 0x7f), int(e.value >> 7)); break;
    case MidiOutEvent::Kind::ChannelPressure: note_control(s, 0xd0, e.b, 0); break;
    default: break;
    }
    cc_sent.fetch_add(1, std::memory_order_relaxed);
}

void EngineHost::midi_thinned(unsigned frames) {
    uint64_t gap = uint64_t(dsp::sample_rate() * 0.002), end = frame_now + frames;
    for (unsigned t = 0; t < track_count; ++t) {
        if (!is_midi(t)) continue;
        auto& s = slots[t];
        for (int k = 0; k < int(s.thin.size()); ++k) {
            auto& thin = s.thin[size_t(k)];
            if (thin.pending < 0 || thin.last + gap >= end) continue;
            int value = thin.pending;
            uint64_t at = std::max(thin.last + gap, frame_now);
            thin.last = 0; // its time has come: it goes
            midi_slot(t, k, value, at);
        }
    }
}

// Roadmap P4 (docs/MIDI_TRACKS.md M5): a MIDI track's input as its sound, at its LEVEL (MONITOR off: silent), into its
// engine before the block renders; from there on it is any track's (chain, sends, stems, bounce).
void EngineHost::midi_inputs(const int32_t* input, const float* usb, unsigned frames) {
    constexpr float scale = 1.0f / 2147483648.0f;
    for (auto& s : slots) {
        if (s.kind != EngineKind::Midi || s.midi.audio == midi_track::AudioNone) continue;
        s.midi.read = 0;
        float g = s.base[midi_track::AudioMonitor] ? level_gain(s.base[midi_track::AudioLevel]) : 0.0f;
        if (s.midi.audio == midi_track::AudioUsb && usb_direct.load(std::memory_order_relaxed)) { // heard direct instead
            if (g > 0 && heard(unsigned(&s - slots.data()))) { // at the track's level and pan (a stereo engine: unity at the centre)
                usb_wanted = true;
                usb_want_l += g * s.gain * s.pan_left * 1.4142f; usb_want_r += g * s.gain * s.pan_right * 1.4142f;
            }
            g = 0;
        }
        for (unsigned f = 0; f < frames && f < 128; ++f) {
            float l = 0, r = 0;
            if (s.midi.audio == midi_track::AudioUsb) { if (usb) { l = usb[2 * f]; r = usb[2 * f + 1]; } }
            else if (input) { l = input[2 * f] * scale; r = input[2 * f + 1] * scale; }
            switch (s.midi.audio) {
            case midi_track::AudioRearL: r = l; break;
            case midi_track::AudioRearR: l = r; break;
            case midi_track::AudioMic: l = r = (l + r) * 0.5f; break;
            default: break;
            }
            s.midi.in_l[f] = l * g; s.midi.in_r[f] = r * g;
        }
    }
}

// Roadmap P4, stems to the card: each track as it leaves for the master or its submix (after its chain, strip, level,
// pan and mute, eased as heard, with the kit pad that keys the Sidechain, which joins after the ducking), each bus's
// return and each submix as it joins the master, the same frames as the mixdown. The same rows, every block, into
// set_live_stems()'s (the Ableton Move's USB submixes): one computation, so the two never differ.
static_assert(StemRing::tracks == track_count && StemRing::kit_pads == sampler_pads, "pad stems: a row for each kit pad");

void EngineHost::take_stems(unsigned frames) {
    StemRing* ring = stem_ring.load(std::memory_order_acquire);
    unsigned from = 0, to = 0;
    const bool bouncing = ring && render_out.span(frames, from, to);
    if (!bouncing && !live_stems) return;
    static thread_local float own[StemRing::stem_count * 2][block];
    float* rows = live_stems ? live_stems : &own[0][0];
    auto row = [&](unsigned stem, unsigned side) { return rows + size_t(stem * 2 + side) * block; };
    const uint32_t ring_mask = bouncing ? ring->mask() : 0, wanted = live_stems ? ~0u : ring_mask;
    std::array<const float*, StemRing::row_most> left {}, right {};
    if (bouncing) // pad stems: rows after the stems, as render() left them
        for (unsigned n = 0; n < ring->pads(); ++n) { left[StemRing::stem_count + n] = pad_stem_row(n, 0); right[StemRing::stem_count + n] = pad_stem_row(n, 1); }
    for (unsigned t = 0; t < track_count; ++t) {
        const auto& slot = slots[t];
        if (!((wanted >> t) & 1)) continue;
        float *l = row(t, 0), *r = row(t, 1);
        if (!slot.engine) { // silent, and so left out of the render's
            std::fill(l, l + frames, 0.0f);
            std::fill(r, r + frames, 0.0f);
            continue;
        }
        for (unsigned f = 0; f < frames; ++f) { float a = slot.audible.at(f); l[f] = slot.left[f] * a; r[f] = slot.right[f] * a; }
        if (keyed_pad == int(t) && !slot.audible.silent()) // as the mix has it (render())
            for (unsigned f = 0; f < frames; ++f) { float a = slot.audible.at(f); l[f] += key_l[f] * a; r[f] += key_r[f] * a; }
        if ((ring_mask >> t) & 1) { left[t] = l; right[t] = r; }
    }
    for (unsigned b = 0; b < bus_count; ++b) {
        unsigned s = track_count + b;
        if (!((wanted >> s) & 1)) continue;
        float *l = row(s, 0), *r = row(s, 1);
        for (unsigned f = 0; f < frames; ++f) { float g = returns_now[b].at(f); l[f] = bus_l[b][f] * g; r[f] = bus_r[b][f] * g; }
        if ((ring_mask >> s) & 1) { left[s] = l; right[s] = r; }
    }
    for (unsigned n = 0; n < sub_count; ++n) { // the mixer's submixes, as they join the master
        const unsigned s = track_count + bus_count + n;
        if (!((wanted >> s) & 1)) continue;
        float *l = row(s, 0), *r = row(s, 1);
        const auto& sub = submixes[n];
        if (!sub.live) { std::fill(l, l + frames, 0.0f); std::fill(r, r + frames, 0.0f); }
        else for (unsigned f = 0; f < frames; ++f) { float a = sub.audible.at(f); l[f] = sub_l[n][f] * a; r[f] = sub_r[n][f] * a; }
        if ((ring_mask >> s) & 1) { left[s] = l; right[s] = r; }
    }
    if (bouncing) ring->write(left.data(), right.data(), from, to);
}

int64_t EngineHost::track_delay(unsigned t) const {
    int ms = slots[t % track_count].base[midi_track::Delay];
    if (ms <= 0 || !is_midi(t)) return 0; // a negative one is the sequencer's: earlier as it plays ahead (play_ahead())
    return int64_t(std::lround(ms * dsp::sample_rate() / 1000.0));
}

void EngineHost::midi_program(unsigned t, uint64_t at, bool force, int pattern_index) {
    using namespace midi_track;
    t %= track_count;
    auto& slot = slots[t];
    const auto& base = slot.base;
    int own = patterns[t][(pattern_index >= 0 ? unsigned(pattern_index) : slot.pattern) % pattern_count]->program; // the pattern's own, else the track's
    int program = own ? own : base[Program];
    if (!program) return; // Off: the device keeps its own
    if (!force && program == slot.program_sent) return;
    slot.program_sent = program;
    uint8_t channel = uint8_t(std::clamp<int>(base[Channel], 1, 16));
    auto out = [&](MidiOutEvent::Kind kind, int a, int b) {
        MidiOutEvent e {kind, channel, uint8_t(a), uint8_t(b), 0, at};
        e.dest = dest_of(base[Port]); e.track = uint8_t(t);
        emit(e);
    };
    if (base[BankMsb]) out(MidiOutEvent::Kind::Control, 0, std::clamp<int>(base[BankMsb] - 1, 0, 127));
    if (base[BankLsb]) out(MidiOutEvent::Kind::Control, 32, std::clamp<int>(base[BankLsb] - 1, 0, 127));
    out(MidiOutEvent::Kind::Program, std::clamp<int>(program - 1, 0, 127), 0);
}

void EngineHost::midi_note_off(unsigned t, int key, uint64_t at) {
    if (!midi_offs_held) return;
    for (auto& off : midi_offs)
        if (off.on && off.track == t % track_count && off.key == key) {
            emit(off_event(off, at));
            off.on = false;
        }
}

bool EngineHost::midi_hold(unsigned t, int key, int64_t length, uint64_t at) {
    if (!out_wanted(t, key)) return true; // nothing went out to hold
    if (!midi_offs_held) return false;
    for (auto& off : midi_offs)
        if (off.on && off.track == t % track_count && off.key == key) { off.at = at + uint64_t(std::max<int64_t>(length, 0)); return true; }
    return false;
}

void EngineHost::midi_offs_due(uint64_t until) {
    if (!midi_offs_held) return;
    bool held = false;
    for (auto& off : midi_offs) {
        if (off.on && off.at < until && !slots[off.track].fx_notes) { emit(off_event(off, off.at)); off.on = false; }
        held |= off.on;
    }
    midi_offs_held = held;
}

void EngineHost::midi_all_off(unsigned track, uint64_t at) {
    if (!midi_offs_held) return;
    // When heard, even after a knob (a port or channel changed): Note Ons still waiting go out before their Offs.
    bool by = from_hand;
    from_hand = false;
    for (auto& off : midi_offs)
        if (off.on && (track == 255 || off.track == track % track_count)) {
            emit(off_event(off, slots[off.track].fx_notes ? note_at(off.track, off.key, false, int64_t(at)) : at));
            off.on = false;
        }
    from_hand = by;
}

void EngineHost::sync_stop(uint64_t at) {
    if (sync_started) sync.stop(at, [&](const MidiOutEvent& e) { emit(e); });
    sync_started = false;
}

// MIDI clock in: each pulse lets the sequencer through a 24th of a quarter more (ext_pulse_ticks) once its frame
// comes (a block after it arrived, to the frame: no block jitter).
void EngineHost::ext_release(uint64_t at) {
    while (ext_tail != ext_head && int32_t(ext_ring[ext_tail] - uint32_t(at)) <= 0) {
        ext_tail = (ext_tail + 1) % ext_ring.size();
        ++ext_clocks;
        sync.allow(ext_clocks);
        // Far behind the clock (a tempo jump), past swing's late sixteenths: a sixteenth more each pulse, played at once,
        // until it has caught up (a beat behind plays its 960 ticks over a few pulses, not in one block).
        uint32_t allowed = ext_base + (ext_clocks - 1) * ext_pulse_ticks;
        if (running && !count_left && tick_now + (stock_sync ? 0 : 4 * ext_pulse_ticks) < allowed) // use_stock_sync(): behind at all
            until_tick = std::min(until_tick, -double(std::min(allowed - tick_now, sixteenth_ticks)) * tick_length());
    }
}

void EngineHost::start_live(unsigned s, const PendingPunch& p) {
    auto& l = live[s % live_slots];
    if (p.target != l.target) { l.punch.clear(); l.target = p.target; } // a new signal: the old history is not its own
    l.punch.start(p.kind, p.depth, bar_length(), bar_length() / (4u << p.snap), p.tail, params_of(p.kind));
}

// Every slot on this target runs, held or not, so its history always holds what just played: a repeat's turns
// crossfade into what came before its slice, and the tape kinds read behind their start.
void EngineHost::run_live(uint8_t target, float* left, float* right, unsigned frames) {
    for (auto& k : kept) if (k.target == target) k.punch.process(left, right, frames); // pad-fx C: the pattern's, first
    for (auto& l : live) if (l.target == target && !stock_pad_kind(l.punch.kind_now())) l.punch.process(left, right, frames);
    if (stock_pad && target == 255) { // use_stock_pad_fx(): the stock app's, each at its slot's depth while held
        if (dsp::sample_rate() != stock_pad_rate) { stock_pad_rate = dsp::sample_rate(); stock_pad->prepare(stock_pad_rate); }
        stock_pad->set_tempo(float(tempo) / 10.0f);
        std::array<float, stock::PadFxBank::count> amount {};
        for (auto& l : live)
            if (l.target == 255 && l.punch.on() && stock_pad_kind(l.punch.kind_now()))
                amount[unsigned(l.punch.kind_now()) - punch_mpc_first] = l.punch.depth_now();
        for (unsigned fx = 0; fx < stock::PadFxBank::count; ++fx) stock_pad->set_amount(fx, amount[fx]);
        stock_pad->process(left, right, frames);
    }
}

void EngineHost::start_flex() {
    const auto& info = flex_beat(flex_pad);
    flex.start(info.kind, flex_mix / 100.0f, bar_length(), bar_length() / (4u << info.grid), 1);
    flex_left = bar_length();
    flex_waiting = false;
    flex_now.store(flex_pad, std::memory_order_relaxed);
}

// A lane's pick, on its tick (Quantize is the recording's: the point is where it was heard).
void EngineHost::pick_flex(unsigned pad) {
    if (stock_flex) { stock_flex->pick(pad % flex_shape_pads); return; }
    flex_pad = uint8_t(pad % flex_pads);
    flex_waiting = false;
    if (flex_pad) start_flex();
    else { flex.stop(); flex_now.store(0, std::memory_order_relaxed); }
}

void EngineHost::set_flex_mix(int value) {
    flex_mix = uint8_t(std::clamp(value, 0, 100));
    if (stock_flex) stock_flex->set_mix(flex_mix);
    else flex.set_depth(flex_mix / 100.0f);
}

void EngineHost::move_flex(unsigned t, unsigned param, int value) {
    if (param == motion_flex_mix) { set_flex_mix(value); flex_mix_by = int(t); return; }
    const unsigned pad = unsigned(std::clamp(value, 0, int(flex_pads) - 1));
    const bool on = flex_keep && pad == flex_pad;
    flex_keep = false;
    if (!on) pick_flex(pad);
    flex_by = int(t);
}

void EngineHost::restore_flex(unsigned t) {
    if (flex_by == int(t)) { pick_flex(0); flex_by = -1; }
    if (flex_mix_by == int(t)) { set_flex_mix(flex_mix_own); flex_mix_by = -1; }
}

void EngineHost::start_punch(const PendingPunch& p) {
    if (p.target != punch_target) { punch.clear(); punch_target = p.target; } // a new signal: the old history is not its own
    punch.start(p.kind, p.depth, bar_length(), bar_length() / (4u << p.snap), p.tail, params_of(p.kind));
}

void EngineHost::play_song_punches() {
    if (punch_from_song && tick_now >= song_punch_until) { punch.stop(); punch_from_song = false; }
    if (live_punch) return; // a punch held by hand wins
    unsigned step = (tick_now % bar) / sixteenth_ticks;
    for (unsigned n = 0; n < song.punch_count; ++n) {
        const auto& e = song.punches[n];
        if (e.bar != song_bar_now || e.step != step) continue;
        start_punch({false, e.target, PunchKind(e.kind % punch_count), e.depth / 100.0f, 2, 1});
        punch_from_song = true;
        song_punch_until = tick_now + std::max<uint32_t>(1, e.length) * sixteenth_ticks;
    }
}

// pad-fx C (round 2): punches kept with a track's pattern, each due from its tick as the pattern plays, in a kept
// slot of its own (a free one, else the one ending soonest), and let go after its length, at the end of the loop
// (`end`: the pattern's, or an editor's) at the latest: a pattern made shorter never leaves one sounding round its
// loop. The same punch ending on this tick (its part before the loop point, or the pass before) carries on in its
// slot, not started again. tick() sounds them after every track's are due, unless a live punch sounds (it wins).
void EngineHost::play_pattern_punches(unsigned t, const Pattern& pattern, uint32_t at, uint32_t end) {
    for (const auto& e : pattern.punches) {
        if (e.tick != at) continue;
        uint32_t until = tick_now + std::clamp<uint32_t>(e.length, 1, std::max<uint32_t>(end > at ? end - at : 1, 1));
        Kept* slot = nullptr;
        for (auto& k : kept) if (k.due && k.until <= tick_now && k.track == t && same_punch(k, e)) { slot = &k; break; }
        if (slot) { slot->until = until; continue; }
        for (auto& k : kept) if (!k.due || k.until <= tick_now) { slot = &k; break; }
        if (!slot) { slot = &kept[0]; for (auto& k : kept) if (k.until < slot->until) slot = &k; }
        if (slot->on) { slot->punch.stop(); slot->on = false; } // another punch's slot: this one starts from its own start
        if (e.target != slot->target) { slot->punch.clear(); slot->target = e.target; } // a new signal: the old history is not its own
        slot->track = uint8_t(t);
        slot->kind = PunchKind(e.kind % punch_count);
        slot->depth = e.depth / 100.0f;
        slot->snap = e.snap & 3u;
        slot->tail = e.tail % 3u;
        slot->due = true;
        slot->until = until;
    }
}

// The pattern track t plays, or its editor's loop, changed while its kept punches sound (Half Seq, a new length, Erase
// + pad, an undo): one the pattern still holds where it plays next goes on to where it ends now; the others let go
// on the next tick.
void EngineHost::fit_kept(unsigned t) {
    const auto& slot = slots[t % track_count];
    const Pattern& pattern = *patterns[t % track_count][slot.pattern % pattern_count];
    uint32_t length = std::max<uint32_t>(pattern.length, 1), elapsed = tick_now - slot.start, at = elapsed % length, end = length;
    uint32_t from = 0, span = 0;
    if (edit_loop(t % track_count, length, from, span)) { at = from + elapsed % span; end = from + span; }
    for (auto& k : kept) {
        if (!k.due || k.track != t) continue;
        uint32_t until = tick_now;
        for (const auto& e : pattern.punches) {
            uint64_t ends = std::min<uint64_t>(uint64_t(e.tick) + std::max<uint32_t>(e.length, 1), end);
            if (same_punch(k, e) && e.tick < at && at < ends) until = tick_now + uint32_t(ends - at);
        }
        k.until = until;
    }
}

bool EngineHost::edit_loop(unsigned t, uint32_t length, uint32_t& from, uint32_t& span) const {
    const auto& slot = slots[t % track_count];
    if (!slot.loop_ticks) return false;
    unsigned speed = speeds_now[t % track_count].load(std::memory_order_relaxed);
    from = uint32_t(std::min<uint64_t>(played_ticks(slot.loop_from, speed), UINT32_MAX));
    if (from >= length) return false;
    span = uint32_t(std::clamp<uint64_t>(played_ticks(slot.loop_ticks, speed), 1, length - from));
    return true;
}

void EngineHost::drop_kept(unsigned t) {
    for (auto& k : kept) if (k.due && k.track == t) k.until = std::min(k.until, tick_now);
}

// The transport stops (Stop, or the song at its end): the song's punch and every kept one let go now. Their lengths
// are counted in ticks, and none comes after this.
void EngineHost::drop_punches() {
    if (punch_from_song) { punch.stop(); punch_from_song = false; }
    for (auto& k : kept) { if (k.on) k.punch.stop(); k.on = k.due = false; }
}

void EngineHost::sound_kept(Kept& k) {
    k.punch.start(k.kind, k.depth, bar_length(), bar_length() / (4u << k.snap), k.tail, params_of(k.kind));
    k.on = true;
}

bool EngineHost::hand_punch() const {
    for (const auto& l : live) if (l.punch.on()) return true;
    return false;
}

DirectedTick EngineHost::directed(unsigned t, const Pattern& pattern, uint32_t at, uint32_t end, uint32_t base, uint32_t pass, unsigned lane) const {
    const auto direction = direction_of(directions_now[t % track_count].load(std::memory_order_relaxed));
    if (direction == PlayDirection::Forward || slots[t % track_count].kind == EngineKind::Audio) return {at, at + 1, 0};
    StepClock clock;
    clock.base = base;
    clock.q = std::max(1u, pattern.q());
    clock.speed = speed_of(speeds_now[t % track_count].load(std::memory_order_relaxed));
    return directed_tick(at, end, clock, direction, direction_seed(t, pass, lane));
}

// A kit or keygroup note's own sound (step SOUND and PLAY): its sample in place of the pad's, its way, and a draw for
// SLICE RND. RND (PLAY or SLICE) draws from where the note is, its pass and track: the same each time from the top.
StepSound EngineHost::step_sound(unsigned t, const Slot& slot, const Event& e, uint32_t pass) const {
    StepSound out;
    if (slot.kind != EngineKind::Sampler && slot.kind != EngineKind::Keygroup) return out;
    if (e.sample && e.sample <= sample_slots) out.sample = int32_t(e.sample) - 1;
    const uint32_t draw = step_hash(e.tick * 0x9e3779b9u ^ uint32_t(e.key) << 24 ^ direction_seed(t, pass, 0x5a17));
    switch (step_play(e.flags)) {
    case StepPlay::Forward: out.play = uint8_t(StepPlay::Forward); break;
    case StepPlay::Reverse: out.play = uint8_t(StepPlay::Reverse); break;
    case StepPlay::Random: out.play = uint8_t(draw & 1 ? StepPlay::Reverse : StepPlay::Forward); break;
    default: break;
    }
    if (e.slice == slice_random) out.pick = uint16_t(draw >> 8);
    return out;
}

// One note of a track's pattern on its tick: `at` where it starts in a loop of `loop` ticks (the pattern's, or its
// kit lane's own), on pass `pass` of that loop (trig conditions).
void EngineHost::play_event(unsigned t, Slot& slot, const Pattern& pattern, size_t n, uint32_t at, uint32_t loop, uint32_t pass, bool sound,
                            Slot::Held& holding) {
    const auto& events = pattern.events;
    const auto& e = events[n];
    if (e.flags & step_mute) return; // muted on Roll: kept, not played
    if (e.key > 127 && slot.kind != EngineKind::Sampler) return; // past 127: kit pads only
    const int played = pad_note(e.key, e.pitch); // the key, and over it what a kit pad plays at
    if (skipped(slot, unsigned(played), at)) return;
    // Roadmap P3: a kit pad's note kept with 16 Levels' cutoff plays at it (the sampler reads it above the semitones).
    const int cutoff = slot.kind == EngineKind::Sampler && e.cutoff ? e.cutoff - 1 : -1;
    const int slice = slot.kind == EngineKind::Sampler && e.slice ? e.slice - 1 : -1; // issue 24: a slice hit's slice (SLICE RND: 254)
    const int sounded = cutoff >= 0 || slice >= 0 ? pad_note(e.key, e.pitch, cutoff, slice) : played;
    const StepSound step = step_sound(t, slot, e, pass); // step SOUND and PLAY
    bool go = trig_plays(t, slot, e, pass);
    if (trig_weighed(e.condition, e.chance)) { // how it went, for PRE and NEI after it
        slot.weighed = true; slot.went = go;
        uint64_t bit = uint64_t(1) << (e.key % 64);
        auto& word = slot.keys_went[e.key / 64 % 4];
        slot.keys_weighed[e.key / 64 % 4] |= bit;
        word = go ? word | bit : word & ~bit;
    }
    if (!go || note_muted(t)) return; // Mute Notes (issue 27): weighed as ever, not played
    // Held for its length, a touch short; with Slide or Tie, until the next note starts (and past
    // it, so that note finds it held and takes it over: no new attack; a slide glides there).
    // A ratchet: its hits spread over its length, each held as long as a hit of that length would be;
    // Slide and Tie wait for a note of one hit.
    unsigned hits = e.hits();
    bool legato = hits == 1 && (e.flags & (step_slide | step_tie));
    double each = double(e.length) / hits;
    double ticks = each - (stock_pads ? 0.0 : std::min<double>(pattern.q(), each) * 0.1); // the stock app holds it for its length
    if (legato) {
        size_t next = n + 1;
        while (next < events.size() && events[next].tick == at) ++next;
        uint32_t to = next < events.size() && events[next].tick < loop ? events[next].tick : events.front().tick + loop;
        ticks = double(to - at) + sixteenth_ticks;
    }
    auto samples = std::max<int32_t>(int32_t(tick_length() * ticks), 64);
    // Accent: louder, and harder where velocity moves the sound.
    bool accent = e.flags & step_accent;
    int velocity = accent ? std::min(127, e.velocity + 24) : e.velocity;
    auto from = slot.held; // the note held into this tick takes this one, the first note on it
    slot.held = {};
    // For RANDOM: where the note is, so that each pass from the top draws the same (step_sound()'s way).
    const uint32_t place = std::max(step_hash(e.tick * 0x9e3779b9u ^ uint32_t(e.key) << 24 ^ direction_seed(t, pass, 0x3d1f)), 1u);
    const bool in_fx = into_fx(slot, sounded);
    const int32_t in_at = window_shifted(slot, midi_shift);
    // A line held into this note from the other side of a chain's coming or going, or that sounded where this one does
    // not (a print took over), ends, and the note starts it again.
    if (from.id && (!in_fx || from.sound != sound || !(sound || out_wanted(t, e.key)))) { end_by(slot, from.id, in_at); from = {}; }
    if (in_fx && !from.id && from.key >= 0) { // a kit's, from a pad past the chain
        engine_note_off(slot, from.key);
        cancel_off(slot, from.key);
        from = {};
    }
    if (in_fx && !sound && !out_wanted(t, e.key)) {
        // Frozen and with no MIDI out: its print has it, and only what the hand plays goes through the chain.
    } else if (in_fx) {
        NoteEvent note = fx_note(slot, sounded);
        note.velocity = uint8_t(std::max(velocity, 1)); note.accent = accent ? accent_gain : 1.0f; note.step = step;
        note.sound = sound; note.place = place;
        uint32_t id = from.id;
        if (id) {
            note.kind = NoteEvent::Kind::Slide; note.id = id; note.from = int16_t(from.key & 0xff); note.glide = from.glide; note.at = in_at;
            if (is_kit(slot)) note.pad_from = from.key;
            for (const auto& off : slot.offs) if (off.key >= 0 && off.id == id) note.tail = int32_t(block_at) + off.samples - in_at;
            slot.notes->push(note);
            if (!owe_off(slot, id, owed_key(note), samples, sound, in_at)) id = 0;
        } else {
            id = start_note(slot, note, samples, midi_shift);
        }
        if (legato && id) holding = {is_kit(slot) ? int16_t(played) : int16_t(e.key), int16_t(e.key), (e.flags & step_slide) != 0, id, sound};
    } else {
        if (sound) {
            float gain = accent ? accent_gain : 1.0f;
            if (from.key >= 0) {
                engine_slide(slot, from.key, played, velocity, from.glide, gain);
                if (from.key != played) cancel_off(slot, from.key);
            } else {
                engine_note_on(slot, sounded, velocity, gain, step);
            }
            schedule_off(slot, played, samples);
        }
        // MIDI: a tie onto the same key goes on; else the notes overlap, which a mono synth plays legato.
        if (from.midi != e.key || !midi_hold(t, e.key, samples, seq_frame()))
            midi_note(t, e.key, velocity, seq_frame(), samples);
        if (legato) holding = {int16_t(played), int16_t(e.key), (e.flags & step_slide) != 0};
    }
    for (unsigned k = 1; k < hits; ++k) { // the ratchet's other hits, each on its frame (run_hits)
        if (slot.hits_waiting == slot.hits.size()) break;
        PendingHit hit;
        hit.key = pad_note(e.key, std::clamp(e.pitch + e.hit_pitch(k), -48, 48), cutoff, slice);
        hit.midi = int16_t(e.key);
        hit.velocity = uint8_t(e.hit_velocity(velocity, k));
        hit.accent = accent;
        hit.sound = sound;
        hit.samples = std::max<int32_t>(1, int32_t(std::lround(k * each * tick_length())));
        hit.length = samples;
        hit.shift = int32_t(midi_shift); // a MIDI track ahead (play_ahead()): its MIDI that far from where the hit falls
        hit.step = step;
        hit.place = std::max(step_hash(place ^ k), 1u);
        for (auto& h : slot.hits)
            if (h.key < 0) { h = hit; ++slot.hits_waiting; break; }
    }
}

void EngineHost::strike_click(bool first, unsigned wait) {
    if (click_sound && !stock_click) {
        click_ring ^= 1;
        click_rings[click_ring] = {&click_hits()[click_sound][first ? 0 : 1], 0, wait};
        return;
    }
    click_env = 1; click_phase = 0; click_wait = wait;
    click_step = (first ? 1568.0f : 1046.0f) / dsp::sample_rate();
    click_accent = first ? 1.0f : 0.6f; click_pulse = stock_click ? unsigned(std::lround(dsp::sample_rate() / 1000.0)) : 0;
    if (stock_click) click_wait += block_at; // on its tick's frame, not the block's first
    click_fall = std::pow(0.9985f, dsp::model_rate / dsp::sample_rate());
}

void EngineHost::tick() {
    // Count-In: a bar of the metronome before the song starts.
    if (count_left) {
        unsigned done = bar - count_left;
        if (done % beat == 0) {
            strike_click(done == 0, pdc.total); // as late as what it counts (roadmap P4)
            count_beat.store(done / beat + 1, std::memory_order_relaxed);
        }
        --count_left;
        count_rest.store(count_left, std::memory_order_relaxed);
        if (!count_left) count_beat.store(0, std::memory_order_relaxed);
        until_tick += tick_length();
        // The arps' and Note Repeat's clock ran through the count-in: it starts again with the take's first tick, so
        // Seq Record writes their notes from the pattern's start, not a bar on.
        if (!count_left) { arp_ticks = 0; until_arp = until_tick; arp_origin = tick_now; }
        return;
    }
    // The song's clocks start with its first tick, after any count-in: Start from the top, else Song Position and Continue.
    if (!sync_started) {
        sync_started = true;
        uint32_t from = song_mode ? song_bar_now * bar + tick_now % bar : tick_now;
        sync.start(frame_now + block_at, double(from) / ticks_per_quarter, from * tick_length() / clock.frames_a_second(), quarter_samples(),
                   [&](const MidiOutEvent& e) { emit(e); });
    }
    // Punches waiting for their grid, and Flex Beat for its sixteenth.
    for (unsigned s = 0; s < live_slots; ++s) {
        auto& p = live[s].pending;
        if (p.waiting && tick_now % (4 * ticks_per_quarter / (4u << p.snap)) == 0) { p.waiting = false; start_live(s, p); }
    }
    if (flex_waiting && tick_now % sixteenth_ticks == 0) start_flex();
    // The metronome: every beat while playing, higher on the bar.
    if (click && tick_now % beat == 0) strike_click(bar_phase() == 0, pdc.total); // as late as what it counts (roadmap P4)
    // A pattern render ends after its ticks, on the frame.
    if (!bounce_song && render_out.running() && tick_now >= bounce_ticks) render_out.finish(block_at);
    if (bar_phase() == 0) { freeze_at_bar(); bar_start(); } // freeze plan F2b: a frozen track switches on a bar line
    if (!running) { invalidate_playback_views(PlaybackView::State::Stopped); return; }
    // Issue 40: mutes and solos pressed while playing with Rec quantize on, on their step, before this tick's notes. A
    // transport that jumped back (a loop, a locate) more than a step before it: now.
    if (mute_wait_set | solo_wait_set | pad_waits)
        for (unsigned t = 0; t < track_count; ++t)
            if (waits_on(t) && (tick_now >= wait_due[t] || wait_due[t] - tick_now > wait_grid[t])) mutes_due(int(t));
    if (song_mode && !song.tempo.empty()) follow_lane(); // roadmap P5: the tempo lane, this tick's tempo before its length
    if (!song_mode) follow_pattern_tempo(); // a pattern's own tempo changes, likewise (Pattern::tempos)
    if (!song_mode) // roadmap P5: follow actions due on this tick, before the tick's notes (a launch waiting for its bar first)
        for (unsigned t = 0; t < track_count; ++t) {
            auto& slot = slots[t];
            if (slot.follow_do && slot.queued == 255 && !slot.chained && !slot.silent && tick_now >= slot.follow_at) follow(t);
        }
    if (song_mode && tick_now % sixteenth_ticks == 0) play_song_punches();
    for (unsigned t = 0; t < track_count; ++t) {
        auto& slot = slots[t];
        bool sound = slot.engine != nullptr, midi = out_channel[t] && out_mode[t]; // an empty track may still play MIDI out
        if ((!sound && !midi) || slot.silent) {
            playback_views[t].store(uint64_t(PlaybackView::State::NoPosition) << 41, std::memory_order_release);
            drop_kept(t); // pad-fx C: its pattern's punches stop with it
            if (slot.print_on || slot.print.playing()) { slot.print.release(dsp::sample_rate()); slot.print_on = false; } // a STOP, no clip
            if (slot.audio.player.playing()) slot.audio.player.release(dsp::sample_rate()); // freeze plan F3
            slot.audio_last = UINT32_MAX;
            slot.print_none = false;
            continue;
        }
        const auto& pattern = *patterns[t][slot.pattern];
        uint32_t length = std::max<uint32_t>(pattern.length, 1);
        uint32_t elapsed = tick_now - slot.start;
        uint32_t at = elapsed % length, end = length; // where its loop ends
        uint32_t pass = elapsed / length; // trig conditions count the pattern's passes from where it began
        uint32_t from = 0, span = 0, base = 0;
        if (edit_loop(t, length, from, span)) { at = from + elapsed % span; pass = elapsed / span; end = from + span; base = slot.loop_from; } // its bars over and over
        Speed sp = speed_of(speeds_now[t].load(std::memory_order_relaxed)); // published as written (its pattern plays scaled)
        const uint32_t heard = directed(t, pattern, at, end, base, pass).from; // the step it plays, backward or shuffled
        const int position = int(uint64_t(heard) * sp.num / sp.den);
        positions_now[t].store(position, std::memory_order_relaxed);
        publish_playback_view(t, slot.pattern, position);
        starts_now[t].store(slot.start, std::memory_order_relaxed);
        if (!pattern.punches.empty()) play_pattern_punches(t, pattern, at, end); // pad-fx C: punches kept with it
        passes_now[t].store(pass, std::memory_order_relaxed);
        if (at == 0 && int(t) == cue_track) { take.go(block_at); cue_track = -1; } // Rec length Seq: the take starts with the pattern
        if (slot.freeze && sound) print_tick(t, slot, at, length); // freeze plan F2b
        if (slot.kind == EngineKind::Audio) audio_tick(t, slot, at); // freeze plan F3: its pattern's take
        // Its print plays the notes: they go out by MIDI alone (freeze plan F2d: a deep freeze's engine never hears them).
        const bool seq = sound && !slot.print_on && !(slot.freeze && slot.freeze->deep);
        if (slot.kind == EngineKind::Midi) play_ahead(t, slot, seq); // a MIDI track early by its DELAY
        else play_tick_notes(t, slot, tick_now, slot.pattern, slot.start, seq);
    }
    { // pad-fx C, after this tick's punches are due (one may carry on from the same punch ending here): a kept punch's
      // length; a live punch wins while it sounds, the kept ones back for the rest of theirs after
        bool hand = hand_punch();
        for (auto& k : kept) {
            if (k.due && tick_now >= k.until) k.due = false;
            if (k.on && (!k.due || hand)) { k.punch.stop(); k.on = false; }
            else if (!k.on && k.due && !hand) sound_kept(k);
        }
    }
    // Where this tick fell, for a hit heard then (place_at): after the positions, which the release publishes too.
    uint32_t head = tick_head.load(std::memory_order_relaxed);
    tick_ring[head % tick_ring_size].store(uint64_t(uint32_t(frame_now + block_at)) | uint64_t(tick_now) << 32, std::memory_order_relaxed);
    tick_frames.store(float(tick_samples(tick_now) / speed), std::memory_order_relaxed);
    tick_head.store(head + 1, std::memory_order_release);
    until_tick += tick_samples(tick_now);
    ++tick_now;
    tick_count.store(tick_now, std::memory_order_relaxed);
}

// One track's notes and lanes on tick `at_tick` of `pattern_index`, begun on tick `start` (tick()'s, or a MIDI
// track's ahead of it: play_ahead()).
void EngineHost::play_tick_notes(unsigned t, Slot& slot, uint32_t at_tick, unsigned pattern_index, uint32_t start, bool seq) {
    const auto& pattern = *patterns[t][pattern_index % pattern_count];
    uint32_t length = std::max<uint32_t>(pattern.length, 1);
    uint32_t elapsed = at_tick - start;
    uint32_t at = elapsed % length, pass = elapsed / length, end = length, base = 0;
    uint32_t from = 0, span = 0;
    if (edit_loop(t, length, from, span)) { at = from + elapsed % span; pass = elapsed / span; end = from + span; base = slot.loop_from; } // its bars over and over
    // The ticks this one plays: itself, or with a direction (model/step_order.h) its place in the step the order puts here.
    const DirectedTick here = directed(t, pattern, at, end, base, pass);
    if (slot.engine && (at == 0 || !pattern.motion.empty() || slot.locks_on || slot.ramps_on || slot.ramps_stale))
        play_motion(t, slot, pattern, here.from, here.to, at == 0);
    const auto& events = pattern.events;
    Slot::Held holding; // this tick's own Slide or Tie, for the notes of a later one
    bool lanes = !pattern.lanes.empty();
    for (size_t n = pattern.lower(here.from); n < events.size() && events[n].tick < here.to; ++n)
        if (!lanes || !pattern.own_lane(events[n].key)) play_event(t, slot, pattern, n, events[n].tick, length, pass, seq, holding);
    for (const auto& l : pattern.lanes) { // kit lanes of their own length (roadmap P1): each loops, and counts its passes, alone
        uint32_t loop = std::max<uint32_t>(std::min(l.length, pattern.length), 1); // lane_length(l.key), without looking l up again
        if (loop >= length) continue;
        const uint32_t lane_pass = elapsed / loop;
        const DirectedTick lane = directed(t, pattern, elapsed % loop, loop, 0, lane_pass, l.key + 1u);
        for (size_t n = pattern.lower(lane.from); n < events.size() && events[n].tick < lane.to; ++n)
            if (events[n].key == l.key) play_event(t, slot, pattern, n, events[n].tick, loop, lane_pass, seq, holding);
    }
    if (holding.key >= 0) slot.held = holding;
}

// A MIDI track's negative DELAY: an instrument heard that much after its MIDI (one on a computer, played back over
// USB-C) lands with the rest. Its MIDI goes that much before its frame is heard; what the output's latency does not
// cover, the track's notes and lanes play ahead of the other tracks, `lead` ticks, each tick's MIDI at its own frame
// less the delay (midi_shift). A new start (Play, a launch now, Locate) plays from there again. Past the next bar
// line it reads what that bar plays, a launch waiting for it included (whose Note Offs and program go first, there and
// not again at the bar); where that is not known yet (Song's clips, a follow action, a chained track) it waits for it.
int64_t EngineHost::midi_early(unsigned t) const {
    if (!is_midi(t)) return 0;
    int ms = slots[t % track_count].base[midi_track::Delay];
    return ms < 0 ? int64_t(std::lround(-ms * dsp::sample_rate() / 1000.0)) : 0;
}

// Where the read-ahead had got to is the old place's: from a new one (Play from the top, Locate, MTC) it starts again
// at tick_now. Else, with the pattern's start the same (0), a track stopped further on skipped every tick until the
// playhead got back there: its notes came bars late after Play (issue 59).
void EngineHost::restart_ahead() {
    for (auto& s : slots) {
        s.ahead_next = 0; s.ahead_start = s.ahead_bar = UINT32_MAX;
        s.ahead_pattern = s.ahead_queued = 255;
    }
}

void EngineHost::play_ahead(unsigned t, Slot& slot, bool seq) {
    const int64_t early = midi_early(t);
    const int64_t need = early - int64_t(clock.latency_frames());
    uint32_t lead = 0;
    // Ahead by what the latency does not cover, past the end of the next block: a block's MIDI is taken once it is
    // rendered, so a tick left for the next one goes out as late as that block's end. At most a sixth of a beat.
    // MIDI FX take a whole `block` of it, however long this one is (note_fx_back()).
    const double ahead = double(need) + double(block_frames > block_at ? block_frames - block_at : 0) + (slot.fx_notes ? block : block_frames);
    if (need > 0 && !slot.chained) lead = uint32_t(std::min(double(ticks_per_quarter / 6), std::ceil(ahead / std::max(1.0, tick_samples(tick_now)))));
    // Where this track's ticks were last read from: a launch read ahead that came as read is kept; any other change
    // starts again here.
    if (slot.ahead_bar != UINT32_MAX && slot.start == slot.ahead_bar && slot.pattern == slot.ahead_queued) {
        slot.ahead_start = slot.start; slot.ahead_pattern = slot.pattern;
    } else if (slot.start != slot.ahead_start || slot.pattern != slot.ahead_pattern) {
        slot.ahead_start = slot.start; slot.ahead_pattern = slot.pattern; slot.ahead_next = tick_now;
    }
    slot.ahead_bar = slot.ahead_bar != UINT32_MAX && slot.ahead_bar <= tick_now ? UINT32_MAX : slot.ahead_bar;
    const uint32_t next_bar = tick_now - bar_phase() + bar;
    uint32_t last = tick_now + lead;
    // A launch, an off or a scene's mute waiting for a later bar line (Launch at the end): the pattern plays on past this one.
    const bool launches = slot.queued != 255 && launch_due(t, next_bar);
    const bool stops = slot.off_queued && next_bar >= slot.launch_at, muted = (scene_mute_set >> t & 1) && next_bar >= scene_at;
    if (song_mode || slot.chained || stops || muted) last = std::min(last, next_bar - 1); // off, or a scene's mute: nothing past its bar
    if (slot.follow_do && slot.follow_at > tick_now) last = std::min(last, slot.follow_at - 1);
    // From where the read-ahead got to (the ticks before it were read already), the frames from this tick to it
    // counted at once and carried as they are, rounded once each tick.
    uint32_t tk = std::max(tick_now, slot.ahead_next);
    double to = tk > last ? 0.0 : ticks_frames(tick_now, tk);
    for (; tk <= last; to += tick_samples(tk), ++tk) {
        const bool queued = tk >= next_bar && launches;
        const int64_t shift = int64_t(std::lround(to)) - early;
        if (queued && slot.ahead_bar != next_bar) { // the launch's: the old pattern's notes end, the new one's program
            slot.ahead_bar = next_bar; slot.ahead_queued = slot.queued;
            const uint64_t at = uint64_t(std::max<int64_t>(0, int64_t(frame_now + block_at) + shift));
            if (slot.queued != slot.pattern) { if (slot.fx_notes) end_owed(slot, window_at(slot, at)); else midi_all_off(t, at); }
            clip_program(t, at, slot.queued);
        }
        midi_shift = shift;
        play_tick_notes(t, slot, tk, queued ? slot.queued : slot.pattern, queued ? next_bar : slot.start, seq);
        slot.ahead_next = tk + 1;
    }
    midi_shift = 0;
}

// The input source, as Sample Record, Audio Recall and Monitor hear it, after the gain.
void EngineHost::select_input(const int32_t* input, const float* usb, unsigned frames) {
    auto source = InputSource(source_now.load(std::memory_order_relaxed));
    // The mic or the rear inputs while the ADC is routed to the other one: silence, not the other input.
    if (source_taken.load(std::memory_order_relaxed) && (source == InputSource::Mic || from_rear(source))) input = nullptr;
    constexpr float scale = 1.0f / 2147483648.0f;
    for (unsigned f = 0; f < frames; ++f) {
        float l = 0, r = 0;
        if (source == InputSource::Resample) { l = master_l[f]; r = master_r[f]; }
        else if (source == InputSource::Track) { l = tap_l[f]; r = tap_r[f]; }
        else if (from_usb(source)) { if (usb) { l = usb[2 * f]; r = usb[2 * f + 1]; } }
        else if (input) { l = input[2 * f] * scale; r = input[2 * f + 1] * scale; }
        switch (source) {
        case InputSource::Mic: l = r = (l + r) * 0.5f; break; // one widget on both ADC sides: their average
        case InputSource::RearL: case InputSource::UsbL: r = l; break;
        case InputSource::RearR: case InputSource::UsbR: l = r; break;
        default: break;
        }
        record_l[f] = l * record_gain; record_r[f] = r * record_gain;
    }
}

void EngineHost::knob_targets() {
    for (unsigned t = 0; t < track_count; ++t)
        slots[t].sampler.set_knob_pads(knob_heard ? knob_pads[t][0] : 0, knob_heard ? knob_pads[t][1] : 0);
}

void EngineHost::knob_command(const Command& c) {
    switch (c.index) {
    case 0: knob.set_kind(EffectKind(c.value), pool); knob_in.set_kind(EffectKind(c.value), pool); break;
    case 1: knob.set_param(c.pattern, c.value); knob_in.set_param(c.pattern, c.value); break;
    case 2: knob_heard = c.value & 1; knob_rec = (c.value & 2) != 0; break;
    case 3: knob_tracks = uint16_t(c.position); break;
    case 5: // the stock app's Knob FX insert (use_stock_pads()): its effect, `position` 1 on, 2 bypassed, bits 8-15 a
            // card VST2 effect's plug-in entry (phase 9); its values reset
        stock_knob.on = c.position & 1; stock_knob.bypass = (c.position & 2) != 0;
        stock_knob.plugin = uint8_t(c.position >> 8);
        if (c.value >= 0 && c.value < 256 && stock_knob.fx != unsigned(c.value)) {
            stock_knob.fx = uint8_t(c.value);
            stock_knob.values = stock_knob_defaults(stock_knob.fx);
        }
        if (stock_pads) stock_knob_setup();
        return;
    case 6: stock_knob_low = uint16_t(c.value); return; // a value's low 16 bits
    case 7: { // its high ones: value `pattern` of the insert's effect
        const uint32_t bits = uint32_t(stock_knob_low) | (uint32_t(uint16_t(c.value)) << 16);
        float v;
        std::memcpy(&v, &bits, 4);
        if (c.pattern < stock_knob.values.size() && v >= 0 && v <= 1) { stock_knob.values[c.pattern] = v; if (stock_pads) stock_knob_apply(); }
        return;
    }
    case 4: {
        if (c.track >= track_count || c.pattern > 3) break;
        auto& word = knob_pads[c.track][c.pattern / 2];
        unsigned shift = (c.pattern % 2) * 32;
        word = (word & ~(uint64_t(0xffffffffu) << shift)) | (uint64_t(c.position) << shift);
        break;
    }
    default: break;
    }
    knob_targets();
}

void EngineHost::render(int32_t* out, unsigned frames, float volume, const int32_t* input, float* stems, const float* usb,
                        int32_t* fixed) {
    static thread_local bool flushed = false;
    if (!flushed) { // the thread's first block: denormals off; kept to its core when pinned, and known (roadmap P2)
        flush_denormals();
        flushed = true;
        if (pin_audio >= 0) keep_to_core(pin_audio);
#if defined(__linux__)
        audio_tid.store(int(syscall(SYS_gettid)), std::memory_order_release);
#endif
    }
    blocks_seen.fetch_add(1, std::memory_order_relaxed);
    if (stock_pads && stock_knob_rate != dsp::sample_rate()) stock_knob_setup(); // a new rate (its tables made in use_stock_pads())
    // Whether a monitor wanted USB-C in this block (direct monitoring plays it then), however the block ends.
    usb_wanted = false; usb_want_l = usb_want_r = 0;
    struct HeardUsb {
        EngineHost& host;
        ~HeardUsb() {
            host.usb_gain_l.store(host.usb_want_l, std::memory_order_relaxed); host.usb_gain_r.store(host.usb_want_r, std::memory_order_relaxed);
            host.usb_heard_now.store(host.usb_wanted, std::memory_order_relaxed);
        }
    } heard_usb {*this};
    if (is_parked) { // a project load on the loader's thread (park()): silent and still until it lets go
        if (!park_over()) {
            play_parked(out, frames, stems);
            if (fixed) std::fill(fixed, fixed + 2 * std::min(frames, block), 0);
            return;
        }
        is_parked = false; park_wanted = 0; // the loader's project plays from here, faded in from silence
        frame_now += parked_frames; parked_frames = 0;
    } else if (park_wanted && park_over()) {
        park_wanted = 0; // called off while fading out: back up, and the commands behind it go on
    }
    for (auto& q : limbo) if (q && retired_patterns.push(q)) q = nullptr; // retired copies the queue had no room for
    for (auto& q : freeze_limbo) if (q && done_freezes.push(q)) q = nullptr; // and prints' packs (freeze plan F2b)
    pager.block();
    // Samples first: a command sent after a sample was offered (the browser's
    // preview, played as soon as it is in) must find the new one, not be cut by it.
    Offer offer;
    while (offers.pop(offer)) {
        if (offer.slot > preview_slot) continue;
        for (auto& slot : slots) slot.sampler.sample_gone(offer.slot); // nothing may play the old one past here
        const SampleData* old = samples[offer.slot];
        samples[offer.slot] = offer.sample;
        if (old && !retired.push(old)) samples[offer.slot] = old; // no room to give it back: keep it, try later
    }
    take_plugins();
    // Where this block sits against CLOCK_MONOTONIC, for MIDI out and in.
    clock.stamp(int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()), frame_now);
    frames = std::min(frames, block);
    const bool whole = whole_blocks.load(std::memory_order_relaxed); // one dispatch a block (roadmap P2), below
    if (note_fx_allowed != (whole && !note_fx_out)) {
        note_fx_allowed = !note_fx_allowed;
        block_at = 0;
        for (unsigned t = 0; t < track_count; ++t) follow_note_fx(t);
    }
    // The commands due at the block's start; a timed note later in it splits the block at its frame, below.
    unsigned next_command = take_commands(0, frames);
    play_handed();       // a device's pads read in this cycle (hand_note()), at the block's start
    plan_compensation(); // roadmap P4: how late each path plays this block
    plan_keys();         // and which chains wait for the tracks keying them
    midi_thinned(frames); // MIDI tracks' slot values that waited their 2 ms
    midi_inputs(input, usb, frames); // and their inputs as their sound
    ++block_count;
    auto block_start = std::chrono::steady_clock::now();
    // The tracks' own work goes to the render workers too once it is worth waking them for, and never while one
    // plug-in plays in two places (it would be asked for two blocks at once).
    bool parallel = workers.workers() && parallel_allowed.load(std::memory_order_relaxed) && track_work_ns >= parallel_from_ns
                 && !plugin_in_two_places();
    // One dispatch a block (roadmap P2): the workers woken now wait awake while this block is sequenced, so their
    // wake-up is not added to the block's time; after the block's last run they sleep until the next.
    if (whole && parallel) workers.wake();
    guard(); // the overload guard, at the block's first frame (roadmap P2)
    track_ns.fill(0);
    if (reformatting) { // a new rate: silent until the Reload has built everything again at it
        invalidate_playback_views(running ? PlaybackView::State::Transition : PlaybackView::State::Stopped);
        std::fill(out, out + 2 * frames, 0);
        if (fixed) std::fill(fixed, fixed + 2 * frames, 0);
        if (stems) std::fill(stems, stems + size_t(track_count) * block, 0.0f);
        silence_live_stems();
        for (auto* level : {&out_levels[0], &out_levels[1], &in_levels[0], &in_levels[1]}) level->store(0, std::memory_order_relaxed);
        frame_now += frames;
        if (park_wanted) { park_gain = Ease {0, 0, 0}; go_parked(); } // silent already: no fade to wait for
        return;
    }
    // The clock tempo-synced effects follow: quarters since Play (on from where it was while stopped).
    effect_clock_now = fx_clock; // this thread's effects hear this host's clock (a print host beside the live one)
    fx_clock->quarter = tick_length() * ticks_per_quarter;
    if (running) fx_clock->beats = (double(tick_now) - std::max(until_tick, 0.0) / tick_length()) / ticks_per_quarter;
    // The transport plug-ins hear: playing once any count-in is over (when MIDI clock out starts too), at the song's
    // place counted as Song Position is (Song: from the song's first bar), the tempo and the time signature.
    fx_clock->bpm = tempo / 10.0;
    fx_clock->sig_beats = std::max(1u, bar / std::max(beat, 1u));
    fx_clock->sig_unit = std::max(1u, 4 * ticks_per_quarter / std::max(beat, 1u));
    fx_clock->block = block_count;
    fx_clock->playing = running && !count_left;
    const bool song_loops = song_mode && song.looping() && !(bounce_song && render_out.running()); // the mixdown plays through, as bar_start()
    if (fx_clock->playing) {
        unsigned bar_ticks = std::max(bar, 1u), in_bar = tick_now % bar_ticks;
        // The next tick's bar: one on from song_bar_now when it starts a bar (bar_start() has not counted it yet).
        double from = song_mode ? double(tick_now && !in_bar ? song_bar_now + 1 : song_bar_now) * bar_ticks + in_bar : double(tick_now);
        // The loop comes round on the tick due now (bar_start() takes it there): its top, not its end.
        if (song_loops && until_tick <= 0 && from == double(song.loop_end) * bar_ticks) from = double(song.loop_start) * bar_ticks;
        fx_clock->song = std::max(0.0, (from - std::max(until_tick, 0.0) / tick_length()) / ticks_per_quarter);
    }
    // Its range, while it will come round: not from past its end.
    const double quarters_a_bar = double(std::max(bar, 1u)) / ticks_per_quarter;
    const bool comes_round = song_loops && fx_clock->song < song.loop_end * quarters_a_bar;
    fx_clock->loop_from = comes_round ? song.loop_start * quarters_a_bar : 0;
    fx_clock->loop_to = comes_round ? song.loop_end * quarters_a_bar : 0;
    if (mods_on) run_modulators(frames); // roadmap P4: before the tracks' buffers are cleared (a follower hears the last block)
    bool solo = false;
    for (auto& strip : loop_strips) solo |= strip.solo && loops.on();
    for (unsigned n = 0; n < sub_count; ++n) solo |= sub_soloing(n); // the mixer: a submix's solo solos its tracks
    for (auto& slot : slots) {
        solo |= slot.soloing();
        // An empty track (no engine, no print sounding) is read by nothing this block (every reader asks for its
        // engine first): its buffers are left as they are, and cleared again once it plays.
        if (!slot.engine && !slot.print.sounding()) { slot.knob_pad_fed = false; slot.print_fed = false; continue; }
        std::fill(slot.buffer, slot.buffer + frames, 0.0f);
        std::fill(slot.left, slot.left + frames, 0.0f); std::fill(slot.right, slot.right + frames, 0.0f);
        slot.knob_pad_fed = false;
        for (unsigned b = 0; b < bus_count; ++b) // pad sends: only what the last block wrote needs clearing
            if ((slot.send_pad_fed >> b) & 1) { std::fill(slot.pad_sends->l[b], slot.pad_sends->l[b] + block, 0.0f); std::fill(slot.pad_sends->r[b], slot.pad_sends->r[b] + block, 0.0f); }
        slot.send_pad_fed = 0;
        for (unsigned fed = slot.sub_pad_fed; fed; fed &= fed - 1) { // pads sent to submixes: as the sends
            const unsigned n = unsigned(__builtin_ctz(fed));
            std::fill(slot.pad_subs->l[n], slot.pad_subs->l[n] + block, 0.0f);
            std::fill(slot.pad_subs->r[n], slot.pad_subs->r[n] + block, 0.0f);
        }
        slot.sub_pad_fed = 0;
        slot.pad_routes = slot.engine == &slot.sampler ? slot.sampler.routes() : 0;
        slot.print_fed = false; // freeze plan F2b: this block's print, from the first run a voice sounds in
        if (knob_heard && slot.engine == &slot.sampler) { // Knob FX on kit pads: they play apart, into the slot's knob_pad_l / knob_pad_r
            std::fill(slot.knob_pad_l, slot.knob_pad_l + frames, 0.0f); std::fill(slot.knob_pad_r, slot.knob_pad_r + frames, 0.0f);
        }
    }

    // Pad stems: this block's ring, when a render takes them, and their rows cleared.
    {
        StemRing* ring = stem_ring.load(std::memory_order_acquire);
        pad_stem_ring = ring && ring->pads() ? ring : nullptr;
        if (pad_stem_ring) std::fill(pad_stem_rows.get(), pad_stem_rows.get() + size_t(pad_stem_ring->pads()) * 2 * block, 0.0f);
    }
    // Sidechain on one kit pad: the sampler plays that pad apart, into key_pad_l / key_pad_r.
    int pad_keyed = -1; // the key track, when its key is one of its pads
    if (comp.keyed() && comp.key_pad() < sampler_pads) {
        auto& ks = slots[comp.key() % track_count];
        if (ks.engine == &ks.sampler) pad_keyed = int(comp.key() % track_count);
    }
    if (pad_keyed >= 0) { std::fill(key_pad_l, key_pad_l + frames, 0.0f); std::fill(key_pad_r, key_pad_r + frames, 0.0f); }

    // The Looper's time is the sequencer's at the block's first frame (run_loops() comes after the block is played).
    loop_running = running; loop_counting = count_left > 0;
    loop_tick = running ? double(tick_now) - until_tick / tick_length() : 0;
    // Render up to each step, play the step, carry on: steps land on the sample, and so do notes played by hand.
    // One dispatch a block (roadmap P2): this pass only sequences, each track's engine calls past the first frame
    // kept for its job below; the old way renders every track up to each step here.
    deferring = whole;
    keyed_pad = pad_keyed;
    cut_count = 0;
    block_frames = frames;
    unsigned done = 0;
    bool knob_placed = false;
    while (done < frames) {
        if (next_command <= done) next_command = take_commands(done, frames);
        if (!knob_placed) { // the Knob FX insert's playhead (Pumper), as the stock app gives it: the tick the block's first
            knob_placed = true; // frame is in (tick_now is the next to play, until_tick frames on), Play on this frame
            stock_knob_playing = running && !count_left; // included; not during a count-in
            stock_knob_tick = until_tick > 0 && tick_now ? tick_now - 1 : tick_now;
        }
        unsigned n = std::min(frames, next_command) - done;
        bool held = false; // following MIDI clock in: the next tick waits for its pulse
        if (running) {
            ext_release(frame_now + done);
            if (until_tick <= 0) { // a tick is due: it plays, unless MIDI clock in has not let it through yet
                held = ext_gate && !count_left && tick_now >= ext_base + ext_clocks * ext_pulse_ticks;
                if (!held) { block_at = done; tick(); continue; }
                if (ext_tail != ext_head) n = std::clamp<unsigned>(unsigned(int32_t(ext_ring[ext_tail] - uint32_t(frame_now + done))), 1, n);
            } else {
                n = std::min<unsigned>(n, unsigned(std::ceil(until_tick / speed)));
            }
        }
        // The arps' and Note Repeat's clock: a tick at the start of the run it falls in. With keys held (or a swung
        // step to come) the run ends where the next is due, so each repeat plays on its own frame, as the
        // sequencer's notes do; with none, the runs are not split for ticks that play nothing.
        if (until_arp <= 0) { block_at = done; arp_tick(); until_arp += arp_tick_length(); continue; }
        if (arp_live()) n = std::min({n, unsigned(std::ceil(until_arp)), next_late()});
        // Ratchets' hits on their frames: the run ends where the next one is due.
        n = std::min(n, next_hit());
        block_at = done;
        for (unsigned t = 0; t < track_count; ++t) run_hits(t, slots[t], n);
        // Note-offs and late arp notes first, track by track (they may send MIDI out), then the engines, each
        // track's apart: on the render workers too when there is enough to share (render_pool.h).
        for (auto& slot : slots) {
            if (!slot.engine) continue;
            run_offs(slot, n);
            run_late(slot, n);
            if (!whole && slot.engine == &slot.sampler) { // one dispatch a block: render_engine() points them, run by run
                bool pad_key = pad_keyed >= 0 && &slot == &slots[unsigned(pad_keyed)];
                slot.sampler.set_key_pad(pad_key ? int(comp.key_pad()) : -1, pad_key ? key_pad_l + done : nullptr, pad_key ? key_pad_r + done : nullptr);
                slot.sampler.set_knob_out(knob_heard ? slot.knob_pad_l + done : nullptr, knob_heard ? slot.knob_pad_r + done : nullptr);
                for (unsigned b = 0; b < bus_count; ++b) slot.sampler.set_send_out(b, slot.pad_sends->l[b] + done, slot.pad_sends->r[b] + done);
                const unsigned t = unsigned(&slot - slots.data());
                slot.sampler.set_stem_out(pad_stem_ring ? pad_stem_ring->pad_rows(t) : nullptr, pad_stem_rows.get(), block, done);
                for (unsigned n = 0; n < sub_count; ++n) slot.sampler.set_sub_out(n, slot.pad_subs->l[n] + done, slot.pad_subs->r[n] + done);
                if (slot.stock_knob_io) slot.sampler.set_stock_knob_out(slot.stock_knob_io->l + done, slot.stock_knob_io->r + done);
            }
        }
        cuts[cut_count++] = uint16_t(done); // a run starts here (at most one a frame)
        unsigned active = 0; // the heaviest first, so the longest job never starts last
        if (!whole) for (unsigned k = 0; k < track_count; ++k) if (slots[order[k]].engine) sounding_tracks[active++] = order[k];
        auto engine_job = [&](unsigned i) {
            unsigned t = sounding_tracks[i];
            auto& slot = slots[t];
            if (slot.freeze && !slot.awake) return; // freeze plan F2b: its print plays instead
            auto t0 = std::chrono::steady_clock::now();
            if (slot.engine->stereo()) slot.engine->render_stereo(slot.left + done, slot.right + done, n);
            else slot.engine->render(slot.buffer + done, n);
            if (slot.engine == &slot.sampler) {
                slot.knob_pad_fed |= slot.sampler.knob_fed(); slot.send_pad_fed |= slot.sampler.sends_fed(); slot.sub_pad_fed |= slot.sampler.subs_fed();
        slot.stock_knob_fed |= slot.sampler.stock_knob_fed();
            }
            track_ns[t] += uint32_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        };
        if (parallel) workers.run(active, engine_job, true); // the old way keeps the workers awake between its runs
        else for (unsigned i = 0; i < active; ++i) engine_job(i);
        // Freeze plan F2b: frozen tracks' prints, each where its pattern is (memory the pager has pinned; a copy).
        for (auto& slot : slots) {
            if (!slot.print.sounding()) continue;
            if (!slot.print_fed) {
                std::fill(slot.print_l, slot.print_l + frames, 0.0f); std::fill(slot.print_r, slot.print_r + frames, 0.0f);
                slot.print_fed = true;
            }
            // A kit's pad sends printed beside it go where its live pads' would (mixed at the track's level, pan, mute).
            float* to_l[bus_count];
            float* to_r[bus_count];
            for (unsigned b = 0; b < bus_count; ++b) { to_l[b] = slot.pad_sends->l[b] + done; to_r[b] = slot.pad_sends->r[b] + done; }
            slot.print.render(slot.print_l + done, slot.print_r + done, n, to_l, to_r);
            slot.send_pad_fed |= slot.print.sends_fed();
        }
        for (auto& slot : slots) // freeze plan F3: audio tracks' regions, each where the song is (into the track's own buffers)
            if (slot.kind == EngineKind::Audio && slot.audio.player.sounding()) slot.audio.player.render(slot.left + done, slot.right + done, n);
        sync.run(frame_now + done, n, quarter_samples(), [&](const MidiOutEvent& e) { emit(e); });
        until_arp -= n;
        if (running && !held) {
            until_tick -= n * speed;                                     // MTC in trims the pace; 1 otherwise
            if (mtc_on) mtc_at += n * speed / clock.frames_a_second();
        }
        done += n;
    }
    deferring = false;
    run_note_fx(frames);
    midi_offs_due(frame_now + frames);
    if (!running && sync_started) sync_stop(frame_now + frames); // the song came to its end
    if (!running && mtc_on) mtc_off();                           // and MTC in no longer leads it
    is_playing.store(running, std::memory_order_relaxed);

    // The signal: each track panned, through its chain, into the master and
    // its send into one bus; each bus through its chain at its return level
    // into the master; the master through its chain, then main volume.
    for (unsigned b = 0; b < bus_count; ++b) { std::fill(bus_l[b], bus_l[b] + frames, 0.0f); std::fill(bus_r[b], bus_r[b] + frames, 0.0f); }
    std::fill(master_l, master_l + frames, 0.0f); std::fill(master_r, master_r + frames, 0.0f);
    for (unsigned n = 0; n < sub_count; ++n) { // the mixer's submixes: what plays into each, from the tracks below
        std::fill(sub_l[n], sub_l[n] + frames, 0.0f); std::fill(sub_r[n], sub_r[n] + frames, 0.0f);
        submixes[n].fed = false; submixes[n].members = 0;
    }
    for (unsigned t = 0; t < track_count; ++t)
        if (slots[t].kind != EngineKind::None) {
            if (slots[t].out) submixes[(slots[t].out - 1) % sub_count].members |= uint16_t(1u << t);
            for (unsigned routes = slots[t].pad_routes; routes; routes &= routes - 1)
                submixes[unsigned(__builtin_ctz(routes))].members |= uint16_t(1u << t); // a pad of it
        }
    std::fill(knob_l, knob_l + frames, 0.0f); std::fill(knob_r, knob_r + frames, 0.0f);
    if (pdc.on) { std::fill(knob_pad_sum_l, knob_pad_sum_l + frames, 0.0f); std::fill(knob_pad_sum_r, knob_pad_sum_r + frames, 0.0f); }
    if (pdc.on) for (unsigned b = 0; b < bus_count; ++b) { std::fill(pad_send_sum_l[b], pad_send_sum_l[b] + frames, 0.0f); std::fill(pad_send_sum_r[b], pad_send_sum_r[b] + frames, 0.0f); }
    if (pdc.on) for (unsigned n = 0; n < sub_count; ++n) { std::fill(pad_sub_sum_l[n], pad_sub_sum_l[n] + frames, 0.0f); std::fill(pad_sub_sum_r[n], pad_sub_sum_r[n] + frames, 0.0f); }
    bool knob_fed = false;
    // Sidechain: the key track keys the compressor and stays aside while the rest ducks under it.
    bool keyed = comp.keyed();
    unsigned key = comp.key() % track_count;
    if (keyed) {
        std::fill(key_l, key_l + frames, 0.0f); std::fill(key_r, key_r + frames, 0.0f);
        std::fill(aside_l, aside_l + frames, 0.0f); std::fill(aside_r, aside_r + frames, 0.0f);
    }
    // The Track input source: one track on its own, the engine alone (pre) or as it leaves its chain (post).
    bool tapping = source_now.load(std::memory_order_relaxed) == unsigned(InputSource::Track);
    unsigned tapped = source_track.load(std::memory_order_relaxed) % track_count;
    bool tap_post = source_post.load(std::memory_order_relaxed);
    if (tapping) { std::fill(tap_l, tap_l + frames, 0.0f); std::fill(tap_r, tap_r + frames, 0.0f); }
    // The input source, after the gain: the take, the Recall ring and the meter hear it. Rec Input FX: Knob FX on it
    // while it is monitored or a take waits or runs, fading in and out as Bypass does. Resample takes the mix itself,
    // so it is taken after the master (below); Track, and any source Monitor plays straight into the mix, before the
    // master; one Monitor plays through an audio track here, before the tracks.
    const auto source = InputSource(source_now.load(std::memory_order_relaxed));
    const bool resampling = source == InputSource::Resample;
    auto is_audio = [&](int t) { return t >= 0 && slots[unsigned(t)].kind == EngineKind::Audio && slots[unsigned(t)].engine; };
    const int through = !resampling && source != InputSource::Track && is_audio(monitor_track) ? monitor_track : -1;
    if (monitor_on.load(std::memory_order_relaxed) && (monitor_now.silent() || snap_mix)) live_track = through;
    if (!is_audio(live_track)) live_track = -1;
    input_first = live_track >= 0 && !resampling && source != InputSource::Track;
    // A USB-C source with direct monitoring on: heard straight at the jacks, not here.
    const bool usb_direct_source = usb_direct.load(std::memory_order_relaxed) && from_usb(source);
    if (usb_direct_source && monitor_on.load(std::memory_order_relaxed)) {
        if (through < 0) { // its input gain, at a centred pad's pan law
            usb_wanted = true;
            usb_want_l += record_gain * pan_centre; usb_want_r += record_gain * pan_centre;
        } else if (heard(unsigned(through))) { // and at its track's level and pan
            const auto& slot = slots[unsigned(through)];
            usb_wanted = true;
            usb_want_l += record_gain * slot.gain * slot.pan_left * pan_scale(); usb_want_r += record_gain * slot.gain * slot.pan_right * pan_scale();
        }
    }
    const bool monitored = monitor_on.load(std::memory_order_relaxed) && !resampling && !usb_direct_source;
    const bool notes_taken = take.taking_notes(); // heard before the effects: they hide where a note starts
    auto take_input = [&] {
        select_input(input, usb, frames);
        if (notes_taken) { std::copy(record_l, record_l + frames, clean_l); std::copy(record_r, record_r + frames, clean_r); }
        if (live_tap.on.load(std::memory_order_acquire)) {
            uint64_t w = live_tap.written.load(std::memory_order_relaxed);
            for (unsigned f = 0; f < frames; ++f) live_tap.ring[w++ % LiveTap::size] = (record_l[f] + record_r[f]) * 0.5f;
            live_tap.rate.store(dsp::sample_rate(), std::memory_order_relaxed);
            live_tap.written.store(w, std::memory_order_release);
        }
        auto taking = take.state();
        knob_in.set_bypass(!(knob_rec && knob_heard && (monitored || taking == TakeRecorder::State::Armed
                                                        || taking == TakeRecorder::State::Recording || taking == TakeRecorder::State::Cued)));
        knob_in.process(record_l, record_r, frames);
    };
    // Monitor: the source heard with the mix, eased in and out (moved to another track or to none: out, then in there).
    // Through an audio track: into it as its take plays back, before its chain. Else through the master chain and
    // compressor as a take played back from a pad is: a hardware or USB source at a centred pad's pan law, the level a
    // kit pad at unity plays its take at; a tapped track as it is, while it is heard (the tap is before its mute and the
    // solos, so a muted track still records: issue 199). Never into a render.
    const bool tap_silenced = tapping && !heard(tapped);
    monitor_now.aim(monitored && !tap_silenced && live_track == through && !render_out.running() && !render_out.cued() ? 1.0f : 0.0f, frames, snap_mix);
    const float* heard_l = record_l; // the input after its strip (the mixer), as Monitor hears it
    const float* heard_r = record_r;
    if (live_track >= 0) {
        auto& slot = slots[unsigned(live_track)];
        if (pdc.on) compensate(CompensationLines::track0 + unsigned(live_track), slot.left, slot.right, frames);
        if (input_first) {
            take_input();
            strip_on_input(frames, heard_l, heard_r);
            if (!monitor_now.silent())
                for (unsigned f = 0; f < frames; ++f) { const float g = monitor_now.at(f); slot.left[f] += heard_l[f] * g; slot.right[f] += heard_r[f] * g; }
        }
    }
    // Each track on its own: level, pan, its chain, punches on it, and what it taps or keys (only one track does
    // each); on the render workers too. Then into the master, the buses and the rest, in track order, here.
    unsigned active = 0;
    for (unsigned k = 0; k < track_count; ++k) if (slots[order[k]].engine) sounding_tracks[active++] = order[k];
    // Level and pan ease across the block (Ease), aimed here before the workers take the tracks.
    for (unsigned i = 0; i < active; ++i) {
        auto& slot = slots[sounding_tracks[i]];
        // The pan balances the engine's stereo picture, unity at the centre (a mono engine comes in centred).
        slot.mix_l.aim(slot.gain * slot.pan_left * pan_scale(), frames, snap_mix);
        slot.mix_r.aim(slot.gain * slot.pan_right * pan_scale(), frames, snap_mix);
    }
    // One dispatch a block renders each engine in its track's job, after the stock Knob FX insert has run: the kits
    // whose pads go into it play their block first, so the insert hears this block's pads, not the last block's.
    std::array<bool, track_count> played_first {};
    if (whole && stock_knob_sum) {
        std::array<uint8_t, track_count> kits {};
        unsigned kit_count = 0;
        for (unsigned i = 0; i < active; ++i) {
            auto& slot = slots[sounding_tracks[i]];
            if (slot.stock_knob_io && slot.engine == &slot.sampler) kits[kit_count++] = sounding_tracks[i];
        }
        auto kit_job = [&](unsigned i) {
            unsigned t = kits[i];
            auto t0 = std::chrono::steady_clock::now();
            play_calls(t, slots[t], frames);
            played_first[t] = true;
            track_ns[t] += uint32_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        };
        if (parallel && kit_count > 1) workers.run(kit_count, kit_job, true);
        else for (unsigned i = 0; i < kit_count; ++i) kit_job(i);
    }
    stock_knob_run(frames);
    auto chain_of = [&](unsigned t) {
        auto& slot = slots[t];
        auto t0 = std::chrono::steady_clock::now();
        bool tap = tapping && t == tapped;
        // Freeze plan F2b: a frozen track's engine asleep leaves its buffers silent; its print joins before the
        // chain (Pre FX) or after it (Post FX, the chain then skipped while the engine sleeps).
        const bool frozen = slot.freeze != nullptr, asleep = frozen && !slot.awake;
        const bool post = slot.print_post;
        if (tap && !tap_post) { // before the track's level, pan and chain; a mono engine on both sides
            const float* l = slot.engine->stereo() ? slot.left : slot.buffer;
            const float* r = slot.engine->stereo() ? slot.right : slot.buffer;
            std::copy(l, l + frames, tap_l); std::copy(r, r + frames, tap_r);
        }
        // The mixer (docs/MIXER_PLAN.md): the engine as it plays into the track's chain, then its strip, its punches
        // and Pad FX, and last its level and pan. A stereo engine as it is; a mono one centred, as set_pan() centres it.
        if (!asleep && !slot.engine->stereo())
            for (unsigned f = 0; f < frames; ++f) slot.left[f] = slot.right[f] = slot.buffer[f] * (stock_output ? 1.0f : pan_centre);
        float awake_peak = 0; // what the engine (and at Post FX its chain) plays, for when it may sleep
        auto peak_of = [&] { for (unsigned f = 0; f < frames; ++f) awake_peak = std::max({awake_peak, std::fabs(slot.left[f]), std::fabs(slot.right[f])}); };
        if (frozen && !asleep && !post) peak_of();
        if (slot.print_fed && !post) { // as the engine would have played (the print has a mono engine on both sides)
            const float u = slot.engine->stereo() ? 1.0f : pan_centre;
            for (unsigned f = 0; f < frames; ++f) { slot.left[f] += slot.print_l[f] * u; slot.right[f] += slot.print_r[f] * u; }
        }
        if (int(t) == stock_knob_home) { // the stock app's Knob FX insert (stock_knob_run()): every kit's pads through it
            const auto& io = *stock_knob_sum;
            for (unsigned f = 0; f < frames; ++f) { slot.left[f] += io.l[f]; slot.right[f] += io.r[f]; }
        }
        if (!(asleep && post)) run_chain(t, slot.left, slot.right, frames);
        if (frozen && !asleep && post) peak_of();
        if (slot.print_fed && post) // the chain's sound as it was printed, at unity (prints hold no level or pan)
            for (unsigned f = 0; f < frames; ++f) { slot.left[f] += slot.print_l[f]; slot.right[f] += slot.print_r[f]; }
        if (frozen && !asleep) { // asleep after a second below the floor, nothing held by hand and no pattern played live
            bool keep = !slot.freeze->deep && (slot.hand.any() || slot.arp.count || slot.repeat.count || (running && !slot.silent && !slot.print_on));
            slot.quiet = keep || awake_peak >= sleep_floor ? 0 : slot.quiet + frames;
            if (slot.quiet >= uint32_t(dsp::sample_rate())) slot.awake = false;
        }
        {
            const float* kl = nullptr;
            const float* kr = nullptr;
            if (strip_keyed(t)) key_buffers(t, strips[t].values().comp_key, kl, kr);
            strips[t].process(slot.left, slot.right, frames, kl, kr);
            spectrum_put(t, slot.left, slot.right, frames);
        }
        if (punch_target == t) punch.process(slot.left, slot.right, frames);
        run_live(uint8_t(t), slot.left, slot.right, frames);
        if (pdc.on && int(t) != live_track) compensate(CompensationLines::track0 + t, slot.left, slot.right, frames); // meets the latest track (roadmap P4)
        // A print host's Post FX print: the track before its level and pan (its strip is flat: print_project()).
        if (tap && tap_post && print_host) { std::copy(slot.left, slot.left + frames, tap_l); std::copy(slot.right, slot.right + frames, tap_r); }
        // Last, the track's level and pan. A gain that does not move in this block (all but the 10 ms after a
        // change) is the same number in every frame: taken once, the products are the same to the bit.
        if (slot.mix_l.flat() && slot.mix_r.flat()) {
            const float gl = slot.mix_l.at(0), gr = slot.mix_r.at(0);
            for (unsigned f = 0; f < frames; ++f) { slot.left[f] *= gl; slot.right[f] *= gr; }
        } else {
            for (unsigned f = 0; f < frames; ++f) { slot.left[f] *= slot.mix_l.at(f); slot.right[f] *= slot.mix_r.at(f); }
        }
        if (tap && tap_post && !print_host) { std::copy(slot.left, slot.left + frames, tap_l); std::copy(slot.right, slot.right + frames, tap_r); }
        bool keying = keyed && t == key && pad_keyed < 0; // the whole track keys
        if (keying) { std::copy(slot.left, slot.left + frames, key_l); std::copy(slot.right, slot.right + frames, key_r); } // muted too: a ghost key
        if (pad_keyed == int(t)) { // one kit pad keys: at the track's level and pan, aside if heard; the rest of the kit ducks
            for (unsigned f = 0; f < frames; ++f) { key_l[f] = key_pad_l[f] * slot.mix_l.at(f); key_r[f] = key_pad_r[f] * slot.mix_r.at(f); }
            if (pdc.on) compensate(CompensationLines::key_pad, key_l, key_r, frames); // it left before the chain (roadmap P4)
        }
        track_ns[t] += uint32_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    };
    // Roadmap P4: a track keyed by another track runs its chain after the rest (the keyed run, below).
    auto chain_job = [&](unsigned i) { if (!keyed_track[sounding_tracks[i]]) chain_of(sounding_tracks[i]); };
    // One dispatch a block: each track's engine over the whole block, its calls at their frames, then its chain.
    auto track_job = [&](unsigned i) {
        unsigned t = sounding_tracks[i];
        if (!played_first[t]) {
            auto t0 = std::chrono::steady_clock::now();
            play_calls(t, slots[t], frames);
            track_ns[t] += uint32_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        }
        chain_job(i);
    };
    // The Looper beside them, one more job of the same run (roadmap P2): first when it took longer than the tracks'
    // mean last block, else last. Then the buses' chains and Knob FX's, each a job of a second run.
    std::array<uint8_t, bus_count + 1> seconds {};
    unsigned second_jobs = 0;
    for (unsigned b = 0; b < bus_count; ++b)
        if (fx[bus_chain(b)][0].kind() != EffectKind::None || !strips[bus_chain(b)].idle()) seconds[second_jobs++] = uint8_t(b);
    unsigned looper_at = loop_ns > track_work_ns / std::max(active, 1u) ? 0 : active;
    auto first_job = [&](unsigned i) {
        if (i == looper_at) {
            auto t0 = std::chrono::steady_clock::now();
            play_loops(frames);
            loop_ns = uint32_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
            return;
        }
        unsigned k = i > looper_at ? i - 1 : i;
        if (whole) track_job(k);
        else chain_job(k);
    };
    // The workers stay awake for the second run when it has jobs to share (a Knob FX tail may join them).
    std::array<uint8_t, track_count> waiting {}; // roadmap P4: the keyed run, the tracks keyed by tracks
    unsigned waiting_count = 0;
    for (unsigned i = 0; i < active; ++i) if (keyed_track[sounding_tracks[i]]) waiting[waiting_count++] = sounding_tracks[i];
    // The workers stay awake only for a run that will be handed to them: the keyed one when two tracks or more wait
    // (one is done here, below), or the second. Told to wait for one that never comes, each spins its 200 us out.
    if (parallel) workers.run(active + 1, first_job, waiting_count > 1 || (whole ? second_jobs + (knob_ringing || knob_heard) >= 2 : true));
    else for (unsigned i = 0; i < active + 1; ++i) first_job(i);
    if (waiting_count) {
        auto keyed_job = [&](unsigned i) { chain_of(waiting[i]); };
        if (parallel && waiting_count > 1) workers.run(waiting_count, keyed_job, whole ? second_jobs + (knob_ringing || knob_heard) >= 2 : true);
        else for (unsigned i = 0; i < waiting_count; ++i) keyed_job(i);
    }
    for (unsigned t = 0; t < track_count; ++t) {
        auto& slot = slots[t];
        float level = 0, level_l = 0, level_r = 0;
        float* stem = stems ? stems + size_t(t) * block : nullptr;
        if (stem) std::fill(stem, stem + frames, 0.0f);
        bool tap = tapping && t == tapped;
        if (slot.engine) {
            bool keying = keyed && t == key && pad_keyed < 0;
            // Monitored, the tapped track is heard through the input (gain, Rec Input FX) instead: once, as it records.
            bool through_input = tap && monitor_on.load(std::memory_order_relaxed);
            bool heard = !(slot.mute && !mutes_notes(slot)) && !(solo && !soloed(slot)) && !through_input; // Mute Notes: on (issue 27)
            bool knobbed = knob_heard && ((knob_tracks >> t) & 1);
            // Mute and solo, Knob FX's pick and the sends ease across the block too, so none of them clicks.
            slot.audible.aim(heard ? 1.0f : 0.0f, frames, snap_mix);
            slot.knob_share.aim(knobbed ? 1.0f : 0.0f, frames, snap_mix);
            for (unsigned b = 0; b < bus_count; ++b) slot.sends_now[b].aim(slot.sends[b], frames, snap_mix);
            if (pad_stem_ring && slot.engine == &slot.sampler) { // pad stems: at the kit's level, pan and mute, as its pad sends
                const int16_t* rows = pad_stem_ring->pad_rows(t);
                for (unsigned p = 0; p < sampler_pads; ++p) {
                    if (rows[p] < 0) continue;
                    float* l = pad_stem_row(unsigned(rows[p]), 0);
                    float* r = pad_stem_row(unsigned(rows[p]), 1);
                    for (unsigned f = 0; f < frames; ++f) {
                        const float a = slot.audible.at(f);
                        l[f] *= slot.mix_l.at(f) * a; r[f] *= slot.mix_r.at(f) * a;
                    }
                }
                // They left before the chain: the kit's stem is as late as its chain and its compensation make it.
                pad_stem_ring->set_pad_delay(t, pdc.on ? pdc.delay[CompensationLines::track0 + t] + pdc_tracks[t].load(std::memory_order_relaxed) : 0);
            }
            if (!slot.audible.silent()) {
                // Knob FX: a kit's pads switched on come out apart, after their own chain (not the track's), at the track's level and pan.
                if (slot.engine == &slot.sampler && slot.knob_pad_fed) {
                    float* to_l = pdc.on ? knob_pad_sum_l : knob_l; // compensating: held back apart, below (roadmap P4)
                    float* to_r = pdc.on ? knob_pad_sum_r : knob_r;
                    for (unsigned f = 0; f < frames; ++f) {
                        float a = slot.audible.at(f);
                        to_l[f] += slot.knob_pad_l[f] * slot.mix_l.at(f) * a; to_r[f] += slot.knob_pad_r[f] * slot.mix_r.at(f) * a;
                    }
                    knob_fed = true;
                }
                // Into Knob FX as much as it is picked, the rest to the master (or aside, the Sidechain's key).
                // A track the mixer sends to a submix goes there (the Sidechain's key track too, ducked with it).
                // Sent elsewhere since the last block: this block crosses over, the new place fading in.
                auto place = [&](unsigned out, float*& to_l, float*& to_r) {
                    const unsigned into = out ? (out - 1u) % sub_count : sub_count;
                    to_l = into < sub_count ? sub_l[into] : keying ? aside_l : master_l;
                    to_r = into < sub_count ? sub_r[into] : keying ? aside_r : master_r;
                    if (into < sub_count) submixes[into].fed = true;
                };
                float* rest_l; float* rest_r; float* was_l; float* was_r;
                place(slot.out, rest_l, rest_r);
                place(slot.out_was, was_l, was_r);
                const bool crossing = rest_l != was_l;
                knob_fed |= !slot.knob_share.silent();
                float unpan = 1.0f / std::max(slot.pan_left + slot.pan_right, 1.0f); // a centred mono track's stem sums to itself
                const bool steady = slot.audible.flat() && slot.knob_share.flat(); // as above: the same sums, the gains read once
                const float steady_a = slot.audible.at(0), steady_k = slot.knob_share.at(0);
                // A track that plays nothing, exactly: what it would add to the master, Knob FX, the buses and its
                // stem is +0 in every frame, which leaves each of those sums (begun at +0) as it is to the bit. Its
                // level stays 0 and its stem as it was filled above.
                const bool nothing = chain_rests && zero_block(slot.left, slot.right, frames);
                for (unsigned f = nothing ? frames : 0; f < frames; ++f) {
                    float a = steady ? steady_a : slot.audible.at(f), k = steady ? steady_k : slot.knob_share.at(f);
                    float l = slot.left[f] * a, r = slot.right[f] * a;
                    knob_l[f] += l * k; knob_r[f] += r * k;
                    if (crossing) {
                        const float w = float(f + 1) / float(frames), dl = l - l * k, dr = r - r * k;
                        rest_l[f] += dl * w; rest_r[f] += dr * w; was_l[f] += dl - dl * w; was_r[f] += dr - dr * w;
                    } else {
                        rest_l[f] += l - l * k; rest_r[f] += r - r * k;
                    }
                    level_l = std::max(level_l, std::fabs(l)); level_r = std::max(level_r, std::fabs(r));
                    if (stem) stem[f] = (l + r) * unpan;
                }
                for (unsigned b = 0; b < bus_count; ++b) { // into each bus as much as its send
                    const auto& send = slot.sends_now[b];
                    if (send.silent() || nothing) continue;
                    if (slot.audible.flat() && send.flat()) {
                        const float g = slot.audible.at(0) * send.at(0);
                        for (unsigned f = 0; f < frames; ++f) { bus_l[b][f] += slot.left[f] * g; bus_r[b][f] += slot.right[f] * g; }
                        continue;
                    }
                    for (unsigned f = 0; f < frames; ++f) {
                        float g = slot.audible.at(f) * send.at(f);
                        bus_l[b][f] += slot.left[f] * g; bus_r[b][f] += slot.right[f] * g;
                    }
                }
                // A kit's own pad sends: each pad's after its own chain, at the track's level and pan, muted with it;
                // they left before the track's chain (compensating: held back apart, below).
                for (unsigned b = 0; b < bus_count; ++b) {
                    if (!((slot.send_pad_fed >> b) & 1)) continue;
                    float* to_l = pdc.on ? pad_send_sum_l[b] : bus_l[b];
                    float* to_r = pdc.on ? pad_send_sum_r[b] : bus_r[b];
                    for (unsigned f = 0; f < frames; ++f) {
                        float a = slot.audible.at(f);
                        to_l[f] += slot.pad_sends->l[b][f] * slot.mix_l.at(f) * a; to_r[f] += slot.pad_sends->r[b][f] * slot.mix_r.at(f) * a;
                    }
                }
                // A kit's pads sent to submixes: each after its own chain, at the track's level and pan, muted with it, into
                // its submix (compensating: held back apart, below); they left before the track's chain and strip.
                for (unsigned fed = slot.sub_pad_fed; fed; fed &= fed - 1) {
                    const unsigned n = unsigned(__builtin_ctz(fed));
                    float* to_l = pdc.on ? pad_sub_sum_l[n] : sub_l[n];
                    float* to_r = pdc.on ? pad_sub_sum_r[n] : sub_r[n];
                    for (unsigned f = 0; f < frames; ++f) {
                        float a = slot.audible.at(f);
                        to_l[f] += slot.pad_subs->l[n][f] * slot.mix_l.at(f) * a; to_r[f] += slot.pad_subs->r[n][f] * slot.mix_r.at(f) * a;
                    }
                    submixes[n].fed = true;
                }
                if (pad_keyed == int(t)) // the key pad joins after the ducking, untouched (no send: it left before the chain)
                    for (unsigned f = 0; f < frames; ++f) {
                        float a = slot.audible.at(f), l = key_l[f] * a, r = key_r[f] * a;
                        aside_l[f] += l; aside_r[f] += r;
                        level_l = std::max(level_l, std::fabs(l)); level_r = std::max(level_r, std::fabs(r));
                        if (stem) stem[f] += (l + r) * unpan;
                    }
            }
        }
        if (tapping && t == tapped) { // a print host: the kit's pad sends beside the print (render_print())
            tap_sends = slot.engine ? slot.send_pad_fed : 0;
            for (unsigned b = 0; b < bus_count; ++b) {
                if ((tap_sends >> b) & 1) { std::copy(slot.pad_sends->l[b], slot.pad_sends->l[b] + frames, tap_send_l[b]); std::copy(slot.pad_sends->r[b], slot.pad_sends->r[b] + frames, tap_send_r[b]); }
                else { std::fill(tap_send_l[b], tap_send_l[b] + frames, 0.0f); std::fill(tap_send_r[b], tap_send_r[b] + frames, 0.0f); }
            }
        }
        slot.out_was = slot.out; // crossed over (or nothing to cross)
        level = std::max(level_l, level_r);
        const float fall = dsp::fall_per_block(0.97f, frames); // a short fall, as fast at any rate
        float shown = meters[t].load(std::memory_order_relaxed) * fall;
        meters[t].store(std::max(level, shown), std::memory_order_relaxed);
        peak_l[t].store(std::max(level_l, peak_l[t].load(std::memory_order_relaxed) * fall), std::memory_order_relaxed);
        peak_r[t].store(std::max(level_r, peak_r[t].load(std::memory_order_relaxed) * fall), std::memory_order_relaxed);
        const float reduced = slot.engine ? strips[t].reduction_db() : 0.0f;
        reductions[t].store(std::max(reduced, reductions[t].load(std::memory_order_relaxed) * fall), std::memory_order_relaxed);
    }
    mix_loops(frames, solo);
    if (pdc.on) { // roadmap P4: kits' pads sent to submixes as late as the tracks there, then into their submixes
        uint8_t routed = 0;
        for (const auto& slot : slots) routed |= slot.pad_routes;
        for (unsigned routes = routed; routes; routes &= routes - 1) {
            const unsigned n = unsigned(__builtin_ctz(routes));
            compensate(CompensationLines::pad_subs0 + n, pad_sub_sum_l[n], pad_sub_sum_r[n], frames);
            for (unsigned f = 0; f < frames; ++f) { sub_l[n][f] += pad_sub_sum_l[n][f]; sub_r[n][f] += pad_sub_sum_r[n][f]; }
            submixes[n].fed = true;
        }
    }
    { // The mixer's submixes (core step 4): each that plays or still sounds through its chain, strip, level and pan
        // (on the workers when two or more), then into the master and, as much as its sends, the buses.
        std::array<uint8_t, sub_count> live {};
        unsigned live_count = 0;
        for (unsigned n = 0; n < sub_count; ++n) {
            const unsigned c = sub_chain(n);
            auto& sub = submixes[n];
            sub.live = sub.fed || (fx[c][0].kind() != EffectKind::None && !chain_rest[c].asleep) || !strips[strip_sub(n)].idle();
            if (sub.live) live[live_count++] = uint8_t(n);
        }
        auto sub_job = [&](unsigned i) { run_submix(live[i], frames); };
        if (parallel && !plugin_on_two_chains(sub_chain(0), sub_count))
            workers.run(live_count, sub_job, second_jobs + (knob_ringing || knob_fed) >= 2); // the buses' run next
        else for (unsigned i = 0; i < live_count; ++i) sub_job(i);
        const float fall = dsp::fall_per_block(0.97f, frames);
        for (unsigned n = 0; n < sub_count; ++n) {
            auto& sub = submixes[n];
            const unsigned strip_n = strip_sub(n);
            float level_l = 0, level_r = 0;
            if (sub.live) {
                // Heard: not muted, and with a solo on, its own or one of its tracks' (they play through it).
                bool own_solo = sub.solo;
                for (unsigned t = 0; t < track_count; ++t) own_solo |= ((sub.members >> t) & 1) && slots[t].solo;
                sub.audible.aim(!sub.mute && !(solo && !own_solo) ? 1.0f : 0.0f, frames, snap_mix);
                for (unsigned b = 0; b < bus_count; ++b) sub.sends_now[b].aim(sub.sends[b], frames, snap_mix);
                if (!sub.audible.silent()) {
                    for (unsigned f = 0; f < frames; ++f) {
                        const float a = sub.audible.at(f), l = sub_l[n][f] * a, r = sub_r[n][f] * a;
                        master_l[f] += l; master_r[f] += r;
                        level_l = std::max(level_l, std::fabs(l)); level_r = std::max(level_r, std::fabs(r));
                    }
                    for (unsigned b = 0; b < bus_count; ++b) {
                        const auto& send = sub.sends_now[b];
                        if (send.silent()) continue;
                        for (unsigned f = 0; f < frames; ++f) {
                            const float g = sub.audible.at(f) * send.at(f);
                            bus_l[b][f] += sub_l[n][f] * g; bus_r[b][f] += sub_r[n][f] * g;
                        }
                    }
                }
            }
            peak_l[strip_n].store(std::max(level_l, peak_l[strip_n].load(std::memory_order_relaxed) * fall), std::memory_order_relaxed);
            peak_r[strip_n].store(std::max(level_r, peak_r[strip_n].load(std::memory_order_relaxed) * fall), std::memory_order_relaxed);
            const float reduced = sub.live ? strips[strip_n].reduction_db() : 0.0f;
            reductions[strip_n].store(std::max(reduced, reductions[strip_n].load(std::memory_order_relaxed) * fall), std::memory_order_relaxed);
        }
    }
    if (pdc.on) { // roadmap P4: kits' pads into Knob FX as late as the latest track; the direct mix as late as the latest return
        compensate(CompensationLines::knob_pads, knob_pad_sum_l, knob_pad_sum_r, frames);
        for (unsigned f = 0; f < frames; ++f) { knob_l[f] += knob_pad_sum_l[f]; knob_r[f] += knob_pad_sum_r[f]; }
        for (unsigned b = 0; b < bus_count; ++b) { // kits' pad sends as late as the latest track, then into their buses
            compensate(CompensationLines::pad_sends0 + b, pad_send_sum_l[b], pad_send_sum_r[b], frames);
            for (unsigned f = 0; f < frames; ++f) { bus_l[b][f] += pad_send_sum_l[b][f]; bus_r[b][f] += pad_send_sum_r[b][f]; }
        }
        compensate(CompensationLines::direct, master_l, master_r, frames);
        if (keyed) { compensate(CompensationLines::aside, aside_l, aside_r, frames); compensate(CompensationLines::key, key_l, key_r, frames); }
    }
    // The second run: each bus through its chain, and Knob FX while it is fed or rings, apart; then the returns into
    // the master in the buses' order, and Knob FX's after them, here.
    if (knob_fed) { knob_ringing = true; knob_quiet = knob_rung = 0; }
    bool knob_runs = knob_ringing && knob.kind() != EffectKind::None;
    if (knob_runs) seconds[second_jobs++] = uint8_t(bus_count);
    auto second_job = [&](unsigned i) {
        unsigned b = seconds[i];
        if (b == bus_count) knob.process(knob_l, knob_r, frames);
        else { // its chain, then its strip (the mixer)
            run_chain(bus_chain(b), bus_l[b], bus_r[b], frames);
            const float* kl = nullptr;
            const float* kr = nullptr;
            if (strip_keyed(bus_chain(b))) key_buffers(bus_chain(b), strips[bus_chain(b)].values().comp_key, kl, kr);
            strips[bus_chain(b)].process(bus_l[b], bus_r[b], frames, kl, kr);
            spectrum_put(bus_chain(b), bus_l[b], bus_r[b], frames);
        }
        if (pdc.on) compensate(b == bus_count ? unsigned(CompensationLines::knob) : CompensationLines::bus0 + b, // as late as the latest return
                               b == bus_count ? knob_l : bus_l[b], b == bus_count ? knob_r : bus_r[b], frames);
    };
    if (parallel && !plugin_on_two_buses()) workers.run(second_jobs, second_job);
    else for (unsigned i = 0; i < second_jobs; ++i) second_job(i);
    if (pdc.on) { // roadmap P4: a bus that had no job (no chain, its strip at rest), and Knob FX not running, wait as long as the direct mix
        for (unsigned b = 0; b < bus_count; ++b)
            if (std::find(seconds.begin(), seconds.begin() + second_jobs, uint8_t(b)) == seconds.begin() + second_jobs)
                compensate(CompensationLines::bus0 + b, bus_l[b], bus_r[b], frames);
        if (!knob_runs && knob_fed) compensate(CompensationLines::knob, knob_l, knob_r, frames);
    }
    const float meter_fall_block = dsp::fall_per_block(0.97f, frames); // the mixer's meters (strip_meter())
    auto strip_peaks = [&](unsigned n, float l, float r, float reduced) {
        peak_l[n].store(std::max(l, peak_l[n].load(std::memory_order_relaxed) * meter_fall_block), std::memory_order_relaxed);
        peak_r[n].store(std::max(r, peak_r[n].load(std::memory_order_relaxed) * meter_fall_block), std::memory_order_relaxed);
        reductions[n].store(std::max(reduced, reductions[n].load(std::memory_order_relaxed) * meter_fall_block), std::memory_order_relaxed);
    };
    for (unsigned b = 0; b < bus_count; ++b) {
        auto& back = returns_now[b];
        back.aim(bus_mute[b] ? 0.0f : returns[b], frames, snap_mix); // muted: eased out with the return
        float level_l = 0, level_r = 0;
        const float reduced = strips[bus_chain(b)].reduction_db();
        if (chain_rests && zero_block(bus_l[b], bus_r[b], frames)) { strip_peaks(bus_chain(b), 0, 0, reduced); continue; } // a bus that gives nothing, exactly: +0 into the master's sum
        for (unsigned f = 0; f < frames; ++f) {
            const float g = back.flat() ? back.at(0) : back.at(f), l = bus_l[b][f] * g, r = bus_r[b][f] * g;
            master_l[f] += l; master_r[f] += r;
            level_l = std::max(level_l, std::fabs(l)); level_r = std::max(level_r, std::fabs(r));
        }
        strip_peaks(bus_chain(b), level_l, level_r, reduced);
    }
    // Knob FX into the master. After its targets let go it rings on until its tail has been quiet a while, or at
    // most knob_ring_seconds (then cleared), and rests: nothing it held comes back when it is next fed.
    if (knob_runs) {
        float loudest = 0;
        for (unsigned f = 0; f < frames; ++f) {
            master_l[f] += knob_l[f]; master_r[f] += knob_r[f];
            loudest = std::max(loudest, std::max(std::fabs(knob_l[f]), std::fabs(knob_r[f])));
        }
        if (!knob_fed) {
            knob_rung += frames;
            knob_quiet = loudest < knob_floor ? knob_quiet + frames : 0;
            bool rung = knob_rung >= uint32_t(knob_ring_seconds * dsp::sample_rate());
            if (rung) knob.clear();
            if (rung || knob_quiet >= uint32_t(knob_quiet_seconds * dsp::sample_rate())) knob_ringing = false;
        }
    } else if (knob_fed) {
        for (unsigned f = 0; f < frames; ++f) { master_l[f] += knob_l[f]; master_r[f] += knob_r[f]; }
    }
    if (keyed) { // everything but the key ducks under it, then the key joins, untouched
        comp.duck(key_l, key_r, master_l, master_r, frames);
        for (unsigned f = 0; f < frames; ++f) { master_l[f] += aside_l[f]; master_r[f] += aside_r[f]; }
    }
    if (!resampling && !input_first) { // Monitor straight into the mix
        take_input();
        strip_on_input(frames, heard_l, heard_r);
        if (!monitor_now.silent()) {
            const float pan = source == InputSource::Track ? 1.0f : pan_centre;
            for (unsigned f = 0; f < frames; ++f) { float g = monitor_now.at(f) * pan; master_l[f] += heard_l[f] * g; master_r[f] += heard_r[f] * g; }
        }
    }
    { // the master's strip (the mixer), its compressor held off, before the master's chain
        strips[master_chain].process(master_l, master_r, frames);
        spectrum_put(master_chain, master_l, master_r, frames);
    }
    run_chain(master_chain, master_l, master_r, frames);
    if (punch_target == 255) punch.process(master_l, master_r, frames);
    // Flex Beat over the whole master: a bar, then Empty again (One Shot) or the same again (Loop). Or the stock app's
    // shapes, at the song's place in the bar.
    if (stock_flex) {
        const double bar_quarters = double(std::max(bar, 1u)) / ticks_per_quarter;
        stock_flex->process(master_l, master_r, frames, fx_clock->playing, fx_clock->song, fx_clock->quarter, bar_quarters, dsp::sample_rate());
        flex_now.store(stock_flex->sounding(), std::memory_order_relaxed);
    } else if (flex_pad && flex.on()) {
        flex_left -= frames;
        if (flex_left <= 0) {
            if (flex_mode) start_flex();
            else { flex.stop(); flex_pad = 0; flex_now.store(0, std::memory_order_relaxed); }
        }
    }
    if (!stock_flex) flex.process(master_l, master_r, frames); // held or not: its history always holds what just played (run_live())
    run_live(255, master_l, master_r, frames);
    if (stock_comp) { // the stock app's Compressor in place of Melodee's, and its page's meters
        if (stock_comp_rate != dsp::sample_rate()) { // a new rate: its makeup's ring has the room (reserved)
            stock_comp_rate = dsp::sample_rate();
            stock_comp->prepare(stock_comp_rate, stock::ColorCompressor::block);
        }
        const float fall = std::pow(10.0f, -3.0f * float(frames) / stock_comp_rate); // 60 dB a second
        auto peaks = [&](unsigned at) {
            float l = 0, r = 0;
            for (unsigned f = 0; f < frames; ++f) { l = std::max(l, std::fabs(master_l[f])); r = std::max(r, std::fabs(master_r[f])); }
            comp_peaks[at] = std::max(l, comp_peaks[at] * fall);
            comp_peaks[at + 1] = std::max(r, comp_peaks[at + 1] * fall);
            comp_meter[at].store(comp_peaks[at], std::memory_order_relaxed);
            comp_meter[at + 1].store(comp_peaks[at + 1], std::memory_order_relaxed);
        };
        peaks(0);
        stock_comp->process(master_l, master_r, frames);
        peaks(2);
        comp_meter[4].store(stock_comp->gain_last(), std::memory_order_relaxed);
    } else {
        comp.process(master_l, master_r, frames); // the master compressor (Shift + Pad 5), before main volume
    }
    if (loops.on()) { // the mix as a loop records it (as Resample hears it)
        std::copy(master_l, master_l + frames, source_l[looper::source_mix]);
        std::copy(master_r, master_r + frames, source_r[looper::source_mix]);
    }
    unsigned sounding = 0;
    for (unsigned s = 0; s < live_slots; ++s) sounding |= unsigned(live[s].punch.on() || live[s].pending.waiting) << s;
    live_on.store(sounding, std::memory_order_relaxed);
    unsigned kept_sounding = 0; // pad-fx C
    for (unsigned s = 0; s < live_slots; ++s) kept_sounding |= unsigned(kept[s].on) << s;
    kept_on.store(kept_sounding, std::memory_order_relaxed);
    punch_on.store(punch.on() || sounding, std::memory_order_relaxed);
    if (resampling) { take_input(); strip_on_input(frames, heard_l, heard_r); } // the mix itself, before main volume
    { // the master's meter: after its chain and the Compressor, before main volume
        float level_l = 0, level_r = 0;
        for (unsigned f = 0; f < frames; ++f) { level_l = std::max(level_l, std::fabs(master_l[f])); level_r = std::max(level_r, std::fabs(master_r[f])); }
        strip_peaks(master_chain, level_l, level_r, comp.reduction_db());
    }
    take.process(notes_taken ? clean_l : record_l, notes_taken ? clean_r : record_r, frames);
    audio_in.process(record_l, record_r, frames); // freeze plan F3: an audio track's take, between its bars
    // The meters follow each side sample by sample, as stock's do: up at once, down meter_fall_db a second at the
    // device's rate, silent below -100 dBFS.
    const float meter_fall = std::pow(10.0f, -meter_fall_db / 20 / float(dsp::sample_rate()));
    auto meter_from = [](const std::atomic<float>& level) { return level.load(std::memory_order_relaxed); };
    auto meter = [](std::atomic<float>& level, float now) { level.store(now < 1e-5f ? 0.0f : now, std::memory_order_relaxed); };
    {
        float in_l = meter_from(in_levels[0]), in_r = meter_from(in_levels[1]);
        for (unsigned f = 0; f < frames; ++f) {
            in_l = std::max(std::fabs(record_l[f]), in_l * meter_fall);
            in_r = std::max(std::fabs(record_r[f]), in_r * meter_fall);
        }
        meter(in_levels[0], in_l); meter(in_levels[1], in_r);
    }
    { // Audio Recall's ring: the source, or with RecallMix the mix as Resample takes it whatever the source. What came in
        // before another source (a track: another one or tap) is not recalled with it.
        const unsigned source = source_now.load(std::memory_order_relaxed);
        const bool mix = recall_mix.load(std::memory_order_relaxed) || source == unsigned(InputSource::Resample);
        uint32_t key = mix ? unsigned(InputSource::Resample) : source;
        if (!mix && source == unsigned(InputSource::Track))
            key |= source_track.load(std::memory_order_relaxed) << 8 | unsigned(source_post.load(std::memory_order_relaxed)) << 16;
        if (key != ring_key) { recall_ring.restart(); ring_key = key; }
        if (mix && source != unsigned(InputSource::Resample)) { // the mix before main volume, at the input's gain
            for (unsigned f = 0; f < frames; ++f) { ring_l[f] = master_l[f] * record_gain; ring_r[f] = master_r[f] * record_gain; }
            recall_ring.write(ring_l, ring_r, frames);
        } else {
            recall_ring.write(record_l, record_r, frames);
        }
    }
    keep_sources(input, usb, frames);
    if (stems && usb_submixes.load(std::memory_order_relaxed)) // USB out: the submixes in the stems' rows, a pair each
        for (unsigned n = 0; n < sub_count && 2 * n + 1 < track_count; ++n) {
            float* l = stems + size_t(2 * n) * block;
            float* r = stems + size_t(2 * n + 1) * block;
            const auto& sub = submixes[n];
            if (!sub.live) { std::fill(l, l + frames, 0.0f); std::fill(r, r + frames, 0.0f); continue; }
            for (unsigned f = 0; f < frames; ++f) { const float a = sub.audible.at(f); l[f] = sub_l[n][f] * a; r[f] = sub_r[n][f] * a; }
        }
    take_stems(frames); // roadmap P4: the stems by the same bounds, before the bounce moves on
    render_out.process(master_l, master_r, frames);
    volume_now.aim(volume, frames, snap_mix); // main volume eased too: the knob's steps are up to dB apart
    park_gain.aim(park_wanted ? 0.0f : 1.0f, frames); // a Park fades out (and the next project in), never a jump
    bool park_fading = !(park_gain.flat() && park_gain.to == 1.0f);
    if (park_fading && stems)
        for (unsigned t = 0; t < track_count; ++t)
            for (unsigned f = 0; f < frames; ++f) stems[size_t(t) * block + f] *= park_gain.at(f);
    if (park_fading && live_stems)
        for (unsigned n = 0; n < 2 * StemRing::stem_count; ++n)
            for (unsigned f = 0; f < frames; ++f) live_stems[size_t(n) * block + f] *= park_gain.at(f);
    float peak = 0, out_l = meter_from(out_levels[0]), out_r = meter_from(out_levels[1]);
    // The converter's clamp: 0.999; the stock app's output (use_stock_output()) goes to full scale, the largest float
    // under 1 (x 2^31 still fits an int32).
    const float top = stock_output ? 0x1.fffffep-1f : 0.999f;
    for (unsigned f = 0; f < frames; ++f) {
        if (click_wait) --click_wait;
        else if (stock_click) { // the stock app's: a millisecond's pulse, 0.6 off the bar's first beat, its level as Volume's dB (40 log10 v + 6)
            if (click_pulse) {
                const float pulse = click_accent * 1.9952623f * click_level * click_level;
                master_l[f] += pulse; master_r[f] += pulse;
                --click_pulse;
            }
            click_env = 0;
        } else if (click_env > 0.0005f) { // a short blip on top of the mix
            float blip = std::sin(2 * dsp::pi * click_phase) * click_env * click_level * 0.5f;
            click_phase += click_step; click_phase -= std::floor(click_phase);
            click_env *= click_fall;
            master_l[f] += blip; master_r[f] += blip;
        }
        for (auto& ring : click_rings) {
            if (!ring.hit) continue;
            if (ring.wait) { --ring.wait; continue; }
            const float struck = ring.hit->read(ring.at) * click_level;
            master_l[f] += struck; master_r[f] += struck;
            ring.at += ClickHit::rate / dsp::sample_rate();
            if (ring.at >= double(ring.hit->frames.size())) ring.hit = nullptr;
        }
        out_l = std::max(std::fabs(master_l[f]), out_l * meter_fall); // the mix, for the meters
        out_r = std::max(std::fabs(master_r[f]), out_r * meter_fall);
        float park = park_fading ? park_gain.at(f) : 1.0f, v = volume_now.at(f) * park;
        float left = master_l[f] * v, right = master_r[f] * v;
        if (!stock_output) { left = dsp::master_clip(left); right = dsp::master_clip(right); }
        peak = std::max(peak, std::max(std::fabs(left), std::fabs(right)));
        out[2 * f] = int32_t(std::clamp(left, -top, top) * 2147483647.0f);
        out[2 * f + 1] = int32_t(std::clamp(right, -top, top) * 2147483647.0f);
        if (fixed) { // USB-C at full main volume: the knob left out, a Park's fade kept
            float fl = master_l[f] * park, fr = master_r[f] * park;
            if (!stock_output) { fl = dsp::master_clip(fl); fr = dsp::master_clip(fr); }
            fixed[2 * f] = int32_t(std::clamp(fl, -top, top) * 2147483647.0f);
            fixed[2 * f + 1] = int32_t(std::clamp(fr, -top, top) * 2147483647.0f);
        }
    }
    output_peak.store(peak, std::memory_order_relaxed);
    meter(out_levels[0], out_l); meter(out_levels[1], out_r);
    if (!running) fx_clock->beats += frames / fx_clock->quarter; // tempo-synced effects run on while stopped
    snap_mix = false;
    publish_taps(frames);
    if (key_sources) keep_keys(frames); // roadmap P4: keys a block late hear this one
    frame_now += frames;
    // What the tracks took this block (all cores), heaviest first next time; and this block's time against its
    // budget, the peak of the last few, for status.
    uint64_t work = 0;
    for (unsigned t = 0; t < track_count; ++t) work += track_ns[t];
    track_work_ns = work;
    for (unsigned k = 1; k < track_count; ++k) // insertion sort: sixteen, mostly in order already
        for (unsigned j = k; j > 0 && track_ns[order[j]] > track_ns[order[j - 1]]; --j) std::swap(order[j], order[j - 1]);
    double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - block_start).count();
    float share = float(took * dsp::sample_rate() / std::max(frames, 1u));
    float tested = guard_test.load(std::memory_order_relaxed);
    last_share = tested >= 0 ? tested : share;
    const float load_fall = dsp::fall_per_block(0.995f, frames); // 0.995 a 128-frame block at 44.1 kHz: as long at any rate
    float shown = block_load.load(std::memory_order_relaxed) * load_fall;
    block_load.store(std::max(share, shown), std::memory_order_relaxed);
    for (unsigned t = 0; t < track_count; ++t) { // each track's own, the same way (roadmap P2)
        float own = float(track_ns[t] * 1e-9 * dsp::sample_rate() / std::max(frames, 1u));
        track_loads[t].store(std::max(own, track_loads[t].load(std::memory_order_relaxed) * load_fall), std::memory_order_relaxed);
    }
    if (parallel) parallel_blocks.fetch_add(1, std::memory_order_relaxed);
    { // for `status`, the bench and the tests: the chains at rest
        uint32_t resting = 0;
        for (const auto& nap : chain_rest) resting += nap.asleep;
        chains_resting_now.store(resting, std::memory_order_relaxed);
    }
    { // freeze plan F2b: packs whose voices have faded handed back; what is frozen, playing and asleep, published
        uint32_t frozen_bits = 0, playing_bits = 0, sleeping_bits = 0, launch_bits = 0, under = 0, waited = 0;
        for (unsigned t = 0; t < track_count; ++t) {
            auto& slot = slots[t];
            if (slot.freeze_leaving && !slot.print.leaving()) { retire_freeze(slot.freeze_leaving); slot.freeze_leaving = nullptr; }
            if (slot.audio_leaving && !slot.audio.player.leaving()) { retire_audio(slot.audio_leaving); slot.audio_leaving = nullptr; }
            frozen_bits |= uint32_t(slot.freeze != nullptr) << t;
            playing_bits |= uint32_t(slot.print.playing()) << t;
            sleeping_bits |= uint32_t(slot.freeze && !slot.awake) << t;
            launch_bits |= uint32_t(slot.queued != 255) << t;
            under += slot.print.underruns; waited += slot.print.waits;
        }
        launch_waits_now.store(launch_bits, std::memory_order_relaxed);
        frozen_now.store(frozen_bits, std::memory_order_relaxed);
        printing_now.store(playing_bits, std::memory_order_relaxed);
        sleeping_now.store(sleeping_bits, std::memory_order_relaxed);
        print_under.store(under, std::memory_order_relaxed);
        print_waited.store(waited, std::memory_order_relaxed);
        uint32_t audio_u = 0, audio_w = 0; // freeze plan F3
        for (auto& slot : slots) { audio_u += slot.audio.player.underruns; audio_w += slot.audio.player.waits; }
        audio_under.store(audio_u, std::memory_order_relaxed);
        audio_waited.store(audio_w, std::memory_order_relaxed);
    }
    // Last of all: a Park whose fade has gone silent hands the state to the loader, nothing touched after it.
    if (park_wanted && park_gain.silent()) go_parked();
}

void EngineHost::go_parked() {
    invalidate_playback_views(running ? PlaybackView::State::Transition : PlaybackView::State::Stopped);
    is_parked = true;
    parked_frames = 0;
    parks_done.fetch_add(1, std::memory_order_relaxed);
    parked_serial.store(park_wanted, std::memory_order_release); // the loader owns the state from here
}

void EngineHost::set_render_threads(unsigned count, uint64_t from_ns, bool pinned) {
    if (is_lean) count = 0, pinned = false; // a print host renders on its own thread alone
    parallel_from_ns = from_ns;
    std::array<int, 8> cores {};
    for (unsigned n = 0; n < cores.size(); ++n) cores[n] = int(2 + n);
    pin_audio = pinned ? 1 : -1;
    workers.start(count, render_priority, pinned ? cores.data() : nullptr);
}

// The overload guard (roadmap P2): a block that took nearly its whole time makes the next ones lighter before one runs
// late. From guard_on the busiest track of the last block (its engine and chain) gives up its oldest voice, and every
// engine's released voices end their tails in a few tens of ms; down to guard_off the tails are still hurried. Audio
// thread, at a block's first frame (the engines told at once: nothing of the block is rendered yet).
void EngineHost::guard() {
    if (!guard_allowed.load(std::memory_order_relaxed)) { guarding = false; return; }
    if (float tested = guard_test.load(std::memory_order_relaxed); tested >= 0) last_share = tested;
    bool over = last_share >= guard_on;
    guarding = over || (guarding && last_share >= guard_off);
    if (!guarding) return;
    int busiest = -1;
    for (unsigned k = 0; k < track_count && busiest < 0; ++k) if (slots[order[k]].engine && track_ns[order[k]]) busiest = order[k];
    for (unsigned t = 0; t < track_count; ++t)
        if (slots[t].engine && slots[t].engine->relieve(over && int(t) == busiest)) guard_stolen.fetch_add(1, std::memory_order_relaxed);
    guard_eased.fetch_add(1, std::memory_order_relaxed);
}

int EngineHost::busiest_track() const {
    int most = -1;
    float load = 0;
    for (unsigned t = 0; t < track_count; ++t)
        if (float l = track_load(t); l > load) { load = l; most = int(t); }
    return most;
}

bool EngineHost::rendering_thread(int tid) const {
    if (tid <= 0) return false;
    if (tid == audio_tid.load(std::memory_order_acquire)) return true;
    for (unsigned n = 0; n < workers.workers(); ++n) if (workers.worker_tid(n) == tid) return true;
    return false;
}

// One plug-in instance named by two of the places that run apart: two PLUGIN tracks, or a track's chain and
// another's (split_shared_plugins() parts them unless every entry is taken), or a loop's chain (the Looper's job runs
// beside the tracks); plugin_on_two_buses(): two buses' chains (they run apart after the tracks).
bool EngineHost::plugin_in_two_places() const {
    std::array<const PluginRunner*, track_count * (max_slots + 1) + loop_tracks * max_slots> seen {};
    unsigned count = 0;
    auto check = [&](const PluginRunner* r) {
        if (!r) return false;
        for (unsigned i = 0; i < count; ++i) if (seen[i] == r) return true;
        seen[count++] = r;
        return false;
    };
    auto chain = [&](unsigned c) {
        for (const auto& effect : fx[c]) {
            if (effect.kind() == EffectKind::None) break;
            if (effect.kind() == EffectKind::Plugin && check(runner_of(unsigned(effect.param(0))))) return true;
        }
        return false;
    };
    for (unsigned t = 0; t < track_count; ++t) {
        const auto& slot = slots[t];
        if (slot.engine == &slot.plugin && check(slot.plugin.attached())) return true;
        if (chain(t)) return true;
    }
    for (unsigned n = 0; n < loop_tracks; ++n) if (chain(loop_chain(n))) return true;
    return false;
}

bool EngineHost::plugin_on_two_buses() const { return plugin_on_two_chains(bus_chain(0), bus_count); }

bool EngineHost::plugin_on_two_chains(unsigned first, unsigned count_of) const {
    std::array<const PluginRunner*, sub_count * max_slots> seen {};
    unsigned count = 0;
    for (unsigned b = first; b < first + count_of; ++b)
        for (const auto& effect : fx[b]) {
            if (effect.kind() == EffectKind::None) break;
            if (effect.kind() != EffectKind::Plugin) continue;
            const PluginRunner* r = runner_of(unsigned(effect.param(0)));
            if (!r) continue;
            for (unsigned i = 0; i < count; ++i) if (seen[i] == r) return true;
            seen[count++] = r;
        }
    return false;
}

// The mixer's input chain and strip on the input source this block (after its gain and Rec Input FX). Recorded wet: in place, so
// takes, Audio Recall and the input meter hear it too; dry: on a copy (wet_l / wet_r), for Monitor and its meter alone.
// `heard`: where the input after its strip is. Its key is heard as the master's chain hears one.
void EngineHost::strip_on_input(unsigned frames, const float*& heard_l, const float*& heard_r) {
    auto& strip = strips[strip_input];
    heard_l = record_l; heard_r = record_r;
    // Its chain: while Monitor is heard, and always when takes record it wet. Not on Resample (the mix itself) and not
    // in a print host. As it stops, its effects forget what they hold.
    const bool resampling = source_now.load(std::memory_order_relaxed) == unsigned(InputSource::Resample);
    const bool chained = !is_lean && !resampling && fx[input_chain][0].kind() != EffectKind::None && (input_wet || !monitor_now.silent());
    if (!chained && input_chained) for (auto& effect : fx[input_chain]) effect.clear();
    input_chained = chained;
    if (chained || !strip.idle()) {
        float* l = record_l;
        float* r = record_r;
        if (!input_wet) {
            std::copy(record_l, record_l + frames, wet_l); std::copy(record_r, record_r + frames, wet_r);
            l = wet_l; r = wet_r;
        }
        const float* kl = nullptr;
        const float* kr = nullptr;
        if (chained) run_chain(input_chain, l, r, frames);
        if (strip_keyed(strip_input)) key_buffers(input_chain, strip.values().comp_key, kl, kr);
        strip.process(l, r, frames, kl, kr);
        heard_l = l; heard_r = r;
    }
    spectrum_put(strip_input, heard_l, heard_r, frames);
    float level_l = 0, level_r = 0;
    for (unsigned f = 0; f < frames; ++f) { level_l = std::max(level_l, std::fabs(heard_l[f])); level_r = std::max(level_r, std::fabs(heard_r[f])); }
    const float fall = dsp::fall_per_block(0.97f, frames);
    peak_l[strip_input].store(std::max(level_l, peak_l[strip_input].load(std::memory_order_relaxed) * fall), std::memory_order_relaxed);
    peak_r[strip_input].store(std::max(level_r, peak_r[strip_input].load(std::memory_order_relaxed) * fall), std::memory_order_relaxed);
    reductions[strip_input].store(std::max(strip.reduction_db(), reductions[strip_input].load(std::memory_order_relaxed) * fall), std::memory_order_relaxed);
}

// A submix this block (render()): its chain, its strip, then its level and pan, in place in sub_l / sub_r.
void EngineHost::run_submix(unsigned s, unsigned frames) {
    auto& sub = submixes[s];
    float* l = sub_l[s];
    float* r = sub_r[s];
    run_chain(sub_chain(s), l, r, frames);
    const float* kl = nullptr;
    const float* kr = nullptr;
    if (strip_keyed(strip_sub(s))) key_buffers(sub_chain(s), strips[strip_sub(s)].values().comp_key, kl, kr);
    strips[strip_sub(s)].process(l, r, frames, kl, kr);
    spectrum_put(strip_sub(s), l, r, frames);
    sub.mix_l.aim(sub.gain * sub.pan_left * pan_scale(), frames, snap_mix);
    sub.mix_r.aim(sub.gain * sub.pan_right * pan_scale(), frames, snap_mix);
    if (sub.mix_l.flat() && sub.mix_r.flat()) {
        const float gl = sub.mix_l.at(0), gr = sub.mix_r.at(0);
        for (unsigned f = 0; f < frames; ++f) { l[f] *= gl; r[f] *= gr; }
    } else {
        for (unsigned f = 0; f < frames; ++f) { l[f] *= sub.mix_l.at(f); r[f] *= sub.mix_r.at(f); }
    }
}

// The watched track's voices after this block, stamped with the frame they stand at (the block's end).
void EngineHost::publish_taps(unsigned frames) {
    int watched = tap_track.load(std::memory_order_relaxed);
    if (watched < 0 || watched >= int(track_count)) return;
    TrackTaps taps;
    taps.track = uint8_t(watched);
    taps.stamp = frame_now + frames;
    auto& slot = slots[size_t(watched)];
    if (slot.engine == &slot.sampler) slot.sampler.taps(taps);
    tap_board.publish(taps);
}

// The Looper's block: its clock from the sequencer's, its loops into L1-L4, each through its strip (a stereo
// picture its pan balances) and its chain. A job of the tracks' run (roadmap P2): the loops play what came in the
// block before, never this block's tracks, so they run beside them; mix_loops() sums them in after.
void EngineHost::play_loops(unsigned frames) {
    Looper::Clock time;
    time.rate = dsp::sample_rate();
    time.bar = bar; time.beat = beat;
    time.running = loop_running;
    time.counting = loop_counting;
    time.per_frame = speed / tick_length();
    time.tick = loop_tick;
    time.restart = loop_restart && loop_running && !loop_counting;
    if (time.restart) loop_restart = false;
    time.input_lag = unsigned(clock.latency_frames()) + pdc.total; // what is played along to is heard that much later (roadmap P4)
    Looper::Sources sources;
    sources.frames = source_frames;
    for (unsigned s = 0; s < looper::source_count; ++s) sources.at[s] = {source_l[s], source_r[s]};
    float out_l[loop_tracks][looper::block], out_r[loop_tracks][looper::block];
    loops.run(time, sources, frames, out_l, out_r);
    loops_heard = loops.on();
    if (!loops_heard) return;
    // A loop on a hardware input of its own hears it through its track, as Input Config's Monitor says (Auto: while
    // it waits for or records a take, or overdubs). What came in the block before: one block later than Monitor.
    auto monitor = Monitor(loop_monitor.load(std::memory_order_relaxed));
    for (unsigned n = 0; n < loop_tracks && monitor != Monitor::Off; ++n) {
        uint8_t s = loops.source(n);
        if (!looper::source_is_direct(s) || (monitor == Monitor::Auto && !loops.listening(n))) continue;
        if (usb_direct.load(std::memory_order_relaxed) && from_usb(looper::direct_input(s))) { // heard direct, at its strip's level and pan
            const auto& strip = loop_strips[n];
            if (!strip.mute) {
                usb_wanted = true;
                usb_want_l += strip.gain * strip.pan_left * 1.4142f; usb_want_r += strip.gain * strip.pan_right * 1.4142f;
            }
            continue;
        }
        for (unsigned f = 0; f < std::min(frames, source_frames); ++f) { out_l[n][f] += source_l[s][f]; out_r[n][f] += source_r[s][f]; }
    }
    for (unsigned n = 0; n < loop_tracks; ++n) {
        auto& strip = loop_strips[n];
        // Level and pan ease across the block, as a track's do (Ease).
        strip.mix_l.aim(strip.gain * strip.pan_left * 1.4142f, frames, snap_mix);
        strip.mix_r.aim(strip.gain * strip.pan_right * 1.4142f, frames, snap_mix);
        for (unsigned f = 0; f < frames; ++f) { strip.left[f] = out_l[n][f] * strip.mix_l.at(f); strip.right[f] = out_r[n][f] * strip.mix_r.at(f); }
        run_chain(loop_chain(n), strip.left, strip.right, frames);
        if (pdc.on) compensate(CompensationLines::loop0 + n, strip.left, strip.right, frames); // meets the latest track (roadmap P4)
    }
}

// L1-L4 after the tracks, in order: mute and solo, into the master and their send's bus.
void EngineHost::mix_loops(unsigned frames, bool solo) {
    if (!loops_heard) { for (auto& m : loop_meters) m.store(0, std::memory_order_relaxed); return; }
    for (unsigned n = 0; n < loop_tracks; ++n) {
        auto& strip = loop_strips[n];
        float level = 0;
        // Mute, solo and send ease across the block too (Ease).
        bool heard = !strip.mute && !(solo && !strip.solo);
        strip.audible.aim(heard ? 1.0f : 0.0f, frames, snap_mix);
        strip.send_now.aim(strip.send, frames, snap_mix);
        if (!strip.audible.silent()) {
            for (unsigned f = 0; f < frames; ++f) {
                float a = strip.audible.at(f), l = strip.left[f] * a, r = strip.right[f] * a;
                master_l[f] += l; master_r[f] += r;
                level = std::max(level, std::max(std::fabs(l), std::fabs(r)));
            }
            if (!strip.send_now.silent())
                for (unsigned f = 0; f < frames; ++f) {
                    float g = strip.audible.at(f) * strip.send_now.at(f);
                    bus_l[strip.bus][f] += strip.left[f] * g; bus_r[strip.bus][f] += strip.right[f] * g;
                }
        }
        float shown = loop_meters[n].load(std::memory_order_relaxed) * dsp::fall_per_block(0.97f, frames);
        loop_meters[n].store(std::max(level, shown), std::memory_order_relaxed);
    }
}

// What each source played this block, for the loops to write in the next (the mix was kept after the compressor).
// The hardware inputs a loop takes on its own: the ADC (the rear line inputs or the mic, as routed) and USB-C,
// each after Input Config's gain as the input is.
void EngineHost::keep_sources(const int32_t* input, const float* usb, unsigned frames) {
    source_frames = 0;
    if (!loops.on()) return;
    uint32_t used = loops.sources_used();
    auto keep = [&](unsigned s, const float* l, const float* r) {
        if (!((used >> s) & 1)) return;
        std::copy(l, l + frames, source_l[s]); std::copy(r, r + frames, source_r[s]);
    };
    keep(looper::source_input, record_l, record_r);
    for (unsigned t = 0; t < track_count; ++t) {
        if (slots[t].engine) keep(looper::source_track(t), slots[t].left, slots[t].right);
        else if ((used >> looper::source_track(t)) & 1) { std::fill(source_l[looper::source_track(t)], source_l[looper::source_track(t)] + frames, 0.0f); std::fill(source_r[looper::source_track(t)], source_r[looper::source_track(t)] + frames, 0.0f); }
    }
    for (unsigned n = 0; n < loop_tracks; ++n) keep(looper::source_loop(n), loop_strips[n].left, loop_strips[n].right);
    constexpr float scale = 1.0f / 2147483648.0f;
    for (unsigned i = 0; i < looper::direct_inputs.size(); ++i) {
        uint8_t s = looper::source_direct(i);
        if (!((used >> s) & 1)) continue;
        auto in = looper::direct_inputs[i];
        for (unsigned f = 0; f < frames; ++f) {
            float l = 0, r = 0;
            if (from_usb(in)) { if (usb) { l = usb[2 * f]; r = usb[2 * f + 1]; } }
            else if (input) { l = input[2 * f] * scale; r = input[2 * f + 1] * scale; }
            if (in == InputSource::Mic) l = r = (l + r) * 0.5f;
            else if (in == InputSource::RearL || in == InputSource::UsbL) r = l;
            else if (in == InputSource::RearR || in == InputSource::UsbR) l = r;
            source_l[s][f] = l * record_gain; source_r[s][f] = r * record_gain;
        }
    }
    source_frames = frames;
}

} // namespace melodee
