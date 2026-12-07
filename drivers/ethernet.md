# Ethernet devices

A driver of the `ethernet` class moves Ethernet II frames and reports link state.
It knows nothing about IP; the [network service](../services/network.md#the-network-service)
is its client. The interface is [Ethernet](ethernet.capnp). The drivers are
[VirtioNet](virtionet/virtionet.cpp), for QEMU's virtio network device over MMIO
and PCI, [Rtl8168](rtl8168/rtl8168.cpp), for the HP laptop's Realtek
RTL8168ep, and [UsbEthernet](usbethernet/usbethernet.cpp), for USB adapters that
speak CDC Ethernet.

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
associate before frames can flow, and no wired driver reports it. `bitsPerSecond` is zero when unknown, as
it always is from VirtioNet; Rtl8168 reports the negotiated speed, and UsbEthernet the one its adapter
reports.

Any connection can call `info` and `linkState`.

A wireless driver also answers `wireless` with a channel to its radio's control half,
the [`Wireless` interface](wireless.md#the-wireless-class). No wired driver
implements it, so it answers `kNotFound`.

The Device Manager's `prepareToStop` reaches a driver through `ethernet::Device`'s
hook of the same name. No wired driver has anything to do, so it answers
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
Frames that arrive with no receive buffer free are dropped by the device, as on any
network interface, or by a driver that copies them. Each `receive` reply carries
`overruns`, how often that has happened since the driver started: a count of frames
from a driver that copies them, and from Rtl8168 a count of the interrupts in which the
chip said so, since it does not say how many it lost. `net counters` shows it.

Rtl8168 has 1024 receive buffers, Wi-Fi and USB adapters 256 each, VirtioNet 64. At
1 Gb/s, 256 full-sized frames arrive in 3 ms and 1024 in 12 ms, which is how long the
driver and the network service may be kept from running before frames are lost. QEMU holds a frame for a full
virtio queue rather than dropping it, so VirtioNet there never shows this loss.

Writes to the pool are ordered before the `transmit` call by the call itself; the
driver's fence before it hands a descriptor to the device orders them before the
device reads them. As with
[audio buffers](audio.md#shared-pcm-buffers), a client keeps a writable mapping of
buffers it has given up: ownership is a protocol obligation, not page protection,
and writing a queued buffer can only corrupt the client's own traffic.

## Closing and errors

`close`, or the owning connection closing, takes the frame path back. The driver
stops the device so it holds no buffer, which for the PCI drivers means a reset, and
revokes the pool, so the owner that closed keeps none of its memory; each opening
gets a new pool, so a later owner cannot see an earlier owner's frames. Waiting
`receive` and `acquire` calls return `kCanceled`. Link state is still reported
while no one owns the frame path.

When the device is detached or fails, the driver stops it the same way but leaves
the pool to its owner, who learns of it only from the next call it makes: a
revoked pool would fault a frame the owner was writing at that moment, or one its
stack still held, in the owner's process. The owner stops using the pool once a
call returns `kCanceled`, and the memory goes when it unmaps the pool.

Frame path calls from a connection that does not own it return `kNotReady`, as does
`open` while any connection owns it. Once the device is detached or has failed,
every call returns `kCanceled`. A device that completes a buffer it was not given is
stopped and treated as failed; nothing restarts it.

## Stalls

The class watches for frames that stop moving, in either direction, so a frame path
that stops leaves a record of where. A timer runs only while the device holds
transmit buffers, or received frames wait with no `receive` call to take them. It
fires every five seconds (`kStallAfter`, Linux's transmit timeout) and compares
what has moved since it was armed:

- **Transmit.** The device held frames at both checks and finished none in between,
  while its link stayed up. The class warns that it has held them, says that it is
  sending again once it finishes one, and calls the driver's `transmitStalled` hook at
  each check while the stall lasts. The driver can report what the device shows and
  recover it, either by collecting what it finished without saying so or by stopping
  it as `reclaim` does and calling `restart`. `restart` takes back the transmit
  buffers, dropping their frames, offers the receive buffers again and calls `opened`.
  Only Rtl8168 implements the hook (see [RTL8168](#rtl8168)). The others' stalls are
  only reported.
- **Receive.** Frames were ready at both checks and the client took none in between.
  The class warns that its client has not asked for them, adding whether calls from
  the client are waiting unread on the connection's channel, which would put the stall
  in the driver rather than the client. Once the client takes frames again, it says
  so.

Warnings are logged once per stall. After the first ten transmit stalls of a run,
only every hundredth is reported. The
[network service](../services/network.md#the-network-service) warns from its side
when an interface has had no transmit buffer for as long.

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
is taken. The exceptions are the four PCIe PHY changes, whose values are Linux's
`rtl_hw_start_8168ep_3`'s: Realtek's driver writes a longer list for this revision. Both
take the MAC away from the DASH management controller and tell it when the driver
starts and stops, even with DASH disabled, so Rtl8168 does too.

At bind the driver resets the MAC, which also discards whatever state the
firmware's PXE driver left after a network boot, programs the address firmware
stored (the extended registers first, then the MAC registers, then a random
locally administered one), applies the PHY parameters, resets the PHY and starts
autonegotiation advertising 10, 100 and 1000 Mb/s full duplex, 10 and 100 half
duplex and both pause modes. The MAC itself starts when the frame path opens and is
reset again when it closes.

The receive ring has 1024 sixteen-byte descriptors, the most the chip takes, and the
transmit ring 256. Both are in the Device Manager's pool, with one descriptor per
buffer, so posting and queueing never find a ring full. The frame pool is 1024 receive
and 256 transmit buffers of 2 KiB in scattered pages. A receive descriptor
points at the start of its buffer, so frames start at offset 0 and the network header
is not four-byte aligned. The reported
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
responding, and the device is shut down. The status also says when the chip had no
receive descriptor for a frame or its receive FIFO overflowed, which the driver counts
as an overrun and does not take an interrupt for.

On a [transmit stall](#stalls) the driver first logs what the chip and its function
show. On the chip, that is its interrupt status and mask, command, transmit poll and
configurations, its PHY status, and the oldest queued transmit descriptor and next
receive descriptor. On the function and kernel side, it is the interrupts serviced
and when the last arrived, whether the kernel holds one not yet taken, and the PCI
command and status registers. It also logs whether messages are still on and vector 0
unmasked and programmed as the driver left it, and whether a message is pending
(`pci::Function::health`). Recovery then goes in steps:

1. At the first check the driver programs the vector again if the function lost it.
   It handles the events the chip raised as if their interrupt had come, saying so
   if that finished frames, and polls the transmitter again in case it missed a poll.
2. At each later check it resets the chip as `reclaim` does and calls `restart`, as
   Linux's `rtl8169_tx_timeout` does, three times at most.
3. After that it leaves the chip as it is.

None of this has run on the laptop.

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
stripping, statistics counters, interrupt coalescing, ASPM, wake-on-LAN, and
recovery from a receiver that stops while the transmitter works, which no check
notices. Whether the chip resumes on its own after the client has held every
receive buffer, so its ring ran empty, is assumed from how the ring works and has
not been observed.

## USB adapters

UsbEthernet binds a USB function's communication interface of CDC's Ethernet
Control Model (`usb-class:02:06:00`, CDC ECM 1.2) or Network Control Model
(`usb-class:02:0d:00`, CDC NCM 1.0), which is how most USB-C adapters can present
themselves: Realtek's RTL8153 offers ECM in its second configuration and Realtek's
RTL8156 NCM, behind a first configuration of their own that Linux's `r8152` drives,
and Xhci selects the CDC one as Linux does without `r8152`
([README.md](README.md#device-removal-and-usb)). An adapter with no CDC configuration,
as ASIX's AX88179 has none, is published with no driver; the log's line for its port
gives its IDs and interfaces.

The function is described by functional descriptors after the communication
interface's own: the Union names the data interface, which the driver opens beside
it with `UsbDevice.openInterface`, and the Ethernet Networking descriptor names the
string holding the MAC address, as twelve hex digits, and the longest frame, which
gives the MTU, up to what a 2 KiB pool buffer holds. An adapter missing either, or whose address string cannot be
read, is declined, as Linux's `usbnet_cdc_bind` declines it. The data interface has
no endpoints in setting 0 and its bulk pair in setting 1, which the driver selects.
Like Linux's `cdc_ether` and `cdc_ncm`, it then sets the adapter's packet filter to
its own address, broadcast and every multicast group, the last of which IPv6 needs
without a list of groups; an adapter that refuses keeps its own filter.

An NCM adapter is set up as Linux's `cdc_ncm_bind_common` sets it up: setting 1
then 0, to reset the function, then in setting 0 its transfer block parameters are
read (`GET_NTB_PARAMETERS`), 16-bit blocks are chosen where 32-bit ones are offered,
blocks it sends are limited to 16 KiB with `SET_NTB_INPUT_SIZE` where it would send
more, and CRCs turned off where it can append them; then, after 20 ms, setting 1. An
adapter that will not keep its blocks to 16 KiB is declined, since every block would
overrun the receive buffer. Blocks are parsed and built by
[ntb.cpp](usbethernet/ntb.cpp), which the build machine tests: a received block's
datagram tables are followed, up to eight of them, and a datagram outside the block
or shorter than a header is skipped; a sent block carries up to 32 frames, each
placed so that the payload after its Ethernet header is aligned as the adapter's
divisor and remainder ask, as Linux places them.

Frames are copied, so the pool is ordinary memory with no device addresses. One
patient bulk IN transfer is always waiting ([usb.capnp](usb.capnp)): with ECM it
receives one frame, with NCM one block, whose frames are copied into receive
buffers the client has given back, and dropped when it has given back none.
Received frames start two bytes into their buffer, so the network header after the
Ethernet header is four-byte aligned. Frames to send are copied into the transmit
transfer, one frame each with ECM and, with NCM, every queued frame that fits in one
block, so a batch from the client goes as one transfer. A transfer that would end on
a whole packet gets one more zero byte, so it ends with a short packet rather than
needing a zero-length one, as Linux's `usbnet` pads for `cdc_ether` and `cdc_ncm`
pads its blocks. A transmit buffer is free again once its transfer finishes, whether
or not it succeeded. A stall is cleared with `clearHalt`, and a loop that fails eight
transfers in a row waits 50 ms before the next.

The link comes from the communication interface's interrupt endpoint:
`NETWORK_CONNECTION` sets it up or down, and `CONNECTION_SPEED_CHANGE` gives the
downstream speed, which `linkState` reports; a notification longer than the
endpoint's packets is put back together. An ECM adapter need not send them, so its
link starts up, as Linux's `cdc_ether` takes it; an NCM adapter must, so its link
starts down until it says otherwise, as in Linux's `cdc_ncm`. QEMU's `usb-net`
sends none.

On a machine suspend the driver forgets what it was offered and sending, as every
ethernet driver's buffers are taken back. On resume Xhci has configured the adapter
again, with the data interface's setting, and the driver sets it up again as at
bind, since the filter and NCM's parameters went with the power; selecting setting 0
or 1 again ends the receive transfer waiting on the old one, and a new one starts.
Untried: no adapter has been suspended with the machine. The adapter is never
selectively suspended, since the driver does not allow it.

One transfer at a time each way, each copied through Xhci's buffer and into the
pool, limits what an adapter can carry; how much is unmeasured. Not implemented:
other control models (MBIM, EEM, RNDIS), the adapters' own vendor interfaces,
multicast filter lists, NCM's 32-bit blocks and maximum datagram size, statistics,
wake-on-LAN and selective suspend.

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

A headless test run also has QEMU's `usb-net`, a full-speed CDC adapter with an
ECM and an RNDIS configuration, ready on a user-mode network of its own,
10.0.4.0/24, and passes its address as `usbnettest`. The suite's `useUsbEthernet`
asks [run.py](../tools/run.py) to plug it into the second xHCI controller over QMP,
waits for UsbEthernet to publish it, runs the same checks against its gateway at
10.0.4.2, and asks for it to be taken away again, checking its device goes. That
covers the configuration choice, the data interface's setting, ECM and the
adapter's removal. NCM runs only on real adapters and in `ntb_test.cpp`, and the
link notifications only on real adapters.
