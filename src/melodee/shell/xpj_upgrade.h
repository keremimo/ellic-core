// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/shell/xpj_document.h"
#include <map>
#include <string>
#include <string_view>
#include <vector>

// An older MPC Sample project brought up to the layout the stock app writes, as the stock app does when it opens one
// (Purist, docs/PLAN.md phase 1: what its SAVE writes is the stock app's version, not the file's). The layout comes
// from a schema made from the stock app's own files (sample-purist tools/xpj/make_schema.py):
//   - every object's members in the stock app's order, members it no longer writes dropped;
//   - every object's `version` as the stock app writes it;
//   - a member an older file lacks given the value the stock app gives it;
// and the stock app 1.4.0.8's own changes to projects of data version 27 (app 0.1.0) and 28 (1.0 to 1.3) on top,
// found from its upgrades of 15 projects (xpj_upgrade.cpp), its platform in the header and its sequences in the
// order its map gives them. Numbers nothing changes keep their text. What the stock app reads again from the WAV
// files (a sample's tempo, its load path) and its state at the time (the mode it opened in) stays as the file had it;
// so do plug-in states, which the stock app reads in their older form. Its MIDI settings go into every project it
// writes, of any version: apply_stock_midi. Plain data, no JUCE: for the store and the host tests.
namespace melodee::xpj {

struct UpgradeSchema {
    struct Layout {
        std::vector<std::string> keys;                          // the members, in order
        bool has_version = false;
        Value version;                                          // what the object's `version` becomes
        std::vector<std::pair<std::string, Value>> defaults;    // what a member a file lacks is given
    };
    std::string app;                     // the app version it writes ("1.4.0.8")
    std::string platform;                // the platform line it writes ("Linux")
    int64_t data_version = 0;            // data.version in it (31)
    std::map<std::string, Layout> layouts; // by path: "" the root, ".data", ".data.tracks[]" (array items as [])
};

// The schema's text (an MPC-style document: five header lines, then {"patterns": [{"path", "keys", "version",
// "defaults"}...]}). Empty on success, else why not.
std::string read_schema(std::string_view text, UpgradeSchema& out);
// An MPC Sample project older than the schema (data.version below the schema's).
bool needs_upgrade(const Document& document, const UpgradeSchema& schema);
// Brings `document` up to the schema in place: true when it did, false (untouched) when there was nothing to do.
bool upgrade(Document& document, const UpgradeSchema& schema);

// The order the stock app writes a map with whole-number keys in (`data.sequences`): the order of its
// std::unordered_map (libstdc++'s: one bucket a key modulo the bucket count, which grows 13, 29, 59, 127, 257 ... as
// it fills), filled from empty in ascending key order. Stock 1.4.0.8 wrote its factory temp project's 64 sequences
// (in a Mac's order) so, and every project it wrote keeps that order. Distinct keys; as given when the table is too
// small for them.
std::vector<int64_t> stock_map_order(std::vector<int64_t> keys);
// `data.sequences` put in that order, as the stock app writes them at every write: it lists its map of every key, not
// the file's order or the order sequences were made in (1.4.0.8, a sequence made in projects of 13, 29 and 59 keys; the
// map kept from the load with the new key inserted would differ). False (untouched) when already so, or when the keys
// are not distinct whole numbers.
bool order_sequences(Value& data);
// `data.samples` in the order the stock app writes them at every write: the samples it keeps in memory (loadImpl 0)
// first, then the ones it streams (1), each by name, case aside (1.4.0.8: every one of its writes; the tracks'
// programs' lists come in another order each run, which no rule here follows). False (untouched) when already so.
bool order_samples(Value& data);
// Each drum layer's sliceInfo.LoopCrossfadeLength as the stock app holds it once it has loaded a project (1.4.0.8, every
// untouched layer of 14 upgrades and 9 more loads, 25,600 layers): a layer with a sample, its Start and LoopStart at 0,
// gets the other of 0 and -1 (-1 less the value: loaded again, it comes back); one with either past 0 gets 0; a layer
// with no sample, or a length other than 0 and -1, keeps its own. True when any changed.
bool stock_crossfades(Value& data);
// What the stock app does to every project it loads, of any version (1.4.0.8 on its own 1.4.0.8 files too): each
// sequence named by its place, "Seq A01" to "Seq A16", then B (a user's name too), and the sequences listed in its
// order (order_sequences); the samples list in its order (order_samples) and the layers' loop crossfades as it holds
// them (stock_crossfades). One it makes after the load is "Sequence NN" until the project is loaded again. True when
// anything changed.
bool stock_load(Value& data);
// Its sequences part alone: each named by its place and listed in its order (upgrade() does this much; the store then
// runs stock_load). True when anything changed.
bool load_sequences(Value& data);

// What the stock app writes into every project it writes from its MIDI settings and platform (stock 1.4.0.8; sample-
// purist reference/session-1/FINDINGS.md, "Start and New Project"): a track whose MIDI ports name a device takes the
// MIDI Port setting's device, its input channel the MIDI In Channel and its pads' MIDI out channel the MIDI Out
// Channel, each as the settings file holds it; every port names the platform. The output channel stays.
struct StockMidi {
    std::string port_name = "External MIDI"; // the MIDI Port setting's device, as the stock app names it
    std::string port_id = "20-0";
    int64_t in_channel = 0;  // AC50MidiProperties.ChannelIn: 0 All, else the channel
    int64_t out_channel = 0; // AC50MidiProperties.ChannelOut as held (its factory 0 shows as 1)
    std::string os = "Linux";
};
// Into the project's `data` in place: true when anything changed.
bool apply_stock_midi(Value& data, const StockMidi& midi);

// What the stock app's New Project takes from its settings file's Project Defaults entries (stock 1.4.0.8 with every
// entry set off its factory value; sample-purist reference/session-1/FINDINGS.md, "New Project and the Project
// Defaults"): the project's tempo and whether it is the master tempo, the drum track's colour while the fixed track
// colour is on, every track's MIDI monitor, and on every drum pad the filter type and the amp and filter envelopes'
// Attack and Decay. Each default here is the factory's, which leaves the stock app's blank as it is. Its New Project
// reads no other entry into the project (not the swing, sequence length or loop, polyphony, Q-Link mode, audio
// monitor, pad levels, Sustain or Release).
struct NewProjectDefaults {
    double tempo = 128.0;         // defaultTempo: data.masterTempo
    bool master_tempo = false;    // defaultMasterTempo: data.masterTempoEnabled
    bool fixed_colour = false;    // useFixedTrackColour: the drum track takes `colour`, else keeps the blank's
    int64_t colour = 2733428;     // defaultTrackRowColour
    int64_t midi_monitor = 2;     // defaultMidiMonitorState: every track's midiMonitorable.state
    int64_t filter_type = 29;     // defaultDrumAndKeygroupFilter (29 Classic)
    double env_attack = 1;        // defaultEnvAttack, 0-127: Attack's value0 = the value / 127 as a float
    double env_decay = 6;         // defaultEnvDecay, as Attack
};
// Into a new project's `data` in place: true when anything changed.
bool apply_new_project_defaults(Value& data, const NewProjectDefaults& defaults);

} // namespace melodee::xpj
