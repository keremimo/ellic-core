// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/model/tempo_lane.h"
#include "melodee/model/chop_slices.h"
#include "melodee/model/compressor.h"
#include "melodee/model/knob_fx.h"
#include "melodee/model/limits.h"
#include "melodee/model/looper.h"
#include "melodee/model/midi_config.h"
#include "melodee/model/midi_track.h"
#include "melodee/model/modulators.h"
#include "melodee/model/note_fx.h"
#include "melodee/model/pad_fx.h"
#include "melodee/model/progression_data.h"
#include "melodee/model/pattern.h"
#include "melodee/model/sampler.h"
#include "melodee/model/slot_table.h"
#include "melodee/model/strip.h"
#include <algorithm>
#include <array>
#include <iterator>
#include <cstdint>
#include <cstring>

// A Melodee project as plain data: sixteen tracks, each with an engine and
// its sound, a mix strip and sixteen patterns. No threads, no I/O; the shell
// owns one copy on the MIDI thread and the engine host mirrors the patterns.
namespace melodee {

// The engines a track can load. Only those with `available` set in their
// EngineInfo can be picked yet.
// Midi plays an external instrument (docs/MIDI_TRACKS.md); files keep it in
// MIDT, TRAK says None, so older builds load the track empty.
// The numbers are what project files keep. 1-5 were the built-in synths and
// drum kit (PROPHET, FM6, CZ, SID, the 909), gone since the synths became
// plug-ins of their own: a file's track of one opens as that plug-in or empty
// (legacy_engine below, model/project_file.cpp).
// Keygroup: one sampled instrument (an .sfz, an MPC keygroup, an .exs, a
// DecentSampler preset, an .sf2 preset, or one WAV across the keys) on pad 1 of
// the sampler, its notes MIDI notes (engine/sampler.h keyed); files keep it in
// KGRP, TRAK says None, so older builds load the track empty.
// Audio (freeze plan F3, model/audio_track.h): records its input into its patterns and plays their takes; files keep
// it in AUDT, TRAK says None.
enum class EngineKind : uint8_t { None = 0, Sampler = 6, Midi = 7, Plugin = 8, Keygroup = 9, Audio = 10, Count = 11 };

// What TRAK's engine number meant before the synths left Melodee. PROPHET,
// CZ and SID tracks open as PLUGIN tracks on Melodee Poly, PD and Chip (the
// same voices, now Open MPC plug-ins of their own), their values as the
// plug-in's state; FM6 and 909 tracks open empty, their patterns kept.
namespace legacy_engine {
constexpr uint8_t prophet = 1, fm6 = 2, cz = 3, sid = 4, kit909 = 5;
}

// Every pattern of every track (their events on the heap).
struct PatternBank {
    std::array<std::array<Pattern, pattern_count>, track_count> at;
    // Every pattern empty again (project.cpp), as `bank = PatternBank {}` was, on which GCC 11 spent minutes at -O2
    // inline.
    void clear();
};

struct ModRoute {
    uint8_t source = 0, destination = 0; // ModSource, ModDest (model/mod_matrix.h); 0: none
    int8_t amount = 0;                   // -100..100
    bool used() const { return source && destination; }
};

// One effect in a chain: its kind (EffectKind; 0 none) and its six values. Roadmap P4: a Compressor or Gate may be
// keyed by another track or bus (`key`, fx_key_*), kept in the file's FXKY.
struct EffectSlot {
    constexpr EffectSlot(uint8_t kind = 0, bool bypass = false, std::array<int16_t, 6> params = {}, uint8_t key = 0)
        : kind(kind), bypass(bypass), params(params), key(key) {}
    uint8_t kind = 0;
    bool bypass = false;
    std::array<int16_t, 6> params {};
    uint8_t key = 0; // 0 itself; else fx_key_track(t), fx_key_bus(b) or fx_key_sub(s)
    bool used() const { return kind != 0; }
};
// What keys a Compressor or Gate (roadmap P4) or a mixer strip's compressor: itself (0), a track (1-16), a bus (17-20)
// or a submix (21-28). fx_keys: the keys a page offers so far (none, the tracks and the buses); fx_key_count: every
// key a file or the engine takes.
constexpr uint8_t fx_key_track(unsigned track) { return uint8_t(1 + track % 16); }
constexpr uint8_t fx_key_bus(unsigned bus) { return uint8_t(17 + bus % 4); }
constexpr unsigned fx_keys = 21;
constexpr uint8_t fx_key_sub(unsigned sub) { return uint8_t(fx_keys + sub % sub_count); }
constexpr unsigned fx_key_count = fx_keys + sub_count;
constexpr bool fx_key_is_track(unsigned key) { return key >= 1 && key <= 16; }
constexpr bool fx_key_is_bus(unsigned key) { return key >= 17 && key < fx_keys; }
constexpr bool fx_key_is_sub(unsigned key) { return key >= fx_keys && key < fx_key_count; }
static_assert(fx_key_count - 1 == strip_key_most, "model/strip.h strip_set() takes the same keys");
constexpr bool fx_keyable(uint8_t kind) { return kind == 25 || kind == 26; } // EffectKind::Compressor, Gate (engine/effect_info.h checks)
// A slot that takes a key: those two, and a plug-in effect, which hears it in its sidechain input (one it has).
constexpr bool fx_key_takes(uint8_t kind) { return fx_keyable(kind) || kind == plugin_effect_kind; }
// A chain's slots stay packed from the front; `size` of them may be used.
struct Chain {
    std::array<EffectSlot, max_slots> slots {};
    uint8_t size = max_slots;
    unsigned count() const { unsigned n = 0; while (n < size && slots[n].used()) ++n; return n; }
};
struct Bus {
    Chain fx;
    uint8_t level = 70; // the return, 0..100
    Strip strip;        // after its chain (model/strip.h)
    bool mute = false;  // the mixer: its return silent
};
// Chains are numbered for commands: tracks 0-15, buses 16-19, master 20, the Looper's L1-L4 21-24, the submixes
// 25-32 (sub_chain; past chain_count, which counts the chains as they were before the mixer), the mixer's input 33,
// then each kit pad's.
constexpr unsigned bus_chain(unsigned bus) { return track_count + bus; }
constexpr unsigned master_chain = track_count + bus_count;
// The mixer's strips are numbered for files and commands: tracks 0-15, buses 16-19 and the master 20 as their
// chains, then the input and the submixes (not chain numbers: those go on to the Looper's).
constexpr unsigned strip_input = master_chain + 1;
constexpr unsigned strip_sub(unsigned sub) { return strip_input + 1 + sub % sub_count; }
constexpr unsigned strip_channels = strip_input + 1 + sub_count;
constexpr unsigned loop_chain(unsigned loop) { return master_chain + 1 + loop; }
constexpr bool is_loop_chain(unsigned n) { return n > master_chain && n < master_chain + 1 + loop_tracks; }
constexpr unsigned sub_chain(unsigned sub) { return chain_count + sub % sub_count; }
constexpr bool is_sub_chain(unsigned n) { return n >= chain_count && n < chain_count + sub_count; }
constexpr unsigned input_chain = chain_count + sub_count;
constexpr unsigned mix_chain_count = input_chain + 1; // every chain but the kit pads'
// Each sampler pad's own chain follows: pad_chain(track, pad).
constexpr unsigned pad_chain_base = mix_chain_count;
constexpr unsigned pad_chain(unsigned track, unsigned pad) { return pad_chain_base + track * sampler_pads + pad; }
// The kit's pad chains, four slots each.
struct PadChains {
    std::array<Chain, sampler_pads> at;
    PadChains() { for (auto& c : at) c.size = pad_slots; }
};

struct Mix {
    uint8_t level = 100; // 0..127, 100 is unity
    int8_t pan = 0;      // -50 (left) .. 50 (right)
    uint8_t send = 0;    // a loop track's one send, 0..100, into `bus` (a track has one into each bus: `sends`)
    uint8_t bus = 0;     // 0..3: A-D
    bool mute = false, solo = false;
    std::array<uint8_t, 4> sends {}; // a track's send into each bus A-D, 0..100 (round 2: four sends a track)
    uint8_t out = 0; // a track's output: 0 the master, out_sub(s) submix s (a submix itself plays into the master)
};
constexpr uint8_t out_master = 0;
constexpr uint8_t out_sub(unsigned sub) { return uint8_t(1 + sub % sub_count); }

// A submix (melodee-sample docs/MIXER_PLAN.md): a stereo group that tracks play into in place of the master
// (Mix::out). Like a track it has a strip, a chain, a level, pan, mute, solo and four sends; it plays into the master.
struct Submix {
    char name[name_length] {};
    Mix mix;
    Strip strip;
    Chain fx {{}, track_slots};
    // As it comes: the file leaves it out (its strip is the file's STRP, as every strip).
    bool plain() const {
        const Mix m;
        return !name[0] && mix.level == m.level && mix.pan == m.pan && !mix.mute && !mix.solo && mix.sends == m.sends
            && fx.count() == 0 && fx.size == track_slots;
    }
};

// The arrange view: clips of patterns on track lanes over bars, named
// markers, and a loop brace.
struct Clip {
    uint8_t track = 0, pattern = 0;
    uint16_t bar = 0, bars = 1; // from `bar`, for `bars` bars; the pattern repeats inside
    bool muted = false;
    uint16_t end() const { return uint16_t(bar + bars); }
};
struct Marker {
    uint16_t bar = 0;
    char name[12] {};
};
// A punch written into the song: where (a bar and its sixteenth), for how
// many sixteenths, which punch (PunchKind), on what (255 the master, else a
// track) and how deep.
struct SongPunch {
    uint16_t bar = 0;
    uint8_t step = 0, length = 1, kind = 0, target = 255, depth = 100;
};
struct Song {
    TempoLane tempo; // roadmap P5: tempo changes over the song, stepped or ramped (TMPL)
    std::array<Clip, song_clips> clips {};
    uint16_t count = 0;
    std::array<Marker, song_markers> markers {};
    uint8_t marker_count = 0;
    uint16_t loop_start = 0, loop_end = 0; // bars; no loop when equal
    std::array<SongPunch, song_punches> punches {};
    uint16_t punch_count = 0;
    bool add_punch(const SongPunch& p) { if (punch_count == punches.size()) return false; punches[punch_count++] = p; return true; }
    int clip_at(unsigned track, unsigned bar) const {
        for (unsigned n = 0; n < count; ++n)
            if (clips[n].track == track && bar >= clips[n].bar && bar < clips[n].end()) return int(n);
        return -1;
    }
    // Adds a clip, first cutting away whatever it covers on its lane; false when full.
    bool place(const Clip& c) {
        cut(c.track, c.bar, c.end());
        if (count == clips.size()) return false;
        clips[count++] = c;
        return true;
    }
    void erase(unsigned index) {
        if (index >= count) return;
        for (unsigned n = index + 1; n < count; ++n) clips[n - 1] = clips[n];
        --count;
    }
    // Clears bars [from, to) on a lane, shortening or splitting the clips there.
    void cut(unsigned track, unsigned from, unsigned to) {
        for (unsigned n = 0; n < count;) {
            Clip c = clips[n];
            if (c.track != track || c.end() <= from || c.bar >= to) { ++n; continue; }
            erase(n);
            if (c.bar < from) { Clip head = c; head.bars = uint16_t(from - c.bar); clips[count++] = head; }
            if (c.end() > to && count < clips.size()) { Clip tail = c; tail.bar = uint16_t(to); tail.bars = uint16_t(c.end() - to); clips[count++] = tail; }
        }
    }
    unsigned length() const { unsigned end = 0; for (unsigned n = 0; n < count; ++n) end = std::max<unsigned>(end, clips[n].end()); return end; }
    bool looping() const { return loop_end > loop_start; }

