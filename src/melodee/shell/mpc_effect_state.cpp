// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/shell/mpc_effect_state.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace melodee {
namespace {

constexpr const char* table = ".ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+";

// JUCE's XmlElement::setAttribute (double): that many decimals for its size, then the zeros at the end dropped.
std::string trimmed(std::string s) {
    const size_t point = s.find('.');
    if (point == std::string::npos) return s;
    size_t end = s.size();
    while (end > point + 2 && s[end - 1] == '0') --end;
    s.resize(end);
    return s;
}

size_t value_at(const std::string& xml, const std::string& marker) {
    const size_t at = xml.find(marker);
    return at == std::string::npos ? at : at + marker.size();
}

double attribute(const std::string& xml, const std::string& marker, double otherwise) {
    const size_t at = value_at(xml, marker);
    return at == std::string::npos ? otherwise : std::strtod(xml.c_str() + at, nullptr);
}

// The value after `marker` up to its closing quote set to `value`, every time it comes (`all`) or the first.
bool set_attribute(std::string& xml, const std::string& marker, const std::string& value, bool all = false) {
    bool done = false;
    for (size_t from = 0;;) {
        const size_t at = xml.find(marker, from);
        if (at == std::string::npos) break;
        const size_t start = at + marker.size(), end = xml.find('"', start);
        if (end == std::string::npos) break;
        xml.replace(start, end - start, value);
        done = true;
        from = start + value.size();
        if (!all) break;
    }
    return done;
}

constexpr const char* dry_wet = "name=\"Dry/Wet\" value=\"";
constexpr const char* pad_value = "name=\"Pad\" value=\"";
constexpr const char* quantize_value = "name=\"Quantize\" value=\"";
constexpr const char* play_mode = "play_mode=\"";

} // namespace

std::vector<uint8_t> state_base64_decode(const std::string& text) {
    const size_t dot = text.find('.');
    if (dot == std::string::npos || dot == 0) return {};
    const long size = std::strtol(text.c_str(), nullptr, 10);
    if (size <= 0 || size > (1l << 30)) return {};
    std::vector<uint8_t> out(size_t(size), 0);
    size_t bit = 0;
    for (size_t i = dot + 1; i < text.size(); ++i) {
        const char* at = std::strchr(table, text[i]);
        if (!at || !*at) continue;
        const unsigned v = unsigned(at - table);
        for (unsigned b = 0; b < 6; ++b, ++bit)
            if ((v >> b) & 1 && bit / 8 < out.size()) out[bit / 8] = uint8_t(out[bit / 8] | 1u << (bit % 8));
    }
    return out;
}

std::string state_base64_encode(const std::vector<uint8_t>& bytes) {
    const size_t bits = bytes.size() * 8, chars = (bits + 5) / 6; // as JUCE writes it: no character past the last bit
    std::string out = std::to_string(bytes.size()) + ".";
    out.reserve(out.size() + chars);
    for (size_t c = 0; c < chars; ++c) {
        unsigned v = 0;
        for (unsigned b = 0; b < 6; ++b) {
            const size_t bit = c * 6 + b;
            if (bit < bits && (bytes[bit / 8] >> (bit % 8)) & 1) v |= 1u << b;
        }
        out += table[v];
    }
    return out;
}

bool mpc_state_float(const std::string& state, const std::string& name, float& value) {
    const std::vector<uint8_t> bytes = state_base64_decode(state);
    if (bytes.size() < 8 || name.empty()) return false;
    std::vector<uint8_t> key(8, 0);
    uint64_t length = name.size();
    for (unsigned b = 0; b < 8; ++b) key[b] = uint8_t(length >> (8 * b));
    key.insert(key.end(), name.begin(), name.end());
    auto at = std::search(bytes.begin(), bytes.end(), key.begin(), key.end());
    if (at == bytes.end() || size_t(bytes.end() - at) < key.size() + 4) return false;
    uint32_t bits = 0;
    for (unsigned b = 0; b < 4; ++b) bits |= uint32_t(at[std::ptrdiff_t(key.size() + b)]) << (8 * b);
    std::memcpy(&value, &bits, 4);
    return std::isfinite(value);
}

std::string state_xml_double(double value) {
    const double a = std::fabs(value);
    char text[64];
    if (a == 0) return "0.0";
    if (a >= 1.0e6 || a <= 1.0e-5) {
        std::snprintf(text, sizeof text, "%.15e", value);
        return text;
    }
    if (double(int(value)) == value) {
        std::snprintf(text, sizeof text, "%.1f", value);
        return text;
    }
    int places = 10;
    if (a < 1.0) places = a >= 1.0e-1 ? 16 : a >= 1.0e-2 ? 17 : a >= 1.0e-3 ? 18 : a >= 1.0e-4 ? 19 : 20;
    else if (a < 1.0e3) places = a < 1.0e1 ? 15 : a < 1.0e2 ? 14 : 13;
    else if (a < 1.0e4) places = 12;
    else if (a < 1.0e5) places = 11;
    std::snprintf(text, sizeof text, "%.*f", places, value);
    return trimmed(text);
}

std::string mpc_state_xml(const std::string& state) {
    const auto bytes = state_base64_decode(state);
    if (bytes.size() < 16 || std::memcmp(bytes.data() + 8, "VC2!", 4) != 0) return "";
    const size_t length = size_t(bytes[12]) | size_t(bytes[13]) << 8 | size_t(bytes[14]) << 16 | size_t(bytes[15]) << 24;
    if (16 + length > bytes.size()) return "";
    return std::string(reinterpret_cast<const char*>(bytes.data() + 16), length);
}

