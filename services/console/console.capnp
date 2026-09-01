@0xf95efe9e5e604009;

using Rpc = import "/base/rpc/desktop.capnp";

# A stream of bytes somebody is writing to.
#
# This is the interface services/files.md reserved for the things that are not files: *"A terminal, a
# pipe and a socket are not files and are not mappable. When they exist they get a Stream interface,
# and a Directory will hand out either."* This is the first of them.
#
# The channel a caller gets from opening "console" speaks this directly. There is no interface above
# it handing one out, because a channel is already one per caller and a caller is already an
# identity -- a second object to ask for the first would be a second name for what the caller is
# holding.
#
# So a descriptor is a Stream, and redirecting one is a matter of which Stream a process was given.

interface Stream {
  # Writes bytes. A short write is an ordinary answer and the caller sends the rest, which is what
  # write(2) has always meant.
  #
  # Not one way, unlike a log line. A program's output is the answer somebody asked for, and a
  # caller that carried on without knowing whether it was written would be a caller whose output can
  # silently go missing -- which is the trade a log makes deliberately and a program's output must
  # not.
  write @0 (data :Data) -> (written :UInt32);

  # Reads up to count bytes. An empty result is end of stream; a stream with nothing available yet
  # keeps the call pending rather than answering with an empty result.
  # A terminal may answer with an event instead of bytes. This is not asynchronous delivery: the
  # read was already waiting on the terminal, and the event is its answer. Non-terminal streams
  # always leave this as none.
  read @1 (count :UInt32) -> (data :Data, event :ReadEvent);

  # What kind of stream this is, and how it is reading if it is a terminal.
  #
  # Asking what a descriptor is has to be a question a caller can put to the thing it is holding, so
  # these are methods on Stream rather than a second interface somebody would have to be handed. A
  # stream that is not a terminal -- a pipe, a captured stream in a test -- answers false and refuses
  # to be set, which is what ENOTTY has always meant.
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

# What the line discipline is doing, for the streams that have one. See services/terminal.md.
#
# Four fields because four is what is implemented. The first two are the ones a line editor changes;
# the other two are carried so that a caller's read, edit and write of the mode round-trips -- a
# program restores the mode it found, and a field dropped here is a field it cannot put back.
struct TerminalMode {
  # Whether the console buffers and edits a line before a reader sees it. False is a key at a time.
  canonical @0 :Bool;

  # Whether the console echoes what is typed. A line editor draws its own line and turns this off.
  echo @1 :Bool;

  # Whether a key would raise a signal. Carried and ignored: nothing delivers a signal yet.
  signals @2 :Bool;

  # How many bytes a read waits for, which is termios' VMIN.
  minimum @3 :UInt8;
}
