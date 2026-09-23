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

zsh_zle_names = [
  'zle_bindings',
  'zle_hist',
  'zle_keymap',
  'zle_main',
  'zle_misc',
  'zle_move',
  'zle_params',
  'zle_refresh',
  'zle_thingy',
  'zle_tricky',
  'zle_utils',
  'zle_vi',
  'zle_word',
  'textobjects',
]

# The core completion engine and its classic default-completion frontend. Together these are what
# ZLE's expand-or-complete widget loads the first time TAB is pressed. The programmable compinit
# function library and its additional helper modules remain outside this minimal port.
zsh_complete_names = [
  'complete',
  'compcore',
  'compmatch',
  'compresult',
]
zsh_compctl_names = ['compctl']

zsh_upstream_sources = []
foreach source : zsh_core_names
  zsh_upstream_sources += files(zsh_source_root / 'Src' / (source + '.c'))
endforeach

# The line editor. A module of its own, linked in like zsh/main and loaded by name the first time
# the shell wants a line -- see tools/zsh-port.py for the four lists and the module header that
# upstream's makefiles would have built with sed.
foreach source : zsh_zle_names
  zsh_upstream_sources += files(zsh_source_root / 'Src' / 'Zle' / (source + '.c'))
endforeach
foreach source : zsh_complete_names + zsh_compctl_names
  zsh_upstream_sources += files(zsh_source_root / 'Src' / 'Zle' / (source + '.c'))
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
zsh_generated_outputs = ['desktop-exec.c', 'desktop-init.c', 'desktop-hashtable.c', 'desktop-hashnameddir.c']
foreach source : zsh_epro_names + zsh_zle_names + zsh_complete_names + zsh_compctl_names
  zsh_generated_outputs += source + '.epro'
endforeach
foreach source : zsh_epro_names + zsh_zle_names + zsh_complete_names + zsh_compctl_names
  zsh_generated_outputs += source + '.pro'
