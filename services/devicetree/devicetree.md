# The devicetree

A machine with no ACPI tables describes itself with a devicetree, which its boot loader passes to
the kernel. The `Devicetree` service publishes the devices in it, and gives each one's driver what
its node refers to: power domains, pins, clocks and the devices behind it. It is the counterpart
of the [ACPI service](../acpi/acpi.md), and exists on aarch64 only.

## What the kernel keeps

The kernel reads what it needs to start and run: memory, processors, the console, interrupt
controllers, timers, the watchdog, PSCI and the SMMU
([devicetree.cpp](../../kernel/machine/arm64/devicetree.cpp)). It publishes three kinds of device
([Enumeration](../../drivers/README.md#enumeration-and-matching)):

- `firmware:devicetree`, the tree where the loader left it, as a register window. The kernel first
  overwrites the seeds `/chosen` holds for its random numbers and layout with zeros. The tree's
  pages are kept from the allocator, and from the loader's reservations, whose pages no program may
  map.
- `firmware:framebuffer`, the screen the loader lit, which a panic draws on.
- `firmware:ramdisk`, for each disk the loader placed in memory.

Both sides read the tree with [devicetree.h](../../common-include/desktop/devicetree.h), which
follows `ranges`, `interrupt-parent`, `interrupts-extended`, `status` and aliases and never copies
the blob. `common/devicetree_test.cpp` and `tree_test.cpp` check it on the build machine.

## Enumeration

The service is a bus, bound to `firmware:devicetree`. It is in the boot archive because the disk
the system volume is on is behind a device it publishes. It publishes every enabled node that has a
`compatible` string and registers a processor reaches, with:

- its path as its name (`/soc/spi@39b10c000`), which the log and other nodes' references use;
- each `compatible` string as an identifier with the prefix `dt:`, in the node's order;
- its register windows, or a PCI host's configuration space and memory windows;
- its interrupts, if they go to the interrupt controller rather than to a pin.

A device's driver is bound with the first of its windows and of its own interrupts, and asks the
Device Manager for the others (`DeviceManager.region` and `interrupt`).

A device on a bus of its own kind, such as SPI, has only an address on that bus. Its parent's
`children` returns it, for the parent's driver to publish.

The service leaves out what the kernel or it has already: an IOMMU (a node with `#iommu-cells`), a
`simple-framebuffer`, and Apple's power manager (`apple,pmgr`).

It also leaves out the devices of a Mac where a wrong write can do lasting damage, and logs that it
does. No driver can bind one: the controller of the flash chip that holds the machine's serial number
and calibration (one with a `jedec,spi-nor` child), the bus of the power chips (`apple,spmi`), and
the Secure Enclave (`apple,sep`). The service itself uses the power chip's bus, for
[four values](#the-power-chip).

## The interface

Each device's `transport` is a [DevicetreeNode](devicetree.capnp), which answers for that node
alone. A driver reads the properties of its own node, and names a pin or a clock by where the node
refers to it. It gets the frequency, or the path of the pin's controller, whose driver it then opens
by that path among the `gpio` class's devices ([gpio.h](../../drivers/gpio.h)). `connected` names
the device at the other end of one of the node's `ports`, which is how a USB controller finds the
chip that runs its USB-C port. `machine` has the root node's identifiers, for a driver whose device is
wired another way in each machine, as a Mac's speakers are. A bus's driver passes a child's node on to that child's driver.

### Companions

Some parts of an Apple processor have a node of their own and serve one device alone. The service
publishes no device for them. It adds their registers, and the interrupt a driver needs, to the
device that names them. `companion` says which windows and which interrupt they became, and gives the
part's own node for its properties:

| Property | Compatible | What it is |
| --- | --- | --- |
| `mboxes` | `apple,asc-mailbox-v4` | the mailbox of the device's coprocessor, with its `recv-not-empty` interrupt |
| `apple,sart` | `apple,t6000-sart` | the filter that says which memory the SSD's coprocessor may reach |
| `phys` | `apple,t8103-atcphy` | the PHY of the USB-C port a USB controller is behind, or of the HDMI port |
| `mux-controls` | `apple,t6000-display-crossbar` | what connects the HDMI port's PHY to a display |
| `dmas` | `apple,admac` | the DMA controller of the sound ports or the microphones, with the one of its interrupts that is connected. A child may name it too |
| `clocks` | `apple,nco` | the oscillators the sound ports make their clocks of |
| `apple,bw-scratch` | any | the registers in which a display's coprocessor says how much of memory's bandwidth it needs |

### Memory set aside for a device

A node may name memory the boot loader set aside (`memory-region`, `memory-region-names`). That of a
Mac's GPU is for its driver as well as its firmware: the tables they share, and what the loader worked
out for them. The service adds it to the GPU's registers, after its companions', and `memory` says which
window a name became. The driver maps it as memory (`drivers::memory` in
[registers.h](../../drivers/registers/registers.h)). What any other device names is its firmware's alone,
and the kernel keeps it from every driver.

### Power domains

On Apple's processors every device is in a power domain, a register of the power manager, and most
domains need others. A processor that reads the registers of a device without power stops, so a
driver calls `powerOn` before it touches its device. The service turns on the domains the node, its
companions and the IOMMUs in front of them name, those each needs before it, and replies once all are
on. It writes nothing to a domain that is already on. One that runs on a clock from outside it
(`apple,externally-clocked`), as a sound port's does, is on as far as it can be before that clock runs,
which is enough.

Nothing turns a domain off. The boot loader leaves on those it used, and a domain may have users no
driver here knows of.

The same registers reset a device. `reset` resets what is behind the domains a node's `resets` names,
which have to be on, and leaves them on.

### The power chip

A Mac's power chip keeps some values while the machine is off, and the nodes that need one name it
(`nvmem-cells`). Most of what the chip holds sets the machine's voltages. `chipValue` and
`setChipValue` therefore answer only for those below, on the chip an M1 Pro has
(`apple,maverick-pmic`), and set each only to what is listed. [powerchip.cpp](powerchip.cpp) has the
list and checks it before anything is sent, whatever the node names.

| Name | Where | Set to | What it is |
| --- | --- | --- | --- |
| `boot_stage` | `0x6001` | 0 | how far the last start got, which is 0 after a stop in order |
| `boot_error_count` | `0x6002`, bits 0 to 3 | 0 | how many starts failed |
| `panic_count` | `0x6002`, bits 4 to 7 | 0 | how many panicked |
| `shutdown_flag` | `0x600f`, bit 3 | 0 or 1 | whether the machine stays off once it stops |
| `rtc_offset` | `0x1411`, 6 bytes | nothing | what to add to the SMC's clock for the time, which macOS sets |

A value that already is what it is to be is not written. For one that shares its byte, the byte is read
first and its other bits are written back as they were. Each write is read back.
[AppleSmc](../../drivers/README.md#a-macs-smc) is what uses them.
