// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/engine/stock_knob_fx.h"
#include "melodee/shell/mpc_effect_state.h"
#include "melodee/shell/stock_vst2.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace melodee {
namespace {

// How a knob's value shows (read from the stock app's screen at CC 0, 32, 64, 96 and 127): a percentage, the same with
// its sign, a whole number of hundredths, Off / On, a list of choices, or a number from `pts` (the five read: at a
// value between them, straight between their logarithms, or (Lin) straight between them; Exp: pts[0] (pts[4] /
// pts[0])^v exactly) in `format`, "Hz" meaning three figures in Hz or kHz.
enum class Show : uint8_t { None, Percent, Signed, Plain, Switch, List, Lin, Log, Exp, Db40 };
struct Knob {
    const char* label;
    int8_t param;            // its index in the state's values; -1 none
    Show show;
    std::array<float, 5> pts;
    const char* format;
    const char* const* list; // Show::List's choices
    uint8_t count;
};
[[maybe_unused]] constexpr Knob none {"-", -1, Show::None, {}, "", nullptr, 0};
[[maybe_unused]] constexpr Knob pct(const char* label, int param) { return {label, int8_t(param), Show::Percent, {}, "", nullptr, 0}; }
[[maybe_unused]] constexpr Knob sgn(const char* label, int param) { return {label, int8_t(param), Show::Signed, {}, "", nullptr, 0}; }
[[maybe_unused]] constexpr Knob plain(const char* label, int param) { return {label, int8_t(param), Show::Plain, {}, "", nullptr, 0}; }
[[maybe_unused]] constexpr Knob db40(const char* label, int param) { return {label, int8_t(param), Show::Db40, {}, "", nullptr, 0}; }
[[maybe_unused]] constexpr Knob sw(const char* label, int param) { return {label, int8_t(param), Show::Switch, {}, "", nullptr, 0}; }
[[maybe_unused]] constexpr Knob num(const char* label, int param, Show s, std::array<float, 5> p, const char* f) {
    return {label, int8_t(param), s, p, f, nullptr, 0};
}
template <unsigned N> constexpr Knob list(const char* label, int param, const char* const (&c)[N]) {
    return {label, int8_t(param), Show::List, {}, "", c, uint8_t(N)};
}

#include "melodee/engine/stock_knob_fx_table.inc"

// The filters as the stock app's screen shows their Freq: HP 10 x 2000^Freq Hz, LP 22 x (20000 / 22)^Freq Hz, BP
// 55 x (20000 / 55)^Freq Hz (its Resonance a Q of 0.7071 x (20 / 0.7071)^Res); the file types played for them.
constexpr float hp_hz[2] {10, 20000}, lp_hz[2] {22, 20000}, bp_hz[2] {55, 20000};
constexpr int hp_type = 7, lp_type = 3; // High 2, Low 4 (stock's own); BP Filter is its AIR Filter (stock_air.h)

const Knob& knob_of(unsigned fx, unsigned k) { return stock_knob_is_vst2(fx) ? none : knobs[fx][k % 6]; }
// A card VST2 effect's list entry, null none (or not one).
const StockVst2* vst2_of(unsigned fx) {
    const auto& list = stock_vst2_list();
    return stock_knob_is_vst2(fx) && fx - stock_knob_fx_count < list.size() ? &list[fx - stock_knob_fx_count] : nullptr;
}
constexpr StockKnobFx vst2_entry {"VST2", "VST2", StockKnobIcon::Plug, "", "", "", 0, "", 0, EffectKind::None};

// The state's layout: AIR's (its name in 64 bytes, a version and a count, then the values), a list of named values
// (a name's length in 8 bytes, the name, the value) or JUCE's XML (<param id=".." value=".."/>).
enum class Layout { None, Air, Named, Xml };
Layout layout_of(const std::vector<uint8_t>& b) {
    if (b.size() < 16 || std::memcmp(b.data(), "ACVS", 4) != 0) return Layout::None;
    if (std::memcmp(b.data() + 8, "VC2!", 4) == 0) return Layout::Xml;
    if (b[8] == 1) return Layout::Named;
    return b.size() >= 80 ? Layout::Air : Layout::None;
}
constexpr size_t named_from = 29, air_count_at = 76, air_values_at = 80;

// Each named value's place (the value's first byte), in order.
std::vector<size_t> named_places(const std::vector<uint8_t>& b) {
    std::vector<size_t> out;
    for (size_t at = named_from; at + 8 <= b.size();) {
        uint64_t n = 0;
        for (unsigned k = 0; k < 8; ++k) n |= uint64_t(b[at + k]) << (8 * k);
        if (n == 0 || n > 64 || at + 12 + n > b.size()) break;
        out.push_back(at + 8 + size_t(n));
        at += 12 + size_t(n);
    }
    return out;
}

// The XML's values' places (the attribute's text), in order.
std::vector<std::pair<size_t, size_t>> xml_places(const std::string& xml) {
    std::vector<std::pair<size_t, size_t>> out;
    constexpr const char* key = " value=\"";
    for (size_t from = 0;;) {
        const size_t p = xml.find("<param ", from);
        if (p == std::string::npos) break;
        const size_t v = xml.find(key, p);
        if (v == std::string::npos) break;
        const size_t start = v + std::strlen(key), end = xml.find('"', start);
        if (end == std::string::npos) break;
        out.push_back({start, end - start});
        from = end;
    }
    return out;
}

float f32_at(const std::vector<uint8_t>& b, size_t at) { float v; std::memcpy(&v, &b[at], 4); return v; }

std::string number(const char* format, double v) { char t[32]; std::snprintf(t, sizeof t, format, v); return t; }

} // namespace

