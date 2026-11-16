# Text shaping; see ports/harfbuzz/README.md.
harfbuzz_shared_library = custom_target(
  'libharfbuzz.so',
  output: ['libharfbuzz.so', 'libharfbuzz.so.dbg'],
  input: [harfbuzz_library, cxx_shared_library[0], base_shared_library[0]],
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
    'libharfbuzz.so',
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

user_libraries += {'harfbuzz': harfbuzz_shared_library[0]}
user_library_schemas += {'harfbuzz': []}

# Font subsetting, over libharfbuzz.so; see ports/harfbuzz/README.md.
harfbuzz_subset_shared_library = custom_target(
  'libharfbuzz-subset.so',
  output: ['libharfbuzz-subset.so', 'libharfbuzz-subset.so.dbg'],
  input: [harfbuzz_subset_library, harfbuzz_shared_library[0], cxx_shared_library[0], base_shared_library[0]],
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
    'libharfbuzz-subset.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    '@INPUT1@',
    '@INPUT2@',
    '@INPUT3@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)

user_libraries += {'harfbuzz-subset': harfbuzz_subset_shared_library[0]}
user_library_schemas += {'harfbuzz-subset': []}
