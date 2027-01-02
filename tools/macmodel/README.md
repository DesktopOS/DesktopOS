# The Mac model

`tools/run.py test aarch64 --mac` boots the ARM build's own media on a stand-in for a
MacBook Pro with an M1 Pro, for the parts of the kernel that only such a machine uses.
QEMU has no model of one. Here its `virt` board runs a small program at EL2, the monitor,
which makes the board look like a Mac to the kernel running at EL1 above it.

It shows that the kernel's drivers agree with what is written about the hardware, and with
each other. It is no evidence that the hardware is as written.

## What the kernel sees

- **Memory** at 1 TB, with nothing below 4 GB but devices. The kernel, the ramdisk and the
  devicetree are placed as m1n1 places them, the kernel at a multiple of 2 MB and not at
  the start of a gigabyte.
- **Ten processors**, two efficient and eight fast, with an M1 Pro's affinities, part
  numbers and capacities. Each waits on a spin table. There is no PSCI: a call to firmware
  stops the run.
- **Three clusters' speeds**, which the kernel chooses with the registers a Mac has for them. The
  speed chosen changes nothing in how fast the model runs. A processor that turns its power off to
  wait for an interrupt loses its general and floating point registers, as a Mac's may.
- **An AIC2** for wired lines, numbered past 1,024, which gives each line to whichever
  started processor is next. The timers and the interrupts between processors are FIQs,
  raised through Apple's IPI registers.
- **Apple's serial port and watchdog.** The watchdog resets the machine as the kernel's
  only way to restart.