endforeach
zsh_generated_dependency_index = zsh_generated_outputs.length() + 1
zsh_generated_outputs += [
  'zsh.mdh',
  'zle.mdh',
  'complete.mdh',
  'compctl.mdh',
  'zle_things.h',
  'zle_widget.h',
  'thingies.list',
  'widgets.list',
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
    zsh_source_root / 'Src' / 'init.c',
    zsh_source_root / 'Src' / 'hashtable.c',
    zsh_source_root / 'Src' / 'hashnameddir.c',
    zsh_source_root / 'Src' / 'Zle' / 'iwidgets.list',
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

# The port: what this tree wrote, held to its warnings. Upstream's own sources go
# below instead, and the four generated .c files go with them -- each is one of
# upstream's with the module hooks makepro.awk would have added, so what is in
# them is upstream's code rather than this tree's.
zsh_sources = [
  files(zsh_port_root / 'signames.c'),
  files(zsh_port_root / 'termcap.c'),
  files(zsh_port_root / 'launcher.cpp'),
]

program_upstream_sources += {
  'zsh': zsh_upstream_sources + [
    zsh_generated[0],
    zsh_generated[1],
    zsh_generated[2],
    zsh_generated[3],
  ],
}

program_sources += {
  # frame.cpp is the Compositor's, compiled here too: the suite asks the compositor for a window
  # and checks it was given the screen less exactly the frame this draws.
  'TestSuite': files(
    'testsuite/testsuite.cpp',
    'testsuite/objects.cpp',
    'testsuite/window.cpp',
    '../services/compositor/scene.cpp',
    '../services/console/screen.cpp',
    'ui-demo/drawing.cpp',
    'ui-demo/drawing_raster.cpp',
  ) + console_input_source + compositor_frame_source + boot_archive_source + device_table_source + usb_hid_report_source,
  'Hello': files('hello/hello.cpp'),
  'zsh': zsh_sources,
}

# TestSuite draws into a window of its own, which is what makes the compositor's
# own work checkable: two clients rather than one. font is not for that: it is
# what compositor_frame_source above draws a caption with.
program_libraries += {'TestSuite': ['window', 'font', 'skia', 'drawing']}

# Both sides of an interface name it: the test service answers testservice, the
# Loader answers loader and service_registry, the Device Manager answers device,
# and TestSuite calls all of them.
program_schemas += {
  'Hello': ['service_registry', 'vfs', 'filesystem', 'console', 'logger'],
  'TestSuite': [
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
    'pointer',
    'window',
    'stats',
    'power',
  ] + (host_machine.cpu_family() == 'x86_64' ? ['acpi'] : []),
  'zsh': ['loader', 'service_registry', 'vfs', 'filesystem', 'console', 'logger'],
}

zsh_include_flags = [
  '-I' + meson.current_build_dir(),
  '-I' + zsh_port_root,
  '-I' + zsh_source_root / 'Src',
  '-I' + zsh_source_root / 'Src' / 'Zle',
]
program_extra_c_flags += {
  'zsh': zsh_include_flags + [
    '-DHAVE_CONFIG_H',
    '-DDESKTOPOS_NATIVE_SPAWN',
    '-include',
    zsh_port_root / 'desktop.h',
  ],
}
program_extra_flags += {'zsh': zsh_include_flags}

# What the run target asks QEMU for, so that the suite can check the display driver reported the
# same thing. Passed in rather than written down here, because a second copy of the resolution is
# what this whole arrangement exists to be rid of. The scale is not among them: it is a setting, so
# the suite reads it from the same place the compositor does.
program_extra_flags += {
  'TestSuite': [
    '-DDESKTOP_DISPLAY_WIDTH=@0@'.format(display_width),
    '-DDESKTOP_DISPLAY_HEIGHT=@0@'.format(display_height),
  ],
}
program_generated_headers += {'zsh': [zsh_generated[zsh_generated_dependency_index]]}

app_programs += ['TestSuite', 'Hello', 'zsh']

#############################################################
#   The statistics utilities
#
#   One program per command, sharing the rendering in text.cpp rather than
#   sharing an argv[0] dispatch: what these have in common is how a figure is
#   printed, not how they are started. Lowercase names, because what the shell
#   resolves is /Desktop/Apps/ps.
#############################################################

stats_text_source = files('stats/text.cpp')
stats_include_flags = ['-I' + meson.current_source_dir() / 'stats']
stats_schemas = ['stats', 'service_registry', 'vfs', 'filesystem', 'console', 'logger']

# Stopping the machine. Not a statistic, so it is declared on its own and shares nothing with the
# group below but the naming rule: lowercase, because what the shell resolves is
# /Desktop/Apps/shutdown.
program_sources += {'shutdown': files('power/shutdown.cpp')}
program_schemas += {'shutdown': ['power', 'service_registry', 'console', 'logger']}
app_programs += ['shutdown']

foreach name : ['ps', 'free', 'uptime', 'sysctl', 'mount', 'lsdev', 'top', 'df']
  program_sources += {name: files('stats' / (name + '.cpp')) + stats_text_source}
  program_schemas += {name: stats_schemas}
  program_extra_flags += {name: stats_include_flags}
  app_programs += [name]
endforeach

# What these decide before they print anything: how a figure is rendered, what
# "used" means, and which name reaches which value. None of it touches a service
# or a system call, so it runs on the build machine the way mount point naming
# does.
stats_text_test = executable(
  'stats-text-test',
  files('stats/text_test.cpp') + stats_text_source,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.project_source_root() / 'common-include',
  ] + stats_include_flags + first_party_warning_flags,
)
test('statistics rendering', stats_text_test)

#############################################################
#   toybox
#
#   A coreutils-equivalent suite, 0BSD licensed, built as the one multicall
#   binary upstream intends: /Desktop/Apps/toybox holding every command and
#   dispatching on its first argument.
#
#   The command set is the ones that only read. See ports/toybox/README.md for
#   what has to land before the rest come back, and tools/toybox-port.py for why
#   the generated headers are made the way they are.
#############################################################

