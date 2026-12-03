# Media extensions

A media extension is an [installed bundle](../loader.md#installed-bundles) whose program reads
containers or decodes codecs that the system names but does not read or decode itself, for
Previewer, which plays films and recordings in the preview of Files and the file dialogs and in the
[Viewer](../../apps/viewer/README.md). The engine keeps everything else: the clock, seeking,
reading ahead, presentation on the film's surface and the sound. An extension supplies only a
reader (a file in, packets out) or a decoder (packets in, pictures or samples out), through the same
interfaces the engine's own readers and decoders implement
([`<media/streams.h>`](../../user-include/media/streams.h)). macOS's Media Extensions divide the work
the same way.

What the system reads and decodes itself, and what it names for extensions, is in
[README.md](README.md); the plan this came from is the [proposal](../media-proposal.md).

## Declaring one

A bundle is an extension when its `Manifest.json` has a `media` section, listing the containers it
reads, by the [registry's](../../services/open.md#file-types) media types, and the codecs it
decodes, by the names `kCodecNames` gives them:

```json
{
  "program": "MediaFixture",
  "media": {
    "reads": ["video/x-msvideo"],
    "decodes": ["raw-video", "adpcm-ima"]
  }
}
```

- **Only names the system knows.** A type must be one of `kContainerTypes`, the containers
  `media::identify` tells apart by their first bytes, and a codec one of `kCodecNames`. The
  [application catalog](../../user-include/applications/catalog.h) lists each extension
  (`Catalog::extensions`) with the names it knows, and reports each it does not as a problem. Since
  the vocabularies are the system's, so is what can reach an extension: nothing installed adds a
  type or makes a file it does not recognize go to an extension.
- **The Loader knows the key but reads nothing in it**, as with `application`, so a mistake there
  never fails a launch; `parseMedia` in [manifest.h](../../services/loader/manifest.h) is strict
  about the shape (two lists of distinct names, at most 128 each).
- **Only `/User/Apps`.** Only installed bundles are listed, and only a program with the whole
  namespace, such as a full-access Terminal, can put one there, so installing an extension is
  already a deliberate act. An extension needs nothing in `uses`; whatever it declares, it runs
  with nothing ([running](#running)).

## Choosing

Previewer asks for an extension only where the engine has nothing: a container `media::open` does
not read, which `identify` named, and a track whose codec `media::openVideo` or `media::openAudio`
does not decode. So the system's own readers and decoders always come first, and a reader and a
decoder are chosen apart: an AVI an extension reads, holding H.264 and MP3, has its pictures decoded
by libavc, on the GPU where the GPU decodes them, and only its sound by an extension.

The [Media service](../../services/media.md) chooses, of the extensions the catalog lists that are
not turned off, the first in order of path that claims the type or codec. Which are turned off is
`system.media`'s `disabled`, a list of programs' paths. Where none reads a container, the preview
names it, such as "AVI", and shows nothing; where none decodes a film's pictures, it names the
container and codecs; and a film whose sound none decodes plays without it.

## Running

The Media service starts an extension's program for the Previewer asking, through a
[restricted launch](../loader.md#restricted-launch) that names no service at all (not `vfs`, the
log, `loader` or the GPU), sees no file, and has at most 1 GiB of memory, as Previewer has. Its one
handle is the channel it serves Previewer on, `kExtensionStartupHandle`. One process serves
everything one Previewer opens from that extension, and the service ends it when that Previewer's
connection closes, as it does when the preview moves on. An extension that ends, or crashes,
fails what it was doing as the engine's own reader or decoder failing would: the film has no more
packets or pictures and ends, and nothing else is affected.

Previewer itself may reach the Media service only where its launcher gave it `media`: an optional
entry of its restriction for a file whose name gives it a `video/` or `audio/` type
([previews](../ui/files.md#decoding-pictures-and-reading-text)), which Files, the Viewer, the Open
service's file dialogs and the test suite declare. A film named otherwise plays with the system's
readers and decoders alone.

## The protocol

[media_extension.capnp](extension/media_extension.capnp) is what Previewer and an extension say to
each other. `libmediaextension.so` ([extension/](extension/meson.build)) speaks both ends of it:
an extension links it and implements `Provider` from
[`<media/extension.h>`](../../user-include/media/extension.h), and Previewer links it for
[client.h](extension/client.h), whose `Connection` gives what an extension reads and decodes as the
engine's own interfaces, so the film and recording players use them unchanged.

- **Objects.** Each container, cursor and decoder an extension opens has a number, and a thread of
  its own in the extension ([serve.cpp](extension/serve.cpp)) its calls run on in turn, so a slow
  picture holds up no sound. A container lasts until its cursors are closed.
- **Calls.** Previewer calls from whichever of its threads uses the object, each waiting on its own
  thread for its answer, through one blocking client: the kernel gives each reply to the thread
  whose call it answers.
- **Transfer buffers.** Bytes beyond a few fields never travel in messages, which are at most
  64 KiB: packets, configurations, pictures and samples go in a pageset the side writing them made,
  which the other side maps to read, made again larger when what is to be written does not fit
  ([protocol.h](extension/protocol.h)). A message that carries a buffer replaces the last one in the
  same direction for the same object.
- **The file.** An extension cannot open the file it reads. Previewer serves its reads of it, a
  MiB at a time, on a thread of its own ([client.cpp](extension/client.cpp)), from the read-ahead the
  engine's own readers read through, into a buffer the extension made.
- **Pictures** are copied by the extension's thread into its buffer, a plane after another, and
  from there by Previewer as a picture of the engine's own decoders is: into the film's surface as
  NV12 or P010 for 4:2:0, and drawn into pixels otherwise.

## Writing one

An extension is a bundle built against the [SDK](../sdk.md), linking the `mediaextension` package
through pkg-config. Its `main` makes a `Provider` and returns what `serve` does; `serve` refuses to
run in a program the Media service did not start. Each of `open`, `openVideo` and `openAudio`
answers null for what it does not handle. A reader configures its tracks as `streams.h` says MP4 and
Matroska do, whichever container it reads, since the system's decoders, or another extension's, may
decode them: H.264 and HEVC either as a configuration record with length-prefixed packets or with no
configuration and start-coded packets, AAC as raw frames with an audio specific config, and so on.
A decoder gives pictures in the engine's planar layouts (gray, or 4:2:0, 4:2:2 or 4:4:4, at 8 to 16
bits) and sound as interleaved 16-bit samples of one or two channels.

[MediaFixture](../../apps/testsuite/sdk/media.cpp), built with the SDK as a port's program is, is an
extension that reads AVI files of uncompressed I420 pictures and mono IMA ADPCM, neither of which the
system decodes. The
suite's `usePreviews` writes two and plays them through Previewer: the format, size, length and
first picture are checked, the pictures reach the film's surface, it plays to its end and seeks,
and a picture marked to end the extension stops the second film there. Since nothing a preview
answers says whether its sound plays, the test also asks the Media service for the extension's
ADPCM decoder itself and decodes a block through the protocol.

## Licenses

An extension is a program of its own, in a process of its own, speaking a protocol the system
defines; the system links nothing of it, and it links the system's libraries, which are MIT-licensed
or, for the C++ library, Apache-2.0 with LLVM's exception. That is what lets an extension use code
under licenses the system takes none of, such as FFmpeg's LGPL, while the system stays free of it.
The system does not look at an extension's license. The Ports repository's
[FFmpegMedia](https://github.com/desktopos/DesktopOS-Ports/blob/master/ffmpeg-media/README.md) is FFmpeg's LGPL parts, built as shared
libraries a person can replace.

## Limitations

- Extensions decode on the processor only: none is given the GPU, since a bad message to the video
  engine resets the whole GPU ([video.md](../../drivers/video.md#gaps-this-exposes)).
- An extension has no log, as Previewer has none, so it cannot say why it failed.
- Each picture is copied once more than one the engine's own software decoders give: by the
  extension, from its decoder into the transfer buffer.
- No subtitles: the engine has no subtitle tracks for an extension to decode.
- Turning an extension off takes effect at the next file opened; one serving a preview already goes
  on serving it.
