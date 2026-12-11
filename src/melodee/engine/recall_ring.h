// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/dsp.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <new>

// Audio Recall (Shift + Sample Record): the input source, always going into
// a ring, so the last stretch (Settings' Recall length: 25 s to 4 min) can be
// taken back after it was played. The audio thread writes every block; other
// threads copy the last stretch out while it keeps going. The ring holds a
// second more than is ever copied, so the oldest frames copied are never the
// ones being overwritten during the copy (it takes a few milliseconds); a copy
// checks afterwards that the writer stayed clear, and says so when it did not.
// Kept as it comes, at the device's rate (never converted); frames counted at
// rate(). Made at start for 25 s at the highest rate (26 s of stereo float,
// 20 MB). Another length is made by the service thread (make(), at the
// device's rate, zeroed there so the audio thread never faults its pages in)
// and taken by the audio thread at its next block: what was held before is
// not recalled with it. The one let go is freed by the service thread
// (tidy()) once no copy reads it.
namespace melodee {

class RecallRing {
public:
    static constexpr uint32_t default_seconds = 25, longest_seconds = 240;

    // `buffer` false: none made (a print host's); write() then keeps nothing, copies find nothing and make() makes none.
    explicit RecallRing(bool buffer = true) : lean(!buffer) {
        if (buffer) {
            ring = new Buffer(default_seconds, (default_seconds + 1) * uint32_t(dsp::max_rate));
            if (!ring->left || !ring->right) { delete ring; ring = nullptr; }
            in_use.store(ring, std::memory_order_seq_cst);
        }
        set_rate(dsp::sample_rate());
    }
    ~RecallRing() { delete ring; delete next.load(); delete done.load(); }
    RecallRing(const RecallRing&) = delete;
    RecallRing& operator=(const RecallRing&) = delete;

    // Audio thread. A ring made since the last block is taken first.
    void write(const float* l, const float* r, unsigned n) {
        if (next.load(std::memory_order_relaxed))
            if (Buffer* made = next.exchange(nullptr, std::memory_order_acq_rel)) take(made);
        Buffer* b = ring;
        if (!b) return;
        uint64_t at = written_.load(std::memory_order_relaxed);
        uint32_t i = uint32_t(at % held);
        for (unsigned f = 0; f < n; ++f) {
            b->left[i] = l[f]; b->right[i] = r[f];
            if (++i == held) i = 0;
        }
        written_.store(at + n, std::memory_order_release);
    }
    // Audio thread: the device's rate changed; what came before is not recalled with it.
    void set_rate(float device) {
        unsigned now = std::max(8000u, unsigned(std::lround(device)));
        restart();
        rate_.store(now, std::memory_order_release);
        held = ring ? held_of(*ring, now) : 0;
        reach_.store(held > now ? held - now : 0, std::memory_order_release);
    }
    // Any thread: the frames' rate (the device's).
    unsigned rate() const { return rate_.load(std::memory_order_acquire); }
    // Audio thread: the source changed, so what came before is not recalled with it.
    void restart() { since_.store(written_.load(std::memory_order_relaxed), std::memory_order_release); }

