@0xafd6734dd590b1fa;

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
