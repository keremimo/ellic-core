// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/sfz.h"
#include "melodee/model/sampler.h"
#include <array>
#include <map>
#include <string>
#include <vector>

// An MPC keygroup program (.xpm, the XML kind) as the sampler's zones: the same
// read an .sfz makes, so its samples are laid out on the card and streamed as
// an SFZ's are. Each keygroup is a key range; each of its layers, a sample over
// a velocity range. The file's XML is read elsewhere (shell, with JUCE) into
// the plain tree below; nothing here reads a file.
namespace melodee {

using KeygroupTags = std::map<std::string, std::string>; // a child element's name and its text, untrimmed

struct KeygroupInstrument {
    int number = 0;                    // its number="" attribute, 1 up
    KeygroupTags tags;
    std::vector<KeygroupTags> layers;  // each <Layer>'s
};

struct KeygroupProgram {
    std::string type;                  // <Program type="">: "Keygroup" is the one played
    KeygroupTags tags;
    std::vector<KeygroupInstrument> instruments;
};

SfzRead read_keygroup(const KeygroupProgram& program);

// One pad of a drum program (or of an MPC Sample project's kit) with more than
// one layer: its layers as zones over every key, the pad's note at their root,
// so the pad's own Semi moves them. The pad's settings are keygroup_pad()'s.
SfzRead read_drum_pad(const KeygroupInstrument& pad);

// The layers of an instrument that sound (active, unmuted, with a sample).
std::vector<const KeygroupTags*> keygroup_layers(const KeygroupInstrument& instrument);
// The file a layer plays, relative to the program's folder: its SampleName and ".WAV".
std::string keygroup_sample(const KeygroupTags& layer);

// The pads a drum pad plays with it: its SimultTarget1-4 (1-128), each once. Empty when it links to none.
std::vector<int> keygroup_simult_targets(const KeygroupInstrument& instrument);
// The first of them as the kit's Pad Link (PadSound::link): 1-16 a pad of the same bank, 0 none or another bank's.
uint8_t keygroup_pad_link(const KeygroupInstrument& instrument);
// A kit's velocity layers over an instrument's own are spread over pads that play together. Those Pad Link cannot
// reach (another bank's, or a second target) give their sounding layers to the pad that links to them, after its
// own, with their pad's tune, volume and pan: a pad whose envelope, filter, sends or play differ stays out, as does
// one that does not fit whole in `most` layers. A target keeps its own layers; a chain is followed once round.
constexpr unsigned drum_simult_layers = 64; // eight MPC 3 pads of eight
void keygroup_merge_simult(const std::vector<KeygroupInstrument*>& instruments, unsigned most = drum_simult_layers);

// A drum program's pad as a kit pad: level, pan, tune, play, mono, mute group,
// envelope, velocity and filter from the instrument; with one layer, that
// layer's tune, region (frames of the source times `to_model`), loop and
// direction too, the pad then playing its file alone.
void keygroup_pad(const KeygroupInstrument& instrument, double to_model, PadSound& pad);

// Roadmap P3: a drum pad of two to eight layers as the kit pad's own layers,
// over what keygroup_pad() (or an .xpj's pad) set: layer 1 is the pad's
// sample, region, loop and direction, its tune, volume and pan folded into the
// pad's; layers 2-8 play `slots[n]` with their tune, volume and pan as
// offsets from layer 1's and their velocities; ZonePlay picks Velocity, Cycle
// or Random. `to_model[n]` scales a layer's frames to 44.1 kHz. False (the pad
// untouched) when the pad does not fit: another layer count, or a note-off pad.
bool keygroup_pad_layers(const KeygroupInstrument& instrument, const std::array<uint16_t, pad_layers>& slots,
                         const std::array<double, pad_layers>& to_model, PadSound& pad);

// An envelope stage's 0..1 as seconds: 1 ms to 100 s, logarithmically.
double keygroup_seconds(double value);
// A program's PortamentoTime (an .xpm's, an MPC 3 program's portamentoTime) as seconds, as MPC 3 shows it:
// 30 s x e^(7 (value - 1)), 27 ms to 30 s; 0 is off. And seconds back to that value (0: off).
double mpc_portamento_seconds(double value);
double mpc_portamento_value(double seconds);
// A layer's Volume as dB: its gain coefficient (1 is 0 dB).
double keygroup_decibels(double value);

// The MPC's volume, pan and filter numbers, in .xpm and .xpj alike.
uint8_t mpc_level(double value);     // a pad's or program's Volume (0.7079 is 0 dB, 1 is +6 dB) as Melodee's 0..127
int8_t mpc_pan(double value);        // 0..1 as -50..50
PadFilter mpc_filter(int type);      // its filter table as the pad's types; Off where it has none
// The types the stock MPC Sample's Filter page names (Off, Classic, LPF2/4, HPF2/4, BPF2/4); it shows the others as Off.
inline bool stock_shown_filter(int type) {
    return type == 0 || type == 29 || type == 2 || type == 3 || type == 7 || type == 8 || type == 11 || type == 12;
}
// A note's Sample Slice modifier (an .xpj note's modifierValue15 and modifierActiveState15; the stock MPC Sample
// records a hit on Chop's pads so) as Event::slice: the slice + 1 of its pad's sample's chop, the value being the
// slice / 127. 0 (the pad's own region) when it is off, or Relative (the project's modifierPlaybackProperties), an
// offset from a slice the pad does not play.
uint8_t mpc_slice_hit(bool active, double value, bool relative);

// What the stock MPC Sample 1.4.0.8 writes for a pad's Play page and a note (sample-purist
// reference/session-1/FINDINGS.md, "Writer facts and sequence order"):
// Offset (0-100 %, the start waits after the hit) as a layer's `offset`: -trunc(percent x 99.99), 50 % -4999,
// 100 % -9999; and that value back as the percent.
int mpc_offset_value(unsigned percent);
uint8_t mpc_offset(double value);
// Pad Link (0 none, 1-16 a pad of the same bank) as an instrument's simultPlayTargets.value0: the pad's bank x 16 + the
// pad of that bank (B04 linked to 5: 21); and back for pad `pad` (0-127): 0 for a pad of another bank.
int mpc_link_value(unsigned pad, unsigned link);
uint8_t mpc_link(double value, unsigned pad);
// A note's Tuning (coarse) modifier (modifierValue0, as 16 Levels Tune records it): 0.5 + semitones / 240; and back.
double mpc_tune_modifier(int semitones);
int8_t mpc_tune_semitones(double value);
// A 0-1 value as the stock app writes one into a project (a note's velocity and modifiers): a float's value.
double mpc_float(double value);

} // namespace melodee
