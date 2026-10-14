@0xbdbd75bd9abcf5b8;

using Rpc = import "/base/rpc/desktop.capnp";

# The system's time zone. See services/time.md.
interface Time {
  # The zone the system.time settings name, and the read-only page it is published in, laid out as
  # <base/zone.h> describes. The page is the same for every caller and the service rewrites it when
  # the setting changes, so a caller asks once and reads the page from then on. `name` is the zone
  # as published, which is UTC when the setting names no installed zone.
  zone @0 () -> (name :Text, pages :UInt32 $Rpc.handle(pageset));
}
