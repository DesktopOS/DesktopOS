# Hardware video decoding

The laptop's GPU, a Picasso APU, has a video engine, VCN 1.0, that decodes H.264, HEVC, VP9
and older codecs in hardware. This page is the plan for programs, Chromium first, to decode with it and show the
frames without copying them through the processor. The [AMD GPU driver](amdgpu/README.md#the-video-engine)
starts the engine, checks it, and lets clients submit to it through the native context (phases 1
and 2). The system has libva and radeonsi's VA driver over that context, with `vainfo` (phase 3).
On the laptop the engine passes the driver's checks, decoding and encoding in a client's VMID,
and FFmpeg, ported in the Ports repository, decodes through VA-API to the frames its software
decoder gives. Chromium's part, phase 4, plays H.264, HEVC and VP9 on the laptop through the
engine; HEVC has also frozen on its first frame, for reasons not yet found.
The system's own playback, in Files' preview and the [Viewer](../apps/viewer/README.md), decodes
H.264, HEVC and VP9 through this engine too, with Chromium's decoders
([decoding on the GPU](../library/media/README.md#decoding-on-the-gpu)), which has yet to be run on
the laptop.

## What the engine can do

VCN 1.0 has one decode ring, two encode rings and a JPEG decoder, run by its own processor, the
VCPU, from firmware the PSP loads. What Linux's amdgpu reports for the Raven family
(`rv_video_codecs_decode` and `vega_video_codecs_encode` in `soc15.c`), which Mesa's
`ac_video.c` agrees with:

| Codec | Decode | Encode |
| --- | --- | --- |
| H.264 | 4096x4096, level 5.2 | 4096x4096 |
| HEVC | 4096x4096, Main and Main 10 | 4096x4096 |
| VP9 | 4096x4096, profiles 0 and 2 | No |
| MPEG-2, MPEG-4 part 2, VC-1 | 1920x1088 | No |
| JPEG | 8192x8192 | No |
| AV1 | No | No |

Everything else about the engine, as the driver drives it, is in the driver's
[README](amdgpu/README.md#the-video-engine).

## The layers

A decoded frame passes through four layers, the first two in this repository's driver, the third
in its Mesa build and the last in the [Chromium port](https://github.com/desktopos/DesktopOS-Ports/blob/master/chromium/README.md):

1. **The driver** loads the engine's firmware, powers it up and down, and runs its rings.
2. **The native context** lets clients submit to the rings, as they submit to the graphics and
   compute rings now ([drivers/gpu.md](gpu.md#the-amd-native-context)). Mesa builds the
   engine's messages and indirect buffers itself, as it does on Linux, where amdgpu checks them
   only for secure playback (`vcn_v1_0_ring_patch_cs_in_place`), which there is none of here.
3. **A decoding API** in user space, implemented by Mesa over the native context.
4. **Chromium's decoder**, which parses the stream, calls that API, and hands the frames to its
   compositor as GPU buffers.

## Decisions

Decided on 2026-11-07.

### The decoding API: VA-API through radeonsi

**VA-API**, implemented by Mesa's radeonsi driver through its Gallium VA frontend
(`radeonsi_drv_video.so`), with libva in front of it.

- Chromium 156 decodes in hardware on Linux only through VA-API (`media/gpu/vaapi`) or V4L2. It
  has no Vulkan Video decoder, so the alternative would be one the port writes and keeps up
  with every Chromium update.
- radeonsi's VA driver is what Linux uses on this laptop. RADV offers Vulkan Video on VCN 1.0
  only with `RADV_EXPERIMENTAL=video_decode`, since that engine's decode queue cannot write
  memory, which Vulkan's events need (`radv_probe_video_decode`). Both share Mesa's VCN code
  (`ac_vcn_dec.c`), so the driver work is the same either way, and RADV's video stays a flag
  away for a Vulkan test.
- Chromium decodes in its GPU process with RADV under ANGLE beside it, so a Vulkan Video decoder
  could share ANGLE's device and order its work with semaphores, which VA-API cannot (see
  [Gaps](#gaps-this-exposes)). That does not outweigh writing and keeping the decoder.
- The cost is in the Mesa build, as the [Mesa port](../ports/mesa/README.md#radeonsi) describes:
  radeonsi in the same Meson configuration as RADV, without LLVM, so ACO compiles its shaders;
  libva as a [system library](../ports/libva/README.md); and the VA frontend making its screen
  over `libgpu` rather than a DRM file descriptor, as
  [radv_desktop.c](../ports/mesa/radv_desktop.c) does for RADV.

### radeonsi with graphics and compute

radeonsi is built whole, with its graphics and compute, rather than for video alone. Mesa builds
it for video alone when nothing in the configuration needs graphics or compute
(`with_gfx_compute` in its `meson.build`): no OpenGL, Vulkan, OpenCL or VA encoding. That needs
neither ACO nor libelf, but the VA frontend then has no post-processing
(`vl_proc.c`), since Picasso has no VPE engine to do it instead. Chromium uses post-processing to
copy frames to ARGB when it cannot show them as they are, and to convert 10-bit frames. Built
whole, radeonsi's shader linker would need libelf, but it only reads the ELF objects LLVM
compiles shaders to: built without LLVM, every shader is ACO's raw binary, so the port gives the
linker stubs that refuse an ELF object
([ac_rtld_none.c](../ports/mesa/ac_rtld_none.c)) rather than porting a libelf.

### Codecs

Mesa builds every codec it has (`-Dvideo-codecs=all`), the patented H.264, HEVC and VC-1 as well
as those it builds by default, which it calls free of patents. On this engine that is H.264,
HEVC, VP9, MPEG-2 and VC-1; JPEG is the JPEG decoder's, which clients do not get. Chromium's port
builds its proprietary codecs to match (`proprietary_codecs` in
[chromium/port.py](https://github.com/desktopos/DesktopOS-Ports/blob/master/chromium/port.py)), which every Chromium not built as
Google's leaves out: the two are one decision, made on 2026-11-07.

### One VMID on both hubs

A context is given one VMID for both hubs, enabled with the same page tables on the GFXHUB and on
the MMHUB, which the video engine reaches memory through. amdgpu instead grabs a VMID per hub at
each submission (`amdgpu_vmid_grab`). With one, a context's VMID changes hands only while nothing
of it is in flight on any ring ([the AMD native context](gpu.md#the-amd-native-context)). The
cost is an MMHUB flush beside every GFXHUB flush of a context, including for contexts that never
decode.

### Which rings clients get

The decode ring and both encode rings, not the JPEG decoder. Mesa encodes through
the same native context, so the encode rings cost two timelines and nothing else. JPEG 1.0 needs
a hardware workaround written into its ring (`jpeg_v1_0_decode_ring_set_patch_ring`) and a parser
for clients' buffers (`jpeg_v1_dec_ring_parse_cs`), and Chromium accelerates JPEG only on
ChromeOS.

### Power

As amdgpu does on this chip, the engine is powered up and started at the first
submission to any of its rings and stopped and powered down once all three have been idle for
a second (`VCN_IDLE_TIMEOUT`), with GFXOFF disallowed while it is up
(`vcn_v1_0_set_pg_for_begin_use` disallows it on Raven). The SMU picks the engine's clocks, as it
picks the graphics clock now. The driver lowers their ceiling around each stop, which keeps the
data fabric from staying at its fastest clock afterward; see
[The video engine](amdgpu/README.md#the-video-engine).

### Firmware

The engine runs version `0310f009` of `picasso_vcn.bin`, from the linux-firmware tag the other
files come from; see [firmware/README.md](../firmware/README.md#amdgpu). The reference captures
and the laptop results below, from 2026-11-07 and 2026-11-08, are of version `0310f000`, from
2023, which reports the same encoder (1.15) and decoder (3) versions at an earlier revision.
Version `0310f009` was running on the laptop on 2026-11-09, decoding for Chromium; the results below
have not been repeated with it.

## Phases

1. **The driver starts the engine** (run on the laptop). The PSP loads the firmware, the SMU
   powers the engine up, and the driver starts it, tests each ring, has the decoder create and
   destroy a session and each encoder open and close one, and powers it down. An encoder that
   fails its checks leaves the engine decoding alone. On the laptop on 2026-11-07 all of it
   passed; see the driver's [README](amdgpu/README.md#the-video-engine).
2. **Clients reach the rings** (run on the laptop). Contexts on the MMHUB; the
   rings behind the native context on timelines 3 to 5, with the driver flushing a VMID on the
   MMHUB before a ring's first use of it, since the engine's own processor never finished the
   register command amdgpu flushes with (see the driver's
   [README](amdgpu/README.md#the-video-engine)); MMHUB faults losing the context they name; `QUERY_INFO` answering the engine's
   rings (`HW_IP_INFO`, `HW_IP_COUNT`), firmware (`FW_VERSION`) and codecs (`VIDEO_CAPS`) as
   amdgpu does; and power as above. The driver's check runs a decode and an encode session in a
   client's VMID, then powers the engine down and runs them again, so the start a client's first
   submission makes is checked too, and the TestSuite's native context test creates and destroys
   a decode session as a client, so the path is checked before Mesa runs.
3. **VA-API in the system** (run on the laptop). libva as a system
   library with DesktopOS's display ([ports/libva](../ports/libva/README.md)); radeonsi's VA
   driver over the native context, `/Desktop/Libraries/radeonsi_drv_video.so` on x86-64
   ([Mesa port](../ports/mesa/README.md#radeonsi)); and [vainfo](../apps/video/vainfo.cpp), which
   lists the driver's profiles and entry points and creates and destroys a decode context, with
   its surfaces, for each profile it decodes. The TestSuite's `useVaapi` loads the driver, and
   runs vainfo, which must succeed where the AMD GPU driver serves a GPU and report no driver
   elsewhere. Decoding is checked against a software decoder by the Ports repository's
   `ffmpeg/vaapi-check.sh`, since VA-API takes a stream already parsed and FFmpeg gives the
   parsers and the software decoder both. On the laptop on 2026-11-07, in the production build
   of `4378800eb`, the H.264, HEVC (8 and 10-bit) and VP9 (profiles 0 and 2) clips decoded to
   frames identical to FFmpeg's software decode's, and the MPEG-2 clip's frames were 61.8 dB
   PSNR from the software decode's on average and 60.8 dB at worst, where FFmpeg's own inverse
   DCTs differ by 63 to 66 dB: MPEG-2 bounds its inverse DCT's error rather than defining it.
   MPEG-4 part 2 and VC-1 decoding, and VA-API encoding, are not checked.
4. **Chromium decodes on the GPU** (on the laptop; see its
   [README](https://github.com/desktopos/DesktopOS-Ports/blob/master/chromium/README.md#the-browser)). The Ports repository's
   Chromium patches build Chromium's VA-API decoder for DesktopOS, as it is built for Linux, with
   HEVC. `VaapiWrapper` opens the display with libva-desktop's `vaGetDisplayDesktop()`, when a
   decoder or the list of profiles is first needed rather than whenever the GPU process starts,
   and Chromium's handles to it are counted, so radeonsi's context lasts only while one is held.
   As on Linux, the driver allocates each frame and exports it (`vaExportSurfaceHandle`), here as
   libgpu descriptors; DesktopOS's Ozone platform imports them into ANGLE
   (`EGL_EXT_image_dma_buf_import`), which RADV samples as one NV12 or P010 image through a YCbCr
   conversion, with the frame's own matrix. The decoder waits for each frame on the processor
   (`vaSyncSurface`) before it goes out (see the gaps below). Chromium's patches and their
   limitations are in its `chromium/README.md` there.

## Intel GPUs

The XPS 13's GPU, Wildcat Lake's, whose media engines are Panther Lake's, decodes through VA-API
as well, with Intel's media driver (iHD) over the
[xe native context](gpu.md#the-intel-native-context) in place of radeonsi
([ports/media-driver](../ports/media-driver/README.md)). ANV's Vulkan Video is experimental on
Xe3, and Chromium has no Vulkan Video decoder ([the XPS 13 plan](xps13-proposal.md)).
libva-desktop names whichever driver serves the machine's GPU, so programs need nothing of their
own for it. The [Intel GPU driver](intelgpu/README.md#the-huc) loads the HuC, which the media
driver uses for its encoders' bit-rate control and parts of some decoders. The gaps below apply as
they do to radeonsi; the media driver's reading and setting of shared buffers' implicit fences is
skipped, since nothing else uses them. Chromium samples the frames through ANV, whose port
samples P010 as RADV does and reads frames the media driver compressed
([ANV](../ports/mesa/README.md#anv), [Memory](../ports/media-driver/README.md#memory)). On the
XPS 13, vainfo succeeds with the media driver, and Chromium decodes through it with the frames
compressed (2026-12-02). Panther Lake's engine also decodes AV1, 8 and 10-bit
([codecs](../external/media-driver/README.md#decodingencoding-features)), for which the system's own
[media engine](../library/media/README.md#decoding-on-the-gpu) uses it as it does for H.264, HEVC
and VP9; that has yet to be run on the laptop.

## Gaps this exposes

- **A client can stop the engine for everyone.** A ring the VCPU stops on, after a bad message
  or a fault in a client's VMID, is recovered only as the CP's is: by resetting the whole GPU,
  which loses every context with work in flight and blanks the screen
  ([Resetting the GPU](amdgpu/README.md#resetting-the-gpu)). Decoding untrusted media in a
  sandboxed GPU process makes this matter more than it does for drawing.
- **Nothing orders a decode before the frame's use.** Chromium's `VaapiVideoDecoder` hands a
  frame on after `vaEndPicture` without `vaSyncSurface`; on Linux, the fence the kernel keeps on
  the frame's dma-buf makes the GPU wait for the decode before ANGLE samples it. Nothing here
  waits for a buffer implicitly, and the syncobjs of
  [vdrm_desktop.c](../ports/mesa/README.md#radv) leave a driver only as
  [sync files](../library/gpu/README.md#sync-files), which another context, as RADV's would be
  for radeonsi's, waits for on the processor; Chromium's decoder passes none with a frame anyway.
  Chromium therefore waits for each frame on the processor before it goes out, which holds the
  decoder's thread for as long as the engine takes. It waits once it has submitted the next
  picture, while more input is queued, so the engine goes from one decode to the next, but the
  thread still blocks. A fence the GPU waits for across contexts would let the GPU wait instead,
  and sharing images between the GPU process and the compositor would use it too.
- **Two drivers in one process.** Chromium's GPU process runs radeonsi for decoding and RADV
  under ANGLE, each with a context and so a VMID of its own, sharing frames through
  `GpuContext.attach`. The contexts are shared by every client on the machine (see
  [drivers/gpu.md](gpu.md)). On DesktopOS, Chromium opens its VA display only when a decoder or
  its list of profiles is needed, and closes it when the last handle goes, so radeonsi's context
  is held while a video plays. A renderer asks for the profiles as it starts, since HEVC's
  support is optional, which opens the display briefly.
- **System volume size.** radeonsi's VA driver is 19.2 MB stripped, as large as RADV, since
  each links its own copy of ACO and NIR; libva adds 0.25 MB. Intel's media driver is 10.5 MB
  stripped and gmmlib 0.8 MB, with its shaders limited to the four generations it is built for;
  1.4 MB of the driver is compiled shaders that video processing and copies use
  ([ports/media-driver](../ports/media-driver/README.md#the-build)). The system volume's slots
  are 256 MB; with both drivers, ANV and RADV, the x86-64 test build's sealed volume
  (`out/x86_64/test/Desktop.img`) was 213.8 MB on 2026-12-02.
