# Sources and attribution

## The core

ellic-core: Copyright (c) 2026 Kerem Kilic (Ellic Studio), MIT (`LICENSE`).
Every source file here is Ellic Studio's own, except RapidJSON's code in
`src/melodee/shell/rapidjson_dtoa.h` and the filter-design code in
`src/melodee/engine/stock_akai.cpp` (DSPFilters, below). Melodee's engines, sequencer
and effects are written for this project; no Melodee firmware or DSP source
is in it. `src/melodee/dsp/sinc.h` and `src/melodee/engine/spsc_queue.h`
are copies of Ellic Studio's own sample-base code, relicensed here.

## JUCE

The core includes JUCE's `juce_core` and `juce_audio_formats` (XML, JSON,
files; AIFF, FLAC, Ogg and MP3 decoding in `shell/sample_decode.cpp`), from
the product's own JUCE checkout: JUCE is not in this repository. JUCE is
licensed under the AGPLv3 or a commercial JUCE licence, so the MIT licence
here covers the core's source, not a binary built with JUCE. A product that
ships a binary under the AGPL (melodee-sample, melodee-move) uses JUCE under
the AGPLv3; one that does not needs a commercial JUCE licence, or the files
that include JUCE written without it:

- `shell/sample_decode.cpp` (`juce_audio_formats`)
- `shell/mpc_program.cpp`, `mpc_project.cpp`, `mpc3_export.cpp`,
  `mpc_wav_slices.cpp`, `dspreset_file.cpp`, `progression_file.cpp`,
  `expansion_install.cpp` (`juce_core`)

## MPC 3 template

`src/melodee/shell/mpc3_template.json` is a project MPC 3 saved, cut down by
`tools/mpc3_template.py` to empty tracks, one pad and MPC 3's own settings,
so that an export opens in MPC 3. It holds no samples, names or notes.

## RapidJSON

`src/melodee/shell/rapidjson_dtoa.h` is RapidJSON's double to text (Grisu2
and Prettify, from `include/rapidjson/internal/dtoa.h`, `diyfp.h`,
`ieee754.h`, `itoa.h` and `clzll.h`), so that `shell/xpj_document` spells a
number as the MPC Sample app's RapidJSON writer does. RapidJSON: Copyright
(C) 2015 THL A29 Limited, a Tencent company, and Milo Yip, MIT. Its notice is
kept in the file.

## DSPFilters

The Vintage filters in `src/melodee/engine/stock_akai.cpp` (AkaiCascade and
AkaiSection: the Chebyshev II low pass, the low-pass transform, the cascade,
the RBJ low pass and band shelf, the direct form II) follow Vinnie Falco's
DSPFilters (https://github.com/vinniefalco/DSPFilters), which the stock MPC
Sample app's insert-effect library builds them with. DSPFilters: Copyright
(c) 2009 by Vinnie Falco, MIT. Its notice is kept in the file.
