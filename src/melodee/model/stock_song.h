// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/model/pattern.h"
#include "melodee/model/project.h"
#include <algorithm>
#include <array>
#include <cstdint>

// The stock MPC Sample's Song (sample-purist's Purist; its reference/session-1/FINDINGS.md, "Song"): a list of steps
// (Project::stock_song), each a sequence played once, at its own tempo under BPM: SEQ. A sequence with no notes plays
// as silence of its length, at the tempo the stock app gives a new sequence (the settings' ProjectDefaults). Melodee
// plays the steps as its Song: stock_song_lay() lays them out as clips end to end with the tempo lane stepping to each
// step's tempo. Melodee itself never calls these.
namespace melodee {

// The sequence's length in whole bars (the first used track's pattern of it), at least 1.
inline unsigned stock_sequence_bars(const Project& project, const PatternBank& bank, unsigned n) {
    const unsigned bar = std::max(project.bar_ticks(), 1u);
    for (unsigned t = 0; t < track_count; ++t) {
        if (!project.tracks[t].used()) continue;
        const uint32_t length = bank.at[t][n % pattern_count].length;
        return std::max(1u, unsigned((length + bar - 1) / bar));
    }
    return 1;
}

// The sequence's tempo (tenths): its own, or `fresh` (a new sequence's, tenths) when it has none; the project's when
// `fresh` is 0.
inline unsigned stock_sequence_tempo(const Project& project, unsigned n, unsigned fresh) {
    const unsigned own = project.pattern_tempo[n % pattern_count];
    return own ? own : fresh ? fresh : project.tempo;
}

// Bars from the song's start to step `step` (the song's length in bars for step == count).
inline unsigned stock_step_bar(const Project& project, const PatternBank& bank, unsigned step) {
    const auto& s = project.stock_song;
    unsigned bar = 0;
    for (unsigned n = 0; n < std::min<unsigned>(step, s.count); ++n) bar += stock_sequence_bars(project, bank, s.steps[n]);
    return bar;
}

// The step playing at `bar` (bars from the song's start); -1 past the end.
inline int stock_step_at(const Project& project, const PatternBank& bank, unsigned bar) {
    const auto& s = project.stock_song;
    unsigned from = 0;
    for (unsigned n = 0; n < s.count; ++n) {
        const unsigned bars = stock_sequence_bars(project, bank, s.steps[n]);
        if (bar < from + bars) return int(n);
        from += bars;
    }
    return -1;
}

// The steps laid out as `project.song` (which they replace): each step a clip on every used track whose pattern of
// its sequence has notes (a step with none a muted clip on the first, so the song lasts its bars), end to end from
// bar 1; under BPM per pattern (Project::seq_tempo) the tempo lane steps to each step's tempo where it changes
// (`fresh`: a new sequence's tempo, tenths). Returns the steps laid: those past song_bars or Song's clips are left out,
// and every step after them.
inline unsigned stock_song_lay(Project& project, const PatternBank& bank, unsigned fresh) {
    auto& song = project.song;
    song = Song {};
    const auto& s = project.stock_song;
    unsigned bar = 0, laid = 0, last = 0;
    for (unsigned n = 0; n < s.count; ++n) {
        const unsigned sequence = s.steps[n] % pattern_count, bars = stock_sequence_bars(project, bank, sequence);
        int first = -1; // the first used track: a step with no notes is a muted clip there, so the song lasts its bars
        unsigned clips = 0;
        for (unsigned t = 0; t < track_count; ++t) {
            if (!project.tracks[t].used()) continue;
            if (first < 0) first = int(t);
            clips += !bank.at[t][sequence].empty();
        }
        if (bar + bars > song_bars || song.count + std::max(clips, 1u) > song_clips || first < 0) break;
        for (unsigned t = 0; t < track_count; ++t) {
            const bool notes = project.tracks[t].used() && !bank.at[t][sequence].empty();
            if (!notes && !(clips == 0 && int(t) == first)) continue;
            Clip clip;
            clip.track = uint8_t(t);
            clip.pattern = uint8_t(sequence);
            clip.bar = uint16_t(bar);
            clip.bars = uint16_t(bars);
            clip.muted = !notes;
            song.place(clip);
        }
        const unsigned tempo = stock_sequence_tempo(project, sequence, fresh);
        if (project.seq_tempo && (!laid || tempo != last)) song.tempo.set(bar, tempo, false);
        last = tempo;
        bar += bars;
        ++laid;
    }
    return laid;
}

// The pattern number Export makes the song into: the lowest that is empty on every track, has no tempo of its own (no
// sequence of the file) and is no step's; -1 when none is.
inline int stock_song_target(const Project& project, const PatternBank& bank) {
    for (unsigned p = 0; p < pattern_count; ++p) {
        bool free = !project.pattern_tempo[p];
        for (unsigned t = 0; t < track_count && free; ++t)
            free = bank.at[t][p].name.empty() && bank.at[t][p].empty() && bank.at[t][p].tempos.empty();
        for (unsigned n = 0; n < project.stock_song.count && free; ++n) free = project.stock_song.steps[n] % pattern_count != p;
        if (free) return int(p);
    }
    return -1;
}

// The song as one sequence, as the stock app's Export > Sequence makes it: on each used track its steps' notes end to
// end, a tempo change at every step's start (its sequence's tempo, `fresh` for one with none), as long as the song.
// `out[t]` for each used track (others left empty); false when the song is empty. `cut`: longer than a pattern may be
// (Project::max_length()), cut there.
inline bool stock_song_sequence(const Project& project, const PatternBank& bank, unsigned fresh, std::array<Pattern, track_count>& out,
                                bool& cut) {
    const auto& s = project.stock_song;
    cut = false;
    if (!s.count) return false;
    const uint32_t bar = std::max(project.bar_ticks(), 1u), most = project.max_length();
    uint64_t total = 0;
    for (unsigned n = 0; n < s.count; ++n) total += uint64_t(stock_sequence_bars(project, bank, s.steps[n])) * bar;
    cut = total > most;
    const uint32_t length = uint32_t(std::min<uint64_t>(total, most));
    for (unsigned t = 0; t < track_count; ++t) {
        out[t] = Pattern {};
        if (!project.tracks[t].used()) continue;
        Pattern& p = out[t];
        p.length = length;
        p.free = false;
        p.division = bank.at[t][s.steps[0] % pattern_count].division;
        uint32_t at = 0;
        for (unsigned n = 0; n < s.count && at < length; ++n) {
            const unsigned sequence = s.steps[n] % pattern_count;
            const Pattern& source = bank.at[t][sequence];
            const uint32_t span = stock_sequence_bars(project, bank, sequence) * bar;
            if (p.tempos.size() < max_pattern_tempos) p.tempos.push_back({at, uint16_t(std::clamp(stock_sequence_tempo(project, sequence, fresh), 300u, 3000u))});
            for (const auto& e : source.events) {
                if (e.tick >= std::min(source.length, span) || at + e.tick >= length) continue;
                Event placed = e;
                placed.tick = at + e.tick;
                p.add(placed);
            }
            at += span;
        }
    }
    return true;
}

} // namespace melodee
