# What a driver is here

A driver is a process. It is started because a device matched it, it is handed that device's
registers, its interrupt and a block of memory the device can reach, and it can touch nothing else.
It holds no privilege: everything it can do, it can do because something gave it a handle.

That is the whole of the model. The rest of this file is what each of those words means, what is
already in the tree to build it on, and what has to be written.

This is the document the original driver implementation phases were written against. Both machines
now drive virtio and PCI devices, and the live device model also supports xHCI, USB hubs and USB mass
storage. The kernel enumerates each machine and hands user space one table; device memory, DMA memory
and interrupt lines are behind System rights a manifest grants; the Device Manager matches devices
to drivers and hands each one over; and bus drivers publish and withdraw devices discovered after
boot.

## The shape

```
  kernel   ACPICA ─┐
                   ├──► device table ──► pageset ──┐
           FDT    ─┘                               │
                                                   ▼
  Loader ──System handle (manifest-gated)─►  Device Manager ──ServiceRegistry::open──┐
          physical / contiguous memory              │                                │
                                                    │ DriverProvider.bind            ▼
                                                    │  (pageset, interrupt,      VirtioBlock
                                                    │   dma pool)                     │
                                                    │◄────── DeviceProvider ──────────┘
                                                    │
  any program ──ServiceRegistry::open("devices")──► DeviceRegistry.open("block/0") ──► Block
```

Four processes and one kernel table. The Loader already exists and already does most of what is
asked of it here; the Device Manager and the drivers are new; the device table is the one new thing
the kernel produces.

## Why the kernel still enumerates

The kernel keeps ACPICA and the devicetree walker and hands user space a **normalized device
table**, rather than handing out the RSDP and the DTB and letting user space parse them.

ACPICA is the reason. It is already in the kernel, already initialized to
`ACPI_FULL_INITIALIZATION` with the AML interpreter running, and the kernel needs it for interrupt
routing whatever user space does. A second copy in ring three would be two interpreters over one
namespace, which is two answers to what the hardware is.

So the split is drawn one level up: the kernel owns *"what is on this board"* and user space owns
*"what to do about it"*. User space never sees an ACPI object or an FDT node. It sees devices, and
a device from a devicetree and a device from an ACPI namespace are the same kind of thing.

The cost is honest and worth writing down: adding a firmware description format means changing the
kernel. There is no third format in sight for the machines this runs on, and the day there is, the
device table is the interface it has to produce rather than a shape to be rethought.

## The device table

One flat, versioned, self-describing blob, written once during boot into a `PhysicalPageset`, and
handed to any process that asks by a syscall that mirrors `pagesetBootArchive` exactly:

```cpp
SystemCall SystemCallError pagesetDeviceTable(PagesetHandle *pageset, size_t *size);
```

Read-only, no allocation, one pageset for every caller. `kernel/runtime/boot_archive.cpp` is the
template, down to the global it is kept in.

    Header    magic "DTOPDEVS", version, headerSize, nodeSize,
              nodeCount, registerOffset, interruptOffset, stringsOffset, tableSize
    Node      parent, name, identifiers, status,
              registerCount / registerFirst, interruptCount / interruptFirst
    Register  { uint64 address; uint64 size; }
    Interrupt { uint32 number; uint32 flags; }      // trigger, polarity
    Strings   NUL-terminated

`headerSize` and `nodeSize` are stored rather than assumed, the way the boot archive stores them, so
a field can be appended without breaking a reader that steps through the array. A node's
`identifiers` is one offset into the string block naming a NUL-separated, double-NUL-terminated
list.

### Identifiers are namespaced strings

    dt:virtio,mmio          a devicetree compatible string
    acpi:PNP0501            an ACPI _HID or _CID
    pci:1af4:1001           a PCI vendor and device
    pci-class:01:80:00      a PCI class, subclass and interface

The prefix is not decoration. It is what makes it impossible for a devicetree string and an ACPI
identifier to collide, and what lets one manifest name devices on both machines without the reader
having to know which machine it is on.

### A device orders its own identifiers, and the first claim wins

Matching needs no scoring rule, no priority field and no tie-break, because the ordering is already
known where the device is described. A devicetree `compatible` property is ordered most-specific
first by the binding that defines it. ACPI `_HID` is more specific than any `_CID`. The enumerator
preserves that order, and the rule is one line:

> Walk a device's identifiers in order. The first identifier that any driver manifest claims
> selects that driver.

A manifest that claims `pci:1af4:1001` beats one that claims `pci-class:01:80:00` for the same
device without either of them saying so, because the device listed the specific one first.

### What each enumerator has to do

