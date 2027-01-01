# Wi-Fi

Wi-Fi on the HP laptop's Intel Wireless-AC 9260 and the Dell XPS 13's Wi-Fi 7 BE213
uses OpenBSD's 802.11 stack over [the compatibility layer](#the-compatibility-layer),
with an [iwm driver](#the-iwm-driver), an [iwlmld driver](#the-iwlmld-driver), a
[bwfm driver](#the-bwfm-driver) for the Broadcom card of an M1 Pro MacBook Pro, and a
[simulated radio](#testing-under-qemu).
A radio presents its data path through the [`ethernet` class](ethernet.md), so the
network service never learns about 802.11. The
[wireless service](#the-wireless-service) owns joining and saved networks, and
publishes [the bar item](#the-bar-item), its status indicator, network picker and
connection dialogs. [Laptop validation](#laptop-validation)
records hardware results and remaining limitations.

## The hardware

From the Linux captures of 2026-09-27 (Arch, kernel 7.2.5, `~/Downloads/gpu-data/trace`)
and of 2026-10-06 by [tools/capture-wifi-linux.sh](../tools/capture-wifi-linux.sh)
(same kernel):

| | |
|---|---|
| Device | `02:00.0`, PCI `8086:2526`, subsystem `8086:0014`, revision `0x29` (Linux reports `rev=0x321`) |
| Name | Intel Dual Band Wireless-AC 9260 160MHz 2x2 ("Thunder Peak", JF radio on a TH MAC) |
| Registers | one 16 KB BAR at `0xf0800000`; MSI, one vector |
| Firmware | `9260-th-b0-jf-b0-46.ucode`, version `46.7e3e4b69.0`, op mode `iwlmvm` |
| Address | `8c:8d:28:xx:xx:xx` from the card's OTP |
| IOMMU group | 9, which holds nothing else |
| Linux modules | `iwlwifi`, `iwlmvm`, `mac80211`, `cfg80211`; `rfkill` also held by `hp_wmi` |
| Regulatory | the firmware manages it (`phy#0 (self-managed)`), country US |

The home network is four access points (one SSID) offering WPA2-PSK only: no SAE, and
protected management frames off. Linux joined one on channel 36 at 160 MHz, VHT
MCS 9, two streams, 1733 Mb/s, signal -31 dBm.

The card's Bluetooth half is a separate USB device, which the Wi-Fi firmware's
coexistence settings have to leave alone; the [Bluetooth](bluetooth.md) driver drives it.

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

The choice is OpenBSD's: `sys/net80211` and `sys/dev/pci/if_iwm*`, built against a
compatibility layer, unmodified but for three small patches to iwm (see
[iwm's patches](#iwms-patches)). They are vendored in [external/openbsd](../external/openbsd/README.md)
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
every later fix from OpenBSD a manual merge, so they compile, net80211 unmodified, against a
small emulation of the OpenBSD kernel interfaces they use, in
[drivers/wireless/bsd](wireless/bsd). [meson.build](wireless/meson.build) builds the
vendored files and the layer into one archive, `openbsd`, for the system, and again
for the build machine.

- **Two environments.** The vendored files and the layer's C side
  ([bsd/kern](wireless/bsd/kern)) compile with `-nostdlibinc` against
  [bsd/include](wireless/bsd/include) and the vendored headers only, never the C
  library's. Headers that only define structures and constants (`net/if.h`,
  `sys/mbuf.h`, `netinet/if_ether.h` and others) are vendored; the layer writes the
  ones that reach the kernel's services, and the PCI constants iwm uses
  (`dev/pci/pcireg.h` and `pcidevs.h`), whose OpenBSD files carry an advertising clause
  the vendored tree otherwise does not. Everything the layer needs from the program,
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
  output would, without building a header. The send queue there drops what does not
  fit, so `Radio` asks `bsd_wlan_has_room` before each frame and keeps the frame, and
  the client's transmit buffer with it, until there is room. A client that sends faster
  than the radio therefore runs out of buffers, as with any other device. The program
  may fill a quarter of the queue; the rest is for the key handshake frames net80211
  sends through it. A frame the program sends before the handshake has set the keys is
  dropped ([bsd/kern/wlan.c](wireless/bsd/kern/wlan.c)), since a card that makes its own
  802.11 frames would send it in the clear. `if_link_state_change` and the 802.11
  information message net80211 sends on joining call the interface's `if_link_hook`.
  Every multicast frame is passed up; the network service filters. bpf is not built.
- **No authority checks.** `suser` always allows: the program decides who may
  configure the interface before it calls in. `copyin` and `copyout` copy within the
  program.
- **Devices.** A driver of real hardware attaches to a PCI function the program has
  already claimed ([bsd/kern/pci.c](wireless/bsd/kern/pci.c)): `struct bsd_pci` in
  `bsd.h` carries the mapped configuration space, the mapped register windows by base
  address register, and whether the program programmed MSI-X or MSI. `bsd_pci_attach`
  matches and attaches the driver as autoconf would, runs the hooks it deferred to
  `config_mountroot` as soon as its attach function returns, and hands back the
  interface it attached. `bus_space` is volatile access through those mappings. Line
  interrupts are never offered; `pci_intr_establish` records the handler, which the
  program runs with `bsd_pci_interrupt`. What the three drivers of real cards share, from
  claiming the function to the thread that runs that handler, is
  [function.h](wireless/function.h). A function the devicetree describes comes with its
  node's properties, which a driver reads with `OF_getprop`. `loadfirmware` reads through a reader the
  program names (`bsd_host_set_firmware`). `DELAY` spins for a millisecond or less, as
  drivers polling a register expect, and sleeps for longer, holding the lock either way.
- **DMA.** Memory a device reaches comes from a DMA allocator the program names
  (`bsd_host_set_dma`), which knows each byte's bus address. `bus_dmamem_alloc`
  allocates from it, and so do the pools OpenBSD constrains to device memory, which are
  the mbuf and cluster pools, so every mbuf a driver loads is device memory and
  [bsd/kern/bus_dma.c](wireless/bsd/kern/bus_dma.c) only looks addresses up: no bounce
  buffers, so a driver that forgets a `bus_dmamap_sync` still sees its data. Syncing is
  a fence, since device memory is coherent on both architectures. Loading anything else
  fails. Without an allocator, as in the simulator and the native tests, DMA memory is
  the heap and a bus address is the virtual one.

PBKDF2 is not part of the layer: whoever holds the passphrase derives the PMK.

**Testing.** [bsd/test/layer_test.c](wireless/bsd/test/layer_test.c) compiles in the
OpenBSD environment and checks the layer as net80211 sees it: timeouts firing in
deadline order and not before their deadline, deleted ones never; tasks running once
however often they are added, and sleeping while their caller runs; timed and woken
sleeps; a writer holding a reader-writer lock across a sleep; mbuf chains copied,
split and trimmed; AES (FIPS-197), AES key wrap (RFC 3394), HMAC-SHA1 (RFC 2202),
AES-CMAC (RFC 4493), SHA-256 and MD5 against their published vectors; a CCMP round
trip through net80211's own code, with a replay and a changed byte both refused;
net80211 attaching to an interface, answering the network-name ioctls and refusing to
send while the interface is down; maps loaded from an allocator whose bus addresses
differ from its memory's, split at their segment size and boundary, refusing too many
segments and memory that is not the device's, and an mbuf chain loading one segment
per mbuf; and a driver attaching to a function in configuration space alone, finding
its capabilities and window, taking MSI-X, and its deferred hook running only after
attaching. It runs natively as the `OpenBSD layer` Meson
test, and in the system as `OpenBsdLayerTest`, which the suite's `useOpenBsdLayer`
launches.

### Mechanism in the driver, policy in a wireless service

```text
shell, `net wifi`, settings
        | WirelessNetworks (policy): known networks, auto-join, secrets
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
- **The wireless service** decides which network to join and keeps it joined; see
  [The wireless service](#the-wireless-service). When SAE or 802.1X needs a
  supplicant, it lives there, and EAPOL and SAE authentication frames travel over
  the `wireless` class, never through the IP stack.

### The wireless class

[wireless.capnp](wireless.capnp) defines `Wireless`: `info` (address, the channels
the radio may use where it is, and the security it can join), `scan`, `join` (network
name, optional BSSID, security, and a PMK, never a passphrase), `leave`, and `status`
with the generation pattern of the `ethernet` class's link state: state, the access
point, channel, signal, rate, a kill switch turning the radio off, and the last
failure, which tells a missing network, a refusal, silence, a wrong key, a
deauthentication and lost beacons apart, with the 802.11 code behind it. The rate is
the one rate selection last chose for the access point: 802.11a/b/g, n, ac or ax, its
MCS and spatial streams, the channel width and guard interval it is sent at, and how
many traffic classes aggregate frames in each direction. net80211 has no tables of
802.11ax rates, so a driver that negotiates it names each with
`bsd_wlan_set_he_rate`. Signal, rate and aggregation change constantly, so they do not
advance the generation; reading the status now measures them afresh. A driver whose signal levels count up from a floor,
as iwm's do, names the floor with `bsd_wlan_set_signal_floor` so they are reported in
dBm. `status` also says what became of the frames the radio received since its driver
started: those handed on, those dropped for want of room on their way to the frame
path, data frames refused because they failed to decrypt, were replays, came
unprotected or came before the key handshake finished, duplicates and frames too late
for their block acknowledgment session, key handshake messages and those refused, and
the driver's receive errors. They tell a radio that hears nothing from one whose frames
all fail its key. For the frames it was given to send, it counts those queued, those
dropped because the queue was full, and the driver's errors. From iwlmld, which the
firmware tells how each aggregate went, it also counts the aggregates, the frames sent in
them and how many of those the access point acknowledged, so the difference had to be
sent again or was lost, and how long the hardware had each frame, on average and at
most. Both sets are read afresh with every reply and do not advance the
generation either.

A driver registers one class with the Device Manager, `ethernet`, and hands out its
control half from [`Ethernet.wireless`](ethernet.capnp), as a display hands out its
accelerator from `Display.accelerator`. Wired drivers do not implement it, so it
answers `kNotFound`. The wireless service finds radios by watching the `ethernet`
class for `wireless` media. A driver could also present `wireless` as a second
class of the same device, as a display presents `gpu` (see
[Authority and binding](README.md#authority-and-binding)); nothing needs that yet,
since the wireless service reaches every radio through its `ethernet` device.

### A radio on both classes

[radio.cpp](wireless/radio.cpp) is the half of a driver that every radio on the
layer shares: `wireless::Radio` is an `ethernet::Device` for the radio's frames and
serves `Wireless` from `Ethernet.wireless`. The driver attaches net80211 to its
hardware and hands `Radio` the interface. Two kinds of thread meet in it:

- **Into the executor.** net80211 delivers each received Ethernet frame, and reports
  each state or link change, on a layer thread holding the kernel lock. `Radio`
  copies the frame into a bounded inbox, or notes the change, and sends its
  executor's port one packet however many arrive before the executor gets to it
  (`Wakeable`). The executor copies frames into the receive buffers the frame path
  has posted. An access point sends many frames as one transmission, which one interrupt
  hands over together, so frames that find no buffer wait for one, up to 1024 of them;
  the inbox holds as many again, and only what exceeds either is dropped, which
  `net wifi` and `net counters` count. It also reads the status again, bumping
  `Wireless.status`'s generation and setting the ethernet link only when it
  differs. Drivers run their executor with `wireless::dispatch` as its handler for
  packets outside any binding.
- **Out of the executor.** Transmitted frames are copied into mbufs and sent with
  the kernel lock taken briefly. Scanning, joining and leaving can sleep in net80211,
  so they run on the layer's control thread (`LayerCall`, over `bsd_wlan_defer`),
  which hands the waiting coroutine back through a
  [`Delivery`](../library/executor.md#other-threads); the executor never waits on
  net80211.

[bsd/wlan.h](wireless/bsd/wlan.h) is what `Radio` calls, implemented in C over
net80211's ioctls by [bsd/kern/wlan.c](wireless/bsd/kern/wlan.c):

- **Scanning.** With nothing joined, the radio is brought up with no network name,
  which net80211 never matches, and one full pass over the channels is awaited;
  joined, the scan reports what the radio has heard, which a driver's background
  scan keeps current. Probing for a hidden network sets its name, so the pass's
  probe requests carry it, and sets the radio's own address as the one access point
  it may join, which none has; net80211 records the name from the probe response and
  joins nothing. A radio that is joining or joined cannot probe without abandoning
  its network, so `scan` with a name answers `kNotReady` then. A scan given
  frequencies covers only those channels, in a driver that says it can
  (`bsd_wlan_set_limited_scans`): the layer offers it a one-pass limit, which the
  driver takes with `bsd_wlan_take_scan_limit` as it starts its next pass (iwlmld
  leaves the other channels out of its firmware scan; the simulator passes over them
  at once), and the scan waits for that pass to end. A radio already scanning has its
  scan ended first, where the driver can (`bsd_wlan_set_end_scan`). What the radio
  heard before, or hears as the next pass begins, is listed too.
- **Roaming** between access points of one network is net80211's: when the joined
  access point's signal falls below its threshold (-60 dBm at 2.4 GHz, -70 dBm at
  5 GHz), it asks the driver for a background scan, and moves to a stronger access
  point the scan heard, with a new handshake. The driver only has to scan without
  leaving, as iwm's firmware does. A move is not a failure: leaving RUN for
  authentication with no frame to explain it is not reported as `lost`. `Radio`
  renews the ethernet link's identity when the access point changes while the link
  stays up, so the network service confirms its lease.
- **A background scan that never finishes** is ended by the layer. net80211 ignores
  an access point's deauthentication or disassociation during one, and once it has
  chosen another access point it sends only management frames until the driver has
  flushed the old one's queues. A scan or move stuck there leaves the radio joined in
  name and passing nothing, as the laptop once was on a weak 2.4 GHz access point that
  had dropped it (reason 7). [wlan.c](wireless/bsd/kern/wlan.c) gives each background
  scan 10 seconds, or 1 once the access point has ended the association, then drops
  the pending move and scans again, reporting the access point's reason or `lost`,
  and rejoins. Why that scan stalled was not found; the case has not recurred under
  logging.
- **Joining** sets the network name, WPA2-PSK with the PMK or no security, and the
  BSSID if one was given, and brings the radio up; net80211 scans, authenticates,
  associates and runs the handshake. Only `open` and `wpa2Personal` can be joined.
  A radio a scan left up is joined without that: the settings go to net80211
  alone, past the driver, whose answer to a changed name or key is to stop the radio
  and start it again (for iwm and iwlmld, loading the firmware); the scan counts and
  probes from zero, as a radio brought up does; and the scan under way ends at once
  where the driver gives the layer a way to end it (`bsd_wlan_set_end_scan`: iwlmld
  and iwm abort their firmware scans, the simulator stops its own), so net80211
  chooses from what the radio has already heard. Without one the join waits for that
  scan to finish. On the XPS 13 a firmware load takes about 0.6 s and a scan of
  every channel 3.7 s, by Linux's trace of the same card
  (`wifi-capture-20261130-085318`), so a join after a scan saves both.
- **Leaving**, and joining another network in place of one, deauthenticates from the
  access point before taking the radio down, and gives the frame 20 ms to reach the
  air. iwm and the simulator stop without sending one, which would leave the access
  point holding the association until its own timer ended it.
- **Status** is joined once the link is up, which for WPA2 is after the handshake;
  joining while a join is wanted and the link is not up; idle otherwise.
- **Off unless wanted.** A radio is down, its firmware stopped, unless a join is
  wanted: one brought up only to scan keeps scanning for 30 s after the scan is read,
  so that the join that usually follows (the Wireless service's own, or the user's
  from the network list) starts from it, and then goes down. A probe for a hidden
  network goes down at once. See
  [Turning the radio off](#turning-the-radio-off) for the kill switch and the
  Power service.
- **Failures** net80211 does not record are recovered from the frames the driver
  passes through `bsd_wlan_observe` before `ieee80211_input`, and from state changes:
  a deauthentication or disassociation's reason; a refused authentication or
  association's status (`rejected`); authentication or association timing out
  (`noAnswer`); falling out of RUN with no frame to explain it (`lost`); and two
  scans with nothing matching (`notFound`, while net80211 keeps scanning). Two
  handshake timeouts from the access point in one join, with the key never
  installed, are `wrongKey`: the radio stops trying, since it would only fail the
  same way. One is not enough, since an access point's handshake timer can outlive
  an earlier attempt and deauthenticate the next.

### Turning the radio off

Three things turn a radio off, each in a different place.

- **A hardware kill switch** is the driver's: iwm reads the platform's switch in its
  interrupt handler and from its hardware start and stop, stops a running radio when
  the switch turns it off, and starts it again when the switch is released if it was
  up. The driver reports the switch with `bsd_wlan_set_killed` (iwm after each
  interrupt, through [iwm/killswitch.c](wireless/iwm/killswitch.c), which reads iwm's
  softc). While the switch holds the radio off, `Wireless.status` sets `radioOff`,
  scans answer `kNotReady`, and a join is held, as joining, until the switch is
  released; the network a joined radio was on is not reported lost. The HP EliteBook
  745 G6 has no hardware switch, so this is checked only against the simulator, whose
  `WirelessSim.setKillSwitch` stands in for one.
- **Turning Wi-Fi off** is the [wireless service's](#the-wireless-service): `off` in
  `system.wireless`, which `WirelessNetworks.setOff` and `net wifi off` and `on`
  change. Every radio the service manages leaves its network, which takes it down,
  and joins and scans nothing until Wi-Fi is turned back on. It is a setting, so it
  lasts across restarts.
- **The wireless key** toggles that setting. On the EliteBook, the key raises general
  purpose event 2, whose `_E02` notifies `\_SB.WLBU`, an `HPQ6001` device present when
  `_OSI` answers Windows 8 or later; the [ACPI service](../services/acpi/acpi.md#the-wireless-button)
  counts the notification and reports it as `wirelessButton`, and the wireless
  service, watching `Acpi.watch`, turns Wi-Fi off or on once for each press the count
  says happened since it last looked. The firmware turns nothing off itself. The key
  also sends PS/2 code `e0 78`, which the keyboard driver drops. The key's light stays
  lit whatever Wi-Fi does: `WLBU`'s `WLED` method changed nothing on the laptop (see
  [the ACPI service](../services/acpi/acpi.md#the-wireless-button)).

**Stopping the machine.** The radio answers the [Power service's](../services/power.md)
`prepareToStop` by leaving its network, deauthenticating, and stopping, which for iwm
is what its own quiesce (`iwm_activate` with `DVACT_QUIESCE`) does. It runs on a thread
of its own rather than the layer's control thread, so a scan in progress there does not
hold up the stop. The radio is then idle, and serves on: the wireless service joins
again on seeing it idle, so a stop that fails leaves Wi-Fi working.

**Suspending.** The radio answers `DeviceProvider.suspend` the same way: it leaves its
network and stops, and the frame path's buffers go back to the Ethernet class. Leaving
makes the radio idle, which the wireless service answers at once with a scan, and a scan
brings the hardware up and loads its firmware; so from the start of a suspend until
resume, `Wireless.scan`, `join` and `leave` wait (`Radio::whileAwake`), including one
already queued for the control thread. A scan the control thread is in when the suspend
arrives is cut short by the leave, which runs on its own thread; a second leave on the
control thread then stops a radio that a scan or join brought up after the first.

On resume iwm's and iwlmld's drivers clear the retry timeout at configuration offset
`0x41` and program their MSI-X tables again, as `iwm_resume` and `iwx_resume` do (waking
resets both, and PciBus restores only the header), and the radio wakes idle: the held
calls run, and the wireless service joins a known network again, as after losing one,
and that join brings the hardware up from reset, firmware and all, as any interface
coming up does. Neither `iwm_activate` nor `iwx_activate` is called. Under QEMU the
simulator suspends and resumes this way in every test run, and iwm on the laptop rejoins
its network after a suspend to RAM.

### The wireless service

[services/wireless](../services/wireless/wireless.cpp) serves
[WirelessNetworks](../services/wireless/wirelessnetworks.capnp) on the name
`wireless`, and starts at boot. It follows the `ethernet` class through
`DeviceRegistry.watch`, as the network service does, and treats each device whose
`medium` is `wireless` as a radio, reaching its control half through
`Ethernet.wireless`. Each radio has its own policy; a method naming a radio takes its
ethernet device's name, or an empty name for the first radio the service manages.

- **Settings.** `system.wireless` ([settings.json](../services/wireless/settings.json))
  holds `networks`, the known networks in order, each a name, `open` or
  `wpa2Personal` security, whether it is `hidden`, whether to `autoJoin` it, and the
  `channels` it was last joined on (up to four frequencies, the latest first, which the
  service keeps and the Settings app does not show), while
  their keys are the key agent's (see [Secrets](#secrets)); `radios`, keyed by hardware address,
  where `enabled = false` leaves a radio to other programs, as a disabled network
  interface is; and `off`, which turns Wi-Fi off (see
  [Turning the radio off](#turning-the-radio-off)). The service writes the networks it
  joins and forgets to the user file and follows the file for anyone else's changes.
  Names are UTF-8 text, so a network whose name is not cannot be stored.
- **Joining on its own.** Whenever the radio is not joined, and neither a caller, Wi-Fi
  being off, nor the radio's kill switch has stopped it, the service first scans only
  the known networks' `channels`, which takes a few channels' dwell rather than every
  channel's (3.7 s on the XPS 13), and joins a known network heard there. Otherwise
  it scans every channel, probes by name for the known hidden networks that scan did
  not hear (only an idle radio can), and joins the known network heard strongest, the
  earlier in the list on a tie, by [policy.cpp](../services/wireless/policy.cpp). So
  a known network heard on its usual channel is joined without looking for a stronger
  one elsewhere. A driver that cannot limit a scan scans every channel each time;
  iwlmld, iwm and the simulator all can.
  A network heard with other security than it is known by is never chosen, so an
  open network cannot stand in for a protected one of the same name. Finding nothing,
  it scans again after 5 seconds, doubling to a minute; a change of settings, of the
  radio's status or a caller's command looks again at once.
- **Keeping it joined.** A radio that loses its access point stays with net80211,
  which goes on looking for the same network; roaming within the network is
  net80211's too (see [Roaming](#a-radio-on-both-classes)). Once the radio reports
  the network missing, or 10 seconds after any other failure while joining, the
  service looks for another known network and moves to it if one is heard. A wrong
  key ends the radio's attempt, and the service does not join that network on its own
  again until the settings change or a caller asks.
- **Callers.** `status` follows the generation pattern and lists each radio with its
  `Wireless.status` and the known networks. `scan` lists what a radio hears, one entry
  per name through its strongest access point, strongest first, marking known
  networks. `join` takes a passphrase, derives the PMK with OpenSSL's PBKDF2, joins
  in place of whatever the radio is on, and replies once the radio is joined or gives
  up, with the failure; only a network that was joined is remembered, so a mistyped
  passphrase is not. A radio whose driver ends meanwhile comes back as another with the same
  address, for which a join waits up to 15 s and which it then asks once more. `joinKnown` joins with the stored security, key and hidden flag,
  even when the network does not join automatically; unknown names answer `kNotFound`.
  It returns the same failure result as `join`, and neither call is allowed while
  Wi-Fi or the radio's kill switch is off or the radio is unmanaged (`kNotReady`).
  `leave` leaves and pauses the radio until the next `join` or `joinKnown`, which
  lasts until the service restarts. `forget` removes a known network and leaves it on
  any radio joined to it.

`net wifi` ([apps/network/net.cpp](../apps/network/net.cpp)) shows the radios, with the
rate and aggregation of a joined one and what became of the frames each received and
sent, and the known networks, runs `scan [NAME]`,
`join NAME [PASSPHRASE] [--hidden]`, `leave` and `forget NAME` on the first radio, and
`on` and `off` for every radio. `join NAME` alone joins a known network as it is
remembered, and another as an open one. A passphrase given on the command line stays in
the shell's history. [The bar item](#the-bar-item) uses the same policy without
passing credentials through a command line.

**Testing.** The native `wireless network choice` Meson test
([policy_test.cpp](../services/wireless/policy_test.cpp)) checks the choice and the
key's text form. The suite's `useWirelessService`
([apps/testsuite/wireless.cpp](../apps/testsuite/wireless.cpp)) checks it in the
system: a network written to the settings while its access point is up, joined with
a lease from the uplink; Wi-Fi turned off, leaving the network and refusing a join,
and on, rejoining it; a roam to a second access point of that network on another
band as the signals cross, with an echo after it; a rejoin to the first when the
second goes; an open network and a hidden one joined by request and remembered as
such; reconnecting the saved hidden network without its passphrase, and refusing
a forgotten network or a saved-network join while Wi-Fi is off; a hidden network
heard without its name and found by it; a wrong passphrase neither joined nor
remembered; forgetting the network a radio is on; and leaving.
`useWireless` sets its radio's `enabled` to false for its own run, since it drives
`Wireless` directly.

### The bar item

The service publishes the [bar item](../library/bar/README.md) `bar.wireless` while
there is a radio. Its icon is gray while disconnected, has dots while connecting,
and a slash while Wi-Fi or the hardware kill switch is off. Its tooltip names the
connection or failure and, while connected, the signal in dBm, channel and link
rate. Signal and rate are snapshots: status changes refresh them, and opening the
menu takes a fresh reading. This indicates the radio's association; the network
service can still prefer a wired route.

Pressing the icon opens a scrolling menu below it and scans. Networks are listed
by strongest signal; each row shows its security and signal, marks the connected
network, and identifies saved networks. While connected, a scan reads what the
radio has heard without leaving the network. WPA3-only, WEP and 802.1X networks
are shown but disabled, as are unnamed hidden networks. If several radios are
present, the menu selects one, initially the first managed radio. Radios left to
other programs and radios held off by a hardware switch show their status and
disable scanning and joining. The menu stays open while what is chosen runs, and
every row but Turn Wi-Fi Off/On is disabled until it finishes.

Choosing an open network joins it at once, and a saved one with its saved security,
key and hidden flag. Choosing a new WPA2 network opens a dialog with a masked
password field, which needs 8 to 64 bytes; the service refuses 64 that are not a
hexadecimal key. Other Network… opens a dialog with a name of up to 32 bytes, an
Open network check box, which disables the password, and a Hidden network check
box, checked to begin with. A failed join keeps the dialog open saying why, with
what was typed but the password, and the service remembers successful joins only.

Saved Networks… shows the remembered networks, including ones outside the current
scan, with Connect and Forget for each. Forget removes the entry and leaves it on
radios using it. Disconnect leaves the selected radio and pauses automatic joining
until another join or service restart. Turn Wi-Fi Off/On applies to every managed
radio and is saved; the laptop's wireless key reaches the same state.

[item.h](../services/wireless/item.h) describes what the item shows, and the
native `bar wireless` Meson test ([item_test.cpp](../services/wireless/item_test.cpp))
checks the icon, the rows' enabled states, the dialogs and how names are escaped.
The suite's `useShell` opens the item's menu with the simulated radio, chooses
Other Network once a scan enables it, and waits for the dialog to be drawn
([apps/shell/README.md](../apps/shell/README.md#testing)).

### Secrets

A network's key is a secret. Joining needs the PMK, which for WPA2-PSK is PBKDF2 of the
passphrase and SSID and is as good as the passphrase for that network, so the service
keeps the PMK, never the passphrase, and keeps it in the
[key agent](../services/keys.md#wi-fi-keys), which gives the networks' keys to the
wireless service alone (`keys:wireless`). The service takes every key from the agent
when it starts and whenever the settings change, which includes the user volume holding
both appearing after it started, and gives the agent the key of each network it joins.
A key written into `system.wireless` beside a network, as 64 hexadecimal digits under
`key`, is moved to the agent and removed from the settings when the service reads it,
so the settings hold no key once it has; a network with no key in the agent is not
joined on its own.

### The iwm driver

`Iwm` ([iwm/iwm.cpp](wireless/iwm/iwm.cpp)) binds `pci:8086:2526`, the 9260. It
maps the function's configuration space and registers, has the Device Manager allocate
its message interrupt and programs it, MSI-X where the function has it, and attaches
OpenBSD's `if_iwm.c`, with the patches below, with `bsd_pci_attach`. Attaching runs on the
layer's control thread, since iwm loads its firmware and reads the card's address there,
sleeping until the firmware answers. The interface it attached is then served through
[`Radio`](#a-radio-on-both-classes), as the simulator's station is; a card whose
address could not be read is declined.

- **Interrupts** run on a thread of the driver's own, waiting on a port bound to the
  interrupt, never on the executor or a layer thread: the layer's threads sleep in
  firmware commands until the handler wakes them. The interrupt is acknowledged before
  iwm's handler runs. iwm masks the function's interrupts as it starts and unmasks them
  as it finishes, so a message after that is a new one, which an acknowledgment after
  the handler could consume, leaving the function masked for good.
- **Memory** for the device is [dma.cpp](wireless/dma.cpp), installed as the layer's
  DMA allocator before `bsd_init`: contiguous runs of device addresses below 2^36,
  since iwm addresses descriptors with 36 bits, allocated through the function's device
  handle from its bind (see [Devices](README.md#devices)). Up to 64 KB an allocation
  rounds up to a power of two, which keeps it aligned to its size on the bus, and is
  carved from 512 KB chunks and reused through free lists; larger ones get blocks of
  their own, unmapped and returned when freed. One device serves the process, since the
  layer's mbufs are shared by every interface; a second card's memory would be reached
  through the first's device, which is only right while device addresses are physical.
  The frame pool the network service shares is the [ethernet half's](ethernet.md), in
  ordinary memory, since the radio copies frames to and from mbufs.
- **Firmware** is linux-firmware's `iwlwifi-9260-th-b0-jf-b0-46.ucode`, installed at
  `/Desktop/Firmware/iwlwifi` (see [firmware/README.md](../firmware/README.md)); iwm asks
  for it by OpenBSD's name for the same file, `iwm-9260-46`.
- **Failure reasons.** `if_iwm.c` is compiled with `ieee80211_inputm` renamed to
  `bsd_wlan_inputm`, which passes each frame through `bsd_wlan_observe` before net80211,
  as the simulator does by hand.
- **Transmit timeouts.** iwm gives each transmit queue 15 seconds to answer a frame,
  then logs `device timeout` and restarts the hardware. In the second before that,
  [iwm/timeouts.c](wireless/iwm/timeouts.c), in front of iwm's watchdog, logs the 802.11
  state and access point, each queue with frames outstanding and how far the hardware's
  scheduler has read it, whether the hardware has closed received buffers the interrupt
  handler has not taken, the interrupt cause and mask registers, and the firmware's error
  log, which is what iwm itself prints only for an interface marked `IFF_DEBUG`. The
  wireless layer logs each join's steps the same way: the access point, channel and
  signal it authenticates with, and every change of state into or out of
  authentication, association and `RUN`.
- **The DTIM period before association.** net80211 joins with a copy of the access
  point's scan entry, and only a beacon heard once associated gives the copy a DTIM
  period; a scan that heard only probe responses leaves it without one. iwm then tells
  the firmware the station is not yet associated and waits for a beacon. On the laptop,
  joining an access point on channel 161 that way, the firmware heard nothing from the
  moment it reached `RUN`, beacons included, and never sent the handshake's second
  message until the transmit timeout restarted the hardware; channel width and power
  saving made no difference. Why the firmware goes quiet in that state is not known.
  [iwm/beacon.c](wireless/iwm/beacon.c) sits between iwm and net80211's state machine
  and, as iwm hands over `ASSOC`, gives a copy without a DTIM period the scan entry's,
  with the beacon timestamp it counts from, as heard during authentication if not
  before; joins that way completed on the laptop. With no beacon heard at all it assumes
  a period of one, which the first beacon corrects.
- **Power saving.** iwm lets the firmware turn the radio off but never tells it to save
  power with the access point, so the receiver stays on between beacons, and it leaves
  beacon filtering off, so each of the access point's beacons, about ten a second, reaches
  the host. Once each association's link is up, which with WPA is once the handshake has
  made the port valid, [iwm/power.c](wireless/iwm/power.c) turns beacon filtering on and
  sends the MAC power command again with power management on and receive and transmit
  data timeouts of 100 ms, as Linux's iwlwifi does by default, which turns beacon abort on
  with it. OpenBSD leaves filtering off because net80211 learns protection changes from
  beacons; the firmware's filter still passes a beacon whose elements changed, as Linux's
  mac80211 relies on, one whose signal moved by 5 dB, and one in every 50. `wifipm=0` on the
  boot line leaves power management off, and `wifibf=0` beacon filtering. It logs `saving
  power with` and the access point once per association.

The platform's kill switch and stopping the machine are described in
[Turning the radio off](#turning-the-radio-off).

#### iwm's patches

Three changes to `if_iwm.c` and `if_iwmvar.h` are kept as patches in
[external/openbsd/patches](../external/openbsd/patches), which
[tools/openbsd-import.py](../tools/openbsd-import.py) applies on every import and
`--check` applies before comparing, so the vendored files are OpenBSD's at the
recorded commit plus these. Each change is marked `DesktopOS:` in the source.

- **A scan limited to some channels** (`0001-iwm-scan-limit.patch`): iwm takes the
  layer's limit with `bsd_wlan_take_scan_limit` as it builds a scan's channel list,
  for the Wireless service's scan of its known networks' channels.
- **The INIT firmware kept from attaching** (`0002-iwm-keep-init-firmware.patch`):
  the 9260's firmware has separate INIT and regular images, and iwm loads INIT to
  read the NVM at attach, and again to calibrate before loading the regular image
  each time the interface comes up. The INIT firmware attaching started now runs on
  for 60 s, and a bring-up in that time calibrates it rather than loading it again;
  the regular image is loaded as before. It is stopped as the iwlmld driver's is: at
  the end of the 60 s, before a suspend, at once when the kill switch holds the radio
  off, and by any device stop.
- **The temperature the firmware measures** (`0003-iwm-temperature.patch`): iwm ignores
  the notification carrying it, which now leaves it in the softc
  ([The cards' temperature](#the-cards-temperature)).

Ending a scan at once needs no patch: [iwm/scan.c](wireless/iwm/scan.c) sends iwm's
own scan abort, beside the other helpers that reach into iwm's softc.

### The iwlmld driver

`Iwlmld` ([iwlmld/iwlmld.cpp](wireless/iwlmld/iwlmld.cpp)) binds `pci:8086:4d40`, the
BE213 of Intel's Wildcat Lake: a Bz MAC with a Wh radio, integrated in the chipset
(CNVi), whose firmware speaks only Intel's MLD API, which Linux drives with its
`iwlmld` op mode. OpenBSD's iwx implements that API for Bz cards with the Wi-Fi 6E
radio on version 100 firmware but refuses Wi-Fi 7 radios, so the driver is a fork of
it: [iwlmld/if_iwx.c](wireless/iwlmld/if_iwx.c) and its two headers, which keep iwx's
names and structure so OpenBSD's changes can still be taken. OpenBSD's own copy is in
[external/openbsd](../external/openbsd/README.md) to diff against. Where the fork
departs from iwx, it follows Linux's iwlwifi and iwlmld, whose license is "GPL-2.0 OR
BSD-3-Clause", and the comments name the Linux function. The program around it is
iwm's: the same interrupt thread, DMA allocator, firmware reader and
[`Radio`](#a-radio-on-both-classes).

The firmware is linux-firmware's `iwlwifi-bz-b0-wh-b0-c109.ucode`
([firmware/README.md](../firmware/README.md#iwlwifi)), which the driver asks for by
that name and which carries the radio's PNVM inside it. Each command's layout depends
on the version the firmware declares for it, so the driver keeps a table of the
versions it implements, and reading a firmware that declares others logs each one
(`firmware ... has ... at version N`) once. Linux's capture of the laptop's card,
[Data from Linux](#data-from-linux), recorded c106 binding and joining, which is what
the commands were checked against. Of the versions c109 declares differently, those
the driver uses keep the layouts and fields it reads, as Linux 7.4's iwlmld reads
them; the table's comment in [if_iwx.c](wireless/iwlmld/if_iwx.c) lists them.

Where the fork behaves differently from iwx:

- **Firmware start.** The TLVs iwx does not know are skipped, as Linux skips them, and
  the file's 71 sections and 68 scan channels fit. The PNVM embedded in the file is
  loaded, the section for the radio's SKU chosen. The Bz transport follows Linux where
  iwx differs: the MAC access request bit in power-up, the card prepared again after
  its reset, the STEP mailbox value of the laptop's firmware tables, and the
  firmware's reset handshake before each stop. ALIVE is read in its version 8 layout,
  and the radio is checked to be Wh before attaching.
- **The firmware attaching starts** to read the card's address is kept running for
  60 s, where iwx stops it at once, and bringing the radio up in that time configures
  it rather than loading it again; nothing scans or transmits meanwhile. The automatic
  join can start only once the user's known networks can be read, after logging in,
  so the time is long enough for a quick login and short enough that a machine that
  joins nothing stops it soon. It is stopped at once if the kill switch holds the radio
  off, and before a suspend.
- **Initialization** is iwlmld's sequence: INIT_EXTENDED_CFG for the PHY and
  PHY_CONFIGURATION, the NVM in its version 5 reply, then debug asserts off, antennas,
  Bluetooth coexistence in Linux's mode, the SoC's latency, temperature thresholds and
  the thermal budget, the scan configuration, device power, the transmit power limits
  and the regulatory domain, whose later changes the firmware's notifications pass on.
  LTR_CONFIG, which iwlmld no longer sends, is not sent.
- **Transmit power limits.** The machine's maker keeps per-chain SAR limits in UEFI
  variables, which the driver reads through the
  [Acpi service](../services/acpi/acpi.md#firmware-variables) before it attaches:
  `UefiCnvWlanWRDS`, sent as SAR profile 1 for both chains in REDUCE_TX_POWER, and
  `UefiCnvWlanWGDS`, the geographic offsets, in PER_CHAIN_LIMIT_OFFSET, decoded as
  Linux decodes them ([sar.cpp](wireless/iwlmld/sar.cpp)). A machine without an
  enabled WRDS gets neither, and the firmware keeps to its own limits, as under
  Linux. The driver logs once which it found. The settings that could raise power or
  enable bands (LARI, PPAG, TAS and the SAR and AP-type tables) are not sent. A
  refused limit is logged and initialization goes on, where Linux would fail it.
- **Joining** is in iwlmld's order: the PHY context, the MAC, a link added and
  activated, power, the access point's station and rate control at legacy rates and
  20 MHz, the management queue and session protection; on association the station,
  rate control, the MAC and the link are updated, and rate control reaches the full
  width once the port is authorized. Keys are added with SEC_KEY, group keys never
  transmitting; a key replacing one under the same ID, as a rekey does, is added once
  the old one is removed, and keys are removed before the station is. Slot, protection and EDCA changes
  go to the link, where MLD firmware keeps them.
- **Transmit queues** are numbered by the firmware, the lowest free first; the driver
  asks for that number, and gives back a queue the firmware numbered otherwise.
  Completions name their queue, and A-MPDU completions are reclaimed by queue
  whatever the state of the block-ack session, since the firmware sets up transmit
  aggregation itself. The slots a ring's commands are built in are each a multiple of
  64 bytes, where iwx's are 324, because the card writes the packet number it encrypts a
  frame with back into the start of its slot, which Linux also keeps from crossing a
  64-byte boundary.
- **Received frames** lose the MIC or CRC the firmware leaves at their end, which
  net80211 expects drivers to strip; frames from 6 GHz are dropped, since net80211
  numbers 6 GHz channels as it does the others; a decrypted frame is accepted on its
  MIC alone, as Linux accepts it; and the firmware's frame-release notifications
  free frames a block-ack session holds behind a hole.
- **Rates** are in version 3 of the firmware's format, with the MCS in five bits.
- **802.11ax** is offered on 5 GHz channels, which iwx does not do; net80211 negotiates
  it. The offer is Linux's for this card: 160 MHz, two streams and MCS 11, so 1201 Mb/s
  on an 80 MHz channel. The one difference is the packet padding, which net80211 has no
  thresholds for, so the offer asks for 16 µs throughout. On association the station,
  link and rate control commands carry what Linux's do: the access point's packet
  extension, HT Control support, rates, BSS color and MU EDCA parameters.
  [he.cpp](wireless/iwlmld/he.cpp) works these out, reading from the association
  response what net80211 does not keep, and its test holds them to what Linux sent for
  the same access point. A beacon that changes the color or the MU EDCA parameters
  updates the link. `wifiax=0` on the boot line leaves 802.11ax out, which joins at
  802.11ac rates, at most 867 Mb/s on an 80 MHz channel.
- **The longest A-MSDUs** the standards have are accepted, 7935 bytes in 802.11n and
  11454 in 802.11ac and ax, where iwx takes 3839 and 3895. The card splits them into
  frames, so none needs more than one receive buffer.
- **Slots at 5 GHz** are always short, as the band has no others. iwx goes by the access
  point's capabilities, which do not say at 5 GHz.
- **Scanning** uses the version 18 request.

At the info level the driver logs the card, its firmware and address once, and each
join's authentication and association; the Wireless service logs the network joined
and how long joining took, from the scan that looked for it, the join asked for, or
the link lost.
Its own messages, each step of starting the firmware and every command it sends, are
at the debug level, made only when the program keeps debug lines
(`log=info,Iwlmld=debug`, see [the command line](../library/commandline.md)).
`wifidebug=` on the boot line sets how much of them it makes: 1 those steps, 2 and
more also what moves, 0 none.

Not implemented: 6 GHz, 802.11ax at 2.4 GHz (net80211 has one set of 802.11ax
capabilities for both bands, and the driver's are for 5 GHz, so 2.4 GHz is joined at
802.11n rates), EHT rates, which net80211 does not negotiate, sending A-MSDUs,
multi-link operation, WPA3, more than one receive queue, and the regulatory settings in
the maker's UEFI variables (LARI, PPAG, TAS and the others above), which are read only
for the transmit power limits.

802.11ax works on the laptop on an 80 MHz channel ([Laptop validation](#laptop-validation)).

### The bwfm driver

`Bwfm` ([bwfm/bwfm.cpp](wireless/bwfm/bwfm.cpp)) binds `pci:14e4:4433`, the BCM4387 of an
M1 Pro MacBook Pro, and runs OpenBSD's `bwfm(4)` with the
[patches below](#bwfms-patches). It is built for aarch64 alone.

- **What the card does itself.** Its firmware runs the radio, scans, associates and sends
  Ethernet frames as 802.11 ones. net80211 keeps the list of networks and its state, and does
  the key handshake, whose keys the driver gives the firmware; the firmware's own supplicant
  is turned off.
- **Messages.** The card has both kinds of message interrupt, and the driver uses MSI, as
  OpenBSD and Linux do.
- **What the devicetree says.** The card does not know its address, which the boot loader put
  in its node from the Mac's own, nor which board it is on, which chooses among the firmware's
  files. The program reads them through [PciBus](README.md#a-macs-pcie-host) and declines a
  card that has neither.
- **The firmware** is Apple's. The program reads it from the archive the Asahi installer left
  on the boot partition ([firmware/README.md](../firmware/README.md)), for which it waits up to
  30 s while volumes are mounted, and keeps it in memory, since bringing the card up again loads
  it again. Only a [boot partition](../services/files.md#boot-partitions) is looked at, which
  nothing but the system's own installers can write.
- **When the firmware stops.** The firmware the installer leaves, 20.96.31.0.8.7.148, sometimes
  takes an error of its own within about 50 ms of associating and answers nothing after it: in
  about one join in eight on the home network (runs of 2027-01-01), whichever access point and
  band, and with any one of its beamforming, 802.11ax, power saving, roaming and idle power-down
  turned off. The driver sees it within a quarter of a second while joining, and within 10 s once
  joined, and ends, and the one started in its place loads the firmware again, which takes about
  two seconds. The [wireless service](#the-wireless-service) then asks the radio that comes back
  for the network again.
- **Rates.** The firmware chooses the rate and says it in kilobits a second, which several
  modulations and numbers of streams can make, so `net wifi` shows the speed, the width and the
  newest standard that has such a rate. It is asked each time the status is read afresh.

#### bwfm's patches

Kept as [iwm's](#iwms-patches) are:

- **The channel to join on** (`0004-bwfm-join-channel.patch`): the firmware is told where the
  access point was heard, where it would otherwise scan every channel again for 2.5 s.
- **The firmware's rate** (`0005-bwfm-rate.patch`), passed to the layer with
  `bsd_wlan_set_rate`.
- **Frames held** (`0006-bwfm-frames-held.patch`): no more are taken from the interface's queue
  than a flow ring has places for, since one that finds its ring full is lost.
- **Firmware that stops** (`0007-bwfm-firmware-stops.patch`): the driver looks at the flags the
  firmware marks when it does.

### The cards' temperature

Both drivers present the [`sensors` class](sensors.md), with one reading: the card's
temperature, which its firmware measures when asked
([temperature.cpp](wireless/temperature.cpp)). The command is the same, the PHY group's
`DTS_MEASUREMENT_TRIGGER`, and what comes back depends on the version of it the firmware
lists. The BE213's lists version 1, which takes no payload and answers with the
temperature. The 9260's lists none, so it is sent what Linux sends such firmware and
answers with a notification, which iwm's third patch keeps
([iwm/thermometer.c](wireless/iwm/thermometer.c)).

A measurement is kept for five seconds. There is none while the radio is off, since no
firmware is running, nor from suspend to resume. Firmware that does not take a command
can stop on it, which restarts the radio and drops the network, so a card that fails to
answer once is not asked again until the driver restarts. A failure as the machine
suspends does not count. The temperature at which the firmware stops the card is not
reported, because it does not say.

## Testing under QEMU

QEMU has no Wi-Fi device, the Mac cannot pass the laptop's PCIe card through, and a
USB adapter passed through would test a different chip and driver. So the simulator
is ours, as Linux's `mac80211_hwsim` is Linux's: a driver whose radios share a
software medium.

```text
station (net80211, station mode)  ── ethernet ──>  network service: DHCP, DNS, sockets
      │ 802.11 frames, per-pair signal
simulated medium (sim.c, in WirelessSim)
      │
access point (net80211, host AP mode)  ── bridge ──>  second virtio-net  ──>  QEMU user network 10.0.3.0/24
```

- **The medium** ([sim/sim.c](wireless/sim/sim.c)) is a driver in the sense net80211
  expects: it tunes channels, transmits what net80211 queues, encrypting in
  software, steps scans along every 120 ms, longer than a beacon interval so that
  beacons alone find every access point, and passes what it receives to
  `ieee80211_input`. A frame reaches every other running radio tuned to the
  sender's channel whose signal from the sender is not zero, and still tuned there
  when the medium's own task queue delivers it, so one radio's transmission never
  runs another's input inside it. Radios hear each other at -50 dBm until told
  otherwise. The channels are 1, 6 and 11 at 2.4 GHz and 36, 40, 44 and 48 at
  5 GHz, with 802.11a/b/g rates.
- **Background scans.** The station gives net80211 a background scan, so it roams as
  it would on iwm: it listens on each channel in turn for the same 120 ms without
  probing, since a probe from a joined station arms net80211's management timer,
  which reads an unanswered one as its access point gone, then returns to its access
  point and lets net80211 choose.
- **Access points** are net80211 in host AP mode, started on their channel without
  scanning, beaconing every 100 ms. A hidden one leaves its name out of its beacons
  and answers only probes that name it. They run the authenticator side of the same
  WPA2 handshake code, so the handshake is tested from both ends without porting
  hostapd. A station that hears no beacon from its access point for net80211's
  threshold, 30, probes it, and drops to scanning when that goes unanswered for
  5 s, as iwm does when its firmware reports missed beacons.
- **WirelessSim** ([sim/wirelesssim.cpp](wireless/sim/wirelesssim.cpp)) binds the
  software device `software:wirelesssim`, which `tools/run.py test` names on the boot
  command line (see [Enumeration and matching](README.md#enumeration-and-matching)),
  and serves the station through `Radio`. On the name `wirelesssim` it serves
  [WirelessSim](wireless/sim/wirelesssim.capnp), the test's controls: access points
  to add and remove, the signal each is heard at, and group rekeys. Only the test
  media install it.
- **The uplink.** An access point can bridge to an ethernet device, which it claims as
  the network service would: frames from its stations for anywhere else go out
  through it, and frames arriving on it go to the access point. Access points naming
  the same device share it, as one network's access points share its wired side, so
  a station that roams keeps its lease. `tools/run.py test`
  adds a second virtio network device for this, at `52:54:00:12:34:57` on a QEMU user
  network of its own, `10.0.3.0/24`, and names it on the boot command line as
  `wirelesstest=`. Test images ship `/Desktop/Settings/System/Network.json`
  ([sim/network.json](wireless/sim/network.json)) disabling that device, so the
  network service leaves it alone from boot.

**Testing.** The native `simulated wireless medium` Meson test
([sim/sim_test.c](wireless/sim/sim_test.c)) runs a station and access points
through the medium on the build machine: a scan hearing the access point with its
channel, signal and security, after which the radio stays up joined to nothing; a
wrong key, joined from that radio, reported as one and given up, which takes the
radio down; joining; frames both ways; a group rekey and broadcast
after it; the kill switch turning the radio off without the network counting as lost,
refusing a scan, and rejoining once released; the access point stopping, reported as
`lost`; a hidden open network heard without its name, then with it once probed for,
without being joined, and joined; and two access points of one network whose signals
cross, the station moving to the second on its own and passing frames through it, and
leaving it, which ends the access point's association. It takes about seventeen
seconds on the development Mac (`build/aarch64/drivers/wireless/wireless-sim-test`,
2026-10-06), most of it waiting for the station to notice the access point has gone.
The suite's `useWireless` ([apps/testsuite/wireless.cpp](../apps/testsuite/wireless.cpp))
runs the same sequence in the system through WirelessSim, `Ethernet.wireless` and the
network service, with DHCP over the air from the uplink's QEMU network and an echo to
its gateway, 10.0.3.2, and the kill switch through `WirelessSim.setKillSwitch`. It
checks the PMK derivation against IEEE 802.11's PBKDF2 vector first, since the PMK is
what `join` takes.

It then checks wired and wireless together: off-link traffic of both families stays
on the wired interface while the radio is joined, moves to the radio when the wired
interface is disabled, and comes back with it (see
[Routing](../services/network.md#routing)). The uplink has an IPv6
prefix of its own, `fec1::/64`, for this. Hidden and open networks and roaming are
checked through the [wireless service](#the-wireless-service).

Not yet tested here: block-acknowledgment reordering (the simulated radios negotiate
no 802.11n), and joining a network after a reboot, which the suite cannot do within
one run.

What it cannot check: iwm, the firmware, PCI power states, interrupts from a real
device, regulatory behavior, rate selection, power saving, real radio timing and
throughput. Those are the laptop's.

## On the laptop

The driver is tried on the laptop by network boot over the wired Ethernet, which keeps
working while Wi-Fi does not, with [kept logs](../services/output.md#kept-logs) for
anything that hangs, and its behavior is compared against the Linux trace of the same
step.

An alternative, not set up: the card is alone in IOMMU group 9, which `vfio-pci` needs,
so it could be passed through to QEMU on the laptop's Linux, running the x86_64 build
under KVM with `-device vfio-pci,host=02:00.0`, so a crash costs a QEMU restart rather
than a reboot. It would not exercise our interrupt routing or PCI setup on bare metal.

## Data from Linux

[tools/capture-wifi-linux.sh](../tools/capture-wifi-linux.sh) collects, into one
directory, the hardware and connection data from a laptop's Linux, for its first
wireless interface or the one `--interface` names:

- The device: `lspci -vvv -nn` for the card (`02:00.0` on the HP), the members of its
  IOMMU group, the module parameters of `iwlwifi` and of the op mode that loaded
  (`iwlmvm` for the 9260, `iwlmld` for Wi-Fi 7 cards), and every `iwlwifi` line from
  `dmesg`.
- The firmware Linux loaded, and every installed version of it with its PNVM, with
  their SHA-256s, to check against the copy we vendor and against OpenBSD's
  `iwm-9260-46`.
- The radio: `iw list`, `iw reg get`, `rfkill list`, and the NVM sections the op mode
  exposes under debugfs, if the kernel has them.
- The network: `iw dev <interface> link`, `station dump`, and a scan, from which the
  security each nearby network offers (WPA2, WPA3 or transition) can be read.
- With `--trace`, a disconnect and reconnect under `trace-cmd` with the `iwlwifi`,
  `mac80211` and `cfg80211` events: every host command and firmware notification in
  order, as the amdgpu bring-up used. It needs the kernel's iwlwifi device tracing,
  which the script checks for.

**The trace holds keys.** The commands that install keys carry the session's
pairwise and group keys. They are useless once that session ends, but the trace
should not be shared beyond this work. Nothing the script collects contains the
passphrase.

## Laptop validation

In laptop netboot runs on 2026-10-06, iwm reported hardware revision 0x320, firmware
46.7e3e4b69.0 and the address Linux reads, with the card's register window
[assigned by PciBus](README.md#enumeration-and-matching), since firmware leaves it
unassigned; `net wifi scan` heard the home network, and `net wifi join` joined it,
taking a DHCP lease and an IPv6 address from the router's advertisements; with the
cable unplugged, `net lookup`, `curl` and `ssh` worked over it.

Throughput measured 2026-10-06 from the laptop's usual spot against
[tools/throughput.py](../tools/throughput.py) on a wired Mac, with the `curl` commands
it documents (500 MB down, 200 MB up), at 14737952. Our runs used the production
netboot build, joined at 802.11ac MCS 6, two streams, 80 MHz, 585 Mb/s. Linux uses
160 MHz on this network, which iwm cannot.

| | Download | Upload |
|---|---|---|
| DesktopOS, Wi-Fi | 200–256 Mb/s (3 runs) | 114–141 Mb/s (4 runs) |
| Linux, Wi-Fi | 662–666 Mb/s (2 runs) | 218–228 Mb/s (2 runs) |
| DesktopOS, RTL8168 wired | 365 Mb/s (1 run, at a0491eb7) | not measured |

Download depends on lwIP sending selective acknowledgements: without them, the same
build measured 103–134 Mb/s down and no change up.

speedtest.net on 2026-12-07, one run each with production builds. The XPS 13 is the
machine with the BE213, joined on an 80 MHz channel at 802.11ax MCS 11, two streams,
1200 Mb/s, which is also Linux's rate there. The HP is the one with the 9260 and the
RTL8168:

| | Download | Upload |
|---|---|---|
| DesktopOS, XPS 13 Wi-Fi, at 63ef381a6 | 753 Mb/s | 42 Mb/s |
| DesktopOS, XPS 13 Wi-Fi at 802.11ac, at 9a36a07d5 | 499 Mb/s | 42 Mb/s |
| Linux, XPS 13 Wi-Fi | 827 Mb/s | 41 Mb/s |
| DesktopOS, HP wired, at a0947ae83 | 865 Mb/s | 41 Mb/s |
| Linux, HP wired | 910 Mb/s | 41 Mb/s |

The internet connection limits the upload. To the wired Mac, the XPS 13 at 802.11ac
sent 200 MB at 429 Mb/s (one run, at 9a36a07d5).

The M1 Pro MacBook Pro on 2027-01-01, with a production build from memory, joined on an
80 MHz channel at 802.11ax, 1200 Mb/s, to [tools/throughput.py](../tools/throughput.py) on a
wired Linux PC, one run: 631 Mb/s down (300 MB) and 602 Mb/s up (200 MB).

The HP wireless key reached `\_SB.WLBU` on 2026-10-06, turned Wi-Fi off and on
from the first press, and Wi-Fi stayed off across a restart; see
[Turning the radio off](#turning-the-radio-off). The key's light is not driven.
A shutdown's deauthentication is not checked. Shell controls are checked with the
simulated radio; their laptop interaction remains a hardware check.

## Later

Proposed, not implemented:

- WPA3 (SAE) and 802.1X through wpa_supplicant in the wireless service, with EAPOL and
  SAE authentication frames over the `wireless` class; OpenSSL is already ported for
  its cryptography.
- Power saving beyond Linux's defaults: low-power receive and U-APSD.
- Other cards: iwm covers Intel's 7000, 8000 and 9000 series; OpenBSD's `iwx` covers
  the AX200 and later over the same layer.
