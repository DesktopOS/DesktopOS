@0xbdbd75bd9abcf5b8;

using Rpc = import "/base/rpc/desktop.capnp";

# The system's time zone and locale. See services/time.md.
interface Time {
  # The zone the system.time settings name and the locale the system.region settings name, and the
  # read-only page they are published in, laid out as <base/region.h> describes. The page is the
  # same for every caller and the service rewrites it when the settings change, so a caller asks
  # once and reads the page from then on. `zone` is the zone as published, which is UTC when the
  # setting names no installed zone; `locale` is the C library's name for the locale.
  region @0 () -> (zone :Text, locale :Text, pages :UInt32 $Rpc.handle(pageset));
}
