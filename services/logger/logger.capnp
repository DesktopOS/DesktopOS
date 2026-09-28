@0x900f11f476c07da1;

using Rpc = import "/base/rpc/desktop.capnp";

# What a program says about itself, and where it is decided how much of that anybody hears.
#
# A log line is not a program's output. See services/output.md for the whole of that distinction;
# the short of it is that a service or a driver talking about what it is doing reaches this, and
# what a program answers with goes to a console instead.

enum Level {
  # The order matters: a filter keeps everything at or above its level, so a new value must be
  # inserted in order rather than appended.
  trace @0;
  debug @1;
  info @2;
  warning @3;
  error @4;
  fatal @5;
}

interface Logger {
  # Logs one line, already formatted, since the arguments belong to the caller and only it knows
  # their lifetimes.
  #
  # One-way: a caller slowed to the logger's speed is worse than a dropped line, so a full channel
  # drops this rather than blocking. The result says only whether the message was written.
  write @0 (level :Level, tag :Text, message :Text) -> () $Rpc.oneWay;

  # Sets the level kept for a tag, or with an empty tag, for everything without its own rule. The
  # same setting as the configuration file, adjustable at run time so turning up a misbehaving
  # driver's logging needs no reboot.
  setLevel @1 (tag :Text, level :Level) -> ();

  # The level in force for a tag: its own rule or the default. Queried rather than assumed so
  # callers can skip formatting lines that will be dropped.
  levelOf @2 (tag :Text) -> (level :Level);

  # Starts keeping the kernel's copy of the debug port in Logs/System.log on the home volume, moving
  # the previous kept boot's file to Logs/Previous.log. The Loader calls this once the system volume
  # is mounted, and only when the boot command line says keeplog=1. Answers once the file is chosen
  # and holds everything so far. See services/output.md.
  keep @3 () -> ();

  # Answers once every line written before it on this channel is stored in the kept log, or at once
  # when the log is not being kept. The lines of one channel are handled in order, so this also
  # covers the caller's own earlier writes. Programs call it through logSync in <base/log.h>.
  sync @4 () -> ();

  # Reads up to 16 KiB of the kernel's current log ring. `position` is a byte offset since boot;
  # start is later when older bytes were overwritten. Continue at start + data.size. An empty
  # result means there are no newer bytes yet. This includes kernel diagnostics and direct debug
  # port writes as well as lines accepted by the Logger; it is independent of keeplog=1.
  # Only the Logger holds the read-log right, so clients read through this method.
  read @5 (position :UInt64) -> (start :UInt64, data :Data);
}
