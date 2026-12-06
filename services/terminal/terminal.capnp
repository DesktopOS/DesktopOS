@0xf95efe9e5e604009;

using Rpc = import "/base/rpc/desktop.capnp";

# A byte stream, served to a process as one of its standard streams or opened from a device name:
# redirected input and output its launcher could not give as itself, and /dev devices. A Stream is never a terminal; a
# terminal is a pseudoterminal's slave end, a ring in shared pages (see
# user-include/base/pseudoterminal.h and services/terminal.md#pseudoterminals).

interface Stream {
  # A message, either way, fits the kernel's 64 KiB channel message limit, so the C library writes
  # and asks for at most 32 KiB at a time (kStreamChunk in library/base-cpp/files.cpp).

  # Writes bytes and reports the count. Retry after a short write.
  write @0 (data :Data) -> (written :UInt32);

  # Reads up to count bytes, waiting if none are available. Empty data means end of stream.
  read @1 (count :UInt32) -> (data :Data);

  # An event end reporting whether a read or write can complete without waiting, with the bits in
  # user-include/base/readiness.h, which the service keeps current for as long as the end exists.
  # End of stream is readable, since a read returning zero completes immediately. The service
  # changes the bits before answering a call that changed them. No event means a stream that is
  # always ready, such as one over a file.
  readinessEvent @2 () -> (event :UInt32 $Rpc.handle(event));

  # Returns a new channel to the same stream, as File.clone does for a file: how a device's
  # descriptor is passed to another process, which then speaks to the device's service itself
  # (services/local-sockets.md#what-can-be-passed). A device (services/files.md#devices) answers
  # it; a stream that is one reader's or writer's, such as a standard stream served to a child,
  # fails it.
  clone @3 () -> (stream :UInt32 $Rpc.handle(channel) $Rpc.speaks("Stream"));
}
