// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/engine/tape_timeline.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <vector>

// Paged storage: absent pages, pooled slots and their safe reuse, and runs
// that cross page boundaries.
template <class Check> void tape_pages_tests(const Check& check) {
    using melodee::TapePages;
    using melodee::TapeTimeline;
    constexpr uint32_t pf = TapePages::page_frames;
    const uint32_t size = pf * 3 + 1000; // a short last page
    std::vector<std::vector<float>> arrays(8, std::vector<float>(size));
    for (unsigned c = 0; c < 8; ++c) for (uint32_t f = 0; f < size; ++f) arrays[c][f] = float((f * 7 + c * 13) % 101) / 101.0f - 0.5f;
    TapeTimeline::Tracks tracks {};
    for (unsigned t = 0; t < 4; ++t) tracks[t] = {arrays[t * 2].data(), arrays[t * 2 + 1].data()};

    // Pooled with every page mapped from the same data plays exactly as resident.
    TapePages pool(4, size, 16);
    check(pool.valid() && pool.pooled() && pool.pages() == 4 && pool.page_length(3) == 1000 && pool.page_length(4) == 0, "pool shape");
    check(pool.page(0, 0).left == nullptr && pool.mapped(0, 0) == TapePages::absent, "pool starts unmapped");
    const auto fill = [&](unsigned t, uint32_t p) {
        const int32_t s = pool.take();
        check(s != TapePages::absent, "a free slot");
        const TapePages::Page slot = pool.slot(s);
        for (uint32_t i = 0; i < pool.page_length(p); ++i) {
            slot.left[i] = arrays[t * 2][p * pf + i];
            slot.right[i] = arrays[t * 2 + 1][p * pf + i];
        }
        check(pool.publish(t, p, s), "publish");
    };
    for (unsigned t = 0; t < 4; ++t) for (uint32_t p = 0; p < 4; ++p) fill(t, p);
    check(pool.free_slots() == 0 && pool.take() == TapePages::absent && !pool.publish(0, 0, 0), "pool full, no double map");
    TapeTimeline resident(tracks, size), paged(pool);
    check(paged.valid() && paged.length() == size, "paged timeline");
    // A loop across two page boundaries, in uneven blocks.
    check(resident.set_loop(pf - 300, pf * 2 + 500) && paged.set_loop(pf - 300, pf * 2 + 500), "loop over pages");
    check(resident.seek(pf - 1000) && paged.seek(pf - 1000) && resident.play() && paged.play(), "play both");
    std::vector<float> a_l(997), a_r(997), b_l(997), b_r(997);
    for (int block = 0; block < 120; ++block) {
        const unsigned n = 1 + unsigned(block * 389) % 997;
        resident.process(nullptr, nullptr, a_l.data(), a_r.data(), n);
        paged.process(nullptr, nullptr, b_l.data(), b_r.data(), n);
        for (unsigned f = 0; f < n; ++f) check(a_l[f] == b_l[f] && a_r[f] == b_r[f], "paged plays as resident");
        check(resident.position() == paged.position(), "same playhead");
        paged.pages().pass();
    }
    check(paged.misses() == 0 && resident.misses() == 0, "no misses with every page mapped");
    std::vector<float> rl(2000), rr(2000);
    check(paged.read(1, pf - 1000, 2000, rl.data(), rr.data()), "read across a boundary");
    for (unsigned f = 0; f < 2000; ++f) check(rl[f] == arrays[2][pf - 1000 + f] && rr[f] == arrays[3][pf - 1000 + f], "read values");
    check(!paged.read(1, size - 10, 11, rl.data(), rr.data()), "read past the end");

    // Retiring: the page goes absent at once; its slot returns only after two passes.
    const int32_t was = pool.mapped(2, 1);
    check(pool.retire(2, 1) && pool.page(2, 1).left == nullptr && !pool.retire(2, 1), "retire");
    check(pool.take() == TapePages::absent, "a retired slot is not free yet");
    pool.pass();
    check(pool.take() == TapePages::absent, "nor after one pass");
    pool.pass();
    const int32_t again = pool.take();
    check(again == was, "free after two passes");
    pool.give_back(again);
    // Unsaved slots are pinned until cleared; reclaim frees retiring slots at once.
    pool.mark_unsaved(3, 2);
    check(pool.unsaved(pool.mapped(3, 2)) && !pool.retire(3, 2) && pool.page(3, 2).left, "unsaved stays mapped");
    pool.clear_unsaved(pool.mapped(3, 2));
    check(pool.retire(3, 2) && pool.retire(3, 3), "retire once saved");
    pool.reclaim();
    check(pool.free_slots() == 3, "reclaim");

    // An absent page plays silence and loses input, counted; the rest still plays.
    TapeTimeline gaps(pool);
    check(gaps.select(2) && gaps.seek(pf - 10) && gaps.play(true), "record towards an absent page");
    std::vector<float> in(40, 0.25f), gl(40), gr(40);
    gaps.process(in.data(), in.data(), gl.data(), gr.data(), 40);
    // Frames pf-10..pf-1 on page 0 (all tracks there); pf..pf+29 on page 1, absent on track 2.
    check(gaps.misses() == 30 + 30, "misses: one track's reads and the lost input");
    float expect_l = 0;
    for (unsigned t = 0; t < 4; ++t) expect_l += arrays[t * 2][pf - 10];
    check(gl[0] == expect_l, "mapped pages still play");
    check(pool.page(2, 0).left[pf - 10] == arrays[4][pf - 10] + 0.25f && gaps.extent(2) == size, "input into a mapped page");
    float rest = 0;
    for (unsigned t = 0; t < 4; ++t) if (t != 2) rest += arrays[t * 2][pf + 5];
    check(gl[15] == rest, "the absent track is silent");

    // Invalid pools.
    TapePages none(4, size, 0), empty(4, 0, 4);
    check(!none.valid() && !empty.valid(), "invalid pools");
    TapeTimeline wrong_tracks(none);
    check(!wrong_tracks.valid() && !wrong_tracks.play(), "an invalid pool makes an invalid tape");
}

