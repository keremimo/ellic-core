// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/shell/stock_vst2.h"
#include "melodee/shell/xpj_document.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>

namespace melodee {
namespace fs = std::filesystem;
namespace {

std::atomic<const std::vector<StockVst2>*> listed {nullptr};
std::mutex scanning;

std::string text_of(const xpj::Value* v) { return v && v->is_string() ? v->text : std::string(); }

// plugin.json's "uid": a number, "0x" and hex digits, decimal digits, or a four-character code.
int64_t uid_of(const xpj::Value* v) {
    if (!v) return 0;
    if (v->is_number()) return v->integer();
    if (!v->is_string()) return 0;
    const std::string& s = v->text;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) return int64_t(std::strtoll(s.c_str() + 2, nullptr, 16));
    if (!s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) return int64_t(std::strtoll(s.c_str(), nullptr, 10));
    if (s.size() == 4) {
        uint32_t code = 0;
        for (char c : s) code = code << 8 | uint8_t(c);
        return int64_t(int32_t(code));
    }
    return 0;
}

// "knobs" or "shiftKnobs": up to three, each {"parameter": n, "label": ".."}; a knob with no whole parameter of 0 or
// more has none.
void knobs_of(const xpj::Value* list, StockVst2& out, unsigned first) {
    for (unsigned k = 0; k < 3; ++k) {
        out.param[first + k] = -1;
        out.label[first + k].clear();
        if (!list || !list->is_array() || k >= list->items.size()) continue;
        const xpj::Value& knob = list->items[k];
        const xpj::Value* p = knob.find("parameter");
        if (!p || !p->is_number() || p->text.find_first_of(".eE") != std::string::npos || p->integer() < 0) continue;
        out.param[first + k] = int(std::min<int64_t>(p->integer(), 0x7fffffff));
        out.label[first + k] = text_of(knob.find("label"));
    }
}

int compare_names(const std::string& a, const std::string& b) {
    for (size_t n = 0; n < std::min(a.size(), b.size()); ++n) {
        const int x = std::tolower(uint8_t(a[n])), y = std::tolower(uint8_t(b[n]));
        if (x != y) return x < y ? -1 : 1;
    }
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    return a.compare(b);
}

// The library's place under "VST2 Plugins": its folder and file.
std::string tail_of(const std::string& path) {
    const std::string mark = "/VST2 Plugins/";
    const size_t at = path.rfind(mark);
    return at == std::string::npos ? std::string() : path.substr(at + mark.size());
}

} // namespace

bool read_stock_vst2(const std::string& folder, StockVst2& out) {
    out = StockVst2 {};
    std::ifstream in(fs::path(folder) / "plugin.json", std::ios::binary);
    if (!in) return false;
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    xpj::Document json;
    if (!xpj::parse(text, json).empty() || !json.root.is_object()) return false;
    const xpj::Value& j = json.root;
    const xpj::Value* instrument = j.find("isInstrument");
    const bool is_instrument = instrument && instrument->is_bool() ? instrument->boolean() : text_of(j.find("kind")) != "effect";
    if (is_instrument) return false; // the stock app lists effects only
    std::string file = text_of(j.find("file64"));
    if (file.empty()) file = text_of(j.find("file"));
    std::error_code error;
    if (file.empty() || !fs::is_regular_file(fs::path(folder) / file, error)) return false;
    out.folder = fs::path(folder).filename().string();
    out.path = (fs::path(folder) / file).string();
    out.name = text_of(j.find("name"));
    if (out.name.empty()) return false;
    out.maker = text_of(j.find("manufacturer"));
    out.version = text_of(j.find("version"));
    out.uid = uid_of(j.find("uid"));
    if (const auto* v = j.find("numInputs"); v && v->is_number()) out.inputs = int(v->integer());
    if (const auto* v = j.find("numOutputs"); v && v->is_number()) out.outputs = int(v->integer());
    out.short_name = text_of(j.find("shortName"));
    if (out.short_name.empty()) out.short_name = out.name.substr(0, 12); // the stock app's: the name's first 12
    const xpj::Value* knobs = j.find("knobs");
    const xpj::Value* shift = j.find("shiftKnobs");
    if (knobs || shift) { // either given: both read, a list not given having no knobs
        knobs_of(knobs, out, 0);
        knobs_of(shift, out, 3);
    }
    return true;
}

