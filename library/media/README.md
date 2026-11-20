# The media engine

[`<media/media.h>`](../../user-include/media/media.h) reads containers into streams of packets
and decodes the packets into pictures and samples, on the processor. It is compiled into
Previewer, the one program that parses media files, which plays films and recordings with it in
the preview of Files and the file dialogs ([films](../ui/files.md#films)) and in the
[Viewer](../../apps/viewer/README.md). What is planned beyond it (more containers and codecs,
decoding on the GPU) is in [the proposal](../media-proposal.md).

## Containers

`media::open` reads a [Source](../../user-include/media/media.h), a file read through its own
descriptor with `pread` or bytes in memory, into a `Container`: its tracks, each a sound or a
picture stream with its codec and configuration, its tags, and how long it lasts. A `Cursor` reads
one track's packets in decoding order, each with its presentation time in microseconds, and seeks
to the last packet decoding can begin with that is presented no later than a time. A track's
cursors are independent of each other and of other tracks', so sound and pictures are read on
different threads; a cursor reads through its container, which outlives it. `media::recognized`
says whether the start of a file is a container this reads, so that Previewer does not read a film
whole as it reads a picture.

- **MP4 and QuickTime** ([mp4.cpp](mp4.cpp)), ISO/IEC 14496-12's boxes. The movie box is read
  whole, at most 64 MiB of it, and each track's sample table is built from it: where each sample
  is, its size, when it is decoded and presented, and which samples begin decoding. A fragmented
  file's fragments are read as it opens, into the same table. The first edit of a track's edit list
  sets where its presentation starts, and the empty edits before it delay it; a sound's samples
  before the start are its `delay`, as an AAC encoder's priming is. A track header's matrix gives
  the quarter turns a picture is shown at. iTunes-style tags give the title, artist, album and
  cover. A file whose brand is a picture format's, such as AVIF or HEIF, is a picture.
- **Matroska and WebM** ([matroska.cpp](matroska.cpp)), with [libwebm](../../ports/libwebm/README.md)'s
  parser. Every cluster's place is read as the file opens, and each cluster's blocks as a cursor
  reaches them, under one lock, since the parser keeps what it parsed in the segment the cursors
  share. Each frame of a laced block is a packet. A seek goes to the cue for the track at or before
  the time, or, in a file without cues, to the last key block of the track at or before it from the
  start. A codec delay is a sound's `delay`, and a file that does not say how long it lasts lasts
  until its last cluster's last block.
- **AAC in ADTS** ([adts.cpp](adts.cpp)): the frames are found as the file opens, since nothing
  else says where each is, and the configuration is made from the first frame's header.

[media_test.cpp](media_test.cpp), the `media containers` host test, reads Chromium's test clips
in [external/chromium](../../external/chromium/README.md): plain and fragmented MP4, a turned
picture, AV1 with Opus, WebM, a Matroska file without its length, and ADTS, and seeks in them. The test suite's previews decode and play
them, and check each codec's colors against a picture of four known blocks.

## Decoders

`media::openVideo` and `media::openAudio` give a decoder for a track, or none for a codec the system
does not decode. A video decoder takes packets in decoding order and gives pictures in presentation
order, each valid until the decoder is next used; `drain` gives what it held back at the end, and
`reset` forgets everything, as a seek does. A sound decoder gives interleaved 16-bit samples, one or
two channels.

| Codec | Decoder | Notes |
|---|---|---|
| H.264 | [libavc](../../ports/libavc/README.md) ([avc.cpp](avc.cpp)) | Units rewritten from MP4's length prefixes to start codes, the configuration record's parameter sets given first and after each reset; up to four threads |
| HEVC | [libhevc](../../ports/libhevc/README.md) ([hevc.cpp](hevc.cpp)) | As H.264, through the same interface ([ittiam.h](ittiam.h)); 8 and 10 bits in 4:2:0 |
| VP8, VP9 | [libvpx](../../ports/libvpx/README.md) ([vpx.cpp](vpx.cpp)) | VP9 in 8, 10 and 12 bits and 4:2:0, 4:2:2 and 4:4:4; a seek starts the decoder again, since libvpx has no reset; up to four threads |
| AV1 | [dav1d](../../ports/dav1d/README.md) ([video.cpp](video.cpp)) | 8, 10 and 12 bits; up to four threads |
| AAC | [FDK AAC](../../ports/fdk-aac/README.md) ([audio.cpp](audio.cpp)) | Raw frames configured by the audio specific config; SBR and parametric stereo, which may change the rate and channels the first frame decodes to; more than two channels mixed down to two |
| Opus | [libopus](../../ports/opus/README.md) | Mapping families 0 and 1; of more than two channels, the front left and right |
| Vorbis | [libvorbis](../../ports/libvorbis/README.md) | Configured by the three headers Matroska keeps laced together; of more than two channels, the front left and right |

## Drawing

`media::draw` ([draw.cpp](draw.cpp)) draws a picture into 32-bit pixels, turned upright and scaled
to the size asked for: each pixel the average of the samples it covers, at most four along each
side, and the nearest sample when the picture is made larger. Samples become colors by the matrix
the stream or container names (BT.709, BT.601 or BT.2020's non-constant luminance), BT.601 below
720 lines and BT.709 at or above when neither says, in the range they say. The colors are taken
as sRGB's, which BT.709's primaries are; BT.2020's wider primaries and HDR's curves are not
converted.

## Limitations

- Everything is decoded on the processor. Decoding on the GPU is planned in
  [the proposal](../media-proposal.md#hardware-decoding).
- No MPEG transport or program streams, Ogg video or AVI, and no MPEG-2, FLAC or MP3 inside a
  container; Previewer plays Ogg Vorbis, Ogg Opus, FLAC and MP3
  files with its own decoders.
- A track's edit list is read for its start alone; a later edit that skips part of the media is not.
- Pixels are taken as square: an aspect ratio a container or stream gives is ignored.
- Drawing is plain C++, a pixel at a time.
