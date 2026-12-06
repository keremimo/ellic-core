// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/tape_pages.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>

namespace melodee {

// Four planar stereo tracks sharing a frame timeline, at unity speed and
// one caller-selected sample rate. This is a storage/transport primitive,
// independent of tempo, product gestures and the existing beat-synced Looper.
//
// Storage is a TapePages: either caller arrays (the first constructor, which
// wraps them in resident pages it owns) or pages the caller streams in and
// out (pooled). All calls, including transport changes and access to the
// storage, belong to one owner (normally the audio thread). No allocation,
// locks or I/O after construction. A page that is absent when the tape needs
// it plays as silence, and input to it is lost; both are counted (misses).
// Persistence, monitoring, fades and edit history are the caller's.
class TapeTimeline {
public:
    static constexpr unsigned track_count = 4;
    using Track = TapeTrack;
    using Tracks = std::array<Track, track_count>;

    // The caller allocates and initializes all eight non-overlapping arrays,
    // each `frames` long, and keeps them alive throughout. Allocates the
    // page table here, so construct it off the audio thread.
    TapeTimeline(Tracks tracks, uint32_t frames)
        : owned_(std::make_unique<TapePages>(tracks.data(), track_count, frames)), pages_(*owned_) { init(); }
    // Pages the caller keeps alive throughout, with `track_count` tracks.
    explicit TapeTimeline(TapePages& pages) noexcept : pages_(pages) { init(); }
    TapeTimeline(const TapeTimeline&) = delete;
    TapeTimeline& operator=(const TapeTimeline&) = delete;

    bool valid() const noexcept { return frames_ != 0; }
    uint32_t length() const noexcept { return frames_; }
    uint32_t position() const noexcept { return position_; }
    bool running() const noexcept { return running_; }
    bool recording() const noexcept { return recording_; }
    unsigned track() const noexcept { return track_; }
    TapePages& pages() noexcept { return pages_; }
    const TapePages& pages() const noexcept { return pages_; }
    // Frames that met an absent page: silence played, or input lost.
    uint64_t misses() const noexcept { return misses_; }

    // The end position is a stopped sentinel, never a sample to read/write.
    // Seeking while running is allowed; seeking to the tape end stops.
    bool seek(uint32_t frame) noexcept {
        if (!valid() || frame > frames_) return false;
        position_ = frame;
        if (position_ == frames_) stop();
        return true;
    }
    bool select(unsigned track) noexcept {
        if (track >= track_count) return false;
        track_ = track;
        return true;
    }
    // A track's extent is one past the last frame that may hold audio; it
    // starts at the tape length. Frames at or past it play as silence and
    // are never read, so lazily committed storage (calloc, mmap) stays
    // uncommitted and absent pages are never needed while blank tape plays.
    // Recording a frame extends it. Storage between the extent and a newly
    // recorded frame must be zero.
    bool set_extent(unsigned track, uint32_t frames) noexcept {
        if (track >= track_count || frames > frames_) return false;
        extent_[track] = frames;
        return true;
    }
    uint32_t extent(unsigned track) const noexcept { return track < track_count ? extent_[track] : 0; }
    // Half-open interval [begin, end). Invalid requests leave state intact.
    // Before begin: play forward into the loop. At/past end: the next frame
    // processed enters at begin. Disabling a loop keeps the current position.
    bool set_loop(uint32_t begin, uint32_t end, bool enabled = true) noexcept {
        if (!valid() || begin >= end || end > frames_) return false;
        loop_begin_ = begin;
        loop_end_ = end;
        looping_ = enabled;
        return true;
    }
    void enable_loop(bool enabled) noexcept { looping_ = enabled && valid(); }
    bool looping() const noexcept { return looping_; }
    uint32_t loop_begin() const noexcept { return loop_begin_; }
    uint32_t loop_end() const noexcept { return loop_end_; }

