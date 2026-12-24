# The media engine

[`<media/media.h>`](../../user-include/media/media.h) reads containers into streams of packets
and decodes the packets into pictures and samples, on the processor. It is compiled into
Previewer, the one program that parses media files, which plays films and recordings with it in
the preview of Files and the file dialogs ([films](../ui/files.md#films)) and in the
[Viewer](../../apps/viewer/README.md). What is planned beyond it (more containers and codecs,
decoding on the GPU) is in [the proposal](../media-proposal.md).

## Containers

`media::open` reads a [Source](../../user-include/media/streams.h), a file read through its own
descriptor with `pread` or bytes in memory, into a `Container`: its tracks, each a sound or a
picture stream with its codec and configuration, its tags, and how long it lasts. A `Cursor` reads
one track's packets in decoding order, each with its presentation time in microseconds, and seeks
to the last packet decoding can begin with that is presented no later than a time. A track's
cursors are independent of each other and of other tracks', so sound and pictures are read on
different threads; a cursor reads through its container, which outlives it.

`media::identify` names the container the first 4 KB of a file hold, as a type of the
[registry](../../services/open.md#file-types): those this reads, and AVI, ASF, Flash video, MPEG
transport and program streams, Ogg Theora, and AC-3, E-AC-3, DTS, Monkey's Audio, WavPack and AMR
streams, which a [media extension](extensions.md) may read. Previewer reads a file it names this way
where it is, rather than whole as it reads a picture, and asks an extension for a reader where
`open` has none, and for a decoder where the engine has none for a track's codec. The types and interfaces a reader and a decoder implement,
and the codecs and containers the system has names for, are in
[`<media/streams.h>`](../../user-include/media/streams.h), which media extensions share; the
engine's own functions are in [`<media/media.h>`](../../user-include/media/media.h).

Readers name a track's codec whether or not the system decodes it, so a film whose sound is AC-3
says so, and configure it as `streams.h` says MP4 and Matroska do, whichever reader it came from.
Tracks that Matroska carries as Video for Windows and the Audio Compression Manager carried them
are named from their BITMAPINFOHEADER's FourCC or WAVEFORMATEX's format tag ([riff.cpp](riff.cpp)).

- **MP4 and QuickTime** ([mp4.cpp](mp4.cpp)), ISO/IEC 14496-12's boxes. The movie box is read
  whole, at most 64 MB of it, and each track's sample table is built from it: where each sample
  is, its size, when it is decoded and presented, and which samples begin decoding. PCM's samples,
  each a frame of every channel, are read a chunk at a time, each chunk a packet. A fragmented
  file's fragments are read as it opens, into the same table. The first edit of a track's edit list
  sets where its presentation starts, and the empty edits before it delay it; a sound's samples
  before the start are its `delay`, as an AAC encoder's priming is. A track header's matrix gives
  the quarter turns a picture is shown at. iTunes-style tags give the title, artist, album and
  cover. A file whose brand is a picture format's, such as AVIF or HEIF, is a picture.
- **Matroska and WebM** ([matroska.cpp](matroska.cpp)), with [libwebm](../../ports/libwebm/README.md)'s
  parser. Opening reads the headers before the first cluster, the cues where the seek head says they
  are (most files keep them after the clusters), and the first cluster's place, not the rest of a
  file that may be gigabytes on a share. Each later cluster's place is read as a cursor reaches it,
  and each cluster's blocks too, under one lock, since the parser keeps what it parsed in the
  segment the cursors share. Each frame of a laced block is a packet. A seek goes to the cue for the
  track at or before the time. A track no cue names, as muxers leave a film's sound, is looked for
  from the cluster that the last cue at or before the time names, for any track, and from up to
  eight cues further back while the track has no key block between there and the time. In a file
  without cues, a seek reads each cluster's place from the start as far as the time, and looks back
  from there for the track's last key block. A codec delay is a sound's `delay`, and a file that
  does not say how long it lasts lasts until its last cluster's last block, read on to from the
  cluster the last cue names, or from the start in a file without cues.
- **AAC in ADTS** ([adts.cpp](adts.cpp)): the frames are found as the file opens, since nothing
  else says where each is, and the configuration is made from the first frame's header.

[media_test.cpp](media_test.cpp), the `media containers` host test, reads Chromium's test clips
in [external/chromium](../../external/chromium/README.md): plain and fragmented MP4, a turned
picture, AV1 with Opus, WebM, a Matroska file without its length, and ADTS, and seeks in them. It
checks that AC-3, E-AC-3 and QuickTime's PCM are named and PCM read in chunks, that each container
`identify` knows is told by its first bytes, from clips in each, and that Matroska's Video for
Windows and Audio Compression Manager tracks are named. It
also makes two-minute WebM films of 60 clusters with libwebm's muxer, cued, without cues, and
written as a stream, and checks which 64 KB stretches opening one and seeking its sound and
pictures read, and that every packet is read after a seek. The test suite's previews decode and play
them, check each codec's colors against a picture of four known blocks, and check those blocks fill
an embedded surface a playing film is shown on.

## Decoders

`media::openVideo` and `media::openAudio` give a decoder for a track, or none for a codec the system
does not decode, on the processor; `media::openHardwareVideo` gives one on the GPU
([below](#decoding-on-the-gpu)). A video decoder takes packets in decoding order and gives pictures in presentation
order, each valid until the decoder is next used; `drain` gives what it held back at the end, and
`reset` forgets everything, as a seek does. A sound decoder gives interleaved 16-bit samples, one or
two channels.

| Codec | Decoder | Notes |
|---|---|---|
| H.264 | [libavc](../../ports/libavc/README.md) ([avc.cpp](avc.cpp)) | Units rewritten from MP4's length prefixes to start codes, the configuration record's parameter sets given first and after each reset; up to four threads |
| HEVC | [libhevc](../../ports/libhevc/README.md) ([hevc.cpp](hevc.cpp)) | As H.264, through the same interface ([ittiam.h](ittiam.h)); 8 and 10 bits in 4:2:0 |
| VP8, VP9 | [libvpx](../../ports/libvpx/README.md) ([vpx.cpp](vpx.cpp)) | VP9 in 8, 10 and 12 bits and 4:2:0, 4:2:2 and 4:4:4; a seek starts the decoder again, since libvpx has no reset; up to four threads |
| AV1 | [dav1d](../../ports/dav1d/README.md) ([video.cpp](video.cpp)) | 8, 10 and 12 bits; up to eight threads, with as many pictures in flight as dav1d chooses for them |
| AAC | [FDK AAC](../../ports/fdk-aac/README.md) ([audio.cpp](audio.cpp)) | Raw frames configured by the audio specific config; SBR and parametric stereo, which may change the rate and channels the first frame decodes to; more than two channels mixed down to two |
| Opus | [libopus](../../ports/opus/README.md) | Mapping families 0 and 1; of more than two channels, the front left and right |
| Vorbis | [libvorbis](../../ports/libvorbis/README.md) | Configured by the three headers Matroska keeps laced together; of more than two channels, the front left and right |
| PCM | Its own ([sounds.cpp](sounds.cpp)) | 8, 16, 24 and 32-bit integers and 32 and 64-bit floating point, either byte order, as the track says; 8-bit unsigned but where QuickTime's `twos` says signed; the first two channels of more |
| MP3, MP2 | [dr_mp3](../../external/dr_libs/dr_mp3.h) ([sounds.cpp](sounds.cpp)) | MPEG-1 and MPEG-2 audio of any layer, a packet holding one frame or more |
| FLAC | [dr_flac](../../external/dr_libs/dr_flac.h) ([sounds.cpp](sounds.cpp)) | Configured by "fLaC" and its metadata blocks, as MP4's `dfLa` and Matroska keep them; dr_flac reads streams rather than frames, so each frame is decoded as a stream of its own after the stream information; the first two channels of more |
| Apple Lossless | [Apple's ALAC](../../ports/alac/README.md) ([sounds.cpp](sounds.cpp)) | Configured by its ALACSpecificConfig; 16, 20, 24 and 32 bits; of more than two channels, the front left and right, which come after the center in its order |

dr_libs' implementations are compiled once, in [dr_libs.cpp](dr_libs.cpp), for these and for
Previewer's own readers of FLAC, MP3 and WAVE files. The `media decoders` host test
([sounds_test.cpp](sounds_test.cpp)) checks every PCM layout, QuickTime's PCM, MP3 in Matroska
against dr_mp3 reading the whole file, FLAC from MP4 and from Matroska, and Apple Lossless that the
encoder of Apple's, built for the test alone, makes from tones, which must come back exactly.

## Decoding on the GPU

`media::openHardwareVideo` ([vaapi.cpp](vaapi.cpp)) decodes H.264, HEVC, VP9 and AV1 through VA-API
with Chromium's decoders, which parse the stream and keep its reference pictures, and Chromium's
delegates, which fill VA-API's parameters from them. They are copied unmodified into
[external/chromium](../../external/chromium/README.md) and compiled against the
[compatibility layer](chromium/README.md), whose `VaapiWrapper` is the system's own over libva. AV1's
decoder reads the stream with [libgav1's](../../external/libgav1) parser, which is compiled in
without the rest of libgav1.

- **Opening** initializes the VA-API display of the GPU the program may use
  (`vaGetDisplayDesktop`, [ports/libva](../../ports/libva/README.md#the-display)), which loads the
  driver, and makes a decode configuration for the codec's first profile and one for
  post-processing. It gives no decoder without a GPU a driver serves, as under QEMU, or where the
  program may not open one, and the context the display makes lasts as long as the decoder.
- **Decoding** gives Chromium's decoder each packet: H.264's and HEVC's as start-coded units, with
  an MP4 or Matroska record's parameter sets first and after each reset, and VP9's and AV1's as they
  are, an AV1 stream's key pictures carrying its sequence header. When the decoder reads a stream's
  profile, size and depth, the engine makes a context for them: H.264's constrained baseline, main
  and high profiles, HEVC's Main and Main 10, VP9's profiles 0 and 2, and AV1's Main profile in 8 and
  10 bits, in 4:2:0. Any other, and a stream the decoder cannot decode, as an AV1 one that is
  monochrome, has spatial layers or uses super-resolution, fails the packet, as a software decoder's
  failing would.
- **Surfaces** are made as the decoder asks for them, up to as many as it says it needs and six more
  for the pictures given out, and reused once nothing holds them. An AV1 picture with film grain
  takes two, one with the grain, which is given out, and one without, which later pictures are
  predicted from. A picture holds its surface until the decoder is next used, so the decoder stops
  while every surface is held and goes on as pictures are received.
- **Sharing** a picture (`media::shareSamples`) gives its samples where they were decoded, once
  decoding has finished, for a compositor to sample in place: descriptors for the surface's memory
  and where its planes lie, as the driver exports them (`vaExportSurfaceHandle`), with the DRM
  format modifier of the layout the GPU decodes into, and only for a picture at the surface's top
  left corner. AMD's GPU decodes into linear memory, and Intel's into Tile4, compressed where its
  driver [compresses](../../ports/media-driver/README.md#memory); the compositor
  [samples](../../services/windows.md#buffers-of-video-samples) each. Mesa's driver, for AMD's,
  exports each plane as an object of its own whenever it cannot tell that two descriptors stand for
  the same memory, which on DesktopOS, where each export is a channel of its own, it never can; the
  chroma's descriptor then comes apart. Surfaces are made to be exported, so the driver never moves
  one to export it. The shared samples hold the surface out of the pool for as long as they are held,
  outlasting the decoder if need be; a decoder whose surfaces are all held this way says so (`full`),
  and nothing more is sent it until some are let go. They can also be copied out, as `copySamples`
  copies a picture.
- **Drawing** a picture it gave (`Picture::frame`, which `media::draw` follows) has VA-API's
  post-processing scale it to the size asked for and convert it to 32-bit BGRA on the GPU, with the
  matrix and range the stream says, or else the container, BT.601 below 720 lines and BT.709 at or
  above as `draw` guesses, and reads back only that, turning it as it copies. Like `draw`, it leaves
  the primaries as they are: Intel's driver refuses to convert BT.2020's on a GPU whose video
  enhancement engine cannot, as Wildcat Lake's. The driver orders the decode before the
  post-processing; the reader waits for both.

[videocheck](../../apps/video/videocheck.cpp) decodes a file's pictures both ways and reports the
PSNR between each pair of drawings and the time each took, for checking on the laptop, since QEMU
has no GPU VA-API decodes on.

## What a picture's colors are

`Track::color` and `Picture::color` ([`Color`](../../user-include/media/streams.h)) say what the
samples are, by ITU-T H.273's numbers: the primaries, the transfer function (PQ and HLG are HDR's),
the matrix and its range, and the brightest light there is, from the content light level or else the
display the film was mastered on. An MP4 says them in its `colr`, `clli` and `mdcv` boxes and VP9's
`vpcC`, Matroska in a track's `Colour`, and the streams of H.264, HEVC and AV1 themselves. A picture
has the container's, and the stream's for what the container leaves out, except where a GPU decoded
it, which has them the other way about. VP9's stream says only its matrix and range, H.264's light
is not read, and of HEVC's the processor's decoder reads only the mastering display's.

Viewer describes the surface it shows a film on with them
([movie.cpp](../../apps/previewer/movie.cpp)), and the compositor converts the pictures and tone
maps HDR ([HDR](../../services/color.md#hdr)). BT.2020's and Display P3's primaries are honored and
the rest taken as sRGB's; BT.2020's go without saying with its matrix or an HDR curve. Any curve but
PQ and HLG is taken as sRGB's.

## Drawing

`media::draw` ([draw.cpp](draw.cpp)) draws a picture into 32-bit pixels, turned upright and scaled
to the size asked for: each pixel the average of the samples it covers, at most four along each
side, and the nearest sample when the picture is made larger. Samples become colors by the matrix
the stream or container names (BT.709, BT.601 or BT.2020's non-constant luminance), BT.601 below
720 lines and BT.709 at or above when neither says, in the range they say, and each is the nearest
color to samples taken at up to ten bits. The pixels keep the samples' primaries and transfer
function, which the picture's `Color` names for whoever shows them to convert ([what its colors
are](#what-a-pictures-colors-are)).

A 4:2:0 picture drawn upright at its own size, as a film is for a surface no smaller than it, takes
a path without the scaling's arithmetic that gives the same pixels, and a picture of more than a
quarter of a million pixels is drawn in bands of rows on up to four threads: the one drawing and up
to three kept for the life of the process, started the first time a picture needs them and shared
by every thread that draws.

## Reading ahead

`media::readAhead` wraps a source so that a thread of its own reads it ahead of where it is read
([ahead.cpp](ahead.cpp)): up to its window past each of up to four places reading goes on, as a
film's pictures and its sound are read from two, in blocks of 256 KB, the place nearest to running
out first. A read is answered from what was read ahead where it can be, waits for a block still
being read, and reads the rest from the source itself; blocks no place's window reaches are let go.
A block that cannot be read is left to the reads that reach it, which fail as the source does, and
nothing more is read ahead until reading moves. With no window it reads nothing ahead.

Previewer reads a film or recording ahead by as many bytes as it plays in ten seconds, on average,
from its length and the file's, between 4 and 64 MB, so a share whose network stalls holds up
neither its pictures nor its sound until that runs out. Below it, the volume serving a share reads
ahead too ([reading ahead](../../services/files.md#reading-ahead)).

## Limitations

- Only H.264, HEVC, VP9 and AV1 decode on the GPU, and only where its VA-API driver does (radeonsi
  for AMD's and Intel's media driver for Intel's, on x86-64): the XPS 13's engine decodes AV1
  ([video.md](../../drivers/video.md#intel-gpus)) and the HP laptop's does not. VP8 decodes on the
  processor alone.
- A picture decoded on the processor is copied to the window's
  [embedded surface](../../services/windows.md#embedded-surfaces) as its samples
  ([`copySamples`](../../user-include/media/media.h)) twice: by the decoding thread into memory of
  Previewer's, and from there into the surface's buffer. So is one decoded on the GPU, read back
  from its surface, where the compositor cannot sample it in place. A picture of other chroma, or
  turned, is drawn into 32-bit pixels on the processor.
- Sharing a picture waits on the processor for its decoding to finish (`vaSyncSurface`), and the
  compositor samples it once Previewer has committed it, rather than its GPU waiting for the video
  engine's work.
- The engine reads no MPEG transport or program streams, Ogg video, AVI, ASF or Flash video, and
  decodes no MPEG-1/2 or older video, nor Dolby, DTS or WMA sound, which only a
  [media extension](extensions.md) plays; Previewer plays Ogg Vorbis, Ogg Opus, FLAC, MP3 and WAVE
  files with its own readers.
- A track's edit list is read for its start alone; a later edit that skips part of the media is not.
- A Matroska file without cues, as one written as a stream is, is read a cluster's place at a time
  from the start as far as each seek goes, and to its end as it opens when it does not say how long
  it lasts either. Cues are not used in a segment that does not say its size, nor are cues that the
  seek head does not point to and that do not come before the first cluster.
- Pixels are taken as square: an aspect ratio a container or stream gives is ignored.
- Drawing is plain C++, without vector instructions.
