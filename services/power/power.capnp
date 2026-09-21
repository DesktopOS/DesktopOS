@0xafd6734dd590b1fa;

using Rpc = import "/base/rpc/desktop.capnp";

# Stopping the machine, and what it says about its power while it is running. See services/power.md.
#
# The one interface for this. The shell, the `shutdown` command and anything else ask here rather
# than reaching the firmware, the Loader and the file systems themselves -- partly because the order
# those are asked in is the whole of a clean stop, and partly because half of what is underneath
# exists on one architecture and a caller should not have to know which.
interface Power {
  # Ends every program, puts every volume onto its device, and stops the machine.
  #
  # **Answers only when it did not work.** A caller that asked for this and is still running is one
  # whose machine refused, and the error names the step that refused: kNotReady for a stop already
  # under way that is not this one, kNoCall for a machine with no way to stop at all, and
  # kUnexpected for firmware that took the request and left the machine running. A caller that never
  # hears back is one whose machine stopped.
  #
  # `reason` is written to the log before anything is ended, so that the next boot's log says why
  # the last one ended.
  shutdown @0 (reason :Text) -> ();

  # The same sequence, ending in a restart rather than a stop.
  restart @1 (reason :Text) -> ();

  # The next power event after `seen`, which is how many the caller has already been told about.
  #
  # The shape Acpi.watch has and for the same reasons: the count says how many there have been, so a
  # slow caller learns it missed some rather than being told nothing, and the call does not answer
  # until there has been one -- so a caller asks again as soon as it is told.
  #
  # What arrives is that something moved and not what it moved to. A caller reads `status` when it
  # is told, so that a watcher woken late sees what is true when it looks rather than a queue of
  # what used to be.
  watch @2 (seen :UInt64) -> (count :UInt64, event :Event, stage :Stage);

  # What the machine says about its power now, and how far along a stop is.
  #
  # `batteries` is empty on a machine with none, which is the answer and not a failure -- and what a
  # caller draws nothing for. `acPresent` is false on a machine that cannot say whether it is
  # plugged in, which is not the same as one that is unplugged.
  status @3 () -> (batteries :List(Battery), acPresent :Bool, acOnline :Bool, stage :Stage);

  # What moved.
  enum Event {
    none @0;

    # The power button was pressed. Nothing has been ended and nothing will be: what to do about a
    # press is a question for whoever is in front of the machine, and this service does not presume
    # to answer it.
    powerButton @1;
    sleepButton @2;

    # A battery or the AC adapter changed. Which one is not carried, because what a caller does about
    # it is read them all again.
    batteryChanged @3;

    # A stop or a restart began, moved on, or gave up. `stage` says where it is.
    stageChanged @4;
  }

  # How far a stop has got. The order is the order they happen in, and a stop that gave up is back at
  # `idle` once the caller that asked has been told why.
  enum Stage {
    idle @0;
    closingWindows @1;
    endingPrograms @2;
    flushing @3;
    stopping @4;

    # It did not work and the machine is still here.
    refused @5;
  }
}

# What a battery says about itself, decoded once rather than by every caller.
#
# Here rather than beside the firmware that reads it, because a battery is a property of the machine
# and ACPI is one way of learning about one. The Acpi service fills these in from `_BIF`, `_BIX` and
# `_BST`; a board that describes its battery some other way would fill in the same fields. See
# services/power.md.
struct Battery {
  # Where in the ACPI namespace it was found, which is what tells two of them apart. Stable for as
  # long as the machine is running, and not a display name.
  path @0 :Text;

  # Whether `_STA` says it is there. A bay with nothing in it is a battery device that is present in
  # the namespace and absent from the machine, and every figure below is meaningless for one.
  installed @1 :Bool;

  # `_BST`'s state bits, spread out rather than resolved. The specification allows neither, either,
  # and -- on a firmware that is wrong -- both of the first two at once, which is reported as it was
  # read: a service that picked one would be hiding a machine worth knowing about.
  discharging @2 :Bool;
  charging @3 :Bool;
  critical @4 :Bool;

  # What is left, what a full charge holds now, and what one held when the battery was new, in the
  # units the firmware chose. mWh and mAh are not interchangeable and only the firmware knows which
  # it meant, so `milliwattHours` travels with them rather than the figures being converted.
  #
  # `lastFull` is the one to measure against: a battery that has aged holds less than its design
  # capacity and is still full at that.
  remaining @5 :UInt32;
  lastFull @6 :UInt32;
  designCapacity @7 :UInt32;
  milliwattHours @8 :Bool;

  # Whole percent of `lastFull`, or 255 for a battery whose last full charge the firmware reports as
  # unknown -- which firmwares do. **255 must be drawn as no reading rather than as empty**: those
  # are different machines and only one of them is about to stop.
  percent @9 :UInt8;

  # What it is taking or giving now, in the units above per hour, and how long that leaves at this
  # rate. Both are zero for a rate the firmware calls unknown: a time worked out from an unknown
  # rate is a number somebody would believe.
  rate @10 :UInt32;
  seconds @11 :UInt32;

  model @12 :Text;
  serial @13 :Text;
}
