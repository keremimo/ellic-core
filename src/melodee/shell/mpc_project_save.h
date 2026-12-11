// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/model/project.h"
#include "melodee/shell/mpc_project.h"
#include "melodee/shell/xpj_document.h"
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// A Melodee project read from an MPC Sample project (shell/mpc_project.h, with its MpcProjectMap) written back into
// that project's own text (shell/xpj_document.h): only what changed since it was read, each part where it came from,
// so the rest of the file stays as the MPC wrote it. Written: a kit pad's level, pan, tune, region, Note On, loop,
// reverse, mute group, mono, envelopes, velocity sense, filter, filter envelope and warp; a WAV file put on a pad (its
// layer, its slice, both samples lists, the project's and the track program's, as the stock app keeps them; a sample
// no layer uses any more leaves both; the file itself is for the caller to copy into the project's data folder); a kit
// track's level, pan, mute and solo; the tempo (the project's or each sequence's); a kit track's notes and its
// sequences' lengths, a sequence made in the stock app's own shape the first time a pattern has notes; a pad's Offset and
// Pad Link and a note's 16 Levels Tune pitch as the stock app 1.4.0.8 writes them; Flex Beat's Mix, Quantize, One Shot
// or Loop and the pad picked last into each "Flex Beat Player" insert's state and the Compressor's six values into its
// "Color Compressor" insert's (shell/mpc_effect_state.h). Whenever something is written the
// sequences are listed in the stock app's order (xpj_upgrade.h order_sequences). `map` follows what was written. A
// change the file has no place for here (a new track, a step lock) is counted, not written.
// Plain data: no JUCE, for the shell and the host tests.
namespace melodee {

struct MpcSave {
    unsigned pads = 0, tracks = 0, patterns = 0, tempos = 0, sequences = 0; // parts written; sequences: made
    unsigned effects = 0; // the stock app's inserts written (Flex Beat Player, Color Compressor)
    unsigned left_out = 0; // changes not written: no place for them in the file yet
    // A sample file put on a pad, to copy into the project's data folder as `name` (its name there + ".wav", which the
    // samples lists and the layer give it).
    struct Copy { std::string from, name; };
    std::vector<Copy> copy;
};

// `frames`: a WAV file's length in frames (for a pad's slice that runs to the end); none: 0.
// `sample_name`: the name a WAV file put on a pad takes in the project, without ".wav" (mpc_sample_name() gives the
// stock app's); none or "": the file's own name less its extension.
// `new_sequence_bpm`: the tempo of a sequence made here whose pattern has no tempo of its own; the stock app gives a new
// sequence its settings' default tempo (ProjectDefaults.defaultTempo). 0: the project's tempo.
// `seconds`: a WAV file's length in seconds, for a new samples entry's loadImpl (1 past 2.0 s, which the stock app
// streams from the card, else 0); none: `frames` at 44.1 kHz.
// With stock_steps' values in the project and `map` (mpc_project.h): a sample put on a pad that had none is compared with
// the values its instrument held (MpcProjectMap::Pad::empty), so only what differs from them is written; a pad's chop
// type (PadSound::stock_chop) goes into its chopProperties; a 16 Levels Filter note gets its Cutoff modifier and a
// Tune note marked step_tuned its Tuning modifier even at 0, as the stock app records them. A layer's loop crossfade
// is set to 0 when its Start or loop point is written past 0, and the project's samples list is kept in the stock app's
// order (xpj_upgrade.h order_samples) whenever something is written.
// `plugin_states`: each Project::plugins entry's state now; Purist's Knob FX on a card VST2 effect (phase 9) writes its
// plug-in's (JUCE's fxb) into the insert, which is left as it was without one.
void save_into_mpc_project(xpj::Document& document, MpcProjectMap& map, const Project& before, const PatternBank& before_patterns,
                           const Project& after, const PatternBank& after_patterns, MpcSave& report,
                           const std::function<uint32_t(const std::string&)>& frames = {},
                           const std::function<std::string(const std::string&)>& sample_name = {}, double new_sequence_bpm = 0,
                           const std::function<double(const std::string&)>& seconds = {},
                           const std::array<std::vector<uint8_t>, max_plugins>* plugin_states = nullptr);

// The name the stock app (1.4.0.8) gives a sample loaded onto a pad: `stem` (the file's name less its extension), or,
// when `taken` says a sample file of that name is there already, `stem` with three digits added, the first number free
// ("PT Tone001", then "PT Tone002"). "" when 999 are taken.
std::string mpc_sample_name(const std::string& stem, const std::function<bool(const std::string&)>& taken);

// The sample files the project's drum layers name (`sampleFile`), each once, in the file's order.
std::vector<std::string> mpc_layer_files(const xpj::Document& document);

// The stock app's RESOLVE for samples not found: every layer naming one of `files` (any case) keeps its settings but no
// longer names a sample (`sampleName` and `sampleFile` ""), and the files leave the project's and every program's
// samples lists. The count of layers changed.
unsigned drop_mpc_samples(xpj::Document& document, const std::vector<std::string>& files);

} // namespace melodee
