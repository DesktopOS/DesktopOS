# The fonts

Four files, and what each one is for:

| | | |
|---|---|---|
| `NotoSans-Regular.ttf` | Noto Sans | window chrome |
| `NotoSans-Bold.ttf` | Noto Sans Bold | a window's caption |
| `CascadiaCode-Regular.ttf` | Cascadia Code | the console's cells |
| `CascadiaCode-Bold.ttf` | Cascadia Code Bold | the console's bold |

They are installed at `/Desktop/Fonts` by the system volume, and `library/font` opens them there.

## Why they are committed rather than submoduled

Everything else this tree takes from outside is a submodule under `external/`, and these are not,
for two reasons that hold for both families.

A built `.ttf` is not source. The rule `external/meson.build` states is about never patching
upstream source in place; there is nothing here to patch and nothing to compile. What upstream
publishes and what this tree consumes are the same bytes.

And neither family distributes those bytes in a git tree worth cloning. `microsoft/cascadia-code`
holds `.ufo` sources and builds the fonts with fontmake in CI, so its git tree contains no `.ttf`
at all. `notofonts/NotoSans` does carry built files, in a repository of thirty-four megabytes, for
the one megabyte of it wanted here.

## Provenance

Verify a file with `shasum -a 256`.

**Noto Sans** — SIL Open Font License 1.1, in `OFL-NotoSans.txt`.
From <https://github.com/notofonts/NotoSans> at commit
`f10dc31fb679345cf9ab0cc4fdca061d03a78b82`, taken from `fonts/ttf/hinted/instance_ttf/`. The
hinted static instances rather than the variable file: this tree ships two weights and does not
vary them, and the hinting is the point at the sizes a caption is drawn at.

    34fcb1c5138655fe0f94b065dda8990bc6ef1c8a5e4746dbb77ec7ee15ad3462  NotoSans-Regular.ttf
    de8bb687e283efa75ae6b6aad8915a1d25a54168d696a328b37d947bb7a5ccc3  NotoSans-Bold.ttf

**Cascadia Code** — SIL Open Font License 1.1, in `OFL-CascadiaCode.txt`.
From <https://github.com/microsoft/cascadia-code> release `v2407.24`, out of
`CascadiaCode-2407.24.zip` at `ttf/static/`.

    c33ef522cdfeff99907fb54f3e97152bb18bfb9b56ec2fef4d4ceec51c8974a4  CascadiaCode-Regular.ttf
    58197c5c3ba2967d4780b0ef8aee72d0cbbfa42885ddede9ec96fa7a1df5aead  CascadiaCode-Bold.ttf

Cascadia Code rather than Cascadia Mono, which is the same outlines without the programming
ligatures. Nothing here applies a ligature: they are `GSUB` substitutions and this system does no
shaping, so the two files render identically today. Keeping the one that carries the table is what
makes turning shaping on later a decision rather than a second download.
