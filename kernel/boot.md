# Boot

The kernel has one boot protocol per architecture. The PC's is its own, spoken by
its EFI loader; ARM's is Linux's, which the ARM build of the same loader speaks, as
do QEMU's `virt` board and m1n1 on an Apple silicon Mac.

| Machine | Firmware | Protocol |
|---|---|---|
| PC, and QEMU `q35` under edk2 | UEFI | [`machine/efi`](machine/efi/loader.cpp) loads the kernel and the boot archive off the EFI system partition |
| ARM machine with UEFI firmware and a devicetree, and QEMU `virt` under edk2 or U-Boot | UEFI | The same loader, which enters the kernel as below |
| Apple silicon Mac | m1n1, then U-Boot as UEFI | The same loader, [on its own SSD](#on-a-mac); or m1n1 enters the kernel itself, as QEMU's Linux loader does |
| QEMU `virt` | QEMU's Linux loader | arm64 Linux flat image, devicetree in `x0`, ramdisk under `/chosen` |

The PC requires UEFI, so there is no BIOS path and no Multiboot2 header. A machine
with UEFI firmware can [install](#installing-to-a-disk) the build it is running, or one it
[fetches](#installing-over-the-network), onto an internal disk and boot from it;
what remains of that work is a
[proposal](disk-boot-proposal.md).

## The PC

The x86_64 target requires x86-64-v3. Shared target compiler flags enable its
instructions at `-O3` with ThinLTO for both test and production builds. The EFI
loader also targets v3 but uses only general registers while firmware owns the
extended processor state. QEMU uses `EPYC-v1`, which has the virtualization
extensions [guests](guests.md) need, with optional features unsupported by TCG
disabled and CPU feature enforcement enabled; see [meson.build](../meson.build).

Before compiled kernel code runs, each processor checks the v3 features and the
standard XSAVE layout, sets `CR4.OSXSAVE`, and enables x87, SSE, and AVX with
`XCR0 = 7`. Kernel entry reports an unsupported CPU on debug port `0xe9` and halts.
The kernel initializes the floating point control registers before entering C++.
[Trap frames](arch/x86_64/include/arch/context.h) contain an 832-byte standard
XSAVE image, including all YMM upper halves. Interrupt, exception, syscall, and
initial-thread frames align that image to 64 bytes. XSAVE headers are cleared
before saving into fresh stack storage. Handlers run with default floating point
control registers; XRSTOR restores all three components on return.
Additional state components, including AVX-512, remain disabled and require an
explicit layout and save-mask change before use.

`tools/link-efi.py` builds `BOOTX64.EFI` from [`machine/efi`](machine/efi):
a PE32+ application compiled for `x86_64-unknown-windows-msvc` and linked with
`lld-link`. It is a separate program from the kernel and shares one header with
it, [`machine/boot_info.h`](machine/pc/include/machine/boot_info.h).

`tools/mkfatimage.py` writes it to `\EFI\BOOT\BOOTX64.EFI` on an EFI system
partition, beside `\EFI\BOOT\Kernel` and `\EFI\BOOT\Boot.img`. The disk
carries a GUID partition table -- a protective master boot record, a header and
entry array at each end -- because that is what a UEFI machine expects of a disk
it is asked to boot, so the image tested under QEMU is the image that would boot
a real one. The firmware runs the removable-media path because a fresh variable
store names no boot entry.

The loader reads its files from the directory it was itself loaded from, which it
takes from the file path in its `EFI_LOADED_IMAGE_PROTOCOL`: `\EFI\BOOT\` on the
build's disks and sticks, and whatever directory a firmware boot entry names, so a
copy in `\EFI\DesktopOS\` on an EFI system partition shared with another system
reads `\EFI\DesktopOS\Kernel`. A [network boot](#network-boot) does the same in
the boot file's directory on the server. The loader places
the kernel's `PT_LOAD` segments at their own `p_paddr`, describes the machine in a
`BootInfo`, leaves boot services and enters the kernel with the block's physical
address in `rdi`.

`BootInfo` carries the memory map, the ACPI RSDP, the framebuffer, the command
line, an optional firmware random seed, where the boot archive was placed, any
[RAM disks](#ram-disks), the [runtime services'](#runtime-services) memory, which
the kernel keeps from programs since it calls them, and a copy
of the [firmware variables](../services/acpi/acpi.md#firmware-variables) drivers
read.
Four things about it are easy to break:

- **The block must be below one gigabyte physical.** The kernel reads it as
  `physical | kernel_mapping_addr`, and the boot page tables map that range with a
  single one-gigabyte page. The loader allocates it with `AllocateMaxAddress`.
- **The memory map includes the loader's own allocations**, because a page has to
  be in the page database before anything can reserve it. `BootInfo::reserved`
  names what must not be handed out. The kernel image and the boot archive are
  deliberately not in that list: each is marked from what describes it, the program
  headers and `archiveBase`. Neither is the application processor trampoline, which
  `archReserveBootPages` marks -- but the loader allocates those two pages at
  `kApTrampolineBase` before leaving boot services, because firmware that describes
  low memory as reserved would otherwise keep them out of the page database, and
  reserving a page that is not in it is a panic.
- **The kernel's physical address is fixed.** It is loaded at
  `physical_load_addr` and moves only in virtual memory, which it does itself
  ([layout.md](layout.md)), so the loader allocates that exact address and fails if
  the firmware owns it.
- **`p_paddr` must be page aligned**, which `reserveKernelImage` checks and the
  linker script's `AT(ADDR(.rodata) - kernel_mapping_addr)` is written to preserve.

The loader selects a directly addressable GOP mode before leaving boot services and
carries its aperture and pixel layout in `BootInfo`. Scanout pages are excluded from
usable RAM. The kernel publishes this as a firmware display device; see the
[firmware framebuffer contract](../drivers/firmwarefb/README.md).

The optional random-seed tail is present only when `BootInfo::size` covers it.
Seed acquisition, validation, and erasure are described in
[random.md](random.md).

The loader draws the [boot splash](../artwork/README.md) into that scanout as soon
as it has chosen the mode, before it reads any files, since a network boot can spend
seconds fetching them. The splash stays until the compositor's first frame. With
`keepconsole=1` the kernel instead clears the scanout and draws its own diagnostics
into it from `startup()` onwards through a boot page table, until
`machineMapEarlyDevices` maps it properly. This is the only thing a physical PC can
say about itself before a display driver runs: nothing decodes the debug port. See
[the kernel console](../services/output.md#the-kernel-console).

The ACPI root pointer comes from the EFI configuration table rather than from a
scan of the BIOS data area and the read-only region below a megabyte: UEFI
firmware is not obliged to have left a copy in either. The kernel reads the MADT
and FADT from it and publishes it to the [ACPI service](../services/acpi/acpi.md),
which owns everything else ACPI describes.

The MADT's Local APIC and Local x2APIC entries name the processors to start. An
x2APIC entry with an ID that fits in eight bits repeats a Local APIC entry when the
table has any, and is skipped then; a table of x2APIC entries alone, as the Dell XPS
13 DX13260's, gives every processor. A processor with an APIC ID above 255 is not
started, since a device interrupt cannot be sent to it without remapping. The local
APICs run in x2APIC mode wherever the processor offers it, unless `x2apic=0` keeps
the xAPIC register window firmware left; firmware that switched to x2APIC itself
leaves no way back. The boot processor takes its TSC's and APIC timer's rates from CPUID
leaf 0x15, where the processor reports the crystal clock both count from, and otherwise
measures them against the PIT's channel 2, panicking if the PIT never expires
([time.md](time.md#the-counters-rate)).

[`arch/x86_64/boot.S`](arch/x86_64/boot.S) is entered in long mode with paging
already on, so it replaces state rather than establishing it: its own GDT, its own
page tables, and the `EFER` and `CR0` bits the firmware does not set. Nothing in
it may use a stack until after `CR3` is loaded — the firmware's stack is not
mapped by the new tables, and the identity entry in them is read only, so the
kernel's own stack is taken at its high alias.

The kernel command line is a file, `CommandLine.txt` beside the loader, because UEFI
boots a file rather than a command. Its absence is an empty line. See
[library/commandline.md](../library/commandline.md).

### Runtime services

The kernel calls two of the firmware's runtime services, `GetVariable` and
`SetVariable`
([runtime_services.cpp](machine/pc/runtime_services.cpp)): for the variables that
say what the firmware starts, which `bootVariableRead` and `bootVariableWrite`
reach, and for [a panic's text](watchdog.md#the-panics-text). The two system calls
take which boot variable rather than a name, so they reach no others, and need
`SystemRights::kBootVariables`, the `boot-variables` manifest right, which only
[Volumes](../services/storage.md#boot-entries) has.

- **How.** The kernel never calls `SetVirtualAddressMap`, so the services run in
  physical mode, reaching their code, data and devices at addresses equal to the
  physical ones. Boot makes an address space whose user half maps the low 4 GB that
  way, and beyond with 1 GB pages where the processor has them, every entry
  write-back by the PAT so that the firmware's MTRRs give the memory types they gave
  the firmware. A call raises to dispatch level, loads that address space, calls the
  firmware on the thread's kernel stack and loads the caller's again. Interrupts stay
  on, since the kernel's half is every address space's, but nothing else runs on that
  processor until the firmware returns, and firmware that writes its flash from system
  management mode stops every processor meanwhile.
- **One at a time.** The firmware allows no second call until the first returns, so
  another gets `kBusy`, and a panic during one keeps no text.
- **Who can change what it calls.** Nothing but the firmware. The loader lists the
  runtime services' code and data, as the memory map types them, and the kernel
  refuses physical pagesets over that memory as it refuses its own, so a holder of
  `physical-memory`, such as AmdGpu, cannot plant code for the kernel to run. The
  kernel calls the two only when the loader found them and the runtime services table
  in that memory and every range of it is withheld; otherwise the system calls return
  `kNoCall`, and the boot log says
  `Runtime services: not all in the memory the firmware marks as theirs, so it is not called.`
  The runtime code may still read memory the firmware typed otherwise, such as ACPI
  NVS, which the ACPI service maps for AML.

### The kept log

The kernel keeps the last megabyte written to its debug port (see
[kept logs](../services/output.md#kept-logs)). On the PC it keeps it in memory the
loader reserves at the same physical address on every boot it can, so after a
warm reset, such as a restart, a panic's own, or the [watchdog's](watchdog.md) after
a hang, the next boot still has the text the last one wrote, up to its last line.

- **The loader finds the pages.** Before it allocates anything else, it asks the
  firmware for the `kKeptLogSize` bytes at the address its `DesktopKeptLog`
  variable names, a non-volatile variable under the loader's own vendor GUID.
  When there is no variable or those pages are taken, it reserves the lowest free
  memory at or above 64 MB instead, since firmware allocates from the top down
  and runs its early phases in the low tens of megabytes, and writes the new
  address to the variable. The variable is only written when the address
  changes. The pages are loader data, named in `BootInfo::keptLogBase` and
  `keptLogSize`; the kernel reserves them for good.
- **The kernel moves its ring there** as soon as its heap is up, after
  `initializeKernel`. What it wrote before then moves across at the same byte
  positions. The pages start with a header naming the ring's size and how many
  bytes were written; a header that does not match is what a cold start or
  memory the firmware cleared looks like, and means there is nothing to take.
- **Every write is written back to memory** with `CLFLUSH` as it is made, so
  nothing waits in a cache that a reset discards: a hang gives no warning.
  A panic's report goes into the ring as well, without its lock.
- **The last boot's text is copied out first**, oldest byte first, into pages of
  its own. `debugPreviousLog` gives the Logger, which alone holds `read-log`, a
  read-only pageset of it, `Logger.read` with `previous` serves it to programs given
  `logger:read`, and `logview -p` prints it.

Whether memory keeps its contents across a reset is up to the firmware and the
memory controller. Under QEMU it does. A cold power-off loses it either way,
since memory needs power, and so does firmware that clears memory or starts it
with a new key at every boot. AMD Memory Guard encrypts memory with a key made
at each boot, and a memory controller's data scrambler can be reseeded the
same way; either leaves the pages reading as noise after a restart. The
EliteBook 745 G6 showed that after a restart through port `0xcf9` (2026-11-02):
with nothing asking the firmware to clear memory, all 257 pages held data with
half its bits set. Which cause it was is not established; either way, it has
no last boot's text to read. [`Last reset:`](watchdog.md#why-the-machine-last-reset)
still says what ended that boot, and after a panic the loader hands the kernel
[the end of the log](watchdog.md#the-panics-text) the panic wrote to firmware
variables, which the kernel takes as the last boot's log where these pages hold
none.

The ARM loader reserves no pages for it, so there the ring is kept where a reset
loses it.

`tools/run.py test x86_64 --headless --power restart` tests this. When the first
boot restarts the machine, its last line is the [ACPI service's](../services/acpi/acpi.md)
`Restarting the machine.`, which it waits for the Logger to write before it resets.
The harness then boots again in the same QEMU, whose reset keeps memory as a warm
reset does, with the suite's `previous log` and
[`linux restarted`](../services/vms.md#testing) tests and
`previouslog=Restarting-the-machine.`, which `previous log` requires in what the
first boot kept. The options naming the servers the first boot's tests reach are
left out.

## What the loader reads and installs

The loader is the same program on both architectures but for the part that places the
kernel and tells it about the machine, [`pc.cpp`](machine/efi/pc.cpp) or
[`arm64.cpp`](machine/efi/arm64.cpp). What follows is true of both unless it says
otherwise. The loader's own file is `BOOTX64.EFI` on a PC and `BOOTAA64.EFI` on an ARM
machine, the names UEFI firmware looks for on a disk it has no boot entry for, and those
beside it are named alike.

### RAM disks

The loader also reads `RamDisk0.img` through `RamDisk3.img` beside itself, in
order, stopping at the first that is absent, and places each in memory as a whole
disk. This is how the machine boots with no drive holding its volumes, which a
[network boot](#network-boot) depends on. Neither `Boot.disk` nor `Desktop.usb`
carries one; `RamDisk.disk` carries the system and data volumes as `RamDisk0.img`
and `RamDisk1.img`, and `tools/run.py --ram-disk` boots it with no other drive
attached.

A file is a disk image, optionally with its trailing zeros removed and a 16-byte
trailer naming the full size, the `RamDiskTrailer` in
[`desktop/ram_disk.h`](../common-include/desktop/ram_disk.h), which
[`tools/mkramdisk.py`](../tools/mkramdisk.py) writes. The loader restores the
zeros. The system volume is only as large as what it holds, so it has few to
remove, but for a mostly empty data volume this is most of what a network boot
would otherwise transfer.

ARM's protocol passes one ramdisk, so the disks follow the boot archive in it, which
the EFI loader puts together in memory and [`tools/mkinitrd.py`](../tools/mkinitrd.py) for
other loaders: the archive, whose header gives its length, padded to a page; a page with
the disks' sizes, the `RamDiskList` in the same header; then the disks whole, each
starting on a page. A ramdisk that ends with the archive has none. The build's `<mode>-ramdisk`
target makes `RamDisk.img`, the archive with the system and data volumes, and
`tools/run.py test aarch64 --ram-disk` boots it in place of `Boot.img`. The ramdisk has to
start on a page. A loader may list it among the devicetree's reservations, as m1n1 does.

Each disk is page aligned and a whole number of 512-byte blocks, and its pages are in
the page database, since a PC's loader allocates them as loader data and an ARM one's
ramdisk is in RAM; the kernel reserves them for the life of the system, from
`BootInfo::ramDisks` or the list. It publishes each as a
`firmware:ramdisk` device whose one register window is the disk, and
[RamDisk](../drivers/ramdisk/ramdisk.cpp) serves it as a block device by copying
between a write-back mapping of those pages and a buffer it lent the caller. The driver is
in the boot archive, since its disks can hold the system volume. From there the
disks are volumes like any other: Volumes reads their partition tables and the
namespace finds the system and data volumes by identity. Writes to one last until
the machine stops, and its flush does nothing, since there is nowhere more durable
to put them.

### Network boot

A machine whose firmware can boot over PXE runs the same loader fetched over the
network, and the loader fetches everything else from the same place. When its
device handle has no file system, it looks for the firmware's
`EFI_PXE_BASE_CODE_PROTOCOL` there instead, and takes the server's address and the
boot file's directory from the DHCP reply that named it (a PXE boot server's reply,
else a proxy DHCP offer, else the address server's acknowledgement). Files are named
by their leaf alone in that directory: `Kernel`, `Boot.img`, `RamDisk0.img` to
`RamDisk3.img` and `CommandLine.txt`. IPv6 and firmware HTTP boot are not
supported.

The loader reads them with its own TFTP client, [`tftp.h`](machine/efi/tftp.h),
over the protocol's UDP calls. The firmware's TFTP client sends one block per round
trip, and on the Ryzen laptop on 2026-09-28 it read the 40.7 MB system volume at
1.0 MB/s, as `tools/netboot.py` timed it. The loader's client asks in one request
for the file's size, 1468-byte blocks (the most a 1500-byte Ethernet frame carries)
and a window of 16 blocks, and takes whatever the server grants. It acknowledges
one block before each window ends, so every window starts with a block it already
has. A server resends only for an acknowledgement that moves it forward, so without
that overlap a lost first block waits out the server's timer: on the laptop on
2026-09-28 that happened 7 times in about 35,000 blocks and cost 1-1.4 s each, 7 of
the 10.8 s the files took. With it, a lost block is acknowledged up to and resent at
once, for one block in 16 sent twice. The first block of a file has no earlier
window to repeat it, so when it goes missing the loader abandons the transfer and
asks again from a new port, up to three times, which costs a round trip. A server that will not
say a file's size is left to the firmware's client, as is a transfer that fails.
`tftp_test.cpp` checks the client on the build machine against a simulated server
that behaves as dnsmasq does and loses datagrams.

With no partition to write the boot log to, the loader sends it to UDP port 6970 on
the server, including each file's block size, window, timeouts, gaps and
restarts. Both tools
below print it.

The build's `<mode>-netboot` target fills `out/<arch>/<mode>/Netboot/` with the loader,
kernel, archive, and three RAM disks: the system and data volumes, and the boot
partition. The boot partition is a FAT volume labeled `BOOT` holding
the loader, kernel and archive in `\EFI\BOOT\`, on a master boot record so that
nothing follows the files and the trailing zeros can be trimmed. It is how the
running system sees the files it booted from, which the loader fetched but kept
none of as files; it adds a second copy of those three files to the transfer.

- `tools/run.py --network` boots it under QEMU with no drive attached: QEMU's own
  DHCP and TFTP server serves the directory to edk2's PXE client on a virtio-net
  device. It serves `Netboot-QEMU/`, links to the same files beside the run's own
  command line, so a run never changes the command line `tools/netboot.py` is
  serving to a physical PC from `Netboot/`. That server grants 1428-byte blocks and no window, so this does not
  exercise windows or loss. The test suite checks the mounted volumes it finds,
  since network boot needs no boot volume. Once the system is up, VirtioNet resets
  the same device and the suite's [ethernet check](../drivers/ethernet.md#testing)
  runs over it.
- `tools/netboot.py serve test` (or `production`) serves that build's directory to
  a physical PC with dnsmasq (`brew install dnsmasq`) as proxy DHCP and TFTP. Proxy
  DHCP names the boot file without assigning addresses, so it works beside the
  network's existing DHCP server. dnsmasq needs root for DHCP, so run it with
  `sudo`; the script builds as the user who ran `sudo`, and dnsmasq gives up root
  for that user rather than `nobody`, which cannot enter a checkout only its owner
  can. It serves on the interface of the default route unless `--interface` names
  another, `--command-line` sets the kernel command line, and `--architecture aarch64`
  serves an ARM machine. It keeps serving
  across rebuilds: `tools/netboot.py build test` (no `sudo`), then restart the
  PC. Both wait for any other build in the directory rather than run beside it;
  see [buildlock.py](../tools/buildlock.py). It
  timestamps dnsmasq's log and reports each file's transfer time and rate. dnsmasq
  grants windows of up to 32 blocks.

A PC needs network boot enabled in its firmware settings, with Secure Boot off,
and a wired interface its firmware can boot from.

The data volume served as a RAM disk is a scratch user volume, and nothing
written to it survives the machine stopping. On a machine with a user volume of its own, the
[lock screen](../services/lock.md#unlocking-at-boot) asks which to start with.
`--command-line "user=desktopfs:…"` names a persistent one instead, on a USB stick or a disk
partition; see [a persistent user volume](../services/storage.md#a-persistent-user-volume). A copy of the same
build's system volume on an attached disk is not a conflict: the namespace uses
the RAM disk and [leaves the other unmounted](../services/storage.md#the-system-and-user-volumes).

### Installing to a disk

`sysinstall` copies a build onto a disk the machine can then boot from with no
network: the system volume into a *system slot*, and the loader, kernel, boot
archive and a command line into `\EFI\DesktopOS\` on the EFI system partition of
the slot's disk. The build is the running one, which a network boot's boot
partition supplies the files for, or one `--from` fetches, which is how a system
already booting from the disk updates itself; see
[Installing over the network](#installing-over-the-network).
[`apps/install/sysinstall.cpp`](../apps/install/sysinstall.cpp) is the program, over the
[setup library](../library/setup/README.md), and `sysinstall --help` lists its options. It writes the slot through the partition
layer (`volumes`), and the EFI system partition through the namespace with
`vfs:boot`, since every [boot partition](../services/files.md#boot-partitions) is read
only to any program without it. Only the system grants either, so it is run from the
launcher's Run row, which opens it as itself with its output in a Terminal, as the
Shell starts `sysinstall --confirm`; started from a shell, it is refused both, as any
program a command line starts is
([bounded launches](../library/loader.md#bounded-launches)).

The disk is prepared once. A system slot is a GPT partition of
[DesktopOS's type for one](../services/storage.md#partition-types), or named `Desktop System`, at
least as large as the system volume, with anything or nothing in it. The system
volume is only as large as what it holds (see
[Compression and sealing](../services/storage.md#compression-and-sealing)), so it
grows from build to build, and a slot needs room for later ones; make two:

```sh
partition list
partition prepare block/0 --user alex
```

[`partition prepare`](../services/storage.md#preparing-a-disk) makes them, with an EFI system
partition and a user volume if the disk has none, in its free space, labeled with the
[user name](../services/storage.md#the-user-name) `--user` gives. `partition` moves and shortens
nothing, so room is made on a disk another system fills with that system's own tools.
[Setup](../apps/setup/README.md) prepares a disk and installs on it in a window.

The EFI system partition is the disk's own, shared with whatever else it boots.
A disk with more than one, as one that had two systems installed may have, uses
the one the loader that started this boot came from, or else the only one already
holding `\EFI\DesktopOS\Boot.img`, so an installed system updates with no more
said; otherwise `sysinstall` lists them and stops. `--esp` names one by its
unique GUID or mount point, on any disk, since the boot archive finds its system
volume by seal wherever it is. `\EFI\BOOT\` is the firmware's fallback path, which another system may be using,
so it is left alone unless `--removable` says the disk is ours alone. A PC's firmware
starts `\EFI\DesktopOS\` only through a
[boot entry](../services/storage.md#boot-entries) naming the loader, which an
install ends by making, first in the firmware's order, unless `--no-boot-entry`
says not to. The entry and the order are the only firmware variables an install
writes. One that is there
already is left where it is, so every later install keeps it. `sysinstall --boot-entry` makes
it alone. Where the firmware cannot be given one, the build is installed all the
same, and `sysinstall` says how Linux makes the entry.

On an ARM machine a build is installed in `\EFI\BOOT\` itself, with the one before it in
`\EFI\BOOT.previous\`, and no boot entry is made: U-Boot, which such a machine is started
through, has nowhere to keep one, and starts the fallback path of the disk it was loaded from.
An install there refuses a directory holding another system's loader unless `--force` is
given. Read `\EFI\BOOT\` for `\EFI\DesktopOS\` in what follows.

`sysinstall --list` shows every partition, what it holds and which is the running
system volume, the user volume, a volume marked as one, an EFI system partition or
a slot, the directory of the loader that started this boot with the command
line beside it, and what the firmware starts, and writes nothing.
`sysinstall --set-command-line` changes that
command line alone
([on an installed system](../library/commandline.md#on-an-installed-system)), and
`--set-user-volume` and `--clear-user-volume` which volumes the next boot may use
as the user volume
([marking a user volume](../services/storage.md#marking-a-user-volume)).
An install:

1. Takes the system volume from the mount at `/Desktop`, and the boot files from
   a directory on a FAT volume whose `Boot.img` names that volume's seal: the one
   this boot's loader came from, or else an `\EFI\BOOT\` or `\EFI\DesktopOS\`, as
   the boot partition of a network boot has, or a stick's. With `--from`, it fetches
   and checks them instead, as below. A build the disk already boots is not written
   again without `--reinstall`, or for the running one a `--command-line`, since it
   would take the place of the one kept to fall back to.
2. Chooses a slot that does not hold the build that will be kept to
   [fall back to](#falling-back), preferring an empty one, or the partition
   `--slot` names by its unique GUID. The kept build is the installed one, or, if
   that one is still counting its boots, the previous one. When every slot holds
   the kept build, as after reinstalling it, either copy boots, and it chooses one
   that is not running. When the running build is the installed one and still
   counting, the only such slot is the one it runs from, so it stops and says to
   run `sysinstall --confirm` first.
   The seal is what makes this safe: the kept build's archive names the volume in
   the other slot, so it keeps booting until the last step and after.
3. Refuses a slot on a RAM disk, one holding the running system volume or the
   user volume, one smaller than the volume, and one holding a recognized volume that is
   not a sealed desktopfs volume unless `--force` is given; and an EFI system partition
   without room for another set of boot files.
4. Claims the slot (see [VolumeRegistry.claim](../services/storage.md#block-cache-and-removable-media)),
   copies the system volume's own length into it, flushes, reads it back and
   compares. On a disk that [discards](../drivers/README.md#discarding-blocks),
   it then discards the rest of the slot, which holds what an earlier install left.
5. Closes the claim, waits for the VFS to find the volume in the slot, and has it
   check the volume against its seal as the next boot would (`Vfs.verifySystem`; see
   [sealing](../services/storage.md#compression-and-sealing)).
   A slot that would not boot stops the install here, before the EFI system
   partition names it.
6. Writes `\EFI\DesktopOS.new\` with the three files, `CommandLine.txt`,
   holding `--command-line`, or else the running command line, so a network boot
   naming a persistent user volume with `user=` installs a system using the same
   one; with `--from`, the installed command line instead, if there is one;
   `Source.txt`, where a fetched build came from, or else the installed build's,
   which `--update` fetches from ([below](#installing-over-the-network)); and
   `Tries`, the [boot counter](#falling-back). Each file is flushed and read
   back. Then it moves `\EFI\DesktopOS\` aside to `\EFI\DesktopOS.previous\`,
   replacing the build kept there, and renames the new directory into place;
   unless the installed build is still counting its boots, which means it never
   reached the desktop, when it is deleted instead and the previous build stays.
   FAT's rename does not replace, so a stop between the two renames leaves no
   `\EFI\DesktopOS\`; the firmware then moves on to its next boot entry, and a
   network boot recovers. `--removable` does the same in `\EFI\BOOT\`.

`--dry-run` stops after step 3 and says what it would write. `--reboot` restarts
the machine through the [Power service](../services/power.md) once step 6 is done
and the volumes are flushed; an install that fails, or finds the build already
installed, does not restart.

`tools/run.py test <arch> --headless --install` tests this in three boots. The
first is a network boot with a blank NVMe disk shaped like the laptop's (an EFI
system partition holding another system's file, and two empty slots) with a
second, empty EFI system partition; the suite runs `sysinstall --list`, a
`--dry-run` that has to be told which EFI system partition to write and one that
`--esp` tells by mount point, refusals, an install naming the first by its
GUID with `--removable` and `--no-boot-entry`, and `--boot-entry`, which adds one entry and then finds it,
then a `--dry-run` that finds the build installed already, and one with `--reinstall`
that finds that partition by the build it now holds. run.py starts
the first boot with a new variable store, and gives QEMU no boot order for the others,
so edk2 starts them through that entry, or on ARM through the fallback path. The second
boots that disk alone with the build's data volume, checks that `/Desktop` is the
slot and that the other system's file is still there, that the loader in
`\EFI\DesktopOS\` counted the boot and that `sysinstall --confirm`, opened through
the Open service with no Terminal as the Shell opens it, clears its counter alone,
that `sysinstall --set-command-line` changes `\EFI\DesktopOS\CommandLine.txt`, which
`--list` then shows, refuses one of two lines or of more than 4,095 bytes and puts it
back, and runs the whole suite.
Near its end, it installs the same build again with `--from`, from run.py's HTTP
fixture serving the build's `Netboot/`: a manifest naming the wrong kernel is
refused, the build is found already installed, which records the source in
`\EFI\DesktopOS\Source.txt`, and `--update --reinstall --removable`, fetching
from there, writes the other slot and `Source.txt` beside both builds, keeping the confirmed build in
`\EFI\DesktopOS.previous\` and dropping the one in `\EFI\BOOT\`, which never booted. Before the third
boot, run.py spends `\EFI\DesktopOS\`'s count with mtools, and that boot checks that
the loader started the kept build, which says it fell back. The first two boots'
consoles are kept as `install.log` and `installed.log` beside `run.log` in
`out/<arch>/test/`.

### Falling back

A build that has just been installed may not start, and the firmware's boot entry
names only one loader. So the loader counts the boots of a new build until the
system says it reached the desktop, and when the count runs out it starts the
build that one replaced, which `sysinstall` kept beside it.

- **The counter** is `Tries` in the loader's directory: one ASCII digit, three
  when `sysinstall` writes it. Before it allocates anything, the loader lowers it
  in place, a one-byte write, so a stop part way leaves the old count or the new
  one, and boots the build.
- **When it reaches zero**, or is not a digit, the loader starts the
  one in the directory of the same name with `.previous` added, such as
  `\EFI\DesktopOS.previous\`, with `LoadImage` and `StartImage`, passing
  `fallback` as its load options. That loader reads its own
  files beside itself, so the previous build boots whole: its loader, kernel, boot
  archive and command line, and through the archive's seal, its system volume in
  the other slot. It counts nothing, and does not fall back further. With no
  previous build, or one that will not start, the loader boots its own build
  anyway. Every later boot does the same, so a failed build stays out of the way
  until the next install replaces it.
- **The loader says where it came from.** It gives the kernel its partition's
  unique GUID, from the hard drive node of its device path, its directory, the
  boots left and whether it fell back ([`desktop/boot_source.h`](../common-include/desktop/boot_source.h)),
  in `BootInfo` or in [`/chosen`](#the-efi-loader), and `systemBootSource` gives them to
  any program.
- **The desktop coming up ends the count.** Once its first frame is presented, the
  [Shell](../apps/shell/README.md) runs `sysinstall --confirm` with no window if the
  boot was counted. That removes the counter beside the loader that started this
  boot, found by the partition and directory the loader named, so it is the build
  that actually ran, even when only its kernel differs from the one before. A
  build the loader fell back to puts a line in the bar saying so.

Reaching the desktop once is all the count asks. A build that does and then
misbehaves is confirmed all the same, and test builds, which
run the suite rather than the Shell, are never confirmed unless the suite does it;
installing over an unconfirmed build keeps the previous one, whatever it was.

### Installing over the network

`sysinstall --from SOURCE` installs a build it fetches, so a machine already running
DesktopOS from its disk installs a newer one without a network boot. `SOURCE` is
an `http` or `https` URL, read with libcurl, or a directory, holding
`Install.txt`; `sysinstall --update` uses the source the installed build came from,
which `Source.txt` beside it records. Every `--from` install that finishes, or finds
the build already installed, writes it, and an install of the running build keeps the
installed one's. Like the rest of the
[EFI system partition](../services/files.md#boot-partitions), it is read only to
every program but `sysinstall`, so nothing a person runs can point the next update
at a build of its own. Then restart, or add `--reboot`.

`Install.txt` is a manifest, which `tools/netboot.py stage` writes into
`Netboot/` after the files it names, so a reader that finds it finds the files:

```
seal 83763db84c3088cd6c033c4b6e803f60dec257f66f841a543dedb7770a333142
loader 32768 839cda41…ecc59 BOOTX64.EFI
kernel 1214040 2141bf3a…18aa9 Kernel
archive 8654848 89bb2b1a…b87 Boot.img
system 55087216 37a04897…76b54 RamDisk0.img
```

`seal` is the system volume's. `sysinstall` also reads a `version` line, the
[release](../building.md#releases) the build is, where a manifest has one, and skips any other
line of two words, so that a manifest can come to say more than an installed system reads; the
build's manifests name only the seal. Each other line is a role, a size, a SHA-256 and a
path relative to the manifest. The system volume is the RAM disk file a network
boot reads: `Desktop.img`, whose first MBR partition is the volume, with its
trailing zeros removed (see [RAM disks](#ram-disks)). Lines starting with
`#` are comments.

`sysinstall` reads the manifest, chooses the slot as above, and stops there if the
EFI system partition already holds those three files and a slot holds that seal,
unless `--reinstall` is given. A build that changes only the kernel keeps its
seal, which is why the files are compared too. Otherwise it fetches everything
into memory and, before writing anything, checks each file's size and
digest, that the boot archive names the manifest's seal, and that the volume's
superblock claims it. The install then proceeds from step 3, and step 5 checks the
claim against the volume's contents. A rebuild while a source is being served
replaces the manifest last, so an install that read the old one finds files that
do not match it and writes nothing. The digests detect a transfer that went
wrong, not a server that lies: like the seal, nothing here is signed.

[`tools/publish.py`](../tools/publish.py) makes a build available, after building
its `Netboot/`, the PC's unless `--architecture aarch64` is given. A build is for one
architecture, so each is pushed to a directory of its own:

- `tools/publish.py serve test` serves that build's `Netboot/` over HTTP from the
  build machine, on port 8080 unless `--port` says otherwise, and prints the
  `sysinstall --from` command that reaches it. It needs no `sudo`, and keeps
  serving across rebuilds (`tools/netboot.py build test`).
- `tools/publish.py push test DESTINATION` copies the build to a directory, here
  or `[user@]host:path` over ssh and rsync, for a web server to serve, such as a
  NAS. Each build goes in `builds/<id>/` with its own manifest, then the
  top-level `Install.txt` is replaced to name it, so a reader during a push gets
  one build or the other. The newest five (`--keep`) are kept, and
  `tools/publish.py list DESTINATION` names them; any installs with
  `sysinstall --from <url>/builds/<id>/`. The id is the start of the manifest's
  SHA-256, since two builds can share a seal.

On a Synology NAS, Web Station serves a shared folder over HTTP, and pushing to it
needs SSH and the rsync service enabled in its control panel. The machine needs an
address the network service can reach, by IP, by a name the network's DNS
resolves, or by its [local name](../services/network.md#local-names), as `nas.local`.

## The ARM machines

`tools/mkarm64image.py` wraps the kernel ELF in the 64-byte arm64 boot header,
preserving the ELF headers inside the flat image because the kernel reads its own
program headers for segment mappings and for unwinding. QEMU's loader places the
image, builds a devicetree, records the ramdisk under `/chosen/linux,initrd-start`
and `linux,initrd-end`, and branches to the image with the devicetree's physical
address in `x0`.

The kernel relies on what the arm64 boot protocol promises of any loader, not on
where QEMU puts things:

- The image is at a multiple of 2 MB, any one, and may cross from one gigabyte into
  the next. The header is alone in the image's first page, and the kernel is linked at
  the start of the page after ([link.ld](arch/aarch64/link.ld)).
- The devicetree is at most 2 MB, anywhere in RAM. Until the direct map exists the
  kernel reads it, and the headers of what the ramdisk holds, through windows in the
  boot page tables (`mapBootMemory`), which map only the 2 MB blocks those are in, since
  what follows them may not be RAM.
- RAM starts anywhere below 2 TB, in the banks `/memory` lists. What the kernel must
  leave alone in them is itself, the devicetree, the ramdisk, the blob's reservation
  block and the nodes under `/reserved-memory`.

QEMU `virt` is given the image and the archive directly with `-kernel` and
`-initrd`, and then reads neither off a disk. `tools/run.py test aarch64 --firmware` gives it
edk2 instead, which starts the EFI loader on `Boot.disk`, and `--firmware FILE` other
firmware, such as the `u-boot.bin` U-Boot builds for the board (`qemu_arm64_defconfig`).

`machine/arm64/devicetree.cpp` reads what the kernel uses of it. The devices are left to
a service in user space, which the kernel gives the tree
([devicetree.md](../services/devicetree/devicetree.md#what-the-kernel-keeps)).

The kernel is one image for every ARM machine. The devicetree says which console it
has (`stdout-path`, an ARM PL011 or Apple's serial port), which interrupt controller,
how its processors start and whether it has PSCI. Where a `simple-framebuffer` node says
the loader left a screen lit, a panic draws on it, and so does everything the kernel
prints with `keepconsole`, as on a PC. It draws nothing for the short time between the
boot page tables and the kernel's own having a mapping of it.

### The EFI loader

[`arm64.cpp`](machine/efi/arm64.cpp) hands over what any loader of arm64 Linux does, so the
kernel starts the same way whatever loaded it:

- **The kernel** is copied to a multiple of 2 MB wherever the firmware has room, and what
  its header says it takes past the end of the file is cleared.
- **The devicetree** is a copy of the one the firmware has in its configuration table, with
  the loader's part added to `/chosen`: `linux,initrd-start` and `linux,initrd-end`,
  `bootargs` from `CommandLine.txt`, the firmware's random seed as `rng-seed`, and where the
  loader came from, in `desktop,boot-partition`, `desktop,boot-directory`,
  `desktop,boot-tries` for a build that counts its boots, and `desktop,boot-fell-back`. A
  machine whose firmware describes itself with ACPI alone is refused.
  [`devicetree.h`](machine/efi/devicetree.h) makes the copy, and `devicetree_test.cpp`
  checks it on the build machine.
- **What the kernel may not use** is every address the firmware's memory map does not give
  it, listed in the copy's reservation block once boot services have ended. U-Boot's map calls
  the memory of some `/reserved-memory` nodes free, which the kernel leaves alone because the
  nodes are still in the tree.
- **Translation and the caches are off** when the kernel starts, at the exception level the
  firmware ran the loader at, after the kernel's and the devicetree's memory has been written
  back from the caches.

A screen the firmware lit is the kernel's only where the devicetree describes it, in a
`simple-framebuffer` node.

### On a Mac

An Apple silicon Mac's firmware starts neither an EFI loader nor a kernel of ours. A
MacBook Pro with an M1 Pro starts DesktopOS from its own SSD through these, each starting
the next:

1. **m1n1**, which Asahi's installer adds as a system of its own to Apple's startup options.
   It loads the file named when it was installed, `m1n1/boot.bin` on the EFI system
   partition made beside it.
2. **`m1n1/boot.bin`**, which is m1n1 again, followed by the machine's devicetree and U-Boot.
   This m1n1 completes the devicetree with what only the firmware knows, such as the memory,
   the screen it lit and a random seed. The devicetree leaves out the Secure Enclave and
   the flash chip that holds the machine's own settings.
3. **U-Boot**, which starts `\EFI\BOOT\BOOTAA64.EFI` on the same partition. It is built to
   save no variables (`CONFIG_EFI_VARIABLE_NO_STORE`), since it would keep them in a file there.
4. **[The EFI loader](#the-efi-loader)**, which counts the starts of a new build and
   [falls back](#falling-back) as on any machine.

U-Boot offers the loader no random numbers, so the kernel's seed is the one m1n1 put in the
devicetree, which the loader's copy keeps.

U-Boot hands on only the first four banks of memory in `/memory`. m1n1 lists the regions set
aside for the GPU after those, so the kernel takes them from `/reserved-memory`
([main.cpp](machine/arm64/main.cpp)).

`sysinstall` writes `\EFI\BOOT\` and the system slots and leaves `m1n1/boot.bin` alone.
macOS makes the partitions, and replaces that file. Holding the power button
as the Mac starts still offers macOS, whatever the EFI system partition holds.

The first m1n1 waits five seconds for another computer on the USB cable, and lets it take
over, only where System Integrity Protection is off for its entry in the startup options
and `boot-args` holds `-v`.
[Asahi's guide](https://asahilinux.org/docs/sw/m1n1-user-guide/) says how to set both.

## Cost

edk2 takes about 1.5 seconds under QEMU before the loader's first line reaches
the debug console, measured three times on 2026-09-08 with the `qemu-command.txt`
the build writes plus `-display none`. That is firmware initialization, not
anything this tree does, and it is paid once per boot.
