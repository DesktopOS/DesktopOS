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

The class is presented beside a device's own
([how](README.md#authority-and-binding)), so one device has both names. Stats opens every
`sensors` device and leaves out those with nothing to report.

| Device | Service | Reports |
|---|---|---|
| System board | Acpi | The temperatures and fan speeds the firmware measures ([acpi.md](../services/acpi/acpi.md#temperatures-and-fans)) |
| System board of a Mac | AppleSmc | The temperatures, fan speeds and power its devicetree names ([A Mac's SMC](README.md#a-macs-smc)) |
| NVMe drive | Nvme | Its temperatures, how long it has been too hot or slowed by heat, its hours powered on, power cycles and unsafe shutdowns ([NVMe](README.md#nvme)) |
| AMD GPU | AmdGpu | The chip's temperature, which is the processor's too ([Watching the GPU](amdgpu/README.md#watching-the-gpu)) |
| Intel GPU | IntelGpu | What limits the graphics and media engines' speed ([Watching the GPU](intelgpu/README.md#watching-the-gpu)) |
| Intel Wi-Fi card | Iwm, Iwlmld | The card's temperature ([The cards' temperature](wireless.md#the-cards-temperature)) |

A driver serves the class with `sensors::Provider` ([sensors/sensors.h](sensors/sensors.h)),
which takes the connections and asks the driver for its readings on each call. The
virtual machines here have no sensors but the QEMU NVMe controller's and those of
[the Mac model](../tools/macmodel/README.md), so the rest need real hardware.

## Reading costs something

A read can wake an idle device, run firmware code or interrupt the processors, which
changes what is being measured and uses power. So nothing is sampled in the background:
a reading is taken when it is asked for, and whoever asks does it only while a person is
looking. A driver may keep an answer for a few seconds to spare its device.
