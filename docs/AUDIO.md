# Audio engine

## Pipeline

```
file → avformat_open_input (whitelisted local demuxers)
     → selected audio stream → avcodec
     → swresample → interleaved F32 stereo at 48 kHz
     → optional ReplayGain avfilter graph
     → optional 16-biquad parametric bank (crossfaded parameter changes)
     → saturating clamp
     → 16 384-frame SPSC ring
     → PipeWire process callback → device
```

FFmpeg's own APIs are used throughout; the executable is never spawned. The
decoder asks swresample for the exact output bound, allocates one scratch block
per decoded frame outside the realtime callback, applies DSP, and writes to the
ring. The PipeWire callback copies available frames (or silence when paused),
reads `pw_time` for queued, buffered and device latency, and advances a published
frame counter. The visible position is derived from consumed frames minus
estimated output latency. It therefore follows audible audio rather than the
decoder head.

The ring is single-producer/single-consumer. Head and tail are 64-bit atomics;
the producer never touches the callback's tail without an acquire. When the
ring is full, the decoder sleeps on a semaphore that the callback posts when it
consumes frames. No allocation, blocking lock, logging or filesystem access
occurs in the process callback.

## Formats and negotiation

Any demuxer installed with FFmpeg is usable within a local-file whitelist that
covers FLAC, WAV, MP3, AAC/MP4, Opus/Vorbis/Ogg, AIFF, WavPack, APE, TTA, WMA and
Matroska. The input whitelist prevents network or device protocols from being
opened through a crafted path. The app always negotiates F32 stereo at 48 kHz
for the DSP graph; source rate, channel count, codec and bitrate are reported in
Settings. This means non-48 kHz sources are resampled, so the app does not claim
bit-perfect output. "ReplayGain" and "Resampling filter" are explicitly separate
from any claim about the system mixer or hardware.

ReplayGain prefers stream side data and falls back to `REPLAYGAIN_TRACK_GAIN`
and `REPLAYGAIN_TRACK_PEAK` tags. Gain is clamped to a sane range and reduced to
avoid clipping when the peak tag is available. It runs in an FFmpeg
`abuffer → volume → abuffersink` graph; it is not applied when the tag is absent.

## Seeking and pause

A seek tears down the current audio object and opens a new one at the requested
position. `av_seek_frame` targets the nearest preceding keyframe; decoded
frames before the exact requested timestamp are skipped. Pause is implemented by
deactivating the PipeWire stream, so the device is released and the app produces
no clock advance. Resume reactivates the stream and continues at the same ring
position. This is robust at the cost of a small resume transition.

## Equalizer

Filters are RBJ cookbook biquads in transposed direct form II. The default
graphic set is 31, 62, 125, 250, 500, 1k, 2k, 4k, 8k and 16 kHz with peaking
filters; additional filters can be imported from AutoEQ parametric files,
including low-shelf and high-shelf types. The plotted response is the complex
magnitude of the combined transfer function at each pixel's frequency, not
connected band gains. Tests verify that a +6 dB peaking filter measures +6 dB at
its centre and that shelf filters reach their gain at the band edges.

Gain changes are computed into a second bank and crossfaded over 256 samples, so
adjustments do not click. A preamp scales the input; output is clamped after the
graph. DSP bypass returns the unprocessed converted signal.

## Spectrum

The output callback stores 2 048 mono-summed frames from the post-volume signal.
The UI thread runs a Hann window and a real-input FFT via `av_tx`, groups bins
into 32 logarithmic bands, converts to dB, normalizes, and applies peak decay.
No synthetic animation is used: bars reflect actual output samples. The
visualizer only captures while enabled and only draws while playing.

## Device handling

The stream autoconnects to the default sink or to the PipeWire node name given
to `asdfg device`. Pausing deactivates it. Stream errors propagate into the
daemon state, which stops the current track; the next play attempt reconnects.
There is no automatic resume after a device disappears mid-track, and the app
does not inspect device formats beyond what PipeWire negotiates.

## Outstanding audio work

Gapless playback and crossfade are not implemented: each track creates a new
stream, so there is a short silent boundary. Output is always 48 kHz stereo
float and therefore is not bit-perfect even for lossless sources. The position
estimate depends on PipeWire's latency report and has not been validated against
hardware loopback.