std::string mpc_state_with_xml(const std::string& state, const std::string& xml) {
    const auto bytes = state_base64_decode(state);
    if (bytes.size() < 16 || std::memcmp(bytes.data() + 8, "VC2!", 4) != 0) return "";
    const size_t length = size_t(bytes[12]) | size_t(bytes[13]) << 8 | size_t(bytes[14]) << 16 | size_t(bytes[15]) << 24;
    if (16 + length > bytes.size()) return "";
    std::vector<uint8_t> out(bytes.begin(), bytes.begin() + 12);
    const size_t n = xml.size();
    for (unsigned b = 0; b < 4; ++b) out.push_back(uint8_t(n >> (8 * b)));
    out.insert(out.end(), xml.begin(), xml.end());
    out.insert(out.end(), bytes.begin() + long(16 + length), bytes.end());
    return state_base64_encode(out);
}

FlexBeatState read_flex_beat_state(const std::string& state) {
    FlexBeatState s;
    const std::string xml = mpc_state_xml(state);
    if (xml.find(dry_wet) == std::string::npos) return s;
    s.found = true;
    s.mix = attribute(xml, dry_wet, 1);
    s.pad = attribute(xml, pad_value, 0.01);
    s.quantize = attribute(xml, quantize_value, 1) >= 0.5;
    s.loop = attribute(xml, play_mode, 0) == 2;
    return s;
}

double flex_beat_pad_value(unsigned pad, bool loop) {
    pad = pad < 1 ? 1 : pad > 16 ? 16 : pad;
    return !loop && pad > 1 ? 0.03125 : pad / 16.0;
}

std::string write_flex_beat_state(const std::string& state, unsigned mix, bool quantize, bool loop, unsigned pad) {
    std::string xml = mpc_state_xml(state);
    if (xml.find(dry_wet) == std::string::npos) return "";
    set_attribute(xml, dry_wet, state_xml_double(double(float(double(mix > 100 ? 100 : mix) / 100.0))));
    set_attribute(xml, quantize_value, quantize ? "1.0" : "0.0");
    set_attribute(xml, play_mode, loop ? "2" : "0", true);
    if (pad) set_attribute(xml, pad_value, state_xml_double(flex_beat_pad_value(pad, loop)));
    return mpc_state_with_xml(state, xml);
}

namespace {
constexpr size_t comp_count_at = 76, comp_values_at = 80;
bool color_compressor_bytes(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < comp_values_at + 24 || std::memcmp(bytes.data(), "ACVS", 4) != 0) return false;
    uint32_t version = 0, count = 0;
    std::memcpy(&version, &bytes[comp_count_at - 4], 4);
    std::memcpy(&count, &bytes[comp_count_at], 4);
    return version == 1 && count == 6;
}
} // namespace

bool read_color_compressor_state(const std::string& state, std::array<float, 6>& values) {
    const std::vector<uint8_t> bytes = state_base64_decode(state);
    if (!color_compressor_bytes(bytes)) return false;
    std::array<float, 6> read {};
    for (unsigned n = 0; n < 6; ++n) {
        std::memcpy(&read[n], &bytes[comp_values_at + 4 * n], 4);
        if (!std::isfinite(read[n])) return false;
        read[n] = std::clamp(read[n], 0.0f, 1.0f);
    }
    values = read;
    return true;
}

std::string write_color_compressor_state(const std::string& state, const std::array<float, 6>& values) {
    std::vector<uint8_t> bytes = state_base64_decode(state);
    if (!color_compressor_bytes(bytes)) return {};
    for (unsigned n = 0; n < 6; ++n) std::memcpy(&bytes[comp_values_at + 4 * n], &values[n], 4);
    return state_base64_encode(bytes);
}

namespace {
const char* const trigger_names[16] {"Half Speed", "Chorus", "Flanger", "Phaser", "Comb Filter", "LP Filter", "HP Filter",
                                     "BP Filter", "Ring Mod", "LoFi", "Color", "Granulator", "Beat Repeat", "Rev Stepper",
                                     "Delay", "Reverb"};
std::string trigger_marker(unsigned pad, unsigned k) {
    return std::string("id=\"") + trigger_names[pad % 16] + " " + char('1' + k) + "\" value=\"";
}
} // namespace

const char* trigger_fx_name(unsigned pad) { return trigger_names[pad % 16]; }

bool read_trigger_fx_state(const std::string& state, TriggerFxState& out) {
    const std::string xml = mpc_state_xml(state);
    if (xml.find("<PluginState>") == std::string::npos) return false;
    bool any = false;
    for (unsigned pad = 0; pad < 16; ++pad) {
        for (unsigned k = 0; k < 3; ++k) {
            const double v = attribute(xml, trigger_marker(pad, k), -1);
            if (v < 0) continue;
            out.values[pad][k] = float(v > 1 ? 1 : v);
            out.found[pad] = any = true;
        }
    }
    return any;
}

std::string write_trigger_fx_state(const std::string& state, const std::array<std::array<float, 3>, 16>& values) {
    std::string xml = mpc_state_xml(state);
    if (xml.find("<PluginState>") == std::string::npos) return "";
    for (unsigned pad = 0; pad < 16; ++pad)
        for (unsigned k = 0; k < 3; ++k) set_attribute(xml, trigger_marker(pad, k), state_xml_double(double(values[pad][k])));
    return mpc_state_with_xml(state, xml);
}

} // namespace melodee
