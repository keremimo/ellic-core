// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

// The stock MPC Sample 1.4.0.8 app's card VST2 effects (Custom Plug-In Support), for sample-purist's Purist (its
// docs/PLAN.md, phase 9; reference/session-1/FINDINGS.md, "VST2 effects"): the folders of the card's top-level
// "VST2 Plugins" folder, each described by its plugin.json, listed at the end of Knob FX's list in name order, with
// the plug-in's parameters on K1-K3 and Shift + K1-K3 as plugin.json's "knobs" and "shiftKnobs" put them (parameters
// 0-2 and 3-5 when it gives neither). An .xpj keeps the effect as the insert's plug-in description and its state as
// JUCE writes a VST2 plug-in's (an fxb bank, written here too). Plain data: no JUCE. Melodee does not use it.
namespace melodee {

struct StockVst2 {
    std::string folder;     // its folder in "VST2 Plugins"
    std::string path;       // the plug-in's library, the card's full path
    std::string name, short_name, maker, version;
    int64_t uid = 0;        // plugin.json's "uid" as a number (a four-character code read as big-endian)
    int inputs = 0, outputs = 2;
    // Parameter index on K1-K3 then Shift + K1-K3 (-1 none), and each knob's label ("" the stock app's "Param n").
    std::array<int, 6> param {0, 1, 2, 3, 4, 5};
    std::array<std::string, 6> label {};
};

// The card's VST2 effects as the stock app lists them, read once per card top: the first call with a card reads its
// "VST2 Plugins" folder, later calls give that list (the stock app reads it as it starts). Any thread; the list is never
// changed once read. "" no card: what was read before, else none.
const std::vector<StockVst2>& stock_vst2_scan(const std::string& card_top);
const std::vector<StockVst2>& stock_vst2_list(); // the list read (none before a scan)

// One folder's plugin.json read as the stock app reads it (`folder` its full path). False when it is not a usable
// effect: no plugin.json, not JSON, an instrument, no library for this build (file64, else file).
bool read_stock_vst2(const std::string& folder, StockVst2& out);
// A list read from folders (each one's full path), sorted and deduplicated as stock_vst2_scan() lists them.
std::vector<StockVst2> stock_vst2_listed(const std::vector<std::string>& folders);

// The list entry whose library is `path`: the same path, or the same folder and file in another card's "VST2
// Plugins" (a project saved with another card). -1 none.
int stock_vst2_find(const std::string& path);

// The knob's label as the stock app shows it: its plugin.json label, else "Param n" (n the parameter's index + 1),
// "-" for none.
std::string stock_vst2_label(const StockVst2& fx, unsigned k);

// JUCE's VST2 state (an fxb, big-endian): `values` gets the parameters of program `program` of an "FxBk" bank, or of
// an "FxCk" program; false for a chunk ("FBCh", "FPCh") or not an fxb.
bool read_vst2_fxb_values(const std::vector<uint8_t>& fxb, int program, std::vector<float>& values);

} // namespace melodee
