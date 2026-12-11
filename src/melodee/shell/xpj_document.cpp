// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/shell/xpj_document.h"
#include "melodee/shell/rapidjson_dtoa.h"
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace melodee::xpj {

const Value* Value::find(std::string_view key) const {
    if (kind != Kind::Object) return nullptr;
    for (const auto& member : members)
        if (member.first == key) return &member.second;
    return nullptr;
}

Value* Value::find(std::string_view key) {
    return const_cast<Value*>(static_cast<const Value*>(this)->find(key));
}

double Value::number(double otherwise) const {
    if (kind != Kind::Number) return otherwise;
    return std::strtod(text.c_str(), nullptr);
}

int64_t Value::integer(int64_t otherwise) const {
    if (kind != Kind::Number) return otherwise;
    if (text.find_first_of(".eE") == std::string::npos) return std::strtoll(text.c_str(), nullptr, 10);
    return int64_t(std::strtod(text.c_str(), nullptr));
}

bool Value::boolean(bool otherwise) const {
    return kind == Kind::True ? true : kind == Kind::False ? false : otherwise;
}

void Value::set_number(double value) {
    if (kind == Kind::Number && text.find_first_of(".eE") != std::string::npos && number() == value
        && std::signbit(number()) == std::signbit(value))
        return;
    kind = Kind::Number;
    text = format_double(value);
}

void Value::set_integer(int64_t value) {
    if (kind == Kind::Number && text.find_first_of(".eE") == std::string::npos && integer() == value) return;
    kind = Kind::Number;
    text = std::to_string(value);
}

void Value::set_bool(bool value) { kind = value ? Kind::True : Kind::False; }

void Value::set_string(std::string value) {
    kind = Kind::String;
    text = std::move(value);
}

// RapidJSON's Writer: Grisu2 digits, then Prettify (rapidjson_dtoa.h).
std::string format_double(double value) {
    char buffer[25];
    return std::string(buffer, rapidjson::dtoa(value, buffer));
}

namespace {

struct Parser {
    std::string_view text;
    size_t at = 0;
    std::string error;

    void space() {
        while (at < text.size() && (text[at] == ' ' || text[at] == '\n' || text[at] == '\r' || text[at] == '\t')) ++at;
    }
    bool fail(const char* why) {
        if (error.empty()) error = std::string(why) + " at byte " + std::to_string(at);
        return false;
    }
    bool literal(const char* word, Value::Kind kind, Value& out) {
        const size_t n = std::strlen(word);
        if (text.compare(at, n, word) != 0) return fail("unknown word");
        at += n;
        out.kind = kind;
        return true;
    }
    static void put_utf8(std::string& out, uint32_t code) {
        if (code < 0x80) out += char(code);
        else if (code < 0x800) { out += char(0xc0 | code >> 6); out += char(0x80 | (code & 0x3f)); }
        else if (code < 0x10000) { out += char(0xe0 | code >> 12); out += char(0x80 | (code >> 6 & 0x3f)); out += char(0x80 | (code & 0x3f)); }
        else { out += char(0xf0 | code >> 18); out += char(0x80 | (code >> 12 & 0x3f)); out += char(0x80 | (code >> 6 & 0x3f)); out += char(0x80 | (code & 0x3f)); }
    }
    bool hex4(uint32_t& code) {
        if (at + 4 > text.size()) return fail("short \\u escape");
        code = 0;
        for (int n = 0; n < 4; ++n) {
            const char c = text[at++];
            code <<= 4;
            if (c >= '0' && c <= '9') code |= uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') code |= uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') code |= uint32_t(c - 'A' + 10);
            else return fail("bad \\u escape");
        }
        return true;
    }
    bool string(std::string& out) {
        ++at; // the opening quote
        while (at < text.size()) {
            const char c = text[at++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (at >= text.size()) break;
            const char e = text[at++];
            switch (e) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                uint32_t code = 0;
                if (!hex4(code)) return false;
                if (code >= 0xd800 && code < 0xdc00 && at + 6 <= text.size() && text[at] == '\\' && text[at + 1] == 'u') {
                    at += 2;
                    uint32_t low = 0;
                    if (!hex4(low)) return false;
                    code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
                }
                put_utf8(out, code);
                break;
            }
            default: return fail("bad escape");
            }
        }
        return fail("unterminated string");
    }
    bool number(Value& out) {
        const size_t start = at;
        if (text[at] == '-') ++at;
        while (at < text.size() && (std::isdigit(static_cast<unsigned char>(text[at])) || text[at] == '.' || text[at] == 'e'
                                    || text[at] == 'E' || text[at] == '+' || text[at] == '-'))
            ++at;
        if (at == start) return fail("bad number");
        out.kind = Value::Kind::Number;
        out.text = std::string(text.substr(start, at - start));
        return true;
    }
    bool value(Value& out, int depth) {
        if (depth > 256) return fail("too deep");
        space();
        if (at >= text.size()) return fail("unexpected end");
        const char c = text[at];
        if (c == '{') {
            out.kind = Value::Kind::Object;
            ++at;
            space();
            if (at < text.size() && text[at] == '}') { ++at; return true; }
            while (true) {
                space();
                if (at >= text.size() || text[at] != '"') return fail("expected a key");
                std::string key;
                if (!string(key)) return false;
                space();
                if (at >= text.size() || text[at] != ':') return fail("expected ':'");
                ++at;
                out.members.emplace_back(std::move(key), Value {});
                if (!value(out.members.back().second, depth + 1)) return false;
                space();
                if (at < text.size() && text[at] == ',') { ++at; continue; }
                if (at < text.size() && text[at] == '}') { ++at; return true; }
                return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            out.kind = Value::Kind::Array;
            ++at;
            space();
            if (at < text.size() && text[at] == ']') { ++at; return true; }
            while (true) {
                out.items.emplace_back();
                if (!value(out.items.back(), depth + 1)) return false;
                space();
                if (at < text.size() && text[at] == ',') { ++at; continue; }
                if (at < text.size() && text[at] == ']') { ++at; return true; }
                return fail("expected ',' or ']'");
            }
        }
        if (c == '"') { out.kind = Value::Kind::String; return string(out.text); }
        if (c == 't') return literal("true", Value::Kind::True, out);
        if (c == 'f') return literal("false", Value::Kind::False, out);
        if (c == 'n') return literal("null", Value::Kind::Null, out);
        return number(out);
    }
};

void escape(const std::string& s, std::string& out) {
    static const char hex[] = "0123456789ABCDEF";
    out += '"';
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (u < 0x20) { out += "\\u00"; out += hex[u >> 4]; out += hex[u & 15]; }
            else out += c;
        }
    }
    out += '"';
}

