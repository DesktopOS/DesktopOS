@0xf95efe9e5e604009;

using Rpc = import "/base/rpc/desktop.capnp";

# Byte-stream interface used by Terminal and redirected input/output.
# Opening Terminal returns a Stream channel for that client.

interface Stream {
  # A message, either way, fits the kernel's 64 KiB channel message limit, so the C library writes
  # and asks for at most 32 KiB at a time (kStreamChunk in library/base-cpp/files.cpp).

  # Writes bytes and reports the count. Retry after a short write.
  write @0 (data :Data) -> (written :UInt32);

  # Reads up to count bytes, waiting if none are available. Empty data with no event
  # means end of stream. Terminals may return a synchronous read event instead.
  read @1 (count :UInt32) -> (data :Data, event :ReadEvent);

  # Reports terminal status and mode. Non-terminal streams return false and reject
  # setMode, allowing callers to report ENOTTY.
  mode @2 () -> (terminal :Bool, mode :TerminalMode);

  # Sets the mode. It belongs to the terminal, not this stream: there is one keyboard and one
  # screen, so turning canonical mode off affects every caller, as with a traditional tty. It
  # reverts to the canonical default when the caller that set it closes.
  setMode @3 (mode :TerminalMode) -> (accepted :Bool);

  # The terminal size in characters. 0x0 for a stream that is not a terminal.
  windowSize @4 () -> (columns :UInt16, rows :UInt16);

  # An event end reporting whether a read or write can complete without waiting, with the bits in
  # user-include/base/readiness.h, which the service keeps current for as long as the end exists.
  # End of stream is readable, since a read returning zero completes immediately. The service
  # changes the bits before answering a call that changed them. No event means a stream that is
  # always ready, such as one over a file.
  readinessEvent @5 () -> (event :UInt32 $Rpc.handle(event));

  # Installs the user-space controller for the external command or pipeline currently in front of
  # this terminal. Ctrl-C is sent over that channel instead of becoming a read event. The claim is
  # tied to this Stream connection and disappears with it.
  claimForeground @6 (controller :UInt32 $Rpc.handle(channel)) -> (accepted :Bool);
  releaseForeground @7 () -> (accepted :Bool);
}

# What a shell exposes while external processes own its terminal. The event is answered promptly:
# stopping and then observing those processes remains the shell's work on its existing port loop.
interface TerminalForeground {
  interrupt @0 ();
}

enum ReadEvent {
  none          @0;
  windowChanged @1;
  interrupt     @2;
}

# Terminal line-discipline settings. See services/terminal.md.
struct TerminalMode {
  # Whether the terminal edits a line before a reader sees it. False delivers a key at a time.
  canonical @0 :Bool;

  # Whether the terminal echoes typed input. Line editors draw their own line and turn this off.
  echo @1 :Bool;

  # Enables Ctrl-C interrupt handling through the foreground controller or a read event.
  signals @2 :Bool;

  # Retained VMIN value; the line discipline does not enforce it.
  minimum @3 :UInt8;
}