// Shared by the complete core suite and its portable, dependency-free target.
inline void tape_timeline_tests() {
    using melodee::TapeTimeline;
    const auto check = [](bool ok, const char* message) {
        if (!ok) { std::fprintf(stderr, "tape: %s\n", message); std::exit(1); }
    };
    constexpr unsigned size = 17;
    using Audio = std::array<std::array<float, size>, 8>;
    const auto bind = [](Audio& audio) {
        TapeTimeline::Tracks tracks {};
        for (unsigned t = 0; t < 4; ++t) tracks[t] = {audio[t * 2].data(), audio[t * 2 + 1].data()};
        return tracks;
    };
    Audio audio {};
    TapeTimeline tape(bind(audio), size);
    std::array<float, 53> in_l {}, in_r {}, out_l {}, out_r {};
    for (unsigned f = 0; f < in_l.size(); ++f) { in_l[f] = float(f + 1); in_r[f] = -float(f + 1); }
    check(tape.valid() && tape.play(true), "start blank tape");
    tape.process(in_l.data(), in_r.data(), out_l.data(), out_r.data(), 23);
    check(!tape.running() && !tape.recording() && tape.position() == size, "stop exactly at tape end");
    for (unsigned f = 0; f < 23; ++f) check(out_l[f] == 0 && out_r[f] == 0, "record playback excludes live input");
    for (unsigned f = 0; f < size; ++f) {
        check(audio[0][f] == in_l[f] && audio[1][f] == in_r[f], "recorded frame positions");
        for (unsigned c = 2; c < 8; ++c) check(audio[c][f] == 0, "other tracks untouched");
    }
    check(!tape.play() && !tape.seek(size + 1), "end sentinel and invalid seek");
    check(tape.set_loop(3, 10) && tape.seek(0) && tape.play(), "loop with pre-roll");
    tape.process(nullptr, nullptr, out_l.data(), out_r.data(), 24);
    for (unsigned f = 0; f < 24; ++f) {
        const unsigned at = f < 10 ? f : 3 + (f - 10) % 7;
        check(out_l[f] == in_l[at] && out_r[f] == in_r[at], "half-open loop and pre-roll output");
    }
    check(tape.position() == 3, "wrap at exact loop end");
    check(!tape.set_loop(5, 5) && !tape.set_loop(9, 2) && !tape.set_loop(0, size + 1), "reject invalid loops");
    check(tape.loop_begin() == 3 && tape.loop_end() == 10 && tape.looping(), "invalid loops preserve state");
    check(tape.select(2) && !tape.select(4) && tape.track() == 2, "track selection bounds");
    check(tape.seek(15) && tape.play(true) && tape.position() == 3, "enter loop from beyond end");
    const Audio before = audio;
    tape.process(in_l.data(), in_r.data(), out_l.data(), out_r.data(), 23);
    for (unsigned f = 0; f < size; ++f) {
        float expected = 0;
        for (unsigned n = 0; n < 23; ++n) if (3 + n % 7 == f) expected += in_l[n];
        check(audio[4][f] == expected && audio[5][f] == -expected, "overdub across multiple wraps");
        for (unsigned c : {0u, 1u, 2u, 3u, 6u, 7u})
            check(audio[c][f] == before[c][f], "unselected tracks survive overdub");
    }
    tape.stop();
    const auto stopped_at = tape.position();
    const Audio stopped = audio;
    out_l.fill(7); out_r.fill(7);
    tape.process(in_l.data(), in_r.data(), out_l.data(), out_r.data(), 5);
    check(tape.position() == stopped_at, "stopped playhead stays put");
    for (unsigned f = 0; f < 5; ++f) check(out_l[f] == 0 && out_r[f] == 0, "stop silences output");
    check(audio == stopped, "stopped tape ignores input");
    check(tape.set_loop(8, 9) && tape.seek(8) && tape.play(), "single-frame loop");
    tape.process(nullptr, nullptr, out_l.data(), out_r.data(), 5);
    for (unsigned f = 0; f < 5; ++f) {
        check(out_l[f] == audio[0][8] + audio[4][8] && out_r[f] == audio[1][8] + audio[5][8], "one-frame loop sums tracks");
    }
    check(tape.position() == 8 && tape.running(), "one-frame loop holds its playhead");
    tape.enable_loop(false);
    out_l.fill(7); out_r.fill(7);
    tape.process(nullptr, nullptr, out_l.data(), out_r.data(), 12);
    check(tape.position() == size && !tape.running(), "disabling loop continues to tape end");
    for (unsigned f = 0; f < 12; ++f) {
        const bool playing = f < size - 8;
        const float l = playing ? audio[0][8 + f] + audio[4][8 + f] : 0, r = playing ? audio[1][8 + f] + audio[5][8 + f] : 0;
        check(out_l[f] == l && out_r[f] == r, "play to tape end, then silence in the rest of the block");
    }
    check(tape.seek(1) && tape.play(true) && tape.seek(size) && !tape.recording() && !tape.running(),
          "seek to end stops recording");

    // Identical render/write results regardless of callback partition, with
    // loop boundaries inside callbacks and callbacks longer than the loop.
    Audio a {}, b {};
    TapeTimeline whole(bind(a), size), chunks(bind(b), size);
    check(whole.set_loop(2, 13) && chunks.set_loop(2, 13), "partition loop setup");
    check(whole.play(true) && chunks.play(true), "partition recording setup");
    whole.process(in_l.data(), in_r.data(), out_l.data(), out_r.data(), 53);
    std::array<float, 53> chunk_l {}, chunk_r {};
    unsigned offset = 0;
    for (unsigned count : {1u, 7u, 13u, 2u, 30u}) {
        chunks.process(in_l.data() + offset, in_r.data() + offset, chunk_l.data() + offset, chunk_r.data() + offset, count);
        offset += count;
    }
    check(a == b && out_l == chunk_l && out_r == chunk_r && whole.position() == chunks.position(), "callback partition invariance");
    auto invalid_tracks = bind(a);
    invalid_tracks[3].right = nullptr;
    TapeTimeline invalid(invalid_tracks, size), empty(bind(a), 0);
    check(!invalid.valid() && !invalid.play(true) && !empty.play(), "invalid storage cannot run");
    out_l.fill(7); out_r.fill(7);
    invalid.process(nullptr, nullptr, out_l.data(), out_r.data(), 3);
    for (unsigned f = 0; f < 3; ++f) check(out_l[f] == 0 && out_r[f] == 0, "invalid storage renders silence");
    check(out_l[3] == 7 && out_r[3] == 7, "render writes only the requested frames");
    invalid.enable_loop(true);
    check(!invalid.looping() && !invalid.set_loop(0, 1), "invalid storage cannot loop");

    // Positions made audible: track 0 holds frame + 1 (left) and its negative
    // (right), so each output frame names the frame read; 0 means silence.
    Audio marks {};
    for (unsigned f = 0; f < size; ++f) { marks[0][f] = float(f + 1); marks[1][f] = -float(f + 1); }
    TapeTimeline t(bind(marks), size);
    constexpr int quiet = -1;
    const auto expect = [&](std::initializer_list<int> frames, const char* message) {
        std::array<float, 32> l {}, r {};
        l.fill(99); r.fill(99);
        t.process(nullptr, nullptr, l.data(), r.data(), unsigned(frames.size()));
        unsigned n = 0;
        for (int at : frames) {
            const float v = at == quiet ? 0.0f : float(at + 1);
            check(l[n] == v && r[n] == -v, message);
            ++n;
        }
    };
    check(t.set_loop(3, 10) && t.seek(5) && t.play(), "marks loop setup");
    expect({5, 6}, "marks inside loop");
    check(t.seek(15) && t.running(), "seek past loop end while running");
    expect({3, 4, 5}, "running playhead past loop end enters at begin");
    check(t.set_loop(2, 5), "shrink loop behind playhead");
    expect({2, 3, 4, 2}, "loop shrunk behind running playhead re-enters at begin");
    t.enable_loop(false);
    check(t.seek(12), "seek past loop while not looping");
    expect({12}, "disabled loop plays past its end");
    t.enable_loop(true);
    expect({2, 3}, "enabling loop past its end enters at begin");
    check(t.set_loop(14, size) && t.seek(15), "loop ending at tape end");
    expect({15, 16, 14, 15, 16, 14}, "loop ending at tape end wraps instead of stopping");
    check(t.running() && t.position() == 15, "loop at tape end keeps running");
    check(t.seek(size) && !t.running() && t.position() == size, "seek to end stops even inside a loop at tape end");
    check(t.set_loop(4, 8, false) && !t.looping() && t.loop_begin() == 4 && t.loop_end() == 8, "set disabled loop");
    check(t.seek(6) && t.play(), "play with disabled loop");
    expect({6, 7, 8, 9}, "disabled loop does not wrap");
    check(t.play() && t.position() == 10 && t.running(), "play while playing keeps position");

    // Punch out: play() without record while recording keeps the transport
    // running and stops writing from the next frame.
    t.stop();
    check(t.select(1) && t.seek(0) && t.play(true) && t.recording(), "punch in");
    t.process(in_l.data(), in_r.data(), out_l.data(), out_r.data(), 2);
    check(t.play(false) && t.running() && !t.recording(), "punch out keeps running");
    t.process(in_l.data() + 2, in_r.data() + 2, out_l.data(), out_r.data(), 2);
    check(t.position() == 4, "punch out keeps the playhead moving");
    for (unsigned f = 0; f < 4; ++f) {
        check(marks[2][f] == (f < 2 ? in_l[f] : 0) && marks[3][f] == (f < 2 ? in_r[f] : 0), "writes stop at punch out");
    }

    // Extents: frames at or past a track's extent play as silence and are
    // not read (storage left at 1000 stands for uncommitted pages).
    Audio blank {};
    for (auto& channel : blank) channel.fill(1000);
    blank[4].fill(0);
    blank[5].fill(0); // track 2 keeps the zero-storage rule, so it can record
    TapeTimeline x(bind(blank), size);
    check(x.extent(0) == size && x.extent(3) == size, "extents start at the tape length");
    check(x.set_extent(0, 0) && x.set_extent(1, 4) && x.set_extent(2, 0) && x.set_extent(3, 0), "set extents");
    check(!x.set_extent(4, 0) && !x.set_extent(0, size + 1) && x.extent(0) == 0 && x.extent(4) == 0, "extent bounds");
    check(x.play(), "play blank tape");
    std::array<float, size> xl {}, xr {};
    x.process(nullptr, nullptr, xl.data(), xr.data(), size);
    for (unsigned f = 0; f < size; ++f) check(xl[f] == (f < 4 ? 1000 : 0) && xr[f] == xl[f], "only frames inside an extent play");
    check(x.select(2) && x.seek(6) && x.play(true), "record past the extent");
    x.process(in_l.data(), in_r.data(), xl.data(), xr.data(), 3);
    check(x.extent(2) == 9 && x.extent(1) == 4, "recording extends only its own track");
    for (unsigned f = 0; f < 3; ++f) check(xl[f] == 0 && blank[4][6 + f] == in_l[f], "write past the extent");
    check(x.seek(6) && x.play(), "replay");
    x.process(nullptr, nullptr, xl.data(), xr.data(), 4);
    for (unsigned f = 0; f < 3; ++f) check(xl[f] == in_l[f] && xr[f] == in_r[f], "recorded frames now play");
    check(xl[3] == 0 && xr[3] == 0, "a frame past the new extent stays silent");

    tape_pages_tests(check);
}

