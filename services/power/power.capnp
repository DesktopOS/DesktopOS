@0xafd6734dd590b1fa;

using Rpc = import "/base/rpc/desktop.capnp";

# Shutdown, restart, suspend, holding the machine or the screen awake, and battery and AC adapter
# status. See services/power.md, PowerStatus below for the status alone, and PowerHold for holding
# alone.
interface Power {
  # Ends every app, flushes every volume, and powers off.
  #
  # Replies only on failure: kNotReady if a different stop (restart vs. shutdown) is already in
  # progress. If the final power action returns, its error is reported; earlier step failures are
  # logged and the sequence continues. See services/power.md.
  #
  # `reason` is logged before anything is ended.
  # `readyToStop` says this caller has finished its writes and may be ended without the app grace
  # wait after the request is accepted. Other apps still get the full grace period.
  shutdown @0 (reason :Text, readyToStop :Bool) -> ();

  # The same sequence, ending in a restart.
  restart @1 (reason :Text, readyToStop :Bool) -> ();

  # Waits for the next power event after `seen`, the count the caller last received, as in
  # Acpi.watch. The returned count lets a slow caller tell that it missed events. Callers should call
  # again immediately and read `status` for the current state; only the latest event is kept.
  # `woken` is about the most recent suspend that slept, whoever asked for it, so a caller told
  # `resumed` learns whether every device came back; all zero before the first.
  watch @2 (seen :UInt64) -> (count :UInt64, event :Event, stage :Stage, woken :Woken);

  # Current battery and AC adapter state, and the stop sequence's progress.
  #
  # `batteries` is empty on a machine without one. `acPresent` is false when the machine cannot report
  # whether it is plugged in, which is different from `acOnline` being false.
  status @3 () -> (batteries :List(Battery), acPresent :Bool, acOnline :Bool, stage :Stage);

  # Suspends the machine to RAM, and replies once it has woken.
  #
  # Flushes every volume, then has the Device Manager suspend every device, the firmware put the
  # machine to sleep, and every device resume. Programs keep running up to the sleep and carry on
  # after it; nothing is ended. Watchers are told `resumed`. See services/power.md.
  #
  # kNotReady while a stop or another suspend is in progress. kNoCall if this machine cannot suspend:
  # it has no ACPI S3, as no aarch64 board does, or a device's driver cannot bring it back. `force`
  # suspends anyway in the second case, leaving that device as it is; it is for testing the rest on
  # a machine whose drivers are not all ready, and the device may not work after waking. Otherwise
  # the error from the step that failed, with the machine still running.
  #
  # Once the machine has woken the call succeeds, even if a device did not come back; `woken`
  # says whether one did not.
  #
  # `reason` is logged before anything is done.
  suspend @4 (reason :Text, force :Bool) -> (woken :Woken);

  # Keeps the machine from sleeping when idle, or the screen from going dark when idle and the
  # machine with it, for as long as the returned event end stays open. Closing it releases the
  # hold, and so does the holder ending, since that closes its handles. See services/power.md,
  # Holding the machine awake.
  #
  # A display hold applies only while the holder shows a window. Neither kind keeps the machine
  # up when the lid closes or a button is pressed, or holds the screen lit while the lid is closed.
  #
  # `reason` says what the holder is doing, such as "playing a video", for the lists of holders:
  # kInvalid if it is empty or longer than 160 bytes, and kIllegalSequence if it is not UTF-8.
  # kNoMemory past 16 holds at once for one program (services/power/holds.h).
  hold @5 (kind :HoldKind, reason :Text) -> (hold :UInt32 $Rpc.handle(event));

  # Every hold, oldest first.
  holders @6 () -> (holders :List(Holder));

  # What a suspend left behind once the machine woke. See DeviceRegistry.suspend.
  struct Woken {
    # Devices `force` left as they were, since their drivers cannot bring them back.
    refused @0 :UInt32;

    # Devices whose drivers failed to bring them back, which the Device Manager logs by name.
    failed @1 :UInt32;
  }

  enum Event {
    none @0;

    # The power or sleep button was pressed. This service suspends the machine for either; see
    # services/power.md.
    powerButton @1;
    sleepButton @2;

    # A battery or the AC adapter changed. Callers re-read `status` to find out which.
    batteryChanged @3;

    # The stop sequence advanced, or failed, or a suspend started or failed. See `stage`.
    stageChanged @4;