toybox_source_root = src_root / 'external' / 'toybox'
toybox_port_root = src_root / 'ports' / 'toybox'
toybox_port_tool = find_program(src_root / 'tools' / 'toybox-port.py')

if not fs.exists(toybox_source_root / 'toys.h')
  error(
    'The toybox submodule is empty.\n' + 'Populate it with:  git submodule update --init external/toybox',
  )
endif

# Which sources to compile is a question only the resolved configuration answers -- a command that
# is switched off must not be compiled, and several of the ones this port leaves out do not build
# against this C library at all. So the list is asked for at configure time, the way
# external/meson.build asks tools/mlibc-sources.py rather than transcribing a list that would
# drift. The same script produces the headers below, from the same miniconfig, so the two cannot
# disagree about what is in the binary.
toybox_sources_result = run_command(
  toybox_port_tool,
  toybox_source_root,
  toybox_port_root,
  '--sources',
  check: true,
)
toybox_upstream_sources = files(toybox_sources_result.stdout().strip().split('\n'))

# Flat, because meson forbids a path separator in an output name and toys.h reaches these as
# "generated/<name>.h". The script writes a generated/ directory of one-line forwarders beside
# them, which is what the include path below finds.
toybox_generated_outputs = [
  'toybox-config.h',
  'toybox-newtoys.h',
  'toybox-flags.h',
  'toybox-globals.h',
  'toybox-tags.h',
  'toybox-help.h',
]

toybox_generated = custom_target(
  'toybox-port-generated',
  input: files(
    toybox_port_root / 'miniconfig',
    src_root / 'tools' / 'toybox-port.py',
    toybox_source_root / 'Config.in',
    toybox_source_root / 'scripts' / 'kconfig.c',
    toybox_source_root / 'scripts' / 'mkflags.c',
  ) + toybox_upstream_sources,
  output: toybox_generated_outputs,
  command: [
    toybox_port_tool,
    toybox_source_root,
    toybox_port_root,
    # One compiler serves both halves. The cross-ness of this toolchain is in its flags rather
    # than in the binary -- it is a Homebrew clang aimed at a bare ELF target by -target -- so the
    # same driver builds upstream's two host helpers and runs the preprocessor pass that expands
    # newtoys.h. That pass reaches no header but lib/toyflags.h, which is a list of bit defines.
    '--host-cc',
    meson.get_compiler('c').cmd_array()[0],
    '@OUTPUT@',
  ],
)

# The names the install links to the binary, asked for the way the source list is and from the
# same resolved configuration, so a link cannot name a command that is not in there. The multicall
# binary reads its own argv[0], which is what makes /Desktop/Apps/ls run ls. See meson.build.
toybox_commands = run_command(
  toybox_port_tool,
  toybox_source_root,
  toybox_port_root,
  '--commands',
  check: true,
).stdout().strip().split('\n')

# The port and upstream's sources, split for the reason zsh's are.
toybox_sources = [
  files(toybox_port_root / 'portability.c'),
  files(toybox_port_root / 'compat.c'),
]

program_sources += {'toybox': toybox_sources}
program_upstream_sources += {'toybox': toybox_upstream_sources}
program_schemas += {
  'toybox': ['service_registry', 'vfs', 'filesystem', 'console', 'logger'],
}

toybox_include_flags = [
  '-I' + meson.current_build_dir(),
  '-I' + toybox_port_root / 'include',
  '-I' + toybox_source_root,
]

