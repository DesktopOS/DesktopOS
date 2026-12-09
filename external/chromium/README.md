# Chromium's video decoders

Chromium's decoders for H.264, HEVC, VP9 and AV1 (`media/gpu/*_decoder`), which keep a stream's
reference pictures and say which picture to decode with which references without naming a
decoding API; the parsers they read streams with (`media/parsers`); and the delegates that fill
VA-API's picture and slice parameters from them (`media/gpu/vaapi/*_delegate`), with what those
include from `media/gpu` and `media/parsers` in turn. They are the system's way to decode on a GPU
through VA-API, planned in [library/media-proposal.md](../../library/media-proposal.md#hardware-decoding).
They compile unmodified against the
[compatibility layer](../../library/media/chromium/README.md) that gives them what they include from
Chromium's `base`, `ui/gfx` and `media/base`. AV1's streams are parsed by libgav1, which Chromium
takes from its own repository and is a submodule here, [external/libgav1](../libgav1), at the
revision this commit of Chromium's `DEPS` pins. Chromium's tests of the decoders and parsers, with
the stream builders and IVF reader those use, are copied too, and run on the build machine. Intel's
VA-API extension for protected content (`third_party/libva_protected_content`), which the delegates
name, comes with them.

Copied with them are Chromium's lists of libvpx's sources and the configurations libvpx's
configure script wrote for it (`third_party/libvpx`), which the
[libvpx port](../../ports/libvpx/README.md) builds from, and some of Chromium's test clips
(`media/test/data`), which the [media engine's](../../library/media/README.md) host test and the
test suite's previews play, and the decoders' and parsers' tests read.

The files keep their places in Chromium's tree, at the commit in [COMMIT](COMMIT) of
<https://chromium.googlesource.com/chromium/src>, the revision the Ports repository's Chromium is
built from (156.0.8078.149). They are copied rather than a submodule, since Chromium's tree is far
larger than the files taken from it.

[tools/chromium-import.py](../../tools/chromium-import.py) holds the list of files.
`tools/chromium-import.py COMMIT` replaces them with the listed files at another commit, and
`tools/chromium-import.py --check` reports any file that differs from the recorded commit, so a
local edit cannot go unnoticed. Either fetches only the listed files from Chromium's repository,
or with `--from` reads them from a local checkout's history, such as the Ports repository's
`build/gclient/chromium/src`. A file this tree needs that is not listed is added to the list, not
copied by hand.

The files are under Chromium's three-clause BSD license, [LICENSE](LICENSE), which permits
redistribution in source and binary form with the notice kept, but for Intel's header, which is
under the MIT license in [its own](third_party/libva_protected_content/LICENSE), and
`media/test/data/bbb.hevc`, a clip of the Blender Foundation's *Big Buck Bunny*
(© 2008 Blender Foundation, www.bigbuckbunny.org), which is under the Creative Commons
Attribution 3.0 license. The clips are placed only in the test media's data volume, and only
some of them.
