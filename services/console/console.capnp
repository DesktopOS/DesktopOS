@0xf95efe9e5e604009;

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
  read @1 (count :UInt32) -> (data :Data);
}