**x86-64.** A namespace walk with `AcpiGetDevices`, `AcpiGetObjectInfo` for `_HID`/`_CID`/`_UID`, and
`AcpiWalkResources` for `_CRS`. All of it is already compiled into the kernel and one call away --
`external/meson.build` builds `nsxfeval.c`, `nsxfname.c` and the whole `rsxface.c` resource decoder
set. Nothing but the MADT has ever been read.

One thing to fix first: `AcpiOsPrintf` in `kernel/machine/pc/acpi_os.cpp` is a stub that consumes its
arguments and prints nothing. A namespace walk that misbehaves debugs blind until that is a real
implementation.

**aarch64.** `kernel/machine/qemuarm64/devicetree.cpp` is a hand-written 500-line walker, and it
needs real extension rather than a new caller. What is there is a generic `walk(fdt, enter, visit,
leave)` over the token stream with `readCells()` honouring `#address-cells` and `#size-cells` -- and
that part is right and stays. What is missing is everything above it: the walk only ever inspects
depths 1, 2 and 3, there is no path lookup, no phandle resolution, no `ranges` translation and no
generic property read.

Extending it rather than vendoring libfdt, because the part that would be gained is the part that
already works. What has to be added is depth-general cell inheritance, `compatible` as a list,
`reg`, `interrupts` and `status` -- and `status` matters: a node that says `disabled` is not a
device and must not reach the table.

## System authority: privileged operations as handle rights

`pagesetCreatePhysical` is the whole of what stands between a program and every byte of physical
memory. It, `pagesetCreateContiguous` and `pagesetCreateScatter` take a `SystemHandle`, and each
requires its own right:

```cpp
pagesetCreatePhysical(SystemHandle system, ...);   // kCreatePhysicalPageset
pagesetCreateContiguous(SystemHandle system, ...); // kCreateContiguousPageset
pagesetCreateScatter(SystemHandle system, ...);    // kCreateScatterPageset
```

The kernel creates one all-rights System handle for the initial Loader. A service manifest can name
a subset under `system`; when that service starts, the Loader duplicates its root handle with only
those operation rights plus `kTransfer` and puts it on the process's initial stack as `kAuxSystem`.
It deliberately omits `kDuplicate`: the grant may move between processes, but there can be only one
live copy outside the Loader and a recipient cannot attenuate it into an authority graph the Loader
can no longer audit.

This is a capability rather than an identity or a privileged-process bit. The syscall checks the
authority presented at the point of use, ordinary handle transfer is delegation, and the manifest
is the complete answer to which initially launched programs receive which powers.

`interruptCreate` is the third, behind `kCreateInterrupt` and the manifest name `interrupts`.
`TestService` is granted contiguous memory and interrupts and not physical memory, which is what
demonstrates both directions at once: it takes a line and acknowledges it, and is refused a physical
pageset and refused the right to duplicate its own authority.

Syscall filtering remains useful as optional attack-surface reduction, but not as the authority
model. A filter can say that a process may enter a call, but it cannot identify which authority is
being exercised, be delegated as an object, or express the existing duplicate/transfer rules. It
also makes permission ambient process state. Adding a filter later can make an already confined
program unable to call more things; it must not make an otherwise unauthorized call succeed.

## A bus is a device whose children only it can see

Everything above describes devices the kernel found. A PCI function is not one of them: configuration
space is reachable only through a memory window, a program cannot touch the I/O ports that are the
other way to it, and the kernel does not enumerate PCI. So a function nobody publishes is a function
no driver can ever be given.

`DeviceManager.publish` is the one thing a driver says to the manager rather than the other way
round. What it publishes joins the same work list the kernel's own devices are on and is matched
against the same manifests by the same rule, so a driver cannot tell whether the device it was
handed came out of firmware or off a bus. A bus behind a bus needs nothing new, because its children
land on that same list.

It is authority, so it is declared: a manifest saying `"bus": true` is what makes the manager hand
that driver a channel to say anything on. What a bus publishes decides which physical addresses get
minted into a pageset for somebody else, which is not something a driver comes to hold by being a
driver.

**One rule made this one driver work on both machines.** A PCI host bridge's first register window
is its configuration space. The virt board's devicetree already says that -- `pcie@10000000`'s `reg`
*is* the ECAM window -- so the kernel's ACPI enumerator puts the MCFG window in front of what `_CRS`
gave, and `PciBus` maps `registers[0]` and is looking at configuration space on either machine.

That also forced the PC target from QEMU's default i440FX to **q35**. i440FX publishes no MCFG at
all: its configuration space is only at the CF8/CFC I/O ports, and a program cannot reach a port by
two independent mechanisms. A PC whose PCI cannot be enumerated from ring three is not a PC this
system can drive.