program_extra_c_flags += {
  'toybox': toybox_include_flags + [
    # -funsigned-char is upstream's, and it is correctness rather than taste: toybox compares
    # bytes against 128, 206 and 255 throughout its UTF-8 and file-magic code, and every one of
    # those is always-true or always-false with a signed char. ./configure sets it and calls it
    # "be 8-bit clean for utf8". -fno-strict-aliasing comes from the same place.
    '-funsigned-char',
    '-fno-strict-aliasing',
    # The C library is reached through feature test macros rather than by declaring things here.
    # _XOPEN_SOURCE brings wcwidth() and strptime(), _DEFAULT_SOURCE brings NSIG and the terminal
    # flags, and neither turns on an mlibc option group this tree does not build -- what they
    # unlock is already compiled. _GNU_SOURCE would not be: it declares a glibc surface that is
    # switched off in external/meson.build, so it would turn missing functions from a compile
    # error into a link error.
    '-D_XOPEN_SOURCE=700',
    '-D_DEFAULT_SOURCE',
    '-D_BSD_SOURCE',
    '-include',
    toybox_port_root / 'desktop.h',
    # Upstream's own suppressions, from ./configure and scripts/portability.sh. They come after
    # the tree's -Wall, which is why they are here and not in the flag groups.
    '-Wno-char-subscripts',
    '-Wno-pointer-sign',
    '-Wno-string-plus-int',
    '-Wno-invalid-source-encoding',
  ],
}
program_extra_flags += {'toybox': toybox_include_flags}
program_generated_headers += {'toybox': [toybox_generated[0]]}

app_programs += ['toybox']

# CPython with built-in extension modules and a separate standard-library zip.
# ports/python/pyconfig.h supplies target configuration without running configure;
# tools/python-port.py generates the remaining build inputs.

python_source_root = src_root / 'external' / 'cpython'
python_port_root = src_root / 'ports' / 'python'
python_port_tool = find_program(src_root / 'tools' / 'python-port.py')

if not fs.exists(python_source_root / 'Python' / 'ceval.c')
  error(
    'The CPython submodule is empty.\n' + 'Populate it with:  git submodule update --init external/cpython',
  )
endif

# Which sources to compile is ports/python/modules.list's question, and it is answered against
# upstream's own Makefile object lists and Setup templates -- so a release that moves a file or
# splits a module carries that forward instead of drifting from a copy here. Asked for at
# configure time the way toybox's list is.
# The library is named after the version, so the version is read out of upstream's patchlevel.h
# rather than written down. A submodule bump then renames the zip instead of leaving one called
# after the release before it, which nothing would notice until an import failed.
python_version = run_command(
  python_port_tool,
  python_source_root,
  python_port_root,
  '--version',
  check: true,
).stdout().strip()
python_stdlib_name = 'python' + python_version.replace('.', '') + '.zip'
python_stdlib_path = '/Desktop/Apps/' + python_stdlib_name

python_sources_result = run_command(
  python_port_tool,
  python_source_root,
  python_port_root,
  '--sources',
  check: true,
)
python_upstream_sources = files(python_sources_result.stdout().strip().split('\n'))

# Python/frozen.c has a fixed include list, so which modules are frozen is upstream's decision
# rather than this port's. Asked for rather than written down, so that a release which freezes one
# more does not need the same list edited in two places.
python_frozen_outputs = run_command(
  python_port_tool,
  python_source_root,
  python_port_root,
  '--frozen-outputs',
  check: true,
).stdout().strip().split('\n')

# Flat, because meson forbids a path separator in an output name, while Python/frozen.c reaches
# these as "frozen_modules/<name>.h" and Modules/getpath.c as "Python/frozen_modules/getpath.h".
# The script writes both directories of one-line forwarders beside them, which is what the include
# path below finds -- the arrangement tools/toybox-port.py uses, for the same reason.
python_generated = custom_target(
  'python-port-generated',
  input: files(
    python_port_root / 'modules.list',
    src_root / 'tools' / 'python-port.py',
    python_source_root / 'Makefile.pre.in',
    python_source_root / 'Modules' / 'config.c.in',
    python_source_root / 'Modules' / 'Setup.bootstrap.in',
    python_source_root / 'Modules' / 'Setup.stdlib.in',
    python_source_root / 'Programs' / '_freeze_module.py',
  ),
  output: ['config.c'] + python_frozen_outputs,
  command: [python_port_tool, python_source_root, python_port_root, '@OUTPUT@'],
)

