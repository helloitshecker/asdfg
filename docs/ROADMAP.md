# Implementation ledger

This file records what has actually been built and validated. "Complete" means
implemented and exercised by the build/tests or by the stated manual check;
"partial" means a working subset with a named gap; "blocked" means no lawful or
verified interface was found.

Verified environment: CachyOS, GCC 16.2.1, CMake 4.5.1, Ninja, Notcurses 3.0.17,
FFmpeg 8 libraries, PipeWire 1.6.12, SQLite 3.54.1, libcurl 8.24, yyjson 0.13,
Pango 1.59, libxml2 2.15, systemd 262. Kitty 0.51.1 on Hyprland/Wayland.

Automated: `ctest` runs LRC/Enhanced LRC/TTML parsing and timing, LRCLIB response
matching, EQ response and audio-gain measurement, daemon lifecycle with both
background modes, catalogue scan/search/queue/session persistence, and CLI
protocol round trips. ASan/UBSan build passes the same suite and a generated
WAV playback/pause/seek/resume run. Screenshots were inspected for Now Playing,
lyrics, album grid, tracklist, settings and the lyrics editor in Kitty. Audio
was exercised through the host PipeWire graph, not through a loopback measurement
and not by ear.

## Phase status

### Research and architecture — complete

Dependencies were verified, APIs read from installed headers, and provider terms
researched. Architecture, ownership and threading rules are in
`ARCHITECTURE.md`; provider findings are in `LYRICS.md`.

### Foundation — complete

CMake presets for debug/release/profile/sanitize; typed CLI parsing; XDG paths;
private runtime directory; Unix `SOCK_SEQPACKET` protocol with version and request
IDs; single-daemon lock and stale-socket recovery; double-fork daemon launch;
last-interactive-lease termination; background setting; daemon log; session
restore as paused.

### Audio engine — partial

Complete: FFmpeg decode and resample to F32 stereo 48 kHz, bounded ring, native
PipeWire stream, latency-aware clock, play/pause/stop, relative and absolute
seek, queue-driven next/previous, volume, ReplayGain filter, output node
selection, resampling filter quality setting, error propagation.
Missing: gapless transition, crossfade, automatic recovery after output-device
loss, verified bit-perfect path (explicitly not claimed), configurable output
rate/format. Source format information is reported.

### UI foundation — complete

Notcurses lifecycle and cleanup, event-driven client loop, state subscriptions,
responsive layouts for wide/narrow/small terminals, keyboard and mouse input,
paged lists, prompts, notices, contextual help, view routing, focus-by-view,
album and queue virtualization (only visible pages are fetched).

### Visual identity — complete for the implemented views

Cover art from embedded pictures and `cover`/`folder`/`front` files, scaled
without distortion; asynchronous bounded image loading; quantized accent colour;
OKLab interpolation; 800 ms theme transition with adaptive frame scheduling;
gradient background; Pango/HarfBuzz-shaped pixel headlines with native-cell
fallback; screenshot-verified Kitty rendering. A 60 fps time-based motion scheduler,
full/partial frame separation, animated selection and a centred Cider-style
playback bar were added after the first screenshot pass.

### Library — partial

Complete: multiple scan roots (one scan at a time, any directory), recursive
walk with depth limit, incremental skip by mtime+size, FFmpeg metadata
extraction, album/artist grouping, FTS5 search, album grid, tracklist, favourites,
recently played, play counts, user playlists (create/add/play), duplicates in the
queue, persistent paused session, recursive inotify watches with 500 ms
debounce, overflow-triggered full rescan, stale-row pruning (guarded against
empty/unmounted roots), asynchronous incremental revalidation on client attach
to re-arm watches without re-reading unchanged metadata, additive schema
migration, cancellation flag on shutdown.
Missing: genre/folder views, most-played view, playlist rename/remove and
reordering, duplicate detection UI, disconnected-storage reminders, progress
percentages during a scan. `library scan` waits and reports completion via CLI.

### Lyrics — partial

Complete: internal microsecond representation; LRC, enhanced LRC, TTML and plain
lyrics; embedded and sidecar lyrics; genuine
word highlighting; three-line immersive view; timing offset setting; asynchronous
cancellation; LRCLIB/Unison/Better Lyrics (public cache) adapters; ranking;
bounded cache; attribution display; editor with line/word stamping, undo/redo,
nudges and atomic enhanced-LRC export; automatic search on track change.
Missing: LyricsPlus self-host configuration, KuGou and YouTube Music (blocked —
see `LYRICS.md`), ETag revalidation, translation/background-vocal lanes,
click-to-seek lines, smooth lyric scrolling animation, saved provider preference
UI, manual result override across providers.

### DSP and visualization — partial

Complete: up to 16 parametric filters with peaking/low-shelf/high-shelf
biquads, preamp, bypass, click-free crossfade, accurate combined response plot
with mouse/keyboard adjustment, AutoEQ import, persistence; FFT spectrum from
actual post-volume output with 32 logarithmic bands, smoothing and decay; settings
toggle.
Missing: a dedicated 10-band graphic view with independent 10-band presets,
custom preset management UI, clipping meter, waveform/ambient visualizer styles,
stereo channel display, sensitivity control.

### Integration — partial

Complete: MPRIS play/pause/stop/next/previous/seek/set-position/volume/shuffle/
repeat/metadata/position/status; verified over `busctl` in a private session bus;
background playback; session persistence; favourites; playlists; CLI control;
a `:`/Ctrl+K command palette with fuzzy suggestions and Tab completion;
playlist browsing and creation; queue reordering; mouse seeking.
Missing: MPRIS album artwork, configurable keybindings, Vim navigation mode,
playlist management beyond create/add/play, an explicit daemon autostart unit
(the app starts it on demand).

### Packaging and polish — partial

Complete: install target, man page, README and subsystem documentation, accessible
contrast choices, reduced motion, control-character filtering, bounded input,
sanitizer configuration, honest limitations.
Missing: desktop file, distribution packaging, hardware performance
profiling, loopback audio latency measurement, validation in terminals other
than Kitty, accessibility audit beyond contrast/reduced motion.

## Provider record

* LRCLIB — implemented for anonymous identified requests, honoring Retry-After.
* Better Lyrics — cache-only public path implemented; uncached path returns 401
  without an app key that is not distributed.
* Unison — implemented with mandatory linked attribution; limited to eligible
  non-commercial/open-source use by its license.
* LyricsPlus — self-hosted aggregator; not enabled; maintainers disclaim
  redistribution rights.
* KuGou — no verified lawful public lyric contract; not implemented.
* YouTube Music — no verified public lyrics API; not implemented.

## Highest-value remaining work

1. Gapless/crossfade with a preloaded decoder and output-clock handoff.
2. inotify watcher with recursive watch maintenance and overflow recovery.
3. Playlist rename/delete/reorder and a settings UI for keybindings/provider choice.
4. Smooth lyric scroll and click-to-seek with a translation lane.
5. Device-loss recovery and a loopback latency validation harness.
