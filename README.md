# ellic-core

Melodee's engine and model, shared by Ellic Studio's products: Melodee on the
MPC Sample ([melodee-sample](https://github.com/keremimo/melodee-sample)) and
on Ableton Move ([melodee-move](https://github.com/keremimo/melodee-move)).

A product adds this repository as its `core/` submodule and includes
`core.mk`, which lists the sources and the flags they need. See
[AGENTS.md](AGENTS.md) for what belongs here and what does not.

`engine/waveform_data.h` adds signed display analysis without changing the
existing unsigned `Overview` API. On a non-audio/render thread, feed sequential
source-frame blocks to `signed_wave_reduce` with caller-owned, value-initialized
`SignedWaveBin` arrays (up to 512 columns per channel). Each bin retains actual
first/last values and signed extrema with absolute source-frame positions;
`signed_wave_merge` combines chronological bins for a product's cache. Empty
bins remain explicit, and invalid or non-finite input returns `WaveformError`
without changing that block's output. The product owns source lifetime,
channel detection, caching, asynchronous requests and rendering. There is no
allocation, file I/O, normalization or playback change in the reducer.
`make test-waveform` runs its portable tests; the full core suite runs them too.

Pattern names belong to individual tracks' patterns and are saved as sparse
`PNAM` project sections. Old projects load unnamed; older Melodee builds skip
these sections and can play the project, but saving it in an older build loses
the names. Per-track pattern names are not preserved by Standard MIDI or
MPC-project import/export.

`SampleData::channels` describes the decoded source's represented channels
(one or two), independently of `make_overview`'s existing unequal-sides flag.
WAV and other audio readers retain their channel count; `adopt` and
`SampleFill::begin` accept it as their final argument, defaulting to two for
generic two-buffer PCM. Derived buffers pass the source count. Finalized
captures are stereo, as is the unchanged `write_wav` output; a product that
writes a derived sample must reflect that file's count in its display metadata.

Melodee is by Kerem Kiliç (Ellic Studio). The core's own code is under the
MIT licence ([LICENSE](LICENSE)). It is built with JUCE, which has licences
of its own: see [THIRD_PARTY.md](THIRD_PARTY.md) before shipping a binary.

`engine/tape_timeline.h` provides a separate four-track audio timeline with
a shared playhead, a selectable loop region and additive recording, over
`engine/tape_pages.h`: caller-owned stereo buffers (resident), or a fixed
pool of pages a product streams from its files so memory stays bounded. It
has a single audio-thread owner, with no allocation or platform calls during
processing; a pager thread maps and drops pages, and a dropped page's slot
is reused only after the owner has passed twice. Each track has an extent
past which it is never read, so lazily committed storage stays uncommitted
while blank tape plays. It does not
replace the tempo-synchronized Looper. `engine/halfband.h` is a fixed 2:1
decimator for voices rendered at twice the output rate (63 taps, flat to 0.8
of the output's Nyquist, 70 dB down from 1.2 of it). `make test-tape` runs its portable
standalone tests on macOS or Linux; the complete core suite runs them too.
