# Ethernet devices

A driver of the `ethernet` class moves Ethernet II frames and reports link state.
It knows nothing about IP; the [network service](../services/network.md#the-network-service)
is its client. The interface is [Ethernet](ethernet.capnp). The drivers are
[VirtioNet](virtionet/virtionet.cpp), for QEMU's virtio network device over MMIO
and PCI, and [Rtl8168](rtl8168/rtl8168.cpp), for the laptop's Realtek
RTL8168ep.

Everything below up to the drivers' own sections is implemented once, in
[ethernet/device.cpp](ethernet/device.cpp): the connections, single ownership of
the frame path, the pool and the holder of every buffer. A driver derives from
`ethernet::Device`, supplies hooks that post receive buffers, queue frames and take
every buffer back from its hardware, and reports completions and link changes.

## Description and link

`info` reports the six-byte MAC address, the MTU, the longest frame `transmit`
accepts (`maxFrame`, the MTU plus the 14-byte Ethernet header, no check sequence),
the `headroom` a transmitted frame must leave before it in its buffer, offload bits
(always zero) and the medium. A wireless driver implements this same
interface for its data path and reports `wireless`.

`linkState(since)` follows the generation pattern of the Audio service's
`masterVolume`: generations start at 1, `since` of 0 reads at once, and a `since`
equal to the current generation waits for a change. One wait may be outstanding per
connection; a second returns `kNotReady`. `identity` changes whenever the network
behind the link may have changed, so a client restarts address configuration on a
change of identity rather than only on a drop. Every driver changes it on each
transition to up, and a radio also when it roams to another access point while up
(see [Wi-Fi](wireless.md#a-radio-on-both-classes)). `connecting` is for drivers that
associate before frames can flow, and neither wired driver reports it. `bitsPerSecond` is zero when unknown, as
it always is from VirtioNet; Rtl8168 reports the negotiated speed.

Any connection can call `info` and `linkState`.

A wireless driver also answers `wireless` with a channel to its radio's control half,
the [`Wireless` interface](wireless.md#the-wireless-class). Neither wired driver
implements it, so it answers `kNotFound`.

The Device Manager's `prepareToStop` reaches a driver through `ethernet::Device`'s
hook of the same name. Neither wired driver has anything to do, so it answers
`kNotFound`; a radio leaves its network and stops (see
[Turning the radio off](wireless.md#turning-the-radio-off)).

## The frame path

`open` claims the frame path for its connection and returns a pageset with
read/write, observe, duplicate and transfer rights, but not revocation. Buffers
`[0, receiveBuffers)` receive and the following `transmitBuffers` transmit; buffer
`i` begins at `i * stride` and is `bufferSize` bytes. Frames carry their `offset`
within the buffer and `length`. Only metadata travels in messages: the device
reads and writes frame bytes in the shared pool directly.

| Call | Ownership |
|---|---|
| `receive(returned)` | Returns `returned` as `release` does, then waits for at least one frame and grants each received frame's buffer to the caller. |
| `acquire(count)` | Waits for at least one free transmit buffer and grants up to `count`. |
| Write a frame | Into a granted transmit buffer, starting at least `headroom` bytes in. |
| `transmit(frames)` | Queues granted transmit buffers in order. The caller gives them up; each becomes free again once the device has sent it. |
| `release(buffers)` | Returns granted buffers of either direction. |
| `close()` | Ends the claim. |

Every buffer is held by exactly one of the driver, the device, the ready list and
the client, and every call checks the buffers it names against that. A list naming
a buffer the caller does not hold, or the same buffer twice, is refused with
`kInvalid` and changes nothing; so is a transmitted frame that is shorter than an
Ethernet header, longer than `maxFrame`, outside its buffer or inside the headroom.
A receive reply carries at most 32 frames. One receive may be outstanding per
connection, but `release`, `acquire` and `transmit` may be called while it waits,
so a client can return buffers whenever its stack frees them.

Frames are sent in the order `transmit` lists them and calls are handled in the
order they arrive on a connection. Received frames are delivered in arrival order.
Frames that arrive while the client holds every receive buffer are dropped by the
device, as on any network interface.

Writes to the pool are ordered before the `transmit` call by the call itself; the
driver's fence before it hands a descriptor to the device orders them before the
device reads them. As with
[audio buffers](audio.md#shared-pcm-buffers), a client keeps a writable mapping of
buffers it has given up: ownership is a protocol obligation, not page protection,
and writing a queued buffer can only corrupt the client's own traffic.

## Closing and errors

`close`, or the owning connection closing, takes the frame path back. The driver
stops the device so it holds no buffer, which for both drivers means a reset, and
revokes the pool, so a later owner gets new memory and cannot see an earlier
owner's frames. Waiting `receive` and `acquire` calls return `kCanceled`. Link
state is still reported while no one owns the frame path.

Frame path calls from a connection that does not own it return `kNotReady`, as does
`open` while any connection owns it. Once the device is detached or has failed,
every call returns `kCanceled`. A device that completes a buffer it was not given is
stopped and treated as failed; nothing restarts it.

## VirtioNet

VirtioNet drives one receive and one transmit queue of 64 entries each, with one
interrupt for both and for configuration changes. It negotiates the MAC address,
MTU and link status features and no offloads, so frames carry complete checksums in
both directions and the 12-byte virtio header it writes before each transmitted
frame is zero. That header is what `headroom` reports, and it shares the frame's
descriptor. Received frames start 18 bytes into their buffer, which leaves the
network header four-byte aligned after the Ethernet header. A device without the
MAC feature gets a random locally administered address, and one without the status
feature is always up.

The pool is 64 receive and 64 transmit buffers of 2 KiB, two to a page, allocated as
scattered pages through the device handle (see [Devices](README.md#devices)): a buffer
never crosses a page, so each is one run of device addresses. Buffers hold one frame each, so the MTU is limited to
what fits, 2016 bytes. The rings are in the Device Manager's DMA pool, a page per
queue. Devices whose queues are smaller than 64 entries are declined.

Control queues, multiple queue pairs, merged receive buffers, offloads, VLAN
filtering and statistics are not implemented.

## RTL8168

On the laptop (2026-10-04, network boot) Rtl8168 took a DHCP lease, and `net ping`,
`net lookup` and an HTTP request to the router with `net connect` all succeeded.

Rtl8168 binds `pci:10ec:8168` and declines every chip but the RTL8168ep/8111ep,
which reports XID 0x502 in its transmit configuration register (Linux's
`RTL_GIGA_MAC_VER_51`); the family's other members need their own start sequences
and PHY tables. The laptop's function is one of five: two UARTs, an IPMI
interface and an EHCI controller are DASH management companions, which stay
unbound. This chip loads no firmware.

Realtek does not document the chip publicly. The values the driver programs are
Realtek's own, and two drivers carry them. Realtek's BSD-licensed driver for FreeBSD
(`if_re.c` 1.102.01, packaged as FreeBSD's `net/realtek-re-kmod`) holds the register
offsets and bits, the PHY parameter tables (`re_hw_phy_config_8168ep_2` for this
revision, its `MACFG_67`) and the start sequence (`re_hw_common`). Linux's `r8169`
(`r8169_main.c`, `r8169_phy_config.c`, GPL-2.0) holds the same values more compactly,
and the source cites its function names as the easier reference; neither driver's code
is taken. The exceptions are the four PCIe PHY changes, which are Linux's
`rtl_hw_start_8168ep_3`: Realtek's driver writes a longer list for this revision. Both
take the MAC away from the DASH management controller and tell it when the driver
starts and stops, even with DASH disabled, so Rtl8168 does too.

At bind the driver resets the MAC, which also discards whatever state the
firmware's PXE driver left after a network boot, programs the address firmware
stored (the extended registers first, then the MAC registers, then a random
locally administered one), applies the PHY parameters, resets the PHY and starts
autonegotiation advertising 10, 100 and 1000 Mb/s full duplex, 10 and 100 half
duplex and both pause modes. The MAC itself starts when the frame path opens and is
reset again when it closes.

Each direction has a ring of 64 sixteen-byte descriptors in the Device Manager's
pool, one per buffer, so posting and queueing never find a ring full. The pool and
buffers are VirtioNet's shape: 64 receive and 64 transmit buffers of 2 KiB in
scattered pages. A receive descriptor points at the start of its buffer, so frames
start at offset 0 and the network header is not four-byte aligned. The reported
length includes the frame check sequence, which the driver subtracts. Received
frames with an error summary bit, split across descriptors or too short for a
header are dropped by posting the buffer again. Frames are sent one descriptor
each, with no headroom; the chip pads short ones. The receive filter accepts the
station address, broadcast and every multicast group, so IPv6's groups need no
filter updates.

Link comes from the MAC's PHY status register on its link-change interrupt and
again whenever the frame path opens. On a transition, transmit low-power idle is
enabled when both ends advertise energy-efficient Ethernet at the link's speed.
ASPM and clock requests stay off in the chip, as Linux leaves them when firmware
has not granted the operating system ASPM control, which this laptop's firmware
has not.

Interrupts are one MSI-X or MSI vector. The pump masks the chip's interrupts,
reads and clears the status register, acknowledges the kernel object, handles the
work and unmasks, so an event that arrived meanwhile is still pending at the unmask
and sends another message. A status read of all ones means the function stopped
responding, and the device is shut down.

### Sleeping without a link

Once the link has been down for ten seconds, with DASH off and the machine not
suspending, the chip goes to sleep as Linux's runtime power management puts it
(`rtl8169_runtime_idle` and `rtl8169_runtime_suspend`): stopped as at a suspend,
which tells the management controller the driver has gone, with the events that end
L1 cleared (`rtl_disable_exit_l1`), and armed to wake on a link coming up: Config3's
LinkUp, Config2's PME_SIGNAL, and its PLL kept running in D3, without which the PHY
cannot see a link. The settings these replace are put back on waking. Rtl8168 then
asks PciBus to hold the function in D3hot until it signals a PME
([Sleeping while idle](README.md#sleeping-while-idle)). With all five of its
functions in D3hot, the link to the processor can rest. While the chip sleeps, the
frame path can be opened and closed, frames sent are dropped as a network may drop
any frame, and the link reads down.

When the PME arrives, PciBus has the function back in D0 within a second; the chip
was reset, so it is brought up as at bind and its interrupt programmed again, and
the class offers it the receive buffers. It then negotiates the link afresh, which
takes a few seconds, and sleeps again after another ten if no link comes. A machine
suspending while the chip sleeps wakes it first. The driver logs `sleeping until one
comes up` and `awake again`. PciBus refusing, as for a function without a PME from
D3hot, leaves the chip running for good. Untried on the laptop.

Not implemented: other chips of the family, offloads, jumbo frames, VLAN tag
stripping, statistics counters, interrupt coalescing, ASPM, wake-on-LAN, a transmit
watchdog and recovery from a hung chip. Whether the chip resumes on its own after
the client has held every receive buffer, so its ring ran empty, is assumed from
how the ring works and has not been observed.

## Testing

The QEMU virtio device sets attach a virtio network device on QEMU's user-mode
network: `virtio-net-pci` on the PC and `virtio-net-device` on the virt board. The
hardware sets attach an e1000e, which has no driver. `tools/run.py test` passes
`nettest=required` when the machine has a virtio network device, and the suite's
`useEthernet` then takes the device from the network service by disabling its
interface in the [network settings](../services/network.md#the-network-service),
claims the frame path, sends an ARP request for the user-mode
network's gateway at 10.0.2.2 and waits for its answer. It also checks single
ownership, the release of a frame path by `close` and by disconnecting, refused
buffer lists, and that the client cannot revoke the pool, then enables the
interface again. See [network.cpp](../apps/testsuite/network.cpp). Those checks
exercise the shared half of every driver.

QEMU emulates no RTL8168, so Rtl8168's own half runs only on the laptop, through
the network service, with [network boot](../kernel/boot.md#network-boot) and
[kept logs](../services/output.md#kept-logs).
