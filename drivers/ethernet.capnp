@0xff15ef9b72ee7bd8;

using Rpc = import "/base/rpc/desktop.capnp";

# The ethernet device class: a driver that moves Ethernet II frames and reports link state, and
# knows nothing about what the frames carry. See drivers/ethernet.md for buffer ownership, ordering
# and errors.

interface Ethernet {
  # What carries the frames. A wireless driver presents its data path through this same interface.
  enum Medium {
    wired @0;
    wireless @1;
  }

  enum Link {
    down @0;

    # Associating or authenticating; frames cannot flow yet. Wired drivers do not report it.
    connecting @1;
    up @2;
  }

  # One frame in the shared pool: `length` bytes at `offset` within buffer `buffer`.
  struct Frame {
    buffer @0 :UInt32;
    offset @1 :UInt32;
    length @2 :UInt32;
  }

  # `address` is the six-byte MAC address. `maxFrame` is the longest frame `transmit` accepts,
  # header included and frame check sequence excluded. A transmitted frame must start at least
  # `headroom` bytes into its buffer. `offloads` is a bit set and is zero until offloads exist.
  info @0 () -> (address :Data, mtu :UInt32, maxFrame :UInt32, headroom :UInt32,
                 offloads :UInt64, medium :Medium);

  # Generations start at 1; 0 reads now. A matching generation waits for a change. `identity`
  # changes whenever the network behind the link may have changed: every transition to up, and for
  # a radio, a roam to another access point. `bitsPerSecond` is zero when unknown. One outstanding wait per connection.
  linkState @1 (since :UInt64) -> (generation :UInt64, state :Link, identity :UInt64,
                                   bitsPerSecond :UInt64);

  # Claims the frame path for this connection and returns its pool. Buffers [0, receiveBuffers)
  # receive and the next transmitBuffers transmit; buffer i begins at i * stride and is
  # bufferSize bytes. Map once with read/write permissions and write-back caching.
  open @2 () -> (pages :UInt32 $Rpc.handle(pageset), stride :UInt32,
                 bufferSize :UInt32, receiveBuffers :UInt32, transmitBuffers :UInt32);

  # Returns `returned` as release does, then waits for at least one received frame. Each frame's
  # buffer is the caller's until released. One outstanding receive per connection. `overruns` is how
  # often, since the driver started, a frame arrived and was lost for want of a receive buffer: each
  # such frame where the driver can count them, and otherwise each time the device said it had none.
  receive @3 (returned :List(UInt32)) -> (frames :List(Frame), overruns :UInt64);

  # Waits for at least one free transmit buffer and grants up to `count`.
  acquire @4 (count :UInt32) -> (buffers :List(UInt32));

  # Queues acquired buffers for transmission in order. Each returns to the free set once the
  # device has sent it; the caller must not touch it after this call.
  transmit @5 (frames :List(Frame)) -> ();

  # Returns received buffers, and acquired transmit buffers that will not be sent.
  release @6 (buffers :List(UInt32)) -> ();

  # Stops the frame path, cancels waits and revokes the pool. Closing the connection does the same.
  close @7 () -> ();

  # A channel speaking Wireless (drivers/wireless.capnp), the radio's control half, when `medium`
  # is wireless. Wired drivers do not implement it, so it answers kNotFound.
  wireless @8 () -> (control :UInt32 $Rpc.handle(channel));
}