    // Any thread: frames there are to recall, up to the ring's length, at rate().
    uint32_t filled() const {
        uint64_t w = written_.load(std::memory_order_acquire), s = since_.load(std::memory_order_acquire);
        return uint32_t(std::min<uint64_t>(w - std::min(w, s), reach_.load(std::memory_order_acquire)));
    }
    // Any thread: the length of the ring in use, in seconds (what was asked for; fewer while a rate it was not made
    // for leaves it short, until make() makes another).
    uint32_t seconds() const { return seconds_.load(std::memory_order_acquire); }
    // Any thread: the frames written since the start (the input's clock, at rate()).
    uint64_t written() const { return written_.load(std::memory_order_acquire); }
    // Any thread but audio: frames [from, from + frames), all written already and none older than the ring's length,
    // into l and r; false when they are not there (not written yet, written over, in a ring let go since, or the rate
    // changed meanwhile).
    bool copy(uint64_t from, uint32_t frames, float* l, float* r) const {
        Reader reader(*this);
        const Buffer* b = reader.ring;
        if (!b) return false;
        const unsigned at_rate = rate();
        const uint32_t size = held_of(*b, at_rate);
        const uint64_t end = written_.load(std::memory_order_acquire);
        if (from < b->start || from + frames > end || end - from > uint64_t(size - std::min(size, at_rate))) return false;
        for (uint32_t f = 0; f < frames; ++f) {
            const uint32_t i = uint32_t((from + f) % size);
            l[f] = b->left[i]; r[f] = b->right[i];
        }
        return clear(*b, from, size, at_rate);
    }
    // Any thread but audio: the last `frames` (at most filled()) into l and r; false when the writer caught up with
    // the copy (nothing usable then).
    bool copy_last(uint32_t frames, float* l, float* r) const {
        Reader reader(*this);
        const Buffer* b = reader.ring;
        if (!b) return false;
        const unsigned at_rate = rate();
        const uint32_t size = held_of(*b, at_rate);
        uint64_t end = written_.load(std::memory_order_acquire);
        frames = std::min<uint32_t>(frames, uint32_t(std::min<uint64_t>(end - std::min(end, b->start), size - std::min(size, at_rate))));
        uint64_t from = end - frames;
        for (uint32_t f = 0; f < frames; ++f) {
            uint32_t i = uint32_t((from + f) % size);
            l[f] = b->left[i]; r[f] = b->right[i];
        }
        return clear(*b, from, size, at_rate);
    }

    // Service thread: the bytes a ring of `seconds` (clamped to 1..longest_seconds) takes at the rate now; 0 when the
    // one in use, or the one on its way to the audio thread, will do.
    uint64_t wants(uint32_t seconds) const {
        if (lean) return 0;
        seconds = std::clamp<uint32_t>(seconds, 1, longest_seconds);
        const Buffer* b = next.load(std::memory_order_acquire);
        if (!b) b = in_use.load(std::memory_order_acquire);
        const uint32_t need = (seconds + 1) * rate();
        if (b && b->seconds == seconds && b->frames >= need) return 0;
        return uint64_t(need) * 2 * sizeof(float);
    }
    // Service thread: a ring of `seconds` at the rate now, for the audio thread to take (once wants() asked for bytes
    // that memory has room for). False while the last one made is still on its way or not freed yet (tidy()), or
    // memory refused it.
    bool make(uint32_t seconds) {
        if (lean || next.load(std::memory_order_acquire) || done.load(std::memory_order_acquire)) return false;
        seconds = std::clamp<uint32_t>(seconds, 1, longest_seconds);
        auto* b = new (std::nothrow) Buffer(seconds, (seconds + 1) * rate());
        if (!b || !b->left || !b->right) { delete b; return false; }
        next.store(b, std::memory_order_release);
        return true;
    }
    // Service thread: the ring the audio thread let go, freed once no copy reads it.
    void tidy() {
        Buffer* old = done.load(std::memory_order_acquire);
        if (!old || readers.load(std::memory_order_seq_cst) != 0) return;
        done.store(nullptr, std::memory_order_release);
        delete old;
    }

private:
    struct Buffer {
        Buffer(uint32_t s, uint32_t n)
            : left(new (std::nothrow) float[n]()), right(new (std::nothrow) float[n]()), frames(n), seconds(s) {}
        std::unique_ptr<float[]> left, right;
        uint32_t frames;    // what it holds at most
        uint32_t seconds;   // the length it was made for (a second more is held)
        uint64_t start = 0; // the first frame written into it (written()'s count), set as the audio thread takes it
    };
    // A copy in progress: the ring it reads is not freed meanwhile (tidy()).
    struct Reader {
        explicit Reader(const RecallRing& host) : owner(host) {
            owner.readers.fetch_add(1, std::memory_order_seq_cst);
            ring = owner.in_use.load(std::memory_order_seq_cst);
        }
        ~Reader() { owner.readers.fetch_sub(1, std::memory_order_release); }
        const RecallRing& owner;
        const Buffer* ring = nullptr;
    };
    static uint32_t held_of(const Buffer& b, unsigned rate) { return std::min(b.frames, (b.seconds + 1) * rate); }
    // Audio thread: a ring made by the service thread takes over; the one before goes back to it.
    void take(Buffer* made) {
        made->start = written_.load(std::memory_order_relaxed);
        Buffer* old = ring;
        ring = made;
        in_use.store(made, std::memory_order_seq_cst);
        seconds_.store(made->seconds, std::memory_order_release);
        set_rate(float(rate()));
        if (old) done.store(old, std::memory_order_release); // make() waits for this to be freed: never two
    }
    // After a copy from `b`: the writer did not reach the first frame copied, the rate did not change and `b` is
    // still the ring written (frames written after it was let go are not in it).
    bool clear(const Buffer& b, uint64_t from, uint32_t size, unsigned at_rate) const {
        return written_.load(std::memory_order_acquire) - from <= size && rate() == at_rate
            && in_use.load(std::memory_order_seq_cst) == &b;
    }