    // Markers: names come from a fixed list until there is a way to type
    // one (open question 9). step_marker() adds one at `bar`, or moves an
    // existing one to the next name; after the last name it goes.
    static constexpr const char* marker_names[] {"INTRO", "VERSE", "CHORUS", "BRIDGE", "DROP", "BREAK", "OUTRO"};
    static constexpr unsigned marker_name_count = sizeof(marker_names) / sizeof(marker_names[0]);
    // The first marker after `bar`, or 0 (no marker can come after a bar and sit at bar 0).
    unsigned next_marker(unsigned bar) const {
        unsigned next = 0;
        for (unsigned m = 0; m < marker_count; ++m)
            if (markers[m].bar > bar && (!next || markers[m].bar < next)) next = markers[m].bar;
        return next;
    }
    int marker_at(unsigned bar) const {
        for (unsigned m = 0; m < marker_count; ++m) if (markers[m].bar == bar) return int(m);
        return -1;
    }
    bool step_marker(unsigned bar) {
        auto set = [](Marker& m, unsigned name) {
            std::fill(std::begin(m.name), std::end(m.name), '\0');
            for (unsigned k = 0; k + 1 < sizeof(m.name) && marker_names[name][k]; ++k) m.name[k] = marker_names[name][k];
        };
        auto name_of = [](const Marker& m) {
            for (unsigned n = 0; n < marker_name_count; ++n) {
                const char* a = marker_names[n]; const char* b = m.name;
                while (*a && *a == *b) { ++a; ++b; }
                if (!*a && !*b) return int(n);
            }
            return -1;
        };
        int at = marker_at(bar);
        if (at >= 0) {
            int next = name_of(markers[size_t(at)]) + 1;
            if (next >= int(marker_name_count)) { // past the last name: the marker goes
                for (unsigned m = unsigned(at) + 1; m < marker_count; ++m) markers[m - 1] = markers[m];
                --marker_count;
            } else {
                set(markers[size_t(at)], unsigned(next));
            }
            return true;
        }
        if (marker_count == markers.size()) return false;
        // A new marker takes the name after the marker before it, or the first.
        int before = -1;
        for (unsigned m = 0; m < marker_count; ++m)
            if (markers[m].bar < bar && (before < 0 || markers[m].bar > markers[size_t(before)].bar)) before = int(m);
        int name = before >= 0 ? name_of(markers[size_t(before)]) + 1 : 0;
        Marker added;
        added.bar = uint16_t(bar);
        set(added, unsigned(std::clamp(name, 0, int(marker_name_count) - 1)));
        markers[marker_count++] = added;
        return true;
    }
};

// Roadmap P5: a scene (a sequence on screen) launches a pattern on each track together on the next bar, with a name
// and a tempo of its own (0: none; tenths of a BPM) taking over on that bar, and a colour (issue 19) its cell and pad
// show (0: none; 1-16 a track colour, ui/shades.h). Which pattern each track plays in it, and whether the track is
// muted in it, is the track's (Track::in_scene and scene_mutes, model/scene_links.h).
struct Scene {
    char name[12] {};
    uint16_t tempo = 0;
    uint8_t colour = 0;
    bool plain() const { return !name[0] && !tempo && !colour; }
    void set_name(const char* text) {
        unsigned n = 0;
        for (; n + 1 < sizeof(name) && text[n]; ++n) name[n] = text[n];
        std::fill(name + n, name + sizeof(name), '\0');
    }
};

// Drums: a drum plug-in's or drum machine's pads, as a kit's (model/scales.h pad_note()). Prog: each pad one chord
// of the track's progression (model/progression.h). Files keep the number: new layouts go on the end.
enum class PadLayout : uint8_t { Scale, Chromatic, Chords, Levels, Drums, Prog, Count };

constexpr unsigned max_chain = 8; // a track's pattern chain (seq-sheet2 B), patterns in the order played
// A chained pattern in its last bar (`position` ticks into its `length`), when the next is queued for the bar line,
// so it starts as this one ends (a pattern of whole bars, begun on a bar).
inline bool chain_due(int position, uint32_t length, uint32_t bar) { return position >= 0 && length && uint32_t(position) + bar >= length; }

// Fader C (round 2): what the fader learned from the pot turned last on its
// track (model/fader.h). Kept in the file (FADR) by these numbers: a Motion
// lane (an engine parameter, an effect's on the track's chain, a kit pad's
// own value, the mod wheel: shell/bindings.h) or a value of the track's mix.
enum class FaderLearn : uint8_t { None, Lane, Level, Pan, Send };
struct FaderLearned {
    FaderLearn what = FaderLearn::None;
    uint16_t lane = 0;  // Lane: the Motion lane, a kit pad's value on pad 0 (it follows the last pad hit); Send: the bus
    uint8_t engine = 0; // the track's EngineKind as it learned: an engine parameter means nothing to another engine
    uint8_t pot = 0;    // the pot it came from, K1-K3 as 0..2 (the Fader page draws it in that pot's shade)
    bool learned() const { return what != FaderLearn::None; }
};

struct Track {
    EngineKind engine = EngineKind::None;
    uint16_t preset = 0;
    char name[name_length] {};
    bool named = false;   // its name given on the Name sheet (Tracks, Shift + Push): kept when its sound changes
    std::array<int16_t, max_params> params {};
    // A kit's Kit Volume at the stock app's step, hundredths of its volume (sample-purist's Purist; model/sampler.h
    // StockValue), no_step none: its own while the kit's Level (engine/sampler.h) is its nearest. Kept in STPS.
    uint8_t kit_step = no_step;
    Mix mix;
    uint8_t pattern = 0;  // the pattern playing
    PadLayout layout = PadLayout::Scale;
    int8_t octave = 2;    // of the lowest pad, C4 = MIDI 60; a kit: its 16 Levels in pitch, 2 as it is (-1..7)
    uint8_t last_note = 50;
    std::array<ModRoute, mod_routes> mods {};
    Chain fx {{}, track_slots};
    NoteFxChain note_fx;  // its MIDI FX (model/note_fx.h): the notes it plays go through them
    Strip strip;          // the mixer's strip, after `fx` (model/strip.h)
    PadChains pad_fx;     // a sampler track: each pad's chain (PadFX)
    int8_t transpose = 0; // Shift + Minus / Plus: the pads moved by semitones, -12..12
    // A sampler track's kit (unused by the synth engines).
    std::array<PadSound, sampler_pads> pads {};
    ZoneTrims zone_trims {}; // round 3 "instrument C": its pads' instruments' zones trimmed (model/sampler.h)
    // The trims whose pad holds another sample now (a kit loaded over it): let go.
    void drop_stale_trims() {
        for (auto& z : zone_trims) if (z.used() && pads[z.pad % sampler_pads].sample != z.slot) z = ZoneTrim {};
    }
    uint8_t bank = 0;     // the bank the pads play, 0..7: A-H
    uint8_t last_pad = 0; // the kit pad hit last (0..127): what the pots and Trim edit
    // Mute (mode) on a kit page: kit pads muted, a bit each. A muted pad is not
    // heard, played or sequenced, and keeps its notes.
    std::array<uint64_t, (sampler_pads + 63) / 64> pad_mutes {};
    bool pad_muted(unsigned pad) const { pad %= sampler_pads; return (pad_mutes[pad / 64] >> (pad % 64)) & 1; }
    void set_pad_muted(unsigned pad, bool on) {
        pad %= sampler_pads;
        uint64_t bit = uint64_t(1) << (pad % 64);
        pad_mutes[pad / 64] = on ? pad_mutes[pad / 64] | bit : pad_mutes[pad / 64] & ~bit;
    }
    bool any_pad_muted() const { for (auto m : pad_mutes) if (m) return true; return false; }
    // 16 Levels on a sampler track: one kit pad on all sixteen pads.
    bool levels = false;
    uint8_t levels_pad = 0;
    uint8_t levels_kind = 1; // LevelsKind (model/scales.h): Scale on a new track, as the most played (Kerem)
    // 16 Levels' two ends, pad 1's and pad 16's, for Velocity, Scale, Tune and Filter in LevelsKind's order
    // (velocity 1..127, scale steps, semitones, cutoff 0..100); the pads between go evenly from one to the other.
    // Scale's are kept for older files but unused: it goes up the key from its root.
    std::array<std::array<int8_t, 2>, 4> levels_ends {{{8, 127}, {0, 15}, {-3, 12}, {0, 100}}};
    // The stock MPC Sample's 16 Levels on a kit (sample-purist's Purist; model/scales.h stock_scales()): its scale for
    // Tune and the pad that plays the sample's own pitch (0-15, pad 4 as the stock app has it); Velocity and Filter at
    // its steps. no_stock_scale: Melodee's (the ends above). Not kept in a project file: the app sets it from its
    // settings each time 16 Levels comes on.
    static constexpr uint8_t no_stock_scale = 0xff;
    uint8_t levels_scale = no_stock_scale, levels_origin = 3;
    // Chord: one pad, one chord from the scale (up to four notes).
    bool chord = false, chord_hold = false;
    uint8_t chord_type = 1, chord_voicing = 0, chord_invert = 0;
    // Prog layout: the chords of an MPC 3 progression, one a pad over banks A-C (model/progression.h), moved by
    // prog_shift semitones (K1 KEY, -6..5) and voiced by prog_voicing (K2: ProgVoicing).
    Progression prog;
    int8_t prog_shift = 0;
    uint8_t prog_voicing = 0;
    // Note Repeat: every pad held, again on each step of its rate (engine/note_repeat.h).
    bool repeat = false;
    uint8_t repeat_rate = 4; // engine/arp.h, 4 is 1/16
    // Arp: held notes in turn at a rate (Stage's ARP page).
    bool arp = false, arp_latch = false;
    uint8_t arp_mode = 0, arp_rate = 4, arp_octaves = 1, arp_gate = 60; // arp_rate: engine/arp.h, 4 is 1/16
    // The fader (Shift + Pad 9, parity phase 8): its target (model/fader.h; 255
    // until one is picked: the engine's default) and whether it has one at all.
    uint8_t fader_target = 255;
    bool fader_on = true;
    // seq-sheet2 B (round 2): a pattern chain, the patterns tapped in order while Seq is held: each plays once
    // through and the next follows at its end, round again (fewer than two: no chain). chain_at: the one playing.
    std::array<uint8_t, max_chain> chain {};
    uint8_t chain_count = 0, chain_at = 0;
    bool chained() const { return chain_count >= 2; }
    uint8_t chain_ahead(unsigned steps) const { return chain[(chain_at + steps) % std::max<unsigned>(chain_count, 1)]; } // 0: the one playing
    FaderLearned fader_learned; // fader C: the pot it follows, over the target above while there is one
    bool fader_pin = false;     // PIN: what it has stays, whatever pot turns next
    uint8_t wheel = 0;    // the mod wheel as the fader left it, 0..127 (played, not saved)
    int8_t bend = 0;      // a PLUGIN track's pitch bend as the fader left it, -64..63 (played, not saved)
    uint8_t midi_channel = 0; // MIDI Config: 0 none, 1..16 notes on it play this track; its notes go out on it (parity phase 9)
    TrackMidiIn midi_in = TrackMidiIn::Any; // the port its own channel is heard on (MIDC's third byte)
    uint8_t plugin = no_plugin; // a PLUGIN track: the entry of Project::plugins it plays
    uint8_t speed = speed_normal; // its patterns' playback speed (roadmap P1), an index into speeds: x1/64 .. x4
    uint8_t direction = 0;        // its patterns' steps forward, backward or shuffled each pass (model/step_order.h PlayDirection)
    MidiDevice midi;              // a MIDI track's device name, drum map and SysEx file (roadmap P4, MIDT v3)
    AudioTrackSettings audio;     // an AUDIO track's source and monitor (freeze plan F3, AUDT)
    // Its pattern in each scene (model/scene_links.h): 0 none (the track plays on when the scene launches), n + 1
    // pattern n, scene_off: the track stops. Kept with the track, so a move, copy or clear takes them along.
    std::array<uint8_t, pattern_count> in_scene {};
    // Its mute in each scene, a bit a scene (model/scene_links.h scene_muted): where a scene keeps a pattern or off
    // for the track, launching it sets the mixer mute to the bit. Kept with the track, as in_scene (SEQL v2).
    std::array<uint64_t, (pattern_count + 63) / 64> scene_mutes {};
    bool off = false; // stopped by its scene or SEQ + STOP: its pattern does not play until a launch (SEQL)
    // Its colour (issue 69): 0 the one of its place (track n the nth track colour, ui/shades.h in a product), 1-16 a
    // track colour picked for it, as Scene::colour (TCOL). Kept with the track, so a move or copy takes it along.
    uint8_t colour = 0;
    bool used() const { return engine != EngineKind::None; }
    bool is_audio() const { return engine == EngineKind::Audio; }
    // Plays samples off its pads: a kit, or a keygroup (its one sound on pad 1, always its last pad), whose sound
    // pages (trim or zones, tune, envelopes, filter, play) are the same.
    bool sampled() const { return engine == EngineKind::Sampler || engine == EngineKind::Keygroup; }
    // The note a new step gets on Steps: on a kit the pad hit last, else the last note played.
    uint8_t step_note() const { return engine == EngineKind::Sampler ? uint8_t(sampler_first_note + last_pad % sampler_pads) : last_note; }
    void set_name(const char* text) {
        unsigned n = 0;
        for (; n + 1 < name_length && text[n]; ++n) name[n] = text[n];
        std::fill(name + n, name + name_length, '\0');
    }
    // The name of its sound, plug-in or kit, unless it has one of its own (named).
    void name_from(const char* text) { if (!named) set_name(text); }
};

// The track colour a track shows (0-15): the one picked for it (Track::colour), else its place's.
inline unsigned track_colour_slot(const Track& track, unsigned index) { return track.colour ? (track.colour - 1u) % 16u : index % 16u; }

// Time signatures the project can take (Shift + K2 on Patterns); under BPM per
// pattern each pattern number may take its own (issue 93: pattern_signature).
struct TimeSignature { uint8_t beats = 4, unit = 4; };
constexpr TimeSignature time_signatures[] {
    {1, 4}, {2, 4}, {3, 4}, {4, 4}, {5, 4}, {6, 4}, {7, 4}, {8, 4}, {9, 4},
    {3, 8}, {5, 8}, {6, 8}, {7, 8}, {9, 8}, {11, 8}, {12, 8}, {13, 8}, {15, 8},
    {5, 16}, {7, 16}, {9, 16}, {11, 16}, {13, 16}, {15, 16},
    {8, 8}, {10, 8}, // the stock MPC Sample's, after Melodee's own (sample-purist's Purist): a file's index stays put
};
constexpr unsigned time_signature_count = sizeof(time_signatures) / sizeof(time_signatures[0]);
constexpr unsigned melodee_signature_count = 24; // the ones Melodee's cards offer (the stock app's two come after)
// The stock MPC Sample's thirteen (Shift + K2 on its Sequence mode, in its order) as indices into time_signatures.
constexpr uint8_t stock_signatures[] {1, 2, 3, 4, 5, 6, 11, 12, 24, 13, 25, 14, 15};
constexpr unsigned stock_signature_count = sizeof(stock_signatures);
constexpr unsigned common_time = 3; // 4/4
constexpr unsigned bar_ticks_of(TimeSignature t) { return t.beats * ticks_per_quarter * 4 / t.unit; }

// A plug-in a project uses (Project::plugins): where it is on the card. Its
// state (what the plug-in saves of itself) travels beside the project, in the
// file's PLUG section and the rack (plugin/plugin_rack.h), not in here.
struct PluginRef {
    char path[plugin_path_length] {}; // a .vst3 bundle, a VST2 .so, or an Open MPC plug-in folder; empty: free
    int32_t id = 0;                   // which plug-in of a bundle holding several (its JUCE unique id); 0: its first
    char name[40] {};                 // as the picker named it, for the cards while it is not open
    // TRANSPORT: it hears Play and Stop. Off, it is always told the song is stopped (still the tempo and the place),
    // so a plug-in with a sequencer of its own plays only the notes it is sent.
    bool transport = true;
    // PRESETS: the preset picked last, as "folder/name" ("" none), so its name shows again once the project is opened.
    // Its sound comes back with the plug-in's state; this only finds the row for it.
    char preset[128] {};
    bool used() const { return path[0] != 0; }
};

// Not one for every layer of every pad (16384): a load with no slot free is refused ("Samples full"), and an MPC pad's
// layers stay a streamed instrument (shell/mpc_program.h layers_from_programs()).
static_assert(sample_slots >= track_count * sampler_pads * 4, "a sample slot for four layers of every pad");

struct Project {
    // Made in project.cpp alone: inline, GCC 11 spent minutes at -O2 on a Project's construction in each file that
    // made one. Every member is {} or its own default, so a new Project is zeros but for those, as before.
    Project();
    char name[32] = "Untitled";
    uint16_t tempo = 1200;  // tenths of a BPM; the global tempo
    // BPM per pattern (B2 on Patterns): with seq_tempo on, launching pattern n
    // (any track, or the column) plays at pattern_tempo[n]; 0 is not set yet,
    // which plays at the global tempo.
    bool seq_tempo = false;
    std::array<uint16_t, pattern_count> pattern_tempo {};
    uint8_t signature = common_time; // index into time_signatures
    // Issue 93: with seq_tempo on (BPM per pattern), pattern n's own time signature too, index into time_signatures
    // plus one; 0 none (it plays in the project's). Off, every pattern plays in the project's.
    std::array<uint8_t, pattern_count> pattern_signature {};
    uint8_t swing = 50;     // percent, 50 is straight
    uint8_t root = 2;       // 0 C .. 11 B
    uint8_t scale = 0;      // index into scales()
    // Punch (Pad FX): what the punches hit (0 the master, 1 the selected
    // track), the bank in view, and K1-K3: depth, snap grid (0 1/4 .. 3 1/32), tail (cut, fade, ring).
    // punch_bank: 0 and 1 Melodee's own banks, 2 the MPC's sixteen (parity phase 7b; new projects start there).
    uint8_t punch_target = 0, punch_bank = 2, punch_depth = 100, punch_snap = 2, punch_tail = 0;
    bool punch_quantize = true; // Shift + B3 on Pad FX: while playing, a punch waits for its snap grid's next line; off, at once
    PadFxParams pad_fx_params = pad_fx_defaults; // the MPC's Pad FX, K1-K3 each (parity phase 7b)
    FlexSettings flex {};                        // Flex Beat (Shift + Pad FX)
    std::array<Track, track_count> tracks {};
    KnobFx knob_fx {};         // Knob FX (parity phase 7)
    // The stock app's Knob FX insert on the drum track's submix as an .xpj has it (sample-purist's Purist, kept in
    // SKN2): the effect of its list (engine/stock_knob_fx.h; every stock project's LP Filter at Freq 1 and Res 0), its
    // values 0..1 in its state's order, and `bypass` when the insert is off (Knob FX's B3). Heard on the kit's pads
    // that go through the submix under EngineHost::use_stock_pads(), whether Knob FX is on or not, as the stock app
    // plays it. Melodee sets none.
    // A card VST2 effect (phase 9: `fx` past the 28, shell/stock_vst2.h) plays the plug-in of `plugins[plugin]`, which
    // keeps its own state; `values` then holds its parameters 0-23 as the knobs and its state last showed them.
    struct StockKnob {
        bool on = false, bypass = false;
        uint8_t fx = 9;                     // stock_knob_fx_lp
        uint8_t plugin = no_plugin;         // a VST2 effect's entry in `plugins`
        std::array<float, 24> values {1.0f, 0.0f};
        float freq() const { return values[0]; }
        float res() const { return values[1]; }
        bool vst2() const { return fx >= 28 && plugin < max_plugins; }
        bool operator==(const StockKnob& o) const { return on == o.on && bypass == o.bypass && fx == o.fx && plugin == o.plugin && values == o.values; }
    };
    StockKnob stock_knob {};
    // The stock app's Compressor (Shift + Pad 5) as an .xpj keeps it, its "Color Compressor" insert on the outputs
    // (sample-purist's Purist, kept in SCMP): Attack, Release, Amount, In Boost, Color and Bypass, 0..1 each as the file
    // has them; `on` false when the file has none; `insert_off` when its insert is off (it plays as none). Played by
    // EngineHost::use_stock_comp() in place of `compressor`. Melodee sets none.
    struct StockComp {
        bool on = false, insert_off = false;
        std::array<float, 6> values {};
        bool operator==(const StockComp& o) const { return on == o.on && insert_off == o.insert_off && values == o.values; }
        bool operator!=(const StockComp& o) const { return !(*this == o); }
    };
    StockComp stock_comp {};
    // The stock app's Pad FX values as an .xpj keeps them in its "Trigger FX" insert (sample-purist's Purist, kept in
    // SPFX): K1-K3 of each of the sixteen (in the pads' order), 0..1 as the file has them. Purist's pages turn these;
    // pad_fx_params follows them (engine/pad_fx_info.h stock_pad_fx_value()). Melodee sets none.
    struct StockPadFx {
        bool on = false;
        std::array<std::array<float, 3>, 16> values {};
        bool operator==(const StockPadFx& o) const { return on == o.on && values == o.values; }
        bool operator!=(const StockPadFx& o) const { return !(*this == o); }
    };
    StockPadFx stock_pad_fx {};
    // The stock app's project-wide sequencer values an .xpj keeps in data.quantiser (sample-purist's Purist, kept in
    // SSEQ): Rec Quant on or off, and Time Correct's swing 50..75 % (its notes moved by Time Correct and its Note Repeat
    // swung). Q is every pattern's division. Melodee sets none.
    struct StockSeq { bool on = false, rec_quantize = false; uint8_t swing = 50; };
    StockSeq stock_seq {};
    // The stock app's Song (sample-purist's Purist, kept in SSNG; an .xpj's first song): its steps, each a sequence played
    // once, and the patterns its Export made from a song (written as "From Song 1- <name>"). Melodee sets none; Purist
    // lays the steps out as `song` before playing it (model/stock_song.h).
    struct StockSong {
        static constexpr unsigned most = 256;
        bool on = false;
        uint16_t count = 0;
        std::array<uint8_t, most> steps {};
        std::array<uint32_t, pattern_count / 32> from_song {};
        bool made_from_song(unsigned p) const { return (from_song[(p % pattern_count) / 32] >> (p % 32)) & 1; }
        bool operator==(const StockSong& o) const {
            if (on != o.on || count != o.count || from_song != o.from_song) return false;
            for (unsigned n = 0; n < count; ++n) if (steps[n] != o.steps[n]) return false;
            return true;
        }
    };
    StockSong stock_song {};
    MasterComp compressor {};  // Shift + Pad 5 (parity phase 7)
    Song song {};              // (Motion is each pattern's own since roadmap P1: Pattern::motion)
    std::array<Bus, bus_count> buses {};
    // Its samples, a slot each (PadSound::sample), in tables that keep only the slots written (model/slot_table.h):
    // samples[n] reads slot n, samples.edit(n) is the slot to write.
    SlotTable<SampleRef> samples {};
    SlotTable<SampleChop> chops {}; // roadmap P3: each sample's chop, as Chop left it (CHOP)
    std::array<PluginRef, max_plugins> plugins {};
    Chain master {{}, master_slots};
    // The Looper (docs/LOOPER.md): its settings, and its four tracks' strips and chains.
    LooperSettings looper {};
    std::array<Mix, loop_tracks> loop_mix {};
    std::array<Chain, loop_tracks> loop_fx = [] { std::array<Chain, loop_tracks> c {}; for (auto& x : c) x.size = track_slots; return c; }();
    // Roadmap P4: LFOs and followers on any lane (MODS), and macros turning several at once (MACR); model/modulators.h.
    std::array<Modulator, modulator_count> modulators {};
    std::array<Macro, macro_count> macros {};
    std::array<Scene, pattern_count> scenes {}; // roadmap P5: each scene's name, tempo and colour (SCNE)
    uint8_t scene = 0; // the scene in hand: launched last; a pattern picked by hand is kept in it (SEQL)
    // The mixer (melodee-sample docs/MIXER_PLAN.md): the submixes, and the strips of the master (after its chain,
    // before the Compressor) and of the input (where the monitored sound joins the mix). Tracks' and buses' strips
    // are their own.
    std::array<Submix, sub_count> subs {};
    Strip master_strip, input_strip;
    Chain input_fx {{}, track_slots}; // the mixer's input: its effects, before its strip
    bool input_wet = false; // the mixer's input: takes, Audio Recall and the input meter after its chain and strip (else before)
    // A strip by its number (strip_input, strip_sub; tracks, buses and the master as their chains).
    Strip& strip(unsigned n) {
        if (n < track_count) return tracks[n].strip;
        if (n < master_chain) return buses[n - track_count].strip;
        if (n == master_chain) return master_strip;
        if (n == strip_input) return input_strip;
        return subs[(n - strip_sub(0)) % sub_count].strip;
    }
    const Strip& strip(unsigned n) const { return const_cast<Project*>(this)->strip(n); }
    Chain& chain(unsigned n) {
        if (n >= pad_chain_base) { n -= pad_chain_base; return tracks[(n / sampler_pads) % track_count].pad_fx.at[n % sampler_pads]; }
        if (is_sub_chain(n)) return subs[n - chain_count].fx;
        if (n == input_chain) return input_fx;
        if (is_loop_chain(n)) return loop_fx[n - loop_chain(0)];
        return n < track_count ? tracks[n].fx : n < master_chain ? buses[n - track_count].fx : master;
    }
    const Chain& chain(unsigned n) const { return const_cast<Project*>(this)->chain(n); }
    unsigned used_tracks() const { unsigned n = 0; for (auto& t : tracks) n += t.used(); return n; }
    TimeSignature time_signature() const { return time_signatures[signature % time_signature_count]; }
    unsigned bar_ticks() const { return bar_ticks_of(time_signature()); }
    unsigned beat_ticks() const { return ticks_per_quarter * 4 / time_signature().unit; }
    uint32_t max_length() const { return max_bars * bar_ticks(); }
    // Issue 93: pattern n's (its number on every track): its own under BPM per pattern, else the project's.
    unsigned signature_index(unsigned pattern) const {
        unsigned own = pattern_signature[pattern % pattern_count];
        return seq_tempo && own ? (own - 1) % time_signature_count : signature % time_signature_count;
    }
    TimeSignature time_signature(unsigned pattern) const { return time_signatures[signature_index(pattern)]; }
    unsigned bar_ticks(unsigned pattern) const { return bar_ticks_of(time_signature(pattern)); }
    unsigned beat_ticks(unsigned pattern) const { return ticks_per_quarter * 4 / time_signature(pattern).unit; }
    uint32_t max_length(unsigned pattern) const { return max_bars * bar_ticks(pattern); }
    // The tempo pattern n plays at (tenths of a BPM).
    unsigned tempo_of(unsigned pattern) const {
        unsigned own = pattern_tempo[pattern % pattern_count];
        return seq_tempo && own ? own : tempo;
    }
};

// Whether entry `entry` of Project::plugins is played by a PLUGIN track or sits in a chain (a sampler pad's own chain
// takes none: plugin effects go on tracks, buses, the master and the loop tracks).
// The mixer's settings in `project` that an export to another product's project does not carry: each strip that is
// not flat, each used track sent to a submix, each submix with something of its own (a name, its mix or chain), each
// bus muted, the input's chain. `routes`: the export carries the tracks' outputs and the submixes' level, pan, mute and solo (MPC 3), so
// only a submix's name, sends or chain count. 0: the export plays as Melodee does.
inline unsigned mixer_left_out(const Project& project, bool routes = false) {
    unsigned n = 0;
    for (unsigned c = 0; c < strip_channels; ++c) n += !project.strip(c).flat();
    for (const auto& t : project.tracks) n += !routes && t.used() && t.mix.out != out_master;
    for (const auto& sub : project.subs) {
        if (!routes) { n += !sub.plain(); continue; }
        const Mix m;
        n += sub.name[0] || sub.mix.sends != m.sends || sub.fx.count() > 0;
    }
    for (const auto& bus : project.buses) n += bus.mute;
    n += project.input_fx.count() > 0;
    if (!routes) // a kit's pads sent to submixes (MPC 3 sends them to its own)
        for (const auto& t : project.tracks)
            if (t.engine == EngineKind::Sampler) for (const auto& pad : t.pads) n += pad.used() && pad.out;
    return n;
}

inline bool plugin_used_by(const Project& project, unsigned entry) {
    if (project.stock_knob.on && project.stock_knob.vst2() && project.stock_knob.plugin == entry) return true; // Purist's Knob FX
    for (const auto& t : project.tracks)
        if (t.engine == EngineKind::Plugin && t.plugin == entry) return true;
    for (unsigned n = 0; n < mix_chain_count; ++n)
        for (const auto& s : project.chain(n).slots)
            if (s.kind == plugin_effect_kind && unsigned(s.params[0]) == entry) return true;
    for (const auto& t : project.tracks)
        for (const auto& s : t.note_fx.slots)
            if (s.kind == NoteFxKind::Plugin && unsigned(s.params[0]) == entry) return true;
    return false;
}

} // namespace melodee