## The Device Manager

A service like any other. It is given a narrowed System handle, it reads the device table, it reads
the manifests out of the boot archive, and it does three things.

**It matches.** For each device, walk its identifiers in order; for each identifier, find the
manifest that claims it.

**It mints.** For a match, use the System handle to make a pageset for that device's first register
window, its interrupt, and a block of contiguous memory for the device to read and write. Three
handles.

**It binds.** Open the driver's service name, and hand the three handles over.

Two things that only became clear in the writing. A pageset begins on a page and a device does not
have to: the virt board packs eight virtio-mmio transports into one page, so seven of every eight
begin part way through one. `bind` therefore carries a `registerOffset` beside the pageset, and a
driver that maps the pageset and ignores it is a driver reading its neighbour's registers. And the
manager binds before it answers its first caller -- the Loader is inside the `open("devices")` that
started it and is waiting on the `connect` reply, so holding that reply until enumeration is done is
what makes the first `list` see a finished machine rather than one halfway through.

Starting a driver needs no new mechanism at all. **A driver is a service**, so
`ServiceRegistry::open("driver.virtio-block")` demand-starts the program if it is not running and
comes back with a channel -- and demand start, per-caller identity, session tracking and reaping all
come for free from what the Loader does today for `TestService`.

```capnp
interface DriverProvider {
  # kNotFound declines: this driver does not serve this device. The manager goes on to the next
  # driver that claims one of the device's identifiers.
  bind @0 (device     :Device,
           registers  :UInt32 $Rpc.handle(pageset),
           interrupt  :UInt32 $Rpc.handle(interrupt),
           dma        :UInt32 $Rpc.handle(pageset),
           manager    :UInt32 $Rpc.handle(channel),
           transport  :UInt32 $Rpc.handle(channel))
       -> (provider :UInt32 $Rpc.handle(channel));
}
```

### A bind may be declined, and that is load-bearing

The QEMU `virt` board publishes **thirty-two** virtio-mmio slots and every one of them carries the
same `compatible` string. Most are empty. Which device is in a slot is not in the devicetree at all
-- it is in the transport's `DeviceID` register, which is to say it can only be learned by mapping
the device and reading it.

So `bind` returns `kNotFound` to mean *this is not mine*, and the manager tries the next driver. The
virtio drivers each claim `dt:virtio,mmio`, each read `DeviceID`, and each decline what is not
theirs.

That one decision is what keeps a bus abstraction out of the early phases. It does not scale to PCI
-- mapping every PCI function into every PCI driver in turn is not a thing to do -- which is why the
PCI phase adds `publish` rather than more declining. See below.

### The directory of devices

The channel `bind` returns speaks `DeviceProvider { connect(client) }` -- the same shape as the
Loader's `Provider`, for the same reason: a channel is point to point and has no third party, so a
driver does not listen, it is told, and what it is told carries the new caller's end.

What everything else in the system talks to:

```capnp
interface DeviceRegistry {
  list @0 (class :Text) -> (devices :List(Text));
  open @1 (name  :Text) -> (device  :UInt32 $Rpc.handle(channel));
  watch @3 (class :Text, generation :UInt64)
      -> (generation :UInt64, devices :List(Text));
}
```

The Device Manager declares itself as the service `devices`, so every program reaches it through the
one channel it was created holding and nothing needs a new bootstrap field. Device names are flat,
like every other name in this system: `block/0`, `entropy/0`, `net/0`.

## Interrupts

A new kernel object, waitable through machinery that already exists, so that a driver awaiting an
interrupt writes the same `co_await` it uses for a channel or a timer.

```cpp
SystemCall SystemCallError interruptCreate(uint32_t number, long flags, InterruptHandle *interrupt);
SystemCall SystemCallError interruptAck(InterruptHandle interrupt);
```

`ObjectType::kInterrupt`, `InterruptRights { kAck }` on top of the common three. It **counts**, like
a semaphore and like a channel's queued messages, rather than latching: a driver that drains its
device gets one packet for however many arrived, and `objectWaitAsync` re-offers it while the count
is not zero. `Timer` is the working template for the whole object -- hardware interrupt, `Dpc`,
`Object::signal()`, port observer -- and `processTimers` in `kernel/arch/x86_64/time.cpp` is the
code to copy.

The life of one interrupt:

    device raises  ─►  ISR: mask the line, queue a Dpc, return true
                            │
                            ▼
                       Dpc at kDispatch: signal(1)
                            │
                            ▼
                       observer fires  ─►  packet on the driver's port
                            │
                            ▼
                       driver services the device, then interruptAck
                            │
                            ▼
                       unmask

