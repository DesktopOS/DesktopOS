# Time zones

The clock is UTC everywhere below the C library. The kernel's real-time clock counts seconds since
the epoch, the battery-backed clock is read as UTC, and the network service sets it over SNTP (see
[the clock](network.md#the-clock)). A time zone only changes how a program shows an instant or reads
one back, so it lives in the C library, which reads the zone's rules from the installed database.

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
| empty, unset or anything else | UTC |

A leading colon is dropped, and a name containing `..` names no file. A daylight name with no
dates, as in `EST5EDT` when no file has that name, takes the United States' rules, as glibc and
mlibc do.

The rules are chosen again whenever `TZ` changes, which every conversion checks, so a program need
not call `tzset()` after `setenv`. `tzname`, `timezone` and `daylight` describe the rules as they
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

**What is checked.** `zone-test` (`meson test 'time zones'`) compares zone.cpp with tzcode's own
`localtime.c`, built from the submodule, reading the same files: every installed zone at a sample
every week and a few hours from 1900 to 2100, `mktime` at every third, and POSIX TZ strings over the
same span. The build machine's C library is not the reference, since macOS's misreads zones whose
rules changed recently. `useTimeZones` in the suite checks the installed data and the C library's
choices on the running system.
