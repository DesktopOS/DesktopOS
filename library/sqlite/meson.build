# libsqlite3.so from the archive ports/sqlite compiled. Upstream marks its API SQLITE_API, which
# keeps default visibility; everything else is hidden.
sqlite_shared_library = custom_target(
  'libsqlite3.so',
  output: ['libsqlite3.so', 'libsqlite3.so.dbg'],
  input: [sqlite_library, base_shared_library[0], compiler_rt_library],
  build_by_default: true,
  command: [
    link_tool,
    '--ld',
    cross_tools['ld'],
    '--objcopy',
    cross_tools['objcopy'],
    '--output',
    '@OUTPUT0@',
    '--debug-output',
    '@OUTPUT1@',
    '--style',
    'shared',
    '--',
    '-shared',
    '-soname',
    'libsqlite3.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    '@INPUT1@',
    '@INPUT2@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)

user_libraries += {'sqlite3': sqlite_shared_library[0]}
user_library_schemas += {'sqlite3': []}
