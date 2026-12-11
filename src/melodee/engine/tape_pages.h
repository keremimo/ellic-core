// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

namespace melodee {

struct TapeTrack { float* left = nullptr; float* right = nullptr; };

// The storage under a TapeTimeline: each track cut into pages of
// `page_frames`, each page either mapped to a slot of memory or absent.
//
// Resident: every page maps onto caller arrays (`frames` long each, alive
// throughout), so the whole tape is in memory, as a plain array would be.
// Pooled: a fixed pool of slots (zeroed at construction) and nothing mapped;
// a pager thread keeps the pages near the playhead mapped and streams the
// rest from files, so memory stays bounded however long the tape.
//
// Two sides. The owner (normally the audio thread) reads the page table and
// reads and writes mapped pages, and calls pass() after each block it
// processes; it never allocates, locks or waits. The pager (one thread, or
// the owner while nothing else runs) maps and unmaps pages. A slot it
// unmaps is reused only after the owner has passed twice since, so a page
// the owner looked up a moment earlier is never refilled under it. Slots
// the owner marked unsaved (their changes are not on file yet) are never
// unmapped until the pager clears the mark.
class TapePages {
public:
    static constexpr unsigned page_shift = 14;
    static constexpr uint32_t page_frames = 1u << page_shift;
    static constexpr int32_t absent = -1;
    struct Page { float* left = nullptr; float* right = nullptr; };

    // Resident over caller arrays; invalid when any array is missing.
    TapePages(const TapeTrack* tracks, unsigned track_count, uint32_t frames) : tracks_(track_count), frames_(frames) {
        for (unsigned t = 0; t < track_count; ++t) if (!tracks || !tracks[t].left || !tracks[t].right) frames_ = 0;
        if (!init(track_count * pages())) return;
        for (unsigned t = 0; t < track_count; ++t) {
            for (uint32_t p = 0; p < pages(); ++p) {
                const int32_t s = int32_t(t * pages() + p);
                slot_[size_t(s)] = {tracks[t].left + size_t(p) * page_frames, tracks[t].right + size_t(p) * page_frames};
                table_[size_t(s)].store(s, std::memory_order_relaxed);
            }
        }
    }

    // Pooled: `slots` zeroed pages of memory, nothing mapped.
    TapePages(unsigned track_count, uint32_t frames, unsigned slots) : tracks_(track_count), frames_(frames) {
        if (!slots || !init(slots)) { frames_ = 0; return; }
        pool_.reset(static_cast<float*>(std::calloc(size_t(slots) * page_frames * 2, sizeof(float))));
        if (!pool_) { frames_ = 0; return; }
        free_.reserve(slots);
        retired_.reserve(slots);
        for (unsigned s = slots; s-- > 0;) {
            float* base = pool_.get() + size_t(s) * page_frames * 2;
            slot_[s] = {base, base + page_frames};
            free_.push_back(int32_t(s));
        }
        pooled_ = true;
    }
    TapePages(const TapePages&) = delete;
    TapePages& operator=(const TapePages&) = delete;

    bool valid() const noexcept { return frames_ != 0; }
    bool pooled() const noexcept { return pooled_; }
    unsigned tracks() const noexcept { return tracks_; }
    uint32_t frames() const noexcept { return frames_; }
    uint32_t pages() const noexcept { return (frames_ + page_frames - 1) >> page_shift; }
    unsigned slots() const noexcept { return slots_; }
    // Frames of tape on page `p` (the last page may be short).
    uint32_t page_length(uint32_t p) const noexcept {
        const uint64_t begin = uint64_t(p) << page_shift;
        return begin >= frames_ ? 0 : uint32_t(std::min<uint64_t>(page_frames, frames_ - begin));
    }

    // ---- owner side
    Page page(unsigned track, uint32_t page) const noexcept {
        if (track >= tracks_ || page >= pages()) return {};
        const int32_t s = table_[index(track, page)].load(std::memory_order_acquire);
        return s == absent ? Page {} : slot_[size_t(s)];
    }
    // Changes to this mapped page did not reach the pager's queue.
    void mark_unsaved(unsigned track, uint32_t page) noexcept {
        if (track >= tracks_ || page >= pages()) return;
        const int32_t s = table_[index(track, page)].load(std::memory_order_acquire);
        if (s != absent) unsaved_[size_t(s)].store(1, std::memory_order_release);
    }
    // After each processed block: nothing looked up before now is still in use.
    void pass() noexcept { passes_.fetch_add(1, std::memory_order_seq_cst); }
    uint64_t passes() const noexcept { return passes_.load(std::memory_order_seq_cst); }