    bool play(bool record = false) noexcept {
        if (!valid()) return false;
        if (looping_ && position_ >= loop_end_) position_ = loop_begin_;
        if (position_ == frames_) return false;
        running_ = true;
        recording_ = record;
        return true;
    }
    void stop() noexcept { running_ = recording_ = false; }

    // Output is the sum of all four tracks BEFORE this frame's write. Input
    // is added to the selected track only while recording; a null input
    // channel is silence. Monitor input separately to avoid feedback.
    // Outputs must be distinct arrays of `count` floats, not overlapping
    // input or track storage. Output is always filled, silent while stopped
    // or after the tape end. No clipping, smoothing or implicit loop fades.
    void process(const float* input_l, const float* input_r,
                 float* output_l, float* output_r, unsigned count) noexcept {
        std::fill(output_l, output_l + count, 0.0f);
        std::fill(output_r, output_r + count, 0.0f);
        unsigned f = 0;
        while (f < count && running_) {
            if (looping_ && position_ >= loop_end_) position_ = loop_begin_;
            // A run inside one page that never wraps or passes the end.
            const uint32_t end = looping_ ? loop_end_ : frames_;
            const uint32_t page = position_ >> TapePages::page_shift;
            const uint32_t offset = position_ & (TapePages::page_frames - 1);
            const uint32_t page_end = uint32_t(std::min<uint64_t>(end, uint64_t(page + 1) << TapePages::page_shift));
            const auto n = unsigned(std::min<uint32_t>(count - f, page_end - position_));
            for (unsigned t = 0; t < track_count; ++t) {
                if (position_ >= extent_[t]) continue;
                const auto readable = unsigned(std::min<uint32_t>(n, extent_[t] - position_));
                const TapePages::Page p = pages_.page(t, page);
                if (!p.left) { misses_ += readable; continue; }
                for (unsigned i = 0; i < readable; ++i) {
                    output_l[f + i] += p.left[offset + i];
                    output_r[f + i] += p.right[offset + i];
                }
            }
            if (recording_) {
                const TapePages::Page p = pages_.page(track_, page);
                if (!p.left) misses_ += n;
                else {
                    if (input_l) for (unsigned i = 0; i < n; ++i) p.left[offset + i] += input_l[f + i];
                    if (input_r) for (unsigned i = 0; i < n; ++i) p.right[offset + i] += input_r[f + i];
                    if (extent_[track_] < position_ + n) extent_[track_] = position_ + n;
                }
            }
            position_ += n;
            f += n;
            if (looping_ && position_ == loop_end_) position_ = loop_begin_;
            else if (position_ == frames_) stop();
        }
    }

    // Copies [frame, frame + count) of a track out of its pages; false when
    // a page in the range is absent.
    bool read(unsigned track, uint32_t frame, unsigned count, float* left, float* right) const noexcept {
        if (track >= track_count || uint64_t(frame) + count > frames_) return false;
        unsigned done = 0;
        while (done < count) {
            const uint32_t at = frame + done;
            const uint32_t offset = at & (TapePages::page_frames - 1);
            const auto n = unsigned(std::min<uint32_t>(count - done, TapePages::page_frames - offset));
            const TapePages::Page p = pages_.page(track, at >> TapePages::page_shift);
            if (!p.left) return false;
            std::copy_n(p.left + offset, n, left + done);
            std::copy_n(p.right + offset, n, right + done);
            done += n;
        }
        return true;
    }

private:
    void init() noexcept {
        frames_ = pages_.valid() && pages_.tracks() == track_count ? pages_.frames() : 0;
        loop_end_ = frames_;
        extent_.fill(frames_);
    }

    std::unique_ptr<TapePages> owned_;
    TapePages& pages_;
    std::array<uint32_t, track_count> extent_ {};
    uint32_t frames_ = 0, position_ = 0, loop_begin_ = 0, loop_end_ = 0;
    uint64_t misses_ = 0;
    unsigned track_ = 0;
    bool running_ = false, recording_ = false, looping_ = false;
};

} // namespace melodee
