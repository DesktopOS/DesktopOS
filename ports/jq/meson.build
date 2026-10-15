jq_root = src_root / 'external' / 'jq'
jq_port_tool = files('../../tools/jq-port.py')
if not fs.exists(jq_root / 'vendor/oniguruma/src/regexec.c')
  error('Initialize jq and its regex engine: git submodule update --init --recursive external/jq')
endif

# The source-list generator reads these at configure time. Register both as
# configuration dependencies so an upstream update can add or remove sources.
fs.read(jq_root / 'Makefile.am')
fs.read(jq_root / 'vendor/oniguruma/src/Makefile.am')

jq_upstream_sources = files(
  run_command(
    libc_python,
    jq_port_tool,
    jq_root,
    '--sources',
    check: true,
  ).stdout().strip().split('\n'),
)
jq_generated = custom_target(
  'jq-port-generated',
  input: files('../../external/jq/src/builtin.jq', '../../external/jq/scripts/version', '../../external/jq/src/main.c'),
  depend_files: jq_port_tool,
  output: ['builtin.inc', 'version.h', 'config_opts.inc', 'desktop-main.c'],
  command: [libc_python, jq_port_tool, jq_root, '@OUTPUT@'],
)
jq_flags = [
  # The generated headers, relative to the build directory, as toybox_include_flags in
  # apps/meson.build explains.
  '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()),
  '-I' + meson.current_source_dir(),
  '-I' + jq_root / 'src',
  '-I' + jq_root / 'vendor',
  '-I' + jq_root / 'vendor/oniguruma/src',
  '-D_GNU_SOURCE',
  '-include',
  meson.current_source_dir() / 'config.h',
]
program_sources += {'jq': []}
program_upstream_sources += {'jq': jq_upstream_sources + [jq_generated[3]]}
program_extra_c_flags += {'jq': jq_flags}
# Upstream's depth limits allow recursive operations on 10,000 nested values.
program_stack_sizes += {'jq': 8 * 1024 * 1024}
program_generated_headers += {'jq': [jq_generated[0], jq_generated[1], jq_generated[2]]}
app_programs += ['jq']

# Upstream's interpreter/regex/manual suites run inside the guest, using the same
# executable installed in production. Fixtures belong only to test images.
jq_test_files = []
if testing
  jq_test_files = files(
    run_command(
      libc_python,
      jq_port_tool,
      jq_root,
      '--test-files',
      check: true,
    ).stdout().strip().split('\n'),
  )
endif
