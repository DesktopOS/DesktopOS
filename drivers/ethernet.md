# Ethernet devices

A driver of the `ethernet` class moves Ethernet II frames and reports link state.
It knows nothing about IP; the [network service](../services/network.md#the-network-service)
is its client. The interface is [Ethernet](ethernet.capnp), and the one
driver is [VirtioNet](virtionet/virtionet.cpp), for QEMU's virtio network device
over MMIO and PCI.

## Description and link

`info` reports the six-byte MAC address, the MTU, the longest frame `transmit`
accepts (`maxFrame`, the MTU plus the 14-byte Ethernet header, no check sequence),
the `headroom` a transmitted frame must leave before it in its buffer, offload bits
(always zero today) and the medium. A wireless driver would implement this same
interface for its data path and report `wireless`.

`linkState(since)` follows the generation pattern of the Audio service's
`masterVolume`: generations start at 1, `since` of 0 reads at once, and a `since`
equal to the current generation waits for a change. One wait may be outstanding per
connection; a second returns `kNotReady`. `identity` changes whenever the network
behind the link may have changed, so a client restarts address configuration on a
change of identity rather than only on a drop. VirtioNet changes it on every
transition to up. `connecting` is for drivers that associate before frames can
flow, and VirtioNet never reports it. `bitsPerSecond` is zero when unknown, as it
always is from VirtioNet.

Any connection can call `info` and `linkState`.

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
virtqueue's publication fence orders them before the device reads them. As with
[audio buffers](audio.md#shared-pcm-buffers), a client keeps a writable mapping of
buffers it has given up: ownership is a protocol obligation, not page protection,
and writing a queued buffer can only corrupt the client's own traffic.

## Closing and errors

`close`, or the owning connection closing, takes the frame path back. The driver
resets the device, which is the only way to reclaim buffers a virtio network device
holds, configures it again, and revokes the pool, so a later owner gets new memory
and cannot see an earlier owner's frames. Waiting `receive` and `acquire` calls
return `kCanceled`.

Frame path calls from a connection that does not own it return `kNotReady`, as does
`open` while any connection owns it. Once the device is detached or has failed,
every call returns `kCanceled`. A device that completes a buffer it was not given is
reset and treated as failed; nothing restarts it.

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
scattered pages with the `scatter-memory` right: a buffer never crosses a page, so
each is physically contiguous. Buffers hold one frame each, so the MTU is limited to
what fits, 2016 bytes. The rings are in the Device Manager's DMA pool, a page per
queue. Devices whose queues are smaller than 64 entries are declined.

Control queues, multiple queue pairs, merged receive buffers, offloads, VLAN
filtering and statistics are not implemented.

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
interface again. See [network.cpp](../apps/testsuite/network.cpp).