std::vector<StockVst2> stock_vst2_listed(const std::vector<std::string>& folders) {
    std::vector<StockVst2> out;
    for (const auto& folder : folders) {
        StockVst2 fx;
        if (read_stock_vst2(folder, fx)) out.push_back(std::move(fx));
    }
    std::stable_sort(out.begin(), out.end(), [](const StockVst2& a, const StockVst2& b) { return compare_names(a.name, b.name) < 0; });
    // One entry a name, as the stock app keeps them.
    out.erase(std::unique(out.begin(), out.end(), [](const StockVst2& a, const StockVst2& b) { return a.name == b.name; }), out.end());
    if (out.size() > 200) out.resize(200); // Knob FX's list keeps an entry in a byte, after the 28
    return out;
}

const std::vector<StockVst2>& stock_vst2_scan(const std::string& card_top) {
    if (const auto* list = listed.load(std::memory_order_acquire); list || card_top.empty()) return stock_vst2_list();
    std::lock_guard<std::mutex> held(scanning);
    if (!listed.load(std::memory_order_acquire)) {
        std::vector<std::string> folders;
        std::error_code error;
        for (fs::directory_iterator it(fs::path(card_top) / "VST2 Plugins", error), end; !error && it != end; it.increment(error))
            if (it->is_directory(error)) folders.push_back(it->path().string());
        listed.store(new std::vector<StockVst2>(stock_vst2_listed(folders)), std::memory_order_release); // kept for good
    }
    return stock_vst2_list();
}

const std::vector<StockVst2>& stock_vst2_list() {
    static const std::vector<StockVst2> none;
    const auto* list = listed.load(std::memory_order_acquire);
    return list ? *list : none;
}

int stock_vst2_find(const std::string& path) {
    const auto& list = stock_vst2_list();
    for (size_t n = 0; n < list.size(); ++n)
        if (list[n].path == path) return int(n);
    const std::string tail = tail_of(path);
    if (tail.empty()) return -1;
    for (size_t n = 0; n < list.size(); ++n)
        if (tail_of(list[n].path) == tail) return int(n);
    return -1;
}

std::string stock_vst2_label(const StockVst2& fx, unsigned k) {
    if (k >= 6 || fx.param[k] < 0) return "-";
    return fx.label[k].empty() ? "Param " + std::to_string(fx.param[k] + 1) : fx.label[k];
}

bool read_vst2_fxb_values(const std::vector<uint8_t>& b, int program, std::vector<float>& values) {
    auto u32 = [&](size_t at) { return uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3]; };
    auto magic = [&](size_t at, const char* m) { return at + 4 <= b.size() && std::memcmp(&b[at], m, 4) == 0; };
    // A program block: 'CcnK', size, 'FxCk', version, id, its version, the count, a 28-byte name, then the values.
    auto program_at = [&](size_t at) {
        if (!magic(at, "CcnK") || !magic(at + 8, "FxCk") || at + 56 > b.size()) return false;
        const uint32_t count = u32(at + 24);
        if (count > (b.size() - at - 56) / 4) return false;
        values.resize(count);
        for (uint32_t n = 0; n < count; ++n) {
            const uint32_t bits = u32(at + 56 + 4 * n);
            std::memcpy(&values[n], &bits, 4);
        }
        return true;
    };
    values.clear();
    if (magic(0, "CcnK") && magic(8, "FxCk")) return program_at(0);
    if (!magic(0, "CcnK") || !magic(8, "FxBk") || b.size() < 156 + 56) return false;
    const uint32_t programs = u32(24);
    const uint32_t count = u32(156 + 24);
    const size_t length = 56 + size_t(count) * 4;
    if (program < 0 || uint32_t(program) >= std::max<uint32_t>(programs, 1)) program = 0;
    return program_at(156 + size_t(program) * length);
}

} // namespace melodee
