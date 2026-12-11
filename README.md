# asdfg

A native Linux terminal music player: FFmpeg decoding into a native PipeWire
stream, a SQLite library, synchronized lyrics, a parametric equalizer, album
artwork, and a Notcurses interface designed around the music rather than around
terminal chrome.

```
asdfg                 open the interface
asdfg play PATH       play a file, or index and play a directory
asdfg status --json   machine-readable transport state
```

## Build

Requirements: GCC 14 or newer with C23 support, CMake 3.25, Ninja, pkg-config,
and the development packages for Notcurses, FFmpeg (avformat, avcodec, avutil,
swresample, avfilter, swscale), PipeWire, SQLite 3 with FTS5, libcurl, yyjson,
Pango/Cairo, libxml2 and libsystemd. Kitty is recommended for artwork and
pixel typography; Sixel-capable terminals also work through Notcurses.

```sh
cmake --preset release
cmake --build build/release
ctest --test-dir build/release
sudo cmake --install build/release
```

`sanitize` builds with AddressSanitizer and UndefinedBehaviorSanitizer.
`profile` is a RelWithDebInfo build. A compile-commands database is generated in
the build directory.

## Using the interface

The interface opens on the current track. Album artwork, an artwork-derived
accent colour, a Pango-shaped pixel headline and (when available) the active
lyric line form the composition. Every view is reachable from the keyboard;
mouse clicks seek, toggle playback and adjust the equalizer.

| Key | Action |
| --- | --- |
| Space | Play or pause |
| Left / Right | Seek five seconds |
| Up / Down or J / K | Navigate the current view, adjust an EQ band, move a setting |
| Enter | Play the selection, open an album, toggle a setting |
| Esc | Leave the view, dismiss a prompt, discard the help overlay |
| B | Album grid |
| T | Track list / search results |
| U | Playback queue |
| L | Immersive lyrics |
| E | Frequency-response equalizer |
| S | Settings |
| I | Lyrics editor |
| G | Playlists |
| C | Create a playlist (playlists view) |
| A | Add the current track to the selected playlist / queue a playlist |
| N / P | Next / previous |
| F / H | Favourites / recently played |
| f | Toggle the current track's favourite state |
| + / − | Volume |
| / | Search |
| : or Ctrl+K | Command palette with live suggestions |
| O | Open a file or folder |
| ? | Contextual help |
| Q | Close the interface |

In the queue view, Ctrl+Up and Ctrl+Down reorder the current item. In the lyrics
view, Escape returns to playback. In the editor, `E` edits a line, `A` appends,
`T` stamps a line, `W` stamps a word, `U`/`R` undo and redo, and `S` saves an
`.edited.lrc` sidecar next to the track. The editor never modifies the audio
file.

Typography falls back to native cells when the terminal cannot display pixel
graphics. Artwork loading happens on a worker thread; only visible images are
decoded and transferred.

### Command palette

Press `:` anywhere (or Ctrl+K). The palette filters commands as you type,
ranks prefix and subsequence matches, and explains the selected action. `Tab`
completes the command, `↑`/`↓` choose a suggestion, and `Enter` runs it. Commands
with arguments are completed first; for example, `:vol`, `Tab`, `55`, `Enter`
sets the volume to 55. Supported commands include views, `search QUERY`,
`play PATH`, `seek ±SECONDS`, `volume 0-100`, transport, `shuffle on|off`,
`repeat off|track|queue`, `scan [DIR]`, `eq flat|bypass`, `background on|off`,
`favourite`, `help` and `quit`.

### Motion

Animations use monotonic time and easing rather than frame counters. While
playback or an interaction is animating, the client draws on a 60 fps cadence
and updates the progress bar, lyric highlight, selection and palette between
authoritative daemon states. Full composition frames (background, artwork and
pixel type) run only when structure changes; when nothing is moving the client
sleeps on its event descriptors. Artwork-derived colour still transitions over
800 ms, with the background refreshed at a lower cadence to avoid re-uploading
album art on every frame.

## Command line

