# USB sound devices

[UsbAudio](usbaudio/usbaudio.cpp) drives headphone adapters, headsets, speakers, sound interfaces and
microphones of the USB Audio Class, versions 1.0 and 2.0, at full and high speed. What they play and
record reaches the rest of the system as any [sound device](audio.md) does. A device of version 3.0
usually offers version 1.0 or 2.0 as well, in another configuration or alternate setting; one that
does not is declined.

## What a device becomes

The driver binds a function's control interface (`usb-class:01:01:00`, and `:20` for version 2.0) and
opens the streaming interfaces that belong to it. Each of those with a format the driver takes, linear
PCM of 16 to 32 bits, is an output or an input. The device is published as `audio-output`, and as
`audio-input` too if anything records. One that only records lists no output, and one that streams
nothing, such as a MIDI keyboard, is declined.

An output or input goes by the product's name, with what it is after it where a device has several.
Its identity is `usb:<vendor>:<product>:<interface>`, so a choice of it follows the model to any port.
An output whose terminal the device says is headphones or a headset has the kind `usbHeadphones`,
which the [Audio service](../services/audio.md#choosing-the-output) plays through from when it is
plugged in, and any other has `usb`. The microphone of a device with such an output is a headset's,
which the [microphone service](../services/microphones.md#which-microphone) prefers.

The rates offered are those from 8 to 192 kHz that all of a device's outputs, or all of its inputs,
take. At each rate the driver picks the alternate setting closest to stereo in 16 bits: the fewest
channels from two up, or mono if there is nothing else, and then the smallest sample. Samples are
converted on the way, and channels beyond two get silence.

The descriptors, the choice of a setting, the conversion and the length of packets are in
[uac.cpp](usbaudio/uac.cpp), which the build machine tests against what devices describe
([uac_test.cpp](usbaudio/uac_test.cpp)).

## Setting a device up

The control interface describes the units sound passes through. The driver walks from what plays back
to the USB terminal, or from the USB terminal back to a microphone or another input, and before the
first stream sets each selector on that way, unmutes each feature unit, and for playback turns each
volume to 0 dB, or as near below it as the unit goes. The Audio service turns the samples down
instead, so the device's own volume is not offered as the output's. A microphone keeps the level it
starts with.

A version 1.0 device takes its rate at the streaming endpoint, and a version 2.0 one at a clock, which
the driver finds through clock selectors and multipliers as they are set. A device whose playback and
recording share a clock runs both at one rate: while one streams, the other is refused another rate
with `kBusy`.

## Streaming

Playback keeps up to 24 ms with the controller, in six blocks of 4 ms, each of which holds a packet for
every interval of the endpoint. A block is filled once it has room and enough was submitted. With
fewer than two blocks under way it goes out with silence for what is missing, so a producer that is
late is heard as a gap, and the stream goes on. So a session's `reserveFrames` is 8 ms, and a producer
that keeps less than 24 ms submitted has less with the controller. A submission completes when the last
block that holds any of it was sent.

Most devices play on a crystal of their own, and say on a feedback endpoint how fast. The packets then
hold as many frames as the device plays in their interval, a frame more or less from one to the next.
A value more than an eighth from the nominal rate is ignored. A device without feedback, or whose
feedback comes only as the length of what it records (implicit feedback), is sent the nominal rate.

Recording hands over the frames of each packet as they come. A packet lost on the bus becomes silence
of the usual length, and whole blocks the driver was too late for a gap in `position`. The recording
of a device that sends nothing for two seconds ends with `kTimedOut`.

## Power

With nothing streaming, the interfaces are in the setting without bandwidth and Xhci may
[suspend the device](README.md#selective-suspend). A machine suspend stops the streams, with what was
under way counted as played, and resume sets the device up again and starts them.

## Reading the log

One line for each output and input gives the device's name, USB identifiers, class version, what it is
and its rates. `log=UsbAudio=debug` adds every format, the volumes set, each stream's setting, and the
rate the device's feedback gives where that is not the nominal one.

## Testing under QEMU

`tools/run.py --audio <backend> --audio-device usb` attaches QEMU's own device, which is version 1.0,
plays 16-bit stereo at 48 kHz and records nothing. The suite's `useAudio` then runs against it.

[tools/usb/headset.py](../tools/usb/headset.py) plays a version 2.0 headset over QEMU's `usb-redir`,
with 24-bit formats, feedback from a clock 0.2% fast, and a microphone. `tools/run.py test` starts it
where QEMU has `usb-redir` and passes the port that steers it as `headsetport=`. The suite's
`useHeadset` ([headset.cpp](../apps/testsuite/headset.cpp)) plugs it in and checks that sound and the
microphone in use move to it, that every frame arrives in order both ways and at the headset's pace,
that it was unmuted and turned up, that lost packets are made up with silence, and that everything
goes back when it is unplugged while playing.
