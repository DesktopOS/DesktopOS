# Proposal: playing video and other media

Status: proposal, accepted on 2026-11-19 with the decisions under [Decisions](#decisions). Built
so far: the [related work](#related-work) marked there; [phase 1](#phases) but for MPEG-2, the
[media engine](media/README.md), which plays films and sound in the preview of Files and the file
dialogs ([films](ui/files.md#films)); phase 2, the [Viewer](../apps/viewer/README.md); phase 3,
decoding H.264, HEVC, VP9 and AV1 on the GPU through VA-API with Chromium's decoders
([decoding on the GPU](media/README.md#decoding-on-the-gpu)), which has played films on the laptop,
though not AV1, which only the XPS 13's engine decodes;
and of phase 4, [embedded surfaces](../services/windows.md#embedded-surfaces) taking the window's
own pixel formats and video samples, NV12 and P010, which films are shown on, and buffers of samples
in the GPU's memory, which pictures decoded on the GPU are shown from where they were decoded, not
yet run; and [media extensions](media/extensions.md), which read and decode what the system names
but does not play itself.
The laptop's video engine also decodes through VA-API ([drivers/video.md](../drivers/video.md)) for
Chromium, which plays video with its own FFmpeg. This page is the plan for the system to play video
itself, in both the preview and the Viewer, and the one place that plan is described.

## Goals

- **One engine for every place media is shown**: Files' preview, the file dialogs' preview and a
  standalone [viewer application](#the-viewer-application). Each shows what Previewer decodes,
  so a format added to one is added to all.
- **Hardware decoding where the GPU has it**, with a software decoder for every codec, which is
  what runs where the GPU has none, as under QEMU. Hardware decoding is available in the preview
  as well as the viewer.
- **Seeking everywhere**, with the same behavior in each place.
- **Only permissively licensed code in the system.** No GPL and no LGPL. Codecs covered by patents
  are acceptable, as they are for Chromium's and Mesa's builds
  ([video.md](../drivers/video.md#codecs)).

## The viewer application

[Viewer](../apps/viewer/README.md), a system application that opens a file, several files or a
folder and shows each in turn, is built: a folder becomes a playlist of what in it the Viewer
declares, played in order or shuffled, repeating or not, moving on after an interval in a slide
show or at a recording's end, and shown full screen. Its README is the description of it.

- **It shares the preview's parts.** The preview window and the Viewer each show a
  `PreviewPane` ([preview_pane.h](../user-include/ui/files/preview_pane.h)), with its transport
  controls, and decode with `ui::files::decode`.
- **It reads nothing itself.** It sees what it was opened with, through the
  [powerbox](../services/open.md#the-powerbox), and declares no folders. File types come from the
  Open service's [sniffer](../services/open.md#the-sniffer), and every item is decoded in a helper
  of its own.
- **Switching is immediate.** The Viewer decodes the next item in a second helper while the
  current one shows (`ui::files::decodeAhead`). A helper started ahead opens nothing on the GPU
  until its item plays ([below](#security)).

## The engine

Decoding stays in Previewer ([main.cpp](../apps/previewer/main.cpp)), started for each file through
a [restricted launch](loader.md#restricted-launch) that sees only that file, so one place in the
system parses untrusted media and what a file does to it reaches no other. Video is played as
recordings and animations are today: the helper keeps playing for as long as the preview shows the
file, plays the sound through the audio service itself, and paces the pictures to it.

A video passes through four stages in the helper:

1. **A container reader** finds the streams, their codecs and their timing, and gives each
   stream's compressed packets in order, with an index of where decoding can start
   ([Containers](#containers)).
2. **A decoder per stream**: the GPU's through VA-API where it decodes the codec and the helper may
   use the GPU, a software decoder otherwise ([Codecs](#codecs)). The first picture is decoded in
   software, and a film changes to the GPU's decoder as it first plays; one that fails before
   drawing a picture is replaced by the software one again ([films](ui/files.md#films)).
3. **A clock**, which is the sound's position when there is sound and the system's otherwise. A
   picture late against the clock is dropped rather than shown.
4. **Presentation**, either pages handed to the program showing the preview, as pictures are
   now, or an [embedded surface](#presentation) the helper commits to itself.

`Preview` ([preview.capnp](../apps/previewer/preview.capnp)) has a video kind, whose `seek`,
`play`, `pause` and `playback` mean what they do for recordings ([films](ui/files.md#films)); the
streams a file holds and the buffered range for the slider are still to come.

### Seeking

The engine owns seeking, so every program showing media behaves alike:

- **Where decoding can start.** The container's index says where each key frame is (an MP4's
  sync-sample table, Matroska's Cues). Without one the reader scans.
- **While a slider is dragged**, the engine shows the key frame nearest the position, which costs
  one picture with either kind of decoder.
- **When it is released**, the engine decodes from the key frame before the position up to it
  without showing those pictures, skipping pictures nothing refers to, and starts the sound
  again from the same position. At 4K, with key frames far apart, that is seconds on the
  laptop's engine at 10 to 15 ms a picture, so the key frame is shown first and replaced once the
  exact picture arrives.
- **Decoders start again at a key frame.** A seek clears a hardware decoder's reference pictures
  in the [stateless layer](#hardware-decoding) and flushes a software decoder.

## Presentation

Pictures, pages, text and listings keep going to the program showing them in pages, as
[files.md](ui/files.md#decoding-pictures-and-reading-text) describes. A film's first picture does
too, and a film's pictures go that way where the helper cannot show them itself. On the GPU,
VA-API's post-processing scales a frame and converts it to RGB before it is read back, so only a
frame of the size drawn crosses to the processor
([decoding on the GPU](media/README.md#decoding-on-the-gpu)).

The rest of a film's pictures go to an **embedded surface**, part of the
[window protocol](../services/windows.md#embedded-surfaces). The surfaces are built, taking the
window's own 32-bit pixels and [NV12 and P010](../services/windows.md#buffers-of-video-samples),
and Previewer commits each picture to one as its samples ([films](ui/files.md#films)), a picture
decoded on the GPU from the memory it was decoded into, attached as a buffer:

- A program makes a rectangle of its window into a surface and passes the surface's channel to
  the helper, which attaches and commits buffers to it directly, as a program does to its own
  window. The compositor draws the surface beneath the window's own buffer, scaled to fill the
  rectangle, and the window, drawn translucent, leaves its pixels transparent there and draws the
  film's controls over it, as a video underlay plane would show it. Fuchsia's Flatland nests views
  of other processes this way; Wayland's subsurfaces are the same within one client.
- The frames never reach the program showing them, so it cannot be attacked through them and
  does not pay for them.
- A surface takes page buffers on the CPU compositor, which software decoding commits, and GPU
  buffers on the GPU compositor, which a hardware decoder's frames are, attached through
  `GpuContext.attach` as [window buffers drawn on a GPU](../services/windows.md#buffers-drawn-on-a-gpu)
  are (built, not yet run). Previewer waits on the processor for each picture's decoding to finish
  before committing it, until one GPU context can wait for another's work
  ([Related work](#related-work)); a [ready fence](../services/windows.md#ready-fences) would
  spare the decoding thread that wait.
- It takes NV12 and P010 buffers, which the compositor converts as it draws them (built). Those are what
  an overlay plane shows, so a video playing in a window could later be shown without composing
  it ([showing a buffer as it is](../services/windows.md#showing-a-buffer-as-it-is) covers only a
  window's own buffer filling an output).
- The helper paces its commits by their answers, which it awaits before committing the next. To
  keep the sound in step to the refresh it would need to know when each picture reached the
  screen; commit answers may need to carry that time.
- What the compositor does to a window, dimming, fading and moving it between workspaces, it does
  to the surfaces in it.
- The helper can draw only into its rectangle, cannot read the window around it and gets no input:
  the program showing it does. GPU buffers it attaches count against its own GPU context, as a
  window's do, as many as `window::kMaximumEmbeddedAttached`, so that each picture a decoder keeps
  has its own; page buffers it acquires are charged to the program showing it, as the window's are,
  at most four of them.

## Codecs

Every codec has a software decoder, permissively licensed, and the ones the laptop's engine
decodes ([video.md](../drivers/video.md#what-the-engine-can-do)) have a hardware path too.

| Codec | Software decoder | On the laptop's engine |
|---|---|---|
| H.264 | [libavc](https://android.googlesource.com/platform/external/libavc/) (Apache-2.0, Android's) | Yes |
| HEVC | [libhevc](https://android.googlesource.com/platform/external/libhevc/) (Apache-2.0, Android's); Main 10 to be confirmed | Main and Main 10 |
| VP9 | [libvpx](https://chromium.googlesource.com/webm/libvpx) (BSD) | Profiles 0 and 2 |
| VP8 | libvpx | No |
| AV1 | [dav1d](../external/dav1d), already a system library (BSD) | No; the XPS 13's decodes the Main profile |
| MPEG-2 | [libmpeg2](https://android.googlesource.com/platform/external/libmpeg2/) (Apache-2.0, Android's) | Yes, not through the stateless layer, which has no MPEG-2 |
| AAC | [FDK AAC](https://github.com/mstorsjo/fdk-aac) (Fraunhofer's own license, which is not the GPL and grants no patent license) | No audio on the engine |
| Opus, Vorbis | libopus, libvorbis | No audio on the engine |
| FLAC, MP3, MP2, PCM | dr_libs' and the engine's own ([decoders](media/README.md#decoders)) | No audio on the engine |
| Apple Lossless | [Apple's ALAC](../ports/alac/README.md) (Apache-2.0) | No audio on the engine |

Software decoding of AV1 at 4K is likely to be too slow on the laptop's processor; 1080p is not.

### Containers

- **MP4 and QuickTime**: a reader of the system's own. Their sample tables give every packet's
  place and time and the key frames, so seeking is exact; fragmented MP4 is read too.
- **WebM and Matroska**: [libwebm](https://chromium.googlesource.com/webm/libwebm) (BSD), whose Cues
  index the key frames.
- **Ogg**: libogg, already a system library.
- **MPEG transport streams and AVI**: later, as readers of the system's own.

### Not covered

- **Dolby and DTS sound**: AC-3, E-AC-3, DTS and TrueHD, which films and television recordings
  often carry. No permissively licensed decoder for them is known, so such a file plays without
  sound but through a [media extension](#extensions).
- **Older and professional video**: MPEG-4 part 2 (DivX and Xvid), WMV and VC-1, RealVideo,
  ProRes. Theora could be added through libtheora (BSD).
- **Styled subtitles**: plain SRT and WebVTT subtitles the engine draws itself. ASS needs libass
  (ISC), which needs fribidi (LGPL); it would have to use ICU's bidirectional algorithm, which the
  system already has, instead.

The system names each of these, and the containers it does not read, so that a
[media extension](#extensions) can supply them. FFmpeg stays in the Ports repository
([ffmpeg](https://github.com/desktopos/DesktopOS-Ports/blob/master/ffmpeg/README.md)), as the command-line programs, as the reference
the system's decoders are checked against (as its `vaapi-check.sh` checks VA-API decoding now), and
as the first extension, [FFmpegMedia](https://github.com/desktopos/DesktopOS-Ports/blob/master/ffmpeg-media/README.md).

## Hardware decoding

VA-API takes a stream already parsed: something has to read each picture's headers, keep the
reference pictures and fill VA's picture and slice parameters. That is FFmpeg's hardware
acceleration layer on Linux, and no permissively licensed library offers it ready to use.
Chromium's does, apart from the rest of Chromium:

| Chromium source | What it does | Lines for H.264, HEVC and VP9 |
|---|---|---|
| `media/gpu/{h264,h265,vp9}_decoder`, their DPBs, `codec_picture`, `accelerated_video_decoder.h` | Keeps the reference pictures and says which picture to decode with which references, through an accelerator interface that names no API | about 6,100 |
| `media/parsers`, for those codecs | Reads the streams' headers | about 9,300 |
| `media/gpu/vaapi/*_vaapi_video_decoder_delegate`, `vaapi_video_decoder_delegate` | Fills VA-API's parameters from them | about 2,500 |

Counted with `wc -l` at Chromium 156.0.8078.88 (`8954d18543712dc11b97c3aca0a6e714aa2d7dcd`, the
revision the Ports repository's Chromium is built from) on 2026-11-19. AV1's decoder and delegate,
built too, for the XPS 13, add about 1,900 lines, and read streams with libgav1's parser
(Apache-2.0), a submodule, [external/libgav1](../external/libgav1). VP8's are not copied. Chromium's
`VaapiWrapper`, 4,600 lines mostly about ChromeOS, is left behind.

- **Copied, not a submodule.** [tools/chromium-import.py](../tools/chromium-import.py) copies the
  listed files at a recorded Chromium revision into [external/chromium](../external/chromium/README.md),
  as [tools/openbsd-import.py](../tools/openbsd-import.py) copies OpenBSD's into `external/openbsd`,
  and reports any file that differs from that revision, so the copy stays unmodified and moving to
  a later revision is a matter of running it again.
- **A compatibility layer** ([library/media/chromium](media/chromium/README.md), built). The copied
  files compile unmodified against headers of the system's own
  that give them the small part of Chromium's `base`, `ui/gfx` and `media/base` they use (logging
  and checks, checked arithmetic, spans, reference counting, a few geometry, color and buffer
  types, and features read as fixed answers), and a `VaapiWrapper` that does only what the
  delegates ask of it, over libva. These headers define Chromium's namespaces, as a compatibility
  layer has to.
- **Tested without a GPU.** Chromium's own decoder tests drive the decoders through a fake
  accelerator, so the parsing and the reference pictures are checked as a host test (built).
  The hardware path is to be checked on the laptop against the engine's software decoding, with
  [videocheck](../apps/video/videocheck.cpp).
- **Vulkan Video later.** The accelerator interface names no API, so a Vulkan Video back end can
  follow, decoding into images of the driver the compositor draws with. RADV decodes video on this
  engine only experimentally ([video.md](../drivers/video.md#the-decoding-api-va-api-through-radeonsi)),
  so VA-API comes first.

## Security

What changes from the preview's model ([files.md](ui/files.md#decoding-pictures-and-reading-text),
[security.md](../security.md#services-acting-for-clients)):

- **The GPU for video only** (built). A helper for a file whose name gives it a `video/` type in the
  [registry](../services/open.md#file-types) is given `devices:gpu`, as an optional entry of its
  restriction, which Files, the Open service and the Viewer declare to be able to pass on. Any
  other helper is not, and a film named otherwise is decoded on the processor. Thumbnails, once
  there are any, decode in software: a picture shown only because its folder is open must not
  reach the video engine, a bad message to which resets the whole GPU
  ([video.md](../drivers/video.md#gaps-this-exposes)).
- **GPU contexts cost memory.** Each VA-API display is a GPU context with page tables and buffers
  of its own for its life. A helper opens one when its film first plays, so a helper started ahead by
  the Viewer opens none, and holds it until the helper ends, as the preview moves on, rather than
  closing it while the film is paused.
- **Reset blame.** The AMD driver stops serving a program it blames for more than three resets in
  a minute until the machine restarts ([GPU](../security.md#gpu)), and every Previewer has the
  same name, so one hostile file could leave previews decoding in software until then. Blame kept
  per restricted session rather than per program would confine it to that file's helper.
- **A memory ceiling.** A file can be made to need far more memory than it is long. A restricted
  launch carries a memory ceiling, which the kernel's per-process limit enforces by ending the
  helper ([restricted launch](loader.md#restricted-launch)), and Previewer is started with one
  large enough for the largest picture it decodes. Video decoding has to fit within it too.
- **Embedded surfaces** are a new thing a restricted program holds, bounded as
  [above](#presentation).

## Extensions

Built: [media/extensions.md](media/extensions.md) is their description. The engine owns reading
the container, the clock, seeking and presentation, so an extension supplies a container reader or
a decoder, not a whole player, in a process the [Media service](../services/media.md) starts
restricted to nothing but its channel to Previewer. Only a bundle
[installed](loader.md#installed-bundles) in `/User/Apps` provides one; it claims only containers and
codecs the system names; the system's own readers and decoders are chosen first; and `system.media`
turns each off.

## Related work

Needed whatever this plan becomes, and independent of it. The registry's container types,
Chromium's declarations and the memory ceiling are built.

- **Container types in the registry.** The [registry](../services/open.md#file-types) is part of
  the sealed system volume, so the containers the engine and Chromium play must be in it, read
  or not.
- **Chromium as a choice.** Chromium's [manifest](https://github.com/desktopos/DesktopOS-Ports/blob/master/chromium/port.py) declares
  it opens video, PDF and the other formats it shows, so a person can open them in it; the Viewer,
  a system program declaring each type it shows, comes first.
- **One GPU context waiting for another's work**, which ordering a decode before a frame's use
  needs ([video.md](../drivers/video.md#gaps-this-exposes)) and window buffers drawn on a GPU would
  use too.
- **A memory ceiling on restricted launches**, as [above](#security).

## Phases

Each can be tested and committed by itself.

1. **Software video in the preview.** The container readers, the software decoders and AAC, the
   clock, seeking, and video through pages at the preview's size. Testable under QEMU. Built:
   MP4, QuickTime, WebM, Matroska and ADTS; H.264, HEVC, VP8, VP9 and AV1; AAC, Opus and Vorbis.
   MPEG-2 waits for the transport and program stream readers that carry it.
2. **The viewer**, on the control it shares with the preview. Built.
3. **Hardware decoding.** The copy of Chromium's decoders, its compatibility layer and tests, and
   the VA-API path read back at the preview's size. Built; to be checked on the laptop.
4. **Embedded surfaces**, with NV12 and P010, then the GPU waiting across contexts, then overlay
   planes. Built: the surfaces, in 32-bit pixels and in NV12 and P010, which Previewer shows films
   on as their samples, and buffers of samples in the GPU's memory, which it shows pictures decoded
   on the GPU from; on the GPU, not yet run.
5. **Extensions**, for what the system names but does not read or decode. Built.

## Decisions

Made on 2026-11-19:

- The system plays media itself, with permissively licensed code only: no GPL, no LGPL, so no
  FFmpeg in the system. Patented codecs are acceptable (as decided for Previewer on 2026-11-16 and
  for VA-API on 2026-11-07).
- One engine, in Previewer, serves the preview and a standalone viewer, named Viewer.
- AAC is decoded by FDK AAC, whose license is Fraunhofer's own
  ([ports/fdk-aac](../ports/fdk-aac/README.md#license)).
- The codec libraries are shared system libraries, as the other codecs are, and the engine is
  compiled into Previewer, its one user.
- Hardware decoding through Chromium's stateless decoders, copied at a recorded revision by a
  script, compiled unmodified against a compatibility layer that may define Chromium's namespaces
  ([AGENTS.md](../AGENTS.md)).
- Chromium declares the formats it shows, the registry gains the common containers, and one GPU
  context waiting for another is needed in any case.
- No Qt, so no port of VLC.
