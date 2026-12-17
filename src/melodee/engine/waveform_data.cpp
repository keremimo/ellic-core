// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/engine/waveform_data.h"
#include <algorithm>
#include <cmath>

namespace melodee {
namespace {

void add(SignedWaveBin& bin, float value, uint32_t frame) {
    if (bin.empty()) {
        bin.first = bin.last = bin.min = bin.max = value;
        bin.min_frame = bin.max_frame = frame;
        return;
    }
    bin.last = value;
    if (value < bin.min || (value == bin.min && frame < bin.min_frame)) {
        bin.min = value; bin.min_frame = frame;
    }
    if (value > bin.max || (value == bin.max && frame < bin.max_frame)) {
        bin.max = value; bin.max_frame = frame;
    }
}

} // namespace

WaveformError signed_wave_add(SignedWaveBin& bin, float value, uint32_t frame) {
    if (frame == std::numeric_limits<uint32_t>::max()) return WaveformError::InvalidRange;
    if (!std::isfinite(value)) return WaveformError::NonFinite;
    add(bin, value, frame);
    return WaveformError::None;
}

SignedWaveBin signed_wave_merge(const SignedWaveBin& earlier, const SignedWaveBin& later) {
    if (earlier.empty()) return later;
    if (later.empty()) return earlier;
    SignedWaveBin out = earlier;
    out.last = later.last;
    if (later.min < out.min || (later.min == out.min && later.min_frame < out.min_frame)) {
        out.min = later.min; out.min_frame = later.min_frame;
    }
    if (later.max > out.max || (later.max == out.max && later.max_frame < out.max_frame)) {
        out.max = later.max; out.max_frame = later.max_frame;
    }
    return out;
}

WaveformError signed_wave_reduce(const float* samples, uint32_t first_frame, uint32_t frames,
                                uint32_t from, uint32_t to, SignedWaveBin* bins, unsigned columns) {
    const uint64_t end = uint64_t(first_frame) + frames;
    if (!bins || (!samples && frames) || !columns || columns > signed_wave_columns || from >= to
        || end > std::numeric_limits<uint32_t>::max()) return WaveformError::InvalidRange;
    const uint32_t begin = std::max(first_frame, from), stop = uint32_t(std::min<uint64_t>(end, to));
    for (uint32_t frame = begin; frame < stop; ++frame)
        if (!std::isfinite(samples[frame - first_frame])) return WaveformError::NonFinite;
    for (uint32_t frame = begin; frame < stop; ++frame) {
        const unsigned column = unsigned(uint64_t(frame - from) * columns / (to - from));
        add(bins[column], samples[frame - first_frame], frame);
    }
    return WaveformError::None;
}

} // namespace melodee
