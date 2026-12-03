# The IANA time zone database, compiled on the build machine by its own zic into the tree installed
# at /Desktop/Data/Zoneinfo. See README.md.
tz_root = src_root / 'external' / 'tz'
if not fs.exists(tz_root / 'zic.c')
  error('Initialize the time zone database: git submodule update --init --depth 1 external/tz')
endif

# Upstream code for the build machine, so none of this tree's warning flags. It includes tzdir.h and
# version.h, which the Makefile generates; the copies here hold what it would write, less the
# release, which only --version prints.
tz_zic = executable(
  'zic',
  tz_root / 'zic.c',
  native: true,
  include_directories: include_directories('.'),
  c_args: ['-w'],
)

tz_zoneinfo_directory = meson.current_build_dir() / 'zoneinfo'
tz_zoneinfo = custom_target(
  'zoneinfo',
  output: 'zoneinfo.stamp',
  input: files(
    tz_root / 'NEWS',
    tz_root / 'africa',
    tz_root / 'antarctica',
    tz_root / 'asia',
    tz_root / 'australasia',
    tz_root / 'europe',
    tz_root / 'northamerica',
    tz_root / 'southamerica',
    tz_root / 'etcetera',
    tz_root / 'factory',
    tz_root / 'backward',
    tz_root / 'zone1970.tab',
    tz_root / 'zonenow.tab',
    tz_root / 'iso3166.tab',
    tz_root / 'leap-seconds.list',
    tz_root / 'ziguard.awk',
    tz_root / 'zishrink.awk',
  ),
  depend_files: files('../../tools/zoneinfo.py'),
  command: [
    find_program(src_root / 'tools' / 'zoneinfo.py'),
    tz_zic,
    tz_root,
    tz_zoneinfo_directory,
    '@OUTPUT@',
  ],
)

# tzcode's own localtime.c, the reference library/base/mlibc/zone_test.cpp checks the C library's
# zone rules against. -Dtime_tz names its functions tz_*, so they leave the build machine's C library
# alone, and TZDIR names no directory, so a POSIX TZ string is never taken for a file there.
tz_reference = static_library(
  'tz-reference',
  tz_root / 'localtime.c',
  native: true,
  include_directories: include_directories('.'),
  c_args: ['-w', '-Dtime_tz=int64_t', '-DNETBSD_INSPIRED=1', '-DTZDIR="/nonexistent"'],
)
