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
}
