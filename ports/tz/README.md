# Time zone database

The [IANA time zone database](https://www.iana.org/time-zones) is the `external/tz` submodule,
pinned to a release tag (2026f). Initialize it with:

```sh
git submodule update --init --depth 1 external/tz
```

The build compiles `external/tz/zic.c` for the build machine and runs it over the main data form,
as upstream's Makefile does by default: every region, `etcetera`, `factory` and `backward`, without
`backzone`. [tools/zoneinfo.py](../../tools/zoneinfo.py) writes the result, in zic's compact
`-b slim` form, together with `zone1970.tab`, `zonenow.tab`, `iso3166.tab` and a `+VERSION` file
naming the release. It also writes the text form libc++ reads, `tzdata.zi`, by running upstream's
`ziguard.awk` and `zishrink.awk` with the build machine's `awk` as the Makefile would, and copies
`leap-seconds.list` beside it. The system volume installs that tree as `/Desktop/Data/Zoneinfo`.
A zone's backward-compatible names, such as `US/Eastern`, are copies of its file rather than
links.

`tzdir.h` and `version.h` are the headers upstream's Makefile generates for zic. They hold its
default directories, which `-d` overrides, and no release, which zic prints only for `--version`.

The same submodule's `localtime.c`, built with its functions renamed, is the reference the C
library's zone rules are tested against. [services/time.md](../../services/time.md) describes how
the system uses the database.

To move to a new release, check out its tag in `external/tz`, update the release named above, and
run `meson test 'time zones'`.