unsigned stock_knob_list_count() { return stock_knob_fx_count + unsigned(stock_vst2_list().size()); }

const StockKnobFx& stock_knob_fx(unsigned index) { return stock_knob_is_vst2(index) ? vst2_entry : effects[index]; }

int stock_knob_param(unsigned fx, unsigned k) {
    if (k >= 6) return -1;
    if (!stock_knob_is_vst2(fx)) return knob_of(fx, k).param;
    const StockVst2* v = vst2_of(fx);
    return v && v->param[k] >= 0 && unsigned(v->param[k]) < stock_knob_values ? v->param[k] : -1; // past the values kept: none
}

std::string stock_knob_label(unsigned fx, unsigned k) {
    if (k >= 6) return "-";
    if (!stock_knob_is_vst2(fx)) return knob_of(fx, k).label;
    const StockVst2* v = vst2_of(fx);
    return v && stock_knob_param(fx, k) >= 0 ? stock_vst2_label(*v, k) : "-";
}

float stock_knob_from_cc(unsigned fx, unsigned k, int cc) {
    const double v = double(std::lround(std::clamp(cc, 0, 127) * 100.0 / 127.0)) / 100.0; // hundredths of the CC
    const unsigned n = k < 6 && !stock_knob_is_vst2(fx) ? steps[fx][k] : 0;          // a value kept in steps: the nearest
    return n ? float(std::floor(v * n + 0.5) / n) : float(v);
}
std::string stock_knob_text(unsigned fx, unsigned k, float v) {
    if (k >= 6) return "";
    const Knob& p = knob_of(fx, k);
    v = std::clamp(v, 0.0f, 1.0f);
    const long hundredths = std::lround(double(v) * 100);
    switch (p.show) {
    case Show::None: return "";
    case Show::Percent: return std::to_string(hundredths) + " %";
    case Show::Signed: { const long s = 2 * hundredths - 100; return (s > 0 ? "+" : "") + std::to_string(s) + " %"; }
    case Show::Plain: return std::to_string(hundredths);
    case Show::Switch: return v > 0.5f ? "On" : "Off";
    case Show::Db40: return v <= 0 ? std::string("-Inf dB") : number("%.1f dB", 40 * std::log10(double(v))); // a level v^2
    case Show::List: {
        const long c = long(std::floor(double(v) * (p.count - 1) + 0.5)); // half up (Amp Sim's 0.25 of 10: 1x12")
        return p.list[std::clamp<long>(c, 0, p.count - 1)];
    }
    default: break;
    }
    // A number: exact at the five points read, between them as the kind says.
    static constexpr float at[5] {0.0f, 0.25f, 0.5f, 0.76f, 1.0f};
    double x;
    if (p.show == Show::Exp) {
        x = double(p.pts[0]) * std::pow(double(p.pts[4]) / p.pts[0], double(v));
    } else {
        unsigned i = 0;
        while (i < 3 && v > at[i + 1]) ++i;
        const double f = (double(v) - at[i]) / (at[i + 1] - at[i]);
        const double a = p.pts[i], b = p.pts[i + 1];
        x = p.show == Show::Log && a > 0 && b > 0 ? a * std::pow(b / a, f) : a + (b - a) * f;
    }
    if (!std::isfinite(x)) return "+inf s"; // Reverb's Time at its top
    if (std::strcmp(p.format, "Hz") == 0) { // three figures: "55.0 Hz", "240 Hz", "1.05 kHz", "20.0 kHz"
        if (x < 1000) return number(x < 10 ? "%.2f Hz" : x < 100 ? "%.1f Hz" : "%.0f Hz", x);
        return number(x < 10000 ? "%.2f kHz" : "%.1f kHz", x / 1000);
    }
    if (std::strcmp(p.format, "ms") == 0) { // three figures: "10.0 ms", "316 ms", "1.91 s", "10.0 s"
        if (x < 1000) return number(x < 100 ? "%.1f ms" : "%.0f ms", x);
        return number(x < 10000 ? "%.2f s" : "%.1f s", x / 1000);
    }
    return number(p.format, x);
}

