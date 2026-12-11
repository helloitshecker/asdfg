# IPC protocol

## Transport

`AF_UNIX` `SOCK_SEQPACKET`, local only. The daemon owns
`$XDG_RUNTIME_DIR/asdfg/control`; the runtime directory is user-owned and mode
0700. Clients must have the same UID. Datagrams are fixed-size C structs in
native byte order, so version skew between incompatible builds is rejected
rather than misparsed.

```
Request  { u32 version=1; u32 id; u32 command; i32 number; char path[4096]; }
State    { u32 version=1; u32 id; i32 error; i32 playing; i32 volume;
           i64 position_us, duration_us; ... fixed string fields;
           int64 ids[8]; char items[8][192]; ... Equalizer eq;
           float spectrum[32]; ... }
```

A reply has the same `id` as its request. Broadcast events have `id = 0` and
are delivered only to sockets that sent `ATTACH`. Every path is required to be
NUL-terminated inside its field. The daemon checks datagram size, version and
path termination before dispatch. `State.message` carries a human-readable
error when `error != 0`; the receiver never trusts it as anything other than
text (the renderer strips control characters).

Protocol version 1 is not self-describing. A client built against a different
struct layout must be rebuilt with the daemon; this is acceptable while both are
shipped in one binary. Any future incompatible change must bump `version`.

## Commands

| Command | Payload | Meaning |
| --- | --- | --- |
| `STATUS` | — | Return current transport state |
| `ATTACH` | — | Mark this connection interactive (receives events, holds a lease) |
| `SHUTDOWN` | — | Persist and terminate the daemon |
| `PLAY` | absolute path | Play a file, or index+play a directory |
| `PAUSE`, `RESUME`, `TOGGLE`, `STOP` | — | Transport |
| `SEEK` | signed seconds | Relative seek |
| `SEEK_ABS` | path = microseconds | Absolute seek (MPRIS and mouse) |
| `VOLUME` | 0–100 | Software volume |
| `NEXT`, `PREVIOUS` | — | Advance using the queue and shuffle mode |
| `QUEUE` | offset | Page of the queue |
| `PICK` | track id | Play a library track |
| `ENQUEUE`, `REMOVE`, `CLEAR` | path / queue id | Edit the queue |
| `QUEUE_MOVE` | direction | Move the current queue item |
| `SCAN` | directory | Start an asynchronous index |
| `BROWSE` | query | FTS page |
| `ALBUMS`, `ALBUM_TRACKS`, `DETAIL` | offset / album id / track id | Artwork-first browsing |
| `FAVORITES`, `RECENT`, `FAVORITE` | — | Favourites and history |
| `PLAYLISTS`, `PLAYLIST_TRACKS` | offset / id | Saved playlists |
| `PLAYLIST_CREATE`, `PLAYLIST_ADD`, `PLAYLIST_PLAY` | name | Create, add current track, queue and play |
| `FETCH` | — | Re-run lyrics retrieval |
| `EQ`, `EQ_IMPORT`, `EQ_BYPASS`, `EQ_FLAT` | band/gain, preset path | Equalizer |
| `SHUFFLE`, `REPEAT` | mode | Transport modes |
| `DEVICE`, `REPLAYGAIN`, `RESAMPLER`, `MOTION`, `SPECTRUM`, `LYRIC_OFFSET` | setting | Persisted playback settings |
| `BACKGROUND` | 0/1 | Write the background-playback preference |
| `INTERNAL` | — | Mark the MPRIS connection as non-counting service traffic |

Paged queries return at most eight items per reply; the client advances `number`
until a shorter page arrives. FTS input is bound as a parameter; invalid FTS
syntax is reported as an error instead of being executed partially.

## Lifecycle

An interactive connection is a lease. The daemon counts leases, not TCP-style
connections. A short CLI request never becomes a lease. On the disconnect of the
last lease:

* if `continue_playback_after_close` is false, the daemon writes the session
  state (track, paused position, queue cursor, volume, EQ, settings) and exits,
  which tears down the audio object and stops output;
* if true, the daemon keeps playing and stays available for MPRIS and a later
  reconnection.

Kernel socket close detects client crashes and terminal closes without relying
on a quit command. Short commands do not pin an idle daemon: when the last
client disconnects and no audio is playing, the daemon exits (unless the
background setting or an explicit `daemon start` keeps it). A CLI `play` keeps
the daemon until playback ends or is paused. Explicit `SHUTDOWN` works in both
modes. A single daemon is
enforced with a non-blocking exclusive lock; the lock file is private and the
socket is unlinked only after the lock is acquired, so a stale socket is
recoverable. Starting a client when no daemon exists double-forks a detached
daemon whose stdio is redirected to the state log.

## Security limits

* No TCP listener exists.
* The socket directory is validated for ownership and permissions.
* Request paths must be absolute and are opened with a local-protocol whitelist.
* Metadata and lyrics never reach a shell and are stripped of control
  characters before drawing.
* Provider responses are size-limited (1 MiB) and parsed with yyjson/libxml2
  network access disabled.
* `SHUTDOWN` is only accepted over the private socket.
