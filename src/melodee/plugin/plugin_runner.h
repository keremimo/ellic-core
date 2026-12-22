// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include <cstdint>

// A loaded plug-in as the audio thread sees it. The rack (plugin/plugin_rack.h)
// makes them on its own thread and hands them to the engine host, which only
// ever holds this interface: nothing of JUCE's plug-in hosting reaches the
// engine host or its tests. Every call below is on the audio thread.
namespace melodee {

// A MIDI message at a frame of the block: a note's end 0x80, its start 0x90 or its pressure 0xa0; on the way in also
// a controller 0xb0, the channel's pressure 0xd0 or the bend 0xe0.
struct RunnerNote { uint16_t at; uint8_t status, data1, data2; };

class PluginRunner {
public:
    virtual ~PluginRunner() = default;
    // A MIDI message for the next render() (a note, a controller, the bend),
    // heard at that render's first frame.
    virtual void midi(uint8_t status, uint8_t data1, uint8_t data2) = 0;
    virtual void silence() = 0; // every note off and the sound cut, as on Stop
    // An instrument adds its output into left/right; an effect works on them
    // in place. `frames` is at most the engine host's block.
    virtual void render(float* left, float* right, unsigned frames) = 0;
    // An effect's sidechain: what the next render() hears in its side input (a CLAP plug-in's second audio input, a
    // VST2's inputs 3 and 4), `frames` of each at the device's rate; null for none, silence. One without a side input
    // ignores it.
    virtual void set_key(const float* left, const float* right) { (void)left; (void)right; }
    // Roadmap P4, plug-in delay compensation: how many device frames its output lags what goes in (an effect) or
    // the notes it is sent (an instrument): the latency the plug-in reports, at the device's rate, and its rate
    // converter's. The engine host delays the other paths to match.
    virtual unsigned latency() const { return 0; }
    // A plug-in in a MIDI FX slot (engine/note_fx.h), in place of render(): once a block, with nothing coming in too.
    // Notes in, notes out (at most `room`), both in time order, at frames 0 to frames - 1. Returns how many came out, or
    // -1 to let the notes through. What midi() and silence() sent before it is heard first.
    virtual int render_notes(const RunnerNote* in, unsigned count, RunnerNote* out, unsigned room, unsigned frames) {
        (void)in; (void)count; (void)out; (void)room; (void)frames;
        return -1;
    }
};

} // namespace melodee
