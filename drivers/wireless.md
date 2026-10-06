# Wi-Fi

This is the plan for Wi-Fi on the laptop's Intel Wireless-AC 9260, tested first
against a simulated radio under QEMU. It builds on the
[network plan](../services/network.md#keeping-wi-fi-open), whose decisions it keeps:
a Wi-Fi driver presents its data path through the [`ethernet` class](ethernet.md),
and the network service never learns about 802.11.

Phase 1 is implemented: OpenBSD's 802.11 stack built on the
[compatibility layer](#the-compatibility-layer), with its checks, and the
[`wireless` class](#the-wireless-class) defined. Everything from the
[simulator](#testing-under-qemu) on is proposed.

## The hardware

From the Linux captures of 2026-09-27 (Arch, kernel 7.2.5, `~/Downloads/gpu-data/trace`)
and of 2026-10-06 by [tools/capture-wifi-linux.sh](../tools/capture-wifi-linux.sh)
(same kernel):

| | |
|---|---|
| Device | `02:00.0`, PCI `8086:2526`, subsystem `8086:0014`, revision `0x29` (Linux reports `rev=0x321`) |
| Name | Intel Dual Band Wireless-AC 9260 160MHz 2x2 ("Thunder Peak", JF radio on a TH MAC) |
| Registers | one 16 KiB BAR at `0xf0800000`; MSI, one vector |
| Firmware | `9260-th-b0-jf-b0-46.ucode`, version `46.7e3e4b69.0`, op mode `iwlmvm` |
| Address | `8c:8d:28:xx:xx:xx` from the card's OTP |
| IOMMU group | 9, which holds nothing else |
| Linux modules | `iwlwifi`, `iwlmvm`, `mac80211`, `cfg80211`; `rfkill` also held by `hp_wmi` |
| Regulatory | the firmware manages it (`phy#0 (self-managed)`), country US |

The home network is four access points (one SSID) offering WPA2-PSK only: no SAE, and
protected management frames off. Linux joined one on channel 36 at 160 MHz, VHT
MCS 9, two streams, 1733 Mb/s, signal -31 dBm.

The card's Bluetooth half is a separate USB device and is not part of this plan,
although the Wi-Fi firmware's coexistence settings have to leave it alone.

## Decisions

### Port OpenBSD's net80211 and iwm

A modern Intel card is "soft MAC" at the host interface: the firmware runs the radio,
scanning, rate selection and much of power saving, but the host builds management
frames, runs the station state machine, the WPA handshake, encapsulation, replay
checks and block-acknowledgment reordering. That host half is an 802.11 stack the
size of a TCP/IP stack, and writing one is not the point of this project.

| Candidate | 9260 | License | Handshake | Notes |
|---|---|---|---|---|
| OpenBSD `net80211` + `iwm(4)` | yes, `iwm-9260-46` | ISC | in net80211 (WPA1/WPA2, PSK and 802.1X) | 11a/b/g/n/ac, actively maintained for iwm; station and monitor modes on iwm; net80211 itself has a host AP mode |
| FreeBSD `net80211` + `iwm(4)` | yes | BSD | wpa_supplicant only | 11n support on iwm is newer and less exercised; FreeBSD steers newer cards to LinuxKPI |
| Linux `iwlwifi` + `mac80211` | yes | iwlwifi is GPL-2.0 OR BSD-3-Clause; mac80211 and cfg80211 are GPL-2.0 only | wpa_supplicant or iwd | The reference for the hardware, but its 802.11 layer cannot be taken |

The choice is OpenBSD's: `sys/net80211` and `sys/dev/pci/if_iwm*`, built unmodified
against a compatibility layer. They are vendored in [external/openbsd](../external/openbsd/README.md)
at one commit of the GitHub mirror, copied rather than a submodule; the README says
why. Linux's iwlwifi stays the reference for the hardware, both as source (its BSD
license allows reading and borrowing from it) and through the traces in
[Data from Linux](#data-from-linux).

What this gives up:

- **No WPA3.** OpenBSD supports WPA1 and WPA2, PSK and 802.1X, and SHA-256 PSK with
  protected management frames, but not SAE. A WPA2/WPA3 transition network accepts a
  WPA2 station; a WPA3-only network does not. The home network is WPA2 only, so SAE
  stays in [Later](#later).
- **80 MHz channels at most.** net80211 can negotiate 160 MHz, but iwm programs the
  firmware for 80 MHz at most, so the laptop's best rate on the home network is
  about half of Linux's 1733 Mb/s.

### The compatibility layer

net80211 and iwm together are tens of thousands of lines. Translating them would make
every later fix from OpenBSD a manual merge, so they compile unmodified against a
small emulation of the OpenBSD kernel interfaces they use, in
[drivers/wireless/bsd](wireless/bsd). [meson.build](wireless/meson.build) builds the
vendored files and the layer into one archive, `openbsd`, for the system, and again
for the build machine.

- **Two environments.** The vendored files and the layer's C side
  ([bsd/kern](wireless/bsd/kern)) compile with `-nostdlibinc` against
  [bsd/include](wireless/bsd/include) and the vendored headers only, never the C
  library's. Headers that only define structures and constants (`net/if.h`,
  `sys/mbuf.h`, `netinet/if_ether.h` and others) are vendored; the layer writes the
  ones that reach the kernel's services. Everything the layer needs from the program,
  threads, one lock, sleep queues, clocks, memory, entropy and the log, crosses
  [bsd/host.h](wireless/bsd/host.h), which [bsd/host.cpp](wireless/bsd/host.cpp)
  implements with the C++ library. The program calls in through
  [bsd/bsd.h](wireless/bsd/bsd.h). Neither header needs the other environment's.
- **The kernel lock.** One recursive mutex plays OpenBSD's kernel lock. Every call
  into OpenBSD code holds it, and only a sleep gives it up: `tsleep_nsec` and its
  relatives release every level, wait on a queue keyed by the sleep's address, and
  take the lock back. `mutex(9)` excludes nothing beside it, since OpenBSD forbids
  sleeping with one held, so it is only checked; `rwlock(9)` is real, since iwm holds
  its ioctl lock across firmware commands. `splnet` and the other levels are no-ops.
- **Threads.** `timeout(9)` handlers run on one thread in deadline order, measured on
  the host's uptime clock. Each `task(9)` queue has its own threads; `systq`,
  `systqmp` and `net_tq` start with the layer, and `taskq_create` makes more. Both
  hold the kernel lock while they run, so a task may sleep as OpenBSD's may.
- **mbufs** are OpenBSD's own code over a `pool(9)` that allocates each item from the
  heap. The mbuf memory limit is not enforced.
- **The interface layer** ([bsd/kern/if.c](wireless/bsd/kern/if.c)) has no protocol
  stack above it. `if_input` hands each received Ethernet frame to the interface's
  `if_deliver` hook. The program sends a complete Ethernet frame with
  `bsd_if_transmit`, which enters net80211 through `if_output` as OpenBSD's Ethernet
  output would, without building a header. `if_link_state_change` and the 802.11
  information message net80211 sends on joining call the interface's `if_link_hook`.
  Every multicast frame is passed up; the network service filters. bpf is not built.
- **No authority checks.** `suser` always allows: the program decides who may
  configure the interface before it calls in. `copyin` and `copyout` copy within the
  program.

The bus pieces iwm needs, `bus_space`, `bus_dma`, PCI and `loadfirmware`, are phase
4's. PBKDF2 is not part of the layer: whoever holds the passphrase derives the PMK.

**Testing.** [bsd/test/layer_test.c](wireless/bsd/test/layer_test.c) compiles in the
OpenBSD environment and checks the layer as net80211 sees it: timeouts firing in
deadline order and not before their deadline, deleted ones never; tasks running once
however often they are added, and sleeping while their caller runs; timed and woken
sleeps; a writer holding a reader-writer lock across a sleep; mbuf chains copied,
split and trimmed; AES (FIPS-197), AES key wrap (RFC 3394), HMAC-SHA1 (RFC 2202),
AES-CMAC (RFC 4493), SHA-256 and MD5 against their published vectors; a CCMP round
trip through net80211's own code, with a replay and a changed byte both refused; and
net80211 attaching to an interface, answering the network-name ioctls and refusing to
send while the interface is down. It runs natively as the `OpenBSD layer` Meson
test, and in the system as `OpenBsdLayerTest`, which the suite's `useOpenBsdLayer`
launches.

### Mechanism in the driver, policy in a wireless service

```text
shell, `net wifi`, settings
        | Wireless (policy): known networks, auto-join, secrets
        v
wireless service (services/wireless)
        | wireless class (mechanism): scan, join, leave, status, keys
        v
driver: net80211 + iwm or the simulated radio  ---- ethernet class ---->  network service
```

- **The `wireless` class** is the radio's control half; see
  [The wireless class](#the-wireless-class). The `ethernet` side's `Link` already has
  `connecting`, and its `identity` changes on every association, roam included, so
  the network service restarts DHCP and router discovery without knowing why.
- **The wireless service** decides which network to join and keeps it joined. It
  holds known networks, joins the strongest known one a scan finds, rejoins after a
  loss, and serves `Wireless` to the shell and `net wifi`. When SAE or 802.1X needs
  a supplicant, it lives here, and EAPOL and SAE authentication frames travel over
  the `wireless` class, never through the IP stack.

### The wireless class

[wireless.capnp](wireless.capnp) defines `Wireless`: `info` (address, the channels
the radio may use where it is, and the security it can join), `scan`, `join` (network
name, optional BSSID, security, and a PMK, never a passphrase), `leave`, and `status`
with the generation pattern of the `ethernet` class's link state: state, the access
point, channel, signal, rate, a kill switch turning the radio off, and the last
failure, which tells a missing network, a refusal, silence, a wrong key, a
deauthentication and lost beacons apart, with the 802.11 code behind it.

A driver registers one class with the Device Manager, `ethernet`, and hands out its
control half from [`Ethernet.wireless`](ethernet.capnp), as a display hands out its
accelerator from `Display.accelerator`. Wired drivers do not implement it, so it
answers `kNotFound`. The wireless service finds radios by watching the `ethernet`
class for `wireless` media. The Device Manager stays one class per driver; a
manifest listing several classes was the alternative, and would have needed the
registry to pair devices that are one piece of hardware.

### Secrets

A network's key is a secret, and the system has no secret store. Joining needs the
PMK, which for WPA2-PSK is PBKDF2 of the passphrase and SSID and is as good as the
passphrase for that network. The proposal stores known networks under
`system.wireless` in [settings](../library/settings.md) with the PMK, not the
passphrase, and readable by any process that can read settings, which is every
process today. That is no worse than `wpa_supplicant.conf` on a single-user machine,
and it is a known weakness to fix with a secret store before the system has more
than one user, not a design to keep.

## Testing under QEMU

QEMU has no Wi-Fi device, the Mac cannot pass the laptop's PCIe card through, and a
USB adapter passed through would test a different chip and driver. So the simulator is ours, as Linux's `mac80211_hwsim` is
Linux's: a driver whose radios share a software medium.

```text
station radio (net80211, station mode)  ── ethernet ──>  network service: DHCP, DNS, sockets
      │ 802.11 frames, per-pair signal and loss
simulated medium (in the simulator process)
      │
access point radio (net80211, host AP mode)  ── bridge ──>  second virtio-net  ──>  QEMU user network
```

- **`WirelessSim`** (`drivers/wirelesssim`) runs net80211 over radios that deliver
  frames to every other radio on the same channel, with a configurable signal per
  pair and a loss rate, and software crypto. Its access points are net80211 in host
  AP mode, which runs the authenticator side of the same WPA2 handshake code, so
  the suite tests the real handshake from both ends without porting hostapd.
- **The access point is bridged** to a second virtio network device on its own QEMU
  user network (`10.0.3.0/24`), so the station gets its lease, DNS and the host echo
  server from QEMU through the simulated air, and every network test the suite
  already has can run over Wi-Fi. That device is disabled in `system.network` by the
  run's settings so the network service leaves it to the bridge, as `useEthernet`
  already does for its device.
- **How it starts.** A software driver matches no hardware. Like other knobs, the
  boot command line enables it (`wirelesssim=` naming access points), and how it
  publishes radios with no device table entry is a question for phase 2.

What the suite can check with it, on both architectures:

- Scanning: every simulated access point appears, with its channel and signal,
  including a hidden one only when probed by name.
- Joining an open network and a WPA2-PSK network, then DHCP, DNS, ping and TCP over
  it; a wrong passphrase reported as a wrong key and not retried forever.
- Group rekeying, and broadcast traffic after it.
- Losing the access point (the simulator stops it) reported as a link loss, and the
  wireless service rejoining when it returns.
- Roaming between two access points with one SSID on different channels as their
  signals cross: a new `identity`, a new lease, and sockets surviving if the address
  is the same.
- Block-acknowledgment reordering, by having the medium deliver an aggregate's
  frames out of order.
- Wired and wireless up together, with the default route preferring wired.

What it cannot check: iwm, the firmware, PCI power states, interrupts from a real
device, regulatory behavior, rate selection, power saving, real radio timing and
throughput. Those are the laptop's.

## On the laptop

Each hardware step is a netboot over the wired Ethernet, which keeps working while
Wi-Fi does not, with [kept logs](../services/output.md#kept-logs) for anything that hangs. Each
step's result is compared against the Linux trace of the same step.

If bare-metal iteration becomes slow, the card can instead be passed through to QEMU
on the laptop's Linux: it is alone in IOMMU group 9, which `vfio-pci` needs, so the
x86_64 build would run under KVM with `-device vfio-pci,host=02:00.0`, and a crash
would cost a QEMU restart rather than a reboot. It would not exercise our interrupt
routing or PCI setup on bare metal. It is not set up.

## Data from Linux

[tools/capture-wifi-linux.sh](../tools/capture-wifi-linux.sh) collects, into one
directory, what each phase needs from the laptop's Linux:

- The device: `lspci -vvv -nn` for `02:00.0`, the members of its IOMMU group, the
  `iwlwifi` and `iwlmvm` module parameters, and every `iwlwifi` line from `dmesg`.
- The firmware Linux loaded, with its SHA-256, to check against the copy we vendor
  and against OpenBSD's `iwm-9260-46`.
- The radio: `iw list`, `iw reg get`, `rfkill list`, and the NVM sections iwlmvm
  exposes under debugfs, if the kernel has them.
- The network: `iw dev wlp2s0 link`, `station dump`, and a scan, from which the
  security each nearby network offers (WPA2, WPA3 or transition) can be read.
- With `--trace`, a disconnect and reconnect under `trace-cmd` with the `iwlwifi`,
  `mac80211` and `cfg80211` events: every host command and firmware notification in
  order, as the amdgpu bring-up used. It needs the kernel's iwlwifi device tracing,
  which the script checks for.

**The trace holds keys.** The commands that install keys carry the session's
pairwise and group keys. They are useless once that session ends, but the trace
should not be shared beyond this work. Nothing the script collects contains the
passphrase.

## Phases

### 1. The compatibility layer and net80211 (implemented)

[The compatibility layer](#the-compatibility-layer) and
[The wireless class](#the-wireless-class) describe the result.

### 2. The simulator

- `WirelessSim`, its medium, the access point bridge and the second virtio network
  device in the test device sets.
- The layer's half of a driver: delivering frames to `ethernet::Device` from the
  layer's threads, which are not the driver's executor, and serving `Wireless` over
  net80211's ioctls.
- The suite's `useWireless` joins a WPA2 network by calling the driver's `wireless`
  class directly, then runs DHCP, ping and the echo server over it. Scanning,
  a wrong key, rekeying and losing the access point follow.
- `--headless` on aarch64 and x86_64, as every phase.

### 3. The wireless service

- `services/wireless`: known networks in `system.wireless`, auto-join, rejoin and
  roaming; `net wifi` (`scan`, `join`, `leave`, `forget`, `status`).
- The network service's route preference: `LWIP_HOOK_IP4_ROUTE` and its IPv6
  counterpart with wired before wireless, the first point at which the service keeps
  its own routing table.
- Tests: auto-join at boot from a stored network, roaming, wired and wireless
  together.

### 4. iwm on the laptop

Vendor the firmware into `firmware/iwlwifi` from linux-firmware at the tag the
amdgpu files came from, with its license, after checking it matches what Linux
loaded: Arch installs it compressed, as `iwlwifi-9260-th-b0-jf-b0-46.ucode.zst`
with SHA-256 `f9b5b723…e679be`. Add `bus_space`, `bus_dma`, the PCI calls and
`loadfirmware` to the layer. The driver, `Iwm`, binds `pci:8086:2526`. Each step is a
laptop run:

1. Bind, reset and read the NVM: the logged address is `8c:8d:28:xx:xx:xx`.
2. Load the firmware and receive its alive notification.
3. Scan: the networks match Linux's scan of the same place.
4. Join the home network: authentication, association and the handshake, ending in
   link up.
5. DHCP, `net lookup`, `curl` and `ssh` over Wi-Fi with the cable unplugged.
6. 802.11n and 802.11ac rates with aggregation, compared against Linux's
   `station dump` from the same spot.
7. The radio kill switch, the HP wireless key, and leaving the radio off when no
   network is wanted, alongside the [Power service](../services/power.md).

### 5. The shell

A status indicator and a network picker, using `Wireless` from the wireless
service, with the look the rest of the shell has.

## Later

- WPA3 (SAE) and 802.1X through wpa_supplicant in the wireless service, with EAPOL and
  SAE authentication frames over the `wireless` class; OpenSSL is already ported for
  its cryptography.
- A secret store for network keys.
- Power saving tuned beyond the firmware's defaults, and background scanning for
  roaming while joined.
- Other cards: iwm covers Intel's 7000, 8000 and 9000 series; OpenBSD's `iwx` covers
  the AX200 and later over the same layer.
