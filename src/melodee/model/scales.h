// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/model/project.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

// Scales, note names and what each pad plays in each layout.
namespace melodee {

struct Scale { const char* name; uint16_t mask; }; // bit n: n semitones above the root
// New scales go on the end: project files keep the index. After Chromatic, the rest of the scales Ableton's Live 12,
// Push 3 and Move list (melodee-move's Keys & Scale shows them in Ableton's order).
inline const std::array<Scale, 36>& scales() {
    static const std::array<Scale, 36> list {{
        {"Major", 0xAB5}, {"Minor", 0x5AD}, {"Dorian", 0x6AD}, {"Phrygian", 0x5AB}, {"Lydian", 0xAD5},
        {"Mixolydian", 0x6B5}, {"Locrian", 0x56B}, {"Harm minor", 0x9AD}, {"Mel minor", 0xAAD},
        {"Major pent", 0x295}, {"Minor pent", 0x4A9}, {"Blues", 0x4E9}, {"Chromatic", 0xFFF},
        {"Whole tone", 0x555}, {"Half-whole", 0x6DB}, {"Whole-half", 0xB6D}, {"Harm major", 0x9B5},
        {"Dorian #4", 0x6CD}, {"Phryg dom", 0x5B3}, {"Lydian aug", 0xB55}, {"Lydian dom", 0x6D5},
        {"Super Locr", 0x55B}, {"8-tone Span", 0x57B}, {"Bhairav", 0x9B3}, {"Hung minor", 0x9CD},
        {"Hirajoshi", 0x18D}, {"In-Sen", 0x4A3}, {"Iwato", 0x463}, {"Kumoi", 0x28D},
        {"Pelog Selis", 0x18B}, {"Pelog Temb", 0x1A3}, {"Messiaen 3", 0xDDD}, {"Messiaen 4", 0x9E7},
        {"Messiaen 5", 0x8E3}, {"Messiaen 6", 0xD75}, {"Messiaen 7", 0xBEF},
    }};
    return list;
}
constexpr uint8_t chromatic_scale = 12; // scales()'s index; what a new project starts in
inline const char* note_letter(unsigned pitch_class) {
    static const char* names[] {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return names[pitch_class % 12];
}
// C4 is MIDI 60, so D2 is 38.
inline std::string note_name(int key) { return key < 0 ? std::string("-") : std::string(note_letter(unsigned(key) % 12)) + std::to_string(key / 12 - 1); }

inline const char* layout_name(PadLayout layout) {
    static const char* names[] {"Scale", "Chromatic", "Chords", "16 Levels", "Drums", "Prog"};
    return names[unsigned(layout) % unsigned(PadLayout::Count)];
}

// Drums (a plug-in or MIDI track): the pads play as a kit's do, whatever the
// key, the octave or the transpose: pad 1 of bank A is note 36 and pad n of
// the bank in view 36 + 16 * bank + n, the MPC's and Ableton's drum-rack
// notes (8W8's "Rack 36"). Banks A-D, so every note stays MIDI's (36-99).
constexpr unsigned drum_banks = 4;
constexpr unsigned drum_first_key = 36, drum_last_key = drum_first_key + 16 * drum_banks - 1;
inline bool drum_pads(const Track& track) {
    return track.layout == PadLayout::Drums && track.engine != EngineKind::Sampler && track.engine != EngineKind::None;
}
inline unsigned drum_bank(const Track& track) { return track.bank % drum_banks; }
inline int drum_key(const Track& track, unsigned pad) {
    if (track.engine == EngineKind::Midi) return track.midi.drum_note[(16 * drum_bank(track) + pad % 16) % sampler_pads]; // its drum map (roadmap P4, M3)
    return int(drum_first_key + 16 * drum_bank(track) + pad % 16);
}
// The pad (0..63, A01..D16) a drum key sits on, -1 for none.
inline int drum_pad_of(int key) { return key >= int(drum_first_key) && key <= int(drum_last_key) ? key - int(drum_first_key) : -1; }

// The scale's semitone offsets above the root, in order.
inline unsigned scale_degrees(unsigned scale, std::array<uint8_t, 12>& out) {
    unsigned n = 0, mask = scales()[scale % scales().size()].mask;
    for (unsigned s = 0; s < 12; ++s) if (mask & (1u << s)) out[n++] = uint8_t(s);
    return n;
}

// Prog (model/progression.h): pad 0..15 of the bank in view (A-C) plays chord 16 * bank + pad of the track's
// progression, moved by K1 KEY (prog_shift), the octave (OCT 2 as the file has it) and the transpose, and voiced by K2:
// File as the file has it; Close the bass, the rest in the octave above it; Open as Close with every second note above
// the bass an octave up; Spread as the file with the bass an octave down.
enum class ProgVoicing : uint8_t { File, Close, Open, Spread, Count };
inline const char* prog_voicing_name(unsigned v) { static const char* n[] {"File", "Close", "Open", "Spread"}; return n[v % 4]; }
constexpr unsigned prog_banks = prog_chords / 16;
inline unsigned prog_bank(const Track& track) { return track.bank % prog_banks; }
// A synth track's pads playing its progression (not 16 Levels over it).
inline bool prog_pads(const Track& track) {
    return track.layout == PadLayout::Prog && !track.levels && track.engine != EngineKind::Sampler && track.engine != EngineKind::None;
}
inline unsigned prog_index(const Track& track, unsigned pad) { return 16 * prog_bank(track) + pad % 16; }
// The keys chord `index` plays, lowest first; how many (0: no chord there).
inline unsigned prog_keys(const Track& track, unsigned index, std::array<int, notes_per_step>& out) {
    if (index >= prog_chords) return 0;
    const auto& chord = track.prog.chords[index];
    unsigned n = std::min<unsigned>(chord.count, notes_per_step);
    if (!n) return 0;
    int move = track.prog_shift + track.transpose + 12 * (track.octave - 2);
    for (unsigned k = 0; k < n; ++k) out[k] = int(chord.notes[k]) + move;
    auto sort = [&]() {
        for (unsigned i = 1; i < n; ++i)
            for (unsigned j = i; j > 0 && out[j - 1] > out[j]; --j) std::swap(out[j - 1], out[j]);
    };
    sort();
    auto voicing = ProgVoicing(track.prog_voicing % unsigned(ProgVoicing::Count));
    if (voicing == ProgVoicing::Close || voicing == ProgVoicing::Open) {
        int bass = out[0];
        for (unsigned k = 1; k < n; ++k) out[k] = bass + 1 + ((out[k] - bass - 1) % 12 + 12) % 12;
        sort();
        unsigned kept = 1; // a pitch class twice: once
        for (unsigned k = 1; k < n; ++k) if (out[k] != out[kept - 1]) out[kept++] = out[k];
        n = kept;
        if (voicing == ProgVoicing::Open) {
            for (unsigned k = 2; k < n; k += 2) out[k] += 12;
            sort();
        }
    } else if (voicing == ProgVoicing::Spread) {
        out[0] -= 12;
    }
    for (unsigned k = 0; k < n; ++k) out[k] = std::clamp(out[k], 0, 127);
    return n;
}
// The progression's key as K1 shows it: the file's root moved by prog_shift.
inline unsigned prog_key(const Track& track) { return unsigned((int(track.prog.root) + track.prog_shift) % 12 + 12) % 12; }

// The key pad 0..15 (pad 1 bottom left) plays on a track, and whether it is
// a root. 16 Levels plays the track's last note on every pad.
struct PadNote { int key; bool root; };
inline PadNote pad_note(const Project& project, const Track& track, unsigned pad) {
    int base = 12 * (track.octave + 1) + project.root + track.transpose;
    switch (track.layout) {
    case PadLayout::Chromatic: return {base + int(pad), pad % 12 == 0};
    case PadLayout::Levels: return {track.last_note, false};
    case PadLayout::Drums: return {drum_key(track, pad), false};
    case PadLayout::Prog: { // the chord's lowest key; an empty pad: none (-1)
        std::array<int, notes_per_step> keys {};
        unsigned index = prog_index(track, pad);
        if (!prog_keys(track, index, keys)) return {-1, false};
        return {keys[0], track.prog.chords[index].root};
    }
    case PadLayout::Scale:
    case PadLayout::Chords:
    default: {
        std::array<uint8_t, 12> degrees {};
        unsigned count = scale_degrees(project.scale, degrees);
        return {base + 12 * int(pad / count) + degrees[pad % count], pad % count == 0};
    }
    }
}
// A pad's velocity in the 16 Levels layout: soft at pad 1, loud at pad 16.
inline uint8_t level_velocity(unsigned pad) { return uint8_t(8 + (pad * 119 + 7) / 15); }
// A pad's pitch in semitones when 16 Levels goes up the scale (pad 1 the root).
inline int level_scale_step(const Project& project, unsigned pad) {
    std::array<uint8_t, 12> degrees {};
    unsigned count = scale_degrees(project.scale, degrees);
    return 12 * int(pad / count) + degrees[pad % count];
}

// 16 Levels (the MPC's types, and Melodee's scale): what pad 0..15 plays
// of the one sound. Scale goes up the track's key from its root, pad 1 the
// root (the key on the page's K2 and K3): a synth's pads play those notes in
// the track's octave, a kit's sample counts as a C, moved the nearest way to
// the root. The others go evenly from pad 1's end to pad 16's
// (Track::levels_ends, set on K2 and K3): Velocity soft to loud; Tune by
// semitones (the original on pad 4 at first); Filter the pad's cutoff (kit
// pads only). On a kit − / + move Scale and Tune a whole octave. velocity 0:
// the pad's own; cutoff -1: the pad's own; key -1: a synth's last note moved.
// Chords: each pad a chord of the track's progression (the Prog layout's, model/progression.h; the wheel picks one
// from the card while 16 Levels is held): the one sound at each of the chord's notes. It has the place of Loop, which
// opened the Looper (the MENU and Loop + 16 Levels do); a project saved in Loop opens in Chords.
// Zones (a kit pad holding an instrument): the keys its zones sound on, lowest
// on pad 1, each pad one of them at its real pitch, sixteen to a page.
enum class LevelsKind : uint8_t { Velocity, Scale, Tune, Filter, Chords, Zones, Count };
inline const char* levels_kind_name(LevelsKind k) {
    static const char* const names[] {"Velocity", "Scale", "Tune", "Filter", "Chords", "Zones"};
    return names[unsigned(k) % unsigned(LevelsKind::Count)];
}
// How far each type's ends go.
struct LevelsRange { int low, high; };
inline LevelsRange levels_range(LevelsKind k) {
    switch (k) {
    case LevelsKind::Velocity: return {1, 127};
    case LevelsKind::Scale: return {-14, 30};
    case LevelsKind::Tune: return {-24, 24};
    case LevelsKind::Filter: return {0, 100};
    default: return {0, 0};
    }
}
// The types a track's K1 turns through, Scale first: a kit has Filter as well; Chords last.
inline unsigned levels_types(bool kit, std::array<LevelsKind, 5>& out) {
    if (kit) { out = {LevelsKind::Scale, LevelsKind::Tune, LevelsKind::Velocity, LevelsKind::Filter, LevelsKind::Chords}; return 5; }
    out = {LevelsKind::Scale, LevelsKind::Tune, LevelsKind::Velocity, LevelsKind::Chords, LevelsKind::Chords};
    return 4;
}
// A track becoming Drums (K3 on Keys, or a drum plug-in loaded): its bank one of A-D, its 16 Levels in velocity.
inline void use_drum_pads(Track& track) {
    track.layout = PadLayout::Drums;
    track.bank = uint8_t(drum_bank(track));
    track.levels_kind = uint8_t(LevelsKind::Velocity);
}
// A track's types: Drums pads have Velocity alone (another pitch is another drum).
inline unsigned levels_types(const Track& track, std::array<LevelsKind, 5>& out) {
    if (drum_pads(track)) { out.fill(LevelsKind::Velocity); return 1; }
    return levels_types(track.engine == EngineKind::Sampler, out);
}
// Pad `pad` (0..15) of the way from `low` (pad 1) to `high` (pad 16), rounded.
inline int level_between(int low, int high, unsigned pad) {
    return low + int(std::lround(double(high - low) * double(pad % 16) / 15.0));
}
// A sample's note (SampleRef::root) as the semitones from C to it, the nearest way (−5 .. +6): a kit pad playing it
// in 16 Levels Scale and Chords, and a KEYGROUP track of that one file, count it as that note instead of a C. 0 (a C)
// when it has none, is not read yet, or is an instrument (its zones have their own).
inline int root_shift(const Project& project, unsigned slot) {
    if (slot >= sample_slots) return 0;
    const auto& ref = project.samples[slot];
    if (!ref.used() || ref.root < 0 || ref.instrument()) return 0;
    return ref.root > 6 ? ref.root - 12 : ref.root;
}
// That of a pad: its part's note where it plays a part of the sample (PadSound::note), else the sample's.
inline int root_shift(const Project& project, const PadSound& pad) {
    if (!pad.used()) return 0;
    if (!pad.note.keyed || !pad.part_noted() || pad.note.root == root_unread || project.samples[pad.sample].instrument()
        || !pad.part(project.samples[pad.sample].frames)) return root_shift(project, pad.sample);
    return pad.note.root < 0 ? 0 : pad.note.root > 6 ? pad.note.root - 12 : pad.note.root;
}
// The key a KEYGROUP track plays its pad 1 at that pad's own pitch: 60, or a single sample's note nearest it
// (EngineHost: SamplerEngine::set_keyed_root()).
inline int keyed_root(const Project& project, const Track& track) {
    const auto& pad = track.pads[0];
    return 60 + (track.engine == EngineKind::Keygroup ? root_shift(project, pad) : 0);
}
// That of the kit pad on 16 Levels.
inline int levels_root_shift(const Project& project, const Track& track) {
    return root_shift(project, track.pads[track.levels_pad % sampler_pads]);
}
// A kit's sample counts as its note (levels_root_shift(); a C without one): the semitones from it to the track's key
// root (the project's moved by its transpose), the nearest way (−5 .. +6).
inline int kit_root_shift(const Project& project, const Track& track) {
    int root = ((int(project.root) + track.transpose - levels_root_shift(project, track)) % 12 + 12) % 12;
    return root > 6 ? root - 12 : root;
}
// The stock MPC Sample 1.4.0.8's 16 Levels (sample-purist's Purist, Track::levels_scale; its
// reference/session-1/FINDINGS.md, "16 Levels"): Tune over one of nineteen scales, in the order its wheel steps them,
// the sample's own pitch on the origin pad (pad 4) and pad n on the scale's degree n - origin, the degrees below it
// going down the scale; Velocity pad n at 8n - 1 (7 .. 127); Filter a Cutoff modifier at the same steps, n - 1 kept
// as the level's cutoff past Melodee's 0..100 (stock_level_cutoff_base + n - 1), so a note records which pad it was.
struct StockScale { const char* name; uint16_t mask; }; // bit n: n semitones above the root
inline const std::array<StockScale, 19>& stock_scales() {
    static const std::array<StockScale, 19> list {{
        {"Chromatic", 0xFFF}, {"Major", 0xAB5}, {"Natural Minor", 0x5AD}, {"Harmonic Minor", 0x9AD}, {"Pentatonic Major", 0x295},
        {"Pentatonic Minor", 0x4A9}, {"Dorian", 0x6AD}, {"Phrygian", 0x5AB}, {"Lydian", 0xAD5}, {"Mixolydian", 0x6B5},
        {"Aeolian", 0x5AD}, {"Locrian", 0x56B}, {"Blues", 0x4E9}, {"Flamenco", 0x9B3}, {"Gypsy", 0x5CD},
        {"Hungarian Gypsy", 0x9CD}, {"Persian", 0x973}, {"Major Bebop", 0xBB5}, {"Whole Tone", 0x555},
    }};
    return list;
}
// The scale of that name, -1 none.
inline int stock_scale_named(const std::string& name) {
    for (unsigned n = 0; n < stock_scales().size(); ++n) if (name == stock_scales()[n].name) return int(n);
    return -1;
}
// The semitones of the scale's degree `degree` from its root (0); a negative degree goes down from it.
inline int stock_scale_semitones(unsigned scale, int degree) {
    std::array<uint8_t, 12> steps {};
    unsigned count = 0;
    const unsigned mask = stock_scales()[scale % stock_scales().size()].mask;
    for (unsigned s = 0; s < 12; ++s) if (mask & (1u << s)) steps[count++] = uint8_t(s);
    const int c = int(count), octave = degree >= 0 ? degree / c : -((-degree + c - 1) / c);
    return 12 * octave + steps[size_t(degree - octave * c)];
}
inline uint8_t stock_level_velocity(unsigned pad) { return uint8_t(8 * (pad % 16) + 7); }
// Filter's levels: model/sampler.h stock_level_cutoff_base, stock_cutoff_modifier(), stock_level_cutoff().

// A kit's 16 Levels octave (the track's, level_octave() below): 2 as it is.
constexpr int kit_level_octave = 2, kit_lowest_octave = -1, kit_highest_octave = 7;
struct Level { int velocity = 0, semitones = 0, cutoff = -1, shown = 0, key = -1; bool none = false; }; // none: a pad past Zones' last key

// Zones: the instrument on the 16 Levels pad (a kit's), nullptr for none.
inline const SampleRef* levels_instrument(const Project& project, const Track& track) {
    if (track.engine != EngineKind::Sampler) return nullptr;
    const auto& pad = track.pads[track.levels_pad % sampler_pads];
    if (!pad.used()) return nullptr;
    const auto& ref = project.samples[pad.sample % sample_slots];
    return ref.used() && ref.instrument() ? &ref : nullptr;
}
inline unsigned zone_key_count(const SampleRef& ref) {
    unsigned n = 0;
    for (auto word : ref.keys) for (; word; word &= word - 1) ++n;
    return n;
}
// The index'th key its zones sound on, lowest first; -1 past the last.
inline int zone_key(const SampleRef& ref, unsigned index) {
    for (unsigned key = 0; key < 128; ++key)
        if ((ref.keys[key / 64] >> (key % 64)) & 1) { if (!index) return int(key); --index; }
    return -1;
}
// Its pages of sixteen and the one in view: − / + walk them as a kit's octaves, kit_level_octave the first, so at
// most as many as those octaves go up.
inline unsigned zone_pages(const SampleRef& ref) {
    return std::clamp((zone_key_count(ref) + 15) / 16, 1u, unsigned(kit_highest_octave - kit_level_octave + 1));
}
inline unsigned zone_page(const Track& track, unsigned pages) {
    return unsigned(std::clamp(int(track.octave) - kit_level_octave, 0, int(pages) - 1));
}
// The type 16 Levels opens in on a kit pad: Zones on a drum or percussion instrument's pad in place of a pitch type
// (Scale and Tune would play its hits from other keys and skip some), Scale in place of Zones on a pad of no
// instrument; Velocity, Filter and Chords as they were.
inline LevelsKind levels_opening(const Project& project, const Track& track) {
    auto kind = LevelsKind(track.levels_kind % unsigned(LevelsKind::Count));
    const SampleRef* instrument = levels_instrument(project, track);
    if (kind == LevelsKind::Zones && !instrument) return LevelsKind::Scale;
    if (instrument && instrument->one_key_zones && (kind == LevelsKind::Scale || kind == LevelsKind::Tune)) return LevelsKind::Zones;
    return kind;
}
// The types a track's K1 turns through with its pad in view: an instrument's pad has Zones after Tune.
inline unsigned levels_types(const Project& project, const Track& track, std::array<LevelsKind, 6>& out) {
    std::array<LevelsKind, 5> base {};
    unsigned count = levels_types(track, base);
    if (!drum_pads(track) && levels_instrument(project, track)) {
        out = {LevelsKind::Scale, LevelsKind::Tune, LevelsKind::Zones, LevelsKind::Velocity, LevelsKind::Filter, LevelsKind::Chords};
        return 6;
    }
    for (unsigned n = 0; n < 5; ++n) out[n] = base[n];
    out[5] = base[0];
    return count;
}
// Chords: the keys pad `pad` plays, lowest first, and how many (0: no chord on that pad). A kit plays the first
// sixteen chords of its progression, a synth those of the bank in view (A-C), as its Prog layout does. The key,
// the voicing, the octave and the transpose move them as there (prog_keys()).
inline unsigned levels_chord(const Track& track, unsigned pad, std::array<int, notes_per_step>& out) {
    return prog_keys(track, track.engine == EngineKind::Sampler ? pad % 16 : prog_index(track, pad), out);
}
// A kit's chord note as the semitones its pad's sample moves: the sample counts as middle C (60), as Zones has it,
// moved to its own note the nearest way (`root`, levels_root_shift()).
inline int levels_chord_semitones(int key, int root = 0) { return std::clamp(key - 60 - root, -64, 63); }
// A kit pad's 16 Levels in pitch (Scale, Tune) an octave a step of the track's
// octave, 2 as it is (− / + step it there); a synth's pads keep their own.
inline int level_octave(const Track& track) { return track.engine == EngineKind::Sampler ? 12 * (track.octave - kit_level_octave) : 0; }
inline Level levels_of(const Project& project, const Track& track, unsigned pad) {
    pad %= 16;
    Level out;
    auto kind = LevelsKind(track.levels_kind % unsigned(LevelsKind::Count));
    if (kind == LevelsKind::Filter && track.engine != EngineKind::Sampler) kind = LevelsKind::Velocity; // a synth has no pad filter
    if (drum_pads(track)) kind = LevelsKind::Velocity;
    if (track.levels_scale != Track::no_stock_scale && track.engine == EngineKind::Sampler
        && (kind == LevelsKind::Velocity || kind == LevelsKind::Filter || kind == LevelsKind::Tune)) { // the stock app's
        if (kind == LevelsKind::Velocity) out.velocity = out.shown = stock_level_velocity(pad);
        else if (kind == LevelsKind::Filter) { out.cutoff = stock_level_cutoff_base + int(pad); out.shown = int(pad) + 1; }
        else out.shown = out.semitones = stock_scale_semitones(track.levels_scale, int(pad) - int(track.levels_origin % 16)) + level_octave(track);
        return out;
    }
    const SampleRef* instrument = kind == LevelsKind::Zones ? levels_instrument(project, track) : nullptr;
    if (kind == LevelsKind::Zones && !instrument) kind = LevelsKind::Scale; // its pad no instrument now
    const auto& ends = track.levels_ends[unsigned(kind) % 4];
    int at = level_between(ends[0], ends[1], pad);
    switch (kind) {
    case LevelsKind::Scale: // up the key from its root, pad 1 the root (no ends)
        if (track.engine == EngineKind::Sampler) out.semitones = kit_root_shift(project, track) + level_scale_step(project, pad) + level_octave(track);
        else out.key = std::clamp(12 * (track.octave + 1) + int(project.root) + track.transpose + level_scale_step(project, pad), 0, 127);
        out.shown = out.key >= 0 ? out.key : out.semitones;
        break;
    case LevelsKind::Tune: out.semitones = at + level_octave(track); out.shown = out.semitones; break;
    case LevelsKind::Zones: { // the key itself: a hit plays 60 + the pad's Semi + these
        const int key = zone_key(*instrument, 16 * zone_page(track, zone_pages(*instrument)) + pad);
        if (key < 0) { out.none = true; out.shown = -1; break; }
        out.semitones = std::clamp(key - 60 - int(track.pads[track.levels_pad % sampler_pads].pitch), -64, 63);
        out.shown = key;
        break;
    }
    case LevelsKind::Chords: { // the chord's lowest note here; the rest with it (levels_chord())
        std::array<int, notes_per_step> keys {};
        if (!levels_chord(track, pad, keys)) { out.none = true; out.shown = -1; break; }
        if (track.engine == EngineKind::Sampler) out.semitones = levels_chord_semitones(keys[0], levels_root_shift(project, track));
        else out.key = keys[0];
        out.shown = keys[0];
        break;
    }
    case LevelsKind::Filter: out.cutoff = std::clamp(at, 0, 100); out.shown = out.cutoff; break;
    case LevelsKind::Velocity:
    default: out.velocity = std::clamp(at, 1, 127); out.shown = out.velocity; break;
    }
    return out;
}

} // namespace melodee
