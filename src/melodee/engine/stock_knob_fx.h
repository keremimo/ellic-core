// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/effect_info.h"
#include <array>
#include <cstdint>
#include <string>

// The stock MPC Sample 1.4.0.8 app's Knob FX list, for sample-purist's Purist (its docs/PLAN.md, phase 7;
// reference/session-1/FINDINGS.md, "Knob FX"): the 28 effects in its list order, how an .xpj keeps each as the insert
// of the drum track's submix (the plug-in's description and its state as the stock app writes it when the effect is
// picked), the parameters K1-K3 and Shift + K1-K3 turn, their labels and value text as its screen shows them, and
// the Melodee effect Purist plays in each one's place. Read from the stock app's screens and files (stock run kf).
// Melodee does not use it.
namespace melodee {

constexpr unsigned stock_knob_fx_count = 28;
constexpr unsigned stock_knob_fx_lp = 9;      // "LP Filter": every stock project's insert, at Freq 1 and Res 0
constexpr unsigned stock_knob_values = 24;    // parameters an effect's state holds, at most

// The card's VST2 effects (shell/stock_vst2.h; phase 9) follow the 28 in the list: entry stock_knob_fx_count + n is
// stock_vst2_list()'s n. The functions below take them too: their knobs as their plugin.json puts them, no value text
// (the plug-in's own, which only it gives), no state (the plug-in keeps its own), no Melodee stand-in.
unsigned stock_knob_list_count(); // the 28 and the card's VST2 effects
inline bool stock_knob_is_vst2(unsigned fx) { return fx >= stock_knob_fx_count; }

// The icon a list row has: delays and reverbs, filters, dynamics, drives, modulation, emulators; a card VST2 effect's.
enum class StockKnobIcon : uint8_t { Space, Filter, Dynamics, Drive, Motion, Emulator, Plug };

struct StockKnobFx {
    const char* name;       // in the list
    const char* short_name; // at the top left of the list
    StockKnobIcon icon;
    const char* plugin;     // the insert's description: name and descriptiveName
    const char* identifier; // fileOrIdentifier
    const char* maker;      // manufacturerName
    int64_t uid;
    const char* state;      // the state the stock app writes when the effect is picked (its defaults)
    uint8_t count;          // parameters in it
    // Its Melodee stand-in (not the stock app's sound; the filters excepted): the kind, Melodee's six parameters made
    // from the stock knobs (stock_knob_melodee()).
    EffectKind melodee;
};
const StockKnobFx& stock_knob_fx(unsigned index); // a VST2 effect: a blank entry (its own are stock_vst2_list()'s)
// The list entry an insert is: its plug-in's name (the description's), and where three entries share one (AIR Reverb's
// Small, Medium and Large), the one whose defaults its state's values not on a knob match. -1: none.
int stock_knob_fx_index(const std::string& plugin, const std::string& state);

// A knob's parameter (k 0-2 K1-K3, 3-5 Shift + K1-K3): its index in the state's values (-1: the knob has none).
int stock_knob_param(unsigned fx, unsigned k);
// The card's label ("-" where the knob has none) and the value as the screen shows it ("1/16D", "2.11 kHz", "50 %").
std::string stock_knob_label(unsigned fx, unsigned k);
std::string stock_knob_text(unsigned fx, unsigned k, float value);
// How far the card's bar is filled at `value`: the value, or for a list its choice's place (Amp Sim's 0.25 of 11
// choices: 1x12", the third of ten steps).
float stock_knob_fill(unsigned fx, unsigned k, float value);
// The value a knob's CC sets: CC / 127 in hundredths; a list's choice / (choices - 1).
float stock_knob_from_cc(unsigned fx, unsigned k, int cc);

// The values of the effect's state (defaults: its picked state's), and the state with `values` written in.
bool read_stock_knob_state(unsigned fx, const std::string& state, std::array<float, stock_knob_values>& values);
std::array<float, stock_knob_values> stock_knob_defaults(unsigned fx);
std::string write_stock_knob_state(unsigned fx, const std::string& state, const std::array<float, stock_knob_values>& values);

// Melodee's six parameters for the effect's stand-in at the stock values.
std::array<int16_t, 6> stock_knob_melodee(unsigned fx, const std::array<float, stock_knob_values>& values);
// The filters (HP, LP and BP Filter) the stock app plays with its pad filter's code (engine/stock_pad.h, its
// one-channel functions): the kind's file type, 0 for the others; and the pad filter's cutoff 0..1 for Freq, from the
// frequency its screen shows (HP 10 x 2000^Freq Hz, LP 22 x (20000 / 22)^Freq Hz). BP Filter is an AIR Filter in the
// stock app, not its pad filter: Purist plays Band 4 at its frequency and Q in its place.
int stock_knob_filter_type(unsigned fx);
float stock_knob_cutoff(unsigned fx, float freq);
float stock_knob_res(unsigned fx, float res); // its Res as the pad filter's (BP Filter's Q)

} // namespace melodee
