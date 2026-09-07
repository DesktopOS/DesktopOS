# Text

Everything that draws a character on this system goes through `libfont.so`. There are two callers:
the Compositor draws a window's caption and the Console draws its cells.

## What is here

A **`Font`** is a font file, mapped. A **`Face`** is that file at one size. The split is what a
caller wants: the Console remakes its face when the window's scale changes and does not remap the
file to do it, and the Compositor does the same when the screen's mode changes.

A **`Glyph`** is one character rasterized: eight-bit coverage, `width * height` bytes with nothing
between the rows, 0 the paper and 255 the ink. What a caller does with that is its own. **`draw`**
mixes it into a buffer in one colour, which is what both callers want; `mix` is that arithmetic on
its own, for a caller with its own reason to blend two colours.

`Face::glyph` caches. A glyph asked for twice is rasterized once, and the coverage of every glyph a
face has drawn lives in one growing arena rather than in an allocation each — written once, read
for as long as the face is open, freed together. Nothing is evicted: one face at one size is a few
hundred glyphs and tens of kilobytes, and a cache that forgets is a cache that has to decide what
to forget.

FreeType is the engine, configured in `ports/freetype` and compiled by `external/meson.build`. The
TrueType interpreter is on, so a font's own hinting instructions run and a stem at eleven pixels
lands on the pixel grid; the autohinter is behind it for a face whose instructions are poor.

## Why a library and not a service

The argument for a service is one glyph cache for the machine. It is weaker than it looks.

The expensive thing is the font file, and it is *already* shared: a font is opened read-only off a
volume mounted read-only, so the pages under the mapping are the file's own and every process that
opens the same font gets the same page frames. What a service would add to that is one shared copy
of a few hundred rasterized glyphs — tens of kilobytes — against a round trip on every cache miss.

`services/windows.md` also says that pixels cross no channel, and the whole `acquire`/`commit`
design rests on it. A service handing back glyph bitmaps would be the exception that makes that
untrue. One handing back a pageset of a glyph atlas would not, and that is the shape to reach for
if a third and fourth caller ever make the cache worth sharing.

It could not live in `libwindow.so` either. That is the object a program that draws into a window
links, and the Compositor is not one: it *serves* that interface rather than calling it.

## The split inside it

`face.cpp` has no file, no channel and no system call in it. It compiles for the build machine as
well as for the target, which is what lets `font-test` and the compositor's `frame-test` rasterize
the real installed Noto Sans and read the pixels back. `catalog.cpp` is the half that opens a file
and does not compile natively.

That is the same split `services/compositor` already makes between `compositor.cpp` and the four
files beside it, and for the same reason: what is arithmetic should be checkable without a screen.

## What is deliberately not here

**Shaping.** One glyph per codepoint, advances from the face. No `GSUB`, so no ligatures and no
contextual forms; no `GPOS`, so no pair kerning beyond what a face builds into its advances. That
is enough for a window title and it is what a terminal grid requires — a terminal that shaped its
text would not have a grid. HarfBuzz is the answer when something needs more, and nothing does.

**Bidirectional text.** A run is laid out left to right. Arabic and Hebrew need a reordering pass
above this, not a change to it.

**Colour glyphs.** Emoji fonts carry bitmap or vector colour tables; a glyph here is coverage in
one channel, and the load flags say so.

**Subpixel rendering.** LCD filtering needs the order the panel's subpixels are in, and virtio-gpu
negotiates no EDID — there is nothing to ask.

**A font catalog.** `Font::open` takes a name and looks in `/Desktop/Fonts`. There is no search
path, no family-and-style resolution and no way to install a font, because nothing installs one:
the four files there are laid down by the build. See `fonts/README.md`.

**A shared drawing target.** `Target` here, `Output` in the compositor's frame, `Buffer` in its
scene and `Surface` in the window library are four near-identical structs with a `rowAt` each.
Collapsing them into one is worth doing and is a change of its own.