Three things this has to get right. Each of them is something the tree already tells us, and each of
them is a hang rather than a wrong answer if it is got wrong.

**The ISR cannot signal.** Device interrupts run at Irql 3. `Object::lock_` and `Port::packetsLock_`
are `kDispatch` spinlocks, which is Irql 2. Signalling from the ISR is taking a lower-level lock at a
higher level, which is the deadlock the whole Irql scheme exists to prevent. The ISR masks and
queues a `Dpc`; the DPC signals.

**End-of-interrupt is already written unconditionally, by the stub, after the handler returns** --
`kernel.S` on x86-64, `dispatchInterrupt` on aarch64, and in both cases for unhandled interrupts
too. That is survivable *only because the ISR masked the line first*. EOI on a masked line does not
re-fire. Without the mask, a level-triggered device handed to a process that has not yet quiesced it
re-raises immediately and forever, and the machine is gone. This is the single most dangerous thing
in the design.

**Nothing can currently be uninstalled.** `installInterruptHandler` has no inverse on either
architecture -- the handler goes on an intrusive list and stays -- and `AcpiOsRemoveInterruptHandler`
throws `NotImplementedException`. Closing an interrupt handle has to remove the ISR, or a driver
that exits leaves a handler pointing into a dead process. `removeInterruptHandler` is part of this
work, not a later tidy-up.

Masking itself is `GICD_ICENABLER` / `GICD_ISENABLER` on aarch64, and the mask bit in the IOAPIC
redirection entry on x86-64, where `writeIoApicIrq` already writes those entries.

**There are two acknowledgements and their order matters.** The kernel object's `acknowledge` lifts
the mask, and the device's own interrupt-status register is what stops it asserting the line. A
driver that acknowledges the object first unmasks a line the device is still holding up, and the
interrupt arrives again immediately. So a handler quiets the device, then the object -- see
`EntropyService::read`, which is the shape every driver's wait loop takes.

**A fifth, found when a PC first delivered one: a lock's level is the level its handler runs at.**
`InterruptProtection::raise` panics rather than lowering, so a lock built at dispatch level and
taken by a handler running above it is a panic on the first interrupt that line ever carries. The
GIC port had always built its per-line lock at the level `enableInterrupt` was given; the x86-64
port built all sixteen at startup, at dispatch level, and had never delivered a device interrupt to
find out -- the timer is its own vector with its own handler, so `isrDispatch` had never run at all.
It now builds the lock in `configureInterrupt` from the vector's own upper nibble, which is what the
task priority register holds while that vector is being serviced.

**A fourth, found while building it: nothing reachable from interrupt context may belong to the
object.** The obvious shape -- handler and deferred call take the `Interrupt *` as their context --
has a hole at teardown that no amount of ordering closes. Mask, then remove the handler, and the
removal waits for a handler already running because it takes the lock the dispatcher holds while it
calls them; but that handler has by then already touched an object whose count reached zero, and
taking a reference to keep it alive resurrects an object that is being destroyed.

So the arrival count and the deferred call are static arrays indexed by line number, and both the
handler and the deferred call are given the number rather than the object. They outlive every object
that ever holds that line, and the deferred call finds the object again through a registry it reads
under the same lock the destructor takes: either it sees the object, in which case the destructor is
waiting on that lock and the object is alive, or it sees nothing and there is nothing to do.

The deferred calls are made on first use and never freed. There are at most as many as the machine
has lines, which is a bounded cost worth paying to have nothing in interrupt context whose lifetime
is anybody's to get wrong.

### Messages, and why they need no mask

A PCI function does not have a wire. It raises its interrupt by writing a value to an address, and
`interruptCreateMessage` is what hands out a line for one: there is no number to ask for, because a
message line has no identity until one is given out -- the vector *is* the identity. What comes back
is the address and the data the driver programs into the device, which only the driver can do: those
registers are the device's, and a kernel that wrote them would have to know what kind of device it
was.

Masking a message line is a no-op, and loses nothing. Masking exists because a level triggered
device holds its wire up until somebody quiets it, so an unmasked line would be raised again the
instant end-of-interrupt is written. A message is not a wire being held up -- it is one write the
device made, and it will make another when it has something else to say. The count the interrupt
object keeps is what stops the second message being lost while the driver works on the first.

On aarch64, message interrupts go through the GICv3 interrupt translation service. The QEMU virt
machine describes its `arm,gic-v3-its` and the PCI host bridge's `msi-map` in the devicetree. The
kernel allocates one ITS device and interrupt translation table per PCI requester, maps thirty-two
logical message lines to LPIs beginning at 8192, and presents the same address/data result that the
x86-64 implementation does. PCI and device drivers do not contain ITS-specific code.

