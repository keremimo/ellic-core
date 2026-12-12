// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/keygroup.h"
#include "melodee/model/project.h"
#include <array>
#include <map>
#include <cstdint>
#include <string>
#include <vector>

// The MPC Sample's own projects (.xpj: gzip around five header lines and a
// JSON document, the samples in "<name>_[ProjectData]" beside it) read into a
// Melodee project. The file is never written: Save makes a .mldp. Each Drum
// track becomes a kit track, each sequence that numbered pattern on all of them.
namespace melodee {

struct MpcImport {
    unsigned tracks = 0, sequences = 0, pads = 0, notes = 0;
    unsigned over_limit = 0; // tracks, sequences or pads Melodee has no room for
    unsigned missing = 0;    // pads whose file is not in the project's data folder
    // Freeze plan F3: Audio tracks' regions as patterns' takes (a sequence's region from its start), each take's WAV
    // file to copy as "Take NNN.wav" (number, file), and regions left out (a second in a sequence, or one starting
    // later than its start: a pattern plays one take, from its top).
    unsigned regions = 0, regions_left_out = 0;
    std::vector<std::pair<unsigned, std::string>> takes;
    // The song (model/song_steps.h): its steps laid out in Song, steps left out (a sequence not in the file, or past
    // Song's room), and other songs with steps (Song holds one: the first).
    unsigned song_steps = 0, steps_left_out = 0, songs_left_out = 0;
    // Purist's Knob FX (phase 9): a card VST2 effect's state as the file keeps it (JUCE's fxb), for its entry in
    // Project::plugins to open with.
    std::vector<std::pair<unsigned, std::vector<uint8_t>>> plugin_states;
};

// Where each part of a Melodee project read from an MPC project sits in the file, for writing changes back into it
// (shell/mpc_project_save.h). Indices into the file's arrays; -1 where the part came from nowhere in it.
struct MpcProjectMap {
    static constexpr unsigned pads = 128;
    struct Pad {
        int16_t instrument = -1, layer = -1; // data.tracks[json].program.drum.instruments[instrument].layersv[layer]
        double to_model = 1;                 // the layer's sliceInfo frames times this are the pad's frames
        bool layered = false;                // more than one layer: Melodee plays it as an instrument, its region its zones'
        // A pad with no sample, read with stock_steps: the values its instrument holds (sample no_sample), which a sample
        // put on it starts from in the stock app, and which SAVE compares it with.
        bool has_empty = false;
        PadSound empty {};
    };
    struct Track {
        int16_t json = -1;   // data.tracks[json]
        bool kit = false;    // a Drum track read as a kit: its pads and notes are written back
        std::string name;    // its clips' key in each sequence's trackClipMaps
        std::array<Pad, pads> pad {};
        std::array<int16_t, pads> note; // each pad's note (padNoteMap), -1 none
        Track() { note.fill(-1); }
    };
    std::array<Track, track_count> tracks {};
    std::array<int16_t, pattern_count> sequence; // the data.sequences entry holding pattern n, -1 none
    bool slices_relative = false;                // notes' Sample Slice modifiers are offsets (Relative)
    MpcProjectMap() { sequence.fill(-1); }
};

// An .xpj sequence's tempo change: a seqEventList event of type 0 whose automation has this parameter, its value the
// BPM as (BPM - 20) / 979 in a float (the stock app's Song export writes one at each step's start).
constexpr int mpc_tempo_parameter = 40962;

bool is_mpc_project(const std::string& path);
// An MPC file's text (an .xpj, .xty: gzip, or plain), and text as the gzip the MPC writes. Read and written whole:
// never on the MIDI or audio thread.
std::string mpc_file_text(const std::vector<uint8_t>& file);
std::vector<uint8_t> mpc_file_bytes(const std::string& text);

// Empty on success. A file of 10 MB of JSON takes a while: never on the MIDI or audio thread. `map`, when given, is
// filled with where each track, pad and pattern came from. `stock_steps`: read for sample-purist's Purist, which turns
// Sample mode's values as the stock app does: each pad's at the stock app's steps (model/sampler.h StockValue), the
// kit's volume from the track's (engine/sampler.h kit_stock_step), Classic wide open kept, the filter envelope read with
// no Depth. Melodee reads without.
std::string import_mpc_project(const std::vector<uint8_t>& file, const std::string& path, Project& project, PatternBank& patterns, MpcImport& report,
                               MpcProjectMap* map = nullptr, bool stock_steps = false);

// A pad of more than one layer plays them as an instrument named "<project>#<track>.<pad>"
// (shell/mpc_program.h): the project's pads with a sample, those of one layer too (a layered pad may play them with
// it), by "<track>.<pad>", their layers as a drum program's tags.
std::map<std::string, KeygroupInstrument> mpc_project_pads(const std::vector<uint8_t>& file, const std::string& path);

// An MPC 3 program in JSON (an .xty track's, or a gzip .xpm) as the tree .xpm programs read into
// (engine/keygroup.h), drum or keygroup alike. Empty on success.
std::string read_mpc_json_program(const std::vector<uint8_t>& file, const std::string& path, KeygroupProgram& program);

// A keygroup track of an MPC 3 project (its `track`, as the file lists them) as the .xpm reader's tree, its files in the
// project's data folder: what "<project>.xpj#k<track>" plays (a KEYGROUP track's instrument). Empty on success.
std::string mpc_project_keygroup(const std::vector<uint8_t>& file, const std::string& path, unsigned track, KeygroupProgram& program);

// The sample rate of a WAV file; 0 when it cannot tell.
unsigned mpc_wav_rate(const std::string& path);

// An MPC program's pad colours, pad 1 first, as 0xRRGGBB at full brightness (model/sampler.h full_colour()); 0 where
// a pad follows its track. `json` is its ProgramPads: an .xpm keeps it as text in <ProgramPads-v2.10>, an .xty or an
// .xpj as the program's "programPads". One colour for every pad (Universal) gives every pad that colour; pads that
// follow the track's colour (PadsFollowTrackColour) give 0, Melodee's track colour.
std::array<uint32_t, 128> mpc_pad_colours(const std::string& json);

} // namespace melodee
