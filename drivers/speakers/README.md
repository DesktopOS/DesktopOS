# Protecting speakers

The amplifiers of a MacBook Pro with an M1 Pro can give its speakers more than ten times the
power they stand for good. A tweeter's coil can heat by 600 °C a second. Nothing in the hardware prevents it, so
everything such a speaker plays has to go through [Protection](protection.h). It takes stereo and
makes of it what each speaker is to play, and it takes what the amplifiers measured of each speaker's
voltage and current. It touches no hardware. [AppleSound](../audio.md#a-macs-speakers) uses it.

[machines.h](machines.h) has the numbers of each computer whose speakers may be driven. They and the
way heat is worked out ([heat.h](heat.h)) are from Asahi Linux's speakersafetyd 2.0.2, the last
version under the MIT license.

## What it does

- **Filters.** A woofer gets what is between 100 Hz and 1 kHz, and a tweeter what is above. Below its
  range a cone moves far for little sound. There the filters let less through than Asahi Linux's do.
  How far a cone moves is not worked out or measured, so these filters are all that limits it.
- **Heat, as sent.** The power of each sample goes into a model of the coil and the magnet before the
  sample is played, as if the coil had its nominal resistance. Copper that is hot has more, and takes
  less power from the same voltage.
- **Heat, as measured.** The same model, fed with the measured voltage times the current. It catches
  a coil that takes more than it should, and an amplifier that gives more.
- **Loudness.** The hotter of the two counts. From 20 °C below the limit of 140 °C the loudness
  falls, and at the limit it is what the speaker stands for good with the loudest sound there is:
  10.9 dB less for a woofer and 12.7 dB less for a tweeter. It falls within a millisecond and rises by
  6 dB a second. All woofers are as loud as the hottest allows, and so are all tweeters.
- **A ceiling.** No sample goes above a tenth of full scale, which warms a coil by less than 20 °C,
  until the speaker's measurements have agreed with what it was sent for a tenth of a second. The
  ceiling comes back when the amplifiers were off, when measurements were lost and when there were none
  for a quarter of a second.

It gives up, and makes only silence from then on, if a speaker

- gets more than it was sent, or something when it was sent nothing;
- is measured to get much less than its amplifier lets through of that, or to have an impedance no speaker
  has, or to give power back;
- is more than 10 °C hotter than its limit.

## What a driver has to do

- Drive only a computer that is in `machines.h`, with the amplifiers told its `gain`, and to leave out
  what is below each speaker's `lowest`.
- Play exactly what `play` made, all of it and in order, and let nothing else reach the amplifiers.
- Start measuring with the same frame it starts playing with, and pass on every frame. If any are lost it
  has to stop and `begin` again.
- Turn the amplifiers off as soon as `on` is false, and leave them off. Silence does not help against
  an amplifier that is stuck. `reason` is for the log.
- Call `begin` each time it starts to play, with how long nothing was played by a clock that does not
  jump and that counts sleep. A new `Protection` takes the speakers for as hot as they may be.
- See to it that the amplifiers go quiet if its process ends or stands still.

Its files take from MIT-licensed ones, so the driver's notices in an image name `heat.cpp`, `heat.h` and
`machines.h` ([licenses.md](../../licenses.md)).

## Testing

`meson test "Speaker protection"` plays the worst there is to speakers that are not there: square
waves, tones, bass, clipped music and a constant at full scale, from cold and from hot. Nothing may
pass the limit. It then breaks the amplifiers, the coils and the measurements in turn, each of which
has to end it in time. It checks the filters against Asahi Linux's, and that music no louder than most
comes through as it was.
