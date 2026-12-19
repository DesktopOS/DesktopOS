# Time zones

The clock is UTC everywhere below the C library. The kernel's real-time clock counts seconds since
the epoch, the battery-backed clock is read as UTC, and the network service sets it over SNTP (see
[the clock](network.md#the-clock)). A time zone only changes how a program shows an instant or reads
one back, so it lives in the C library, which reads the zone's rules from the installed database.
The system's zone is a setting, which the Time service publishes to every program.

## The database

The [IANA time zone database](https://www.iana.org/time-zones) is the `external/tz` submodule.
The build compiles it with its own `zic` into a TZif file per zone (RFC 8536), installed under
`/Desktop/Data/Zoneinfo`: `America/New_York`, `Europe/London`, `UTC` and the rest, the
backward-compatible names as copies, and the tables describing the zones. Updating the rules is
updating the submodule, so they change with the system. [ports/tz](../ports/tz/README.md) describes
the build.

## Local time in the C library

[time.cpp](../library/base/mlibc/time.cpp) replaces mlibc's, and takes its rules from
[zone.cpp](../library/base/mlibc/zone.cpp). The zone comes from `TZ`, read as tzcode reads it:

| `TZ` | Local time |
|---|---|
| a zone's name, such as `America/New_York` | that zone's file, under `TZDIR` if it is set and absolute, else `/Desktop/Data/Zoneinfo` |
| an absolute path | that file |
| a POSIX TZ string, such as `EST5EDT,M3.2.0,M11.1.0` | those rules, tried when no file has the name |
| unset | [the system's zone](#the-systems-zone) |
| empty or anything else | UTC |

A leading colon is dropped, and a name containing `..` names no file. A daylight name with no
dates, as in `EST5EDT` when no file has that name, takes the United States' rules, as glibc and
mlibc do.

The rules are chosen again whenever `TZ` or the system's zone changes, which every conversion
checks, so a program need not call `tzset()` after `setenv`, and follows a change of the setting
without restarting. `tzname`, `timezone` and `daylight` describe the rules as they
now stand: a file's footer when it has one, so `daylight` is zero for a zone that has abolished
daylight saving time even if it once had it.

**Conversions.**

- `localtime` reads a file's 64-bit transitions and, after the last of them, the POSIX TZ string
  its footer holds, so any year to the end of `time_t` is right as far as the rules say. Before
  the first transition, the file's first type applies, as RFC 8536 says.
- `mktime` carries out-of-range fields into the next, as POSIX requires, then finds the instant
  whose local reading the fields name. A reading that happens twice, as clocks go back, is the
  earlier unless `tm_isdst` asks for the other; tzcode takes the later, and GNU `date`, Python's
  `fold=0` and JavaScript the earlier. A reading in a gap, as clocks go forward, is taken in the
  time before the gap, so 02:30 becomes 03:30, unless `tm_isdst` names the other. A `tm_isdst`
  that contradicts the reading, such as noon in July with `tm_isdst` 0, moves it by the
  difference, as glibc and musl do.
- `tm_zone` points at an abbreviation kept for the life of the process, so it stays valid however
  often the rules change.
- `timegm` and `gmtime` ignore the zone, and `timelocal` is `mktime`.

## The system's zone

`zone` in the `system.time` settings names the system's zone, `UTC` by default. The same domain
holds the [clock's](network.md#the-clock) `synchronize` and `servers`, so the Settings window shows
them together as Date and Time. How times are written is set by the
[region settings](../library/locale.md).

The zone's `x-ui-control: "zone"` annotation makes the window show it as two drop-downs, a region
and one of its places, listing the zones `zone1970.tab` names (see
[Settings](../apps/settings/README.md)); `Settings set system.time.zone Europe/Paris` sets any
installed zone from the command line. Linux has [the same zone](vms.md#the-time-zone).

The Time service ([time.cpp](time/time.cpp)) reads the setting, follows it with a
`settings::Watcher`, and publishes the zone's TZif file in one read-only page that every program
maps: `PublishedRegion` in [base/region.h](../user-include/base/region.h), holding the zone's name,
the file, the system's locale, host name and user name, and a sequence count that is odd while the
service rewrites the page. The locale is the [region settings'](../library/locale.md#the-systems-locale),
which the service follows too, under the name the C library gives it, such as `de_DE.UTF-8@h23`, the
host name is the [network settings'](network.md#the-host-name), which it follows as well, and the
[user name](storage.md#the-user-name) is the one the user volume's label makes, which it follows
through `Vfs.userLabel`. A
setting that names no installed zone publishes UTC and logs a warning. The service starts on demand, the first time a
program asks for local time with `TZ` unset or calls `setlocale(category, "")` with `LANG` unset.

The C library asks for the page through `FileOperations.systemRegion`, which
[region.cpp](../library/base-cpp/region.cpp) in libbase-cpp answers with `Time.region`
([time.capnp](time/time.capnp)) once per program, keeping the mapping until the program ends. After
that, each conversion reads the page's count, and copies and parses the zone again only when the
count has moved and is even, so a change reaches every program without a message. While the page
cannot be had, as in a program with no libbase-cpp or before the service can start, local time is
UTC, and the C library asks again at most once a minute. `time` is in the Loader's
[baseline](../library/loader.md#declared-use), since the C library opens it on any program's behalf.

Ported programs that look for the system's zone in the file system instead find it at
`/etc/localtime`, a link to the zone's file that PosixFs makes from the same page, and
`/etc/timezone`; see [settings files](files.md#settings-files).

Asking is a call that starts the service, so a program the Time service needs in order to start --
the Loader, Vfs and the file systems serving `/Desktop` -- must not ask for local time with `TZ`
unset, for the system's locale with `LANG` unset, for the host name with `gethostname()` or
`uname()`, or for the user name with `getpwuid()`, `getlogin()` or the rest of the user database:
it would wait on a service waiting on it. None does; `timegm` and `gmtime`, which the file systems
use for their timestamps, do not ask, and none calls `setlocale`, `gethostname`, `uname` or the
user database. Nor does the Time service itself.

## Python and C++

- **Python.** `zoneinfo` reads the TZif files under `/Desktop/Data/Zoneinfo`, which the
  `TZPATH` in the port's generated sysconfig data names (see
  [ports/python](../ports/python/README.md#configuration-and-standard-library)). The `time`
  module and naive `datetime` conversions use the C library's local time, so they follow `TZ`
  and the system's zone.
- **C++.** libc++'s `std::chrono::locate_zone`, `zoned_time` and the rest read the database's
  text form, `tzdata.zi` with `leap-seconds.list`, which the build makes with tz's own awk
  scripts and installs beside the TZif files. `current_zone()` takes `TZ` when it names a zone
  in the database, and otherwise the name the Time service publishes, read from the same page as
  the C library, or UTC while that cannot be had; a POSIX TZ string names no zone to libc++, so
  it falls through to the system's. libc++ builds this from an overlaid `tzdb.cpp`
  (`overlay_libcxx_tzdb` in [mlibc-overlay.py](../tools/mlibc-overlay.py)). Upstream still calls
  the interface experimental, so a program compiles with `-fexperimental-library`, or defines
  `_LIBCPP_ENABLE_EXPERIMENTAL` before including libc++, to see it. Each program parses
  `tzdata.zi` the first time it asks for a zone.

**What is checked.** `zone-test` (`meson test 'time zones'`) compares zone.cpp with tzcode's own
`localtime.c`, built from the submodule, reading the same files: every installed zone at a sample
every week and a few hours from 1900 to 2100, `mktime` at every third, and POSIX TZ strings over the
same span. The build machine's C library is not the reference, since macOS's misreads zones whose
rules changed recently. `useTimeZones` in the suite checks the installed data and the C library's
choices on the running system, that a running program follows `system.time.zone` as it changes,
and libc++'s zones and current zone; `usePython` checks `zoneinfo` and the `time` module's zone.
