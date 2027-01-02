# Microphones

The microphone service lets programs share the machine's microphones. It follows every
[AudioInput device](../drivers/audio.md#recording), records from one only while a program wants
it, and gives each program its own copy of the sound at the rate it asked for. The bar names the
programs that record.

| Part | What it does |
| --- | --- |
| [microphones.capnp](microphones/microphones.capnp) | `Microphones`, for programs that record, and `MicrophoneControl`, for the system |
| [The service](microphones/microphones.cpp) | Follows the devices, decides what each records, copies sound to programs |
| [feed.h](microphones/feed.h) | Turns a device's periods into a program's: rate, channels, length and level |
| [item.h](microphones/item.h) | What the bar shows |
| [mic](../apps/microphone/mic.cpp) | Lists, records, measures and mutes from a command line |

## Recording

A program opens `microphone`. `list` gives the microphones there are and which one is in use, and
waits for either to change. `start` takes a rate from 8,000 to 192,000 Hz, one or two channels and a
period of 5 to 100 milliseconds, and answers a pageset the program may only read: sixteen places of
one period each, charged to it. `next` waits for a period and gives back the place of the last one.
A program that is slow loses the oldest periods, and neither delays another program nor the device.

`position` counts every frame since the start, lost ones included, and `time` is when a period's
first frame was taken. Sound the device lost reaches programs as silence of the same length, or,
past a second of it, as a jump in `position`.

The service asks a device for 48 kHz where it has it and for periods of 10 ms, and converts with
the [mixer's resampler](audio.md#mixing-and-pacing).

## Which microphone

A program that names no microphone hears the one in use: the one the person chose while it is
connected, and otherwise a headset's while one is plugged in, by its jack or by USB, and then the first
listed. When that changes, the recording moves with it, and the program only waits a little
longer for its next period. A program that names one stays with it for as long as it is there.

A [Bluetooth headset's](../drivers/bluetooth.md#a-headsets-microphone) microphone is in use only if
the person chose it or there is no other. While one records, the headset plays everything with a
telephone's sound, so a program that records should not bring that about by itself. The choice lasts
across disconnections.

A device records from one of its microphones at a time. So two programs that want different
microphones of one device share one of them: one that a program named goes before one in use by
default, and the one recording already before another. Microphones of different devices record at
the same time.

A device that fails to record is passed over until a program next starts or its inputs change, and
its programs move to another. `next` answers `kCanceled` once no microphone is left.

## Level and mute

The level runs from 0 to 100, where 50 is the sound as the device gives it and 100 is 18 dB
louder. While the microphones are muted every program hears silence, and `next` says so; the device
goes on recording, so unmuting is immediate. Both are the person's and apply to every program. They
are kept in the `system.microphone` [settings](../library/settings.md) with the chosen microphone.

A keyboard's or laptop's [microphone mute key](windows.md#the-microphone-mute-key) mutes and unmutes
them, which the bar says as it does for a volume key.

They are changed through `microphone.control`, a name of its own that no installed application may
open, so that none can unmute a microphone the person muted.

## Who may record

An installed application declares `microphone` in its manifest, and a person approves it on the
[review sheet](policy.md#the-review-sheet), where it reads "Use the microphone", and can take it back
on Settings' Privacy page. Programs started from a Terminal have it and `microphone.control`, as part
of [full access](../library/loader.md#bounded-launches). No program but the service opens the
`audio-input` devices themselves, and a program allowed to play sound is not thereby allowed to
record it.

## On the bar

The bar shows a microphone while any program records, for five seconds after, so that one recording
for a moment is seen, for as long as the microphones are muted, and for five seconds after the mute
key was pressed. Its tooltip names the programs.
Pressing it opens the level, Mute, and the microphones where there is more than one.

While a program records, the service [keeps the machine awake](power.md#holding-the-machine-awake),
naming the program. A machine suspended anyway pauses recordings, and they go on after it wakes.

## From a command line

`mic` lists the microphones. `mic record FILE` saves sound as a WAV file until Ctrl+C or for a number
of seconds, `mic test` shows how loud the sound is and counts frames lost, `mic use NAME` chooses a
microphone, and `mic level`, `mic mute` and `mic unmute` do what the bar does.

## Testing

The suite's `useMicrophones` ([microphones.cpp](../apps/testsuite/microphones.cpp)) records from each
device, then has two connections share a microphone at different rates, checks the bar, and records
a file with `mic`. It needs a sound device that records
([Trying sound](../drivers/audio.md#trying-sound)). The build machine tests the conversion, the level
and the bar's item ([microphones_test.cpp](microphones/microphones_test.cpp)).
