# ellic-core

Melodee's engine and model, shared by Ellic Studio's products: Melodee on the
MPC Sample ([melodee-sample](https://github.com/keremimo/melodee-sample)) and
on Ableton Move ([melodee-move](https://github.com/keremimo/melodee-move)).

A product adds this repository as its `core/` submodule and includes
`core.mk`, which lists the sources and the flags they need. See
[AGENTS.md](AGENTS.md) for what belongs here and what does not.

Playback-follow consumers should read `EngineHost::playback_view(track)` once
and use its fields only when `state` is `PlaybackView::State::Active`. This
atomic snapshot pairs the pattern with its directed, speed-adjusted written
pattern tick and Song-mode flag. It describes the last processed tick, not an
absolute Song bar or speaker-time alignment; separate legacy feedback getters
do not form a coherent snapshot.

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