```
asdfg [--about]
asdfg play PATH | pause | resume | toggle | stop
asdfg next | previous
asdfg seek +10 | seek -10
asdfg volume 0..100
asdfg status [--json]
asdfg queue | queue clear
asdfg library scan [DIRECTORY]
asdfg library [QUERY]
asdfg favourites | recent | favourite
asdfg add PATH
asdfg playlist list | create NAME | add NAME | play NAME
asdfg lyrics fetch
asdfg eq import PRESET.txt | eq flat | eq bypass
asdfg device default|NODE
asdfg background on|off
asdfg daemon start|stop|status
```

Non-interactive commands never open the interface. `library scan` waits for the
indexing worker and reports failure; `status --json` emits a single JSON object.
Exit status is 0 on success, 1 for operational failures and 2 for malformed
commands.

## Lifecycle and playback

The first command after login starts a detached daemon in
`$XDG_RUNTIME_DIR/asdfg/`. The interface holds a lease; if the last interactive
client disappears, the daemon persists the paused session and exits, which stops
output. One-shot commands also stop an idle daemon when they disconnect; a CLI
`play` keeps it alive until playback ends, and `daemon start` pins it until an
explicit stop. Attaching a client or starting the daemon revalidates indexed
roots asynchronously; unchanged files are skipped, and inotify watches are
re-armed for the running session. Set `continue_playback_after_close = true` in
`$XDG_CONFIG_HOME/asdfg/config.toml` (or `asdfg background on`) to keep playback
and MPRIS available after the interface closes. Reopening reconnects to the same
daemon and restores its state. `asdfg daemon stop` always stops it.

The daemon also publishes `org.mpris.MediaPlayer2.asdfg` on the session bus when
one is available. Desktop media keys and MPRIS clients can play, pause, seek,
change volume, shuffle, repeat and read track metadata.

## Storage

| Location | Contents |
| --- | --- |
| `$XDG_CONFIG_HOME/asdfg/config.toml` | user settings |
| `$XDG_DATA_HOME/asdfg/library.sqlite3` | indexed tracks, queue, play counts, EQ and session |
| `$XDG_CACHE_HOME/asdfg/lyrics.sqlite3` | bounded provider response cache |
| `$XDG_STATE_HOME/asdfg/daemon.log` | daemon diagnostics |
| `$XDG_RUNTIME_DIR/asdfg/control` | private IPC socket |

Directories are created with mode 0700, the daemon single-instance lock uses
`flock`, and stale socket paths are recoverable. No data is written to the
current working directory.

## Implemented and not implemented

Implemented: FFmpeg decoding for the formats supported by the installed
libraries; float stereo conversion; a bounded single-producer/single-consumer
ring buffer; native
PipeWire output with pause via stream deactivation; output-latency-compensated
playback position; playback queue and session restore; SQLite FTS5 search;
album grouping and artwork; recursive inotify rescans with stale-row pruning;
favourites, play history and user playlists; enhanced LRC, TTML and plain
lyrics; Word-level highlighting when genuine word timings exist; local
sidecars and embedded lyrics; asynchronous retrieval from LRCLIB, public Better
Lyrics cache entries and Unison with required attribution; a 16-filter
parametric EQ with AutoEQ import and measured response; ReplayGain volume
filtering; an FFT spectrum from the actual output buffer; MPRIS; the lyrics
editor; a time-based 60 fps motion system with partial-frame redraw; and a
fuzzy `:` command palette.

Not implemented or not verified: gapless transitions and crossfade;
configurable keybindings and full Vim navigation modes; genre/folder/most-played
views; MPRIS album-art export; device hotplug recovery beyond stream errors;
bit-perfect output (the app never claims it); ETag revalidation for Unison
caches; and provider integrations that lack a lawful public interface (see
`docs/LYRICS.md`). Gapless/crossfade and advanced playlist management are the
largest remaining gaps.

Tests cover LRC/TTML parsing and timing, the LRCLIB response matcher, EQ design
and measured gain, command-palette ranking and motion easing, the daemon's
lease lifecycle (including one-shot scan teardown), SQLite
indexing/search/queue/playlist persistence, inotify add/remove, and CLI
protocol round trips. Audio
has been exercised through the host PipeWire graph with generated signals, and
the Kitty interface has been validated by screenshots for playback, album
browsing, settings and artwork. These are functional checks, not a substitute
for listening tests or validation on every terminal.

## License

MIT. Lyrics remain the property of their rights holders; providers and caching
rules are described in `docs/LYRICS.md`.
