# Architecture

The executable has two roles. `asdfg` with no arguments is the terminal client;
non-interactive subcommands and the automatically spawned process run the
daemon. Both are the same binary and the same C23 code base.

```
                 Unix SOCK_SEQPACKET
 client ─────────────────────────────── daemon ── PipeWire ── device
   │                                      │
   ├─ Notcurses / Kitty graphics          ├─ FFmpeg demux + decode
   ├─ Pango-shaped pixel headlines        ├─ swresample → F32 stereo 48 kHz
   ├─ image loader thread                 ├─ EQ / ReplayGain / FFT
   └─ lyrics editor                       ├─ SQLite catalogue + queue
                                          ├─ lyrics providers (worker)
                                          └─ MPRIS (sd-bus worker)
```

## Process and thread model

The daemon is single-threaded for transport state and IPC. It multiplexes the
listening socket, client sockets, an eventfd from the library scanner and an
eventfd from the lyrics fetcher with `poll(2)`. While audio is playing it wakes
every 150 ms to refresh the latency-compensated position; otherwise it sleeps
until an event arrives. The terminal client polls its subscribed socket,
Notcurses' input descriptor and the artwork loader's eventfd. Animation wakes
the loop at roughly 60 Hz only while a theme transition is in progress.

Long-running work is isolated:

* the library scanner owns a separate SQLite connection and publishes one
  eventfd result when the walk finishes;
* the lyrics fetcher owns provider HTTP requests, cancellation by generation
  counter and its own cache connection;
* the artwork loader decodes one requested image at a time and publishes
  immutable visuals back to the UI;
* the MPRIS worker runs an sd-bus loop and forwards control requests over a
  second IPC connection;
* the decoder thread reads frames and produces PCM; PipeWire calls the process
  callback on its realtime data loop.

The PipeWire callback allocates nothing, logs nothing and performs no file or
database access. It copies from the ring, applies the volume atomically and
publishes timing information. The decoder may wait when the ring is full; the
callback posts a semaphore only when the decoder has declared itself blocked on
a full ring.

## IPC

Connections use `SOCK_SEQPACKET`, giving message boundaries without an
additional length prefix. Every request is a fixed `Request` struct with a
protocol version, client-generated identifier, command and command payload.
Replies are fixed `State` structs with the same version and identifier. The
daemon validates the datagram size, version, NUL termination and command
range. State broadcasts use identifier 0 and are sent only to interactive
clients (`ATTACH`).

The socket and lock live in `$XDG_RUNTIME_DIR/asdfg`. The directory must be
owned by the current user and have no group/other permissions. The daemon holds
an exclusive `flock` for its lifetime and removes a stale socket before
binding. Peer credentials are not trusted for privilege escalation; the socket
is already private to the user. `SHUTDOWN` waits for daemon death through
`pidfd_open` so a subsequent start cannot race an exiting instance.

See `IPC.md` for the command list and framing rules.

## Ownership

`State` is a value type copied between the daemon, IPC and client. All strings
inside it are fixed-size, NUL-terminated buffers and are sanitized at the
rendering boundary. `Audio` owns its FFmpeg contexts, resampler, filter graph,
PipeWire stream/thread loop and ring storage; the daemon destroys the entire
object on stop, seek, output changes or track end. `Library` owns the SQLite
connection and worker; the session is written on orderly shutdown. `Fetcher`
owns its active/pending documents and cache connection. `Images` owns visuals
until the UI requests a different path; the UI destroys the plane before the
visual is replaced.

No subsystem frees a borrowed pointer from another subsystem. Provider code
returns a fully owned `Lyrics` document or NULL; the fetcher publishes it under
a mutex and the UI reads only the copied lyric strings.

## Catalogue and sessions

The catalogue is one SQLite database in WAL mode with FTS5 over title, artist
and album. Indexing uses file size plus nanosecond mtime to skip unchanged
files. The queue is a table ordered by insertion id; the cursor is a queue row
id. Playback preferences, the equalizer and the paused transport session are
stored in the same database. Schema creation is idempotent and additive column
migrations preserve existing catalogues. The config file is separate because it
must be readable before the daemon starts and may be edited by hand.

The daemon restores the last track as paused, never as audible playback.
Playing resumes from the saved position.

## Error handling

Open failures carry an FFmpeg error string back in `State.message`. Scans and
queue operations report failure without changing the working catalogue. UI
errors appear as a dismissible notice rather than terminal output. The daemon
redirects standard streams to `$XDG_STATE_HOME/asdfg/daemon.log`, rotated at
2 MiB, so a corrupted terminal cannot be caused by diagnostics.

## Deliberate omissions

Gapless playback needs a preloaded next source and an output-clock handoff;
the current design tears down and recreates the stream between tracks. An
inotify watcher is not present, so indexing is explicit. User playlists and
keybinding remapping are not implemented. These are recorded in `ROADMAP.md`
rather than simulated.
