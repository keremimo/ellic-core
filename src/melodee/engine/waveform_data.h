// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <cstdint>
#include <limits>

namespace melodee {

constexpr unsigned signed_wave_columns = 512;

// Actual signed samples, not an absolute envelope. First/last positions are
// the caller's bin boundaries; extrema positions are absolute source frames.
// Empty bins have no samples (including when there are fewer frames than bins).
struct SignedWaveBin {
    float first = 0, last = 0, min = 0, max = 0;
    uint32_t min_frame = std::numeric_limits<uint32_t>::max();
    uint32_t max_frame = std::numeric_limits<uint32_t>::max();
    bool empty() const { return min_frame == std::numeric_limits<uint32_t>::max(); }
};

enum class WaveformError { None, InvalidRange, NonFinite };

// Non-audio/render thread analysis: no allocation, I/O or rate conversion.
// Add frames in chronological order. Equal extrema keep their earliest frame;
// finite values beyond full scale are kept unchanged. UINT32_MAX is reserved
// for empty, so the largest source-frame index is UINT32_MAX - 1.
// On error the bin is unchanged.
WaveformError signed_wave_add(SignedWaveBin& bin, float value, uint32_t frame);

// Merge two chronological bins (earlier, then later), including empty bins.
// Inputs must be valid bins produced by this API; their intervals belong to
// the caller. First/last remain the outermost actual samples.
SignedWaveBin signed_wave_merge(const SignedWaveBin& earlier, const SignedWaveBin& later);

// Add a sequential block into caller-initialized bins (SignedWaveBin {}).
// [first_frame, first_frame + frames) and [from, to) are source frames, end
// exclusive. Only their overlap is read. Bin c owns frames with
// floor((frame - from) * columns / (to - from)) == c; some bins may be empty.
// Blocks must arrive in chronological, non-overlapping order. Each channel
// is reduced separately with the same bounds. columns is 1..512.
// Invalid arguments or a non-finite value in the overlap leave ALL bins
// unchanged for this block; an empty overlap succeeds without changing them.
WaveformError signed_wave_reduce(const float* samples, uint32_t first_frame, uint32_t frames,
                                uint32_t from, uint32_t to, SignedWaveBin* bins, unsigned columns);

} // namespace melodee