float stock_knob_fill(unsigned fx, unsigned k, float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    if (k >= 6 || knob_of(fx, k).show != Show::List || knob_of(fx, k).count < 2) return v;
    const unsigned last = knob_of(fx, k).count - 1u;
    return float(std::clamp(std::floor(double(v) * last + 0.5), 0.0, double(last)) / last); // as stock_knob_text's choice
}

std::array<float, stock_knob_values> stock_knob_defaults(unsigned fx) {
    std::array<float, stock_knob_values> v {};
    read_stock_knob_state(fx, stock_knob_fx(fx).state, v);
    return v;
}

bool read_stock_knob_state(unsigned fx, const std::string& state, std::array<float, stock_knob_values>& values) {
    const auto b = state_base64_decode(state);
    const unsigned count = std::min<unsigned>(stock_knob_fx(fx).count, stock_knob_values);
    switch (layout_of(b)) {
    case Layout::Air: {
        uint32_t n = 0;
        std::memcpy(&n, &b[air_count_at], 4);
        for (unsigned k = 0; k < std::min<unsigned>(n, count) && air_values_at + 4 * k + 4 <= b.size(); ++k)
            values[k] = std::clamp(f32_at(b, air_values_at + 4 * k), 0.0f, 1.0f);
        return true;
    }
    case Layout::Named: {
        const auto places = named_places(b);
        for (unsigned k = 0; k < std::min<unsigned>(unsigned(places.size()), count); ++k) values[k] = std::clamp(f32_at(b, places[k]), 0.0f, 1.0f);
        return true;
    }
    case Layout::Xml: {
        const std::string xml = mpc_state_xml(state);
        const auto places = xml_places(xml);
        for (unsigned k = 0; k < std::min<unsigned>(unsigned(places.size()), count); ++k)
            values[k] = std::clamp(float(std::strtod(xml.c_str() + places[k].first, nullptr)), 0.0f, 1.0f);
        return true;
    }
    case Layout::None: break;
    }
    return false;
}

