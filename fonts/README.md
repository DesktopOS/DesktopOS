# Installed fonts

| File | Use |
|---|---|
| `NotoSans.ttf`, `NotoSans-Italic.ttf` | Window text and captions (the default `system.appearance` fonts), upright and italic, each a variable font with every weight from thin to black |
| `JetBrainsMonoNerdFontMono-Regular.ttf` | Terminal cells (the default `system.appearance` monospace font) |
| `JetBrainsMonoNerdFontMono-Bold.ttf` | Terminal bold cells; see [terminal attributes](../services/terminal.md#screen-operations) |
| `CascadiaCode-Regular.ttf` | Optional monospace face and source for the kernel console |
| `CascadiaCode-Bold.ttf` | Bold companion for the optional Cascadia Code family |
| `Arimo.ttf`, `Arimo-Italic.ttf` | Sans serif with Arial's and Helvetica's metrics, for pages that name those; variable in weight |
| `Tinos-*.ttf` | Serif with Times New Roman's metrics: regular, bold, italic and bold italic |
| `Cousine-*.ttf` | Monospace with Courier New's metrics, in the same four styles |
| `NotoSansArabic.ttf`, `NotoSansArmenian.ttf`, `NotoSansBengali.ttf`, `NotoSansDevanagari.ttf`, `NotoSansEthiopic.ttf`, `NotoSansGeorgian.ttf`, `NotoSansHebrew.ttf`, `NotoSansTamil.ttf`, `NotoSansThai.ttf` | Scripts Noto Sans lacks, which fallback draws them with; each variable in weight and width |
| `NotoSansCJK-Regular.ttc` | Chinese, Japanese and Korean, regular weight only: a collection of ten faces, proportional and monospaced, for Japanese, Korean, Simplified Chinese, Traditional Chinese and Hong Kong forms of the same characters |
| `NotoSansSymbols2-Regular.ttf` | Symbols, arrows, shapes and box drawing for fallback |
| `NotoSansMath-Regular.ttf` | Mathematics, with the OpenType `MATH` table a MathML layout reads |
| `Noto-COLRv1.ttf` | Color emoji, which fallback draws characters presented as emoji with |

The system image installs these files under `/Desktop/Fonts`, where drawing's font manager reads
them; a font of the same family and style in `/User/Fonts` replaces one for every program started
afterward (see [library/drawing/README.md](../library/drawing/README.md#where-fonts-are-found)). Built font assets are committed directly;
licenses and source revisions are recorded below. Rendering is described in
[library/drawing/README.md](../library/drawing/README.md#text).

The default monospace family is `JetBrainsMono Nerd Font Mono`. The Mono variant
keeps the added Nerd Font icons within one terminal cell. Its regular and bold
faces are installed with their license and upstream README, which records icon-set
attribution. Explicit `fonts.monospace.family` settings keep the selected family;
the default applies when that setting is absent or the selected font cannot be
opened during Terminal attachment.

The kernel console carries its own copy of one of them: `kernel/kernel/console_font.cpp`
is Cascadia Code Regular rasterized to 8x16 one-bit cells by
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

**Noto Sans, its script fonts, Symbols 2 and Math** — SIL Open Font License 1.1, in
`OFL-Noto.txt`, which lists each family's copyright line above the license. From
[google/fonts](https://github.com/google/fonts) at commit
`e7db6ca603fd4862010383ff17ffd6cc4ffac1c0`, taken unchanged from `ofl/notosans*/` and renamed
without the axis suffix (`NotoSans[wdth,wght].ttf` is `NotoSans.ttf`). The variable files are
hinted, and name nine instances each, one per weight at normal width.

    bfb7bb691513f12e734dc346c03a03f784912432d7e3fa8e56efcf906fe86b3d  NotoSans.ttf
    58e6e0ebd1931b29a365aa2d3e2ee9a9e831a3af7cf3ad1462d4e72154f0b291  NotoSans-Italic.ttf
    63111b5b2e074dd48cc67692e0a2726d86ee94c1c37fe8598257b7b4e87e869e  NotoSansArabic.ttf
    0870908d8318435a5daf1cd280ae15063f990cd9ad60f3e94c734ce9e1ffef71  NotoSansArmenian.ttf
    dcd42978094e584a849c84a51450eeac40c8826057d566ea6d4b9627a403a05a  NotoSansBengali.ttf
    14ec4af41f27482216d1c2229f417ff9b1425e1babb014e57d1d40d03229853e  NotoSansDevanagari.ttf
    0dbccc00b22d180ebd6a4bd8a733918a29e709fa6798023adc3e6cd40da65077  NotoSansEthiopic.ttf
    dc591156f36842d38996c4a7a17fee9bb58e45da3e2cac7a31b7d33de700adb9  NotoSansGeorgian.ttf
    7ef36a2c3593758cdb622e1bdef4f84523e92fbc3ccc667438dd80ff54c2de88  NotoSansHebrew.ttf
    aa3a9b321f4b0bb2c40203ffbde9af89713227866e0e13f76e5b9eeea727cf88  NotoSansTamil.ttf
    5a1c559bb539583c8a1fd99d1c5b9491e5e14478c9cd2bd0970d5c3096cc9ef8  NotoSansThai.ttf
    7d5fb73b7ca67a6798101741f5d280a3d016a56a197afcd4199dbb57b4b82a21  NotoSansSymbols2-Regular.ttf
    3f495fe933c06786e4d5f6d86b8ee70b6753a68ee3b9d87528726de0f6e2c47d  NotoSansMath-Regular.ttf

**Arimo, Tinos and Cousine** — SIL Open Font License 1.1, in `OFL-Arimo.txt`, `OFL-Tinos.txt`
and `OFL-Cousine.txt`. From the same google/fonts commit, out of `ofl/arimo/`, `ofl/tinos/` and
`ofl/cousine/`; Arimo's files are renamed without the axis suffix. That directory has no license
file for Tinos, so `OFL-Tinos.txt` is the one in [googlefonts/tinos](https://github.com/googlefonts/tinos).

    e43898b143ec826ac8cb4034816458a7047fbe0836558de2a1f8c6223ae3e0ca  Arimo.ttf
    a80fc54fd0233c1dfe298577c4d00f5ae81d5bb83510975e473c47e699b7f4ed  Arimo-Italic.ttf
    60a0e8ef0c04dd5dd69ffe91025fa2ae5836cbd35600a82ba031977557e2cb61  Tinos-Regular.ttf
    393269dbab8899f938db19783eca5eac92eb431f7ae0ab45b8349ca895f1a06b  Tinos-Bold.ttf
    5942266ed398b155d7dc23e36833e7ec6be988f2439bdbeb8ef1bede808eaa91  Tinos-Italic.ttf
    a5de79f0fe863ea0954757acb3d47b3ccd0a930ce3dd5b97230cd3866790a06e  Tinos-BoldItalic.ttf
    1da22250675fc4c42fcf3a9736c44bc0570516105331443b663fd5cfbd1412fe  Cousine-Regular.ttf
    17c8a7245156d2253531c9e529474937b09d9f641c5ae7695c5e33f22822eef4  Cousine-Bold.ttf
    ea2a76ae3d0ece9cd59f0d30fdc08dd70e8f5f457beee5b0852a7b50c2286c7c  Cousine-Italic.ttf
    848e858726fee0ae27b754e4cd6a2755209bf1428a8c91f747696d58c33906c3  Cousine-BoldItalic.ttf

**Noto Sans CJK** — SIL Open Font License 1.1, in `OFL-NotoSansCJK.txt`. From
<https://github.com/notofonts/noto-cjk> at tag `Sans2.004` (commit
`523d033d6cb47f4a80c58a35753646f5c3608a78`), `Sans/OTC/NotoSansCJK-Regular.ttc`. Its faces are
CFF outlines with PostScript hints, which FreeType's CFF driver reads.

    b76b0433203017ca80401b2ee0dd69350349871c4b19d504c34dbdd80541690a  NotoSansCJK-Regular.ttc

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
