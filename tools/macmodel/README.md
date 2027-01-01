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
- **A GICv2m frame** for message interrupts, whose lines are the AIC's, in place of the
  Mac's own PCIe message controller.
- **Power domains, two pin controllers and an SPI controller**, those the laptop's SSD, keyboard and
  touchpad need.
- **With `--hardware`, a panel** of 3456×2234 with 10 bits a channel, in the virtio GPU's
  place. As with the one Apple's loader leaves lit, its pixels are in memory past what the
  devicetree gives the kernel. QEMU shows no picture of it, since its displays have no such
  format; a `screenshot` step of `tools/drive.py --mac` does.
- **With `--hardware`, the keyboard and touchpad** on the SPI controller, in the USB keyboard's
  place. The USB tablet and mouse stay. [What they report](#the-keyboard-and-touchpad) is sent to
  them from outside.
- **With `--hardware`, the SSD**, in the NVMe disk's place: the controller, its coprocessor and
  mailbox, and the filter on the coprocessor's memory. The disk has blocks of 4 KB and the
  partitions of a Mac with DesktopOS installed: between Apple's, an EFI system partition, two system
  slots, the first of which the system runs from, and one for a volume. It is in memory, so nothing
  written to it outlasts the run. The suite's `useMacSsd` tries to write each of them, and installs
  the running build in the other slot.
- **With `--iommu`, an SMMUv3 with 16 KB pages alone** in front of PCIe. It is not a Mac's
  IOMMU, but what the kernel does differently for one is the same: its page is larger than
  the processor's, and it cannot translate the addresses RAM has.
- **The board's own devices**, for everything else: virtio and PCIe.

An access the Mac would refuse stops the run with `KERNEL PANIC: the Mac model stopped:`,
which says what it was and where. That covers a register the model does not have, one of
the chip's registers accessed in another size than its own or mapped as anything but
Device-nGnRnE, and a system register it does not know. It covers a device used without its power
domain, a domain turned off or turned on before one it needs, SPI data sent before the pins are
connected, or faster or sooner than the keyboard takes it, and a damaged request to the keyboard. It
covers an SMC key read in another size than its own, and any written but the machine's state and the
one that turns notices on. It covers anything of the power chip's but
[the values there are to use](../../services/devicetree/devicetree.md#the-power-chip), a change to
the bits beside one, and the machine turned off before the chip was told that it stops in order.

For the SSD it covers a coprocessor stopped while awake or given memory its filter does not allow, a
command whose entry in the controller's filter does not match it or whose identifier is still in use,
a completion acknowledged before the filter was told, a shutdown with the queues in place, and any
command but those a disk needs. It covers a write anywhere but in the partitions between Apple's.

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

## What it leaves out

- EL2, which the model has for itself, and so virtual machines.
- What else an M1 Pro has and the board does not: its other power domains, pins and SPI
  controllers, I2C, most of the SMC's keys, the rest of its power chip, display controller, GPU and
  sound.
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
| [monitor.ld](monitor.ld) | Places it in the board's own RAM, at 1 GB, which the kernel is told nothing of |

The GIC delivers to the kernel directly. What the Mac raises as a FIQ is in the GIC's group
0, and what the AIC delivers in group 1.
