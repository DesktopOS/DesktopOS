# Cameras

A camera is a device of the class `camera`, which speaks [camera.capnp](camera.capnp): what it is and
the formats it offers, then a stream of pictures in memory its client reads. [UsbVideo](usbvideo/usbvideo.cpp)
drives cameras of the USB Video Class (UVC), which laptops' built-in ones are too. Programs reach
cameras through the camera service, which shares them and names on the bar the programs using one.

| Layer | What it does |
| --- | --- |
| [Xhci](README.md#streams) | Reads a camera's endpoint without a gap, isochronous or bulk |
| [UsbVideo](usbvideo/usbvideo.cpp) | Negotiates a format, puts pictures together from packets, restarts a camera that falls silent |
| [Cameras](../services/cameras/cameras.cpp) | The `camera` service: lists cameras, shares each between programs, and shows on the bar who uses one |
| [Camera](../apps/camera/main.cpp) and [cam](../apps/camera/cam.cpp) | Show what a camera sees and take photos |

A microphone beside a camera is an audio device of its own
([Microphones](../services/microphones.md)), and no part of this.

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

## The camera service

A driver streams to one connection, which is the camera service's. A program opens `camera` and
speaks [cameras.capnp](../services/cameras/cameras.capnp): `list` gives the cameras and waits for one
to come or go, `start` starts one, and `nextFrame` gives its pictures in turn. A camera's identity,
`usb:<vendor>:<product>:<interface>`, is the same after a restart, with a number after it for another
of the same model.

The first program to start a camera chooses its format. One that starts it while it runs gets the
same pictures in that format, which `start` answers, whatever it asked for, so a program has to take
every format the camera lists. Motion JPEG reaches a program as the camera sent it, and the program
decodes it. The camera stops with its last program.

The service copies each picture to every program's own three places, charged to that program. So a
program that is slow loses its own pictures and nobody else's, and one that has stopped sees nothing
more.

### Who may use it

An installed application declares `camera` in its manifest, and a person approves it on the
[review sheet](../services/policy.md#the-review-sheet), where it reads "Use the camera", and can take it
back on Settings' Privacy page. Programs started from a Terminal have it, as part of
[full access](../library/loader.md#bounded-launches). No program but the service opens the `camera` devices
themselves.

### On the bar

While any program uses a camera the bar shows one, and for five seconds after, so a program that
takes a single picture is seen. Its tooltip names the programs and its menu each with the camera it
uses ([item.h](../services/cameras/item.h)). A camera's own light, where it has one, is on while it
streams.

## The Camera application

Camera shows what a camera sees, its left and right exchanged as in a mirror, with a list of the
cameras where there are several, and one of the sizes. Take Photo, or Space, saves the picture in
`/Home/Pictures`, not mirrored, and Open shows the last one saved. It starts with the first camera
that is not infrared, at the largest size it sends at 24 pictures a second or more
([format.h](../apps/camera/format.h)).

Its pictures go to a surface embedded in the window
([Embedded surfaces](../services/windows.md#embedded-surfaces)) as luma and chroma, which the
compositor makes colors of, and are decoded on a thread of their own. A photo the camera sent as JPEG
keeps every value it has and gains the Huffman tables the camera left out
([picture.cpp](../apps/camera/picture.cpp)). It records no video, since the system has no encoder.

`cam` does the same from a command line. `cam` lists the cameras and their formats, `cam photo FILE`
takes a picture once the camera has had fifteen to set its exposure, and `cam test` streams for some
seconds and prints the pictures a second, how many were missed or unreadable, the longest gap
between two, and how late they came.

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
back. `useCameraService` has two connections share the camera, checks that the bar names the suite and
stops doing so, moves one from one camera to the other without waiting, decodes and saves a Motion
JPEG picture as the Camera application does, and takes one with `cam`. A build machine too busy to
keep up has QEMU drop packets without telling the guest, so a few damaged Motion JPEG pictures are
let pass. A redirected device's endpoint moves at most 1024 bytes a microframe, so the high-bandwidth
settings of real cameras do not run there.
