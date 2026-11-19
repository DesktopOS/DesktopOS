# Chromium's video decoders

Chromium's decoders for H.264, HEVC and VP9 (`media/gpu/*_decoder`), which keep a stream's
reference pictures and say which picture to decode with which references without naming a
decoding API; the parsers they read streams with (`media/parsers`); and the delegates that fill
VA-API's picture and slice parameters from them (`media/gpu/vaapi/*_delegate`), with what those
include from `media/gpu` and `media/parsers` in turn. They are the system's way to decode on a GPU
through VA-API, planned in [library/media-proposal.md](../../library/media-proposal.md#hardware-decoding).
Nothing builds them yet: the compatibility layer they will compile against, unmodified, providing
what they include from Chromium's `base`, `ui/gfx` and `media/base`, comes next.

Six of Chromium's test clips (`media/test/data`) are copied too, which the
[media engine's](../../library/media/README.md) host test and the test suite's previews play.

The files keep their places in Chromium's tree, at the commit in [COMMIT](COMMIT) of
<https://chromium.googlesource.com/chromium/src>, the revision the Ports repository's Chromium is
built from (156.0.8078.88). They are copied rather than a submodule, since Chromium's tree is far
larger than the files taken from it.

[tools/chromium-import.py](../../tools/chromium-import.py) holds the list of files.
`tools/chromium-import.py COMMIT` replaces them with the listed files at another commit, and
`tools/chromium-import.py --check` reports any file that differs from the recorded commit, so a
local edit cannot go unnoticed. Either fetches only the listed files from Chromium's repository,
or with `--from` reads them from a local checkout's history, such as the Ports repository's
`build/gclient/chromium/src`. A file this tree needs that is not listed is added to the list, not
copied by hand.

The files are under Chromium's three-clause BSD license, [LICENSE](LICENSE), which permits
redistribution in source and binary form with the notice kept. The clips are placed only in the
test media's data volume.
