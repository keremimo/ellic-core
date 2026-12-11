// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

// The stock MPC Sample's Flex Beat (1.4.0.8; sample-purist reference/session-1/FINDINGS.md, "Flex Beat"), for an app
// that replays it (sample-purist's Purist). Pad 1 is Empty, pads 2-16 the stock app's fifteen shapes. A shape is two
// envelopes over a bar of four quarters, read at the song's place in the bar: the time envelope's value v plays what
// passed (1 - v) x 8 quarters ago (v 1: the sound as it comes), the volume envelope's value is the gain, eased by a
// two-stage follower (2 ms up, 3.7 ms down). Between its breakpoints an envelope holds the value before (hold), or
// moves by one of the stock app's curves. Melodee's own Flex Beat (engine/punch.h) is another thing.
namespace melodee {

// A breakpoint: x in quarters from the bar's start, the value from there, and how the envelope comes to it from the
// breakpoint before: `mode` 0 a curve bent by `tension` (0 straight), 2 hold (the value before until x), 6 a wave
// (tension -1: half a cosine), 7 a fast-then-slow curve bent by `tension`.
struct FlexPoint { double x; float y, tension; uint8_t mode; };
struct FlexShape {
    const char* name;            // as the stock app's page names it
    const FlexPoint* time;       // the time envelope
    uint8_t time_count;
    const FlexPoint* volume;     // the volume envelope
    uint8_t volume_count;
};
constexpr unsigned flex_shape_pads = 16;
const FlexShape& stock_flex_shape(unsigned pad); // pad 0 Empty, 1-15 the shapes on pads 2-16

// The envelope's value at x quarters into the bar (0-4).
float flex_envelope(const FlexPoint* points, unsigned count, double x);

// Flex Beat as the stock app plays it, over the master. A pad picked with Quantize on takes over at the next bar, with
// it off at once, the shape then at the place it has in the bar; One Shot plays the bar it starts in and goes back to
// Empty, Loop plays every bar until another pad (Empty too) takes over. Mix fades from the sound as it comes (0) to the
// shape's (100). Nothing changes while the sequencer is stopped: a pad picked then in Loop plays from the first bar
// once it plays, in One Shot it is dropped. The history holds 8 quarters at 30 BPM at up to 96 kHz (12 MB): made up
// front, outside the audio thread.
class FlexShapes {
public:
    FlexShapes();
    void clear();                    // the history forgotten (a project switch): what came before reads as silence
    void pick(unsigned pad);         // 0 Empty .. 15; taken at the next process()
    void set_loop(bool on) { loop = on; }
    void set_mix(unsigned percent) { mix = percent > 100 ? 1.0f : float(percent) / 100.0f; }
    void set_quantize(bool on) { quantize = on; }
    // A block of the master. `playing`: the sequencer running (after any count-in); `song`: its place at the block's
    // first frame, in quarters; `quarter`: device frames a quarter; `bar`: quarters a bar; `rate`: the device's.
    void process(float* l, float* r, unsigned frames, bool playing, double song, double quarter, double bar, float rate);
    unsigned sounding() const { return heard.load(std::memory_order_relaxed); } // the pad heard now, 0 Empty

    // The stock app's envelopes run ahead of the sequencer's notes by these 44.1 kHz frames (measured against its
    // notes: sample-purist reference/session-1/FINDINGS.md, "Flex Beat").
    static constexpr double time_lead = 55.5, volume_lead = 231.25;
    static constexpr double range_quarters = 8; // the time envelope's 0 plays what passed 8 quarters ago

private:
    // Which pad plays in bar k: the one picked last from its bar on, the one before it up to there.
    unsigned pad_in_bar(int64_t k) const;
    float read(const float* buffer, double back) const;
    std::unique_ptr<float[]> left, right;
    uint32_t size = 0, write = 0, fresh = 0;
    int picked = -1;                // a pick not taken yet
    unsigned now_pad = 0, next_pad = 0;
    int64_t now_from = 0, next_from = 0;
    bool has_next = false, was_playing = false;
    int64_t last_bar = 0;
    bool loop = false, quantize = true;
    float mix = 1;
    double follow1 = 1, follow2 = 1; // the volume's two-stage follower
    unsigned time_seg = 0, volume_seg = 0; // the segment each envelope was in at the last frame (a search starts there)
    std::atomic<unsigned> heard {0};
};

} // namespace melodee
