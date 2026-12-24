@0x9febea6f5d054dab;

using Rpc = import "/base/rpc/desktop.capnp";

# What Previewer and a media extension say to each other, on the channel the Media service gives
# both (library/media/extensions.md#the-protocol). libmediaextension speaks both ends of it: an
# extension implements <media/extension.h>'s Provider and never sees these messages.
#
# Bytes beyond a few fields travel in transfer buffers, never in messages, which are at most 64 KB:
# a pageset the side writing the bytes made, mapped by the side reading them. A message that brings
# a buffer replaces the one before it in the same direction for the same object, and a span names
# bytes in the latest.

# `size` bytes from `offset` in a transfer buffer.
struct MediaSpan {
  offset @0 :UInt64;
  size @1 :UInt64;
}

# What a picture's samples are, as <media/streams.h>'s Color says it.
struct MediaColor {
  primaries @0 :UInt8 = 2;
  transfer @1 :UInt8 = 2;
  matrix @2 :UInt8 = 2;
  fullRange @3 :Bool;
  # In cd/m², 0 where nothing says.
  peak @4 :UInt16;
}

# A container's track, as <media/streams.h>'s Track says it, with the codec by its manifest name, ""
# for one the system has no name for.
struct MediaTrack {
  video @0 :Bool;
  codec @1 :Text;
  config @2 :MediaSpan;
  tag @3 :UInt32;
  width @4 :UInt32;
  height @5 :UInt32;
  rotation @6 :Int32;
  color @7 :MediaColor;
  rate @8 :UInt32;
  channels @9 :UInt32;
  bits @10 :UInt16;
  bigEndian @11 :Bool;
  floating @12 :Bool;
  blockAlign @13 :UInt32;
  bitRate @14 :UInt32;
  duration @15 :Int64;
  delay @16 :UInt64;
}

struct MediaPacket {
  data @0 :MediaSpan;
  pts @1 :Int64;
  duration @2 :Int64;
  key @3 :Bool;
}

# A decoded picture, as <media/streams.h>'s Picture says it: its planes, one for gray and three
# otherwise, each from an offset in the decoder's buffer with `strides` bytes a row.
struct MediaPicture {
  pts @0 :Int64;
  width @1 :UInt32;
  height @2 :UInt32;
  depth @3 :UInt8;
  # Picture::Chroma: 0 gray, 1 4:2:0, 2 4:2:2, 3 4:4:4.
  chroma @4 :UInt8;
  offsets @5 :List(UInt64);
  strides @6 :List(UInt64);
  color @7 :MediaColor;
}

# Served by the extension. Each object it opens (a container, a cursor, a decoder) is named by a
# number other than 0, which names none; each object's calls are answered in turn on a thread of
# its own, so a slow picture holds up no sound. A call naming no object fails with kNotFound.
interface MediaExtension {
  # Reads the container of `type`, one of kContainerTypes, that `source` serves, `length` bytes
  # long. Its tracks' configurations and its picture are in `buffer`.
  open @0 (type :Text, length :UInt64, source :UInt32 $Rpc.handle(channel))
      -> (container :UInt32, format :Text, tracks :List(MediaTrack), title :Text, artist :Text,
          album :Text, picture :MediaSpan, duration :Int64, buffer :UInt32 $Rpc.handle(pageset));

  # A cursor over one of a container's tracks.
  cursor @1 (container :UInt32, track :UInt32) -> (cursor :UInt32);

  # The next packet, its bytes in `buffer`; `got` false at the end.
  next @2 (cursor :UInt32) -> (got :Bool, packet :MediaPacket, buffer :UInt32 $Rpc.handle(pageset));

  seek @3 (cursor :UInt32, time :Int64) -> (time :Int64);

  # A decoder for a track's pictures, its configuration in `buffer`, which is the one packets are
  # sent to it in.
  openVideo @4 (track :MediaTrack, threads :UInt32, buffer :UInt32 $Rpc.handle(pageset))
      -> (decoder :UInt32);

  send @5 (decoder :UInt32, packet :MediaPacket, buffer :UInt32 $Rpc.handle(pageset))
      -> (decoded :Bool);

  # A picture decoding has finished, its planes in `buffer`, valid until the decoder's next call.
  receive @6 (decoder :UInt32) -> (got :Bool, picture :MediaPicture,
                                   buffer :UInt32 $Rpc.handle(pageset));

  drain @7 (decoder :UInt32) -> ();
  reset @8 (decoder :UInt32) -> ();

  # A decoder for a track's sound, as openVideo, with what it decodes to.
  openAudio @9 (track :MediaTrack, buffer :UInt32 $Rpc.handle(pageset))
      -> (decoder :UInt32, rate :UInt32, channels :UInt32, delay :UInt64);

  # What a packet decodes to, interleaved 16-bit samples in `buffer`, and the rate and channels
  # the decoder has learned from the stream by then.
  decode @10 (decoder :UInt32, packet :MediaPacket, buffer :UInt32 $Rpc.handle(pageset))
      -> (decoded :Bool, samples :MediaSpan, rate :UInt32, channels :UInt32,
          buffer :UInt32 $Rpc.handle(pageset));

  # Forgets an object. A container lasts until its cursors are closed too.
  close @11 (object :UInt32) -> ();
}

# Served by Previewer for each container an extension reads: the file, which the extension cannot
# open itself.
interface MediaSource {
  # Writes `size` bytes from `offset` in the file to the start of `buffer`, which the extension
  # made and gives the first time and whenever it replaces it; `read` false where the file has
  # fewer, or could not be read.
  read @0 (offset :UInt64, size :UInt64, buffer :UInt32 $Rpc.handle(pageset)) -> (read :Bool);
}
