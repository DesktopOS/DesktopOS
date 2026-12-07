#!/usr/bin/env python3
"""Copy the Chromium sources the system's hardware video decoding builds into external/chromium.

    chromium-import.py COMMIT                 replace the copy with the listed files at COMMIT
    chromium-import.py --check                compare the copy with the commit it records
    chromium-import.py ... --from CHECKOUT    read them from a local Chromium checkout instead

The sources are copied rather than a submodule: Chromium's tree is far larger than the few dozen files
taken from it. Without --from this fetches the one commit, without its files, from Chromium's
repository and checks out only the listed ones. --from reads the commit from a local checkout's
history, such as the Ports repository's (../DesktopOS-Ports/build/gclient/chromium/src), whatever is
checked out there. The commit is recorded in external/chromium/COMMIT. See library/media-proposal.md.
"""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPOSITORY = "https://chromium.googlesource.com/chromium/src.git"

# Paths in Chromium's tree. Chromium's decoders for H.264, HEVC, VP9 and AV1, independent of any
# decoding API, the parsers they read streams with, the VA-API delegates that fill VA's parameters
# from them, and what those include from media/gpu and media/parsers in turn. AV1's parser is
# libgav1's, which is a submodule, external/libgav1. Everything else they include, from base, ui/gfx
# and media/base, the compatibility layer provides. Then test clips.
PATHS = [
    "LICENSE",
    "media/gpu/accelerated_video_decoder.h",
    "media/gpu/av1_decoder.cc",
    "media/gpu/av1_decoder.h",
    "media/gpu/av1_picture.cc",
    "media/gpu/av1_picture.h",
    "media/gpu/codec_picture.cc",
    "media/gpu/codec_picture.h",
    "media/gpu/dolby_vision_metadata.cc",
    "media/gpu/dolby_vision_metadata.h",
    "media/gpu/h264_decoder.cc",
    "media/gpu/h264_decoder.h",
    "media/gpu/h264_dpb.cc",
    "media/gpu/h264_dpb.h",
    "media/gpu/h265_decoder.cc",
    "media/gpu/h265_decoder.h",
    "media/gpu/h265_dpb.cc",
    "media/gpu/h265_dpb.h",
    "media/gpu/macros.h",
    "media/gpu/media_gpu_export.h",
    "media/gpu/vaapi/av1_vaapi_video_decoder_delegate.cc",
    "media/gpu/vaapi/av1_vaapi_video_decoder_delegate.h",
    "media/gpu/vaapi/h264_vaapi_video_decoder_delegate.cc",
    "media/gpu/vaapi/h264_vaapi_video_decoder_delegate.h",
    "media/gpu/vaapi/h265_vaapi_video_decoder_delegate.cc",
    "media/gpu/vaapi/h265_vaapi_video_decoder_delegate.h",
    "media/gpu/vaapi/vaapi_common.cc",
    "media/gpu/vaapi/vaapi_common.h",
    "media/gpu/vaapi/vaapi_decode_surface_handler.h",
    "media/gpu/vaapi/vaapi_video_decoder_delegate.cc",
    "media/gpu/vaapi/vaapi_video_decoder_delegate.h",
    "media/gpu/vaapi/vp9_vaapi_video_decoder_delegate.cc",
    "media/gpu/vaapi/vp9_vaapi_video_decoder_delegate.h",
    "media/gpu/vp8_picture.cc",
    "media/gpu/vp8_picture.h",
    "media/gpu/vp9_decoder.cc",
    "media/gpu/vp9_decoder.h",
    "media/gpu/vp9_picture.cc",
    "media/gpu/vp9_picture.h",
    "media/gpu/vp9_reference_frame_vector.cc",
    "media/gpu/vp9_reference_frame_vector.h",
    "media/parsers/bit_reader_macros.h",
    "media/parsers/h264_bit_reader.cc",
    "media/parsers/h264_bit_reader.h",
    "media/parsers/h264_level_limits.cc",
    "media/parsers/h264_level_limits.h",
    "media/parsers/h264_parser.cc",
    "media/parsers/h264_parser.h",
    "media/parsers/h264_poc.cc",
    "media/parsers/h264_poc.h",
    "media/parsers/h265_nalu_parser.cc",
    "media/parsers/h265_nalu_parser.h",
    "media/parsers/h265_parser.cc",
    "media/parsers/h265_parser.h",
    "media/parsers/h265_poc.cc",
    "media/parsers/h265_poc.h",
    "media/parsers/h26x_parser.cc",
    "media/parsers/h26x_parser.h",
    "media/parsers/vp8_bool_decoder.cc",
    "media/parsers/vp8_bool_decoder.h",
    "media/parsers/vp8_parser.cc",
    "media/parsers/vp8_parser.h",
    "media/parsers/vp9_parser.cc",
    "media/parsers/vp9_parser.h",
    "media/parsers/vp9_raw_bits_reader.cc",
    "media/parsers/vp9_raw_bits_reader.h",
    "media/parsers/vp9_uncompressed_header_parser.cc",
    "media/parsers/vp9_uncompressed_header_parser.h",
    # Intel's VA-API extension for protected content, which the delegates name, under the MIT license.
    "third_party/libva_protected_content/LICENSE",
    "third_party/libva_protected_content/va_protected_content.h",
    # Chromium's tests of the decoders, which drive them through a fake accelerator, and of the
    # parsers, with the builders of streams they write test streams with.
    "media/filters/h26x_annex_b_bitstream_builder.cc",
    "media/filters/h26x_annex_b_bitstream_builder.h",
    "media/gpu/av1_decoder_unittest.cc",
    "media/gpu/h264_builder.cc",
    "media/gpu/h264_builder.h",
    "media/gpu/h264_decoder_unittest.cc",
    "media/gpu/h265_builder.cc",
    "media/gpu/h265_builder.h",
    "media/gpu/h265_decoder_unittest.cc",
    "media/parsers/ivf_parser.cc",
    "media/parsers/ivf_parser.h",
    "media/parsers/h264_bit_reader_unittest.cc",
    "media/parsers/h264_parser_unittest.cc",
    "media/parsers/h264_poc_unittest.cc",
    "media/parsers/h265_nalu_parser_unittest.cc",
    "media/parsers/h265_parser_unittest.cc",
    "media/parsers/h265_poc_unittest.cc",
    "media/parsers/vp8_bool_decoder_unittest.cc",
    "media/parsers/vp8_parser_unittest.cc",
    "media/parsers/vp9_parser_unittest.cc",
    "media/parsers/vp9_raw_bits_reader_unittest.cc",
    "media/parsers/vp9_uncompressed_header_parser_unittest.cc",
    # How Chromium builds libvpx, which the system's port builds the same way, at the libvpx revision
    # Chromium's DEPS pins: the sources for each configuration, and the configurations libvpx's
    # configure script wrote for Linux on 64-bit ARM, with high bit depth, and on x86-64.
    "third_party/libvpx/libvpx_srcs.gni",
    "third_party/libvpx/source/config/vpx_version.h",
    *[
        f"third_party/libvpx/source/config/linux/{configuration}/{name}"
        for configuration in ("arm64-highbd", "x64")
        for name in (
            "vp8_rtcd.h",
            "vp9_rtcd.h",
            "vpx_config.c",
            "vpx_config.h",
            "vpx_dsp_rtcd.h",
            "vpx_scale_rtcd.h",
        )
    ],
    "third_party/libvpx/source/config/linux/x64/vpx_config.asm",
    # Clips the media engine's tests read: H.264 with AAC, AV1 with Opus, a picture turned and not,
    # AAC in ADTS frames, AAC alone in a fragmented MP4, HEVC in 8 and 10 bits, VP9, four blocks of
    # known colors in each codec, and WebM and Matroska: VP8 with Vorbis, AV1, Opus alone, Vorbis
    # alone, and H.264 in a file that says nothing of how long it lasts.
    "media/test/data/bear.mp4",
    "media/test/data/bear-320x240-v_frag-hevc.mp4",
    "media/test/data/bear-320x240-v_frag-vp9.mp4",
    "media/test/data/quick-brown-fox-1280x720-hevc-rext-8bit-420-no-audio.mp4",
    "media/test/data/quick-brown-fox-1280x720-hevc-rext-10bit-420-no-audio.mp4",
    "media/test/data/four-colors.mp4",
    "media/test/data/four-colors-hevc.mp4",
    "media/test/data/four-colors-av1.mp4",
    "media/test/data/four-colors-vp9.webm",
    "media/test/data/bear.webm",
    "media/test/data/bear-av1.webm",
    "media/test/data/bear-opus.webm",
    "media/test/data/bear-320x240-audio-only.webm",
    "media/test/data/testsrc-no-durations-h264.mkv",
    "media/test/data/bear-av1-opus.mp4",
    "media/test/data/bear_rotate_0.mp4",
    "media/test/data/bear_rotate_90.mp4",
    "media/test/data/bear-audio-lc-aac.aac",
    "media/test/data/bear-640x360-a_frag.mp4",
    # Containers and codecs the system names but leaves to media extensions: AC-3 and E-AC-3 in MP4,
    # PCM in QuickTime, and AVI, ASF, Flash video, a transport stream, a program stream, Ogg
    # Theora and AC-3 and E-AC-3 alone.
    "media/test/data/bear-ac3-only-frag.mp4",
    "media/test/data/bear-eac3-only-frag.mp4",
    "media/test/data/bear_pcm_s16be.mov",
    "media/test/data/bear.avi",
    "media/test/data/bear.asf",
    "media/test/data/bear.flv",
    "media/test/data/bear-audio-mp4a.69.ts",
    "media/test/data/bear.mpeg",
    "media/test/data/bear.ogv",
    "media/test/data/bear.ac3",
    "media/test/data/bear.eac3",
    # Sound the engine decodes with small decoders, as containers carry it: MP3, whose frames the
    # decoders' test puts in Matroska, and FLAC in MP4.
    "media/test/data/sfx.mp3",
    "media/test/data/sfx-flac.mp4",
    # Streams the decoders' and parsers' tests read.
    *[
        f"media/test/data/{name}"
        for name in (
            "av1-I-frame-1280x720",
            "av1-I-frame-320x240",
            "av1-I-frame-320x240-agtm.ivf",
            "av1-film_grain.ivf",
            "av1-monochrome-I-frame-320x240-8bpp",
            "av1-show_existing_frame.ivf",
            "av1-svc-L1T2.ivf",
            "av1-svc-L2T2.ivf",
            "bbb.hevc",
            "bear-1280x720-hevc-10bit-hdr10.hevc",
            *[f"bear-320x180-10bit-frame-{index}.{kind}" for index in range(4) for kind in ("h264", "hevc")],
            *[f"bear-320x192-{profile}-frame-{index}.h264" for profile in ("baseline", "high") for index in range(4)],
            *[f"bear-frame{index}.hevc" for index in range(6)],
            "bear-av1-320x180-10bit.webm",
            "bear-av1-480x360.webm",
            "bear-sps-pps.hevc",
            "bear.hevc",
            "bear_av1_720p_444_10bit.ivf",
            "bear_av1_720p_444_8bit.ivf",
            "blackwhite_yuv444p-frame.h264",
            "blackwhite_yuv444p-frame.hevc",
            "reference-frame-scaling-test.ivf",
            "test-25fps.h264",
            "test-25fps.vp8",
            "test-25fps.vp9",
            "test-25fps.vp9_2",
        )
    ],
]