### What x86-64 needed before it could carry a real device

It had `IsrList[16]`, sixteen hand-written stubs in `kernel.S`, vectors `0x30`-`0x3f`, no vector
allocator, no MSI, and the IOAPIC destination hardcoded to the boot processor. That is enough for the
legacy lines and nothing else. It now has forty-eight: the sixteen wired ones, and thirty-two at
`0x40`-`0x5f` for messages. Growing it is adding stubs there, declarations in `<arch/exception.h>`
and gates in `init.cpp`, in step.

## Memory

### Registers

`PhysicalPageset` already exists and its header already says what it is for -- *"the boot archive,
and one day a device's registers"*. `MemoryCache` already has `kStrongUncacheable`, `kUncacheable`
and `kWriteCombining`, `VmarMapRequest` already carries the attribute, and both architectures already
encode it into the leaf entry: PAT on x86-64 with the MSR programmed at boot, MAIR on aarch64 where
`kStrongUncacheable` becomes Device-nGnRnE outer-shareable, which is exactly what a virtio-mmio
register window wants.

The whole thing was blocked by one line in `kernel/syscall/vmar.cpp`, which permitted write-back and
nothing else, and whose own comment said where the fix went:

> The other attributes belong to a pageset over memory that is not RAM, which is where they will mean
> something the direct map does not contradict.

That is the rule, and the thing to be careful about is what "not RAM" attaches to. It is **not** the
kind of pageset. The boot archive and the device table are both `PhysicalPageset`s and both are RAM,
so both are refused a cache attribute exactly as a pageset a program allocated for itself is. What
matters is whether the kernel's direct map -- which is write-back, and which is how the kernel reads
user memory -- also reaches those pages, because two views of one page with two cache types is
architecturally undefined on both ports.

So `Pageset` gains `directMapped()`, named for the reason it exists rather than for the memory it
describes. `PhysicalPageset` answers it once at construction, from `isPhysicalMemory` at both ends of
its range, treating a range with RAM anywhere in it as reached -- which refuses more than it strictly
has to rather than allowing a second view of a page the kernel is already looking at.

The same predicate settles a second thing. `kernel/memory/vmar.cpp` notes that a copy-on-write
mapping over a pageset would `memcpy` through the direct map, which is meaningless for memory that
is not RAM, and that this was unreachable before System authority could be delegated. `Vmar::alloc`
now refuses to build a copy-on-write span over a pageset that is not direct mapped, which is what
keeps both addresses in that `memcpy` meaningful whatever else changes.

**On verifying this.** Only a process with `kCreatePhysicalPageset` can mint a pageset over memory
that is not RAM. `apps/test` has no System handle and checks the refusal; the manifest integration
test gives TestService only contiguous-memory and proves physical creation and duplication are
still refused. `ContiguousPageset` and `directMapped()` are checked in
`kernel/memory/pageset_test.cpp` beside the allocator's own self tests. The first real uncached
mapping of a real device happens in Phase 5, when a driver reads the magic value out of a
virtio-mmio transport, and that is the end-to-end proof.

### Two buses, one driver

`virtio::Transport` is an interface with two implementations. A virtio device is the same device
over either bus -- the same features to agree on, the same status to walk through, the same queues
in the same layout -- so what differs is only where the registers are, and that is all the interface
hides. Neither driver asks which bus it is on except once, at bind, to decide which transport to
build.

A PCI function's registers are not where `bind` pointed. Its first window is configuration space,
and everything else about it has to be read out of there: a chain of capabilities says which base
address register each virtio structure is in and where. So the driver maps configuration space,
probes, asks the Device Manager for each register the capabilities named, and only then attaches --
which is why `region` exists, and why the bus driver publishes a window per base address register
including the empty ones, so that a register's number is its index.

**Three things a PCI driver must do that nothing else here had to.**

*Turn the function on.* Firmware decodes and assigns addresses, but it only enables what it used
itself, so a device nothing booted from has its memory windows closed and may not write to memory at
all. Bus mastering is not only about the queues: **a message signalled interrupt is a memory write**,
so a function without it cannot raise one however carefully its MSI-X table is programmed. It falls
back to asserting a pin, which on a machine that routes none is an interrupt that never arrives.
That was the last bug in this phase and it presented as a device that completed every request and
never once interrupted.

*Program MSI-X after the reset, not before.* A virtio device reset clears the MSI-X capability --
the enable bit and every table entry with it -- so a function programmed before `begin()` quietly
falls back to a pin as well.