# The port and upstream's sources, split for the reason zsh's and toybox's are. config.c is
# upstream's own template with the built-in module table filled in, so it goes with theirs.
# _posixsubprocess.cpp is C++ rather than C, unlike the module it replaces, because starting a
# child means calling library/base-cpp's spawn -- and that is C++. ports/zsh/launcher.cpp is the
# same shape for the same reason: the port's own file is what bridges a C program to this system.
python_sources = [
  files(python_port_root / 'main.c'),
  files(python_port_root / '_posixsubprocess.cpp'),
]

program_sources += {'python': python_sources}
program_upstream_sources += {'python': python_upstream_sources + [python_generated[0]]}
program_schemas += {
  'python': ['service_registry', 'vfs', 'filesystem', 'console', 'logger'],
}

python_include_flags = [
  '-I' + meson.current_build_dir(),
  '-I' + python_port_root,
  '-I' + python_source_root / 'Include',
  '-I' + python_source_root / 'Include' / 'internal',
  '-I' + python_source_root,
  # hashlib's HACL* code, which upstream compiles with an include path of its own -- see
  # LIBHACL_FLAG_I in configure.ac. Its headers reach each other unprefixed.
  '-I' + python_source_root / 'Modules' / '_hacl',
  '-I' + python_source_root / 'Modules' / '_hacl' / 'include',
]

# The ABI tag the extension modules on the volume are named with, and which Python/dynload_shlib.c
# builds the suffixes its importer looks for out of. The two are one string so that a file the
# importer would not consider cannot be produced.
python_soabi = 'cpython-' + python_version.replace('.', '') + '-' + arch + '-desktop'
python_module_suffix = '.' + python_soabi + '.so'

# Where they go, beside the standard library rather than inside it: a zip is read by zipimport and
# an object has to be a file the Loader can be given a path to. ports/python/main.c puts this on
# sys.path, and meson.build puts the files there.
python_module_directory = '/Desktop/Apps/python' + python_version.replace('.', '') + '-modules'

python_defines = [
  '-DPy_BUILD_CORE=1',
  '-DSOABI="' + python_soabi + '"',
  '-DDESKTOP_PYTHON_MODULES="' + python_module_directory + '"',
  # Both come from upstream's patchlevel.h rather than from ports/python/pyconfig.h: the standard
  # library is named after the version as well, and a version written down twice is one a
  # submodule bump leaves half updated. Modules/getpath.c requires VERSION to exist.
  '-DVERSION="' + python_version + '"',
  '-DDESKTOP_PYTHON_STDLIB="' + python_stdlib_path + '"',
  # The C library is reached through feature test macros rather than by declaring anything, the
  # way toybox reaches it. _GNU_SOURCE would not be safe: it declares the glibc surface
  # external/meson.build switches off, which turns a missing function from a compile error into a
  # link error.
  '-D_XOPEN_SOURCE=700',
  '-D_DEFAULT_SOURCE',
  '-D_BSD_SOURCE',
]

program_extra_c_flags += {'python': python_include_flags + python_defines}
program_extra_flags += {'python': python_include_flags + python_defines}
program_generated_headers += {'python': [python_generated[1]]}

# The modules that are objects of their own. Py_BUILD_CORE_MODULE rather than Py_BUILD_CORE is
# upstream's answer for exactly this position: it opens the internal headers to a module that is
# not part of the core image.
python_module_defines = []
foreach define : python_defines
  python_module_defines += define == '-DPy_BUILD_CORE=1' ? '-DPy_BUILD_CORE_MODULE=1' : define
endforeach

python_module_flags = python_include_flags + python_module_defines

# One line per module: its name, then the sources it is built from. meson.build compiles and links
# them, the way it compiles and links the programs apps/ and services/ declare.
python_shared_result = run_command(
  python_port_tool,
  python_source_root,
  python_port_root,
  '--shared-modules',
  check: true,
)