- **The SMC**, which turns the machine off, and has a charger, a battery, a lid, a clock and a few
  sensors to read. [What changes](#the-smc) is sent to it from outside. The clock and **the power chip's
  offset for it** give the time the run started at, from the build machine.
- **The power chip's values** about starts and stops. As a Mac does, the model restarts unless the
  chip has been told that the machine stays off. A test run looks for the line the model prints when
  it turns off.
- **With `--iommu dart`, the Mac's PCIe host** in place of the board's and the USB controllers on it:
  two of its ports, an IOMMU in front of each, and the message interrupts they raise. Behind the first
  port, in the wireless card's place, is [a device that writes to memory](#the-pcie-device). The second
  is the card reader's, whose power the SMC's driver does not turn on. The USB tests have nothing to
  test, and a run names the ones it wants (`--tests iommu,iommuHeldMemory,useMacSmc`).
- **Otherwise a GICv2m frame** for message interrupts, whose lines are the AIC's.
- **Power domains, two pin controllers and an SPI controller**, those the laptop's SSD, keyboard,
  touchpad, USB-C port, displays and sound need.
- **A USB-C port**, without `--iommu`: the chip that runs it, the I2C controller the chip is on, and
  the port's PHY and USB controller. Made a host, that controller is the board's first, which the kernel
  does not see on the board's PCIe host, with everything a run plugs into it.
  [What is in the port](#the-usb-c-port) changes from outside.
- **With `--hardware`, the built-in display**, a panel of 3456×2234, in the virtio GPU's place: the
  coprocessor that runs it, which is running as the kernel starts, and the IOMMUs in front of the two, which
  are locked. With `--wide-panel` the devicetree says which panel it is, as a Mac's does, and it is taken
  for the Display P3 one that is. The compositor then converts on the CPU, in floating point that QEMU
  emulates, so a whole screen takes seconds. What the boot loader leaves on the screen is in memory past what the devicetree gives the
  kernel, with 10 bits a channel. [What is shown](#the-display) later comes from the driver. QEMU has no
  picture of either; a `screenshot` step of `tools/drive.py --mac` does.
- **With `--hardware`, the HDMI port**: the coprocessor that runs it, with IOMMUs of its own, the PHY it
  sends through and the crossbar between the two. `--outputs 2` has a monitor of 3840×2160 in the port,
  which [comes and goes](#the-hdmi-port) from outside. What the monitor shows cannot be seen.
- **With `--hardware`, the keyboard and touchpad** on the SPI controller, in the USB keyboard's
  place. The USB tablet and mouse stay. [What they report](#the-keyboard-and-touchpad) is sent to
  them from outside.
- **With `--hardware`, the headphone jack and the built-in microphones.** The jack has a headset in it: the
  codec says so as it starts to watch for a plug, and its microphone hears a tone of 480 Hz. The sound port,
  its oscillator and its DMA controller are behind it, with their IOMMUs. The always-on processor turns the
  three microphones on, which hear the same tone, and has a DMA controller and an IOMMU of its own. Samples
  move at 48,000 a second, by a timer that is the monitor's. What is played goes nowhere.
  The speakers' six amplifiers are on two more I2C controllers and two of the ports. They measure what a
  resistance would make of what they are sent.
- **With `--hardware`, the SSD**, in the NVMe disk's place: the controller, its coprocessor and
  mailbox, and the filter on the coprocessor's memory. The disk has blocks of 4 KB and the
  partitions of a Mac with DesktopOS installed: between Apple's, an EFI system partition, two system
  slots, the first of which the system runs from, and one for a volume. It is in memory, so nothing
  written to it outlasts the run. The suite's `useMacSsd` tries to write each of them, and installs
  the running build in the other slot.
- **With `--iommu`, an SMMUv3 with 16 KB pages alone** in front of the board's PCIe host and every
  virtio device but one. It is not a Mac's IOMMU, but what the kernel does differently for one is the
  same: its page is larger than the processor's, and it cannot translate the addresses RAM has.
- **The board's own devices**, for everything else: virtio and PCIe.

An access the Mac would refuse stops the run with `KERNEL PANIC: the Mac model stopped:`,
which says what it was and where. That covers a register the model does not have, one of
the chip's registers accessed in another size than its own or mapped as anything but
Device-nGnRnE, a PCI device's mapped as anything but Device-nGnRE, and a system register it
does not know. It covers a device used without its power domain, a domain turned off or
turned on before one it needs, SPI data sent before the pins are connected, or faster or
sooner than the keyboard takes it, and a damaged request to the keyboard. It covers an SMC
key read in another size than its own, and any written but the machine's state, the one
that turns notices on and the ones that turn on the power of the wireless card, the HDMI port and its
converter. It covers
anything of the power chip's but [the values there are to
use](../../services/devicetree/devicetree.md#the-power-chip), a change to the bits beside
one, and the machine turned off before the chip was told that it stops in order.

For the processors it covers a speed a cluster does not have, one asked for while the last is still
being changed to, and a wait without power with interrupts on.

For the SSD it covers a coprocessor stopped while awake or given memory its filter does not allow, a
command whose entry in the controller's filter does not match it or whose identifier is still in use,
a completion acknowledged before the filter was told, a shutdown with the queues in place, and any
command but those a disk needs. It covers a write anywhere but in the partitions between Apple's.

For the USB-C port it covers any of the chip's registers written but the two of its interrupts, the
PHY set up without its power or powered in another order than it takes, its pipe moved while the
controller uses it, and a register of the controller used while it is in reset, without its PHY or, for
xHCI's, before it is a host. A controller put into reset loses what it held.

For the display it covers a change to its locked IOMMUs or to what they held, a function called that the
coprocessor does not have, out of turn or with input or output of another size, and an answer that is not
what it asked for. It covers a picture that is not whole, not as its description says or not where the
display reaches, one begun before the last was, one for the panel that does not say when it was made, a
mode chosen before the panel says it is there or without the slowest rate to refresh at, and a light it
does not have.

For the HDMI port it covers an entry in a ring that is not as the coprocessor expects, a display asked for
at another PHY or twice, a question about the lanes answered wrongly, and a mode or a picture before the
crossbar is connected and the lanes have the rate they were given.

For sound it covers a port or a DMA channel that runs without its clock
or set up another way than the codec or the microphones need, the codec used before it has started or its
clock on with neither converter, and a DMA controller given more than it holds. It covers the always-on
processor started with other arguments than it takes, told something out of turn, and its DMA
controller used while the microphones are off, when it has no power.

For the speakers it covers any register of their ports used while no amplifier was ever let run, which
is so without `macspeakers=1`. It covers an amplifier used while its pin holds it off or before it has started,
told something while it is on, or turned on without its clock or with a gain, a filter or slots other than
[the protection](../../drivers/speakers/README.md) takes it to have. It covers a speaker that gets more
than a tenth of full scale before it was measured for a tenth of a second, and one that has played for a
second more since its measurements went wrong.

For PCIe it covers a clock asked for without the port's pin, a device let out of reset or asked
something sooner than PCI Express allows, one reset while it may make requests, configuration space
read where no link is up, and an access the port does not pass on. It covers a transfer by a device that may make none or that its port has no
stream for, one that reaches anything but memory, and a message to another address than the port's.

## The keyboard and touchpad

`tools/drive.py start aarch64 --mac` boots the production build with them, and its steps use them:
`type` and `key` the keyboard, and `touch` the touchpad, with one finger or several, pressed or not.
The `click` and `move` steps use the USB tablet.

A report reaches them as a line of text on the board's serial port, which `tools/drive.py` writes: a
`~`, the device's number (`01` for the keyboard, `02` for the touchpad) and the report's bytes, in
lowercase hexadecimal. Anything else that arrives is ignored. The functions at the end of
[macmodel.py](../macmodel.py) make the lines.

## The SMC

`tools/drive.py`'s `lid`, `charger` and `power_button` steps change the SMC's keys and have it say
that something happened, on the same serial port. A line for device `03` is a key's four letters and
its new value, and one for `04` is the upper half of the message to send, each value of 32 bits with
its most significant byte first. The SMC says nothing until the driver has asked for notices. The suite's `useMacSmc` reads the
battery, the sensors and the time, on the model and on a Mac alike.

## The USB-C port

`tools/drive.py`'s `usb_port` step says what is in it: a plug, one the other way up, a charger or
nothing. It sends a line for device `05`, the chip's status and what the port carries, each value of 32
bits with its most significant byte first. The devices on the port's controller are QEMU's and stay
there.

## The display

The coprocessor asks its driver most of what a Mac's does as it starts, in the same order, and uses the
memory and the registers it is given as it would: it writes to what it was allocated and reads that back
as its DMA. A picture is on the screen as soon as it is submitted, so nothing is paced by the panel. Apple's
firmware is not in it.

A line for device `06` with any byte has the model draw what is on the screen over the boot loader's picture,
in the same format, and then add one to the count in the last eight bytes of that memory.
`tools/drive.py` does this for each screenshot.

## The HDMI port

`tools/drive.py`'s `monitor` step, and the suite's `useOutputs` through `tools/run.py`, plug the monitor in
or take it out. A line for device `07` says which, with one byte. The pin the converter raises follows once
both of the SMC's switches are on. The coprocessor then asks its driver what a Mac's asks to agree on lanes,
and says what modes there are.

## The speakers

A line for device `08` with any byte has every amplifier measure silence from then on, whatever it plays.
The suite's `useMacSpeakers` asks `tools/run.py` for it with a line on the console.

## The PCIe device

It has the registers of QEMU's iommu-testdev, which
[drivers/iommutest](../../drivers/iommutest/iommutest.cpp) drives for the suite's `IOMMU` tests
([the IOMMU's documentation](../../kernel/iommu.md#testing)), and sends a message interrupt after each
transfer. It has a function level reset, which the driver does when it takes the device. Its IOMMU
goes on using a translation it has made until it is told to forget it, as a real one
may, so memory given back without telling it stays within the device's reach and fails a test.

## What it leaves out

- EL2, which the model has for itself, and so virtual machines and the kernel's own stage 2 tables
  ([guests.md](../../kernel/guests.md#aarch64)).
- What else an M1 Pro has and the board does not: its other power domains, pins, SPI and I2C
  controllers and USB-C ports, the wireless card, most of the SMC's keys, the rest of its power chip, and
  its GPU.
- How hot a speaker gets, and what an amplifier does about too much current or heat.
- The boot loader. The tree is Linux's for the machine as far as the kernel reads it,
  written by [macmodel.py](../macmodel.py).
- The caches. QEMU's processors see one memory, so a missing cache clean shows nothing.

## How it is made

| File | What it is |
|---|---|
| [macmodel.py](../macmodel.py) | Builds the monitor when a run starts, writes the devicetree, and turns the board's QEMU command into the model's |
| [monitor.S](monitor.S) | The entry, the exception vectors and the way into the kernel |
| [monitor.cpp](monitor.cpp) | Stage 2 tables without the pages of what is modeled, so that touching one arrives at EL2 and is carried out on the board's hardware |
| [power.cpp](power.cpp) | The power domains |
| [input.cpp](input.cpp) | The keyboard and touchpad, and the pins and SPI controller between them and the processor |
| [coprocessor.cpp](coprocessor.cpp) | A coprocessor as its mailbox shows it |
| [storage.cpp](storage.cpp) | The SSD |
| [smc.cpp](smc.cpp) | The SMC |
| [powerchip.cpp](powerchip.cpp) | The power chip and its bus |
| [dart.cpp](dart.cpp) | An IOMMU, as the PCIe ports' and the displays' are |
| [pcie.cpp](pcie.cpp) | The PCIe host and the device behind it |
| [display.cpp](display.cpp) | The coprocessors of the built-in display and the HDMI port's, and what is on the screen |
| [hdmi.cpp](hdmi.cpp) | What else the HDMI port has: its services, the crossbar and the monitor |
| [rings.cpp](rings.cpp) | The rings a coprocessor's services use, as the HDMI port's and the always-on processor's do |
| [sound.cpp](sound.cpp) | The headphone jack's codec, and the sound ports and their clocks |
| [speakers.cpp](speakers.cpp) | The speakers and their amplifiers |
| [alwayson.cpp](alwayson.cpp) | The always-on processor and the microphones |
| [admac.cpp](admac.cpp) | An audio DMA controller, as the sound ports and the microphones have |
| [i2c.cpp](i2c.cpp) | An I2C controller, as the USB-C port's chip, the codec and the amplifiers are on |
| [phy.cpp](phy.cpp) | The PHY of the USB-C port or the HDMI port |
| [usb.cpp](usb.cpp) | The USB-C port's chip and its USB controller |
| [processors.cpp](processors.cpp) | The clusters' speeds, and the wait without power |
| [monitor.ld](monitor.ld) | Places it in the board's own RAM, at 1 GB, which the kernel is told nothing of |

The GIC delivers to the kernel directly. What the Mac raises as a FIQ is in the GIC's group
0, and what the AIC delivers in group 1.
