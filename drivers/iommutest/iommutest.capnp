@0xfbf8e0d112188995;

# What drivers/iommutest found when it made QEMU's iommu-testdev write through the IOMMU in front of
# it. Served on the name iommutest by the IommuTest driver, which exists only in test builds and is
# given a device only when tools/run.py adds one with --iommu. See kernel/iommu-proposal.md.

interface IommuTest {
  # Runs every check and returns what failed, empty when everything passed. `translated` is whether
  # an IOMMU translates the device; a write to the device's own memory is checked either way, and
  # what translation blocks only when it is translated.
  check @0 () -> (translated :Bool, failures :List(Text));
}
