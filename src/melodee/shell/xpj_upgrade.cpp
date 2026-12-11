// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/shell/xpj_upgrade.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <utility>

namespace melodee::xpj {

namespace {

const Value* find_path(const Value& root, std::initializer_list<std::string_view> keys) {
    const Value* at = &root;
    for (const auto key : keys) {
        at = at->find(key);
        if (!at) return nullptr;
    }
    return at;
}

Value* find_path(Value& root, std::initializer_list<std::string_view> keys) {
    return const_cast<Value*>(find_path(static_cast<const Value&>(root), keys));
}

Value string_value(std::string text) {
    Value v;
    v.kind = Value::Kind::String;
    v.text = std::move(text);
    return v;
}

// Built-in effects renamed in 1.4: Colour Compressor (a new id too) and the Pad FX effect.
struct Rename { const char* from; const char* to; const char* uid; bool file; };
constexpr Rename renames[] {{"Colour Compressor", "Color Compressor", "1128484176", true},
                            {"Pad-Controlled FXs", "Trigger FX", nullptr, false}};

// An envelope time as the stock app stores one: a float n/127.
double steps_127(int n) { return double(float(n) / 127.0f); }

// The stock app 1.4.0.8's own changes, made before the layout is applied (found from its upgrades of projects of
// data version 27 and 28, sample-purist reference/session-1/FINDINGS.md).
void stock_changes(Value& data, int64_t from) {
    Value* tracks = data.find("tracks");
    // A track's samples list lives on its program.
    if (tracks && tracks->is_array())
        for (auto& track : tracks->items) {
            Value* program = track.find("program");
            if (!program || !program->is_object()) continue;
            for (size_t n = 0; n < track.members.size(); ++n)
                if (track.members[n].first == "samples") {
                    if (!program->find("samples")) program->members.emplace_back("samples", std::move(track.members[n].second));
                    track.members.erase(track.members.begin() + std::ptrdiff_t(n));
                    break;
                }
        }
    // Named by their place and listed in the stock app's order, as it loads any project (the rest of its load, the
    // samples' order and the loop crossfades, comes with stock_load after the upgrade).
    load_sequences(data);
    if (tracks && tracks->is_array())
        for (auto& track : tracks->items) {
            Value* instruments = find_path(track, {"program", "drum", "instruments"});
            if (!instruments || !instruments->is_array()) continue;
            for (auto& pad : instruments->items) {
                if (from <= 27)
                    if (Value* trigger = pad.find("triggerMode"); trigger && trigger->integer() == 3) trigger->set_integer(0);
                bool sounds = false;
                if (const Value* layers = pad.find("layersv"); layers && layers->is_array())
                    for (const auto& layer : layers->items)
                        if (const Value* name = layer.find("sampleName"); name && name->is_string() && !name->text.empty()) sounds = true;
                if (sounds) continue; // a pad with a sound keeps its settings; an empty one takes 1.4's new defaults
                for (const char* envelope : {"ampEnvelope", "filterEnvelope"}) {
                    if (Value* attack = find_path(pad, {"synthSection", envelope, "Attack", "value0"}); attack && attack->is_number()
                        && (attack->number() == 0.0 || attack->number() == steps_127(2)))
                        attack->set_number(steps_127(1));
                    if (Value* decay = find_path(pad, {"synthSection", envelope, "Decay", "value0"}); decay && decay->is_number()
                        && decay->text == "0.04724400117993355") // the old default, written short of 6/127
                        decay->set_number(steps_127(6));
                }
                if (Value* warp = pad.find("userSelectableWarpPoolIndex"); warp && warp->integer() == 14) warp->set_integer(13);
            }
        }
    // Knob FX opens off.
    if (Value* effects = find_path(data, {"mixer", "input", "mixable", "inserts", "effects"}); effects && effects->is_array())
        for (auto& effect : effects->items)
            if (Value* enable = effect.find("enable"); enable && enable->is_bool()) enable->set_bool(false);
    // Built-in effects renamed in 1.4 (renames above).
    auto rename = [](auto& self, Value& v) -> void {
        if (v.is_object()) {
            if (Value* d = v.find("description"); d && d->is_object())
                if (Value* name = d->find("name"); name && name->is_string())
                    for (const auto& r : renames) {
                        if (name->text != r.from) continue;
                        name->text = r.to;
                        if (Value* shown = d->find("descriptiveName"); shown && shown->text == r.from) shown->text = r.to;
                        if (Value* file = d->find("fileOrIdentifier"); r.file && file && file->text == r.from) file->text = r.to;
                        if (Value* uid = d->find("uid"); r.uid && uid && uid->is_number()) uid->text = r.uid;
                    }
            for (auto& m : v.members) self(self, m.second);
        } else if (v.is_array()) {
            for (auto& item : v.items) self(self, item);
        }
    };
    rename(rename, data);
    // App 0.1.0's clip player kept a list in track order; 1.4 keys it by track name, in name order.
    if (Value* player = data.find("clipPlayerData"); player && tracks && tracks->is_array()) {
        for (size_t n = 0; n < player->members.size(); ++n) {
            if (player->members[n].first != "clipPlayerTransportState" || player->find("trackClipTransportMap")) continue;
            Value states = std::move(player->members[n].second);
            player->members.erase(player->members.begin() + std::ptrdiff_t(n));
            std::vector<std::pair<std::string, Value>> keyed;
            for (size_t t = 0; t < tracks->items.size() && t < states.items.size(); ++t) {
                const Value* name = tracks->items[t].find("name");
                keyed.emplace_back(name && name->is_string() ? name->text : std::string(), std::move(states.items[t]));
            }
            std::stable_sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            Value map;
            map.kind = Value::Kind::Array;
            for (auto& [name, state] : keyed) {
                Value entry;
                entry.kind = Value::Kind::Object;
                entry.members.emplace_back("key", string_value(name));
                entry.members.emplace_back("value", std::move(state));
                map.items.push_back(std::move(entry));
            }
            player->members.emplace_back("trackClipTransportMap", std::move(map));
            break;
        }
    }
}

// After the layout: the scene's rows hold 1.4.0.8's 265 slots.
void stock_after(Value& data) {
    constexpr size_t scene_slots = 265;
    for (const char* row_name : {"mapping", "value"}) {
        Value* rows = find_path(data, {"scene", row_name});
        if (!rows || !rows->is_array()) continue;
        for (auto& row : rows->items) {
            if (!row.is_array()) continue;
            while (row.items.size() < scene_slots) {
                Value slot;
                if (row_name[0] == 'm') slot = string_value({});
                else slot.set_integer(0);
                row.items.push_back(std::move(slot));
            }
        }
    }
}

Value laid_out(Value&& old, std::string& path, const UpgradeSchema& schema) {
    if (old.is_array()) {
        path += "[]";
        for (auto& item : old.items) item = laid_out(std::move(item), path, schema);
        path.resize(path.size() - 2);
        return std::move(old);
    }
    if (!old.is_object()) return std::move(old);
    const size_t base = path.size();
    const auto layout = schema.layouts.find(path);
    if (layout == schema.layouts.end()) { // no such object in the stock app's files: as it is, its contents laid out
        for (auto& [key, value] : old.members) {
            path += '.';
            path += key;
            value = laid_out(std::move(value), path, schema);
            path.resize(base);
        }
        return std::move(old);
    }
    const auto& l = layout->second;
    Value out;
    out.kind = Value::Kind::Object;
    out.members.reserve(l.keys.size());
    for (const auto& key : l.keys) {
        Value* had = old.find(key);
        if (had && key == "version" && l.has_version) {
            out.members.emplace_back(key, l.version);
        } else if (had) {
            path += '.';
            path += key;
            out.members.emplace_back(key, laid_out(std::move(*had), path, schema));
            path.resize(base);
        } else {
            for (const auto& [name, value] : l.defaults)
                if (name == key) { out.members.emplace_back(key, value); break; }
        }
    }
    return out;
}

} // namespace

std::string read_schema(std::string_view text, UpgradeSchema& out) {
    Document document;
    if (auto error = parse(text, document); !error.empty()) return error;
    if (document.header.size() < 2) return "no header";
    out = UpgradeSchema {};
    out.app = document.header[1];
    if (document.header.size() > 4) out.platform = document.header[4];
    const Value* patterns = document.root.find("patterns");
    if (!patterns || !patterns->is_array()) return "no patterns";
    for (const auto& p : patterns->items) {
        const Value* path = p.find("path");
        const Value* keys = p.find("keys");
        if (!path || !path->is_string() || !keys || !keys->is_array()) return "a pattern without path or keys";
        auto& layout = out.layouts[path->text];
        for (const auto& k : keys->items) layout.keys.push_back(k.text);
        if (const Value* version = p.find("version")) { layout.has_version = true; layout.version = *version; }
        if (const Value* defaults = p.find("defaults"); defaults && defaults->is_object()) layout.defaults = defaults->members;
    }
    const auto data = out.layouts.find(".data");
    if (data == out.layouts.end() || !data->second.has_version) return "no data version";
    out.data_version = data->second.version.integer();
    return {};
}

bool needs_upgrade(const Document& document, const UpgradeSchema& schema) {
    const Value* version = find_path(document.root, {"data", "version"});
    const Value* tracks = find_path(document.root, {"data", "tracks"});
    return version && version->is_number() && tracks && tracks->is_array() && schema.data_version > 0
           && version->integer() < schema.data_version;
}

bool upgrade(Document& document, const UpgradeSchema& schema) {
    if (!needs_upgrade(document, schema)) return false;
    Value* data = document.root.find("data");
    stock_changes(*data, data->find("version")->integer());
    std::string path;
    document.root = laid_out(std::move(document.root), path, schema);
    if (Value* upgraded = document.root.find("data")) stock_after(*upgraded);
    if (document.header.size() > 1) document.header[1] = schema.app;
    if (document.header.size() > 4 && !schema.platform.empty()) document.header[4] = schema.platform;
    return true;
}

std::vector<int64_t> stock_map_order(std::vector<int64_t> keys) {
    // libstdc++'s bucket counts as an empty map fills: 13 from the first key, then the next once the keys would
    // outnumber the buckets (its _Prime_rehash_policy, load factor 1; the same with GCC 16).
    static constexpr size_t growth[] {13, 29, 59, 127, 257, 541, 1109, 2357, 5087, 10273, 20753, 42043, 85229, 172933};
    std::sort(keys.begin(), keys.end());
    if (keys.empty() || keys.size() > growth[std::size(growth) - 1]) return keys;
    // Its singly linked list: node n holds keys[n]; `head` stands for its _M_before_begin; a bucket holds the node
    // before its first one (head for the list's first bucket), `none` when empty.
    constexpr size_t none = size_t(-1);
    const size_t head = keys.size();
    std::vector<size_t> next(keys.size() + 1, none);
    std::vector<size_t> buckets;
    size_t grown = 0;
    auto bucket = [&](size_t node) { return size_t(uint64_t(keys[node]) % buckets.size()); }; // std::hash<int>: the value
    for (size_t node = 0; node < keys.size(); ++node) {
        if (buckets.empty() || node + 1 > buckets.size()) { // _M_rehash_aux for unique keys
            std::vector<size_t> fresh(buckets.empty() ? growth[0] : growth[++grown], none);
            buckets.swap(fresh);
            size_t at = next[head], first_bucket = 0;
            next[head] = none;
            while (at != none) {
                const size_t after = next[at], b = bucket(at);
                if (buckets[b] == none) {
                    next[at] = next[head];
                    next[head] = at;
                    buckets[b] = head;
                    if (next[at] != none) buckets[first_bucket] = at;
                    first_bucket = b;
                } else {
                    next[at] = next[buckets[b]];
                    next[buckets[b]] = at;
                }
                at = after;
            }
        }
        const size_t b = bucket(node); // _M_insert_bucket_begin
        if (buckets[b] != none) {
            next[node] = next[buckets[b]];
            next[buckets[b]] = node;
        } else {
            next[node] = next[head];
            next[head] = node;
            if (next[node] != none) buckets[bucket(next[node])] = node;
            buckets[b] = head;
        }
    }
    std::vector<int64_t> order;
    order.reserve(keys.size());
    for (size_t at = next[head]; at != none; at = next[at]) order.push_back(keys[at]);
    return order;
}

bool stock_load(Value& data) {
    bool changed = order_samples(data);
    changed = stock_crossfades(data) || changed;
    return load_sequences(data) || changed;
}

bool load_sequences(Value& data) {
    bool changed = false;
    if (Value* sequences = data.find("sequences"); sequences && sequences->is_array())
        for (auto& sequence : sequences->items) {
            const Value* key = sequence.find("key");
            Value* name = find_path(sequence, {"value", "name"});
            if (!key || !name || !name->is_string()) continue;
            const int64_t k = key->integer();
            if (k < 0 || k >= 16 * 26) continue;
            char text[16];
            std::snprintf(text, sizeof text, "Seq %c%02d", char('A' + k / 16), int(k % 16 + 1));
            if (name->text != text) { name->text = text; changed = true; }
        }
    return order_sequences(data) || changed;
}

bool order_samples(Value& data) {
    Value* samples = data.find("samples");
    if (!samples || !samples->is_array() || samples->items.size() < 2) return false;
    auto key = [](const Value& entry) {
        const Value* impl = entry.find("loadImpl");
        const Value* name = entry.find("name");
        std::string lower = name && name->is_string() ? name->text : std::string();
        for (auto& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
        return std::make_pair(impl ? impl->integer() : 0, lower);
    };
    if (std::is_sorted(samples->items.begin(), samples->items.end(), [&](const Value& a, const Value& b) { return key(a) < key(b); })) return false;
    std::stable_sort(samples->items.begin(), samples->items.end(), [&](const Value& a, const Value& b) { return key(a) < key(b); });
    return true;
}

bool stock_crossfades(Value& data) {
    Value* tracks = data.find("tracks");
    if (!tracks || !tracks->is_array()) return false;
    bool changed = false;
    for (auto& track : tracks->items) {
        Value* instruments = find_path(track, {"program", "drum", "instruments"});
        if (!instruments || !instruments->is_array()) continue;
        for (auto& instrument : instruments->items) {
            Value* layers = instrument.find("layersv");
            if (!layers || !layers->is_array()) continue;
            for (auto& layer : layers->items) {
                const Value* file = layer.find("sampleFile");
                Value* slice = layer.find("sliceInfo");
                Value* fade = slice ? slice->find("LoopCrossfadeLength") : nullptr;
                if (!file || !file->is_string() || file->text.empty() || !fade || !fade->is_number()) continue;
                const Value* start = slice->find("Start");
                const Value* loop = slice->find("LoopStart");
                const bool at_zero = (!start || start->integer() == 0) && (!loop || loop->integer() == 0);
                const int64_t was = fade->integer();
                if (was != 0 && was != -1) continue; // a length of its own (no MPC Sample page sets one): as it is
                const int64_t now = at_zero ? -1 - was : 0;
                if (now != was) { fade->set_integer(now); changed = true; }
            }
        }
    }
    return changed;
}

bool order_sequences(Value& data) {
    Value* sequences = data.find("sequences");
    if (!sequences || !sequences->is_array()) return false;
    std::vector<int64_t> keys;
    for (const auto& sequence : sequences->items)
        if (const Value* key = sequence.find("key"); key && key->is_number() && key->text.find_first_of(".eE") == std::string::npos)
            keys.push_back(key->integer());
    std::vector<int64_t> sorted = keys;
    std::sort(sorted.begin(), sorted.end());
    if (keys.size() != sequences->items.size() || std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) return false;
    const auto order = stock_map_order(std::move(sorted));
    if (order == keys) return false;
    std::vector<Value> items;
    items.reserve(order.size());
    for (const int64_t key : order)
        items.push_back(std::move(sequences->items[size_t(std::find(keys.begin(), keys.end(), key) - keys.begin())]));
    sequences->items = std::move(items);
    return true;
}

bool apply_stock_midi(Value& data, const StockMidi& midi) {
    Value* tracks = data.find("tracks");
    if (!tracks || !tracks->is_array()) return false;
    bool changed = false;
    auto set_text = [&changed](Value* v, const std::string& text) {
        if (!v || !v->is_string() || v->text == text) return;
        v->text = text;
        changed = true;
    };
    auto set_integer = [&changed](Value* v, int64_t n) {
        if (!v || !v->is_number() || (v->integer() == n && v->text.find_first_of(".eE") == std::string::npos)) return;
        v->set_integer(n);
        changed = true;
    };
    for (auto& track : tracks->items) {
        bool device = false;
        for (const auto& [route, port] : {std::pair {"midiInputRoute", "inputPort"}, std::pair {"midiOutputRoute", "outputPort"}}) {
            Value* p = find_path(track, {route, port});
            if (!p || !p->is_object()) continue;
            set_text(p->find("os"), midi.os);
            const Value* id = p->find("deviceId");
            if (!id || !id->is_string() || id->text.empty()) continue; // "All Ports", "<none>"
            device = true;
            set_text(p->find("deviceName"), midi.port_name);
            set_text(p->find("deviceId"), midi.port_id);
        }
        if (!device) continue;
        set_integer(find_path(track, {"midiInputRoute", "inputChannel"}), midi.in_channel);
        if (Value* instruments = find_path(track, {"program", "drum", "instruments"}); instruments && instruments->is_array())
            for (auto& pad : instruments->items) set_integer(pad.find("midiOutChannel"), midi.out_channel);
    }
    return changed;
}

bool apply_new_project_defaults(Value& data, const NewProjectDefaults& defaults) {
    bool changed = false;
    auto set_number = [&changed](Value* v, double n) {
        if (!v || !v->is_number()) return;
        const std::string before = v->text;
        v->set_number(n);
        changed |= v->text != before;
    };
    auto set_integer = [&changed](Value* v, int64_t n) {
        if (!v || !v->is_number() || (v->integer() == n && v->text.find_first_of(".eE") == std::string::npos)) return;
        v->set_integer(n);
        changed = true;
    };
    set_number(data.find("masterTempo"), defaults.tempo);
    if (Value* master = data.find("masterTempoEnabled"); master && master->is_bool() && master->boolean() != defaults.master_tempo) {
        master->set_bool(defaults.master_tempo);
        changed = true;
    }
    // A 0-127 entry as the stock app stores it in an envelope: a float's value, written as a double.
    auto level = [](double v) { return double(float(v) / 127.0f); };
    Value* tracks = data.find("tracks");
    if (!tracks || !tracks->is_array()) return changed;
    for (auto& track : tracks->items) {
        set_integer(find_path(track, {"midiMonitorable", "state"}), defaults.midi_monitor);
        const Value* type = find_path(track, {"program", "type"});
        if (!type || !type->is_number() || type->integer(-1) != 0) continue; // a drum track's program; not a submix's or output's
        if (defaults.fixed_colour) set_integer(track.find("colour"), defaults.colour);
        Value* instruments = find_path(track, {"program", "drum", "instruments"});
        if (!instruments || !instruments->is_array()) continue;
        for (auto& pad : instruments->items) {
            Value* synth = pad.find("synthSection");
            if (!synth) continue;
            set_integer(find_path(*synth, {"filterData", "value0", "filterType"}), defaults.filter_type);
            for (const char* envelope : {"ampEnvelope", "filterEnvelope"}) {
                set_number(find_path(*synth, {envelope, "Attack", "value0"}), level(defaults.env_attack));
                set_number(find_path(*synth, {envelope, "Decay", "value0"}), level(defaults.env_decay));
            }
        }
    }
    return changed;
}

} // namespace melodee::xpj
