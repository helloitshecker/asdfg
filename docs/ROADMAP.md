# Implementation ledger

The starting repository has no prior player implementation. Milestones are research, IPC/lifecycle, decoding/output, terminal input/layout, graphics, catalog, lyrics, DSP, desktop integration and validation. Unlisted acceptance criteria are planned, not validated.

## Environment and design

GCC 16, CMake 4, FFmpeg, PipeWire, SQLite, yyjson, FreeType, HarfBuzz, libsystemd and curl are available on the development host. Kitty and an active PipeWire graph are present. Notcurses 3.0.17 is available from the distribution. A rootless extracted package can be used with CMake's prefix search path.

One daemon owns mutable transport state and serves local sequenced-packet sockets. A CLI connection handles a request; an interactive connection holds a lease. Linux closes that lease even on a client crash. Use a locked file in the private runtime directory to arbitrate startup. Keep file decoding separate from the output callback; only consumed PCM should advance the media clock.

## Provider investigation
 
## Transport milestone

Tested GCC/Ninja build, same-user sequenced packets, request IDs, single-daemon lock, explicit shutdown and last-lease behavior with both background settings. FFmpeg decoding and stereo float conversion feed a bounded SPSC ring and a native PipeWire stream. A generated silent 44.1 kHz WAV advanced the output clock through the real PipeWire graph; pause, relative seek, resume and stop were exercised. This is transport validation, not a listening test. Output currently requests 48 kHz; opening a source is synchronous. Gapless handoff, device recovery and configurable resampling remain outstanding.

## Provider sources

* [LRCLIB](https://lrclib.net/docs.md): identified anonymous clients can query `/api/get` or `/api/search`; plain text and timestamped LRC, no guaranteed word timing. Limits vary; respect 429. API access alone does not transfer lyric copyright.
* [Better Lyrics](https://github.com/better-lyrics/api): `/getLyrics` cache hits are public; uncached fetches normally require a key. Two-tier throttling and Retry-After. Do not copy an extension credential.
* [Unison](https://github.com/better-lyrics/unison): public `/lyrics` reads, including rich TTML. Community license restricts eligible applications and requires linked attribution to the project and submitter. Integration needs attribution and identifier matching.
* [LyricsPlus](https://github.com/ibratabian17/LyricsPlus): self-hostable aggregator; `/v1/lyrics/get`, configurable rate limits. The maintainers explicitly disclaim redistribution rights. No default public host or storage permission assumed.
* [KuGou](https://open.kugou.com/): open platform exists, but no verified anonymous licensed lyric retrieval contract identified. Do not implement unofficial signed requests.
* [YouTube](https://developers.google.com/youtube/v3/docs/captions/download): official caption downloads require edit permission. No verified public YouTube Music lyric retrieval API identified.