    const bool lean;
    Buffer* ring = nullptr; // audio thread: the one written
    uint32_t held = 0;      // audio thread: its frames in use, its length and a second at the rate
    std::atomic<Buffer*> in_use {nullptr}; // the one written, for copies
    std::atomic<Buffer*> next {nullptr};   // made by the service thread, not taken yet
    std::atomic<Buffer*> done {nullptr};   // let go by the audio thread, not freed yet
    mutable std::atomic<int> readers {0};
    std::atomic<uint32_t> seconds_ {default_seconds};
    std::atomic<uint32_t> reach_ {0}; // frames a copy reaches back: held less its spare second
    std::atomic<unsigned> rate_ {unsigned(dsp::model_rate)};
    std::atomic<uint64_t> written_ {0}, since_ {0};
};

// How much of the ring Audio Recall keeps (the Settings page's Recall rows).
struct RecallOptions {
    uint8_t grab = 0;        // RecallGrab: 0 the last phrase, 1 from the first sound, 2 everything
    float gap = 1;           // Last Phrase: a quiet stretch this long (seconds) begins a new phrase
    bool trim_end = true;    // the quiet after the last sound left out
    float silence = 0.001f;  // what counts as quiet (linear; -60 dB)
};

// The part of a copied ring to keep, [first, end): 10 ms before the sound it
// starts on and 10 ms after the last sound (when trimmed). False when there
// is only quiet (never for everything). Frames at `rate`.
inline bool recall_bounds(const float* l, const float* r, uint32_t frames, uint32_t rate, const RecallOptions& o,
                          uint32_t& first, uint32_t& end) {
    first = 0; end = frames;
    if (o.grab == 2) return frames > 0;
    auto loud = [&](uint32_t f) { return std::fabs(l[f]) >= o.silence || std::fabs(r[f]) >= o.silence; };
    uint32_t pad = rate / 100, gap = std::max(1u, uint32_t(std::lround(double(o.gap) * rate)));
    uint32_t last = frames;
    while (last > 0 && !loud(last - 1)) --last; // just after the last sound
    if (!last) return false;
    uint32_t start = 0;
    if (o.grab == 0) { // back from the last sound to a quiet stretch of `gap`
        uint32_t quiet = 0;
        start = last - 1;
        for (uint32_t f = last; f-- > 0;) {
            if (loud(f)) { start = f; quiet = 0; continue; }
            if (++quiet >= gap) break;
        }
        if (quiet < gap) start = 0; // no such stretch: from the first sound
    }
    while (start < last && !loud(start)) ++start;
    first = start > pad ? start - pad : 0;
    end = o.trim_end ? std::min(frames, last + pad) : frames;
    return true;
}

} // namespace melodee
