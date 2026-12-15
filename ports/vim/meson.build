vim_root = src_root / 'external' / 'vim'
vim_port_tool = find_program('../../tools/vim-port.py')
if not fs.exists(vim_root / 'src' / 'vim.h')
  error('The Vim submodule is empty.\n' + 'Populate it with:  git submodule update --init --depth 1 external/vim')
endif

# Read here so that a new version of Vim that adds or removes a source, or a change to the script,
# reconfigures: meson does not track what a run_command reads.
fs.read(vim_root / 'src' / 'Makefile')
fs.read('../../tools/vim-port.py')
vim_source_names = run_command(vim_port_tool, vim_root, '--sources', check: true).stdout().strip().split('\n')

# Every source is compiled from a copy, so that the vim.h each includes is the copy beside it; see
# tools/vim-port.py. The headers come last, and only they are named as headers below.
vim_generated_names = vim_source_names + ['vim.h', 'feature.h']
vim_generated_inputs = []
foreach name : vim_generated_names
  vim_generated_inputs += files(vim_root / 'src' / name)
endforeach
vim_generated = custom_target(
  'vim-port-generated',
  input: vim_generated_inputs,
  depend_files: files('../../tools/vim-port.py'),
  output: vim_generated_names,
  command: [vim_port_tool, vim_root, '@OUTPUT@'],
)
vim_generated_sources = []
foreach index : range(vim_source_names.length())
  vim_generated_sources += vim_generated[index]
endforeach

vim_flags = [
  # The copies, relative to the build directory, as toybox_include_flags in apps/meson.build
  # explains.
  '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()),
  # Before upstream's sources, for xdiff/xdiff.h.
  '-I' + meson.current_source_dir(),
  '-I' + vim_root / 'src',
  '-I' + vim_root / 'src' / 'proto',
  '-DHAVE_CONFIG_H',
  # The C library is configured through feature test macros, as for toybox.
  '-D_XOPEN_SOURCE=700',
  '-D_DEFAULT_SOURCE',
  '-D_BSD_SOURCE',
  # As upstream's makefile has it: Vim reads a byte as different types in places.
  '-fno-strict-aliasing',
  '-Wno-deprecated-declarations',
]
program_sources += {'vim': files('diff.cpp')}
program_upstream_sources += {'vim': vim_generated_sources + files('pathdef.c', 'sha256.c')}
program_extra_c_flags += {'vim': vim_flags}
program_generated_headers += {
  'vim': [vim_generated[vim_source_names.length()], vim_generated[vim_source_names.length() + 1]],
}
# What upstream's pattern matching and nested scripts expect to have.
program_stack_sizes += {'vim': 8 * 1024 * 1024}
tool_programs += ['vim']

# Vim's own files: syntax highlighting, indenting, the manual and so on.
vim_runtime_directory = meson.current_build_dir() / 'runtime'
vim_runtime = custom_target(
  'vim-runtime',
  input: files('../../tools/vim-port.py'),
  depend_files: files(vim_root / 'src' / 'version.h'),
  output: 'runtime.stamp',
  command: [vim_port_tool, vim_root, '--runtime', vim_runtime_directory, '@OUTPUT@'],
  build_by_default: true,
)