*Ask for the vector rather than allocating one.* The manager holds the authority to allocate one and
the driver holds the registers to program with it, and neither can do the other's half. That is what
`DeviceManager.messageInterrupt` is.

### The transport a driver actually talks to

`library/virtio` implements the **modern** MMIO transport, which is virtio 1.x with the `Version`
register reading 2. Not the legacy one, which is a different register interface: one page-frame
number where this has three ring addresses, a guest page size to write, and a queue whose three
rings must be laid out contiguously with a device-chosen alignment between them.

QEMU's `virtio-mmio` defaults `force-legacy` **on**, so the run target passes
`-global virtio-mmio.force-legacy=false`. Carrying both transports would be two things to keep right
for no gain on a machine whose command line is ours to write, and `Transport::attach` refuses a
version it does not implement by name rather than misreading registers.

The transport and the queue are compiled into the driver rather than built as a shared object, the
way the Loader keeps its ELF work in files of its own. There is one virtio driver; when there are
three, a shared object in the boot archive is the question to ask.

### A transfer goes through the pool, not into the caller's memory

A block read is asked for into a pageset the caller supplies, and the device never sees it. A device
reads and writes by physical address with nothing to translate one, and an ordinary pageset is pages
gathered one at a time from wherever the allocator had them -- neither contiguous nor knowable from
the driver. So the driver maps the caller's pageset for the length of one call and copies through
the pool the Device Manager minted, which is the memory that *is* contiguous and whose address it
was told.

That is also what bounds a transfer: one request moves as much as the pool's payload area holds, and
`transferred` says how much moved so a caller knows where to ask from next.

**The buffer handle moves**, as every handle in this system does, so a caller that will read again
duplicates first and pays a system call for it. The shape that avoids this is a buffer registered
once and named by later calls; it is what to add when something does enough block IO for it to
matter, and nothing does yet.

### DMA

`pagesetCreateContiguous`, over `allocatePages(order, zeroed, limit)`, wraps one allocator block in
a pageset that knows its physical base and frees itself when the last handle closes.
`pagesetCreateScatter` instead allocates and zeroes one page at a time, sorts the frames into
physical order, and returns both one pageset and one address per page. Both require rights separate
from `pagesetCreatePhysical`, because saying where memory is is the other half of pointing a device
at it. The Device Manager reaches the contiguous form directly with its manifest-granted System
handle; a driver whose protocol accepts a scatter list may be granted the scattered form instead.

A driver's numeric `dma` manifest field selects its pool. An absent field keeps the original
256 KiB default, zero allocates no pool, and a nonzero value must be a page-sized power of two no
larger than 4 MiB. xHCI uses 4 MiB for rings, contexts and bounce buffers; USB-storage uses zero
because only the controller submits physical addresses.

The kernel side is better prepared than it looks. `order` gives 2^order pages contiguous and aligned
to their own size, up to 4 MB. `limit` already exists for *"a device that cannot address all of
memory"*, the regions are already pre-cut at exactly 4 GB so the bound is a choice of region rather
than a search, and the allocator already walks regions highest-first so that low memory stays
available for the requests that can only come from there.

What it does not have: arbitrary alignment, boundary constraints of the "must not cross 64 KB" kind,
and anything above 4 MB. Say so before a driver needs one of them.

**The Device Manager mints one pool per device at bind time and the driver suballocates it.** That is
what keeps the fast path free of round trips while keeping the driver holding no minting right,
which was the point. A driver that needs to grow its pool asks over its device channel; that is a
method to add when something needs it, not before.

### The invariant that will change

**There is no IOMMU and no SMMU anywhere in this system.** Not a line, on either architecture. So a
physical address is a bus address, and a driver programming a physical address into a device is
programming the real one.

That is written down here because it is the assumption that breaks when device isolation arrives,
and everything that assumes it should be findable on that day: `pagesetCreateContiguous` reporting
a physical address at all, the driver writing it into a descriptor, and the absence of any
per-device address space to translate it through.

## The manifest

One file per program, in one directory, and it is the whole of what that program may do.

```json
{
  "program": "VirtioBlock",
  "services": ["driver.virtio-block"],
  "devices":  ["dt:virtio,mmio", "pci:1af4:1001", "pci:1af4:1042"],
  "class":    "block"
}
```

and, for the one program that gets hardware:

```json
{
  "program":  "DeviceManager",
  "services": ["devices"],
  "system":   ["physical-memory", "contiguous-memory"]
}
```

