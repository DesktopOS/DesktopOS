@0x95863f282d8255d3;

using Rpc = import "/base/rpc/desktop.capnp";
using Drivers = import "/camera.capnp";

# The camera service, reached by opening "camera": the cameras the machine has, and their pictures.
# Programs share a camera, and the bar names the ones using it. See
# drivers/camera.md#the-camera-service.
interface Cameras {
  struct Camera {
    # Names the camera to `start`, and across restarts. Another of the same model has the same with
    # its number after it, as they were found.
    identity @0 :Text;

    # What to call it, told apart from any other of the same name.
    name @1 :Text;

    # A sensor for recognizing faces, whose pictures are not for looking at. A program that chooses
    # a camera itself passes over these.
    infrared @2 :Bool;

    formats @3 :List(Drivers.CameraFormat);
  }

  # The cameras, in the order they were found. Generations start at 1 and move when one comes or
  # goes; 0 reads now, and a matching generation waits for a change. One outstanding wait per
  # connection; a second returns kNotReady.
  list @0 (since :UInt32) -> (cameras :List(Camera), generation :UInt32);

  # Starts pictures from the camera in the format at `format` in its list, each lasting the interval
  # closest to `interval` in microseconds. A camera another program uses goes on as it is, so
  # `format` and `interval` answer the ones the pictures come in, and any program using a camera has
  # to take each format it lists. The pictures are copied to `pages`, `frames` places of `frameSize`
  # bytes each, which are this connection's alone and charged to the caller.
  #
  # One camera a connection at a time: kInvalid while it has one. kNotFound for a camera or format
  # not listed, and kNotReady if the camera would not start.
  start @1 (identity :Text, format :UInt16, interval :UInt32)
      -> (pages :UInt32 $Rpc.handle(pageset), frameSize :UInt32, frames :UInt32, format :UInt16,
          interval :UInt32);

  # As CameraDevice.nextFrame (drivers/camera.capnp): waits for the next picture, and gives back the
  # place of the last. A caller that is slow is given the latest ones, and a gap in `sequence` says
  # how many it missed. kInvalid with no camera started, kCanceled once it is stopped or gone, and
  # kTimedOut when the camera stopped sending.
  nextFrame @2 () -> (frame :UInt32, length :UInt32, time :UInt64, sequence :UInt64);

  # Stops this connection's pictures, and the camera with its last. Closing the connection does too.
  stop @3 () -> ();
}
