// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

// An MPC project's effect inserts keep their settings in "state": a JUCE MemoryBlock's text ("<bytes>.<6 bits a
// character>"), around "ACVS", four zero bytes, JUCE's binary XML ("VC2!", the text's length, the XML text, a zero) and
// what the app adds after it. The stock MPC Sample's own inserts (Flex Beat Player, Trigger FX, Color Compressor) keep
// their parameters in that XML. Read and written here as text: only the values asked for change, the rest stays byte
// for byte. Plain data: no JUCE, for the shell and the host tests.
namespace melodee {

std::vector<uint8_t> state_base64_decode(const std::string& text); // empty when it is not one
std::string state_base64_encode(const std::vector<uint8_t>& bytes);
// A double as JUCE's XmlElement writes an attribute ("1.0", "0.5", "0.7599999904632568").
std::string state_xml_double(double value);
// The XML text inside a state, or "" when it holds none.
std::string mpc_state_xml(const std::string& state);
// The state with its XML text replaced (the length before it set to match); "" when it holds none.
std::string mpc_state_with_xml(const std::string& state, const std::string& xml);

// A parameter of an insert that keeps its values as a list rather than XML (the stock app's Knob FX effects, such as
// "LP Filter": its name's length as 8 bytes, the name, the value as a float, each in turn). False when it has none.
bool mpc_state_float(const std::string& state, const std::string& name, float& value);

// The stock app's Flex Beat (Shift + Pad FX) as its insert "Flex Beat Player" keeps it (sample-purist
// reference/session-1/FINDINGS.md, "Flex Beat"): parameters Dry/Wet (K3's Mix, a float of the percentage), Pad (the pad
// picked last: n / 16; 0.03125 once a One Shot has played; 0.01 in a project where none was ever picked) and Quantize
// (1.0 or 0.0), and every slot's play_mode (K1: 0 One Shot, 2 Loop).
struct FlexBeatState {
    bool found = false;
    double mix = 1, pad = 0.01;
    bool quantize = true, loop = false;
};
FlexBeatState read_flex_beat_state(const std::string& state);
// The state with what changed written in: the mix (0-100), Quantize, One Shot or Loop, and `pad` the pad picked last
// (1-16; 0 leaves the file's). "" when the state is not one.
std::string write_flex_beat_state(const std::string& state, unsigned mix, bool quantize, bool loop, unsigned pad);
// The Pad value the stock app writes for pad `pad` (1-16) picked last: n / 16, but 0.03125 once a One Shot shape has
// played its bar (a pad 2-16 in One Shot).
double flex_beat_pad_value(unsigned pad, bool loop);

// The stock app's Compressor (Shift + Pad 5) as its insert "Color Compressor" keeps it: after "ACVS" and the name, a
// version (1) and a count (6) at bytes 72 and 76, then Attack, Release, Amount, In Boost, Color and Bypass as floats
// 0..1. False when the state is not one.
bool read_color_compressor_state(const std::string& state, std::array<float, 6>& values);
// The state with the six values written in, every other byte as it was; "" when the state is not one.
std::string write_color_compressor_state(const std::string& state, const std::array<float, 6>& values);

// The stock app's Pad FX as its insert "Trigger FX" keeps them: for each of its sixteen effects (in the pads' order:
// Half Speed, Chorus, Flanger, Phaser, Comb Filter, LP Filter, HP Filter, BP Filter, Ring Mod, LoFi, Color,
// Granulator, Beat Repeat, Rev Stepper, Delay, Reverb) parameters "<name> 1" to "<name> 3" (K1-K3, 0..1) and
// "<name> Latch". Effects the state does not hold keep their values; false when it holds none.
const char* trigger_fx_name(unsigned pad);
struct TriggerFxState {
    std::array<std::array<float, 3>, 16> values {};
    std::array<bool, 16> found {};
};
bool read_trigger_fx_state(const std::string& state, TriggerFxState& out);
// The state with each found effect's K1-K3 written (as JUCE writes a float as a double); "" when it is not one.
std::string write_trigger_fx_state(const std::string& state, const std::array<std::array<float, 3>, 16>& values);

} // namespace melodee