    # The machine woke from a suspend. Batteries and the AC adapter may have changed while it slept,
    # so callers re-read `status`.
    resumed @5;

    # A hold was taken or released, or a display hold started or stopped applying. Callers re-read
    # `holders`.
    holdersChanged @6;
  }

  # Stop sequence stages, in order. After `refused`, the stage returns to `idle` once the caller has
  # been told.
  enum Stage {
    idle @0;
    closingWindows @1;
    endingPrograms @2;
    flushing @3;
    preparingDevices @4;
    stopping @5;

    # The machine did not stop.
    refused @6;

    # A suspend is under way, from the request until the machine has woken or failed to sleep;
    # then the stage is `idle` again. Not part of the stop sequence.
    suspending @7;

    # Between closingWindows and endingPrograms: Linux guests are saved.
    savingGuests @8;
  }
}

# The same status and watch, as `power.status`, for programs that only read them: opening `power`
# also lets a program stop or suspend the machine, which this does not. See services/power.md.
interface PowerStatus {
  # As Power.status.
  status @0 () -> (batteries :List(Battery), acPresent :Bool, acOnline :Bool, stage :Power.Stage);

  # As Power.watch.
  watch @1 (seen :UInt64)
        -> (count :UInt64, event :Power.Event, stage :Power.Stage, woken :Power.Woken);

  # As Power.holders.
  holders @2 () -> (holders :List(Holder));
}

# Power.hold alone, as `power.hold`, for programs that keep the machine or the screen awake and
# have no business stopping it, such as the Audio service and applications. See services/power.md.
interface PowerHold {
  # As Power.hold.
  hold @0 (kind :HoldKind, reason :Text) -> (hold :UInt32 $Rpc.handle(event));
}

# What a hold keeps awake.
enum HoldKind {
  # The machine: it does not sleep when idle. The screen may still go dark.
  machine @0;

  # The screen, while the holder shows a window: it does not go dark when idle, and the machine
  # does not sleep.
  display @1;
}

# One hold, as Power.holders lists it.
struct Holder {
  kind @0 :HoldKind;
  reason @1 :Text;

  # The program holding it, as the Loader names it to services (Provider.connect's `application`):
  # the name it was installed under, or the path it was started from.
  application @2 :Text;

  # When it was taken, in microseconds on the monotonic clock, which does not count time asleep.
  since @3 :UInt64;

  # Whether it applies now: always for the machine, and for the display while the holder shows a
  # window.
  inEffect @4 :Bool;
}

# A decoded battery reading. Defined here rather than in the Acpi interface so other firmware can fill
# in the same fields; the Acpi service fills them from `_BIF`, `_BIX` and `_BST`.
struct Battery {
  # ACPI namespace path. Identifies the battery for as long as the machine runs; not a display name.
  path @0 :Text;

  # Whether `_STA` reports a battery installed. An empty bay still has a namespace device; the fields
  # below are meaningless for it.
  installed @1 :Bool;

  # `_BST` state bits as reported. Buggy firmware can set both discharging and charging; this is
  # passed through rather than resolved.
  discharging @2 :Bool;
  charging @3 :Bool;
  critical @4 :Bool;

  # Remaining charge, last full charge capacity, and design capacity, in mWh if `milliwattHours` is
  # set and mAh otherwise. mAh cannot be converted without the voltage. Measure charge against
  # `lastFull`, since an aged battery holds less than its design capacity.
  remaining @5 :UInt32;
  lastFull @6 :UInt32;
  designCapacity @7 :UInt32;
  milliwattHours @8 :Bool;

  # Percent of `lastFull`, or 255 if the firmware reports the last full charge as unknown. Show 255
  # as no reading, not as empty.
  percent @9 :UInt8;

  # Current charge or discharge rate, in the units above per hour, and the time remaining at that
  # rate. Both are zero when the firmware reports the rate as unknown.
  rate @10 :UInt32;
  seconds @11 :UInt32;

  model @12 :Text;
  serial @13 :Text;

  # Present voltage in mV, or zero when the firmware reports it as unknown. Needed to turn mAh figures
  # into energy: mA times mV is µW.
  voltage @14 :UInt32;

  # How many times the battery has been charged and discharged, or zero when the firmware does not
  # say.
  cycles @15 :UInt32;
}
