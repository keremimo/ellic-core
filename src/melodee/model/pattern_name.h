// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/model/limits.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace melodee {

// Up to name_length - 1 UTF-8 bytes, with a terminating NUL. C0/C1 controls
// and DEL are rejected. Failed assignment leaves the old name unchanged.
class PatternName {
public:
    static constexpr size_t max_bytes = name_length - 1;
    const char* c_str() const { return bytes.data(); }
    bool empty() const { return !bytes[0]; }
    bool set(std::string_view text) {
        if (text.size() > max_bytes) return false;
        for (size_t i = 0; i < text.size();) {
            const auto c = uint8_t(text[i]);
            if (c < 0x20 || c == 0x7f) return false;
            if (c < 0x80) { ++i; continue; }
            unsigned width = 0;
            uint32_t code = 0, least = 0;
            if (c >= 0xc2 && c <= 0xdf) { width = 2; code = c & 0x1f; least = 0x80; }
            else if (c >= 0xe0 && c <= 0xef) { width = 3; code = c & 0x0f; least = 0x800; }
            else if (c >= 0xf0 && c <= 0xf4) { width = 4; code = c & 0x07; least = 0x10000; }
            else return false;
            if (text.size() - i < width) return false;
            for (unsigned k = 1; k < width; ++k) {
                const auto next = uint8_t(text[i + k]);
                if ((next & 0xc0) != 0x80) return false;
                code = (code << 6) | (next & 0x3f);
            }
            if (code < least || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)
                || (code >= 0x80 && code <= 0x9f)) return false;
            i += width;
        }
        std::array<char, name_length> next {};
        std::copy(text.begin(), text.end(), next.begin());
        bytes = next;
        return true;
    }
    bool operator==(const PatternName& other) const { return bytes == other.bytes; }
    bool operator!=(const PatternName& other) const { return !(*this == other); }
private:
    std::array<char, name_length> bytes {};
};

} // namespace melodee
