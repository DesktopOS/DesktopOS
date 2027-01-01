# Bluetooth

Bluetooth, starting with a mouse: the person's Logitech MX Master 3S, through the Bluetooth half
of the laptop's Intel Wireless-AC 9260, tested first against a virtual controller under QEMU. It
follows the [Wi-Fi plan](wireless.md) in splitting the work: mechanism lives in a driver that owns
the radio, and policy in a service that remembers the person's devices and keeps their keys in the
[key agent](../services/keys.md).

The HID layer the mouse is published through, [Sapphire's build](#building-sapphire), the [driver
over a serial controller](#one-driver-every-controller), [pairing](#pairing) and HID over GATT are
implemented, with the bluetooth service that keeps bonds across boots, its [bar
item](#the-bar-item), and the [background scan](#reconnection) a bonded mouse reconnects through:
under QEMU the driver brings up a virtual controller, pairs with a simulated mouse from the bar,
publishes its HID device and connects to it again when it wakes, and the service keeps the bond and
hands it back; a simulated keyboard pairs by a passkey shown on the trusted path
([Pairing](#pairing)); a simulated phone's broadcasts reach programs as [passkeys from a
phone](#passkeys-from-a-phone) do; and simulated headphones pair and reconnect over Classic and play
what the computer plays, as AAC or SBC ([Audio devices](#audio-devices)). On the laptop, the driver
loads the Intel controller's firmware and the MX Master 3S pairs, moves the pointer and reconnects
([On the laptop](#on-the-laptop)). The XPS 13's controller, integrated in its chipset, works through
[Intel's PCIe transport](#the-pcie-transport), and an M1 Pro MacBook Pro's, half of its wireless
card, through [Broadcom's](#the-broadcom-transport). The rest is under [Later](#later) or marked
proposed.

## The hardware

Read from the laptop's Linux on 2026-11-13 ([Data from Linux](#data-from-linux)), and from
FreeBSD's [iwmbtfw](https://github.com/freebsd/freebsd-src/tree/main/usr.sbin/bluetooth/iwmbtfw).

| | |
|---|---|
| Device | USB `8087:0025`, Intel "Thunder Peak": the Bluetooth 5.1 half of the 9260, hardware variant `0x12`. It runs at full speed behind the laptop's internal USB 2.0 hub (Genesys Logic `05e3:0610`, which also holds the fingerprint reader), on the xHCI at PCI `04:00.4` |
| Interfaces | 0: HCI commands on the control endpoint, events on interrupt IN `0x81`, and ACL data on bulk OUT `0x02` and bulk IN `0x82`, all in 64-byte packets. 1: alternate settings 1 to 6, with isochronous endpoints for SCO voice |
| Firmware | `intel/ibt-18-16-1.sfi` and its `.ddc`, build 201 of week 12 2024. The name is the hardware variant, then the hardware revision (`0x10`) and firmware revision (`0x01`) from Read Version. linux-firmware's `ibt-18-0-1` is for another revision |
| Boot | Starts in a bootloader (build 42 of week 52 2015) with secure boot and its OTP and API locks on. Firmware is loaded through Intel vendor commands, then the controller boots it and reports with a vendor event. Linux's download took 1.43 s and the boot 17 ms. The firmware keeps running across a reload of the driver: loading Linux's btusb again found it running and skipped the download |
| Coexistence | Shares the antenna with Wi-Fi. iwm already sends the Wi-Fi firmware its Bluetooth coexistence configuration (`iwm_send_bt_init_conf`) |

The Dell XPS 13 DX13260's, read from its Linux on 2026-11-29 ([Data from Linux](#data-from-linux)):

| | |
|---|---|
| Device | PCI `8086:4d76` at `00:14.7`, Intel's BlazarIW: a Bluetooth 6.0 controller integrated in the chipset (CNVi type `0x901` step 1, with radio CNVr `0xa10` step 1), hardware variant `0x22`. A root complex integrated endpoint with a 16 KB BAR 0, MSI-X with 32 vectors, function level reset, and `NoSoftRst+` |
| Firmware | `intel/ibt-1190-01a1-iml.sfi`, an intermediate loader, then `intel/ibt-1190-01a1-pci.sfi`, the operational firmware the loader names, and its `.ddc` |
| Boot | Starts in its ROM's bootloader, with secure boot on (ECDSA, secure boot engine type 1) and the API lock on. Linux sent the intermediate loader in 60 ms and it booted in 2 ms; the operational firmware took 0.56 s and booted in 39 ms. Reloading Linux's driver resets the controller to its ROM |
| Machine | The firmware's `UefiCnvCommonDSBR` variable sets the drive strength of the controller's link to its radio, which Linux sent as enabled, value `0x0f`. No `BRDS` method, so Linux sent no SAR limits |

The M1 Pro MacBook Pro's, read from it on 2027-01-01:

| | |
|---|---|
| Device | PCI `14e4:5f71`, the second function of the Broadcom BCM4387 whose first is the [Wi-Fi](wireless.md#the-bwfm-driver): step `c2`, with HCI version 11, which is Bluetooth 5.2, LE and Classic. It has MSI and a function level reset. Its two halves share one power pin |
| Firmware | `brcm/brcmbt4387c2-apple,madagascar-u.bin` and its board's settings, the `.ptb` beside it, from the boot partition ([firmware/README.md](../firmware/README.md)). The name is the chip and its step, the board, which the devicetree says, and whose antennas it has, which the chip's one-time programmable memory says |
| Boot | Its ROM fetches the firmware from the host's memory. From the reset to the last of its settings takes 630 ms. The firmware is lost in each reset |

## Intel firmware

[intel.cpp](bluetooth/intel.cpp) loads an Intel controller's firmware through its transport
before Sapphire starts, by one of two sequences, and
[intel_firmware.h](bluetooth/intel_firmware.h) reads the files and the controller's answers apart
from any transport, so that the `bluetooth transport` test checks them on the build machine. Each
`.sfi` file is the signed header the bootloader checks and then the firmware as embedded commands,
which go to the bootloader in Secure Send (`0xFC09`) fragments of at most 252 bytes, each a type
and a run of whole commands a multiple of four bytes long, as Linux's btintel and Bumble's Intel
driver split them. Both sequences end by sending the `.ddc` file's records, each with `0xFC8B`,
and Intel Set Event Mask (`0xFC52`) with Linux's mask, `0x0c87`, so that the controller reports
its fatal and system exceptions as vendor events, which the driver logs. When the loader finds
operational firmware running, as a USB controller's is after a reload of the driver, it sends only
the event mask, as Linux does. A controller whose firmware will not load is left alone.

The 9260's sequence, read from iwmbtfw and checked against BTstack's `chipset/intel` and the Linux
trace, for the controllers that answer Read Version in its older form, hardware variants `0x0b`,
`0x0c` and `0x11` to `0x14`:

1. Read Version (`0xFC05`) without parameters. Firmware variant `0x06` means the bootloader is
   running. `0x23` means operational firmware, and the download is skipped, as Linux skips it. The
   operational firmware also answers the TLV form below, but Linux uses the older form for this
   hardware variant, and so does the loader.
2. Read Boot Params (`0xFC0D`).
3. Secure Send the `.sfi` file's RSA header, and then its commands. While the bootloader runs,
   these go out on the bulk OUT endpoint and events can come back on bulk IN.
4. Wait for vendor event `0xFF` with sub-code `0x06`, which says the download finished.
5. Intel Reset (`0xFC01`) with the boot address taken from the file's Write Boot Params command.
   It gets no Command Complete. Wait for vendor event `0xFF` with sub-code `0x02`, which says the
   firmware booted.
6. Read Version again, then the `.ddc` records and the event mask.

The sequence for the controllers integrated in Intel's chipsets from BlazarI on, hardware variants
`0x1e` to `0x23`, read from Linux's btintel (`btintel_bootloader_setup_tlv`) and checked against
the XPS 13's trace:

1. Read Version with parameter `0xff`, which answers with type, length and value records: the
   CNVi's and CNVr's types and steps, the hardware variant, the image running (bootloader,
   intermediate loader or operational firmware), its secure boot engine and locks, and from the
   intermediate loader on, a firmware ID.
2. From the bootloader, Secure Send the intermediate loader, `ibt-<cnvi>-<cnvr>-iml.sfi`, where
   each of `<cnvi>` and `<cnvr>` is a type and step as four hex digits with their bytes swapped.
   The file has an RSA header and then an ECDSA one, and the bootloader takes the one its secure
   boot engine checks, ECDSA for engine type 1 and RSA for 0, followed by the commands after both
   headers. Wait for vendor event `0x06`, whose first byte is zero when the bootloader accepts the
   file, then send Intel Reset with the file's boot address and wait for vendor event `0x02`.
3. Read Version again. From the intermediate loader, set the drive strength of the controller's
   link to its radio (`0xFC0A`) from the machine's `UefiCnvCommonDSBR` UEFI variable, or turn it
   off where the machine has none, as Linux does for a BlazarI or BlazarIW of CNVi step 1 and for
   later variants.
4. Send and boot the operational firmware the loader's firmware ID names,
   `ibt-<cnvi>-<cnvr>-<id>.sfi`, as in step 2.
5. The `ibt-<cnvi>-<cnvr>-<id>.ddc` records, Read Version to check that the operational firmware
   runs, and the event mask.

Linux also loads Intel's unlocker first where a controller's API lock is on and the file exists,
but linux-firmware has none, and the loader does not look for one. After the DDC, Linux reads the
firmware's offload use cases and its sequencer's status, which the loader leaves out, and on a
machine with a `BRDS` method sends its SAR limits, which this machine lacks.

## The PCIe transport

[intelpcie.cpp](bluetooth/intelpcie.cpp) reaches a controller integrated in an Intel chipset, such
as the XPS 13's BlazarIW, over PCIe. Its layouts and sequences are Linux's btintel_pcie's, and none
of its code ([XPS 13 decisions](xps13-proposal.md#decisions)). What it shares with
[Broadcom's](#the-broadcom-transport) is in [pcie.cpp](bluetooth/pcie.cpp): claiming the function,
mapping its windows and programming its interrupt.

- **Memory.** One allocation the controller reaches: a page holding the transmit and receive
  descriptors, the four index arrays and the context information, at btintel_pcie's offsets, then
  a 4 KB buffer for each of the 32 transmit and 64 receive descriptors. The context names the
  rings and the index arrays, and the host writes its address to the controller before starting
  it.
- **Packets** carry a four-byte type before them: command 1, ACL data 2, SCO 3, event 4, ISO 5.
  One goes out in the next transmit descriptor's buffer, and the host rings the transmit doorbell
  with the new head. They go one at a time, each once the controller completed the one before,
  within 500 ms, as Linux sends them. The host keeps all but three receive buffers with the
  controller, Linux's margin against a race in its firmware, and gives one back for each it takes.
  A received buffer starts with an 8-byte header whose first field is the packet's length.
  Vendor event `0x97`, the firmware's diagnostics, is dropped.
- **Interrupts.** One MSI-X vector carries the causes Linux unmasks: a transmit completion, a
  receive, the alive interrupt, a hardware exception and a firmware debug trigger. The handler
  reads and clears the causes, acknowledges the interrupt, handles them in Linux's order, and
  clears the vector's automask.
- **The alive interrupt** says the controller reached a boot stage or power state, which its boot
  stage register then says. Starting the controller waits for it, as do Intel Reset and HCI Reset
  once the controller has taken them, and each move to or from D3. After either reset, and on the
  way back from D3, the controller starts its rings afresh, so the handler zeroes the index arrays
  and gives the receive buffers again before anything waiting on it runs, as Linux's does.
- **Starting** is the shared hardware reset of the Bluetooth function (the function and its MAC
  stopped, its bus master disconnected, a software reset, and the boot stage reading zero), the
  causes routed to the vector and unmasked, the context's address written, 50 ms for a BlazarIW's
  reset to finish, and then the function and its MAC enabled, which starts the ROM's bootloader.
  Binding resets the controller, and each bring-up starts it unless its operational firmware runs
  healthy. A bring-up that fails starts the controller and loads its firmware once more, as Linux
  retries its setup.
- **The loader** ([Intel firmware](#intel-firmware)) sends through the same rings, its DSBR value
  read from the machine's `UefiCnvCommonDSBR` variable through the Acpi service when the driver
  binds. Intel Reset returns once the alive interrupt says the controller started the image. Once
  the operational firmware says it booted, the host moves it to D0 through the sleep control
  register and waits for the alive interrupt; the intermediate loader has no such step.
- **Suspend to idle** asks the controller into D3hot through the sleep control register, waits up
  to 200 ms for the alive interrupt, and reads the boot stage's D3 bit, three times at most, as
  Linux does. Resume programs the MSI-X vector again, since its table is in the controller's
  registers, asks for D0 the same way, and gives the receive buffers again. Packets Sapphire sends
  meanwhile wait, and go out after.
- **Suspend to RAM** asks for D3cold, which loses the controller's state, so resume starts the
  controller, loads its firmware again and hands Sapphire the bonds it held, as after a USB
  resume. A resume after a suspend to idle does the same if the controller did not enter D3hot or
  does not come back.
- **Faults.** A hardware exception, an abort or lockdown in the boot stage, an HCI Hardware Error
  event, or a packet the controller does not take while Sapphire runs ends Sapphire's transport.
  The driver then starts the controller, loads its firmware again and hands back the bonds, unless
  it did so less than 5 s before, when the controller is left off, as Linux allows one recovery in
  that window. A fault during a bring-up fails that bring-up.

Not built: Linux's product reset, which it uses for Hardware Error code `0x13`, through the ACPI
`_DSM` and `_PRR` methods, and which resets the Wi-Fi half too, so the Acpi service should own it
([XPS 13 proposal](xps13-proposal.md#bluetooth)); its function level reset, where the driver uses
the function's own reset instead; waking the machine from a peer; and the firmware's debug buffers
and mailbox data, which the driver only logs at `debug`.

## The Broadcom transport

[broadcom.cpp](bluetooth/broadcom.cpp) reaches the Bluetooth half of the Broadcom card in an Apple
silicon Mac over PCIe. It is adapted from Linux's hci_bcm4377, which Asahi Linux wrote, under that
file's MIT license. [broadcom_rings.h](bluetooth/broadcom_rings.h) lays out the rings and
[broadcom_firmware.h](bluetooth/broadcom_firmware.h) names the files and makes the commands that
set the controller up, both apart from any device, so that the `bluetooth transport` test checks
them on the build machine.

- **Starting** always begins with [the bus resetting the function](README.md#resetting-a-function),
  since running firmware cannot be replaced. The host then points the function's windows at the
  chip's registers, waits 100 ms, without which the chip fails, and gives the ROM the address and
  size of the firmware. The chip's stage register says when the firmware runs. In two more steps,
  which the link register says, the firmware gets ready and then takes the address of the *context*,
  which says where the rings are.
- **Settings.** Before Sapphire starts, the host sends the calibration Apple measured for this
  Mac's radio, from the devicetree, the board's settings, from the firmware's second file, and the
  controller's address, also from the devicetree. The chip has an address of its own that is the
  same in every one of its kind. A controller the devicetree does not describe is declined.
- **Rings.** The host puts an entry for each packet in a *transfer ring* and rings a doorbell, and
  the controller answers in a *completion ring*. There is a pair for control messages, commands and
  events, data, and voice. Those but the first are made by messages on the control ring. What the
  controller sends is an entry in a completion ring as well, and for data, a buffer the host gave it.
  Each ring has 128 entries, of which the host uses 15 at a time for what comes from the
  controller.
- **Memory.** The rings, and the firmware while the ROM fetches it, are below the 4 GB line of the
  controller's addresses, since it reaches one window of them.
- **The interrupt** is a single MSI, and says only that there is something to look at: the two
  registers, and each completion ring.
- **What the controller gets wrong.** It says it has LE Coded, which does not work, and it puts
  flags of its own in the reserved bits of an extended advertising report's PHYs. The driver
  corrects both on the way to Sapphire, whose scans and connections then use the PHYs the
  controller has ([Building Sapphire](#building-sapphire)).
- **Suspend to idle** tells the firmware to be quiet, and resume tells it to go on and looks at what
  came meanwhile. Firmware that is gone by then is loaded again, and Sapphire gets the bonds it
  held, as after a USB resume.
- **Faults.** The firmware leaving its running stage and an HCI Hardware Error event end Sapphire's
  transport, and the driver starts the controller again under [Intel's](#the-pcie-transport) limit
  of once in 5 s.

## The mouse

The Logitech MX Master 3S is an LE-only mouse, using HID over GATT. This is from the Linux trace
of it reconnecting after Linux had paired it:

- **Identity.** A static random address. Its PnP ID gives USB vendor `046d`, product `b034`,
  version 3.
- **Bond.** From LE Secure Connections: the long-term key reaches the controller with a zero EDIV
  and Rand. Linux keeps a long-term key and an identity resolving key for it.
- **Reconnection.** When it wakes, the mouse sends directed advertisements (`ADV_DIRECT_IND`) to the
  host's public address, and the host connects. A host sees them only while it scans. Linux scans
  passively for 30 ms in every 60 ms, and its link was encrypted 0.11 s after the advertisement
  it saw.
- **Connection.** Its Peripheral Preferred Connection Parameters ask for a 7.5 to 11.25 ms
  interval, a peripheral latency of 44 and a 2.16 s supervision timeout. Linux connects at 7.5 ms,
  and a moving mouse then sends a report about every 8 ms. The ATT MTU stays at the mouse's 23. Its
  link layer has the 2M PHY but not data length extension, and the connection stayed on the 1M
  PHY.
- **Subscriptions kept with the bond.** The mouse keeps its input reports' Client Characteristic
  Configuration with the bond, so it sends reports as soon as the link is encrypted, before the
  host has looked at its services.
- **A GATT client too.** It reads the host's device name and Device Information PnP ID. Sapphire's
  GATT server answers; a Device Information service is ours to add if the mouse turns out to need
  one.

Its services:

| Handles | Service | What the host uses |
|---|---|---|
| `0x0001`–`0x0007` | Generic Access | Device Name, Peripheral Preferred Connection Parameters |
| `0x000a`–`0x000d` | Generic Attribute | Service Changed |
| `0x000e`–`0x001a` | Device Information | PnP ID |
| `0x001b`–`0x001e` | Battery | Battery Level, notified |
| `0x001f`–`0x0035` | HID | HID Information (HID 1.11, remote wake, normally connectable), a 97-byte Report Map, input report 2 at `0x0028`, input and output report `0x11` at `0x002c` and `0x0030`, and Protocol Mode, in report mode |
| `0x0036`–`0x0042` | Logitech (`0xfd72`) | |
| from `0x0043` | Logitech (`00010000-0000-1000-8000-011f2000046d`) | |

The Report Map has two application collections:

- **The mouse, report 2:** 16 buttons, X and Y as 12-bit relative values from −2047 to 2047, the
  wheel in 8 bits, and the thumb wheel in 8 bits as Consumer AC Pan. The trace has buttons 1 to 5.
- **Vendor page `0xff43`, usage `0x0202`, report `0x11`:** 19 bytes in each direction, carrying
  Logitech's HID++ 2.0. On every connection, Linux's `hid-logitech-hidpp` finds the hi-res wheel
  feature (`0x2121`) through it and switches the wheel to high resolution, after which the wheel
  counts fifteenths of a notch. It also reads the battery (`0x1004`).

## Decisions

### Port Sapphire as the host stack

The controller runs the radio and the link layer. The host runs the rest: the HCI protocol to the
controller; L2CAP channels; the security manager, which pairs devices and derives their keys; ATT
and GATT, through which LE devices describe themselves; SDP for Classic devices; GAP's discovery,
connection and bonding rules; and the profiles, of which HID is the first. Like an 802.11 stack,
that is far larger than the part this project cares about. Its pairing and L2CAP edge cases are
also where Bluetooth stacks fail to interoperate.

What the open-source landscape offered on 2026-11-13:

| Stack | License | Classic | LE | HID host | Fit |
|---|---|---|---|---|---|
| [Pigweed `pw_bluetooth_sapphire`](https://pigweed.dev/pw_bluetooth_sapphire/docs.html) (Fuchsia's host stack) | Apache-2.0 | yes | yes | none | C++, written to be embedded. The embedder supplies a controller transport and an async dispatcher. Certified against Core 5.0; ships in Nest Hubs |
| [Apache NimBLE](https://github.com/apache/mynewt-nimble) | Apache-2.0 | no | yes | none | Small C with a porting layer. Without Classic, the host would need a second stack later |
| [Zephyr host](https://github.com/zephyrproject-rtos/zephyr/tree/main/subsys/bluetooth/host) | Apache-2.0 | experimental | yes | Classic, experimental | Built on Zephyr's kernel objects throughout |
| [BTstack](https://github.com/bluekitchen/btstack) | BSD-3 plus a non-commercial clause | yes | yes | Classic and HOGP | The quickest route to a mouse, but its fourth clause restricts use to personal benefit, so it is not open source |
| [Android / Floss](https://android.googlesource.com/platform/packages/modules/Bluetooth/) | Apache-2.0 | yes | yes | Classic and HOGP | Needs libchrome, abseil, protobuf, flatbuffers, Rust with cxx, and more |
| [ESP-IDF Bluedroid](https://github.com/espressif/esp-idf/tree/master/components/bt) | Apache-2.0 | yes | yes | `esp_hidh`, both | A fork of Android's older stack on FreeRTOS. Useful as a HID reference |
| FreeBSD netgraph, NetBSD netbt, Haiku | BSD, MIT | yes | scanning only | Classic (bthidd, bthidev) | In-kernel, Classic only, with no SMP or GATT |
| BlueZ | GPL-2.0 | yes | yes | both | A reference for reading only: btmon's decoding, and btusb's and btintel's handling of the hardware |

The choice is Sapphire, from a shallow submodule of Pigweed at a pinned commit, built by Meson.
It covers every layer the mouse needs, and every layer later work needs:

- HCI.
- L2CAP, including ERTM and LE credit-based channels.
- The security manager, with legacy pairing and LE Secure Connections.
- Classic secure simple pairing.
- SDP client and server.
- GAP for both transports, including resolving private addresses with stored IRKs.
- GATT client and server.
- SCO and ISO.

It also has its own controller fakes and a large unit test suite. Bonding data is handed to the
embedder to persist, which suits a driver that keeps nothing across boots.

The costs:

- **No public API.** Sapphire's documentation says so. Fuchsia's own embedding, its FIDL servers
  over `gap::Adapter` and `gatt::GATT` (`pw_bluetooth_sapphire/fuchsia/host/fidl`), lives in the
  same tree and is maintained with it. Ours would be the same layer over Cap'n Proto, and it
  breaks only when Fuchsia's does.
- **Pigweed comes with it.** About 25 Pigweed modules, plus [Emboss](https://github.com/google/emboss),
  whose Python compiler generates the HCI packet views at build time. Pigweed's facades need
  backends for logging, assertions, the clock, the async dispatcher and cryptography, and Sapphire
  builds with Bazel and GN only. [Building Sapphire](#building-sapphire) says how this tree does
  it.
- **Size.** About 70,000 lines without tests, most of which the mouse doesn't exercise.
- **A possible rewrite.** Fuchsia has a design in review ("Sunstone") for a host stack in Rust. If
  it replaces Sapphire, the C++ stack moves to maintenance and we keep a pinned copy.

The HID host profiles are ours. Pigweed has none, and Fuchsia's Classic HID profile is unfinished
Rust. They are small on top of Sapphire:

- **HID over GATT (HOGP)** reads a Report Map and subscribes to Input Report characteristics.
- **Classic HID (HIDP)** opens two L2CAP channels (PSMs `0x11` and `0x13`) and reads the
  descriptor from the device's SDP record.

`esp_hidh` and Android's `bta_hh` are Apache-licensed references for both.

The Intel loader is ours too. It is written from iwmbtfw (BSD-2-Clause), with Linux's btintel as
a reference for reading only.

### Building Sapphire

[sapphire/meson.build](bluetooth/sapphire/meson.build) builds Sapphire's host library, every
layer from the HCI transport to GAP, from three shallow submodules:

- **`external/pigweed`**, Pigweed at a commit of its main branch, since Pigweed has no releases.
  Besides Sapphire, the library compiles the few sources of the Pigweed modules it reaches that
  are not headers alone: allocators, strings, multibuf and the heap dispatcher.
- **`external/emboss`**, at Emboss's latest release. [tools/emboss.py](../tools/emboss.py) runs
  its compiler on the HCI, L2CAP and ATT definitions in `pw_bluetooth`, with the tree's own
  clang-format in place of the PyPI package Emboss looks for.
- **`external/googletest`**, at GoogleTest's latest release, for the tests.

The backends Pigweed leaves to an embedder are in [sapphire/](bluetooth/sapphire):

- **Logging and assertions** go through one function, `desktop_pigweed_log`, which writes to the
  system log in the driver and to standard error on the build machine, and ends the program for a
  fatal line. `PW_CHECK` is pw_assert_log's, and `PW_ASSERT` is the same with "ASSERT" in its
  message.
- **Cryptography** ([crypto.cpp](bluetooth/sapphire/crypto.cpp)) is AES-128, AES-CMAC and P-256
  Diffie-Hellman over OpenSSL's EVP interfaces, which are the same in OpenSSL 3 and 4. An imported
  key is checked, so a peer's point that is not on the curve is refused, as the security manager
  requires.
- **The clock** is pw_chrono_stl's, the C++ library's `steady_clock`.

Sapphire's files this tree changes are patched into the build directory, never the submodule,
each by patches in [sapphire/patches](bluetooth/sapphire/patches), applied in order, that say why
at their tops. A patched source, test or test fake replaces Sapphire's in the build. A patched
header is written by [tools/patch-header.py](../tools/patch-header.py) beneath an include
directory of the build, at the path its includes name, which goes ahead of Sapphire's own on every
target's include path. That directory is named for the set of patched headers, so that patching
another header, or no longer patching one, rebuilds everything compiled against them; ninja would
otherwise keep objects built against the header it shadows.

- `host-buffer-size.patch` fixes a one-byte field Sapphire writes 1024 into while it brings up a
  controller that supports HCI_Host_Buffer_Size, which Sapphire's tests do not reach.
- `connection-updates.patch`, with `low-energy-connection-header.patch`, sends one LE Connection
  Update at a time, the newest asked for meanwhile waiting for the one in progress, since the
  laptop's Intel controller drops an update sent during another while reporting it pending. As
  central, Sapphire updates only to parameters the peripheral prefers, leaving those it connected
  with otherwise, as Linux does, where it updated to its defaults of 50 to 70 ms. Just after
  pairing, its update to the defaults crossed the MX Master 3S's request for 7.5 ms, and the
  pointer moved at 67.5 ms until the mouse asked again half a minute later.
  `connection-updates-tests.patch` changes Sapphire's tests to match and adds one for the wait.
- `accept-list.patch`, with `low-energy-discovery-manager-header.patch` and
  `accept-list-adapter.patch`, filters passive scans through the controller's Filter Accept List
  ([Reconnection](#reconnection)), and runs a filtered scan until it is stopped.
  `accept-list-tests.patch` tests it, against Sapphire's fake controller, which
  `fake-controller-accept-list.patch` and `fake-controller-header.patch` give an accept list, and
  `accept-list-adapter-tests.patch` changes an adapter test that waited for the scan period.
- `auto-connect-retry.patch`, with `low-energy-connection-manager-header.patch`, connects again
  to a bonded peer whose connection failed, after a delay ([Reconnection](#reconnection)).
  `auto-connect-retry-tests.patch` and `auto-connect-retry-adapter-tests.patch` test it, the
  second through the background scan.
- `connection-complete.patch` takes a Classic connection that failed as a failure when its event
  gives a handle that is out of range, which ended the driver, and `event-status-header.patch`
  keeps the error such an event reports, on which Sapphire's retries depend. A handle means
  something only on success. `connection-complete-tests.patch` tests both.
- `inquiry-cancel.patch` cancels the inquiry once no scan wants it, where Sapphire let it run for
  up to 10 s, and `inquiry-cancel-complete.patch` completes the Inquiry command then, since the
  controller sends no event for it. `connect-alone.patch` and `connect-before-names.patch`, with
  `command-channel-header.patch`, keep a Classic connection apart from inquiries and name requests
  ([Audio devices](#audio-devices)). `inquiry-cancel-tests.patch` and
  `command-channel-tests.patch` test them.
- `voice-unpaced.patch` opens the channel for voice on every controller with room for it, without the
  flow control Sapphire asks of one, since the driver sends as fast as it receives.
  `voice-transparent.patch` tells the transport that voice the driver encodes itself is mSBC, by
  which USB chooses how much of the bus to take. `voice-unpaced-tests.patch` and
  `voice-transparent-tests.patch` test them.
- `controller-phys-scanner.patch`, `controller-phys-connector.patch` and
  `controller-phys-adapter.patch`, with `extended-low-energy-scanner-header.patch` and
  `low-energy-connector-header.patch`, scan and connect on the LE PHYs the controller says it has,
  where Sapphire asked for LE Coded of every controller with extended advertising.
  `controller-phys-tests.patch` tests them, with `controller-phys-fake.patch` for a simulated
  controller that is asked for fewer PHYs.

It is C++23, as the system's programs are. On the build machine, `meson test --suite sapphire`
builds and runs Sapphire's own tests, one program per layer as upstream builds them, and pw_crypto's
tests of crypto.cpp, which hold the specification's vectors. They need OpenSSL there,
Homebrew's `openssl@4` on a Mac or Ubuntu's `libssl-dev`, and are left out without it.

### One driver, every controller

`Bluetooth` (`drivers/bluetooth`) is a bus driver. Each controller it is offered gets a
transport, a Sapphire adapter and the HID profiles. As Xhci does, one process drives every
controller it binds.

```text
Xhci ── usb-class:e0:01:01 ───────────────┐
PciBus ── pci:8086:4d76 ──────────────────┤
                                          v
VirtioConsole ── virtio-console:<name> ──> Bluetooth: transport (USB, PCIe or H4), Intel loader,
                                          │  Sapphire, HID host profiles
                    hid:… hid-collection:… │                    │ bluetooth/0
                                          v                    v
                                     HidPointer       bluetooth service: devices, keys,
                                          │ pointer              bar item, `bt`
                                          v
                                      compositor
```

- **Transports.** Each implements Sapphire's `pw::bluetooth::Controller`. The driver tells them
  apart by the device's identifiers.
  - [h4.cpp](bluetooth/h4.cpp) is H4, HCI as a byte stream with a type byte before each packet,
    over a [serial port](serial.capnp): QEMU's, and later a UART-attached controller's.
  - [usb.cpp](bluetooth/usb.cpp) is the HCI USB transport, the laptop's: it takes an interface of
    class `e0:01:01` with an interrupt IN and a bulk IN and OUT endpoint, and declines the
    controller's voice interface, which shares the class. Commands go out as class requests on the
    control endpoint, events arrive on the interrupt endpoint a packet at a time, and ACL data
    goes out on bulk OUT and arrives on bulk IN, read with a [patient](usb.capnp) transfer, which
    waits for data with no deadline and holds up no other endpoint
    ([Device removal and USB](README.md#device-removal-and-usb)).
    [reassembler.h](bluetooth/reassembler.h) joins events and ACL packets across the transfers
    that carry them. Voice crosses the interface after it ([usbvoice.cpp](bluetooth/usbvoice.cpp)),
    on [streams](README.md#streams) both ways, in an alternate setting chosen for the codec and
    held only while there is voice. A packet that loses a part on the bus is given on as one with no
    data, and the next is found by the voice link's handle.
  - [intelpcie.cpp](bluetooth/intelpcie.cpp) is Intel's PCIe transport, for the controllers
    integrated in its chipsets: rings in host memory, doorbells and one MSI-X vector
    ([The PCIe transport](#the-pcie-transport)).
  - [broadcom.cpp](bluetooth/broadcom.cpp) is Broadcom's, for the controller in an Apple silicon
    Mac's wireless card, and loads its firmware itself
    ([The Broadcom transport](#the-broadcom-transport)).
  - [intel.cpp](bluetooth/intel.cpp) loads Intel's firmware through the transport before
    Sapphire starts ([Intel firmware](#intel-firmware)). Each transport is its link
    ([intel.h](bluetooth/intel.h)): the USB transport sends Secure Send on the bulk OUT endpoint,
    and until the firmware boots reads bulk IN as events, as a bootloader answers there.
- **One thread.** Sapphire is not thread-safe, so [dispatcher.cpp](bluetooth/dispatcher.cpp) runs
  its tasks on the driver's executor, the thread its RPC and transports run on, with one timer
  armed for the earliest. pw_async's task is the driver's own
  ([sapphire/system](bluetooth/sapphire/system)), since pw_async_basic's admits only its own
  dispatchers.
- **The class.** Each controller is `bluetooth/<n>`, through [bluetooth.capnp](bluetooth.capnp):
  what the controller is, scanning, pairing and the passkeys it waits on, the devices it serves,
  its bonds, forgetting a peer, and turning it off and on ([Mechanism in the driver](#mechanism-in-the-driver-policy-in-a-bluetooth-service)).
- **Off and on.** Turning a controller off resets it, which ends its scans and drops its links,
  withdraws its peers' devices and drops Sapphire's transport, GATT and adapter, and with them
  every bond. Turning it on makes them afresh, as binding does. The transport's link to the
  controller stays: each transport reads and writes for as long as the driver has the device, and
  drops what arrives while no Sapphire transport is lent it.
- **Suspend** keeps a serial controller's state, since its port keeps its bytes. Waking resets a
  USB controller, an Intel one back to its bootloader, so on resume the driver brings it up again
  as it would turn it off and on, without the reset, loading the firmware again, and hands
  Sapphire the bonds it held, so its peers reconnect under devices published anew. That path runs
  only on the laptop ([On the laptop](#on-the-laptop)). A PCIe controller sleeps with its firmware
  loaded through a suspend to idle, Intel's in D3hot, and is brought up the same way after a suspend
  to RAM ([The PCIe transport](#the-pcie-transport), [the Broadcom
  transport](#the-broadcom-transport)).
- **Why not a transport driver beneath a host driver**, as I2C HID sits beneath AmdMp2: an HCI
  transport has exactly one client, the host stack, so a separate process would add an RPC hop
  per packet and a protocol with nothing else to serve. If a raw HCI user ever appears, such as a
  monitor, it gets an interface then.
- **The HCI dump.** With `bthci=1` on the boot command line
  ([commandline.md](../library/commandline.md)), the driver logs every packet passing between
  Sapphire and the transport, with the time it passed, and
  [tools/btsnoop.py](../tools/btsnoop.py) turns a captured or [kept](../services/output.md#kept-logs)
  log into a btsnoop file, which Wireshark, `btmon -r` and Bumble's `bumble-show` read, to compare
  with Linux's traces. The Intel loader's packets come before Sapphire and are not in it; the
  loader logs each step. The dump holds the keys pairing exchanges, so it is off by default.
- **The Device Manager's rule decides the shape.** Only a driver whose manifest says `bus` can
  publish devices. That is how the HID devices it reaches become devices other drivers bind.

### The HID layer carries Bluetooth HID

A paired HID peer is published under its controller as a [`HidDevice`](hid.capnp) for each of
its functions, with the identifiers and names every HID transport uses
([HID devices](i2c.md#hid-devices)): `<controller>/<address>` for a peer that is one function, and
`<controller>/<address>/<page>:<usage>` for each function of one that is several, as the
MX Master 3S is a mouse and a HID++ collection, and the M720 a keyboard as well. Class drivers
claim collections, so nothing above the transport knows a device is Bluetooth. Each function also
has a `hid` name, which the controller's provider serves to programs
([Programs](i2c.md#programs)).

- **HOGP** ([hogp.cpp](bluetooth/hogp.cpp)). The Report Map is the descriptor. Input Report
  notifications become `read`'s reports, with the report ID from each characteristic's Report
  Reference descriptor put in front when the map declares IDs, since HOGP leaves it out. The vendor,
  product and version come from the Device Information service's PnP ID, and are zero without one.
  Output reports, such as a keyboard's [lights](README.md#keyboard-lights), are writes to the
  Report characteristics whose Report Reference says output, as a write request where the
  characteristic takes one. The last of each ID is kept and written again each time the peer
  connects, since it comes back from a disconnection with its lights out. Feature reports would be
  characteristic reads and writes too; until a device needs them, `getFeature` and `setFeature`
  fail with `kUnexpected`.
- **The battery.** A peer with a Battery service, as HOGP asks a HID device to have, has its Battery
  Level read once its input reports are subscribed to on each connection, and followed through
  its notifications while it stays connected. `devices` gives it, and a change counts as a change
  to the peers, so the service and the bar follow it; while the peer is disconnected it is unknown.
  A peer with more than one Battery service, as a split keyboard may have, gives its first.
- **HIDP**, proposed with [Classic HID](#later). The SDP record's HID descriptor list is the
  descriptor. Input reports arrive on the interrupt channel, and features go through GET_REPORT
  and SET_REPORT on the control channel.
- **A bonded device stays published while it is disconnected.** Reads wait across the gap, and the
  pointer keeps one name through every sleep and wake. Otherwise the device would get a new name
  at each reconnection, since names are never reused in a boot. The report map and identity are
  read once and kept, as HOGP expects of a bonded host, so a reconnection only discovers the HID
  service and subscribes again. While the driver keeps nothing across boots, that lasts a boot.
- **Reports before discovery are lost.** Sapphire looks at a peer's services afresh on each
  connection and drops notifications from services it hasn't discovered, while the MX Master 3S
  sends reports from the moment of encryption. So the first motion after each wake is lost while
  the HID service is discovered. Linux's check of its cached copy of the mouse's services took
  0.39 s at the mouse's interval, and discovering the HID service needs a similar number of
  exchanges. Subscribing at once from handles kept with the bond is a Sapphire change, under
  [Later](#later).

The class drivers on the HID layer, `HidPointer` and `HidKeyboard`, already serve USB and I2C
([HID devices](i2c.md#hid-devices)), and `HidDevice.read` gives each report's arrival time,
which `PointerEvent.time` carries. A Bluetooth transport gives the time its driver received the
report from the controller.

### Mechanism in the driver, policy in a bluetooth service

The driver keeps no state across boots, nor across turning a controller off. For each controller
it publishes `bluetooth/<n>`, whose interface in [bluetooth.capnp](bluetooth.capnp):

- **Describes** the controller, and **scans** for a fixed time: actively for LE peers, and by an
  inquiry for Classic ones.
- **Pairs** with a peer a scan heard, and lists the **devices** it serves.
- **Hands out passkeys**, as a long poll, for the pairings waiting on the person, and takes their
  **answers** ([Pairing](#pairing)).
- **Hands out bonds**, as a long poll that answers whenever one is made, changed or forgotten, with
  every bond the controller holds: each peer's identity address, its long-term keys, identity
  resolving key and signature key, or a Classic peer's link key and class of device, and how the
  pairing protected them.
- **Restores bonds** handed back, so each peer reconnects without pairing again, and its device is
  published when it first connects.
- **Forgets** a peer: disconnects it, withdraws its device and drops its bond.
- **Turns the controller off and on.**
- **Hears service data** that peers advertise for the 16-bit UUIDs a caller names, with a scan of
  its own ([Passkeys from a phone](#passkeys-from-a-phone)).

The proposal adds:

- **Discovery:** peers found, as a long poll, the way `WirelessNetworks.status` works.
- **Connections:** connect and disconnect.

The policy is the bluetooth service, `BluetoothDevices` ([bluetooth.cpp](../services/bluetooth/bluetooth.cpp)),
reached by opening `bluetooth` and speaking
[bluetoothdevices.capnp](../services/bluetooth/bluetoothdevices.capnp). It starts at boot and
follows the `bluetooth` class, as the wireless service follows radios:

- **Devices** are the `system.bluetooth` settings domain
  ([settings.json](../services/bluetooth/settings.json)): each device's identity address, the
  controller it paired with, its name, and whether it connects automatically, with `off` for
  Bluetooth as a whole.
- **Keys** are the key agent's, behind `keys:bluetooth`, which only this service declares: each
  bond as the driver gives it, by controller and peer address
  ([Bluetooth bonds](../services/keys.md#bluetooth-bonds)).
- **Passkeys** are shown on the Policy service's pairing sheet, behind `policy:bluetooth`, which
  only this service declares. The service follows each controller's `prompts`, asks
  `Policy.pairDevice` for each, answers the controller with what the person chose, and closes the
  sheet with `Policy.endPairing` once the pairing no longer waits ([Pairing](#pairing)).
- **Keeping bonds.** The service follows each controller's `devices`, whose generation counts
  bonds made and changed, and keeps every bond the controller holds that the key agent does not
  hold as it is, adding the device to the settings. Its `pair` keeps the bond before it replies.
- **Handing them back.** When a controller comes up, at boot or when Bluetooth is turned on, and
  whenever the settings change, which covers the user volume holding the settings and the key
  store appearing after boot, the service reads the key agent's bonds and restores each one whose
  device the settings list for that controller and let connect. A device removed from the
  settings by hand stops connecting from the next time its controller comes up; forgetting it
  through the service drops it at once.
- **Off** turns every controller off, and on again brings each up and hands it its bonds.
- **Forgetting** has every controller that is up forget the device, and drops its keys and its
  settings. A device forgotten is not kept again until it is paired again, since a list of bonds
  a controller gave before it forgot one can arrive after.
- **The `bt` command** ([bt.cpp](../apps/bluetooth/bt.cpp)) speaks to the service: on its own it
  lists the controllers and the paired devices, whether each is connected, as what device and with
  what battery; `bt scan` lists what a controller hears, the strongest first, with each device's
  address as `bt pair` takes it, which pairs with it, showing a passkey as the bar does;
  `bt connect` and `bt disconnect` [connect to an audio device](#audio-devices) and disconnect it;
  `bt forget` forgets a device; and `bt off` and `bt on` turn Bluetooth off and on.

### The bar item

The service publishes Bluetooth on the bar as `bar.bluetooth`, a
[bar item](../library/bar/README.md) described by [item.h](../services/bluetooth/item.h):

- **The icon** is the Bluetooth rune, gray while nothing is connected and struck through while
  Bluetooth is off. It is absent without a controller. Its tooltip names the connected devices, or
  says why there are none.
- **Its menu** turns Bluetooth off and on, and lists the paired devices, each saying whether it is
  connected, with its battery's charge when it is and gives one, and opening a menu of its own with
  its address, its battery and Forget This Device, and for an [audio device](#audio-devices)
  Connect or Disconnect. That menu stays open to say what came of either. The tooltip gives each
  connected device's battery too.
- **Pair a Device…** opens the pairing menu, which scans for six seconds each time it is shown
  (the Shell tells the item which menu it shows) and lists what the driver can pair with, strongest
  first: devices that accept a connection, give a name, and say they are HID devices, by their
  appearance or by listing the HID service (`0x1812`), as HID over GATT asks them to, or audio
  devices, by their class of device, without those already paired. The driver serves only those, so
  phones and watches are left out, as are devices that give only a name, such as the ceiling fans near the laptop, which
  advertise nothing else. Choosing one pairs with it as `bt pair` does; the menu stays open, saying
  it is pairing and then what happened, and a keyboard's passkey appears on the
  [pairing sheet](#pairing), never in the menu. A HID device that advertises neither can still be paired
  with `bt pair`, by the address `bt scan` shows.

Choosing a device is the person asking for the pairing, which [Pairing](#pairing) requires.

### Reconnection

Sapphire connects to a bonded LE device it hears advertising while a passive scan runs, and the
driver [serves the link again](#pairing). The driver keeps that background scan running while a
bonded peer it serves is disconnected, and ends it once every one is connected, so the radio
listens only while there is something to hear.

The scan costs the processor nothing until a bonded device advertises. It reports only the bonded
peers, through the controller's Filter Accept List, as Linux's does, so advertisers nearby, such
as phones, watches and earbuds, never reach the driver, except while a program listens for
[passkeys from a phone](#passkeys-from-a-phone). `accept-list.patch` adds the filter to
Sapphire, whose passive scan reported every advertiser and dropped all but known peers in the host
(a TODO in its source):

- Before a passive scan starts, the list is written with the identity addresses of the bonded LE
  peers, if they changed since it was last written, and the scan uses the filtered policy. A bond
  made while the scan runs restarts it, so a device just paired is heard when it next advertises.
  An active scan, as `bt scan` runs, stays unfiltered.
- The filtered scan runs until it is stopped, as Linux's does. Sapphire restarts its other scans
  every 10.24 s, so that the controller's duplicate filter, which reports each advertiser once a
  scan, reports them again; each restart is three commands and their events, which would wake the
  driver and Xhci every 10.24 s while the mouse is away. Hearing a bonded peer connects to it,
  which pauses the scan, and it starts again afterwards with the filter clear.
- A controller that refuses the list, as one without room for every bonded peer would, scans
  unfiltered, as before, and restarts with the period.
- A connection to a bonded peer that fails or times out, as one did when the laptop tried the
  MX Master 3S while waking from a suspend and the mouse went back to sleep, makes Sapphire skip
  that peer when it next advertises, so that a peer heard but out of reach is not tried without
  end. Upstream, it stays skipped until something connects to it by hand, which nothing in the
  system does. `auto-connect-retry.patch` has Sapphire connect to it again when it is next heard
  2 s after the failure, the delay doubling with each failure in a row up to 64 s, and starts the
  scan afresh then, since the scan reports each advertiser once and heard the peer while it was
  skipped.
- A peer that advertises from resolvable private addresses is not heard through the list, which
  would need the controller's resolving list too. Sapphire connects to a bonded peer at its
  identity address, so it could not reconnect to such a peer anyway ([Later](#later)). The MX
  Master 3S advertises from its static identity address.

The scan listens at Sapphire's default, the Bluetooth specification's slow setting of 11.25 ms in
every 1.28 s, where Linux listens for 30 ms in every 60 ms. A woken mouse may then wait up to
about 1.3 s, or longer if its first burst of directed advertising falls between windows.
[On the laptop](#on-the-laptop) says what measures the wait, and a longer window is the remedy if
it is noticeable.

### Audio devices

Headphones, headsets and speakers are Classic (BR/EDR) devices. The driver pairs with one, keeps it
connected, and publishes it as an [`audio-output` device](audio.md) that plays through it as an A2DP
source. Sapphire stops at L2CAP and SDP; the rest is [a2dp.cpp](bluetooth/a2dp.cpp), which runs the
stream, [avdtp.h](bluetooth/avdtp.h), which holds AVDTP's messages and this side's endpoints, and
[encoder.cpp](bluetooth/encoder.cpp), which makes the stream's packets. The last two hold no channel,
so the build machine tests them. Its [buttons and volume](#buttons-and-volume) are a channel of their
own, and so is [its microphone](#a-headsets-microphone).

- **Finding one.** `scan` runs an inquiry beside its LE scan, and gives each Classic peer's class of
  device. A peer whose major class is audio/video is an audio device. The inquiry is canceled when
  the scan ends, and each device that did not give its name is then asked for it.
- **Paging alone.** A controller may refuse to connect to a Classic device while it inquires or asks
  another for its name. A connection therefore waits for either to end, goes ahead of the names not
  yet asked for, and holds those back until it is made or has failed.
- **Pairing.** `pair` with an audio device connects over Classic and pairs by secure simple pairing,
  as Just Works with a device that has neither a display nor keys. Sapphire asks each Classic peer
  it connects to for its A2DP sink record, and a device without one is refused and its bond dropped.
- **The bond** is a link key. A device that supports LE too may have LE keys derived from the link
  key as it pairs; those are not kept, since nothing here connects to it over LE.
- **Reconnecting.** Headphones switched on page the computer they last used, so the controller
  answers pages while a paired audio device is disconnected, and only then. The driver encrypts the
  link with the bond's key and then counts the device connected.
- **Connecting by hand.** Headphones that a phone used last do not page the computer, so the driver
  pages them when `Bluetooth.connect` asks, for up to ten seconds, and then sets the stream up
  itself. `disconnect` keeps the bond, and Sapphire refuses the device's own connections for the
  next 30 s, so that it stays disconnected. A mouse or keyboard has neither: it connects when it is
  used.
- **Strangers.** While the controller answers pages, any device in range can connect. The driver
  disconnects one it is not paired with, and the pairing delegate refuses it a pairing.
- **What the computer says it is.** Its name to Classic peers is the host name, and its class of
  device a laptop's. Its SDP record offers an A2DP source, for headphones that look for one.
- **Setting the stream up.** Either side may. The driver does at once with a device it just paired
  with, and gives one that connected by itself two seconds to start first, since both starting
  together is refused by some. It reads the device's endpoints and configures and opens a free one,
  trying three times: one for AAC if there is one, or one for SBC if the device refuses AAC or two
  tries at it came to nothing. A device that sets the stream up chooses between this side's two
  endpoints.
- **AAC** is AAC-LC through [FDK AAC](../ports/fdk-aac/README.md)'s encoder, in stereo at 48 kHz and
  a constant 256 kbit/s, or the device's highest rate if that is lower, down to 128. A device that
  takes AAC only at 44.1 kHz is sent SBC, so nothing is resampled for it. Each frame of 1,024
  samples is an RTP packet of its own, and is kept short enough for one of the device's, which
  lowers the rate for a device whose packets are short.
- **SBC** is through Google's [libsbc](https://github.com/google/libsbc) (Apache-2.0), unmodified in
  `external/libsbc` and compiled into the driver, at 48 kHz in joint stereo with 16 blocks, 8
  subbands and a bitpool of 51, or the device's highest if that is lower: 345 kbit/s. Every device
  must take SBC at 48 kHz. An RTP packet holds as many whole frames as fit the device's packets and
  one of the radio's longest, eight at most.
- **The audio device** is published once, when the device is paired with or its bond restored, and
  stays through disconnections, as a mouse's HID device does. It lists its output, by the name the
  device gives itself, only while the stream is set up and once its volume is known, which is how the
  [Audio service](../services/audio.md#choosing-the-output) follows it.
- **Pacing.** The driver takes each submission as it falls due by the computer's clock, encodes it and
  sends it, and the headphones follow with their own. When the radio falls behind, at most 14 packets
  wait and the oldest is dropped. A session goes on to nobody while the device is disconnected, until
  the Audio service moves it.
- **Suspending.** The stream starts with a session and is suspended five seconds after the last one
  ends, so a pause between tracks does not stop the headphones' amplifier. A session that ends has
  what its codec still holds sent after it, so the end of a sound is heard.
- **Latency.** Headphones that say how long they take to play what arrives, through AVDTP's delay
  reporting, are believed, and others are taken to need 150 ms. A session's `latencyFrames` adds the
  frames still queued, the codec's own delay, which is 33 ms for AAC and 1.5 ms for SBC, and the
  wait for the first packet to fill. [Players](../services/audio.md#latency) time their pictures by
  it.

### Buttons and volume

An audio device's own controls reach the computer through AVRCP 1.6, on a control channel beside the
stream. [avrcp.h](bluetooth/avrcp.h) holds the protocol apart from any channel, and
[remote.cpp](bluetooth/remote.cpp) carries it. Whichever side opens the channel first is taken; the
driver opens it once the stream is set up.

- **Buttons.** Play, pause, stop, next and previous go from the driver to the bluetooth service
  (`Bluetooth.buttons`), which gives them to the compositor (`Compositor.pressRemote`,
  [Media keys](../services/windows.md#media-keys)). Volume buttons, which a device that keeps no
  volume sends, step the master volume.
- **What plays.** The service follows whether anything plays (`Compositor.playing`) and tells every
  controller, which tells its devices, since headphones with one button choose by it whether they
  send play or pause. Titles are not sent: a device that asks is given an empty one.
- **Volume.** A device that says it tells of its volume keeps one, from 0 to 127, and the master volume
  is that one while it is the output ([Audio](../services/audio.md#master-volume)). The computer
  sets it, one command at a time, and hears of changes made on the device. The driver gives a device
  two seconds to say what its volume is before it lists the output, so that sound does not start
  at another loudness. A device that keeps none is played to at full volume or lower, as the
  speakers are.
- **Percentages** are places on the device's scale: 50% is 64 of 127, whatever loudness it makes of
  that.

A message the device split over several packets is ignored; none of these is long enough to be.

### A headset's microphone

A headset's microphone is reached through the Hands-Free Profile 1.8, in which this computer is the
phone: the headset plays and hears a call over a voice link of its own, SCO, beside the ACL link that
carries everything else. An audio device with one is an [`audio-input` device](audio.md#recording) as
well as an `audio-output` one, over the one device.
[headset.cpp](bluetooth/headset.cpp) runs it, over [rfcomm.h](bluetooth/rfcomm.h), the serial channel
its commands cross; [hfp.h](bluetooth/hfp.h), which answers them; and
[voice.cpp](bluetooth/voice.cpp), which makes the voice link's sound. None of those three holds a
channel, so the build machine tests them.

- **Music is untouched until something records.** The hands-free service is connected once the stream
  is set up, by either side, and then idles. The stream keeps its codec and its volume. The device
  lists its input while the service is connected.
- **Recording is a call.** When a recording starts, the stream is suspended, the headset is told of a
  call, and the voice link opens. When it ends, the link closes, the call is over and the stream
  starts again if something plays. Headsets carry one or the other, and some are silent outside a
  call.
- **What plays meanwhile** goes over the voice link, mixed to one channel. So sound is a telephone's
  for as long as a program records from the headset, and only then.
- **The codec** is mSBC at 16 kHz where the headset and the controller both have it, and otherwise
  CVSD at 8 kHz, which every headset has. The headset is offered mSBC first. The driver encodes mSBC
  itself, with libsbc, and the controller passes it through; CVSD is the controller's own, which is
  given samples. The microphone is heard at 16 kHz either way.
- **The link** is asked for with the profile's sets of parameters, the most robust first, until the
  controller and the headset agree to one.
- **Pacing.** The link has the radio's clock. The driver answers each packet that arrives with one as
  long, after two of silence sent ahead, and takes what plays as that leaves room. Lost packets are
  concealed by the codec, or are silence in CVSD, so the recording keeps its time.
- **Volume.** A headset keeps a volume for calls apart from its music's, in 16 steps. For a headset
  that also keeps a volume for music, the driver sets the call's to match, and follows it when it is
  changed on the headset.
- **Ending.** The recording ends with `kTimedOut` when the headset closes the link or two seconds pass
  with no sound, and with `kCanceled` when it disconnects, as it does when the computer sleeps.
- **The headset's buttons** for calls are accepted and do nothing. There is no dialing.

A controller that carries no voice, or a transport that does not, leaves headsets without a
microphone, and the driver says so as the controller comes up.

### Passkeys from a phone

A browser signs in with a passkey a phone keeps through FIDO's hybrid transport (CTAP 2.2): it
shows a QR code, the phone scans it, and the phone then broadcasts LE advertisements carrying 20
bytes of service data for FIDO's 16-bit service UUID `0xfff9`, or Google's `0xfde2`, which some
phones use instead, encrypted with a key the QR code carried. Hearing one shows the browser that
the phone is near; the rest of the exchange goes through a tunnel server on the internet, not over
Bluetooth. So a browser needs nothing from Bluetooth but those broadcasts, and that is all the
system gives it:

- **The driver hears service data** through `Bluetooth.serviceData`
  ([bluetooth.capnp](bluetooth.capnp)): for the UUIDs a call names, each peer's latest data, from
  an active scan, unfiltered unlike the [background scan](#reconnection), at Sapphire's 30 ms in
  every 60 ms. The scan runs while a call waits and for five seconds after each reply, so a
  caller asking again keeps it running and one that stops, or ends, lets it end within its call's
  limit, a minute at most, and five seconds. What it heard, at most 32 peers' and UUIDs' data, is
  forgotten when it ends. While it runs, Sapphire scans actively for the background scan's
  sessions too, so a bonded peer that advertises still connects.
- **The service gives programs only the hybrid transport's broadcasts** as `bluetooth.passkeys`
  ([bluetoothpasskeys.capnp](../services/bluetooth/bluetoothpasskeys.capnp)): whether a
  controller is here and Bluetooth is on, and the data for `0xfff9` and `0xfde2` that the first
  controller that is up hears, with each advertisement's signal strength but not the phone's
  address. It cannot turn Bluetooth on, pair, connect, or hear anything else.
- **Every bundle may use it** ([what a bundle may use](../library/loader.md#what-a-bundle-may-use)),
  without asking. The data means nothing without the QR code's key, so what a program learns is
  that a phone nearby is answering somebody's QR code. What it costs is the radio scanning
  actively while the program asks, which keeps a USB controller from
  [suspending](#power) meanwhile.

Chromium hears phones this way (`BluetoothAdapterDesktopOS` in the Chromium port in
DesktopOS-Ports). The suite's `useBluetooth` checks the path under QEMU with
[tools/bluetooth/phone.py](../tools/bluetooth/phone.py), a phone that broadcasts what it is told
to: `bluetooth.passkeys` says Bluetooth is on, gives its data under each UUID as it changes, and
leaves out the service data it broadcasts for another UUID beside it, and the driver's scan has
forgotten it once nothing has asked for longer than five seconds. No real phone has been tried,
nor the laptop's controller.

### Power

What Bluetooth costs the laptop, from its HCI dump of 2026-11-14 ([On the laptop](#on-the-laptop)):

- **A connected mouse at rest costs the processor nothing.** The controller keeps the link at the
  interval the mouse asks for, 7.5 ms with a peripheral latency of 44, as Linux does, and no packet
  crossed the bus in 17 s with the mouse connected and still. A moving mouse sends a report about
  every 7.5 ms, each waking Xhci and the driver once.
- **A bonded mouse away costs the background scan,** 11.25 ms in every 1.28 s of the radio, which
  reports nothing until the mouse advertises ([Reconnection](#reconnection)).
- **A command's timeout wakes nothing once it completes.** Sapphire posts one for each HCI command
  and cancels it when the command completes, and the [dispatcher](bluetooth/dispatcher.cpp) moves
  its timer to the next task, or disarms it; Xhci's transfers' deadlines do the same
  ([Device removal and USB](README.md#device-removal-and-usb)).

A USB controller with no connection is suspended while idle. The transport keeps a read pending on
the event endpoint and on the bulk IN endpoint for as long as it has the controller, so while the
controller runs, the xHCI polls it through the internal hub every millisecond, the event endpoint's
interval. So the transport [allows selective suspend](README.md#selective-suspend) while the
controller has no connection, as Linux's btusb does, which loads with `enable_autosuspend=Y` but
refuses an autosuspend while there is one (`btusb_suspend`). It counts the connections from the
events passing to Sapphire ([links.h](bluetooth/links.h)). With none, once nothing has crossed the
bus for 2 s, Xhci suspends the controller, its reads still pending and its remote wakeup enabled,
and the internal hub with it, the fingerprint reader beside it, which no driver takes, having
suspended already. The controller wakes the bus when it has an event or ACL data, such as a bonded
mouse's advertisement to the background scan, and a command or ACL data to send resumes it. A
connection's first event withdraws the permission, which resumes the controller if it had suspended
meanwhile; its last disconnection gives it back. So a mouse that is switched off, asleep and
disconnected, or out of range lets the controller suspend, and a connected one never waits for a
resume.

`Bluetooth.setSuspend` with `whenIdle` lets the controller suspend while connected too, which saves
power while a connected mouse is still, by an amount not measured, and costs a resume before its
first report after a pause. Nothing asks for it. On the laptop on 2026-11-18, suspending while
connected was a noticeable lag at first. Once Xhci read a resuming hub's ports as soon as the hub
ran, the controller ran again 61 to 64 ms after its wakeup reached Xhci through the suspended hub,
and handed over four queued reports within a millisecond. Through a hub still awake it took 11 to
12 ms from when Xhci heard of it, which was at the hub's next status poll, a wait the log could not
show; that happened when the mouse moved 2 to 4 s after stopping, while hubs suspended 2 s after
their last device, which is why a hub suspends along with its last device
([Selective suspend](README.md#selective-suspend)). Some lag remained noticeable even then.

Audio devices are disconnected before the computer sleeps, and none can connect until it wakes, so
that headphones are free for a phone meanwhile. Waking does not connect to them again, since they
may be playing for the phone. They connect if they page the computer, or
[by hand](#audio-devices). A controller that faulted while awake and was brought up again does
connect again to those it had.

### Pairing

Pairing happens only while the person has asked for it, by choosing a device in the bar's pairing
menu or through `bt pair`, both of which ask `BluetoothDevices.pair`, and never in the background:
the driver's pairing delegate refuses a pairing for any peer a `pair` call is not connecting to.
How the pairing goes is decided by what each side can show and enter. The driver declares a display
and a yes or no, which the [pairing sheet](../services/policy.md#bluetooth-pairing) is, and never
takes a passkey typed into the computer:

- **A mouse** has no display or keys, so it pairs as "Just Works", which protects against
  eavesdropping but not against impersonation. The person choosing it is the confirmation, and the
  delegate gives it without asking again.
- **A keyboard** has keys, so it pairs by passkey entry: the security manager makes a six-digit
  passkey, the sheet shows it, the person types it on the keyboard and presses Return, and the
  keyboard's answer completes the pairing. A wrong passkey fails it. The sheet stays until the
  pairing ends, and its Cancel ends the pairing, by disconnecting the keyboard.
- **A peer with a display and yes or no**, such as a keyboard with a screen, pairs by numeric
  comparison under LE Secure Connections: both show the same six digits, and the sheet's Pair or
  Cancel answers whether they match. A peer with only a display, which would need a passkey typed
  here, falls back to Just Works, which fails if either side asked for protection against
  impersonation.

A peer advertising the keyboard appearance (`0x03c1`) is paired at the authenticated level, which
sets the request for protection against impersonation, so a keyboard that offers only Just Works
is refused rather than accepted unauthenticated; a keyboard can always take a passkey. Other peers
pair at the encrypted level, and use a passkey when they ask for that protection themselves.

The passkey goes from the security manager through the driver's `prompts` to the bluetooth service,
and from there only to the Policy service, which shows it in the compositor's trusted window. A
passkey another program could read would let it relay the passkey to a device of its own nearby,
and a comparison another program could answer would let it accept one; neither the bar nor the
program asking for the pairing sees it. The driver confirms a passkey to type at once, since the
keyboard answers for itself, and holds a comparison until `answer`; a refusal fails `pair` with
`kCanceled`. Sapphire's 30-second pairing timeout bounds how long the person has to type.

`pair` connects, has Sapphire pair and bond, reads the HID service and
publishes the device, and replies once it is published. From then on, while the peer is
disconnected, the driver keeps a [passive scan](#reconnection) running, through which Sapphire
connects to the bonded peer again when it advertises; the driver encrypts that link with the bond's
key, without pairing again, and subscribes to the peer's reports under the device it already
published. Sapphire holds the bond in its peer cache, so it lasts until the controller is turned off
or the driver ends, unless `bonds` handed it to something that keeps it and hands it back with
`restore`, as the service does. `bonds` leaves out a bond until the `pair` making it has answered,
and a pairing that fails once it has bonded, as with a peer that has no HID service, drops the bond,
which would otherwise have Sapphire connect to the peer whenever it advertised, only for the driver
to drop the link. Pairing with a device the controller already holds a bond for encrypts with that
bond, and fails if the device has lost it; forgetting the device first makes way for a new pairing.

Linux and DesktopOS share the laptop's controller, and so its public address, which is what the
mouse bonds to. The MX Master 3S keeps a bond on each of its three Easy-Switch channels, so
DesktopOS pairs on a channel Linux doesn't use. If the mouse does not keep bonds for one address
on two channels, the fallback is an LE identity address of DesktopOS's own.

## Testing under QEMU

QEMU removed its Bluetooth emulation (`-bt`, `usb-bt-dongle`) in 5.0, and nothing replaced it.
Virtio reserves device ID 40 for Bluetooth but specifies no such device, and no VMM implements
one. So the controller and the peripherals are all host programs, and none is ours:

```text
guest: Bluetooth driver (H4) ── virtio-console port ── chardev socket ──┐
                                                                        v
                                         RootCanal on the Mac: one virtual controller per connection,
                                         and a simulated radio between them
                                                                        ^
Bumble mouse and keyboard scripts (HOGP) ── TCP ────────────────────────┘
      ^ the suite steers them over TCP at 10.0.2.2
```

- **[RootCanal](https://github.com/google/rootcanal)** is the virtual controller the Android
  emulator uses, under Apache-2.0. It supports BR/EDR and LE, with link-layer pairing and
  encryption, and gives each H4 connection on its HCI port a controller of its own. It runs on
  macOS and is published to PyPI. It doesn't implement LE Generate DHKey, which doesn't matter,
  since Sapphire computes ECDH itself.
- **[Bumble](https://github.com/google/bumble)** is Google's Bluetooth stack in Python, also
  Apache-2.0. [tools/bluetooth/mouse.py](../tools/bluetooth/mouse.py) runs on it as a second
  controller of RootCanal and plays the MX Master 3S: its services, Report Map, Report References,
  PnP ID, Battery Level and preferred connection parameters, pairing as Just Works with LE Secure Connections,
  and directed advertising when it wakes bonded.
  [tools/bluetooth/keyboard.py](../tools/bluetooth/keyboard.py), a third controller, is a plain
  keyboard, with no real one's data behind it: a boot-style report, a consumer control report for
  its media keys, attributes that need an
  authenticated link, and LE Secure Connections with protection against impersonation, so it pairs
  by passkey entry, or by numeric comparison when told it has a display.
  [tools/bluetooth/gamepad.py](../tools/bluetooth/gamepad.py) is a plain gamepad, for checking what
  reads [game controllers](i2c.md#programs), such as Chromium's Gamepad API with
  `tools/drive.py start --bluetooth`, and Linux in the suite.
  [tools/bluetooth/headphones.py](../tools/bluetooth/headphones.py) is Classic headphones, with no
  real ones' data behind them: a class of device, an A2DP sink's SDP record, Just Works pairing, and
  a hands-free service whose microphone hears a 400 Hz tone.
  [tools/bluetooth/phone.py](../tools/bluetooth/phone.py) is a phone as far as
  [passkeys from a phone](#passkeys-from-a-phone) need one: it never connects, and broadcasts the
  service data it is told to.
- **Independent implementations.** Because the controller and the peripherals aren't ours, a misreading
  of the specification in our host shows up as a failure. A simulator we wrote, as `WirelessSim`
  is, would share our misreadings.
- **The guest's side is a virtio-console port** named `bluetooth-h4`: a `virtio-serial-device`
  on aarch64 and a `virtio-serial-pci` on x86_64, each with a `virtserialport` on a chardev socket
  to RootCanal's HCI port. [VirtioConsole](README.md#virtio-and-class-protocols) publishes it as
  `virtio-console:bluetooth-h4`, which the Bluetooth driver's manifest claims, so the driver
  finds its controller by name, with no configuration. The alternative was a second UART: QEMU's
  `virt` board has one since 9.1, and q35 has COM2. That needs a PL011 driver and a 16550 driver,
  and the port's name would still have to come from somewhere.
- **`--bluetooth usb`** plays the controller to the guest as a USB adapter instead, for a change to
  the USB transport or to Xhci's streams. [tools/usb/bluetooth.py](../tools/usb/bluetooth.py) is the
  adapter, through QEMU's `usb-redir`, and carries what crosses its endpoints to and from RootCanal.
  It cuts voice into packets as each alternate setting has them, and loses one in 700.
- **run.py starts them in test mode** with a network, as it starts the echo and DNS servers, on
  ports it chooses, logging to `rootcanal.log` and a log named for each peripheral beside
  `run.log`. They are pinned by [tools/bluetooth/requirements.txt](../tools/bluetooth/requirements.txt)
  in `build/bluetooth-venv`, which run.py makes on first use and again when the file changes;
  without it, as with no way to reach PyPI, the run goes on without Bluetooth. Each has a control
  port the suite reaches at `10.0.2.2` and steers it through, which run.py passes in `btports=`: the
  mouse's makes it report, sleep and wake and sets its battery; the keyboard's types the passkey
  the suite gives it; the phone's broadcasts what the suite tells it to; the headphones' switches
  them off and on and says what they heard; and the gamepad's is for the suite's
  [Linux](../services/vms.md#testing).

What the suite's `useBluetooth` checks, on both architectures, where run.py passed `btports=`, through
the bluetooth service and the driver beneath it:

- The controller comes up, with an address and LE.
- A scan through the service hears the mouse by name, connectable, with a random address, its
  appearance and the HID service.
- The bar item's pairing menu, shown, scans and offers the mouse as a mouse, and choosing it bonds
  with it. The service lists it on the controller, connected, with its published device, and the
  bar item lists it connected with its battery. The controller holds a bond for it with a long-term key from LE
  Secure Connections. The mouse agrees: its link is encrypted, it is bonded and its input report
  is subscribed.
- `HidPointer` binds the device, which the device registry then lists in the class `pointer`.
- A report the mouse sends reaches the driver, and a battery level it notifies reaches the service
  and the bar item.
- A program opening the mouse's functions by their `hid` names is refused the mouse collection's
  input and output, and through the HID++ collection sends HID++ 2.0's GetProtocolVersion and reads
  the mouse's answer ([Programs](i2c.md#programs)).
- The mouse sleeps and the service sees it disconnect, its battery unknown; it wakes, sends
  directed advertisements and is connected and encrypted again under the same device, whose
  battery is read again and whose next report reaches the driver.
- Bluetooth turned off, the service lists it off, the controller not up and the mouse
  disconnected, and the mouse agrees. Turned on, the controller comes up and the service hands it
  the bond from the key agent: the woken mouse connects encrypted and subscribed without pairing,
  as a device `HidPointer` binds, whose report reaches the driver.
- `bt` lists the mouse as connected, as its device, with its battery.
- `bt forget` drops the mouse from the service's list, the bar item's and the controller's bonds,
  and disconnects it.
- A scan hears the keyboard by its appearance, and pairing with
  it through the service gives the driver a passkey to type on it, which the keyboard is waiting
  for. The person refusing it through `answer` fails the pairing with `kCanceled`, keeping no bond.
  Paired again, the passkey typed on the keyboard pairs it, with an authenticated LE Secure
  Connections bond; the service lists it connected, `HidKeyboard` binds its device, the keyboard
  says its link is authenticated and subscribed, and an empty report reaches the driver. Caps Lock
  pressed on it lights its Caps Lock light, through the compositor; disconnected, the keyboard puts
  its lights out, and once it connects again the light is written again; pressed again, it goes
  out. Its mute key, a consumer control, mutes the master volume and puts the sound back. Its
  [media keys](../services/windows.md#media-keys) reach whichever of two players started last, and
  the other once that one has gone. Forgotten
  and given a display, it pairs by comparison: the driver's passkey is the number the keyboard
  shows, and confirming it pairs it, authenticated.
- `bluetooth.passkeys` says Bluetooth is on, and gives the 20
  bytes the phone broadcasts for FIDO's UUID, then those it broadcasts for Google's instead, but
  never the data for the Eddystone UUID the phone broadcasts beside the first. The driver refuses
  a call for service data naming no UUIDs, and seven seconds after the last call its scan has
  ended: a new one holds nothing of the phone's.
- An inquiry finds the headphones by their class of device, and pairing with them through the
  service gives a bond with a link key. The Audio service then plays through them, and two seconds
  of sound arrive as AAC with none of it missing. The master volume is the one they keep, sets it,
  and follows it when it is changed on them. They are told whether something plays, and their pause,
  next and play buttons reach the suite's player. Switched off while they play, they pause the
  suite's player, sound moves elsewhere and the speakers' volume is what it was; switched on, they
  set the stream up themselves, as SBC, and sound comes back; and once nothing plays the stream is
  suspended. Between those, a second is recorded from their microphone through the
  [microphone service](../services/microphones.md) as sound plays: the tone they hear is in it, what
  plays reaches them unbroken over the voice link in mSBC, and arrives as AAC again after, whole.
  Once they have connected by themselves and offer CVSD alone, that is recorded over, again after
  they end the call. Switched off, the service lists them disconnected; switched on, they connect by
  themselves, encrypted, and do so again after Bluetooth is turned off and on, with the bond the
  service kept. `bt disconnect` disconnects them while they are on, and `bt connect` connects to
  them and sets the stream up, as SBC since they then refuse AAC. On x86_64 the computer sleeps and
  wakes: they are let go, and `bt connect` gets them back. Forgotten, they are disconnected, and the
  service refuses to connect to them.

A mouse, keyboard or headphones an earlier run left in the service, since the test media's data volume outlasts
a run, is forgotten first. The suite reads the passkey from the driver, as the service does, and the
service shows the pairing sheet meanwhile; the sheet itself needs a person, and was seen drawn in a
test run on aarch64 on 2026-11-19, from a QMP screen dump taken while the suite waited, for both a
passkey to type and a comparison. A pairing the sheet could not be shown for would be refused, and
the suite would see it canceled. The suite counts reports at the driver rather than reading `PointerEvent`s,
because the compositor reads pointers in test runs too. Turning Bluetooth off and on stands in for
a restart: the service hands the bonds back from the key agent by the path it takes at boot. A
guest restart itself is not tested.

What QEMU can't check, the laptops do: the PCIe transport, the Intel firmware, a real radio
and the real mouse and keyboards, coexistence with Wi-Fi, and power.

## On the laptop

What the laptop needs runs on it: the [USB transport](#one-driver-every-controller), which QEMU runs
too with `--bluetooth usb`, and, on the laptop alone, the Intel loader and the firmware, in
[firmware/intel-bluetooth](../firmware/intel-bluetooth), which matches what Linux loads
([firmware/README.md](../firmware/README.md#intel-bluetooth)). The `bluetooth transport` test on
the build machine checks packet reassembly, voice that loses parts, the connection counting that decides whether the
controller may be suspended, reading Read Version's TLV form and the file names it gives, and the
Secure Send fragments and DDC records the installed firmware becomes. Its plan of the XPS 13's
firmware that Linux loaded, an older build than the one installed, matched the 233 and 3,470
Secure Send commands in Linux's trace in type and length, one for one.

On 2026-11-14 a production netboot with [kept logs](../services/output.md#kept-logs) and
`bthci=1` showed:

- Xhci enumerating the controller behind the internal hub, once it read a full-speed device's
  control packet size before its whole descriptor and encoded full-speed intervals as the
  controller takes them; QEMU's devices checked neither.
- The controller in its bootloader, the firmware sent in 1.73 s, where Linux took 1.43 s, booting
  in 16 ms, then the DDC's two records and the event mask.
- Sapphire up on the controller, a scan finding the mouse on a channel of its own, pairing with LE
  Secure Connections, and the pointer moving.
- The mouse reconnecting after being switched off and on, and after a suspend, which loaded the
  firmware again and handed the driver's bonds back. On reconnecting, the mouse asked for 7.5 ms
  0.1 s after encryption and had it 0.5 s after.

A later netboot that day, with a phone nearby, showed:

- Reconnection after a reboot: the bluetooth service handed back the bond it kept, and the
  background scan, filtered to the mouse, reported nothing else. Its accept list was written once
  and kept across the scan's restarts. Sapphire answered the mouse's first directed advertisement
  with a connection 15 ms later, encrypted with the kept bond, at 7.5 ms.
- Bluetooth turned off and on.
- The mouse forgotten and paired again from the bar item, under a new static address whose last
  byte was one higher. Right after pairing it went straight to 7.5 ms, as `connection-updates.patch`
  intends.
- Two ceiling fans in the pairing menu, which advertise only a name; the menu now offers only
  devices that say they are HID devices ([The bar item](#the-bar-item)).

## Data from Linux

[tools/capture-bluetooth-linux.sh](../tools/capture-bluetooth-linux.sh) collects what this
work needs from a laptop's Linux:

- **The device.** Each controller's bus and driver: the USB description of every Bluetooth
  interface and where it sits in the USB tree, or `lspci` for a controller on PCIe (`btintel_pcie`,
  Intel's integrated controllers from Lunar Lake on). Also btusb's, btintel's and btintel_pcie's
  lines from `dmesg` (firmware names and versions), the SHA-256 of each firmware file named there,
  and `rfkill`.
- **The controller.** Its address, version and supported features.
- **Paired devices.** For each device, whether it is LE or Classic, its name, appearance and
  services, and the report descriptor Linux read from it.
- **With `--trace`,** a btmon capture across reloading the controller's driver and the mouse
  reconnecting, followed by the paired devices and report descriptors again.

Two captures on 2026-11-13, kept outside the repository, gave [The hardware](#the-hardware) and
[The mouse](#the-mouse), and two from the XPS 13 on 2026-11-29 its controller and a trace of its
firmware loading from the ROM. Two things the HP's lack can be captured when a step needs them:

- **A download from the bootloader.** Linux loads btusb at boot, before a trace can start, and a
  reload finds the firmware running. Booting Linux once with `modprobe.blacklist=btusb` leaves the
  controller in its bootloader for `--trace` to load (`btintel_pcie` for a controller on PCIe).
- **Pairing.** The mouse was paired before the trace. Removing it with `bluetoothctl remove` and
  pairing it again inside the window records the pairing exchange.

**The trace holds keys.** A pairing exchanges the bond's keys, and a reconnection hands the
long-term key to the controller. Keep the trace within this work.

## Later

- **Classic HID:** secure simple pairing, the SDP query and HIDP, for Classic mice and keyboards
  such as Apple's. Bumble's Classic HID device tests it in the suite.
- **HID++** for Logitech devices: the wheel at high resolution, the thumb wheel's and buttons'
  settings, and the battery's charging state. Linux's `hid-logitech-hidpp` and Solaar (both GPL)
  are references for reading only.
- **Subscribing from kept handles:** a bonded LE peer's attribute handles kept with its bond in
  Sapphire, so reports flow from the moment of encryption.
- **Peers that advertise from resolvable private addresses:** their resolving keys in the
  controller's resolving list, in device privacy mode so that peers using their identity address
  are still heard, for the background scan; and Sapphire connecting to such a peer by its identity
  through the resolving list (peer address types `0x02` and `0x03`), where it now connects to the
  identity address itself.
- **Audio.**
  - Headsets that have a microphone and no A2DP, which pairing refuses.
  - LC3-SWB, the hands-free profile's codec at 32 kHz.
  - LE Audio needs ISO channels, which Sapphire has, and LC3.
- **Power:** sniff mode and subrating for Classic devices, where an LE peripheral asks for its own connection parameters; and waking from
  suspend on a Bluetooth keyboard or mouse.
- **Other controllers:** Intel's from the AX200 up to BlazarI, and the later ones over USB, none
  of which the [loader](#intel-firmware) takes. Realtek dongles. UART-attached controllers, over a
  serial driver and H4.
