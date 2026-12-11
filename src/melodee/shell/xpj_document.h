// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// An MPC project file's text (.xpj, .xty, once ungzipped) kept whole, to be written back with only what changed:
// the header lines ("ACVS", the app's version, "SerialisableProjectData", "json", the platform), then one JSON
// document. Every number keeps the text it was read with, so what nobody touched is written back as it was; a number
// set here is spelled as the MPC writes one (format_double). The layout is the MPC's: one value a line, no
// indenting, `"key": value`, members in file order. No JUCE: plain data, for the shell and the host tests.
namespace melodee::xpj {

struct Value {
    enum class Kind : uint8_t { Null, False, True, Number, String, Array, Object };
    Kind kind = Kind::Null;
    std::string text;                                   // Number: as written; String: the decoded UTF-8
    std::vector<Value> items;                           // Array
    std::vector<std::pair<std::string, Value>> members; // Object, in file order

    bool is_object() const { return kind == Kind::Object; }
    bool is_array() const { return kind == Kind::Array; }
    bool is_number() const { return kind == Kind::Number; }
    bool is_string() const { return kind == Kind::String; }
    bool is_bool() const { return kind == Kind::True || kind == Kind::False; }
    // A member of an object, or null (not an object, or no such key).
    const Value* find(std::string_view key) const;
    Value* find(std::string_view key);
    double number(double otherwise = 0) const;       // a Number's value
    int64_t integer(int64_t otherwise = 0) const;    // a Number's value, rounded toward zero
    bool boolean(bool otherwise = false) const;
    // Set in place, keeping the member's place: a double as the MPC spells one ("0.0", "0.7079457640647888"); an
    // integer without a point. A Number already holding that value keeps its text.
    void set_number(double value);
    void set_integer(int64_t value);
    void set_bool(bool value);
    void set_string(std::string value);
};

struct Document {
    std::vector<std::string> header; // the lines before the JSON, without their newlines
    Value root;
};

// `text` is the whole file once ungzipped. Empty on success, else why not.
std::string parse(std::string_view text, Document& out);
// The header lines, each with its newline, then the JSON in the MPC's layout (no newline after the last brace).
std::string write(const Document& document);
// A double as the MPC's writer (RapidJSON's) spells it: Grisu2's digits, which read back as the same double but are
// not always the shortest ("0.20000000298023225"), with a ".0" on whole numbers, plain digits from 1e-6 up to below
// 1e21, else an exponent ("1e-7", "1.5e30"). Finite values only, as RapidJSON's Writer takes.
std::string format_double(double value);

} // namespace melodee::xpj
