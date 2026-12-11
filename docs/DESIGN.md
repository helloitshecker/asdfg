# Visual design and rendering

The screen is treated as an editorial page, not as a menu system. There are no
persistent title bars, shortcut bars, borders around content or ASCII boxes. A
single quiet label identifies the current view, and the rest of the space is
composed from artwork, typography and music state. The application name is
never drawn; `--about` is its only branded surface.

## Composition

Now Playing uses an asymmetric split: large artwork on the left, an oversized
headline and metadata column on the right, lyrics below the metadata, and a
thin progress rail near the bottom. Narrow terminals collapse to a stacked
layout with native-cell typography. The album grid is edge-to-edge artwork with
minimal captions and a short accent rule under the selection. Lyrics are three
progressively dimmed lines centred vertically, with the active line rendered
in the artwork accent. Settings and the equalizer use the same typographic
rhythm but different spatial structures rather than identical panels.

## Colour

Artwork is decoded once per visible item, downscaled, and sampled into a
quantized histogram. Candidate colours are scored by population and chroma;
the best representative becomes the accent. It is not an average RGB value.

Colour interpolation and background mixing are performed in OKLab. The accent
feeds a small semantic palette: a tinted background gradient, surfaces derived
from a neutral dark base, text tones chosen for contrast, and a selection
colour. When artwork is unavailable, a restrained lavender fallback is used.
The contrast of primary text on the background gradient is high by design;
inactive lyric lines use a deliberately lower contrast while remaining legible.

A theme transition interpolates the accent over 800 ms with smoothstep easing
and only schedules animation frames while it is moving. The accent follows the
playing track; browsing views keep that palette instead of introducing
unrelated colours. Reduced-motion mode snaps directly to the target colour.

## Typography

Native-cell text is used for navigation, metadata, settings and lists. Major
headlines are rasterized with Pango/Cairo at terminal pixel density, which
brings HarfBuzz shaping, Unicode fallback, line wrapping and ellipsis. The
resulting RGBA surface is converted to white coverage and blitted through
Notcurses as a pixel visual. Rendered surfaces are retained until the track or
terminal geometry changes; they are not rebuilt per frame.

When the terminal cannot display pixel graphics, the same text is drawn in
native terminal cells with bold styling. No ASCII-art lettering is used.
Lyrics remain native cells for reliable word-level highlighting; the immersive
view achieves scale through spacing and composition rather than pretending
cell text has font sizes.

## Command palette

`:` and Ctrl+K open a translucent elevated command card. It filters a typed
catalogue with prefix-first and subsequence ranking, shows a one-line
description per command, and supports Tab completion, arrow selection and
Enter execution. Argument-taking commands are completed before execution, so
the palette remains useful for paths and numeric values without a second
modal. The card slides up over 170 ms; its suggestions update on each key.

## Motion and redraw

Animations use `CLOCK_MONOTONIC` and eased scalar interpolation, so the same
motion looks correct at any sample rate. Active motion is sampled on a 16 ms
cadence; idle clients block indefinitely on their event descriptors. The
renderer separates **full composition frames** from **partial frames**. A full
frame repaints the ambient gradient, artwork and pixel typography; a partial
frame updates only the playback bar, current lyric, visualizer and command
palette. This keeps 60 fps progress and selection motion from re-uploading the
album cover every frame and avoids needless terminal output. Full frames
refresh cached pixels only when their backing cells have been repainted, which
is why artwork survives partial animation frames. Input never waits for an
animation. There are no implicit timers that re-render while idle.

## Input and accessibility

All actions are keyboard reachable; J/K mirror up/down for Vim-style browsing.
Mouse input is additive: clicking the
progress rail seeks, clicking playback state toggles, clicking the frequency
plot selects an EQ band and sets gain. Contextual help is an overlay, not a
permanent shortcut legend. Errors are transient notices. Reduced motion and a
spectrum toggle live in Settings.