root = Path(__file__).resolve().parent.parent / "external" / "chromium"

# What the copy holds besides the listed files.
OWN = {"COMMIT", "README.md"}


def fetch(commit: str, into: Path) -> Path:
    clone = into / "src"
    clone.mkdir()

    def git(*arguments: str) -> None:
        subprocess.run(["git", "-C", str(clone), *arguments], check=True)

    git("init", "--quiet")
    git("remote", "add", "origin", REPOSITORY)
    git("sparse-checkout", "set", "--no-cone", *[f"/{path}" for path in PATHS])
    git("fetch", "--quiet", "--depth", "1", "--filter=blob:none", "origin", commit)
    git("checkout", "--quiet", "FETCH_HEAD")
    return clone


def read(commit: str, checkout: Path, into: Path) -> Path:
    tree = into / "src"
    for path in PATHS:
        shown = subprocess.run(
            ["git", "-C", str(checkout), "show", f"{commit}:{path}"], check=False, capture_output=True
        )
        if shown.returncode:
            sys.exit(f"{path} is not in {checkout} at {commit}")
        (tree / path).parent.mkdir(parents=True, exist_ok=True)
        (tree / path).write_bytes(shown.stdout)
    return tree


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("commit", nargs="?")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--from", dest="checkout", type=Path, help="a local Chromium checkout to read from")
    arguments = parser.parse_args()

    if arguments.check:
        commit = (root / "COMMIT").read_text().strip()
    elif arguments.commit:
        commit = arguments.commit
    else:
        parser.error("name a commit, or pass --check")

    with tempfile.TemporaryDirectory() as temporary:
        tree = (
            read(commit, arguments.checkout, Path(temporary)) if arguments.checkout else fetch(commit, Path(temporary))
        )
        for path in PATHS:
            if not (tree / path).is_file():
                sys.exit(f"{path} is not in Chromium at {commit}")

        if arguments.check:
            differing = [
                path
                for path in PATHS
                if not (root / path).is_file() or (root / path).read_bytes() != (tree / path).read_bytes()
            ]
            copied = {
                str(path.relative_to(root))
                for path in root.rglob("*")
                if path.is_file() and str(path.relative_to(root)) not in OWN
            }
            extra = sorted(copied - set(PATHS))
            for path in differing:
                print(f"differs from {commit}: {path}")
            for path in extra:
                print(f"not in the list: {path}")
            return 1 if differing or extra else 0

        for entry in root.iterdir() if root.is_dir() else []:
            if entry.name not in OWN:
                shutil.rmtree(entry) if entry.is_dir() else entry.unlink()
        for path in PATHS:
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(tree / path, root / path)
        (root / "COMMIT").write_text(commit + "\n")
        print(f"Copied {len(PATHS)} files at {commit}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
