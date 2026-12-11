# Project conventions

## Non-negotiable behaviour

* The interface never draws the application name. Branding exists only in `--about`.
* Playback stops when the last interactive client disconnects unless
  `continue_playback_after_close` is true. A short CLI request is not a lease.
  Idle one-shot daemons exit after their client disconnects; playback and an
  explicit `daemon start` keep one alive. The MPRIS connection is internal and
  must not count as a client.
* Audio only advances from consumed output. Lyrics, spectrum and position use
  the audible clock, not the decoder head.
* The PipeWire process callback allocates nothing, blocks on no mutex, performs
  no I/O and logs nothing.
* Treat tags, lyrics, provider responses, artwork and paths as hostile data.
  Never pass them to a shell. Strip terminal controls before drawing.
* Do not claim bit-perfect playback. The app resamples to 48 kHz stereo float.
* Do not add a provider that requires bypassing access controls or lacks a real
  public contract. Attribution required by a provider must remain visible.

## Architecture

* Daemon owns transport, queue, catalogue, DSP and lyrics retrieval. Client owns
  rendering, focus and animation. If both run in one process, keep the ownership
  boundary in the types.
* Fixed-size `State`/`Request` messages are copied. Do not share pointers across
  components. Provider and image results are owned by their producer until
  published; the consumer copies or takes ownership explicitly.
* Bump the IPC version on any layout or semantic incompatibility. Validate size,
  version, command and string termination before dispatch.
* Keep long work off the event loops: worker thread + eventfd is preferred over
  polling. Cancellation is cooperative (atomic flag or generation counter).
* Persist via atomic writes or SQLite transactions. Never write to the working
  directory.
* Keep 60 fps motion time-based. Use partial frames for progress, lyrics,
  selection and palette motion; repaint the ambient background, artwork and
  pixel typography only on full frames. Re-blit cached visuals after a full
  repaint instead of re-rasterizing Pango text every frame.
* The command catalogue belongs in `commands.c` so ranking stays testable; UI
  execution must validate arguments and never shell out.
* Keep one event loop per subsystem role; integrate descriptors with `poll`
  rather than creating nested competing loops.

## Build and verification

```sh
cmake --preset debug && cmake --build build/debug
ctest --test-dir build/debug --output-on-failure
cmake --preset sanitize && cmake --build build/sanitize && ctest --test-dir build/sanitize
```

Use `clang-format -i src/*.[ch] tests/*.c` before committing. Keep the build
warning-clean under `-Wall -Wextra -Wformat=2 -Wshadow`. Update
`docs/ROADMAP.md` when implementation status changes, and describe unsupported
or unverified behaviour there rather than implying it works.

## Layout

`src/player.h` holds the IPC ABI, `daemon.c` the transport state machine,
`audio.c`/`gain.c` the realtime path, `library.c` the catalogue, `lyrics.c`/
`ttml.c`/`fetch.c`/`lrclib.c`/`unison.c`/`better.c` lyrics, `dsp.c` filters,
`ui.c`/`visual.c`/`theme.c` rendering, `editor.c` lyric editing, `mpris.c`
desktop integration, `ipc.c`/`paths.c`/`config.c` platform glue, and `main.c`
the CLI. Tests live in `tests/` and never require a live provider.
