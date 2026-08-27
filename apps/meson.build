#############################################################
#   Desktop Applications
#
#   An application is a program somebody started by name. Nothing declares it
#   and nothing routes callers to it: it runs, and when it is finished it ends.
#
#   Declarations only. The Programs section of the top-level meson.build
#   compiles and links what is named here.
#############################################################

zsh_source_root = src_root / 'external' / 'zsh'
zsh_port_root = src_root / 'ports' / 'zsh'
zsh_core_names = [
  'builtin',
  'compat',
  'cond',
  'context',
  'glob',
  'hist',
  'init',
  'input',
  'jobs',
  'lex',
  'linklist',
  'loop',
  'math',
  'mem',
  'module',
  'options',
  'params',
  'parse',
  'pattern',
  'prompt',
  'signals',
  'sort',
  'string',
  'subst',
  'text',
  'utils',
  'openssh_bsd_setres_id',
  'main',
]

zsh_upstream_sources = []
foreach source : zsh_core_names
  zsh_upstream_sources += files(zsh_source_root / 'Src' / (source + '.c'))
endforeach

zsh_epro_names = [
  'builtin',
  'compat',
  'cond',
  'context',
  'exec',
  'glob',
  'hashtable',
  'hashnameddir',
  'hist',
  'init',
  'input',
  'jobs',
  'lex',
  'linklist',
  'loop',
  'math',
  'mem',
  'module',
  'options',
  'params',
  'parse',
  'pattern',
  'prompt',
  'signals',
  'signames',
  'sort',
  'string',
  'subst',
  'text',
  'utils',
  'openssh_bsd_setres_id',
  'main',
]
zsh_generated_outputs = ['desktop-exec.c', 'desktop-hashtable.c', 'desktop-hashnameddir.c']
foreach source : zsh_epro_names
  zsh_generated_outputs += source + '.epro'
endforeach
foreach source : zsh_epro_names
  zsh_generated_outputs += source + '.pro'
endforeach
zsh_generated_dependency_index = zsh_generated_outputs.length() + 1
zsh_generated_outputs += [
  'zsh.mdh',
  'sigcount.h',
  'version.h',
  'patchlevel.h',
  'zshpaths.h',
  'zshxmods.h',
  'zshcurses.h',
  'zshterm.h',
  'bltinmods.list',
]

zsh_generated = custom_target(
  'zsh-port-generated',
  input: files(
    zsh_source_root / 'Src' / 'makepro.awk',
    zsh_source_root / 'Src' / 'exec.c',
    zsh_source_root / 'Src' / 'hashtable.c',
    zsh_source_root / 'Src' / 'hashnameddir.c',
    zsh_port_root / 'signames.c',
    src_root / 'tools' / 'zsh-port.py',
  ) + zsh_upstream_sources,
  output: zsh_generated_outputs,
  command: [
    find_program('python3'),
    src_root / 'tools' / 'zsh-port.py',
    zsh_source_root,
    zsh_port_root,
    '@OUTPUT@',
  ],
)

zsh_sources = zsh_upstream_sources + [
  zsh_generated[0],
  zsh_generated[1],
  zsh_generated[2],
  files(zsh_port_root / 'signames.c'),
  files(zsh_port_root / 'termcap.c'),
  files(zsh_port_root / 'launcher.cpp'),
] + base_files_source + base_log_source

program_sources += {
  'Test': files('test/test.cpp') + console_input_source + boot_archive_source + device_table_source + base_files_source + base_log_source,
  # The descriptor table and the log client, for the reason Test has them: an app's
  # output is a program's answer and belongs on the console, and a program with no
  # descriptor table has no console to reach. Without them Hello's three lines are
  # the last thing left printing into the log.
  'Hello': files('hello/hello.cpp') + base_files_source + base_log_source,
  # A deterministic stdin fixture: Test starts it with input and output streams of its own, so this
  # exercises libc's read path without waiting for somebody at the keyboard.
  'Echo': files('echo/echo.cpp') + base_files_source + base_log_source,
  'zsh': zsh_sources,
}

# Both sides of an interface name it: the test service answers testservice, the
# Loader answers loader and service_registry, the Device Manager answers device,
# and Test calls all of them.
program_schemas += {
  'Hello': ['service_registry', 'vfs', 'filesystem', 'console', 'logger'],
  'Echo': ['service_registry', 'vfs', 'filesystem', 'console', 'logger'],
  'Test': [
    'testservice',
    'loader',
    'service_registry',
    'device',
    'entropy',
    'block',
    'volume',
    'filesystem',
    'vfs',
    'logger',
    'display',
    'console',
    'keyboard',
  ],
  'zsh': ['loader', 'service_registry', 'vfs', 'filesystem', 'console', 'logger'],
}

zsh_include_flags = [
  '-I' + meson.current_build_dir(),
  '-I' + zsh_port_root,
  '-I' + zsh_source_root / 'Src',
]
program_extra_c_flags += {
  'zsh': zsh_include_flags + [
    '-DHAVE_CONFIG_H',
    '-DDESKTOPOS_NATIVE_SPAWN',
    '-include',
    zsh_port_root / 'desktop.h',
    '-Wno-error=deprecated-non-prototype',
  ],
}
program_extra_flags += {'zsh': zsh_include_flags}
program_generated_headers += {'zsh': [zsh_generated[zsh_generated_dependency_index]]}

app_programs += ['Test', 'Hello', 'Echo', 'zsh']
