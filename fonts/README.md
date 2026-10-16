# Installed fonts

| File | Use |
|---|---|
| `NotoSans-Regular.ttf` | Window text |
| `NotoSans-Bold.ttf` | Window captions (the default `system.appearance` caption font) |
| `JetBrainsMonoNerdFontMono-Regular.ttf` | Terminal cells (the default `system.appearance` monospace font) |
| `JetBrainsMonoNerdFontMono-Bold.ttf` | Terminal bold cells; see [terminal attributes](../services/terminal.md#screen-operations) |
| `CascadiaCode-Regular.ttf` | Optional monospace face and source for the kernel console |
| `CascadiaCode-Bold.ttf` | Bold companion for the optional Cascadia Code family |
| `Noto-COLRv1.ttf` | Color emoji, which fallback draws characters presented as emoji with |

The system image installs these files under `/Desktop/Fonts`, where drawing's font manager reads
them; a font of the same family and style in `/User/Fonts` replaces one for every program started
afterwards (see [library/drawing/README.md](../library/drawing/README.md#where-fonts-are-found)). Built font assets are committed directly;
licenses and source revisions are recorded below. Rendering is described in
[library/drawing/README.md](../library/drawing/README.md#text).

The default monospace family is `JetBrainsMono Nerd Font Mono`. The Mono variant
keeps the added Nerd Font icons within one terminal cell. Its regular and bold
faces are installed with their license and upstream README, which records icon-set
attribution. Explicit `fonts.monospace.family` settings keep the selected family;
the default applies when that setting is absent or the selected font cannot be
opened during Terminal attachment.

The kernel console carries its own copy of one of them: `kernel/kernel/console_font.cpp`
is Cascadia Code Regular rasterised to 8x16 one-bit cells by
[tools/mkconsolefont.py](../tools/mkconsolefont.py), and committed because the kernel
should not need a font engine to build. The bitmaps are a modified version of the font, so
they are under the OFL as it is, and the image's copy of `OFL-CascadiaCode.txt` covers the
kernel's copy too. Regenerate it by running that tool; `--preview` draws every glyph as text
first.

## Provenance

Verify a file with `shasum -a 256`.

**JetBrainsMono Nerd Font Mono** — JetBrains Mono 2.304 patched by
[Nerd Fonts release `v3.5.1`](https://github.com/ryanoasis/nerd-fonts/releases/tag/v3.5.1).
The static regular and bold Mono faces are taken unchanged from
[`JetBrainsMono.tar.xz`](https://github.com/ryanoasis/nerd-fonts/releases/download/v3.5.1/JetBrainsMono.tar.xz).
The archive's SHA-256 is
`04d5e8f903693f9dd13e16f867e994834e681eb3c72c0d337a770dcda09010cf`.
Its SIL Open Font License 1.1 is in [OFL-JetBrainsMono.txt](OFL-JetBrainsMono.txt),
and its icon-set attribution and variant descriptions are preserved in
[README-JetBrainsMono-NerdFont.md](README-JetBrainsMono-NerdFont.md).

    f2a5ea6cfab397445ffab00c0370927b66d61e560a05db5db271b42006381c1a  JetBrainsMonoNerdFontMono-Regular.ttf
    bfcf9a917276ffc058867d87cbc8a5b2f1ab0f4b710e9170dc02763ccb80bd4b  JetBrainsMonoNerdFontMono-Bold.ttf

**Noto Sans** — SIL Open Font License 1.1, in `OFL-NotoSans.txt`.
From <https://github.com/notofonts/NotoSans> at commit
`f10dc31fb679345cf9ab0cc4fdca061d03a78b82`, taken from `fonts/ttf/hinted/instance_ttf/`. These are hinted static instances for the two installed weights.

    34fcb1c5138655fe0f94b065dda8990bc6ef1c8a5e4746dbb77ec7ee15ad3462  NotoSans-Regular.ttf
    de8bb687e283efa75ae6b6aad8915a1d25a54168d696a328b37d947bb7a5ccc3  NotoSans-Bold.ttf

**Cascadia Code** — SIL Open Font License 1.1, in `OFL-CascadiaCode.txt`.
From <https://github.com/microsoft/cascadia-code> release `v2407.24`, out of
`CascadiaCode-2407.24.zip` at `ttf/static/`.

    c33ef522cdfeff99907fb54f3e97152bb18bfb9b56ec2fef4d4ceec51c8974a4  CascadiaCode-Regular.ttf
    58197c5c3ba2967d4780b0ef8aee72d0cbbfa42885ddede9ec96fa7a1df5aead  CascadiaCode-Bold.ttf

**Noto Color Emoji** — SIL Open Font License 1.1, in `OFL-NotoEmoji.txt`.
From <https://github.com/googlefonts/noto-emoji> at commit
`1ffdd21391dd1f25c081fa93a9dea0c7c029442b`, taken from `2D/fonts/`. The COLRv1 form: glyphs are
vector paint graphs that Skia draws through FreeType at any size, a fraction of the size of the
bitmap form. Its family is `Noto Color Emoji`. It covers Emoji 18, which is newer than the Unicode
17.0 the C library's tables come from (library/text.md), so the newest emoji draw but `wcwidth`
calls them unassigned.

    b8e25ea68db82f9e4d0aee921f4420be2be39887bd5c893a2ad98710531f9d0c  Noto-COLRv1.ttf