Two programs read these and each cares about different keys: the Loader reads `program`, `services`
and `system`; the Device Manager reads `program`, `devices` and `class`. **Both must accept the
full set.** The Loader rejects an unknown key by name today, deliberately -- `services/loader/
manifest.h` says a misspelled attribute quietly ignored is a service running with a default nobody
chose -- and that rule is worth more than the small cost of teaching both readers every key.

`manifest.h` also already says this is where this was always going to go:

> so that permissions and whatever else a service needs said about it have somewhere to be said that
> is not code.

Drivers live in `drivers/` in the source tree, and are packed into `/Desktop/Services` with their
manifests in `/Desktop/Manifests/Packages` like any other service. There is no third archive
directory and no change to how the Loader resolves a program name, because a driver is not a
different kind of program -- it is a service that declared some devices.

## Class interfaces

A device class is a Cap'n Proto interface. A driver that binds a device publishes it under a class,
and everything that uses devices talks to the class rather than to the driver.

```capnp
interface Entropy {
  read @0 (count :UInt32) -> (data :Data);
}

interface Block {
  info  @0 () -> (blockSize :UInt32, blockCount :UInt64, readOnly :Bool);
  read  @1 (block :UInt64, count :UInt32,
            buffer :UInt32 $Rpc.handle(pageset), offset :UInt64) -> ();
  write @2 (block :UInt64, count :UInt32,
            buffer :UInt32 $Rpc.handle(pageset), offset :UInt64) -> ();
}
```

Small payloads travel in the message; bulk travels through a pageset the caller supplies and the
driver maps. A block read does not copy through the RPC layer.

One interface per channel is not a style choice -- `base::rpc::Server` is constructed with one
`interfaceId` and refuses a message that names another at the door. So a device is a channel
speaking its class, and a driver serving three devices of two classes is three servers.

## What the envelope constrains

Worth knowing before designing an interface, because it is not obvious from the schema language.

A `$handle` field is a `UInt32` in the payload carrying nothing but a present-or-absent marker; the
handle itself travels in the channel's handle array beside the message, and the generator emits a
struct of **named, typed fields** to put them there and take them back. Handles are therefore
positional against named fields, and **a list of handles is not expressible**.

So a method carries a fixed number of handles. A device with several register windows is
`bind` taking the first and a `region(index)` method supplying the rest -- a method called
repeatedly, not a list. Design around it rather than into it.

Two other things the transport already settles, so nothing here re-invents them:

- **The channel is the identity.** The kernel attests which channel a message arrived on and nothing
  else about who sent it. There is no peer credential to ask for. One channel per caller is what
  having callers you can tell apart consists of, which is why `Provider::connect` and
  `DeviceProvider::connect` both hand over a fresh end rather than sharing one.
- **A handle arrives with its kind and its rights.** `HandleInfo` carries both, the generated
  `take()` checks the kind, and `ok()` on a response already means every handle was what the schema
  said it would be. There is no way to forget to check.

## Live devices and USB

`DeviceManager.publish` returns a monotonic `UInt64` identity. Only the bus channel that published
that identity may remove it. Published children may carry a transport channel and a PCI requester
ID; the manager forwards the transport to the selected driver and uses the requester when allocating
a message interrupt. A disappearing device is detached before it is withdrawn: new opens stop,
outstanding driver work is cancelled, crossed RPCs finish against tombstoned state, and then the
public name disappears. Class names such as `block/N` are never reused during a boot.

`DeviceRegistry.watch(class, generation)` is a lossless membership watch. Generation zero returns
the current snapshot immediately. A current generation waits for a change and returns a complete
new snapshot, so consumers do not need an event queue and cannot miss an intermediate notification.
`list` and `open` retain their original behavior.

### xHCI

`Xhci` is the only USB host-controller driver. It claims PCI class `0c:03:30` and the standard
platform-xHCI devicetree compatibles. PCI attachment maps the function and BARs, enables memory and
bus mastering, and asks the shared PCI helper to program one MSI-X vector with MSI fallback.
Platform attachment uses the firmware-provided MMIO window and wired interrupt. UHCI, OHCI and EHCI
remain unclaimed.

The only firmware handoff implemented is the standardized xHCI extended capability. If firmware
asserts ownership, the driver requests OS ownership, waits for a bounded interval, and clears the
xHCI-defined SMI enables after the transfer. It refuses a controller whose firmware does not release
ownership. There is no chipset-specific BIOS handoff, port-routing or legacy-controller support.