void emit(const Value& v, std::string& out) {
    switch (v.kind) {
    case Value::Kind::Null: out += "null"; break;
    case Value::Kind::False: out += "false"; break;
    case Value::Kind::True: out += "true"; break;
    case Value::Kind::Number: out += v.text; break;
    case Value::Kind::String: escape(v.text, out); break;
    case Value::Kind::Array:
        if (v.items.empty()) { out += "[]"; break; }
        out += "[\n";
        for (size_t n = 0; n < v.items.size(); ++n) {
            if (n) out += ",\n";
            emit(v.items[n], out);
        }
        out += "\n]";
        break;
    case Value::Kind::Object:
        if (v.members.empty()) { out += "{}"; break; }
        out += "{\n";
        for (size_t n = 0; n < v.members.size(); ++n) {
            if (n) out += ",\n";
            escape(v.members[n].first, out);
            out += ": ";
            emit(v.members[n].second, out);
        }
        out += "\n}";
        break;
    }
}

} // namespace

std::string parse(std::string_view text, Document& out) {
    out = Document {};
    const size_t brace = text.find('{');
    if (brace == std::string_view::npos) return "no JSON in the file";
    size_t line = 0;
    while (line < brace) {
        size_t end = text.find('\n', line);
        if (end == std::string_view::npos || end > brace) end = brace;
        out.header.emplace_back(text.substr(line, end - line));
        line = end + 1;
    }
    Parser p {text, brace, {}};
    if (!p.value(out.root, 0)) return p.error;
    p.space();
    while (p.at < text.size() && text[p.at] == '\0') ++p.at; // some files end in NUL bytes
    if (p.at != text.size()) return "text after the JSON at byte " + std::to_string(p.at);
    return {};
}

std::string write(const Document& document) {
    std::string out;
    for (const auto& line : document.header) out += line + "\n";
    emit(document.root, out);
    return out;
}

} // namespace melodee::xpj
