# Bluetooth

This is a proposal for Bluetooth, starting with a mouse. It covers the Bluetooth half of the
laptop's Intel Wireless-AC 9260, tested first against a virtual controller under QEMU. Nothing
here is implemented. It follows the [Wi-Fi plan](wireless.md) in splitting the work: mechanism
lives in a driver that owns the radio, and policy in a service that remembers the person's devices
and keeps their keys in the [key agent](../services/keys.md).

## The hardware

From the card's Linux identity in btusb and from FreeBSD's
[iwmbtfw](https://github.com/freebsd/freebsd-src/tree/main/usr.sbin/bluetooth/iwmbtfw). None of
this has been read from the laptop yet; [Data from Linux](#data-from-linux) checks it.

| | |
|---|---|
| Device | USB `8087:0025`, Intel "Thunder Peak": the Bluetooth 5.1 half of the 9260, hardware variant `0x12` |
| Interfaces | 0: a control endpoint for HCI commands, interrupt IN for events, bulk IN and OUT for ACL data. 1: isochronous alternate settings for SCO voice |
| Firmware | Linux loads `intel/ibt-18-<hw_revision>-<fw_revision>.sfi` and its `.ddc`, which linux-firmware has as `ibt-18-16-1` and `ibt-18-0-1`; the capture says which |
| Boot | Starts in a bootloader. Firmware is loaded through Intel vendor commands, then the controller boots it and reports with a vendor event |
| Coexistence | Shares the antenna with Wi-Fi. iwm already sends the Wi-Fi firmware its Bluetooth coexistence configuration (`iwm_send_bt_init_conf`) |

The Intel sequence, read from iwmbtfw and checked against BTstack's `chipset/intel`:

1. Read Version (`0xFC05`). Firmware variant `0x06` means the bootloader is running, and `0x23`
   means operational firmware.
2. Read Boot Params (`0xFC0D`).
3. Secure Send (`0xFC09`) the `.sfi` file's RSA header, and then its payload, in fragments of
   whole embedded commands. While the bootloader runs, these go out on the bulk OUT endpoint and
   events can come back on bulk IN.
4. Wait for vendor event `0xFF` with sub-code `0x06`, which says the download finished.
5. Intel Reset (`0xFC01`) with the boot address taken from the payload's Write Boot Params
   command. It gets no Command Complete. Wait for vendor event `0xFF` with sub-code `0x02`, which
   says the firmware booted.
6. Read Version again, then send the `.ddc` records with `0xFC8B`.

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

The proposal is Sapphire, from a shallow submodule of Pigweed at a pinned commit, built by Meson.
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
  DesktopOS backends for logging, assertions, the clock, locks, the async dispatcher, random numbers
  and cryptography. The cryptography is AES and P-256 ECDH, through `pw_crypto`, whose backends are
  BoringSSL and Mbed TLS. An OpenSSL 3 backend is new code. Sapphire builds with Bazel and GN only,
  so the Meson files are ours.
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

### One driver, every controller

`Bluetooth` (`drivers/bluetooth`) is a bus driver. Each controller it is offered gets a
transport, a Sapphire adapter and the HID profiles. As Xhci does, one process drives every
controller it binds.

```text
Xhci ── usb-class:e0:01:01 ───────────────┐
                                          v
VirtioConsole ── virtio-console:<name> ──> Bluetooth: transport (USB or H4), Intel loader,
                                          │  Sapphire, HID host profiles
                    hid:… hid-collection:… │                    │ bluetooth/0
                                          v                    v
                                     HidPointer       bluetooth service: devices, keys,
                                          │ pointer              bar item, `bt`
                                          v
                                      compositor
```

- **Transports.** A small interface inside the driver implements Sapphire's
  `pw::bluetooth::Controller` once for USB and once for H4, which is HCI as a byte stream with a
  type byte before each packet. The USB transport is the laptop's. H4 is QEMU's, and later a UART
  controller's, such as the Raspberry Pi 4's. The Intel loader runs in the USB transport before
  Sapphire starts, because it needs the bootloader's bulk endpoints.
- **Why not a transport driver beneath a host driver**, as I2C HID sits beneath AmdMp2: an HCI
  transport has exactly one client, the host stack, so a separate process would add an RPC hop
  per packet and a protocol with nothing else to serve. If a raw HCI user ever appears, such as a
  monitor, it gets an interface then. Until then, HCI packets can be written to a btsnoop file
  that Wireshark and `btmon -r` read, switched on from the boot command line.
- **The Device Manager's rule decides the shape.** Only a driver whose manifest says `bus` can
  publish devices. That is how the HID devices it reaches become devices other drivers bind.

### The HID layer carries Bluetooth HID

A connected HID peer is published as a [`HidDevice`](hid.capnp), with the identifiers I2C HID
already uses: `hid:<vendor>:<product>`, then `hid-collection:<page>:<usage>` for each application
collection ([HID devices](i2c.md#hid-devices)). Class drivers claim collections, so nothing above
the transport knows a device is Bluetooth.

- **HOGP.** The Report Map is the descriptor. Input Report notifications become `read`'s reports,
  with the report ID from each characteristic's Report Reference descriptor put in front when the
  map declares IDs, since HOGP leaves it out. Feature reports are characteristic reads and writes.
  The vendor and product come from the Device Information service's PnP ID.
- **HIDP.** The SDP record's HID descriptor list is the descriptor. Input reports arrive on the
  interrupt channel, and features go through GET_REPORT and SET_REPORT on the control channel.
- **A bonded device stays published while it is disconnected.** Reads wait across the gap, and the
  pointer keeps one name through every sleep and wake. Otherwise the device would get a new name
  at each reconnection, since names are never reused in a boot. The report map is cached with the
  bond, as HOGP expects of a bonded host. Forgetting the device removes it.

This needs class drivers for mice and keyboards on the HID layer. Only HidTouchpad exists, because
UsbPointer and UsbKeyboard read their USB interfaces themselves. Making USB HID publish
`HidDevice` is already the plan's next step for I2C ([USB HID on the HID layer](i2c.md#plan-proposal)).
`HidPointer` (`hid-collection:0001:0002`) and `HidKeyboard` (`hid-collection:0001:0006`) then
serve USB, I2C and Bluetooth alike, from the parsing UsbPointer and UsbKeyboard do today.
`HidDevice.read` also gains each report's arrival time, which `PointerEvent.time` carries and
`HidDevice` currently drops.

### Mechanism in the driver, policy in a bluetooth service

The driver keeps no state across boots. For each controller it publishes `bluetooth/<n>`, with an
interface in `drivers/bluetooth.capnp` that offers:

- **The controller:** its address and version, powered or off.
- **Discovery:** peers found, as a long poll, the way `WirelessNetworks.status` works.
- **Connections:** connect, disconnect, pair and forget.
- **Pairing requests:** a long poll that the service answers.
- **Bonds:** new bonds handed out as they are made, and stored bonds handed back at start.

The service, `services/bluetooth`, follows the wireless service:

- **Devices** in a `system.bluetooth` settings domain: address, name, kind and whether to
  reconnect, with `off` for the radio.
- **Keys** in the key agent behind a new `keys:bluetooth` scope, modeled on `keys:wireless` and
  declared only by this service. They are a bond's long-term key, identity resolving key and
  Classic link key, per controller and peer identity address.
- **Reconnection.** Bonded LE devices go in the controller's accept list and are reconnected when
  they advertise. Classic devices page the host, which stays connectable while a bonded device
  wants it.
- **The `bt` command:** `scan`, `pair`, `connect`, `disconnect`, `forget`, `status`, `on` and
  `off`.
- **A `bar.bluetooth` bar item** with the paired devices and "Pair a device…".

### Pairing

A mouse pairs as "Just Works": it has no display or keys, so LE Secure Connections and Classic
secure simple pairing both proceed without confirmation. That protects against eavesdropping but
not against impersonation. So pairing happens only while the person has asked for it, through `bt
pair` or the bar item, and never in the background. Keyboards come later, with passkey entry shown
somewhere a program cannot imitate.

## Testing under QEMU

QEMU removed its Bluetooth emulation (`-bt`, `usb-bt-dongle`) in 5.0, and nothing replaced it.
Virtio reserves device ID 40 for Bluetooth but specifies no such device, and no VMM implements
one. So the controller and the mouse are both host programs, and neither is ours:

```text
guest: Bluetooth driver (H4) ── virtio-console port ── chardev socket ──┐
                                                                        v
                                         RootCanal on the Mac: one virtual controller per connection,
                                         and a simulated radio between them
                                                                        ^
Bumble mouse script (HOGP, or Classic HID) ── TCP ──────────────────────┘
      ^ the suite steers it over TCP at 10.0.2.2
```

- **[RootCanal](https://github.com/google/rootcanal)** is the virtual controller the Android
  emulator uses, under Apache-2.0. It supports BR/EDR and LE, with link-layer pairing and
  encryption, and gives each H4 connection on its HCI port a controller of its own. It runs on
  macOS and is published to PyPI. It doesn't implement LE Generate DHKey, which doesn't matter,
  since Sapphire computes ECDH itself.
- **[Bumble](https://github.com/google/bumble)** is Google's Bluetooth stack in Python, also
  Apache-2.0. Its examples include a Classic HID device and an LE keyboard over GATT, from which a
  HOGP mouse script is a report map away. It connects to RootCanal as a second controller.
- **Independent implementations.** Because the controller and the mouse aren't ours, a misreading
  of the specification in our host shows up as a failure. A simulator we wrote, as `WirelessSim`
  is, would share our misreadings.
- **The guest's side is a virtio-console port** named for Bluetooth: `virtio-serial-device` on
  aarch64 and `virtio-serial-pci` on x86_64, each with a `virtserialport` on a chardev socket to
  RootCanal. A `VirtioConsole` bus driver publishes each named port as `virtio-console:<name>`
  with a byte-stream transport, so the Bluetooth driver finds its controller by name, with no
  configuration. One driver covers both architectures over `libvirtio`. The alternative is a
  second UART: QEMU's `virt` board has one since 9.1, and q35 has COM2. That needs a PL011 driver
  and a 16550 driver, and the port's name still has to come from somewhere.
- **run.py starts both in test mode**, as it starts the echo and DNS servers, on ports it chooses.
  RootCanal and Bumble are pinned in a virtual environment under `build/`, which run.py creates
  the first time. The mouse script takes commands from the suite over TCP at `10.0.2.2`, as the
  echo server does: move, click, scroll, sleep and wake.
- **Sapphire's own tests run on the build machine** (`meson test`), with its fake controller, to
  check the port and our backends, including the cryptography against its test vectors. Our HID
  profile mapping is tested the same way against Sapphire's fake GATT server and L2CAP channels.
  Those tests need GoogleTest, as a build-machine dependency only.

What the suite checks, on both architectures:

- The controller initializes, and `bt status` shows its address.
- A scan finds the mouse by name.
- Pairing, then a pointer device appears, and the mouse's moves, clicks and scrolls arrive as
  `PointerEvent`s.
- The mouse sleeps and wakes. It reconnects without pairing, under the same device name.
- A restarted guest reconnects to it from the stored bond.
- After `bt forget`, the device is gone and the mouse can't reconnect.
- The same for the Classic HID mouse, in its phase.

What QEMU can't check: the USB transport, the Intel firmware, a real radio and real mice's quirks,
coexistence with Wi-Fi, and power.

Two optional loops on the Mac close some of that gap before the laptop. Both need a USB dongle and
root, since libusb on macOS takes a device from the system only with root:

- **A real radio through the same H4 path.** `bumble-hci-bridge` joins the guest's port to a
  dongle, so the person's own mouse can be tried against our host early.
- **The USB transport.** QEMU's `usb-host` passes a dongle through to the guest's xHCI. A
  Broadcom BCM20702A1 dongle, such as ASUS's USB-BT400, runs from ROM and needs no firmware.

## On the laptop

The laptop needs one xHCI change first. Control and bulk transfers share a device-wide buffer and
lock, and time out after five seconds ([Device removal and USB](README.md#device-removal-and-usb)).
A bulk IN read that waits for ACL data would therefore hold up every HCI command, and it would be
abandoned every five seconds. Bulk endpoints get their own buffer and lock, as interrupt endpoints
have, and a bulk IN transfer may wait indefinitely until it is cancelled. USB storage tests the
change under QEMU.

The firmware goes in `firmware/intel-bluetooth`. It comes from linux-firmware at the tag the
other firmware came from, with its license, after checking it against what Linux loaded.

Each step is a netboot with [kept logs](../services/output.md#kept-logs), compared against the
Linux trace of the same step:

1. Xhci publishes interface 0 of `8087:0025`. Bluetooth binds it, and Read Version reports the
   bootloader.
2. The firmware download, the boot event, and Read Version reporting operational firmware. Then
   the DDC.
3. Sapphire initializes, and the controller's address matches Linux's.
4. A scan finds the mouse. It pairs, and the cursor moves.
5. Reconnection after the mouse sleeps, and after a reboot.
6. Wi-Fi under load with the mouse in use.
7. Suspend and resume, with the firmware reloaded after S3, and the radio off.

## Data from Linux

[tools/capture-bluetooth-linux.sh](../tools/capture-bluetooth-linux.sh) collects what the
phases need from the laptop's Linux:

- **The device.** The USB description of every Bluetooth interface, where it sits in the USB tree,
  btusb's and btintel's lines from `dmesg` (firmware names and versions), the firmware files'
  SHA-256, and `rfkill`.
- **The controller.** Its address, version and supported features.
- **Paired devices.** For each device, whether it is LE or Classic, its name, appearance and
  services, and the report descriptor Linux read from it.
- **With `--trace`,** a btmon capture across reloading btusb, which is the firmware download, and
  across the mouse reconnecting. Removing the mouse and pairing it again inside the window adds
  the pairing.

**The trace holds keys.** A pairing exchanges the bond's keys, and a reconnection hands the
long-term key to the controller. Keep the trace within this work.

## Phases

### 0. Data and decisions

Run the capture script on the laptop, and answer the [open questions](#open-questions).

### 1. The HID layer for USB

- Xhci's HID interfaces publish `HidDevice` through a USB HID transport.
- `HidPointer` and `HidKeyboard` replace UsbPointer and UsbKeyboard.
- `HidDevice.read` gains each report's arrival time.
- Tests: the hardware device set on both architectures (`usb-kbd`, `usb-tablet`, and `usb-mouse`
  for relative motion), and the build machine's HID report tests.

This is useful without Bluetooth, and it lets every later phase publish only `HidDevice`.

### 2. Sapphire builds

- Shallow submodules for Pigweed and Emboss.
- Meson files for Sapphire and the Pigweed modules it uses.
- The DesktopOS backends, including `pw_crypto` over OpenSSL 3.
- Tests: Sapphire's unit tests, running on the build machine.

### 3. A controller under QEMU

- VirtioConsole, and the virtio-console port in the test device sets.
- The Bluetooth driver over H4, its `bluetooth` class, and the btsnoop switch.
- RootCanal and the Bumble mouse in run.py.
- Tests: initialization and a scan that finds the mouse.

### 4. An LE mouse

- Pairing, and the HOGP profile.
- The `HidDevice` publication that persists across reconnections.
- Bonds handed out.
- Tests: pointer events from the Bumble mouse, and reconnection within a boot.

### 5. The bluetooth service

- `system.bluetooth`, `keys:bluetooth`, bonds restored at boot, and reconnection.
- `bt`, and the bar item.
- Tests: reconnection after a guest restart, and `bt forget`.

### 6. The laptop

- Xhci's bulk endpoints.
- The USB transport and the Intel loader.
- The firmware.
- The [laptop steps](#on-the-laptop).

### 7. A Classic mouse

- Secure simple pairing, the SDP query, and HIDP.
- Tests: Bumble's Classic HID device in the suite, and a Classic mouse on the laptop if there is
  one to try.

Phases 4 and 7 swap if the first real mouse is a Classic one.

## Later

- **Keyboards:** passkey pairing in a trusted surface, and output reports for their lights.
- **Audio.**
  - An A2DP source published as an `audio-output` device, with AVDTP, AVRCP and an SBC encoder.
    Android's SBC encoder is Apache-2.0.
  - Headsets' voice (HFP) needs SCO, which needs isochronous transfers that Xhci doesn't support
    yet.
  - LE Audio needs ISO channels, which Sapphire has, and LC3.
- **Power:** the radio off when nothing is wanted, sniff mode and subrating, and waking from
  suspend on a Bluetooth keyboard or mouse.
- **Other controllers:** Intel's AX200 and later, which use a newer firmware format. Realtek
  dongles. The Raspberry Pi 4's UART-attached Broadcom controller, over a PL011 driver and H4.

## Open questions

- **Which mouse is the first target, and does it pair over LE or Classic?** Most current mice
  are LE (Logitech's MX range, Microsoft's Bluetooth Mouse). Apple's Magic Mouse is Classic. The
  answer orders phases 4 and 7.
- **Is a pinned Python virtual environment acceptable for test runs?** It would hold RootCanal
  and Bumble from PyPI, and the headless suite would then depend on it.
- **Is a USB dongle worth buying** for the optional real-radio loops on the Mac?
- **Does `8087:0025` appear on the laptop's USB bus under Linux?** If it doesn't, the M.2
  card's Bluetooth disable line, or a BIOS setting, is holding it off. The capture answers this.