python_shared_modules = {}
foreach line : python_shared_result.stdout().strip().split('\n')
  words = line.split(' ')
  module_sources = []
  module_index = 0
  foreach word : words
    if module_index > 0
      module_sources += word
    endif
    module_index += 1
  endforeach
  python_shared_modules += {words[0]: files(module_sources)}
endforeach

# The standard library, as one file. CPython cannot start without it -- Python/frozen.c carries
# the import system and a handful of modules, but deliberately not the encodings package, so an
# interpreter with nothing to import from fails at "Failed to import encodings module" before it
# runs a line. It is not a separate phase from having an interpreter at all.
#
# meson.build puts this on the volume beside the binary, at the path main.c was told.
python_stdlib = custom_target(
  'python-stdlib',
  input: files(python_port_root / 'stdlib.list', src_root / 'tools' / 'python-port.py'),
  output: python_stdlib_name,
  command: [
    python_port_tool,
    python_source_root,
    python_port_root,
    '--stdlib',
    '@OUTPUT@',
  ],
  build_by_default: true,
)

# The Py* API goes into the interpreter's dynamic symbol table, which is what an extension module
# opened later binds against. Nothing else here exports anything; see meson.build.
exporting_programs += ['python']

app_programs += ['python']

program_sources += {
  'ui-demo': files(
    'ui-demo/main.cpp',
    'ui-demo/drawing.cpp',
    'ui-demo/drawing_raster.cpp',
  ),
}
program_libraries += {'ui-demo': ['window', 'font', 'skia', 'drawing']}
program_schemas += {'ui-demo': ['keyboard']}
app_programs += ['ui-demo']

drawing_test = executable(
  'drawing-test',
  files(
    'ui-demo/drawing_test.cpp',
    'ui-demo/drawing.cpp',
    'ui-demo/drawing_raster.cpp',
  ),
  link_with: [drawing_host_library, font_native_library, freetype_native_library, skia_native_library],
  cpp_args: skia_flags + font_native_flags + first_party_warning_flags,
  native: true,
)
test('Skia drawing', drawing_test)

program_extra_flags += {
  'ui-demo': skia_public_flags,
  'TestSuite': program_extra_flags.get('TestSuite', []) + skia_public_flags + icon_include_flags,
}
program_generated_headers += {
  'TestSuite': program_generated_headers.get('TestSuite', []) + icon_headers,
}

ui_input_source = files('../library/ui/input.cpp')
program_sources += {'Settings': files('settings/main.cpp') + ui_input_source}
program_libraries += {'Settings': ['settings', 'ui', 'window', 'font', 'skia', 'drawing']}
program_schemas += {'Settings': ['keyboard', 'pointer']}
program_extra_flags += {'Settings': skia_public_flags}
app_programs += ['Settings', 'Console']
program_sources += {'TestSuite': program_sources['TestSuite'] + ui_input_source}
program_libraries += {'TestSuite': program_libraries['TestSuite'] + ['settings', 'ui']}

# The settings sources are here because the Settings form is generated from a schema, so the test
# that checks which controls a schema produces needs a registry to build one from.
ui_test = executable(
  'ui-test',
  files(
    'settings/controls_test.cpp',
    '../library/ui/controls.cpp',
    '../library/ui/paint.cpp',
    '../library/settings/value.cpp',
    '../library/settings/settings.cpp',
    '../library/settings/json.cpp',
    '../library/settings/registry.cpp',
  ),
  sources: icon_headers,
  native: true,
  link_with: [drawing_host_library, font_native_library, freetype_native_library, skia_native_library],
  cpp_args: skia_flags + font_native_flags + boost_include + toml_include + icon_native_flags + first_party_warning_flags,
)
test('declarative controls', ui_test)

program_sources += {'Shell': files('shell/main.cpp') + ui_input_source}
program_libraries += {'Shell': ['ui', 'window', 'font', 'skia', 'drawing']}
program_schemas += {'Shell': ['loader', 'service_registry', 'keyboard', 'pointer', 'power']}
program_extra_flags += {'Shell': skia_public_flags}
app_programs += ['Shell']
