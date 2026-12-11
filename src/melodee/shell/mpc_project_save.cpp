// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/shell/mpc_project_save.h"
#include "melodee/shell/mpc_effect_state.h"
#include "melodee/shell/xpj_upgrade.h"
#include "melodee/engine/sampler.h"
#include "melodee/engine/stock_knob_fx.h"
#include "melodee/shell/stock_vst2.h"
#include "melodee/model/scales.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace melodee {

namespace {

using xpj::Value;

constexpr unsigned mpc_ticks = 960 / ticks_per_quarter; // the MPC's pulses a Melodee tick
constexpr int note_event = 3;                            // an event's "type"

// A note as the MPC Sample 1.4 writes one; its time, note, velocity, length, probability and Sample Slice are set.
constexpr const char* note_template =
    "{\"version\": 2, \"time\": 0, \"type\": 3, \"channel\": 0, \"selected\": false, \"muted\": false, \"invented\": false, "
    "\"note\": {\"version\": 1, \"note\": 36, \"velocity\": 1.0, \"length\": 240, \"probability\": 100, \"ratchet\": 1, "
    "\"articulation\": 197, \"modifierValue0\": 0.5, \"modifierActiveState0\": false, \"modifierValue1\": 0.5, "
    "\"modifierActiveState1\": false, \"modifierValue2\": 0.0, \"modifierActiveState2\": false, \"modifierValue3\": 0.0, "
    "\"modifierActiveState3\": false, \"modifierValue4\": 0.0, \"modifierActiveState4\": false, \"modifierValue5\": 0.5, "
    "\"modifierActiveState5\": false, \"modifierValue6\": 1.0, \"modifierActiveState6\": false, \"modifierValue7\": 0.0, "
    "\"modifierActiveState7\": false, \"modifierValue8\": 0.0, \"modifierActiveState8\": false, \"modifierValue9\": 0.0, "
    "\"modifierActiveState9\": false, \"modifierValue10\": 0.0, \"modifierActiveState10\": false, \"modifierValue11\": 0.0, "
    "\"modifierActiveState11\": false, \"modifierValue12\": 0.0, \"modifierActiveState12\": false, \"modifierValue13\": 0.0, "
    "\"modifierActiveState13\": false, \"modifierValue14\": 0.0, \"modifierActiveState14\": false, \"modifierValue15\": 0.0, "
    "\"modifierActiveState15\": false, \"EnumCerealisationWrapper(selectedModifierType)\": \"Tuning (coarse)\"}}";

// A sequence and a clip as the MPC Sample 1.4 makes them (its "Sequence 05" with the events left out); key, name,
// tempo, lengths, time signature and one clip a track are set.
constexpr const char* sequence_template =
    "{\"key\": 0, \"value\": {\"version\": 5, \"name\": \"Sequence 01\", \"bpm\": 120.0, \"lengthBars\": 1, \"loopStartBar\": 0, "
    "\"loopEndBar\": 1, \"loop\": true, \"tempoEnable\": true, \"transposition\": 0, \"smpteStart\": {\"hours\": 0, \"mins\": 0, "
    "\"secs\": 0, \"frames\": 0, \"subframes\": 0}, \"timeSignatureTrack\": {\"timeSignatures\": [{\"beatsPerBar\": 4, "
    "\"beatLength\": 960, \"barStart\": 0}]}, \"trackClipMaps\": [[]], \"seqEventList\": {\"length\": 9223372036854775807, "
    "\"events\": [], \"version\": 2, \"quantisation\": {\"version\": 1, \"pulses\": 0, \"swing\": 0.0, \"strength\": 0.0}, "
    "\"numFilterTypes\": 30}, \"locators\": {\"version\": 1, \"positions\": [{\"bar\": -1, \"beat\": -1, \"pulse\": -1}, "
    "{\"bar\": -1, \"beat\": -1, \"pulse\": -1}, {\"bar\": -1, \"beat\": -1, \"pulse\": -1}, {\"bar\": -1, \"beat\": -1, \"pulse\": -1}, "
    "{\"bar\": -1, \"beat\": -1, \"pulse\": -1}, {\"bar\": -1, \"beat\": -1, \"pulse\": -1}], \"names\": [\"\", \"\", \"\", \"\", \"\", \"\"], "
    "\"colours\": [0, 0, 0, 0, 0, 0]}, \"lengthPulses\": 3840, \"loopStartPulses\": 0, \"loopEndPulses\": 3840, "
    "\"autoSelectTrackIndex\": -1}}";
constexpr const char* clip_template =
    "{\"key\": \"\", \"value\": {\"version\": 4, \"launchQuantisation\": 1, \"startPulses\": 0, \"endPulses\": 3840, "
    "\"loopStartPulses\": 0, \"loopEndPulses\": 3840, \"loop\": true, \"legato\": true, \"launch\": 0, \"name\": \"\", \"colour\": 0, "
    "\"eventList\": {\"length\": 9223372036854775807, \"events\": [], \"version\": 2, \"quantisation\": {\"version\": 1, "
    "\"pulses\": 0, \"swing\": 0.0, \"strength\": 0.0}, \"numFilterTypes\": 30}, \"midiBankAndProgramNumber\": "
    "{\"midiBankEnable\": false, \"midiBankMsb\": 0, \"midiBankLsb\": 0, \"midiProgramNumberEnable\": false, \"midiProgramNumber\": 0}, "
    "\"perClipParameterValues\": {\"perClipParameterValues\": [{\"key\": {\"parameter\": 256, \"instrumentIndex\": 256}, \"value\": 0.0}, "
    "{\"key\": {\"parameter\": 256, \"instrumentIndex\": 257}, \"value\": 0.0}]}, \"timeSignatureList\": {\"timeSignatures\": "
    "[{\"beatsPerBar\": 4, \"beatLength\": 960, \"barStart\": 0}]}, \"midiBankAndProgramNumber\": {\"midiBankEnable\": false, "
    "\"midiBankMsb\": 0, \"midiBankLsb\": 0, \"midiProgramNumberEnable\": false, \"midiProgramNumber\": 0}}}"; // that block twice, as every stock clip has it
// A sample in the project's list, as the MPC writes one.
constexpr const char* sample_template =
    "{\"version\": 1, \"name\": \"\", \"path\": \"\", \"loadImpl\": 1, \"metadata\": {\"tempo\": 120.0, \"rootNote\": 60, "
    "\"tune\": 0.0, \"key\": \"C Major\"}}";

Value parsed(const char* text) {
    xpj::Document d;
    xpj::parse(text, d);
    return d.root;
}

// Melodee's 0..127 level (100 is 0 dB) as an MPC Volume: the inverse of mpc_level() (engine/keygroup.cpp).
double volume_of(unsigned level) { return volume_of_level(level); }

// The pad's filter as the stock MPC Sample 1.4.0.8 writes its eight types (Filter page K3: Off 0, Classic 29, LPF2 2,
// LPF4 3, HPF2 7, HPF4 8, BPF2 11, BPF4 12), each of a kind mpc_filter() reads.
int filter_code(PadFilter f) {
    switch (f) {
    case PadFilter::Classic: return 29;
    case PadFilter::Lpf2: return 2;
    case PadFilter::Lpf4: return 3;
    case PadFilter::Hpf2: return 7;
    case PadFilter::Hpf4: return 8;
    case PadFilter::Bpf2: return 11;
    case PadFilter::Bpf4: return 12;
    default: return 0;
    }
}

Value* at(Value* v, std::initializer_list<const char*> keys) {
    for (const char* key : keys) v = v ? v->find(key) : nullptr;
    return v;
}
Value* at_key(Value* v, const char* key) { return v ? v->find(key) : nullptr; }

// A number set as the file holds it there: whole where it was whole.
void put(Value* v, double value) {
    if (!v) return;
    if (v->is_number() && v->text.find_first_of(".eE") == std::string::npos) v->set_integer(std::llround(value));
    else v->set_number(value);
}
// A fraction the stock app keeps in a float (a pad's or a mixer's level and pan, envelopes, filter, velocity sense, a
// sample's tempo): written as the float's value, as the stock app writes it (filterCutoff 48 % as 0.47999998927116396).
// Every number with a point in the local 1.4.0.8 files is a float's value; bpm and masterTempo had no fraction there.
void put_float(Value* v, double value) { put(v, mpc_float(value)); }
void put_flag(Value* v, bool on) {
    if (v) v->set_bool(on);
}

// The pad's fields that the file holds, written where they changed; true when the pad differs in any other way.
// `sample_end`: the sample's last frame in the file's frames, for an end at the sample's end (0 in the model); 0 unknown.
bool save_pad(Value& instrument, Value* layer, const MpcProjectMap::Pad& m, const PadSound& b, const PadSound& a, uint32_t sample_end) {
    bool left_out = false;
    Value* synth = instrument.find("synthSection");
    Value* amp = at(synth, {"ampEnvelope"});
    Value* filter = at(synth, {"filterData", "value0"});
    Value* fenv = at(synth, {"filterEnvelope"});
    Value* slice = at(layer, {"sliceInfo"});
    auto frames = [&](uint32_t f) { return double(f) / (m.to_model > 0 ? m.to_model : 1); };
    if (!m.layered && layer) {
        if (a.start != b.start) put(at(slice, {"Start"}), frames(a.start));
        // The stock app writes a whole sample's End as its last frame (its length less one), never 0.
        if (a.end != b.end) {
            if (a.end) put(at(slice, {"End"}), frames(a.end));
            else if (sample_end) put(at(slice, {"End"}), sample_end);
            else left_out = true;
        }
        if (a.loop_start != b.loop_start) put(at(slice, {"LoopStart"}), frames(a.loop_start));
        // Under Loop Lock the stock app sets LoopStart to a Start it moves (1.4.0.8: 66 -> 3175 with Start 0 -> 3175);
        // an untouched pad keeps the LoopStart its file has.
        if (a.loop_lock && a.start != b.start) put(at(slice, {"LoopStart"}), frames(a.start));
        // A layer whose Start or loop point is past 0 holds its loop crossfade at 0 in the stock app (xpj_upgrade.h
        // stock_crossfades; 1.4.0.8 wrote A01's Start moved to 151 with 0 where its load had made -1).
        if (a.start != b.start || a.loop_start != b.loop_start) {
            const Value* start = at(slice, {"Start"});
            const Value* loop = at(slice, {"LoopStart"});
            Value* fade = at(slice, {"LoopCrossfadeLength"});
            if (fade && fade->integer() == -1 && ((start && start->integer()) || (loop && loop->integer()))) fade->set_integer(0);
        }
        if (a.reverse != b.reverse) put(layer->find("direction"), a.reverse ? 1 : 0);
    }
    // The stock app's chop type of the pad, its threshold and the last Regions count (chopProperties).
    if (a.stock_chop != PadSound::no_stock_chop
        && (a.stock_chop != b.stock_chop || a.stock_threshold != b.stock_threshold || a.stock_regions != b.stock_regions)) {
        Value* chop = instrument.find("chopProperties");
        put(at_key(chop, "chopMode"), a.stock_chop);
        put(at_key(chop, "chopThreshold"), a.stock_threshold);
        put(at_key(chop, "chopRegions"), a.stock_regions);
    }
    // Semi and Fine Tune: the stock app 1.4.0.8 writes them in the sounding layer, its coarseTune, fineTune and pitch
    // (their sum in floats: coarseTune -1 with fineTune 90 is -0.10000002384185791), the instrument's left as they were.
    // A pad of more than one layer keeps them in the instrument.
    if (a.pitch != b.pitch || a.fine != b.fine) {
        auto whole = [](const Value* v) { return v ? int(v->integer()) : 0; };
        if (layer && !m.layered) {
            const int coarse = a.pitch - whole(instrument.find("coarseTune")), fine = a.fine - whole(instrument.find("fineTune"));
            if (a.pitch != b.pitch) put(layer->find("coarseTune"), coarse);
            if (a.fine != b.fine) put(layer->find("fineTune"), fine);
            put(layer->find("pitch"), double(float(coarse) + float(fine) / 100.0f));
        } else {
            if (a.pitch != b.pitch) put(instrument.find("coarseTune"), a.pitch);
            if (a.fine != b.fine) put(instrument.find("fineTune"), a.fine);
        }
    }
    // A Sample mode value as the stock app writes its step (model/sampler.h stock_fraction), Melodee's where it has none.
    auto value = [&](StockValue k, Value* to) {
        if (stock_fraction(a, k) != stock_fraction(b, k)) put_float(to, stock_fraction(a, k));
    };
    value(StockValue::Volume, at(&instrument, {"mixable", "volume"}));
    if (a.pan != b.pan) put_float(at(&instrument, {"mixable", "pan"}), 0.5 + a.pan / 100.0);
    if (a.play != b.play || a.loop != b.loop) {
        const bool gate = a.play == PadPlay::Gate;
        // Note On and Loop are two toggles in 1.4.0.8: triggerMode 2 while Note On is on, else 3 with Loop, else 0, and
        // the layer's loopMode with Loop (a loop pad given Note On: 2 with loopMode 1). The envelope's OneShot stays on
        // in 1.4; a file from before 1.4 kept Note On as OneShot off, put back on here once Note On is off, so the pad
        // does not read as Note On again.
        put(instrument.find("triggerMode"), gate ? 2 : a.loop ? 3 : 0);
        if (Value* one_shot = at(amp, {"OneShot", "value0"}); !gate && one_shot && !one_shot->boolean(true)) one_shot->set_bool(true);
        if (layer && !m.layered) {
            const Value* overrides = layer->find("layerLoopModeOverridesSliceLoopMode");
            put(overrides && !overrides->boolean(true) ? at(slice, {"LoopMode"}) : layer->find("loopMode"), a.loop ? 1 : 0);
        }
    }
    if (a.group != b.group) put(instrument.find("whichMuteGroup"), a.group);
    if (a.mono != b.mono) put_flag(instrument.find("monophonic"), a.mono);
    if (a.loop_lock != b.loop_lock) put_flag(instrument.find("loopLock"), a.loop_lock);
    value(StockValue::Attack, at(amp, {"Attack", "value0"}));
    value(StockValue::Decay, at(amp, {"Decay", "value0"}));
    if (a.sustain != b.sustain) put_float(at(amp, {"Sustain", "value0"}), a.sustain / 100.0);
    value(StockValue::Release, at(amp, {"Release", "value0"}));
    if (a.decay_from_start != b.decay_from_start) put_flag(at(amp, {"DecayFromEnd", "value0"}), !a.decay_from_start);
    value(StockValue::VelSense, at(synth, {"velocitySensitivity"}));
    if (a.filter != b.filter) put(at(filter, {"filterType"}), filter_code(a.filter));
    if (a.stock_direct != b.stock_direct) put(at(&instrument, {"mixable", "audioRoute", "destination"}), a.stock_direct ? 2 : 1);
    value(StockValue::Cutoff, at(filter, {"filterCutoff"}));
    value(StockValue::Resonance, at(filter, {"filterResonance"}));
    value(StockValue::FAmount, at(filter, {"filterEnvelopeAmount"}));
    value(StockValue::FAttack, at(fenv, {"Attack", "value0"}));
    value(StockValue::FDecay, at(fenv, {"Decay", "value0"}));
    if (a.filter_sustain != b.filter_sustain) put_float(at(fenv, {"Sustain", "value0"}), a.filter_sustain / 100.0);
    value(StockValue::FRelease, at(fenv, {"Release", "value0"}));
    if (a.warp != b.warp) {
        put_flag(instrument.find("warpEnable"), a.warp != warp_off);
        put_flag(instrument.find("bpmLock"), a.warp == warp_seq);
        if (a.warp >= warp_min) put(instrument.find("stretchPercentage"), a.warp);
    }
    if (a.own_tempo != b.own_tempo && a.own_tempo) put_float(instrument.find("tempo"), a.own_tempo / 10.0);
    // Offset: the layer's, -trunc(percent x 99.99); Pad Link: the pad's bank x 16 + the pad of that bank, 0 none.
    if (a.offset != b.offset) {
        Value* offset = layer && !m.layered ? layer->find("offset") : nullptr;
        if (offset) put(offset, mpc_offset_value(a.offset));
        else left_out = true;
    }
    if (a.link != b.link) {
        Value* link = at(&instrument, {"simultPlayTargets", "value0"});
        if (link && m.instrument >= 0) put(link, mpc_link_value(unsigned(m.instrument), a.link));
        else left_out = true;
    }
    // What else a pad holds and the file does not take from here.
    return left_out || a.sample != b.sample || a.gain != b.gain || a.beats != b.beats || a.low_velocity != b.low_velocity
        || a.high_velocity != b.high_velocity;
}

bool same_pad(const PadSound& a, const PadSound& b) {
    return a.sample == b.sample && a.start == b.start && a.end == b.end && a.pitch == b.pitch && a.fine == b.fine && a.level == b.level
        && a.pan == b.pan && a.play == b.play && a.reverse == b.reverse && a.group == b.group && a.attack == b.attack && a.decay == b.decay
        && a.sustain == b.sustain && a.release == b.release && a.own_tempo == b.own_tempo && a.loop == b.loop && a.loop_lock == b.loop_lock
        && a.loop_start == b.loop_start && a.mono == b.mono && a.link == b.link && a.offset == b.offset && a.velocity_sense == b.velocity_sense
        && a.decay_from_start == b.decay_from_start && a.filter == b.filter && a.cutoff == b.cutoff && a.resonance == b.resonance
        && a.filter_attack == b.filter_attack && a.filter_decay == b.filter_decay && a.filter_sustain == b.filter_sustain
        && a.filter_release == b.filter_release && a.filter_amount == b.filter_amount && a.warp == b.warp && a.beats == b.beats
        && a.gain == b.gain && a.low_velocity == b.low_velocity && a.high_velocity == b.high_velocity && a.steps == b.steps && a.step_parts == b.step_parts
        && a.stock_chop == b.stock_chop && a.stock_threshold == b.stock_threshold && a.stock_regions == b.stock_regions
        && a.stock_direct == b.stock_direct; // a pad through Knob FX's insert or past it (audioRoute.destination)
}

// The note events the importer read from a clip (mpc_project.cpp read_notes()): unmuted notes of a mapped pad inside
// the pattern's old length. Those are replaced; every other event stays.
bool read_by_import(const Value& event, const std::array<int16_t, MpcProjectMap::pads>& pad_of_note, uint32_t old_length) {
    const Value* type = event.find("type");
    if (!type || type->integer() != note_event) return false;
    const Value* muted = event.find("muted");
    if (muted && muted->boolean()) return false;
    const Value* note = at(const_cast<Value*>(&event), {"note", "note"});
    const int64_t key = note ? note->integer(-1) : -1;
    if (key < 0 || key > 127 || pad_of_note[size_t(key)] < 0) return false;
    const Value* time = event.find("time");
    const uint32_t tick = uint32_t(std::lround((time ? time->number() : 0) / mpc_ticks));
    return tick < old_length;
}

Value* clip_of(Value& sequence, const std::string& name) {
    Value* maps = sequence.find("trackClipMaps");
    if (!maps) return nullptr;
    for (auto& map : maps->items)
        for (auto& clip : map.items) {
            const Value* key = clip.find("key");
            if (key && key->is_string() && key->text == name) return clip.find("value");
        }
    return nullptr;
}

// A pattern's notes written into its clip. False when a note has no place there (a pad with no note, a step lock).
bool save_notes(Value& clip, const MpcProjectMap::Track& m, const Pattern& before, const Pattern& after, bool slices_relative) {
    Value* events = at(&clip, {"eventList", "events"});
    if (!events || !events->is_array()) return false;
    std::array<int16_t, MpcProjectMap::pads> pad_of_note;
    pad_of_note.fill(-1);
    for (int pad = int(MpcProjectMap::pads) - 1; pad >= 0; --pad)
        if (m.note[size_t(pad)] >= 0 && m.note[size_t(pad)] < 128) pad_of_note[size_t(m.note[size_t(pad)])] = int16_t(pad);
    std::vector<Value> kept;
    for (auto& event : events->items)
        if (!read_by_import(event, pad_of_note, before.length)) kept.push_back(std::move(event));
    xpj::Document shape;
    xpj::parse(note_template, shape);
    bool all = true;
    for (const Event& e : after.events) {
        const int pad = int(e.key) - int(sampler_first_note);
        const int key = pad >= 0 && pad < int(MpcProjectMap::pads) ? m.note[size_t(pad)] : -1;
        if (key < 0) { all = false; continue; }
        const bool stock_cutoff = e.cutoff > stock_level_cutoff_base; // the stock app's 16 Levels Filter (model/scales.h)
        if (e.ratchet > 1 || e.condition != trig_always || (e.cutoff && !stock_cutoff) || e.sample || (e.flags & ~step_tuned)) all = false; // kept as a plain note
        Value v = shape.root;
        put(v.find("time"), double(e.tick) * mpc_ticks);
        Value* note = v.find("note");
        put(note->find("note"), key);
        note->find("velocity")->set_number(mpc_float(e.velocity / 127.0)); // a float, as the stock app writes it
        put(note->find("length"), double(e.length) * mpc_ticks);
        put(note->find("probability"), e.chance);
        if (e.slice && e.slice != slice_random && !slices_relative) {
            note->find("modifierValue15")->set_number(mpc_float((e.slice - 1) / 127.0));
            note->find("modifierActiveState15")->set_bool(true);
        }
        if (e.pitch || (e.flags & step_tuned)) { // 16 Levels Tune's: Tuning (coarse), 0.5 + semitones / 240
            note->find("modifierValue0")->set_number(mpc_tune_modifier(e.pitch));
            note->find("modifierActiveState0")->set_bool(true);
        }
        if (stock_cutoff) { // 16 Levels Filter's: Cutoff, pad n at (8n - 1) / 127, as the stock app records it
            note->find("modifierValue2")->set_number(mpc_float(stock_cutoff_modifier(unsigned(e.cutoff - stock_level_cutoff_base - 1))));
            note->find("modifierActiveState2")->set_bool(true);
            note->find("EnumCerealisationWrapper(selectedModifierType)")->set_string("Cutoff");
        }
        kept.push_back(std::move(v));
    }
    std::stable_sort(kept.begin(), kept.end(), [](const Value& a, const Value& b) {
        const Value* ta = a.find("time");
        const Value* tb = b.find("time");
        return (ta ? ta->number() : 0) < (tb ? tb->number() : 0);
    });
    events->items = std::move(kept);
    return all;
}

std::string lower(std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool is_wav(const std::string& path) { return path.size() >= 4 && lower(path.substr(path.size() - 4)) == ".wav"; }
// Two sample file names for the same file: the stock app lists "x.wav" for a layer's "x.WAV".
bool same_file(const std::string& a, const std::string& b) { return lower(a) == lower(b); }

// Each drum layer of each track's program, in the file's order.
template <class V, class Fn> void each_layer(V& data, Fn fn) {
    auto* tracks = data.find("tracks");
    if (!tracks || !tracks->is_array()) return;
    for (auto& track : tracks->items) {
        auto* program = track.find("program");
        auto* drum = program ? program->find("drum") : nullptr;
        auto* instruments = drum ? drum->find("instruments") : nullptr;
        if (!instruments || !instruments->is_array()) continue;
        for (auto& instrument : instruments->items)
            if (auto* layers = instrument.find("layersv"); layers && layers->is_array())
                for (auto& layer : layers->items) fn(layer);
    }
}
// The project's samples list and each track program's: an entry for `file` in each, or none in any.
template <class Fn> void each_list(Value& data, Fn fn) {
    if (Value* list = data.find("samples"); list && list->is_array()) fn(*list);
    if (Value* tracks = data.find("tracks"); tracks && tracks->is_array())
        for (auto& track : tracks->items)
            if (Value* list = at(&track, {"program", "samples"}); list && list->is_array()) fn(*list);
}
bool lists(const Value& list, const std::string& file) {
    return std::any_of(list.items.begin(), list.items.end(), [&](const Value& entry) {
        const Value* p = entry.find("path");
        return p && p->is_string() && same_file(p->text, file);
    });
}
void unlist(Value& data, const std::string& file) {
    each_list(data, [&](Value& list) {
        list.items.erase(std::remove_if(list.items.begin(), list.items.end(), [&](const Value& entry) {
            const Value* p = entry.find("path");
            return p && p->is_string() && same_file(p->text, file);
        }), list.items.end());
    });
}
bool in_use(Value& data, const std::string& file) {
    bool used = false;
    each_layer(data, [&](Value& layer) {
        const Value* f = layer.find("sampleFile");
        used = used || (f && f->is_string() && !f->text.empty() && same_file(f->text, file));
    });
    return used;
}

// A WAV file put on pad `n`: its layer (the pad's sounding one, else the first) names it, its slice is the pad's
// region, the project's and the program's samples lists have it, as the stock app writes them: the name is
// `sample_name`'s (else the file's own), the file in the project is the name + ".wav". The file the layer named
// before goes into `replaced`. False when it cannot be (not a WAV file, no such pad).
bool put_sample(Value& data, Value* program, Value* instruments, unsigned n, MpcProjectMap::Pad& pm, const Project& after,
                const PadSound& pad, const std::function<uint32_t(const std::string&)>& frames,
                const std::function<std::string(const std::string&)>& sample_name, std::vector<std::string>& replaced, MpcSave& report,
                const std::function<double(const std::string&)>& seconds) {
    if (pad.sample >= sample_slots) return false;
    const std::string path = after.samples[pad.sample].path;
    if (path.empty() || !is_wav(path) || !instruments || n >= instruments->items.size()) return false;
    Value& instrument = instruments->items[n];
    Value* layers = instrument.find("layersv");
    if (!layers || layers->items.empty()) return false;
    const unsigned at = pm.layer >= 0 && size_t(pm.layer) < layers->items.size() ? unsigned(pm.layer) : 0;
    Value& layer = layers->items[at];
    std::string stem = sample_name ? sample_name(path) : std::string();
    if (stem.empty()) stem = std::filesystem::path(path).stem().string();
    const std::string name = stem + ".wav";
    if (const Value* was = layer.find("sampleFile"); was && was->is_string() && !was->text.empty() && !same_file(was->text, name))
        replaced.push_back(was->text);
    if (Value* v = layer.find("sampleName")) v->set_string(stem);
    if (Value* v = layer.find("sampleFile")) v->set_string(name);
    put_flag(layer.find("active"), true);
    Value* slice = layer.find("sliceInfo");
    put(at_key(slice, "Start"), pad.start);
    const uint32_t length = pad.end || !frames ? 0 : frames(path); // a whole sample: its last frame, as the stock app writes it
    put(at_key(slice, "End"), pad.end ? double(pad.end) : length ? double(length - 1) : 0.0);
    put(at_key(slice, "LoopStart"), pad.loop_point()); // under Loop Lock the Start, as the stock app writes a pad's new sample
    // A sample loaded from outside the project (not a file of a "<name>_[ProjectData]" folder, as an edit's new file
    // is): its layer's loop crossfade as the stock app holds a loaded one (1.4.0.8: -1 from 0, xpj_upgrade.h
    // stock_crossfades); an edit's file keeps the layer's.
    const std::string folder = std::filesystem::path(path).parent_path().filename().string();
    const std::string own = "_[ProjectData]";
    if (Value* fade = at_key(slice, "LoopCrossfadeLength");
        fade && (folder.size() < own.size() || folder.compare(folder.size() - own.size(), own.size(), own) != 0))
        fade->set_integer(pad.start == 0 && pad.loop_point() == 0 ? -1 : 0);
    // loadImpl: 1 for a sample longer than 2.0 s, which the stock app streams from the card (all 127 of its own temp
    // project's samples by their WAV files' lengths), else 0.
    const double duration = seconds ? seconds(path) : frames ? frames(path) / 44100.0 : 3;
    auto add = [&](Value* list) {
        if (!list || !list->is_array() || lists(*list, name)) return;
        Value entry = parsed(sample_template);
        entry.find("name")->set_string(stem);
        entry.find("path")->set_string(name);
        entry.find("loadImpl")->set_integer(duration > 2.0 ? 1 : 0);
        if (pad.own_tempo) entry.find("metadata")->find("tempo")->set_number(mpc_float(pad.own_tempo / 10.0));
        list->items.push_back(std::move(entry));
    };
    add(data.find("samples"));
    add(program ? program->find("samples") : nullptr);
    if (std::none_of(report.copy.begin(), report.copy.end(), [&](const MpcSave::Copy& c) { return same_file(c.name, name); }))
        report.copy.push_back({path, name});
    pm.instrument = int16_t(n);
    pm.layer = int16_t(at);
    pm.to_model = 1;
    pm.layered = false;
    return true;
}

// Pattern `p` as a sequence the way the stock app makes one (1.4.0.8, a sequence's length set on SEQ): key p, "Sequence
// NN" (or `own_name`), at `bpm`, a clip for each of the file's tracks in track-name order, a Drum track's clip named "Drum 001" whatever
// the track is called (the stock app's name for its drum track; a second one's would be "Drum 002", not seen), put at
// the end of data.sequences (save_into_mpc_project lists them in the stock app's order after). False when the file has
// no list for it.
bool add_sequence(Value& data, unsigned p, uint32_t length, const Project& after, double bpm, const std::string& own_name = {}) {
    Value* sequences = data.find("sequences");
    Value* tracks = data.find("tracks");
    if (!sequences || !sequences->is_array() || !tracks) return false;
    Value s = parsed(sequence_template);
    Value* v = s.find("value");
    const double pulses = double(length) * mpc_ticks;
    const unsigned bar = std::max(1u, after.bar_ticks(p) * mpc_ticks); // its pattern's own signature (issue 93)
    const TimeSignature ts = after.time_signature(p);
    put(s.find("key"), p);
    char name[24];
    std::snprintf(name, sizeof(name), "Sequence %02u", p + 1);
    v->find("name")->set_string(own_name.empty() ? std::string(name) : own_name);
    v->find("bpm")->set_number(bpm);
    put(v->find("lengthBars"), std::max(1.0, std::round(pulses / bar)));
    put(v->find("loopEndBar"), std::max(1.0, std::round(pulses / bar)));
    put(v->find("lengthPulses"), pulses);
    put(v->find("loopEndPulses"), pulses);
    auto signature = [&](Value* list) {
        if (!list || list->items.empty()) return;
        put(list->items[0].find("beatsPerBar"), ts.beats);
        put(list->items[0].find("beatLength"), 3840.0 / ts.unit);
    };
    signature(at(v, {"timeSignatureTrack", "timeSignatures"}));
    std::vector<Value> made;
    unsigned drums = 0;
    for (const auto& track : tracks->items) {
        const Value* track_name = track.find("name");
        if (!track_name || !track_name->is_string()) continue;
        Value clip = parsed(clip_template);
        clip.find("key")->set_string(track_name->text);
        Value* c = clip.find("value");
        const Value* type = at(const_cast<Value*>(&track), {"program", "type"});
        const bool drum = type && type->integer() == 0;
        if (drum) std::snprintf(name, sizeof(name), "Drum %03u", ++drums);
        c->find("name")->set_string(drum ? std::string(name) : track_name->text);
        put(c->find("endPulses"), pulses);
        put(c->find("loopEndPulses"), pulses);
        if (drum) { // a Drum track's clip: a sixteenth and half swing, as the MPC makes it
            put(at(c, {"eventList", "quantisation", "pulses"}), 240);
            at(c, {"eventList", "quantisation", "swing"})->set_number(0.5);
        }
        signature(at(c, {"timeSignatureList", "timeSignatures"}));
        made.push_back(std::move(clip));
    }
    std::stable_sort(made.begin(), made.end(), [](const Value& a, const Value& b) { return a.find("key")->text < b.find("key")->text; });
    Value& clips = v->find("trackClipMaps")->items[0];
    for (auto& clip : made) clips.items.push_back(std::move(clip));
    sequences->items.push_back(std::move(s));
    return true;
}

// An event of the stock app's own (an automation one) at `time` pulses: type 0 a tempo change (seqEventList), types 1 and
// 2 the pair its Song export puts in every clip at each step's start (automation notes 256 and 257, parameter 256).
Value automation_event(double time, int type, int note, double value, int parameter) {
    Value e = parsed("{\"version\": 2, \"time\": 0, \"type\": 0, \"channel\": 0, \"selected\": false, \"muted\": false, "
                     "\"invented\": false, \"automation\": {\"note\": 256, \"value\": 0.0, \"parameter\": 256}}");
    put(e.find("time"), time);
    put(e.find("type"), type);
    Value* a = e.find("automation");
    put(a->find("note"), note);
    a->find("value")->set_number(mpc_float(value));
    put(a->find("parameter"), parameter);
    return e;
}

bool is_tempo_event(const Value& event) {
    const Value* type = event.find("type");
    const Value* parameter = at(const_cast<Value*>(&event), {"automation", "parameter"});
    return type && type->integer() == 0 && parameter && parameter->integer() == mpc_tempo_parameter;
}

// The pattern's tempo changes as the sequence's seqEventList tempo events (others kept), in time order.
void put_tempos(Value& sequence, const Pattern& pattern) {
    Value* events = at(&sequence, {"seqEventList", "events"});
    if (!events || !events->is_array()) return;
    std::vector<Value> kept;
    for (auto& e : events->items)
        if (!is_tempo_event(e)) kept.push_back(std::move(e));
    for (const auto& s : pattern.tempos)
        kept.push_back(automation_event(double(s.tick) * mpc_ticks, 0, 256, (s.tempo / 10.0 - 20) / 979.0, mpc_tempo_parameter));
    std::stable_sort(kept.begin(), kept.end(), [](const Value& a, const Value& b) {
        const Value* ta = a.find("time");
        const Value* tb = b.find("time");
        return (ta ? ta->number() : 0) < (tb ? tb->number() : 0);
    });
    events->items = std::move(kept);
}

// A sequence made from the Song: the pair of automation events at each step's start (its tempo changes' ticks) in every
// clip, ahead of the notes there.
void put_step_marks(Value& sequence, const Pattern& pattern) {
    Value* maps = sequence.find("trackClipMaps");
    if (!maps || maps->items.empty()) return;
    for (auto& c : maps->items[0].items) {
        Value* events = at(c.find("value"), {"eventList", "events"});
        if (!events || !events->is_array()) continue;
        std::vector<Value> marks;
        for (const auto& s : pattern.tempos) {
            marks.push_back(automation_event(double(s.tick) * mpc_ticks, 1, 256, 0, 256));
            marks.push_back(automation_event(double(s.tick) * mpc_ticks, 2, 257, 0, 256));
        }
        for (auto& e : events->items) marks.push_back(std::move(e));
        std::stable_sort(marks.begin(), marks.end(), [](const Value& a, const Value& b) {
            const Value* ta = a.find("time");
            const Value* tb = b.find("time");
            return (ta ? ta->number() : 0) < (tb ? tb->number() : 0);
        });
        events->items = std::move(marks);
    }
}

// The first song's name ("(unnamed)" as the stock app writes it).
std::string first_song_name(Value& data) {
    Value* songs = data.find("songs");
    if (!songs || !songs->is_array() || songs->items.empty()) return "(unnamed)";
    const Value* name = songs->items[0].find("name");
    return name && name->is_string() ? name->text : std::string("(unnamed)");
}

// Each pattern's place in data.sequences again, by key (a sequence put in moves the ones after it).
void map_sequences(Value& data, MpcProjectMap& map) {
    map.sequence.fill(-1);
    Value* sequences = data.find("sequences");
    if (!sequences) return;
    for (size_t n = 0; n < sequences->items.size(); ++n) {
        const Value* key = sequences->items[n].find("key");
        if (key && key->integer() >= 0 && key->integer() < int64_t(pattern_count)) map.sequence[size_t(key->integer())] = int16_t(n);
    }
}

// Every insert named `name` (its plugin.description.name) under the mixer's outputs and the tracks' programs.
template <class Fn> void each_insert(Value& data, const char* name, Fn fn) {
    auto in_list = [&](Value* inserts) {
        Value* effects = at(inserts, {"effects"});
        if (!effects || !effects->is_array()) return;
        for (auto& effect : effects->items) {
            Value* plugin = effect.find("plugin");
            const Value* named = at(plugin, {"description", "name"});
            if (named && named->is_string() && named->text == name) fn(*plugin);
        }
    };
    if (Value* outputs = at(&data, {"mixer", "outputs"}); outputs && outputs->is_array())
        for (auto& out : outputs->items) in_list(at(&out, {"mixable", "inserts"}));
    if (Value* tracks = data.find("tracks"); tracks && tracks->is_array())
        for (auto& track : tracks->items) in_list(at(&track, {"program", "mixable", "inserts"}));
}

} // namespace

void save_into_mpc_project(xpj::Document& document, MpcProjectMap& map, const Project& before, const PatternBank& before_patterns,
                           const Project& after, const PatternBank& after_patterns, MpcSave& report,
                           const std::function<uint32_t(const std::string&)>& frames,
                           const std::function<std::string(const std::string&)>& sample_name, double new_sequence_bpm,
                           const std::function<double(const std::string&)>& seconds,
                           const std::array<std::vector<uint8_t>, max_plugins>* plugin_states) {
    Value* data = document.root.find("data");
    Value* tracks = data ? data->find("tracks") : nullptr;
    Value* sequences = data ? data->find("sequences") : nullptr;
    if (!tracks || !tracks->is_array()) return;
    std::vector<std::string> replaced; // sample files layers named before a WAV file was put on their pads
    std::array<bool, pattern_count> tempos_done {}; // a sequence's tempo changes written (by its first kit track's pattern)

    for (unsigned t = 0; t < track_count; ++t) {
        auto& m = map.tracks[t];
        const Track& b = before.tracks[t];
        const Track& a = after.tracks[t];
        if (!m.kit || m.json < 0 || size_t(m.json) >= tracks->items.size()) {
            if (a.engine != b.engine) ++report.left_out; // a track made here: the file has none for it
            continue;
        }
        Value& track = tracks->items[size_t(m.json)];
        Value* program = track.find("program");
        if (a.mix.level != b.mix.level || a.mix.pan != b.mix.pan || a.mix.mute != b.mix.mute || a.mix.solo != b.mix.solo) {
            Value* mix = at(program, {"mixable"});
            if (a.mix.level != b.mix.level) put_float(at(mix, {"volume"}), volume_of(a.mix.level));
            if (a.mix.pan != b.mix.pan) put_float(at(mix, {"pan"}), 0.5 + a.mix.pan / 100.0);
            if (a.mix.mute != b.mix.mute) put_flag(at(mix, {"mute"}), a.mix.mute);
            if (a.mix.solo != b.mix.solo) put_flag(at(mix, {"solo"}), a.mix.solo);
            ++report.tracks;
        }
        // The kit's volume: the stock app's Kit Volume is the track's volume, set known once turned.
        if (kit_fraction(a) != kit_fraction(b)) {
            put_float(track.find("volume"), kit_fraction(a));
            put_flag(track.find("volumeKnown"), true);
            ++report.tracks;
        }
        Value* instruments = at(program, {"drum", "instruments"});
        for (unsigned n = 0; n < std::min<unsigned>(MpcProjectMap::pads, sampler_pads); ++n) {
            if (same_pad(a.pads[n], b.pads[n])) continue;
            auto& pm = m.pad[n];
            // An empty pad (no instrument of its own in the map) still holds its route through Knob FX's insert: the
            // instrument of its place, as the stock app's list writes all 128.
            if (pm.instrument < 0 && !a.pads[n].used() && !b.pads[n].used() && instruments && n < instruments->items.size()) {
                PadSound route = b.pads[n];
                route.stock_direct = a.pads[n].stock_direct;
                if (same_pad(a.pads[n], route)) {
                    put(at(&instruments->items[n], {"mixable", "audioRoute", "destination"}), a.pads[n].stock_direct ? 2 : 1);
                    ++report.pads;
                    continue;
                }
            }
            PadSound was = b.pads[n];
            if (a.pads[n].sample != b.pads[n].sample) { // a WAV file put on the pad: its layer and slice name it
                // A pad that had none: compared with what its instrument held, so only what differs from that is written.
                if (!b.pads[n].used() && pm.has_empty) was = pm.empty;
                if (!put_sample(*data, program, instruments, n, pm, after, a.pads[n], frames, sample_name, replaced, report, seconds)) { ++report.left_out; continue; }
                was.sample = a.pads[n].sample;
                was.start = a.pads[n].start; was.end = a.pads[n].end; was.loop_start = a.pads[n].loop_start;
            }
            if (pm.instrument < 0 || !instruments || size_t(pm.instrument) >= instruments->items.size()) { ++report.left_out; continue; }
            Value& instrument = instruments->items[size_t(pm.instrument)];
            Value* layers = instrument.find("layersv");
            Value* layer = layers && pm.layer >= 0 && size_t(pm.layer) < layers->items.size() ? &layers->items[size_t(pm.layer)] : nullptr;
            uint32_t sample_end = 0; // an end moved to the sample's end: its WAV file's last frame
            if (!a.pads[n].end && was.end && frames)
                if (const uint32_t length = frames(after.samples[a.pads[n].sample % sample_slots].path)) sample_end = length - 1;
            if (save_pad(instrument, layer, pm, was, a.pads[n], sample_end)) ++report.left_out;
            ++report.pads;
        }
        for (unsigned p = 0; p < pattern_count; ++p) {
            const Pattern& pb = before_patterns.at[t][p];
            const Pattern& pa = after_patterns.at[t][p];
            // The stock app's RT Swing (Purist): the drum clip's quantisation strength, a float's value.
            if (pa.feel.strength != pb.feel.strength && map.sequence[p] >= 0 && sequences && size_t(map.sequence[p]) < sequences->items.size()) {
                Value* sequence = sequences->items[size_t(map.sequence[p])].find("value");
                Value* clip = sequence ? clip_of(*sequence, m.name) : nullptr;
                Value* strength = clip ? at(clip, {"eventList", "quantisation", "strength"}) : nullptr;
                if (strength) { put_float(strength, pa.feel.strength / 100.0); ++report.patterns; }
                else ++report.left_out;
            }
            if (pa.length == pb.length && pa.events == pb.events && pa.tempos == pb.tempos) continue;
            int s = map.sequence[p];
            bool made = false;
            if (s < 0 && !pa.events.empty()) { // a pattern the file has no sequence for yet: one in the MPC's shape
                const double bpm = after.pattern_tempo[p] ? after.pattern_tempo[p] / 10.0 : new_sequence_bpm > 0 ? new_sequence_bpm : after.tempo / 10.0;
                // One made from the stock app's Song (Purist) is named after it, as its Export > Sequence names it.
                const std::string own = after.stock_song.made_from_song(p) ? "From Song 1- " + first_song_name(*data) : std::string();
                if (!add_sequence(*data, p, pa.length, after, bpm, own)) { ++report.left_out; continue; }
                map_sequences(*data, map);
                s = map.sequence[p];
                made = true;
                ++report.sequences;
            }
            if (s < 0 || !sequences || size_t(s) >= sequences->items.size()) { if (!pa.events.empty()) ++report.left_out; continue; }
            Value* sequence = sequences->items[size_t(s)].find("value");
            if (!sequence) { ++report.left_out; continue; }
            // Its tempo changes (Purist: a sequence made from the Song), once a sequence; the step marks with a new one.
            if (!tempos_done[p] && (made ? !pa.tempos.empty() : pa.tempos != pb.tempos)) {
                tempos_done[p] = true;
                put_tempos(*sequence, pa);
                if (made && after.stock_song.made_from_song(p)) put_step_marks(*sequence, pa);
                ++report.patterns;
            }
            if (pa.length != pb.length) {
                const double old_pulses = double(pb.length) * mpc_ticks, pulses = double(pa.length) * mpc_ticks;
                const double bars = std::max(1.0, std::round(pulses / std::max(1u, after.bar_ticks(p) * mpc_ticks)));
                Value* end = sequence->find("loopEndPulses");
                if (end && end->number() == old_pulses) put(end, pulses);
                Value* end_bar = sequence->find("loopEndBar");
                Value* old_bars = sequence->find("lengthBars");
                if (end_bar && old_bars && end_bar->number() == old_bars->number()) put(end_bar, bars);
                put(sequence->find("lengthPulses"), pulses);
                put(old_bars, bars);
                // Every track's clip in it ends there too, as the stock app writes a new length.
                if (Value* maps = sequence->find("trackClipMaps"); maps && !maps->items.empty())
                    for (auto& c : maps->items[0].items)
                        if (Value* clip = c.find("value")) {
                            Value* clip_end = clip->find("endPulses");
                            if (clip_end && clip_end->number() == old_pulses) put(clip_end, pulses);
                            Value* clip_loop = clip->find("loopEndPulses");
                            if (clip_loop && clip_loop->number() == old_pulses) put(clip_loop, pulses);
                        }
            }
            if (!(pa.events == pb.events)) {
                Value* clip = clip_of(*sequence, m.name);
                if (!clip || !save_notes(*clip, m, pb, pa, map.slices_relative)) ++report.left_out;
            }
            ++report.patterns;
        }
    }

    // The stock app's Song (Purist): the first song's steps, each played once ("item.repeats" 1, as the stock app writes
    // every step).
    if (after.stock_song.on && !(after.stock_song.count == before.stock_song.count &&
                                 std::equal(after.stock_song.steps.begin(), after.stock_song.steps.begin() + after.stock_song.count,
                                            before.stock_song.steps.begin()))) {
        Value* songs = data->find("songs");
        Value* items = songs && songs->is_array() && !songs->items.empty() ? songs->items[0].find("items") : nullptr;
        if (items && items->is_array()) {
            items->items.clear();
            for (unsigned n = 0; n < after.stock_song.count; ++n) {
                Value step = parsed("{\"item.sequenceIndex\": 0, \"item.repeats\": 1}");
                put(step.find("item.sequenceIndex"), after.stock_song.steps[n]);
                items->items.push_back(std::move(step));
            }
            ++report.sequences;
        } else ++report.left_out;
    }

    // A sample no layer uses any more leaves the samples lists, as the stock app keeps them.
    for (const auto& file : replaced)
        if (!in_use(*data, file)) unlist(*data, file);

    // The time signature, each sequence's and its clips' that changed: its pattern number's own under BPM per pattern
    // (issue 93), else the project's (the lengths moved above).
    bool signatures_moved = false;
    for (unsigned p = 0; p < pattern_count; ++p) signatures_moved |= after.signature_index(p) != before.signature_index(p);
    if (signatures_moved && sequences) {
        TimeSignature ts = after.time_signature();
        auto signature = [&](Value* list) {
            if (!list || list->items.empty()) return;
            put(list->items[0].find("beatsPerBar"), ts.beats);
            put(list->items[0].find("beatLength"), 3840.0 / ts.unit);
        };
        for (auto& entry : sequences->items) {
            Value* v = entry.find("value");
            if (!v) continue;
            if (const Value* key = entry.find("key"); key && key->number() >= 0 && key->number() < pattern_count) {
                const unsigned p = unsigned(key->number());
                if (after.signature_index(p) == before.signature_index(p)) continue;
                ts = after.time_signature(p);
            }
            signature(at(v, {"timeSignatureTrack", "timeSignatures"}));
            if (Value* maps = v->find("trackClipMaps"); maps && !maps->items.empty())
                for (auto& c : maps->items[0].items)
                    if (Value* clip = c.find("value")) signature(at(clip, {"timeSignatureList", "timeSignatures"}));
        }
        ++report.tempos;
    }
    // The stock app's quantiser (Purist): Q (the first kit track's patterns' division), Rec Quant, Time Correct's swing.
    if (Value* q = data->find("quantiser")) {
        int kit = -1;
        for (unsigned t = 0; t < track_count && kit < 0; ++t) if (map.tracks[t].kit) kit = int(t);
        if (kit >= 0) {
            const unsigned here = after.tracks[unsigned(kit)].pattern % pattern_count;
            const Division da = after_patterns.at[unsigned(kit)][here].division, db = before_patterns.at[unsigned(kit)][here].division;
            if (da != db && da != Division::SixtyFourth) { put(q->find("timeDivision"), double(unsigned(da) + 1)); ++report.tempos; }
        }
        if (after.stock_seq.on && (after.stock_seq.rec_quantize != before.stock_seq.rec_quantize || !before.stock_seq.on)) {
            if (Value* on = q->find("enabled"); on && on->is_bool() && on->boolean() != after.stock_seq.rec_quantize) { put_flag(on, after.stock_seq.rec_quantize); ++report.tempos; }
        }
        if (after.stock_seq.on && after.stock_seq.swing != before.stock_seq.swing) {
            put_float(q->find("swingLevel"), (after.stock_seq.swing - 50) / 25.0);
            ++report.tempos;
        }
    }

    // The sequence in hand, as the stock app writes it when one is picked.
    if (after.scene != before.scene) { put(data->find("currentSequence"), after.scene % pattern_count); ++report.tempos; }
    // The tempo: the project's own (masterTempo) or each sequence's.
    if (after.seq_tempo != before.seq_tempo) put_flag(data->find("masterTempoEnabled"), !after.seq_tempo);
    if (after.tempo != before.tempo && !after.seq_tempo) { put(data->find("masterTempo"), after.tempo / 10.0); ++report.tempos; }
    for (unsigned p = 0; p < pattern_count; ++p) {
        if (after.pattern_tempo[p] == before.pattern_tempo[p] || !after.pattern_tempo[p]) continue;
        const int s = map.sequence[p];
        Value* sequence = s >= 0 && sequences && size_t(s) < sequences->items.size() ? sequences->items[size_t(s)].find("value") : nullptr;
        if (!sequence) { ++report.left_out; continue; }
        put(sequence->find("bpm"), after.pattern_tempo[p] / 10.0);
        ++report.tempos;
    }

    // Flex Beat (the stock app's Shift + Pad FX): its insert's Mix, Quantize, One Shot or Loop and the pad picked last.
    const FlexSettings& fa = after.flex;
    const FlexSettings& fb = before.flex;
    if (fa.mode != fb.mode || fa.mix != fb.mix || fa.quantize != fb.quantize || fa.pad != fb.pad)
        each_insert(*data, "Flex Beat Player", [&](Value& plugin) {
            Value* state = plugin.find("state");
            if (!state || !state->is_string()) return;
            std::string written = write_flex_beat_state(state->text, fa.mix, fa.quantize, fa.mode != 0, fa.pad);
            if (written.empty()) { ++report.left_out; return; }
            state->set_string(std::move(written));
            ++report.effects;
        });

    // The Compressor (the stock app's Shift + Pad 5): its insert's six values.
    if (after.stock_comp.on && after.stock_comp.values != before.stock_comp.values)
        for (const char* name : {"Color Compressor", "Colour Compressor"})
            each_insert(*data, name, [&](Value& plugin) {
                Value* state = plugin.find("state");
                if (!state || !state->is_string()) return;
                std::string written = write_color_compressor_state(state->text, after.stock_comp.values);
                if (written.empty()) { ++report.left_out; return; }
                state->set_string(std::move(written));
                ++report.effects;
            });

    // Pad FX (the stock app's Trigger FX): K1-K3 of each effect.
    if (after.stock_pad_fx.on && after.stock_pad_fx.values != before.stock_pad_fx.values)
        for (const char* name : {"Trigger FX", "Pad-Controlled FXs"})
            each_insert(*data, name, [&](Value& plugin) {
                Value* state = plugin.find("state");
                if (!state || !state->is_string()) return;
                std::string written = write_trigger_fx_state(state->text, after.stock_pad_fx.values);
                if (written.empty()) { ++report.left_out; return; }
                state->set_string(std::move(written));
                ++report.effects;
            });

    // Knob FX (the stock app's insert on the drum track's submix): the effect picked, its values and Bypass. The stock app
    // writes the effect into the input's insert, the submix's and the Submix 1 track's alike, Bypass into the last two.
    // A card VST2 effect (phase 9) is the plug-in's description as the stock app writes it from its plugin.json and the
    // plug-in's state (JUCE's fxb, from `plugin_states`); an effect of the 28 sets the description's format back.
    if (after.stock_knob.on && !(after.stock_knob == before.stock_knob)) {
        const auto& k = after.stock_knob;
        const auto& fx = stock_knob_fx(k.fx);
        const auto& vsts = stock_vst2_list();
        const StockVst2* vst = k.vst2() && k.fx - stock_knob_fx_count < vsts.size() ? &vsts[k.fx - stock_knob_fx_count] : nullptr;
        const std::vector<uint8_t>* fxb = vst && plugin_states ? &(*plugin_states)[k.plugin] : nullptr;
        if (fxb && (fxb->size() < 12 || std::memcmp(fxb->data(), "CcnK", 4) != 0)) fxb = nullptr; // not JUCE's fxb
        auto write = [&](Value* effect, bool enable) {
            Value* plugin = at(effect, {"plugin"});
            Value* description = at(plugin, {"description"});
            Value* state = at(plugin, {"state"});
            if (!description || !state || !state->is_string()) { ++report.left_out; return; }
            auto put = [&](const char* key, const std::string& text) { if (Value* v = description->find(key)) v->set_string(text); };
            auto put_number = [&](const char* key, int64_t n) { if (Value* v = description->find(key)) v->set_integer(n); };
            if (k.vst2()) {
                if (!vst || !fxb) { ++report.left_out; return; } // its plug-in not on the card, or its state not known
                for (const char* key : {"name", "descriptiveName"}) put(key, vst->name);
                put("pluginFormatName", "VST");
                put("manufacturerName", vst->maker);
                put("fileOrIdentifier", vst->path);
                put_number("uid", vst->uid);
                put_number("numInputChannels", vst->inputs);
                put_number("numOutputChannels", vst->outputs);
                state->set_string(state_base64_encode(*fxb));
                if (enable) put_flag(effect->find("enable"), !k.bypass);
                ++report.effects;
                return;
            }
            const Value* named = description->find("name");
            const Value* format = description->find("pluginFormatName");
            const bool same = named && named->is_string() && (!format || !format->is_string() || format->text != "VST")
                              && stock_knob_fx_index(named->text, state->text) == int(k.fx);
            if (!same) {
                for (const char* key : {"name", "descriptiveName"}) put(key, fx.plugin);
                put("pluginFormatName", "MPC");
                put("manufacturerName", fx.maker);
                put("fileOrIdentifier", fx.identifier);
                put_number("uid", fx.uid);
                put_number("numInputChannels", 2);
                put_number("numOutputChannels", 2);
            }
            std::string written = write_stock_knob_state(k.fx, same ? state->text : std::string(fx.state), k.values);
            if (written.empty()) { ++report.left_out; return; }
            state->set_string(std::move(written));
            if (enable) put_flag(effect->find("enable"), !k.bypass);
            ++report.effects;
        };
        auto first = [](Value* inserts) -> Value* {
            Value* effects = at(inserts, {"effects"});
            return effects && effects->is_array() && !effects->items.empty() ? &effects->items[0] : nullptr;
        };
        if (Value* e = first(at(data, {"mixer", "input", "mixable", "inserts"}))) write(e, false);
        if (Value* subs = at(data, {"mixer", "submixes"}); subs && subs->is_array() && !subs->items.empty())
            if (Value* e = first(at(&subs->items[0], {"mixable", "inserts"}))) write(e, true);
        if (Value* tracks = data->find("tracks"); tracks && tracks->is_array())
            for (auto& track : tracks->items) {
                const Value* name = track.find("name");
                if (!name || !name->is_string() || name->text.rfind("Submix", 0) != 0) continue;
                if (Value* e = first(at(&track, {"program", "mixable", "inserts"}))) write(e, true);
                break;
            }
    }

    // The sequences in the order the stock app writes them: it lists its map of every key at each write (1.4.0.8, seen
    // with a sequence made in projects of 13, 29 and 59), wherever a new one was made. Only when something was written.
    if (report.pads || report.tracks || report.patterns || report.tempos || report.sequences || report.effects || !report.copy.empty()) {
        if (xpj::order_sequences(*data)) map_sequences(*data, map);
        xpj::order_samples(*data);
    }
}

std::string mpc_sample_name(const std::string& stem, const std::function<bool(const std::string&)>& taken) {
    if (!taken || !taken(stem)) return stem;
    for (unsigned n = 1; n < 1000; ++n) {
        char digits[4];
        std::snprintf(digits, sizeof(digits), "%03u", n);
        if (!taken(stem + digits)) return stem + digits;
    }
    return {};
}

std::vector<std::string> mpc_layer_files(const xpj::Document& document) {
    std::vector<std::string> files;
    const Value* data = document.root.find("data");
    if (!data) return files;
    each_layer(*data, [&](const Value& layer) {
        const Value* f = layer.find("sampleFile");
        if (f && f->is_string() && !f->text.empty() && std::find(files.begin(), files.end(), f->text) == files.end()) files.push_back(f->text);
    });
    return files;
}

unsigned drop_mpc_samples(xpj::Document& document, const std::vector<std::string>& files) {
    Value* data = document.root.find("data");
    if (!data || files.empty()) return 0;
    auto missing = [&](const std::string& file) {
        return std::any_of(files.begin(), files.end(), [&](const std::string& f) { return same_file(f, file); });
    };
    unsigned changed = 0;
    each_layer(*data, [&](Value& layer) {
        Value* f = layer.find("sampleFile");
        if (!f || !f->is_string() || f->text.empty() || !missing(f->text)) return;
        f->set_string("");
        if (Value* name = layer.find("sampleName")) name->set_string("");
        ++changed;
    });
    for (const auto& file : files) unlist(*data, file);
    return changed;
}

} // namespace melodee
