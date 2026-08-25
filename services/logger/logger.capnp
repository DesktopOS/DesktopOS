@0x900f11f476c07da1;

using Rpc = import "/base/rpc/desktop.capnp";

# What a program says about itself, and where it is decided how much of that anybody hears.
#
# A log line is not a program's output. See services/output.md for the whole of that distinction;
# the short of it is that a service or a driver talking about what it is doing reaches this, and
# what a program answers with goes to a console instead.

enum Level {
  # The order is the order. A filter keeps everything at or above the level it was set to, so a
  # value added here would have to go in its place rather than at the end.
  trace @0;
  debug @1;
  info @2;
  warning @3;
  error @4;
  fatal @5;
}

interface Logger {
  # Says one line. Already formatted, because the arguments were the caller's and only the caller
  # knows how long they live.
  #
  # One way, which is the whole reason $oneWay exists: a caller whose speed is set by the logger's
  # is worse than a line that went missing, so a full channel drops this rather than blocking. What
  # comes back is whether the message was written and nothing about what was done with it.
  write @0 (level :Level, tag :Text, message :Text) -> () $Rpc.oneWay;

  # What is kept, for a tag or -- with an empty tag -- for everything that has no rule of its own.
  # This is the same decision the configuration file makes, reachable at run time so that turning a
  # driver up does not mean rebooting the machine it is misbehaving on.
  setLevel @1 (tag :Text, level :Level) -> ();

  # What is in force for a tag, which is its own rule or the default. Answered rather than assumed
  # so that a caller can skip building a line nobody will keep.
  levelOf @2 (tag :Text) -> (level :Level);
}