The controller core uses 4 KiB pages, up to 32 slots, one interrupter, 32- or 64-byte contexts, and
cycle-correct command, event and transfer rings. Rings and contexts are page aligned and ring
segments do not cross 64 KiB boundaries. Control, bulk and interrupt transfers support short packets,
stalls, endpoint reset, timeouts and disconnect cancellation. Isochronous transfers are rejected.
Every transfer copies through the controller's own DMA pool; class drivers cannot submit arbitrary
physical addresses.

The host selects the first usable configuration and alternate setting zero, configures endpoints,
and publishes each non-hub interface with its interface and device identities. Hub handling remains
inside the host driver. USB 2 and SuperSpeed hub descriptors, port power, interrupt status endpoints,
transaction-translator fields and nested route strings are supported through xHCI's five-tier limit.
Root and hub disconnects recursively cancel transfers, disable slots, close transports and withdraw
all published interfaces. `enumerated()` reports only completion of the initial scan; port-change
service continues afterward.

### USB mass storage

`UsbStorage` is a separate class driver for `usb-class:08:06:50`: SCSI transparent commands over
Bulk-Only Transport. It requires bulk-IN and bulk-OUT endpoints, implements the GET_MAX_LUN stall
fallback, and publishes LUN 0 through the existing `Block` protocol. CBW/CSW signatures, tags,
residue and status are checked, with endpoint-stall and BOT-reset recovery.

The supported command set is INQUIRY, TEST UNIT READY, REQUEST SENSE, READ CAPACITY(10/16), MODE
SENSE write-protect detection, READ/WRITE(10/16), SYNCHRONIZE CACHE. Requests are serialized,
bounds checked and split into at most 64 KiB transfers. Removal fails active and queued work with
`kCanceled`. UAS, CBI, multiple published LUNs, optical media, isochronous transfers and USB power
management are outside this implementation.

Both xHCI and USB-storage are in the boot archive. QEMU uses `qemu-xhci` with MSI-X, and the headless
test runner attaches a partitioned USB disk at boot, removes it, inserts it behind an external hub,
removes it again and reinserts it. The test verifies publication through `/Volumes`, file I/O and
flush, cancellation of old handles, revocation of pager mappings, fresh identities, and both x86-64
and aarch64 interrupt delivery.

Plugging a stick in by hand is `tools/run.py <mode> <arch> --usb`, which adds the test image as an
unattached block node and puts the QEMU monitor on a loopback port -- there is no user interface for
attaching a USB device, in QEMU or anywhere else, so the monitor is the only way in. The flag prints
the port and the `device_add` and `device_del` lines to type at it.

## What is not here

Named so that their absence is a decision rather than an oversight.

**Non-USB hot-plug.** The firmware device table is still a boot snapshot and the PCI bus is not
rescanned. USB topology is the dynamic bus currently supported.

**Device isolation.** No IOMMU. See above.

**Power management.** No `_PS0`/`_PS3`, no runtime suspend, no D-states. ACPICA can do it and nothing
asks.

**Port I/O.** IOPL is zero for every user thread and the TSS descriptor limit is `0x67`, which is
`sizeof(Tss) - 1` with no I/O permission bitmap -- so every port access from ring three faults, by
two independent mechanisms. A legacy x86 device driven from user space would need a privileged call
that grows the TSS and swaps a per-process bitmap on context switch. Nothing needs it: virtio is
memory-mapped on both transports.

**Driver restart.** The Loader reaps a process that dies and the Device Manager will see its channel
close. Rebinding after that is a policy nobody has written.

## Phases

| | | |
|---|---|---|
| 0 | This document | done |
| 1 | The device table: format, both enumerators, `pagesetDeviceTable` | done |
| 2 | Device memory: cache attributes over non-RAM, `ContiguousPageset`, copy-on-write refused | done |
| 3 | The interrupt object: `interruptCreate`/`interruptAck`, mask, unmask, remove | done |
| 4 | System grant, the Device Manager, `bind` against a null driver | done |
| 5 | virtio-mmio transport and virtqueues; the entropy driver, end to end on aarch64 | done |
| 6 | The block class and the virtio-block driver | done |
| 7 | x86-64 parity: IOAPIC beyond sixteen lines, MSI, ECAM, a PCI bus driver, virtio-pci | done |

Phase 7 is the large one, and it is the reason for the shape of everything before it. It adds the
one thing the model does not have yet: a **bus driver**, which enumerates its own children and calls
back

```capnp
publish @n (parent :UInt32, identifiers :List(Text), ...) -> ();
```

so that a PCI function becomes a device in the table's own terms and matches a driver by the same
rule everything else does. That is why `bind` may decline rather than a bus abstraction existing
from the start: declining is enough for thirty-two identical mmio slots, and publishing is what is
actually needed for a bus, and doing the second one first would have been designing for a phase that
had not arrived.
