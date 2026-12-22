@0xbf165a69292b2441;

# The suite's control over drivers/testbus, a bus with no hardware, for checking what the Device
# Manager does when a bus's driver ends before saying it has published everything. Served on the name
# testbus by the TestBus driver, which exists only in test builds and is given a device only where the
# boot command line names software=testbus. See drivers/README.md#when-a-driver-ends.

interface TestBus {
  # Whether this process took the software:testbus device.
  bound @0 () -> (bound :Bool);

  # Publishes a bus on the test device, which this driver takes and never says it has published
  # everything on, so the Device Manager's binding pass waits for it. Returns once the bind has been
  # answered. With `end`, the driver ends as soon as it has answered the bind, without replying here.
  # kNotFound if the test device is not bound.
  publish @1 (end :Bool) -> ();

  # Ends the driver's process at once, without replying.
  end @2 () -> ();
}
