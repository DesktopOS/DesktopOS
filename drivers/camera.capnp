@0x9c8bdf4a691a503f;

using Rpc = import "/base/rpc/desktop.capnp";

# How a camera sends its pictures.
enum CameraEncoding {
  # A JPEG picture each. Some cameras leave out the Huffman tables, which are then the ones the JPEG
  # standard gives as typical (ITU-T T.81, K.3), and some pad the end with zeros.
  mjpeg @0;

  # Rows of 4:2:2 samples: luma, blue difference, luma, red difference, a byte each.
  yuyv @1;

  # A plane of luma, then one of 4:2:0 chroma at half the height, the blue difference first.
  nv12 @2;

  # Luma alone, as an infrared sensor sends.
  gray @3;
}

# One size and encoding a camera offers.
struct CameraFormat {
  encoding @0 :CameraEncoding;
  width    @1 :UInt32;
  height   @2 :UInt32;

  # How long each picture may last, in microseconds, shortest first.
  intervals @3 :List(UInt32);

  # How the samples become red, green and blue: with BT.709's matrix rather than BT.601's, and over
  # the full range of values rather than video's narrower one. A JPEG picture's are always BT.601's
  # and full, and luma alone is full.
  bt709     @4 :Bool;
  fullRange @5 :Bool;
}

# A camera, as its driver presents it to the camera service. See drivers/camera.md.
interface CameraDevice {
  # `identity` names the camera across restarts and says what it is and not which one: two of the same
  # model have the same. `infrared` is a sensor for recognizing faces, whose pictures are not for
  # looking at.
  info @0 () -> (name :Text, identity :Text, infrared :Bool, formats :List(CameraFormat));

  # Starts the camera sending pictures in the format at `format` in info's list, each lasting the
  # interval closest to `interval`. They go in `pages`, `frames` places of `frameSize` bytes each,
  # which the caller may read. `interval` answers the one the camera chose. One connection streams at
  # a time: kBusy for another, and kInvalid for a format not listed. kNotReady if the camera refused,
  # as it does when the bus has no bandwidth for it.
  start @1 (format :UInt16, interval :UInt32)
      -> (pages :UInt32 $Rpc.handle(pageset), frameSize :UInt32, frames :UInt32,
          interval :UInt32);

  # Waits for the next picture, and gives back the place of the one the previous call answered. A
  # caller that is slow is given the latest pictures, and those between are dropped. `sequence`
  # counts every picture the camera sent, so a gap says how many were. `time` is when it began to
  # arrive, in microseconds on the monotonic clock. A suspend of the machine only makes it wait
  # longer. One call waits at a time; another answers kNotReady.
  #
  # kInvalid when the connection has not started the camera, kCanceled once the camera is stopped or
  # gone, and kTimedOut when it stopped sending and starting it again did not help.
  nextFrame @2 () -> (frame :UInt32, length :UInt32, time :UInt64, sequence :UInt64);

  # Stops the camera, which turns its light off. Closing the connection does too.
  stop @3 () -> ();
}
