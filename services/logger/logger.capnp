@0x900f11f476c07da1;

using Rpc = import "/base/rpc/desktop.capnp";

# What a program says about itself, and where it is decided how much of that anybody hears.
#
# A log line is not a program's output. See services/output.md for the whole of that distinction;
# the short of it is that a service or a driver talking about what it is doing reaches this, and
# what a program answers with goes to a terminal instead.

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

# Who a caller is comes from its connection, as the Loader names the program (Provider.connect),
# never from a message. Lines are written under that name, and the scopes a manifest declares for
# `logger` decide what else a caller may do: `levels` to change levels and `read` to read the
# kernel's log. Refused calls fail with kAccessDenied. See services/output.md.
interface Logger {
  # Logs one line, already formatted, since the arguments belong to the caller and only it knows
  # their lifetimes.
  #
  # The line is written under the caller's program name, the name it was installed under or the
  # path it was started from, and filtered by that program's level. A `tag` naming something else,
  # as a driver names its device, follows it in parentheses. Each line of a message is written as
  # a line of its own under the same name.
  #
  # One-way: a caller slowed to the logger's speed is worse than a dropped line, so a full channel
  # drops this rather than blocking. The result says only whether the message was written.
  write @0 (level :Level, tag :Text, message :Text) -> () $Rpc.oneWay;

  # Sets the level kept for a tag, or with an empty tag, for everything without its own rule. Takes
  # effect at once in every program: see levelOf. Needs `logger:levels`, as clearLevel does.
  setLevel @1 (tag :Text, level :Level) -> ();

  # Removes a tag's own rule, so the default applies to it again. An empty tag, or one with no rule,
  # fails with kNotFound.
  clearLevel @6 (tag :Text) -> ();

  # The default and every tag's own rule, as configured at boot and changed since.
  levels @7 () -> (defaultLevel :Level, rules :List(Rule));

  struct Rule {
    tag @0 :Text;
    level @1 :Level;
  }

  # The level in force for the caller's program, so it can skip formatting lines that will be
  # dropped.
  #
  # Also where to keep reading it: `pages` is a read-only page set, the same one for every caller,
  # whose byte at `slot` holds the level as a Level value and changes when the level does. Programs
  # read their slot before every line, so a change reaches them without a message. Slot 0 always
  # holds trace; a program given it, because the slots ran out, has every line sent and filtered
  # here. See services/output.md.
  levelOf @2 () -> (level :Level, slot :UInt32, pages :UInt32 $Rpc.handle(pageset));

  # Starts keeping the kernel's copy of the debug port at an absolute path, moving an existing file
  # to path + ".previous". The Loader calls this once the system volume is mounted, when keeplog=
  # names a path. Answers after attempting to open it and copy the retained bytes, with 0, or the
  # errno opening failed with (EINVAL for a path that is not absolute). Until a call opens the file,
  # each tries again, as the Loader does once the user volume is unlocked; once one has, later
  # calls change nothing. Only the Loader's own connection may. See services/output.md.
  keep @3 (path :Text) -> (error :Int32);

  # Answers after attempting to store every line written before it on this channel, or at once
  # when the log is not being kept. The lines of one channel are handled in order, so this also
  # covers the caller's own earlier writes. Programs call it through logSync in <base/log.h>.
  sync @4 () -> ();

  # Reads up to 16 KB of the kernel's current log ring. `position` is a byte offset since boot;
  # start is later when older bytes were overwritten. Continue at start + data.size. An empty
  # result means there are no newer bytes yet. This includes kernel diagnostics and direct debug
  # port writes as well as lines accepted by the Logger; it is independent of keeplog=.
  # Only the Logger holds the read-log right, so clients read through this method, given
  # `logger:read`.
  #
  # With `previous`, reads what the last boot kept instead, which a warm reset leaves for the next
  # boot on a PC, from position 0 to its end, after which the result is empty. Fails with kNotFound
  # when there is none. See kernel/boot.md#the-kept-log.
  read @5 (position :UInt64, previous :Bool) -> (start :UInt64, data :Data);

  # Takes up to 48 KB of what the kernel's trace buffers hold, as whole lines in the form
  # traceFlushKernel writes to the log, and removes it from them. `first` first records the name of
  # every live process and named thread, and the objects each process has placed, which a sample is
  # read by. An empty result means nothing is left, once recording has stopped; while it goes on, a
  # result well under 48 KB means the read took all the buffers held when it began. Given `logger:read`, as the log is, since the
  # same lines reach it through traceFlushKernel. What `sample` uses; see
  # library/trace.md#sampling-a-running-system.
  readTrace @8 (first :Bool) -> (data :Data);
}