std::string write_stock_knob_state(unsigned fx, const std::string& state, const std::array<float, stock_knob_values>& values) {
    auto b = state_base64_decode(state);
    const unsigned count = std::min<unsigned>(stock_knob_fx(fx).count, stock_knob_values);
    switch (layout_of(b)) {
    case Layout::Air:
        for (unsigned k = 0; k < count && air_values_at + 4 * k + 4 <= b.size(); ++k) std::memcpy(&b[air_values_at + 4 * k], &values[k], 4);
        return state_base64_encode(b);
    case Layout::Named: {
        const auto places = named_places(b);
        for (unsigned k = 0; k < std::min<unsigned>(unsigned(places.size()), count); ++k) std::memcpy(&b[places[k]], &values[k], 4);
        return state_base64_encode(b);
    }
    case Layout::Xml: {
        std::string xml = mpc_state_xml(state);
        const auto places = xml_places(xml);
        for (unsigned k = std::min<unsigned>(unsigned(places.size()), count); k-- > 0;) // from the end: places stay put
            xml.replace(places[k].first, places[k].second, state_xml_double(double(values[k])));
        return mpc_state_with_xml(state, xml);
    }
    case Layout::None: break;
    }
    return {};
}

int stock_knob_fx_index(const std::string& plugin, const std::string& state) {
    int found = -1;
    float best = 1e9f;
    for (unsigned fx = 0; fx < stock_knob_fx_count; ++fx) {
        if (plugin != effects[fx].plugin) continue;
        // Entries sharing a plug-in: the one whose defaults the values no knob turns match best.
        std::array<float, stock_knob_values> v {}, d = stock_knob_defaults(fx);
        read_stock_knob_state(fx, state, v);
        float off = 0;
        for (unsigned n = 0; n < effects[fx].count && n < stock_knob_values; ++n) {
            bool knobbed = false;
            for (unsigned k = 0; k < 6; ++k) knobbed |= knob_of(fx, k).param == int(n);
            if (!knobbed) off += std::fabs(v[n] - d[n]);
        }
        if (off < best) { best = off; found = int(fx); }
    }
    return found;
}

int stock_knob_filter_type(unsigned fx) {
    const std::string name = stock_knob_fx(fx).plugin;
    return name == "HP Filter" ? hp_type : name == "LP Filter" ? lp_type : 0;
}

float stock_knob_cutoff(unsigned fx, float freq) {
    const std::string name = stock_knob_fx(fx).plugin;
    const auto& r = name == "HP Filter" ? hp_hz : name == "AIR Filter" ? bp_hz : lp_hz;
    const double hz = double(r[0]) * std::pow(double(r[1]) / r[0], double(std::clamp(freq, 0.0f, 1.0f)));
    return float(std::clamp(std::log(hz / 20.0) / std::log(1000.0), 0.0, 1.0)); // the pad filter's 20 Hz x 1000^cutoff
}

float stock_knob_res(unsigned fx, float res) {
    if (std::string(stock_knob_fx(fx).plugin) != "AIR Filter") return res;
    const double q = 0.7071 * std::pow(20.0 / 0.7071, double(std::clamp(res, 0.0f, 1.0f)));
    return float(std::clamp((q - 0.5) / 7.5, 0.0, 1.0)); // Band 4's Q of 0.5 + 7.5 Res for its Q
}

std::array<int16_t, 6> stock_knob_melodee(unsigned fx, const std::array<float, stock_knob_values>& values) {
    std::array<int16_t, 6> out {};
    if (stock_knob_is_vst2(fx)) return out;
    const auto& info = effect_info(stock_knob_fx(fx).melodee);
    for (unsigned q = 0; q < 6; ++q) {
        const auto& pi = info.params[q];
        out[q] = pi.label ? pi.initial : 0;
        const int k = feeds[fx][q]; // the stock knob whose value sets Melodee's parameter q
        const int at = k >= 0 ? stock_knob_param(fx, unsigned(k)) : -1;
        if (!pi.label || at < 0) continue;
        out[q] = int16_t(std::lround(pi.min + (pi.max - pi.min) * double(values[size_t(at)])));
    }
    return out;
}

} // namespace melodee