    // ---- pager side
    int32_t mapped(unsigned track, uint32_t page) const noexcept {
        return track < tracks_ && page < pages() ? table_[index(track, page)].load(std::memory_order_relaxed) : absent;
    }
    Page slot(int32_t s) const noexcept { return s >= 0 && unsigned(s) < slots_ ? slot_[size_t(s)] : Page {}; }
    bool unsaved(int32_t s) const noexcept { return s >= 0 && unsigned(s) < slots_ && unsaved_[size_t(s)].load(std::memory_order_acquire); }
    void clear_unsaved(int32_t s) noexcept { if (s >= 0 && unsigned(s) < slots_) unsaved_[size_t(s)].store(0, std::memory_order_release); }

    // A slot to fill, or absent when every slot is mapped or still retiring.
    int32_t take() noexcept {
        collect();
        if (free_.empty()) return absent;
        const int32_t s = free_.back();
        free_.pop_back();
        return s;
    }
    // Gives back a taken slot that was not published.
    void give_back(int32_t s) { if (s >= 0 && unsigned(s) < slots_) free_.push_back(s); }
    // Maps a filled slot; the owner sees its contents from its next lookup.
    bool publish(unsigned track, uint32_t page, int32_t s) noexcept {
        if (!pooled_ || track >= tracks_ || page >= pages() || s < 0 || unsigned(s) >= slots_) return false;
        if (table_[index(track, page)].load(std::memory_order_relaxed) != absent) return false;
        clear_unsaved(s);
        table_[index(track, page)].store(s, std::memory_order_release);
        return true;
    }
    // Unmaps a page; its slot is reused once the owner has passed twice.
    // Refused for an unsaved slot, and in resident storage.
    bool retire(unsigned track, uint32_t page) {
        const int32_t s = mapped(track, page);
        if (!pooled_ || s == absent || unsaved(s)) return false;
        table_[index(track, page)].store(absent, std::memory_order_seq_cst);
        retired_.push_back({s, passes()});
        return true;
    }
    // The owner is known to be idle (no audio running): retiring slots are free now.
    void reclaim() {
        for (const auto& r : retired_) free_.push_back(r.slot);
        retired_.clear();
    }
    unsigned free_slots() noexcept { collect(); return unsigned(free_.size()); }

private:
    struct Retired { int32_t slot; uint64_t stamp; };
    struct FreeDeleter { void operator()(float* p) const { std::free(p); } };

    bool init(unsigned slots) {
        if (!valid() || !slots) return false;
        slots_ = slots;
        table_.reset(new std::atomic<int32_t>[size_t(tracks_) * pages()]);
        for (size_t i = 0; i < size_t(tracks_) * pages(); ++i) table_[i].store(absent, std::memory_order_relaxed);
        slot_.reset(new Page[slots]);
        unsaved_.reset(new std::atomic<uint8_t>[slots]());
        return true;
    }
    size_t index(unsigned track, uint32_t page) const noexcept { return size_t(track) * pages() + page; }
    void collect() {
        const uint64_t now = passes();
        size_t keep = 0;
        for (const auto& r : retired_) {
            if (now >= r.stamp + 2) free_.push_back(r.slot);
            else retired_[keep++] = r;
        }
        retired_.resize(keep);
    }

    unsigned tracks_ = 0, slots_ = 0;
    uint32_t frames_ = 0;
    bool pooled_ = false;
    std::unique_ptr<std::atomic<int32_t>[]> table_;
    std::unique_ptr<Page[]> slot_;
    std::unique_ptr<std::atomic<uint8_t>[]> unsaved_;
    std::unique_ptr<float, FreeDeleter> pool_;
    std::atomic<uint64_t> passes_ {0};
    std::vector<int32_t> free_;
    std::vector<Retired> retired_;
};

} // namespace melodee
