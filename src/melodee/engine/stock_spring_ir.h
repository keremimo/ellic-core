// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once

// AIR Spring Reverb's spring impulse responses (stock_air.h SpringReverb), read at run time from the stock MPC Sample
// app on the MPC itself (1.4.0.8 or 1.3.0.12), never carried in this code or a release: 266 taps for 48 kHz and up, 244
// for 44.1 kHz, single floats at fixed places in its binary (Air::H3M::SpringReverb's tables: 0x66d46d0 and 0x66d4b00 in
// 1.4.0.8, 0x4af6e10 and 0x4af7240 in 1.3.0.12), each checked against a pinned FNV-1a digest. Until a load succeeds, a SpringReverb runs with no spring (its wet path silent).
namespace melodee::stock {

// Where the stock app is on an MPC Sample.
inline constexpr const char* stock_app_path = "/usr/bin/MPC Sample";

// Reads both responses from the stock app at `path`. True when they are loaded (now or by an earlier call); false,
// with nothing loaded, when the file is missing, short or neither 1.4.0.8's nor 1.3.0.12's. Call before any SpringReverb is prepared:
// a SpringReverb takes the tables when it is prepared.
bool load_spring_ir(const char* path = stock_app_path);
bool spring_ir_loaded();
// The response for a rate above 46 kHz (`high`) or not, and its length; null and 0 when none is loaded.
const float* spring_ir(bool high, int& taps);

} // namespace melodee::stock
