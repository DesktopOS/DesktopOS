# Sensors

What a device measures about itself or the machine around it, such as a temperature
or a fan's speed, is read through the [Sensors interface](sensors.capnp), served by
devices of the `sensors` class. It has one call, `read`, which answers with what the
device is called and all its readings. Each reading has a name for people, a kind that
fixes its unit, and where the device gives them, the value it acts at and the value it
turns off at.

[Stats](../services/stats.md#sensors) is what programs ask. It puts the processors'
temperatures, which the kernel reads ([kernel/package.md](../kernel/package.md)), in the
same form.

No driver presents the class.

## Reading costs something

A read can wake an idle device, run firmware code or interrupt the processors, which
changes what is being measured and uses power. So nothing is sampled in the background:
a reading is taken when it is asked for, and whoever asks does it only while a person is
looking. A driver may keep an answer for a few seconds to spare its device.
