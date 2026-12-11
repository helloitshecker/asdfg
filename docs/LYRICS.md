# Lyrics

## Representation

All formats normalize to `Lyrics`: an ordered array of lines, each with a
microsecond timestamp, text and an optional array of word cues. A cue carries a
start, an exclusive end where known, and a byte offset into the line so UTF-8
boundaries are preserved. `offset` is the LRC offset in microseconds. Provider
metadata and attribution travel with the document.

Timestamps are integer microseconds internally. LRC centiseconds are scaled to
microseconds; TTML clock values support `h:mm:ss.fraction`, `mm:ss.ffff` and
seconds with `s`/`ms` suffixes. Malformed lines are skipped, not guessed.
Enhanced LRC (`<mm:ss.xxx>`) word cues are trusted as real word timing; a line
timestamp alone is never presented as karaoke. TTML spans with `begin`/`end`
provide genuine word or syllable timing and an end boundary for progressive
highlighting. Lines are stably sorted by time after parsing, and overlapping
timings are tolerated.

The renderer highlights the substring from the last cue start to the next cue
start, interpolating within a TTML cue that has an end. When only line timing
exists, the active line is emphasized but not split into fabricated words.

## Resolution order

1. `.edited.lrc` sidecar written by the editor (never overwritten automatically)
2. `.lrc` sidecar
3. `.ttml` sidecar
4. `.txt` sidecar
5. embedded `lyrics` metadata
6. online providers

A request carries title, artist, album and duration from the decoded file.
Changing track increments a generation counter; an in-flight libcurl request is
aborted through its progress callback and its decoded result is discarded.
Results are published through an eventfd, so playback and rendering never wait
for the network.

Online results are ranked by: synchronized versus plain, presence of genuine
word cues, then the provider's own match confidence. If no provider returns a
usable result, the UI says so instead of showing an empty karaoke surface.
Identical-query requests within the session are avoided by per-provider
timestamps, and 429/503 honor `Retry-After`.

## Providers and their real constraints

| Provider | What is implemented | Constraint |
| --- | --- | --- |
| LRCLIB | `GET /api/get` with title, artist, album and duration; strict title/artist/±2.5 s check; LRC/plain parsing | Anonymous access with an identifying User-Agent; 429/503 backoff. API access does not grant redistribution rights. |
| Better Lyrics | `GET https://api.betterlyrics.org/getLyrics`; TTML parsing | Only cached queries are public. Uncached queries return 401 without an API key, and the extension's key is not available to other apps. The adapter therefore behaves as a cache-only source. |
| Unison | `GET https://unison.betterlyrics.org/lyrics` by song/artist/album/duration; TTML/LRC/plain; linked credit to Unison and the submitter | Community license: non-commercial/open-source projects only; attribution is mandatory (implemented in the lyrics view). |
| LyricsPlus | Not implemented | The project is a self-hostable scraper whose maintainers disclaim redistribution rights. Integration would require the user to run a server and accept responsibility; no such host is configured. |
| KuGou | Not implemented | The official open platform exists, but no verified anonymous lyric API contract or license was found. Unofficial signed scraping is not implemented. |
| YouTube Music | Not implemented | Official caption download requires edit permission on the video. No verified public lyrics API exists; the app does not scrape the web player. |

Caching is stored in `$XDG_CACHE_HOME/asdfg/lyrics.sqlite3`, capped at 64
responses. LRCLIB negative results are cached for one hour and successful
Unison results for one day. Cache entries are removed when expired. Unison's
ETag/`If-None-Match` revalidation is documented as a future improvement; the
current cache does not revalidate.

Sidecar files are only written by the editor, after an explicit save, to a new
`.edited.lrc` path. Automatic downloads never write next to the audio file.
Embedded art and metadata are treated as untrusted input.

## Editor

The editor reads an edited sidecar if present, otherwise an existing sidecar or
plain text. It supports line editing, appending, line stamping at the audible
position, sequential word stamping, ±10 ms nudges, undo/redo, preview by
playback, and atomic save. Export uses standard LRC for line stamps and enhanced
LRC when word cues exist. The original audio and any existing `.lrc` are never
modified.

The editor operates in the terminal with the same keyboard workflow as the rest
of the app; mouse editing is not implemented.
