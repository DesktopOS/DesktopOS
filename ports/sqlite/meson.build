# libsqlite3 and the sqlite3 shell from the unmodified submodule. Upstream's own makefile generates
# the amalgamation and the shell's source on the build machine; the options below take the place of
# what its configure would decide. See README.md.
sqlite_root = src_root / 'external' / 'sqlite'
sqlite_port_tool = files('../../tools/sqlite-port.py')
if not fs.exists(sqlite_root / 'main.mk')
  error('Initialize SQLite: git submodule update --init --depth 1 external/sqlite')
endif

sqlite_version = run_command(libc_python, sqlite_port_tool, sqlite_root, '--version', check: true).stdout().strip()
fs.read(sqlite_root / 'VERSION')

# A submodule bump changes manifest.uuid, which upstream's makefile also reads, so that is what
# regenerates. Nothing edits the submodule in place, so its other files change only with it.
sqlite_generated = custom_target(
  'sqlite-amalgamation',
  output: ['sqlite3.c', 'sqlite3.h', 'sqlite3ext.h', 'shell.c'],
  depend_files: [sqlite_port_tool, sqlite_root / 'VERSION', sqlite_root / 'manifest.uuid'],
  command: [
    libc_python,
    sqlite_port_tool,
    sqlite_root,
    '--make',
    find_program('make', native: true),
    # The whole command, separated by semicolons, since Meson puts a launcher such as ccache in front
    # of the compiler it found.
    '--host-cc',
    ';'.join(meson.get_compiler('c', native: true).cmd_array()),
    '--work',
    meson.current_build_dir() / 'upstream',
    '@OUTPUT@',
  ],
)

# The generated headers, relative to the build directory, as toybox_include_flags in
# apps/meson.build explains.
sqlite_include = ['-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root())]

# What upstream's configure would find. Each names a function the C library implements rather than
# only declares; os_unix.c picks the rest itself.
sqlite_system_flags = [
  '-DHAVE_PREAD=1',
  '-DHAVE_PWRITE=1',
  '-DHAVE_LSTAT=1',
  '-DHAVE_READLINK=1',
  '-DHAVE_LOCALTIME_R=1',
  '-DHAVE_GMTIME_R=1',
  '-DHAVE_ISNAN=1',
  '-DHAVE_POSIX_FALLOCATE=1',
  '-DHAVE_STDINT_H=1',
  '-DHAVE_INTTYPES_H=1',
]

# Features compiled into the library, which the shell and Python's module find at run time. The
# JSON functions are in by default.
sqlite_feature_flags = [
  '-DSQLITE_THREADSAFE=1',
  '-DSQLITE_ENABLE_FTS4',
  '-DSQLITE_ENABLE_FTS5',
  '-DSQLITE_ENABLE_RTREE',
  '-DSQLITE_ENABLE_MATH_FUNCTIONS',
  '-DSQLITE_ENABLE_COLUMN_METADATA',
  '-DSQLITE_ENABLE_DBSTAT_VTAB',
  # The shell's .recover reads pages through sqlite_dbpage.
  '-DSQLITE_ENABLE_DBPAGE_VTAB',
  '-DSQLITE_ENABLE_BYTECODE_VTAB',
]

sqlite_library = static_library(
  'sqlite3',
  sqlite_generated[0],
  sources: [sqlite_generated[1], sqlite_generated[2]],
  # Hidden but for the API, which upstream marks SQLITE_API.
  c_args: user_flags + user_visibility_flags + user_include + sqlite_include + port_warning_flags + sqlite_system_flags + sqlite_feature_flags + [
    '-DSQLITE_API=__attribute__((visibility("default")))',
  ],
  pic: true,
)

# The public headers, as NAME=PATH, for the SDK.
sqlite_sdk_headers = [
  'sqlite3.h=' + sqlite_generated[1].full_path(),
  'sqlite3ext.h=' + sqlite_generated[2].full_path(),
]

# The shell links the library rather than compiling the amalgamation in, as upstream's shared
# build does. zlib backs its .archive command and the zipfile table.
program_sources += {'sqlite3': []}
program_upstream_sources += {'sqlite3': [sqlite_generated[3]]}
program_extra_c_flags += {
  'sqlite3': sqlite_include + zlib_include + port_warning_flags + sqlite_system_flags + [
    '-DSQLITE_HAVE_ZLIB=1',
  ],
}
program_generated_headers += {'sqlite3': [sqlite_generated[1], sqlite_generated[2]]}
program_libraries += {'sqlite3': ['sqlite3', 'zlib']}
tool_programs += ['sqlite3']
