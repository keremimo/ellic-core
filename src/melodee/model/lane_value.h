// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#pragma once
#include "melodee/model/pad_params.h"
#include "melodee/model/project.h"

// Roadmap P4: where a Motion lane of track `t` stands as set (Motion aside), from the project alone: an engine
// parameter, an effect of the track's chain, a kit pad's own value, the mod wheel and pitch bend, the track's level, pan, sends and strip,
// the master's chain and the returns. Modulators move a lane around it; macros set it.
namespace melodee {

inline int lane_own(const Project& project, unsigned t, unsigned param, unsigned pad) {
    const auto& track = project.tracks[t % track_count];
    if (param == motion_wheel) return track.wheel;
    if (param == motion_bend) return track.bend;
    if (param == motion_cc) return 0; // issue 66: a controller has no value of its own in the project
    if (param == motion_pressure) return 0; // a key not pressed
    if (param == motion_flex) return 0; // Empty until a point picks a pad
    if (param == motion_flex_mix) return project.flex.mix;
    if (is_strip_lane(param)) return strip_get(track.strip, strip_lane_part(param)); // the mixer
    if (is_mix_lane(param)) {
        if (param == motion_level) return track.mix.level;
        if (param == motion_pan) return track.mix.pan;
        if (param < motion_master_fx_base) return track.mix.sends[(param - motion_send(0)) % bus_count];
        if (param >= motion_return_base) return project.buses[(param - motion_return_base) % bus_count].level;
        unsigned slot = (param - motion_master_fx_base) / 6, q = (param - motion_master_fx_base) % 6;
        return slot < max_slots ? project.master.slots[slot].params[q] : 0;
    }
    if (int which = pad_param_of(param); which >= 0) return pad_param_value(track.pads[pad % sampler_pads], PadParam(which));
    if (param == motion_pad_mute) return track.pad_muted(pad); // issue 32
    if (param >= motion_fx_base) {
        unsigned slot = (param - motion_fx_base) / 6, q = (param - motion_fx_base) % 6;
        return slot < max_slots ? track.fx.slots[slot].params[q] : 0;
    }
    return param < max_params ? track.params[param] : 0;
}

} // namespace melodee
