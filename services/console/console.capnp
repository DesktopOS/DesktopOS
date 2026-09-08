@0xf95efe9e5e604009;

using Rpc = import "/base/rpc/desktop.capnp";

# Byte-stream interface used by Console and redirected input/output.
# Opening Console returns a Stream channel for that client.

interface Stream {
  # Writes bytes and reports the count. Retry after a short write.
  write @0 (data :Data) -> (written :UInt32);

  # Reads up to count bytes, waiting if none are available. Empty data with no event
  # means end of stream. Terminals may return a synchronous read event instead.
  read @1 (count :UInt32) -> (data :Data, event :ReadEvent);

  # Reports terminal status and mode. Non-terminal streams return false and reject
  # setMode, allowing callers to report ENOTTY.
  mode @2 () -> (terminal :Bool, mode :TerminalMode);

  # Sets it. The mode belongs to the terminal and not to this stream: there is one keyboard and one
  # screen, so a caller that turns canonical mode off turns it off for every caller, which is what a
  # tty has always done. It goes back to the canonical default when the caller that set it closes.
  setMode @3 (mode :TerminalMode) -> (accepted :Bool);

  # How big the terminal is, in characters. Zero by zero for a stream that is not one.
  windowSize @4 () -> (columns :UInt16, rows :UInt16);

  # Whether a read or write can complete without waiting. This is deliberately a level rather
  # than a subscription: poll() asks, waits for its own deadline when neither is ready, and asks
  # again. End of stream is readable, because a read that returns zero completes immediately.
  readiness @5 () -> (readable :Bool, writable :Bool);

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
  # Whether the console buffers and edits a line before a reader sees it. False is a key at a time.
  canonical @0 :Bool;

  # Whether the console echoes what is typed. A line editor draws its own line and turns this off.
  echo @1 :Bool;

  # Enables Ctrl-C interrupt handling through the foreground controller or a read event.
  signals @2 :Bool;

  # Retained VMIN value; the line discipline does not enforce it.
  minimum @3 :UInt8;
}
