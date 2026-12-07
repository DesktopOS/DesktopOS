# Chromium's decoders' compatibility layer

The headers in [include](include) let the Chromium sources copied into
[external/chromium](../../../external/chromium/README.md) compile unmodified: its decoders for
H.264, HEVC, VP9 and AV1, the parsers they read streams with, and the delegates that fill VA-API's
parameters from them. Each header stands at the path Chromium includes it from and gives what the
copied files use of it, written for the system rather than taken from Chromium, so these headers
define Chromium's namespaces (`base`, `gfx`, `media`, and a little of `logging`, `absl` and
`skhdr`), as a compatibility layer may ([AGENTS.md](../../../AGENTS.md)).
[library/media-proposal.md](../../media-proposal.md#hardware-decoding) is the plan they serve.

## What it gives

- **`base`**: logging and checks ([logging.h](include/base/logging.h), [logging.cpp](logging.cpp)),
  `span` with Chromium's additions over `std::span`, `CheckedNumeric` and the checked and
  saturating conversions, byte order conversions, reference counting, `raw_ptr` and `raw_span` as
  a plain pointer and span, `HeapArray`, `SpanReader`, and features read as fixed answers
  ([feature_list.h](include/base/feature_list.h)). `circular_deque` is `std::deque` and `flat_map`
  is `std::map`, whose interfaces they share.
- **`ui/gfx`**: `Size`, `Rect` and `Point`, the range part of `ColorSpace`, and `HDRMetadata`, with
  Skia's light level and mastering display structures.
- **`media/base`**: `DecoderBuffer`, `VideoColorSpace`, the codec profiles and chroma samplings,
  `BitReader`, `Ranges`, and the subsample and decryption types the parsers name.
- **VA-API**: the `VaapiWrapper` the delegates fill a decode context through, over libva
  ([vaapi_wrapper.h](include/media/gpu/vaapi/vaapi_wrapper.h),
  [vaapi_wrapper.cpp](vaapi_wrapper.cpp)), and `ScopedID` and `ScopedVABuffer`
  ([vaapi_utils.h](include/media/gpu/vaapi/vaapi_utils.h)). It does only what the delegates ask of
  it, and makes and destroys the decode context for the [media engine](../README.md#decoding-on-the-gpu),
  which makes the surfaces and post-processes them itself. Chromium's own wrapper, which also
  encodes, post-processes and shares surfaces, is left behind.
- **libgav1**: its own headers, from the submodule [external/libgav1](../../../external/libgav1) at
  the revision Chromium's `DEPS` pins, included at Chromium's paths
  ([include/third_party/libgav1](include/third_party/libgav1/src/src/obu_parser.h)). Chromium's AV1
  decoder reads streams with its parser. [meson.build](../meson.build) compiles the sources Chromium
  compiles for that, with Chromium's definitions, and none of libgav1's own decoder. A new Chromium
  commit may need libgav1 moved with it.

## Choices

- **Checks as in an official Chromium build.** `CHECK` and `NOTREACHED()` end the program when they
  fail; `DCHECK` and its comparisons compile, so their conditions are still checked by the compiler,
  and are never evaluated, in the system and in the host test alike. `LOG(WARNING)` and above go to
  standard error; the verbose and debug logs compile, so what they
  stream is still checked, and never run.
- **Features are fixed.** Each feature the copied files read is on or off as Chromium has it by
  default, and the build flags are those of an operating system that is none Chromium names
  ([build_config.h](include/build/build_config.h)), with HEVC decoding on and Dolby Vision off.
- **No protected content.** The types for encrypted streams exist, since the parsers and decoders
  name them, but the system's buffers carry no decryption configuration and `VaapiWrapper` never
  has a protected session. Only Chromium's tests set one.
- **No VP8 on the GPU.** The HP laptop's engine does not decode it, and no VP8 decoder or delegate
  is copied. VP8's picture and parser compile because the VA-API pictures name them.
- **No tone mapping.** The messages that carry adaptive global tone mapping
  ([agtm.h](include/media/base/agtm.h)) are not read.

## Tests

Chromium's own tests of the decoders, which drive them through a fake accelerator, and of the
parsers, with the stream builders they write test streams with, are copied too, and run on the
build machine as the `Chromium video decoders` host test
([meson.build](../meson.build)), with GoogleTest and GoogleMock from `external/googletest`. The
headers only they include, such as reading a test file whole, are in [testing](testing), and their
streams are among the test clips in `external/chromium/media/test/data`. Where Chromium's AV1 test
reads WebM files with FFmpeg, the headers in its place
([ffmpeg_common.h](testing/media/ffmpeg/ffmpeg_common.h)) read them with the media engine's own
reader, so the decoder is given the packets the engine gives it. Its fuzz test runs its seeds alone.
Its test of adaptive tone mapping's messages is left out of the run.
