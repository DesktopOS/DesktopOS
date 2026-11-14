# The packet layouts Sapphire reads and writes, generated from Pigweed's Emboss definitions by
# tools/emboss.py. In a directory of their own named pw_bluetooth, since that is where Sapphire
# includes them from.
sapphire_emboss_root = pigweed_root / 'pw_bluetooth' / 'public'
sapphire_emboss_definitions = []
foreach name : [
  'hci_common',
  'hci_commands',
  'hci_events',
  'hci_data',
  'hci_android',
  'hci_test',
  'l2cap_frames',
  'att',
]
  sapphire_emboss_definitions += sapphire_emboss_root / 'pw_bluetooth' / name + '.emb'
endforeach

sapphire_emboss_headers = []
foreach definition : sapphire_emboss_definitions
  name = fs.name(definition)
  sapphire_emboss_headers += custom_target(
    name + '.h',
    input: definition,
    output: name + '.h',
    depend_files: sapphire_emboss_definitions,
    command: [
      emboss_tool,
      '--clang-format',
      toolchain_bin / 'clang-format',
      '--',
      '-I',
      sapphire_emboss_root,
      '--output-path',
      '@OUTDIR@',
      '--output-file',
      '@PLAINNAME@.h',
      'pw_bluetooth' / name,
    ],
  )
endforeach
