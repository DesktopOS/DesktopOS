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
- its first interrupt, if that goes to the interrupt controller rather than to a pin.

A device on a bus of its own kind, such as SPI, has only an address on that bus. Its parent's
`children` returns it, for the parent's driver to publish.

The service leaves out what the kernel or it has already: an IOMMU (a node with `#iommu-cells`), a
`simple-framebuffer`, and Apple's power manager (`apple,pmgr`).

It also leaves out the devices of a Mac where a wrong write can do lasting damage, and logs that it
does. No driver can bind one: the controller of the flash chip that holds the machine's serial number
and calibration (one with a `jedec,spi-nor` child), the bus of the power chips (`apple,spmi`), and
the Secure Enclave (`apple,sep`).

## The interface

Each device's `transport` is a [DevicetreeNode](devicetree.capnp), which answers for that node
alone. A driver reads the properties of its own node, and names a pin or a clock by where the node
refers to it. It gets the frequency, or the path of the pin's controller, whose driver it then opens
by that path among the `gpio` class's devices ([gpio.h](../../drivers/gpio.h)). A bus's driver
passes a child's node on to that child's driver.

### Power domains

On Apple's processors every device is in a power domain, a register of the power manager, and most
domains need others. A processor that reads the registers of a device without power stops, so a
driver calls `powerOn` before it touches its device. The service turns on the domains the node
names, those each needs before it, and replies once all are on. It writes nothing to a domain that
is already on.

Nothing turns a domain off. The boot loader leaves on those it used, and a domain may have users no
driver here knows of.
