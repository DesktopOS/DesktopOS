@0xfbf8e0d112188995;

# What drivers/iommutest found when it made QEMU's iommu-testdev write through the IOMMU in front of
# it. Served on the name iommutest by the IommuTest driver, which exists only in test builds and is
# given a device only when tools/run.py adds one with --iommu. See kernel/iommu-proposal.md.

interface IommuTest {
  # Runs every check and returns what failed, empty when everything passed. `translated` is whether
  # an IOMMU translates the device; a write to the device's own memory is checked either way, and
  # what translation blocks only when it is translated.
  check @0 () -> (translated :Bool, failures :List(Text));

  # Leaves the device as a driver that fails might, with work in memory allocated for it, for `end`
  # to end the driver then: a page is allocated for the device and the device given its address.
  # Returns the page's device address. With `pending` the device is also armed to write there, and
  # the next driver, finding it so, takes it as it is and says bind did not reset it; otherwise the
  # next driver resets it and says so. kNotFound if no device is bound.
  abandon @1 (pending :Bool) -> (address :UInt64);

  # Has the device write at `address`, and says whether the write was refused and whether a fault
  # was counted against the device within a second. kNotFound if no device is bound.
  write @2 (address :UInt64) -> (refused :Bool, faulted :Bool);

  # Ends the driver's process at once, with code zero and without replying, so the Device Manager
  # sees its driver end and offers the device again.
  end @3 () -> ();
}
