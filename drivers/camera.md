# Cameras

A camera is a device of the class `camera`, which speaks [camera.capnp](camera.capnp): what it is and
the formats it offers, then a stream of pictures in memory its client reads. [UsbVideo](usbvideo/usbvideo.cpp)
drives cameras of the USB Video Class (UVC), which laptops' built-in ones are too.

| Layer | What it does |
| --- | --- |
| [Xhci](README.md#streams) | Reads a camera's endpoint without a gap, isochronous or bulk |
| [UsbVideo](usbvideo/usbvideo.cpp) | Negotiates a format, puts pictures together from packets, restarts a camera that falls silent |

A microphone beside a camera is an audio device of its own, and no part of this.

## The driver

UsbVideo binds a video streaming interface (`usb-class:0e:02:00`, and `:01` for UVC 1.5), and reads
the version of the class from the control interface that lists it. A device with a color and an
infrared sensor has a streaming interface for each, so it is two cameras. One whose every format is
infrared (UVC's `L8` luma, or the GUIDs Windows gives infrared formats) says so in `info`: those are
for recognizing faces, and a program choosing a camera for a person passes over them.

The formats a program can choose are Motion JPEG, YUYV, NV12 and luma alone. A camera's others, such
as H.264, are left out, and one with none of these is declined. Parsing the descriptors, the probe
control and the choice of a setting are in [uvc.cpp](usbvideo/uvc.cpp), which the build machine
tests with the rest of what needs no camera ([uvc_test.cpp](usbvideo/uvc_test.cpp)).

### Starting

`start` sends the camera the format, the size and the interval between pictures in a probe control,
reads back what it makes of them, and commits that. It then has two ways to stream:

- **Isochronous**, as most USB 2 cameras do. The interface's alternate settings differ in the bytes
  their endpoint moves an interval, and the driver selects the smallest that carries what the camera
  asked for, then the larger ones in turn if the controller has no bandwidth for it. Setting 0 has no
  endpoint, and selecting it stops the camera and turns its light off.
- **Bulk**, on an endpoint setting 0 has. Clearing the endpoint's halt stops the camera, as Linux and
  Windows do it.

### Pictures

Each payload begins with a header whose toggle bit changes from one picture to the next, and whose
end bit marks a picture's last payload; either ends the one before
([frames.h](usbvideo/frames.h)). A picture that lost a packet, that the camera marked as failed, or
whose length is not what an uncompressed one has, is dropped and counted.

There are four places for pictures: the one the client has, one being filled and two waiting. With
all taken the oldest picture not yet read gives way, so a slow client gets recent pictures and never
holds the camera back. `sequence` counts every picture that began, so a client can tell how many it
missed.

A camera that sends no whole picture for three seconds is started again, three times at most before
`nextFrame` answers kTimedOut.

### Power

A camera with no client lets Xhci [suspend it](README.md#selective-suspend). A machine suspend stops
the stream, and resume starts it again with the same format; the client's `nextFrame` only takes
longer.

### Reading the log

A camera's first line gives its name, USB identifiers, UVC version, how it streams and how many
formats it has, and `log=UsbVideo=debug` adds each format and each alternate setting. The line when
it stops counts its pictures, whole and broken, the ones the client did not take, and the packets
lost.

## Testing under QEMU

QEMU's own USB devices have no camera. [tools/usb/cameras.py](../tools/usb/cameras.py) plays two over
QEMU's `usb-redir`, speaking the usbredir protocol: a color one that streams isochronously, with
Motion JPEG at 1280x720 and 640x480 and YUYV at 320x240, and an infrared one that streams luma in
bulk. Each picture shows color bars over a row of cells that count it, and the JPEG ones leave out
the Huffman tables, as many cameras do. `tools/run.py test` starts it where QEMU has `usb-redir`,
which Homebrew's does not, and passes the port that steers it as `camport=`; `tools/drive.py --camera`
plugs both into a machine to use by hand.

The suite's `useCameras` ([cameras.cpp](../apps/testsuite/cameras.cpp)) streams each format and
checks every picture's colors and count, that a second connection is refused while one streams, that
lost packets cost only the pictures they were in, that a silent camera is started again, that closing
the connection stops it, and that unplugging it ends the stream and plugging it back in brings it
back. A redirected device's endpoint moves at most 1024 bytes a microframe, so the high-bandwidth
settings of real cameras do not run there.
