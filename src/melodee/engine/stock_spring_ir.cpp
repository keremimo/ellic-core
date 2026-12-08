// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/engine/stock_spring_ir.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace melodee::stock {
namespace {

struct Table {
    long offset;     // file offset in the stock app (its first LOAD segment maps offset = address)
    int taps;
    uint64_t digest; // FNV-1a 64 of the table's bytes
};
constexpr Table high_table {0x66d46d0, 266, 0x012ecf109f953dd5ull};
constexpr Table low_table {0x66d4b00, 244, 0xb546452c498c4025ull};
// The same tables, byte for byte, in each stock app known: 1.4.0.8 first, then 1.3.0.12 (0x4af6e10, 0x4af7240).
constexpr long offsets[][2] {{high_table.offset, low_table.offset}, {0x4af6e10, 0x4af7240}};

float high_ir[266];
float low_ir[244];
std::atomic<bool> loaded {false};
std::mutex load_lock;

uint64_t fnv1a(const unsigned char* p, std::size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (std::size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

bool read_table(std::FILE* f, const Table& t, long offset, float* out) {
    unsigned char bytes[266 * 4];
    const std::size_t size = std::size_t(t.taps) * 4;
    if (std::fseek(f, offset, SEEK_SET) != 0 || std::fread(bytes, 1, size, f) != size) return false;
    if (fnv1a(bytes, size) != t.digest) return false;
    std::memcpy(out, bytes, size); // little-endian floats, as on the MPC and every host the core builds for
    return true;
}

} // namespace

bool load_spring_ir(const char* path) {
    std::lock_guard<std::mutex> lock(load_lock);
    if (loaded.load(std::memory_order_acquire)) return true;
    std::FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    float high[266], low[244];
    bool ok = false;
    for (const auto& at : offsets)
        if ((ok = read_table(f, high_table, at[0], high) && read_table(f, low_table, at[1], low))) break;
    std::fclose(f);
    if (!ok) return false;
    std::memcpy(high_ir, high, sizeof high);
    std::memcpy(low_ir, low, sizeof low);
    loaded.store(true, std::memory_order_release);
    return true;
}

bool spring_ir_loaded() { return loaded.load(std::memory_order_acquire); }

const float* spring_ir(bool high, int& taps) {
    if (!spring_ir_loaded()) { taps = 0; return nullptr; }
    taps = high ? high_table.taps : low_table.taps;
    return high ? high_ir : low_ir;
}

} // namespace melodee::stock
