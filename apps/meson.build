#############################################################
#   Desktop Applications
#
#   An application is a program started by name. Nothing routes callers
#   to it: it runs and then exits. Its manifest, if it has one, declares
#   only the services it uses; one without a manifest uses only the
#   baseline. See library/loader.md#declared-use.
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

# The core completion engine and its default completion frontend, which ZLE's expand-or-complete
# widget loads the first time TAB is pressed, the modules compinit's function library uses,
# zsh/zleparameter, zsh/datetime, zsh/regex, zsh/langinfo, zsh/system, zsh/stat and zsh/zselect. See
# tools/zsh-port.py for what each is for.
zsh_complete_names = [
  'complete',
  'compcore',
  'compmatch',
  'compresult',
]
zsh_compctl_names = ['compctl']
zsh_completion_module_names = ['computil', 'complist']
zsh_zle_module_names = ['zleparameter']
zsh_module_names = ['parameter', 'zutil', 'datetime', 'regex', 'langinfo', 'system', 'stat', 'zselect']

zsh_upstream_sources = []
foreach source : zsh_core_names
  zsh_upstream_sources += files(zsh_source_root / 'Src' / (source + '.c'))
endforeach

# The line editor. A separate module, linked in like zsh/main and loaded by name the first time the
# shell reads a line; see tools/zsh-port.py for the four lists and the module header upstream's
# makefiles would generate with sed.
foreach source : zsh_zle_names
  if source != 'zle_keymap'
    zsh_upstream_sources += files(zsh_source_root / 'Src' / 'Zle' / (source + '.c'))
  endif
endforeach
foreach source : zsh_complete_names + zsh_compctl_names + zsh_completion_module_names + zsh_zle_module_names
  zsh_upstream_sources += files(zsh_source_root / 'Src' / 'Zle' / (source + '.c'))
endforeach
foreach source : zsh_module_names
  zsh_upstream_sources += files(zsh_source_root / 'Src' / 'Modules' / (source + '.c'))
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
zsh_generated_outputs = [
  'desktop-exec.c',
  'desktop-init.c',
  'desktop-hashtable.c',
  'desktop-hashnameddir.c',
  'desktop-zle_keymap.c',
  'desktop-jobs.c',
  'desktop-signals.c',
  # zsh/system's table of error names, from the C library's errno.h.
  'errnames.c',
]
zsh_generated_source_count = zsh_generated_outputs.length()
zsh_module_sources = zsh_complete_names + zsh_compctl_names + zsh_completion_module_names + zsh_zle_module_names + zsh_module_names + [
  'errnames',
]
foreach source : zsh_epro_names + zsh_zle_names + zsh_module_sources
  zsh_generated_outputs += source + '.epro'
endforeach
foreach source : zsh_epro_names + zsh_zle_names + zsh_module_sources
  zsh_generated_outputs += source + '.pro'
endforeach
zsh_generated_dependency_index = zsh_generated_outputs.length() + 1
zsh_generated_outputs += [
  'zsh.mdh',
  'zle.mdh',
  'complete.mdh',
  'compctl.mdh',
  'computil.mdh',
  'complist.mdh',
  'parameter.mdh',
  'zutil.mdh',
  'datetime.mdh',
  'regex.mdh',
  'langinfo.mdh',
  'system.mdh',
  'stat.mdh',
  'zselect.mdh',
  'errcount.h',
  'zleparameter.mdh',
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
    zsh_source_root / 'Src' / 'jobs.c',
    zsh_source_root / 'Src' / 'signals.c',
    zsh_source_root / 'Src' / 'hashtable.c',
    zsh_source_root / 'Src' / 'hashnameddir.c',
    zsh_source_root / 'Src' / 'Zle' / 'zle_keymap.c',
    zsh_source_root / 'Src' / 'Zle' / 'iwidgets.list',
    zsh_source_root / 'Src' / 'Zle' / 'zle.mdd',
    zsh_source_root / 'Src' / 'Zle' / 'complete.mdd',
    zsh_source_root / 'Src' / 'Zle' / 'compctl.mdd',
    zsh_source_root / 'Src' / 'Zle' / 'computil.mdd',
    zsh_source_root / 'Src' / 'Zle' / 'complist.mdd',
    zsh_source_root / 'Src' / 'Zle' / 'zleparameter.mdd',
    zsh_source_root / 'Src' / 'Modules' / 'parameter.mdd',
    zsh_source_root / 'Src' / 'Modules' / 'zutil.mdd',
    zsh_source_root / 'Src' / 'Modules' / 'datetime.mdd',
    zsh_source_root / 'Src' / 'Modules' / 'regex.mdd',
    zsh_source_root / 'Src' / 'Modules' / 'langinfo.mdd',
    zsh_source_root / 'Src' / 'Modules' / 'system.mdd',
    zsh_source_root / 'Src' / 'Modules' / 'stat.mdd',
    zsh_source_root / 'Src' / 'Modules' / 'zselect.mdd',
    src_root / 'library' / 'base' / 'mlibc' / 'include' / 'abi-bits' / 'errno.h',
    zsh_port_root / 'signames.c',
    src_root / 'tools' / 'zsh-port.py',
  ) + zsh_upstream_sources,
  output: zsh_generated_outputs,
  command: [
    find_program('python3'),
    src_root / 'tools' / 'zsh-port.py',
    zsh_source_root,
    zsh_port_root,
    src_root / 'library' / 'base' / 'mlibc' / 'include' / 'abi-bits' / 'errno.h',
    '@OUTPUT@',
  ],
)

# The functions autoload finds, in the directory fpath starts with: the completion functions
# compinit loads, upstream's Completion/Base, Zsh and Unix, and the function library upstream
# installs with the modules built, in one directory, as its install does. Staged by
# tools/zsh-port.py. See ports/zsh/README.md.
zsh_functions_directory = meson.current_build_dir() / 'zsh-functions'
zsh_functions = custom_target(
  'zsh-functions',
  output: 'zsh-functions.stamp',
  input: files(
    zsh_source_root / 'Completion' / 'compinit',
    zsh_source_root / 'Completion' / 'compaudit',
    zsh_source_root / 'Completion' / 'compdump',
    zsh_source_root / 'Completion' / 'compinstall',
    zsh_source_root / 'Completion' / 'bashcompinit',
  ),
  depend_files: files(src_root / 'tools' / 'zsh-port.py'),
  command: [
    find_program('python3'),
    src_root / 'tools' / 'zsh-port.py',
    '--functions',
    zsh_source_root,
    zsh_functions_directory,
    '@OUTPUT@',
  ],
)

# The port's own sources, compiled with its warnings enabled. Upstream sources go below, along with
# the generated .c files: upstream code with the port's changes, and zsh/system's error names.
zsh_sources = [
  files(zsh_port_root / 'signames.c'),
  files(zsh_port_root / 'termcap.c'),
  files(zsh_port_root / 'launcher.cpp'),
]

zsh_generated_sources = []
foreach index : range(zsh_generated_source_count)
  zsh_generated_sources += zsh_generated[index]
endforeach
program_upstream_sources += {'zsh': zsh_upstream_sources + zsh_generated_sources}

# The definition the test plugin's reference binds to in the suite and in no other program; see
# apps/testsuite/placement.cpp.
program_exports += {'TestSuite': ['placementDefinition']}

program_sources += {
  # frame.cpp belongs to the Compositor and is compiled here too: the suite requests a window and
  # checks it received the screen minus exactly the frame this draws.
  'TestSuite': files(
    'testsuite/testsuite.cpp',
    'testsuite/audio.cpp',
    'testsuite/microphones.cpp',
    'testsuite/speakers.cpp',
    'microphone/recording.cpp',
    'testsuite/iommu.cpp',
    'testsuite/network.cpp',
    'testsuite/wireless.cpp',
    'testsuite/bluetooth.cpp',
    'testsuite/cameras.cpp',
    'testsuite/headset.cpp',
    'camera/picture.cpp',
    'camera/stream.cpp',
    'testsuite/hid.cpp',
    'testsuite/names.cpp',
    'testsuite/temporary.cpp',
    'testsuite/links.cpp',
    'testsuite/permissions.cpp',
    'testsuite/libc.cpp',
    'testsuite/heldwriters.cpp',
    'testsuite/removed.cpp',
    'testsuite/contended.cpp',
    'testsuite/moves.cpp',
    'testsuite/sharedfiles.cpp',
    'testsuite/sqlite.cpp',
    'testsuite/descriptors.cpp',
    'testsuite/pipes.cpp',
    'testsuite/pseudoterminals.cpp',
    'testsuite/declared.cpp',
    'testsuite/launch.cpp',
    'testsuite/views.cpp',
    'testsuite/reach.cpp',
    'testsuite/tunnel.cpp',
    'testsuite/opening.cpp',
    'testsuite/remote.cpp',
    'testsuite/sshserver.cpp',
    'testsuite/fuzzing.cpp',
    'testsuite/automation.cpp',
    'testsuite/codefiles.cpp',
    'testsuite/devices.cpp',
    'testsuite/settingsfiles.cpp',
    'testsuite/clock.cpp',
    'testsuite/unicode.cpp',
    'testsuite/zones.cpp',
    'testsuite/hostname.cpp',
    'testsuite/macprocessors.cpp',
    'testsuite/macsmc.cpp',
    'testsuite/username.cpp',
    'testsuite/locales.cpp',
    'testsuite/executor.cpp',
    'testsuite/suspend.cpp',
    'testsuite/holds.cpp',
    'testsuite/openssl.cpp',
    'testsuite/cipher.cpp',
    'testsuite/sockets.cpp',
    'testsuite/objects.cpp',
    'testsuite/events.cpp',
    'testsuite/epoll.cpp',
    'testsuite/eventfd.cpp',
    'testsuite/memoryfiles.cpp',
    'testsuite/localsockets.cpp',
    'testsuite/calls.cpp',
    'testsuite/usermemory.cpp',
    'testsuite/guests.cpp',
    'testsuite/handles.cpp',
    'testsuite/reservations.cpp',
    'testsuite/imageprotection.cpp',
    'testsuite/inversion.cpp',
    'testsuite/placement.cpp',
    'testsuite/signals.cpp',
    'testsuite/crashreporter.cpp',
    'testsuite/debugger.cpp',
    'testsuite/meters.cpp',
    'testsuite/baritems.cpp',
    'testsuite/status.cpp',
    'testsuite/asleep.cpp',
    'testsuite/exceptions.cpp',
    'testsuite/attention.cpp',
    'testsuite/rpc.cpp',
    'testsuite/flows.cpp',
    'testsuite/messages.cpp',
    'testsuite/window.cpp',
    'testsuite/strings.cpp',
    'testsuite/mappedcopies.cpp',
    'testsuite/badimages.cpp',
    'testsuite/graphite.cpp',
    'testsuite/gpu.cpp',
    'testsuite/gpusharing.cpp',
    'testsuite/presenting.cpp',
    'testsuite/amdgpu.cpp',
    'testsuite/wallpaper.cpp',
    'testsuite/screenshots.cpp',
    'shell/screenshots.cpp',
    'testsuite/previews.cpp',
    'testsuite/lock.cpp',
    'testsuite/tpm.cpp',
    'testsuite/recordings.cpp',
    'testsuite/smb.cpp',
    '../services/compositor/scene.cpp',
    '../services/compositor/wallpaper.cpp',
    '../services/terminal/picking.cpp',
    '../services/terminal/reflow.cpp',
    '../services/terminal/screen.cpp',
    '../services/terminal/table.cpp',
    '../services/terminal/tables.cpp',
    '../services/terminal/transcript.cpp',
    'ui-demo/drawing.cpp',
    'ui-demo/drawing_raster.cpp',
  ) + terminal_input_source + terminal_discipline_source + compositor_frame_source + boot_archive_source + device_table_source + hid_report_source + smb_ntlm_sources + desktopfs_layout_source + desktopfs_cipher_source + lock_slots_source + lock_tpm_source + gpuservice_sources,
  'Hello': files('hello/hello.cpp'),
  'AccessProbe': files('accessprobe/accessprobe.cpp'),
  'Fuzz': files('fuzz/fuzz.cpp', 'fuzz/calls.cpp'),
  'GuestTest': files(
    'guesttest/guesttest.cpp',
    'guesttest/random.cpp',
    'guesttest/aarch64.cpp',
    'guesttest/aarch64_random.cpp',
  ),
  'zsh': zsh_sources,
}

# TestSuite draws into its own window, which makes the compositor's behavior checkable with two
# clients rather than one. font is for drawing captions with compositor_frame_source above, and ui
# for the terminal font the Terminal's screen takes from ui::Appearance.
program_libraries += {
  'AccessProbe': ['open'],
  'TestSuite': [
    'open',
    'applications',
    'bar',
    'mediaextension',
    'window',
    'description',
    'automation',
    'skia',
    'drawing',
    'settings',
    'ui',
    'gpu',
    'libturbojpeg',
    'libssl',
    'libcrypto',
    'harfbuzz',
    'icuuc',
    'icui18n',
    'locale',
    'sqlite3',
    # Encoders for the recordings usePreviews plays.
    'opus',
    'libogg',
    'libvorbis',
    'libvorbisenc',
    # And the archives it lists.
    'libarchive',
  ],
}

# Both sides of an interface name it: the test service serves testservice, the Loader serves loader
# and service_registry, the Device Manager serves device, and TestSuite calls all of them.
program_schemas += {
  'Hello': ['service_registry', 'vfs', 'filesystem', 'terminal', 'logger'],
  'AccessProbe': [
    'device',
    'open',
    'keys',
    'service_registry',
    'vfs',
    'filesystem',
    'terminal',
    'logger',
    'volume',
    'block',
    'window',
    'network',
  ],
  'GuestTest': ['vms', 'service_registry', 'logger'],
  'TestSuite': [
    'testservice',
    'playback',
    'media',
    'media_extension',
    'loader',
    'open',
    'service_registry',
    'device',
    'entropy',
    'ethernet',
    'wireless',
    'wirelesssim',
    'wirelessnetworks',
    'bluetooth',
    'bluetoothdevices',
    'bluetoothpasskeys',
    'camera',
    'cameras',
    'microphones',
    'network',
    'block',
    'volume',
    'filesystem',
    'vfs',
    'logger',
    'display',
    'gpu',
    'terminal',
    'keyboard',
    'pointer',
    'hid',
    'window',
    'stats',
    'sensors',
    'power',
    'policy',
    'keys',
    'smbfs',
    'crashreporter',
    'baritem',
    'iommutest',
    'testbus',
    'tpm',
  ] + (host_machine.cpu_family() == 'x86_64' ? ['acpi', 'gpio'] : []),
  'zsh': ['loader', 'service_registry', 'vfs', 'filesystem', 'terminal', 'logger'],
}

# The generated headers relative to the build directory, as toybox_include_flags below explains.
zsh_include_flags = [
  '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()),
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

# The resolution the QEMU arguments request, so the suite can check the display driver
# reported the same. Passed in rather than repeated here, so there is one copy. The scale is not
# included, since it is a setting and the suite reads it where the compositor does.
program_extra_flags += {
  'TestSuite': [
    '-DDESKTOP_DISPLAY_WIDTH=@0@'.format(display_width),
    '-DDESKTOP_DISPLAY_HEIGHT=@0@'.format(display_height),
    # The amdgpu native-context test includes the driver's protocol header.
    '-I' + src_root / 'drivers',
    # The previews test speaks to a media extension through Previewer's end of the protocol.
    '-I' + src_root / 'library' / 'media' / 'extension',
    # The cameras test decodes pictures as the Camera application does.
    '-I' + src_root / 'external' / 'libjpeg-turbo' / 'src',
  ] + amdgpu_protocol_flags + libva_include,
}
program_generated_headers += {'zsh': [zsh_generated[zsh_generated_dependency_index]]}

tool_programs += ['zsh']

# The fuzzer (fuzzing.md), which the suite runs for system calls, and installs as a bundle and opens
# for services. Its generated headers are added in the top-level meson.build, where the schemas are
# compiled.
program_schemas += {
  'Fuzz': [
    'service_registry',
    'logger',
    'vfs',
    'filesystem',
    'loader',
    'time',
    'window',
    'keyboard',
    'pointer',
    'playback',
    'network',
    'stats',
    'sensors',
    'open',
    'keys',
    'device',
    'gpu',
    'wirelessnetworks',
    'wireless',
    'power',
  ],
}

# The suite, the program it launches to check loading from the volume, the one it launches to check
# what a manifest allows, the fuzzer, and the one that runs guests are installed only in the test
# media.
test_app_programs += ['TestSuite', 'AccessProbe', 'Fuzz', 'GuestTest']
test_tool_programs += ['Hello']
test_package_manifests += files(
  'testsuite/testsuite.json',
  'accessprobe/accessprobe.json',
  'fuzz/fuzz.json',
  'guesttest/guesttest.json',
)

#############################################################
#   The statistics utilities
#
#   One program per command, sharing the formatting in text.cpp rather
#   than an argv[0] dispatch, since what they share is how figures are
#   printed, not how they start. Lowercase names, since the shell
#   resolves /Desktop/Tools/ps.
#############################################################

stats_text_source = files('stats/text.cpp')
stats_include_flags = ['-I' + meson.current_source_dir() / 'stats']
stats_schemas = ['stats', 'sensors', 'service_registry', 'vfs', 'filesystem', 'terminal', 'logger']

# Shutdown, which also restarts and suspends. Not a statistic, so declared separately; it shares
# only the naming rule with the group below: lowercase, since the shell resolves
# /Desktop/Tools/shutdown.
program_sources += {'shutdown': files('power/shutdown.cpp')}
program_schemas += {'shutdown': ['power', 'service_registry', 'terminal', 'logger']}
tool_programs += ['shutdown']
package_manifests += files('power/shutdown.json')

# Battery readings, the average draw over a period for measuring power changes, and the processor
# package's power from its energy counters.
program_sources += {'battery': files('power/battery.cpp')}
program_schemas += {'battery': ['power', 'stats', 'sensors', 'service_registry', 'terminal', 'logger']}
tool_programs += ['battery']
package_manifests += files('power/battery.json')

# A display's outputs, what is connected to them and how they are lit; see drivers/display.capnp.
program_sources += {'displays': files('displays/displays.cpp')}
program_schemas += {'displays': ['device', 'display', 'service_registry', 'logger']}
tool_programs += ['displays']
package_manifests += files('displays/displays.json')

# A window of known light in HDR; see services/color.md, HDR displays.
program_sources += {'hdrpattern': files('displays/hdrpattern.cpp')}
program_schemas += {'hdrpattern': ['service_registry', 'terminal', 'logger']}
program_libraries += {'hdrpattern': ['window', 'skia', 'drawing']}
program_extra_flags += {'hdrpattern': skia_public_flags}
tool_programs += ['hdrpattern']
package_manifests += files('displays/hdrpattern.json')

# The compositor's composition passes on an output; see services/windows.md, Measuring composition.
program_sources += {'passes': files('displays/passes.cpp')}
program_schemas += {'passes': ['window', 'keyboard', 'pointer', 'service_registry', 'logger']}
tool_programs += ['passes']
package_manifests += files('displays/passes.json')

# What the compositor holds in GPU memory; see services/windows.md, GPU memory.
program_sources += {'gpumemory': files('displays/gpumemory.cpp')}
program_schemas += {'gpumemory': ['window', 'keyboard', 'pointer', 'service_registry', 'logger']}
tool_programs += ['gpumemory']
package_manifests += files('displays/gpumemory.json')

# What of the AMD GPU is powered and how it is clocked; see drivers/amdgpu/README.md.
program_sources += {'gpupower': files('power/gpupower.cpp')}
program_schemas += {'gpupower': ['stats', 'sensors', 'service_registry', 'terminal', 'logger']}
program_libraries += {'gpupower': ['gpu']}
tool_programs += ['gpupower']
package_manifests += files('power/gpupower.json')

# Hangs the AMD GPU on purpose and checks the driver recovers it; see Resetting the GPU in
# drivers/amdgpu/README.md.
program_sources += {'gpuhang': files('gpu/gpuhang.cpp')}
program_schemas += {'gpuhang': ['service_registry', 'terminal', 'logger']}
program_libraries += {'gpuhang': ['gpu']}
program_extra_flags += {'gpuhang': ['-I' + src_root / 'drivers'] + amdgpu_protocol_flags}
tool_programs += ['gpuhang']
package_manifests += files('gpu/gpuhang.json')

# What the network service has configured, and echo requests through it; see services/network.md.
program_sources += {'net': files('network/net.cpp')}
program_schemas += {
  'net': ['network', 'wirelessnetworks', 'wireless', 'service_registry', 'terminal', 'logger'],
}
tool_programs += ['net']
package_manifests += files('network/net.json')

# The bluetooth service's devices: scanning, pairing and forgetting; see drivers/bluetooth.md.
program_sources += {'bt': files('bluetooth/bt.cpp')}
program_schemas += {'bt': ['bluetoothdevices', 'bluetooth', 'service_registry', 'terminal', 'logger']}
tool_programs += ['bt']
package_manifests += files('bluetooth/bt.json')

# The disk utilities, which print what the setup library does (library/setup/README.md).
#
# sysinstall copies the running build, or one it fetches, onto a disk it can boot from; it is not
# named install because toybox provides that. mkdesktopfs formats a partition as an empty desktopfs
# volume, and mkfat as an empty FAT one; see services/storage.md#formatting-a-partition and
# #making-a-fat-volume. partition changes what partitions a disk has, and what the volumes in them
# are labeled; see services/storage.md#partitioning-a-disk and #changing-a-label. fsck scrubs a
# mounted volume through the namespace, and repairs one claimed from the partition layer through
# desktopfs; see services/storage.md#scrubbing and #repairing.
disk_console_source = files('disks/console.cpp')
program_sources += {
  'sysinstall': files('install/sysinstall.cpp') + disk_console_source,
  'mkdesktopfs': files('disks/mkdesktopfs.cpp', 'disks/formatting.cpp') + disk_console_source,
  'mkfat': files('disks/mkfat.cpp', 'disks/formatting.cpp') + disk_console_source,
  'fsck': files('disks/fsck.cpp') + disk_console_source,
  'partition': files('disks/partition.cpp') + disk_console_source,
}
foreach name : ['sysinstall', 'mkdesktopfs', 'mkfat', 'fsck', 'partition']
  program_static_libraries += {name: ['setup']}
  program_schemas += {
    name: ['volume', 'block', 'vfs', 'filesystem', 'service_registry', 'terminal', 'logger'],
  }
endforeach
program_libraries += {
  'sysinstall': ['libcurl', 'libcrypto'],
  'mkdesktopfs': ['libcrypto'],
  'mkfat': ['libcrypto'],
  'partition': ['libcrypto'],
}
tool_programs += ['sysinstall', 'mkdesktopfs', 'mkfat', 'fsck', 'partition']
package_manifests += files(
  'install/sysinstall.json',
  'disks/mkdesktopfs.json',
  'disks/mkfat.json',
  'disks/fsck.json',
  'disks/partition.json',
)

# Takes, lists, forgets, mounts and reverts to snapshots through the namespace, and sends and
# receives them; see services/storage.md#snapshots.
program_sources += {'snapshot': files('disks/snapshot.cpp')}
program_schemas += {'snapshot': ['vfs', 'terminal', 'service_registry', 'logger']}
tool_programs += ['snapshot']
package_manifests += files('disks/snapshot.json')

# Locks the session, sets the password through the Lock service, and unlocks an encrypted volume
# with its password or recovery key; see services/lock.md.
program_sources += {'lock': files('lock/lock.cpp') + lock_slots_source}
program_schemas += {'lock': ['lock', 'vfs', 'service_registry', 'logger']}
program_libraries += {'lock': ['libcrypto']}
program_extra_flags += {'lock': openssl_include}
tool_programs += ['lock']
package_manifests += files('lock/lock.json')

# Reads the live kernel log ring through Logger, which holds the read-log right.
program_sources += {'logview': files('logview/logview.cpp')}
program_schemas += {'logview': ['logger', 'service_registry', 'terminal']}
tool_programs += ['logview']
package_manifests += files('logview/logview.json')

# Samples what the processors run for a few seconds and writes the kernel's records for
# tools/trace-report.py; see library/trace.md#sampling-a-running-system.
program_sources += {'sample': files('sample/sample.cpp')}
program_schemas += {'sample': ['logger', 'service_registry', 'terminal']}
tool_programs += ['sample']
package_manifests += files('sample/sample.json')

# Runs a command under a sandbox profile; see library/loader.md#sandbox-profiles.
program_sources += {'sandbox': files('sandbox/sandbox.cpp')}
program_schemas += {'sandbox': ['loader', 'service_registry', 'terminal', 'logger']}
program_libraries += {'sandbox': ['settings']}
tool_programs += ['sandbox']

# Lists, makes, removes and renames the SSH keys the key agent keeps; see services/keys.md.
program_sources += {'keys': files('keys/keys.cpp')}
program_schemas += {'keys': ['keys', 'service_registry', 'logger']}
tool_programs += ['keys']
package_manifests += files('keys/keys.json')

# Lists a server's SMB shares and a share's directories, copies files out of one and has SmbFs mount
# them, over the SMB client; see library/smb.md#the-smb-command.
program_sources += {'smb': files('smb/smb.cpp') + smb_sources}
program_schemas += {'smb': ['keys', 'network', 'smbfs', 'service_registry', 'logger']}
program_libraries += {'smb': ['libcrypto']}
program_extra_flags += {'smb': openssl_include}
tool_programs += ['smb']
package_manifests += files('smb/smb.json')

# Git's credential helper over the key agent's passwords, which curl starts too; see services/keys.md.
program_sources += {'git-credential-desktop': files('keys/credential.cpp')}
program_schemas += {'git-credential-desktop': ['keys', 'service_registry', 'logger']}
tool_programs += ['git-credential-desktop']
package_manifests += files('keys/git-credential-desktop.json')

# Shows a window's controls as automation reaches them, and highlights one over the window; see
# apps/inspector/README.md.
program_sources += {'Inspector': files('inspector/main.cpp')}
program_libraries += {'Inspector': ['description', 'automation', 'ui', 'window', 'skia', 'drawing', 'settings']}
program_schemas += {'Inspector': ['keyboard', 'pointer', 'service_registry']}
program_extra_flags += {'Inspector': skia_public_flags}
app_programs += ['Inspector']
package_manifests += files('inspector/inspector.json')

# Lists the windows, and reads, sets and activates a window's controls; see apps/hey/README.md.
program_sources += {'hey': files('hey/hey.cpp')}
program_libraries += {'hey': ['description', 'automation', 'window']}
program_schemas += {'hey': ['service_registry']}
tool_programs += ['hey']
package_manifests += files('hey/hey.json')

# Shows a window's controls as text in a terminal, and takes keys for them; see apps/tui/README.md.
tui_sources = files('tui/canvas.cpp', 'tui/keys.cpp', 'tui/layout.cpp', 'tui/view.cpp')
program_sources += {'tui': files('tui/tui.cpp') + tui_sources}
program_libraries += {'tui': ['applications', 'description', 'automation', 'settings', 'window']}
program_schemas += {'tui': ['open', 'service_registry']}
app_programs += ['tui']
package_manifests += files('tui/tui.json')

# Everything but the terminal and the window, on the build machine.
tui_test = executable(
  'tui-test',
  files('tui/tui_test.cpp') + tui_sources,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + src_root / 'user-include',
    '-I' + src_root / 'common-include',
  ] + first_party_warning_flags,
)
test('windows as text', tui_test)

# Opens files and URLs as Files does; see services/open.md#the-open-command.
program_sources += {'open': files('open/open.cpp')}
program_libraries += {'open': ['open']}
program_schemas += {'open': ['open', 'service_registry']}
tool_programs += ['open']
package_manifests += files('open/open.json')

# Shows and changes the Logger's levels while the system runs.
program_sources += {'loglevel': files('loglevel/loglevel.cpp')}
program_schemas += {'loglevel': ['logger', 'service_registry', 'terminal']}
tool_programs += ['loglevel']
package_manifests += files('loglevel/loglevel.json')

# Measures how fast the C library's memory functions run, for comparing builds of it.
program_sources += {'memspeed': files('memspeed/memspeed.cpp')}
program_schemas += {'memspeed': ['service_registry', 'terminal', 'logger']}
tool_programs += ['memspeed']
package_manifests += files('memspeed/memspeed.json')

# Reports Vulkan devices and runs one fenced submission. It opens the loader at run time, so it
# links nothing Vulkan and runs, and says so, on a machine with no ICD.
program_sources += {'vkinfo': files('vulkan/vkinfo.cpp')}
program_schemas += {'vkinfo': ['service_registry', 'terminal', 'logger']}
program_extra_flags += {'vkinfo': ['-I' + src_root / 'external' / 'mesa' / 'include']}
tool_programs += ['vkinfo']
package_manifests += files('vulkan/vkinfo.json')

# Measures what drawing on the GPU costs, for comparing Linux's programs with the host's: the same
# file is built in Linux (services/vms.md, Testing the GPU).
program_sources += {'vkspeed': files('vulkan/vkspeed.cpp')}
program_schemas += {'vkspeed': ['service_registry', 'terminal', 'logger']}
program_extra_flags += {'vkspeed': ['-I' + src_root / 'external' / 'mesa' / 'include']}
tool_programs += ['vkspeed']
package_manifests += files('vulkan/vkspeed.json')

# Reports the VA-API driver and what it decodes and encodes, and sets up decoding with each profile
# it decodes. It runs, and says so, on a machine without a GPU a VA driver serves.
program_sources += {'vainfo': files('video/vainfo.cpp')}
program_schemas += {'vainfo': ['service_registry', 'terminal', 'logger']}
program_libraries += {'vainfo': ['libva', 'libva-desktop']}
program_extra_flags += {'vainfo': libva_include}
tool_programs += ['vainfo']
package_manifests += files('video/vainfo.json')

# Checks the media engine's decoding on the GPU against its decoding on the processor, picture by
# picture, for the files it is given; for the laptop, since QEMU has no GPU VA-API decodes on. It
# compiles the engine in, as Previewer does.
program_sources += {'videocheck': files('video/videocheck.cpp') + media_sources}
program_schemas += {'videocheck': ['service_registry', 'terminal', 'logger']}
program_archives += {'videocheck': media_archives}
program_libraries += {'videocheck': media_libraries}
program_extra_flags += {'videocheck': media_include}
tool_programs += ['videocheck']
package_manifests += files('video/videocheck.json')

# Takes the screen through VK_KHR_display and presents a cleared swapchain image each frame, timed.
# Like vkinfo, it opens the loader at run time and says so where there is no display to present to.
program_sources += {'vkpresent': files('vulkan/vkpresent.cpp')}
program_schemas += {'vkpresent': ['service_registry', 'terminal', 'logger']}
program_extra_flags += {'vkpresent': ['-I' + src_root / 'external' / 'mesa' / 'include']}
tool_programs += ['vkpresent']
package_manifests += files('vulkan/vkpresent.json')

# Opens a window and presents a cleared swapchain image into it each frame through
# VK_DESKTOP_window_surface, timed. Like vkinfo, it opens the loader at run time and says so where
# Vulkan cannot present into windows.
program_sources += {'vkwindow': files('vulkan/vkwindow.cpp')}
program_schemas += {'vkwindow': ['service_registry', 'terminal', 'logger']}
program_libraries += {'vkwindow': ['window']}
program_extra_flags += {'vkwindow': ['-I' + src_root / 'external' / 'mesa' / 'include']}
tool_programs += ['vkwindow']
package_manifests += files('vulkan/vkwindow.json')

# Takes the screen through drawing::VulkanDisplay and presents a compositor-shaped frame drawn with
# Skia Graphite each frame, timing each part.
program_sources += {'graphitepresent': files('vulkan/graphitepresent.cpp')}
program_schemas += {'graphitepresent': ['service_registry', 'terminal', 'logger']}
# gpu and the amdgpu protocol headers are for reading the AMD GPU's clocks.
program_libraries += {'graphitepresent': ['skia', 'drawing', 'gpu']}
program_extra_flags += {'graphitepresent': skia_public_flags + ['-I' + src_root / 'drivers'] + amdgpu_protocol_flags}
tool_programs += ['graphitepresent']
package_manifests += files('vulkan/graphitepresent.json')

foreach name : ['ps', 'free', 'uptime', 'sysctl', 'mount', 'lsdev', 'top', 'df']
  program_sources += {name: files('stats' / (name + '.cpp')) + stats_text_source}
  program_schemas += {name: stats_schemas}
  program_extra_flags += {name: stats_include_flags}
  # The ones a Terminal draws as tables.
  if name in ['ps', 'df']
    program_libraries += {name: ['description']}
  endif
  tool_programs += [name]
  package_manifests += configure_file(
    input: 'stats/manifest.json.in',
    output: name + '.json',
    configuration: {'PROGRAM': name},
  )
endforeach

# Formatting, the meaning of "used", and which name maps to which value. None of it touches a
# service or makes a system call, so it runs on the build machine, like mount point naming.
stats_text_test = executable(
  'stats-text-test',
  files('stats/text_test.cpp') + stats_text_source + system_call_generated_headers,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_build_root() / 'common-include',
  ] + stats_include_flags + first_party_warning_flags,
)
test('statistics rendering', stats_text_test)

#############################################################
#   toybox
#
#   A coreutils-equivalent suite, 0BSD licensed, built as the single
#   multicall binary upstream intends: /Desktop/Tools/toybox holds every
#   command and dispatches on its first argument.
#
#   See ports/toybox/README.md for the enabled commands and their
#   restrictions, and tools/toybox-port.py for how the generated headers
#   are produced.
#############################################################

toybox_source_root = src_root / 'external' / 'toybox'
toybox_port_root = src_root / 'ports' / 'toybox'
toybox_port_tool = find_program(src_root / 'tools' / 'toybox-port.py')

if not fs.exists(toybox_source_root / 'toys.h')
  error(
    'The toybox submodule is empty.\n' + 'Populate it with:  git submodule update --init --depth 1 external/toybox',
  )
endif

# Which sources to compile depends on the resolved configuration: disabled commands must not be
# compiled, and several omitted commands do not build against this C library. So the list is
# computed at configure time, as external/meson.build uses tools/mlibc-sources.py, rather than
# copied here. The same script generates the headers below from the same miniconfig, so they cannot
# disagree.
#
# Read here so that changing the configuration, or the script, reconfigures: meson does not track
# what a run_command reads.
fs.read(toybox_port_root / 'miniconfig')
fs.read(src_root / 'tools' / 'toybox-port.py')
toybox_sources_result = run_command(
  toybox_port_tool,
  toybox_source_root,
  toybox_port_root,
  '--sources',
  check: true,
)
toybox_upstream_sources = files(toybox_sources_result.stdout().strip().split('\n'))

# The upstream sources compiled from rewritten copies, such as lib/xwrap.c, which starts children
# with posix_spawn; --sources leaves out the originals. The script lists them, so they are named in
# one place.
toybox_rewritten = run_command(
  toybox_port_tool,
  toybox_source_root,
  toybox_port_root,
  '--rewritten',
  check: true,
).stdout().strip().split('\n')

# Flat, since meson forbids path separators in output names while toys.h includes these as
# "generated/<name>.h". The script writes a generated/ directory of one-line forwarders beside them,
# which the include path below finds. The rewritten sources follow the headers, as toybox-<stem>.c.
toybox_generated_headers = [
  'toybox-config.h',
  'toybox-newtoys.h',
  'toybox-flags.h',
  'toybox-globals.h',
  'toybox-tags.h',
  'toybox-help.h',
]
toybox_generated_outputs = toybox_generated_headers
toybox_rewritten_inputs = []
foreach path : toybox_rewritten
  toybox_generated_outputs += 'toybox-' + fs.stem(path) + '.c'
  toybox_rewritten_inputs += files(toybox_source_root / path)
endforeach

toybox_generated = custom_target(
  'toybox-port-generated',
  input: files(
    toybox_port_root / 'miniconfig',
    src_root / 'tools' / 'toybox-port.py',
    toybox_source_root / 'Config.in',
    toybox_source_root / 'scripts' / 'kconfig.c',
    toybox_source_root / 'scripts' / 'mkflags.c',
  ) + toybox_rewritten_inputs + toybox_upstream_sources,
  output: toybox_generated_outputs,
  command: [
    toybox_port_tool,
    toybox_source_root,
    toybox_port_root,
    # The build machine's compiler, which builds upstream's two host helpers and also runs the
    # preprocessor pass that expands newtoys.h. That pass includes only lib/toyflags.h, a list of bit
    # definitions, so the target's compiler is not needed for it. The whole command, separated by
    # semicolons, since Meson puts a launcher such as ccache in front of the compiler it found.
    '--host-cc',
    ';'.join(meson.get_compiler('c', native: true).cmd_array()),
    '@OUTPUT@',
  ],
)

# The command names installed as links to the binary, computed like the source list from the same
# resolved configuration, so no link names a missing command. The multicall binary reads argv[0],
# which makes /Desktop/Tools/ls run ls. See meson.build.
toybox_commands = run_command(
  toybox_port_tool,
  toybox_source_root,
  toybox_port_root,
  '--commands',
  check: true,
).stdout().strip().split('\n')

# The port's sources and upstream's, split as zsh's are.
toybox_sources = [
  files(toybox_port_root / 'portability.c'),
  files(toybox_port_root / 'compat.c'),
  files(toybox_port_root / 'watch.cpp'),
  files(toybox_port_root / 'describe.cpp'),
]

toybox_rewritten_sources = []
foreach index : range(toybox_generated_headers.length(), toybox_generated_outputs.length())
  toybox_rewritten_sources += toybox_generated[index]
endforeach

program_sources += {'toybox': toybox_sources}
program_upstream_sources += {'toybox': toybox_upstream_sources + toybox_rewritten_sources}
program_schemas += {
  'toybox': ['service_registry', 'vfs', 'filesystem', 'terminal', 'logger'],
}

# gzip, zcat and tar's compression, as CONFIG_TOYBOX_LIBZ in the miniconfig chooses, and the tables
# ls writes in a Terminal.
program_libraries += {'toybox': ['zlib', 'description']}

# The generated headers relative to the build directory, where compilers run, rather than absolute:
# the depfile then names them as the generator's outputs are named. Absolute, ninja sees two files,
# and the first build after a miniconfig change regenerates newtoys.h without recompiling main.c.
toybox_include_flags = [
  '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()),
  '-I' + toybox_port_root / 'include',
  '-I' + toybox_port_root,
  '-I' + toybox_source_root,
] + zlib_include

program_extra_c_flags += {
  'toybox': toybox_include_flags + [
    # -funsigned-char comes from upstream and is needed for correctness: toybox compares bytes
    # against 128, 206 and 255 throughout its UTF-8 and file-magic code, and each comparison is
    # constant with a signed char. ./configure sets it ("be 8-bit clean for utf8").
    # -fno-strict-aliasing comes from the same place.
    '-funsigned-char',
    '-fno-strict-aliasing',
    # The C library is configured through feature test macros. _XOPEN_SOURCE provides wcwidth() and
    # strptime(), and _DEFAULT_SOURCE provides NSIG and the terminal flags; neither enables an mlibc
    # option group this tree does not build. _GNU_SOURCE would: it declares a glibc surface disabled
    # in external/meson.build, turning missing functions from compile errors into link errors.
    '-D_XOPEN_SOURCE=700',
    '-D_DEFAULT_SOURCE',
    '-D_BSD_SOURCE',
    '-include',
    toybox_port_root / 'desktop.h',
    # Upstream's own suppressions, from ./configure and scripts/portability.sh. They must follow the
    # tree's -Wall, which is why they are here rather than in the flag groups.
    '-Wno-char-subscripts',
    '-Wno-pointer-sign',
    '-Wno-string-plus-int',
    '-Wno-invalid-source-encoding',
  ],
}
program_extra_flags += {'toybox': toybox_include_flags}
program_generated_headers += {'toybox': [toybox_generated[0]]}

tool_programs += ['toybox']

# CPython with built-in extension modules and its standard library as a directory tree.
# ports/python/pyconfig.h supplies target configuration without running configure;
# tools/python-port.py generates the remaining build inputs.

python_source_root = src_root / 'external' / 'cpython'
python_port_root = src_root / 'ports' / 'python'
python_port_tool = find_program(src_root / 'tools' / 'python-port.py')

if not fs.exists(python_source_root / 'Python' / 'ceval.c')
  error(
    'The CPython submodule is empty.\n' + 'Populate it with:  git submodule update --init --depth 1 external/cpython',
  )
endif

# Which sources to compile comes from ports/python/modules.list, resolved against upstream's
# Makefile object lists and Setup templates, so a release that moves a file or splits a module is
# picked up rather than drifting from a copy here. Computed at configure time like toybox's list.
#
# The version is read from upstream's patchlevel.h, so a submodule bump renames what is named after
# it rather than leaving it named for the previous release, which nothing would notice until an
# import failed.
python_version = run_command(
  python_port_tool,
  python_source_root,
  python_port_root,
  '--version',
  check: true,
).stdout().strip()

# Where the standard library is installed: with the system's other data rather than under /usr,
# since a sandbox profile's view can hold /Desktop without /usr, and Python has to start there too.
# meson.build links /usr/lib/python<version> to it, so sys.prefix can be /usr, as elsewhere. See
# ports/python/README.md.
python_stdlib_path = '/Desktop/Data/Python'

python_sources_result = run_command(
  python_port_tool,
  python_source_root,
  python_port_root,
  '--sources',
  check: true,
)
python_upstream_sources = files(python_sources_result.stdout().strip().split('\n'))

# Python/frozen.c has a fixed include list, so upstream decides which modules are frozen. Computed
# rather than listed, so a release freezing one more module needs no edit here.
python_frozen_outputs = run_command(
  python_port_tool,
  python_source_root,
  python_port_root,
  '--frozen-outputs',
  check: true,
).stdout().strip().split('\n')

# Flat, since meson forbids path separators in output names, while Python/frozen.c includes these as
# "frozen_modules/<name>.h" and Modules/getpath.c as "Python/frozen_modules/getpath.h". The script
# writes both directories of one-line forwarders beside them, which the include path below finds, as
# with tools/toybox-port.py.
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

# The port's sources and upstream's, split as for zsh and toybox. config.c is upstream's template
# with the built-in module table filled in, so it goes with upstream's. _posixsubprocess.cpp is C++,
# unlike the module it replaces, since starting a child calls library/base-cpp's spawn, which is
# C++; ports/zsh/launcher.cpp is the same for the same reason, and attention.cpp calls libbase's
# C++ interface for main.c.
python_sources = [
  files(python_port_root / 'main.c'),
  files(python_port_root / 'attention.cpp'),
  files(python_port_root / '_posixsubprocess.cpp'),
]

program_sources += {'python': python_sources}
program_upstream_sources += {'python': python_upstream_sources + [python_generated[0]]}
program_schemas += {
  'python': ['service_registry', 'vfs', 'filesystem', 'terminal', 'logger'],
}

python_include_flags = [
  # The generated headers and forwarders relative to the build directory, as toybox_include_flags
  # above explains.
  '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()),
  '-I' + python_port_root,
  '-I' + python_source_root / 'Include',
  '-I' + python_source_root / 'Include' / 'internal',
  '-I' + python_source_root,
  # hashlib's HACL* code, which upstream compiles with its own include path (see LIBHACL_FLAG_I in
  # configure.ac). Its headers include each other unprefixed.
  '-I' + python_source_root / 'Modules' / '_hacl',
  '-I' + python_source_root / 'Modules' / '_hacl' / 'include',
]

# The ABI tag in extension module file names, from which Python/dynload_shlib.c builds the suffixes
# its importer searches for. One string for both, so a file the importer would ignore cannot be
# built.
python_soabi = 'cpython-' + python_version.replace('.', '') + '-' + arch + '-desktop'
python_module_suffix = '.' + python_soabi + '.so'

# Where extension modules are installed: lib-dynload in the standard library, as upstream's install
# puts them. ports/python/main.c adds this to sys.path, and meson.build installs the files there.
python_module_directory = python_stdlib_path / 'lib-dynload'

python_defines = [
  '-DPy_BUILD_CORE=1',
  '-DSOABI="' + python_soabi + '"',
  '-DDESKTOP_PYTHON_MODULES="' + python_module_directory + '"',
  # From upstream's patchlevel.h rather than ports/python/pyconfig.h: /usr/lib/python<version> is
  # named after the version too, and a version recorded twice would be half-updated by a submodule
  # bump. Modules/getpath.c requires VERSION to be defined.
  '-DVERSION="' + python_version + '"',
  '-DDESKTOP_PYTHON_STDLIB="' + python_stdlib_path + '"',
  # The C library is configured through feature test macros, as for toybox. _GNU_SOURCE would be
  # unsafe: it declares the glibc surface external/meson.build disables, turning missing functions
  # from compile errors into link errors.
  '-D_XOPEN_SOURCE=700',
  '-D_DEFAULT_SOURCE',
  '-D_BSD_SOURCE',
]

program_extra_c_flags += {'python': python_include_flags + python_defines}
program_extra_flags += {'python': python_include_flags + python_defines}
program_generated_headers += {'python': [python_generated[1]]}

# The extension modules built as separate objects. Py_BUILD_CORE_MODULE rather than Py_BUILD_CORE is
# upstream's setting for this case: it exposes the internal headers to a module outside the core
# image.
python_module_defines = []
foreach define : python_defines
  python_module_defines += define == '-DPy_BUILD_CORE=1' ? '-DPy_BUILD_CORE_MODULE=1' : define
endforeach

python_module_flags = python_include_flags + python_module_defines

# One line per module: its name, then its sources. meson.build compiles and links them, as it does
# the programs apps/ and services/ declare.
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

# The system libraries a module links, by their names in user_libraries, and the headers it compiles
# against. Resolved in the top-level meson.build, which reads library/ after this file.
python_module_libraries = {
  'zlib': ['zlib'],
  '_zstd': ['libzstd'],
  '_ssl': ['libssl', 'libcrypto'],
  '_hashlib': ['libcrypto'],
  '_sqlite3': ['sqlite3'],
}
python_module_includes = {
  'zlib': zlib_include,
  '_zstd': zstd_include,
  '_ssl': openssl_include,
  '_hashlib': openssl_include,
  '_sqlite3': sqlite_include,
}

# Headers a module compiles against that a target generates, so they exist before it compiles.
python_module_headers = {'_sqlite3': [sqlite_generated[1]]}

# The standard library, source and bytecode, as a directory tree. CPython cannot start without it:
# Python/frozen.c contains the import system and a few modules but not the encodings package, so an
# interpreter without it fails with "Failed to import encodings module" before running anything.
#
# meson.build installs it on the volume at the path main.c expects.
python_stdlib_directory = meson.current_build_dir() / 'python-stdlib'
python_stdlib = custom_target(
  'python-stdlib',
  input: files(python_port_root / 'stdlib.list', src_root / 'tools' / 'python-port.py'),
  output: 'python-stdlib.stamp',
  command: [
    python_port_tool,
    python_source_root,
    python_port_root,
    '--stdlib',
    python_stdlib_directory,
    '--installed',
    python_stdlib_path,
    '@OUTPUT@',
  ],
  build_by_default: true,
)

# The Py* API is exported in the interpreter's dynamic symbol table, which extension modules loaded
# later bind against. Nothing else here exports symbols; see meson.build.
exporting_programs += ['python']

tool_programs += ['python']

program_sources += {
  'ui-demo': files(
    'ui-demo/main.cpp',
    'ui-demo/drawing.cpp',
    'ui-demo/drawing_raster.cpp',
  ),
}
program_libraries += {'ui-demo': ['window', 'skia', 'drawing']}
program_schemas += {'ui-demo': ['keyboard']}
tool_programs += ['ui-demo']
package_manifests += files('ui-demo/ui-demo.json')

drawing_test = executable(
  'drawing-test',
  files(
    'ui-demo/drawing_test.cpp',
    'ui-demo/drawing.cpp',
    'ui-demo/drawing_raster.cpp',
  ),
  link_with: [drawing_host_library, skia_native_library],
  cpp_args: skia_flags + font_native_flags + first_party_warning_flags,
  native: true,
)
test('Skia drawing', drawing_test)

program_extra_flags += {
  'ui-demo': skia_public_flags,
  'TestSuite': program_extra_flags.get('TestSuite', []) + skia_public_flags + icon_include_flags + openssl_include + harfbuzz_include + icu_public_flags + sqlite_include + libogg_include + libvorbis_include + libarchive_include + [
    '-I' + opus_root / 'include',
    # What `ssh -V` reports, which the suite compares.
    '-DOPENSSH_RELEASE="' + openssh_version + '"',
  ],
}
program_generated_headers += {
  'TestSuite': program_generated_headers.get('TestSuite', []) + icon_headers + [sqlite_generated[1]],
}

program_sources += {
  'Settings': files(
    'settings/main.cpp',
    'settings/about.cpp',
    'settings/privacy.cpp',
    'settings/encryption.cpp',
    'settings/displays.cpp',
    'settings/mice.cpp',
    'settings/launcher.cpp',
    'settings/media.cpp',
    'settings/defaults.cpp',
    'settings/remotelogin.cpp',
    'settings/vpn.cpp',
  ),
}
program_libraries += {
  'Settings': ['settings', 'ui', 'window', 'skia', 'drawing', 'open', 'applications', 'locale'],
}
program_schemas += {
  'Settings': [
    'keyboard',
    'pointer',
    'policy',
    'open',
    'loader',
    'service_registry',
    'window',
    'lock',
    'vfs',
    'network',
  ],
}
program_extra_flags += {'Settings': skia_public_flags}
app_programs += ['Settings', 'Terminal']
package_manifests += files('settings/settings.json')
program_libraries += {'TestSuite': program_libraries['TestSuite'] + ['settings', 'ui']}

# The settings sources are needed because the Settings form is generated from a schema, so the test
# checking which controls a schema produces needs a registry to build one. The editor's are for a
# preview showing text.
ui_test = executable(
  'ui-test',
  files(
    'settings/controls_test.cpp',
    'files/sidebar.cpp',
    'files/trashview.cpp',
    '../library/ui/editor/control.cpp',
    '../library/ui/editor/document.cpp',
    '../library/ui/editor/emacs.cpp',
    '../library/ui/editor/session.cpp',
    '../library/ui/editor/standard.cpp',
    '../library/ui/editor/vi.cpp',
    '../library/ui/appearance.cpp',
    '../library/ui/buttons.cpp',
    '../library/ui/color.cpp',
    '../library/ui/columns.cpp',
    '../library/ui/combo.cpp',
    '../library/ui/context.cpp',
    '../library/ui/control.cpp',
    '../library/ui/controls.cpp',
    '../library/ui/faces.cpp',
    '../library/ui/files.cpp',
    '../library/ui/graph.cpp',
    '../library/ui/image.cpp',
    '../library/ui/info_window.cpp',
    '../library/ui/layout.cpp',
    '../library/ui/notice.cpp',
    '../library/ui/paint.cpp',
    '../library/ui/preview_pane.cpp',
    '../library/ui/preview_window.cpp',
    '../library/ui/renaming.cpp',
    '../library/ui/slider.cpp',
    '../library/ui/splitter.cpp',
    '../library/ui/table.cpp',
    '../library/ui/tabs.cpp',
    '../library/ui/text.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
    '../library/settings/files.cpp',
    '../library/settings/settings.cpp',
    '../library/settings/json.cpp',
    '../library/settings/registry.cpp',
    '../library/locale/locale.cpp',
  ),
  sources: icon_headers,
  native: true,
  link_with: [drawing_host_library, skia_native_library, icu_i18n_native_library],
  cpp_args: skia_flags + font_native_flags + boost_include + icon_native_flags + first_party_warning_flags + icu_public_flags + [
    '-DAPPEARANCE_SCHEMA="' + meson.project_source_root() / 'library/ui/appearance.json' + '"',
  ],
)
# The file browser writes sizes and times through liblocale, in UTC over the installed ICU data.
test('declarative controls', ui_test, env: {'ICU_DATA': icu_data_directory, 'TZ': 'UTC'})

# The editor control and its keys, driven through a tree as a window's input would.
editor_test = executable(
  'editor-test',
  files(
    '../library/ui/editor/editor_test.cpp',
    '../library/ui/editor/emacs_test.cpp',
    '../library/ui/editor/vi_test.cpp',
    '../library/ui/editor/control.cpp',
    '../library/ui/editor/document.cpp',
    '../library/ui/editor/emacs.cpp',
    '../library/ui/editor/session.cpp',
    '../library/ui/editor/standard.cpp',
    '../library/ui/editor/vi.cpp',
    '../library/ui/appearance.cpp',
    '../library/ui/buttons.cpp',
    '../library/ui/color.cpp',
    '../library/ui/columns.cpp',
    '../library/ui/combo.cpp',
    '../library/ui/context.cpp',
    '../library/ui/control.cpp',
    '../library/ui/controls.cpp',
    '../library/ui/faces.cpp',
    '../library/ui/graph.cpp',
    '../library/ui/layout.cpp',
    '../library/ui/paint.cpp',
    '../library/ui/slider.cpp',
    '../library/ui/splitter.cpp',
    '../library/ui/table.cpp',
    '../library/ui/tabs.cpp',
    '../library/ui/text.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
    '../library/settings/files.cpp',
    '../library/settings/settings.cpp',
    '../library/settings/json.cpp',
  ),
  sources: icon_headers,
  native: true,
  link_with: [drawing_host_library, skia_native_library, icu_i18n_native_library],
  cpp_args: skia_flags + font_native_flags + boost_include + icon_native_flags + first_party_warning_flags + icu_public_flags,
)
test('editor control', editor_test, env: {'ICU_DATA': icu_data_directory})

# Edits a text file in a window; see apps/editor/README.md.
program_sources += {'Editor': files('editor/main.cpp')}
program_libraries += {'Editor': ['settings', 'ui', 'window', 'skia', 'drawing', 'open']}
program_schemas += {'Editor': ['keyboard', 'pointer', 'open', 'service_registry']}
program_extra_flags += {'Editor': skia_public_flags}
app_programs += ['Editor']
package_manifests += files('editor/editor.json')

# What the machine is doing, in a window: its processes and their threads, and the processors',
# memory's, GPUs' and power's use over time; see apps/activity/README.md. It formats figures as the
# statistics tools do, with their text source.
program_sources += {
  'Activity': files('activity/main.cpp', 'activity/model.cpp', 'activity/reader.cpp') + stats_text_source,
}
program_libraries += {'Activity': ['settings', 'ui', 'window', 'skia', 'drawing', 'open']}
program_schemas += {'Activity': ['keyboard', 'pointer', 'open', 'service_registry', 'loader']}
program_extra_flags += {'Activity': skia_public_flags + stats_include_flags}
app_programs += ['Activity']
package_manifests += files('activity/activity.json')

# The shares, rates and histories Activity works out from its readings.
activity_model_test = executable(
  'activity-model-test',
  files('activity/model_test.cpp', 'activity/model.cpp') + stats_text_source + system_call_generated_headers,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_build_root() / 'common-include',
  ] + stats_include_flags + first_party_warning_flags,
)
test('activity model', activity_model_test)

# The machine's disks, and what can be done to them, in a window, through the setup library the disk
# utilities share; see apps/setup/README.md.
program_sources += {
  'Setup': files(
    'setup/main.cpp',
    'setup/disks.cpp',
    'setup/installpage.cpp',
    'setup/page.cpp',
    'setup/worker.cpp',
  ),
}
program_static_libraries += {'Setup': ['setup']}
program_libraries += {
  'Setup': ['settings', 'ui', 'window', 'skia', 'drawing', 'open', 'libcurl', 'libcrypto'],
}
program_schemas += {
  'Setup': ['keyboard', 'pointer', 'open', 'service_registry', 'volume', 'block', 'vfs', 'filesystem'],
}
program_extra_flags += {'Setup': skia_public_flags}
app_programs += ['Setup']
package_manifests += files('setup/setup.json')

# Shows pictures, films, recordings and documents in a window, one at a time, through the same pane
# and helper as a preview; see apps/viewer/README.md.
program_sources += {'Viewer': files('viewer/main.cpp', 'viewer/playlist.cpp')}
program_libraries += {
  'Viewer': ['settings', 'ui', 'window', 'skia', 'drawing', 'locale', 'open', 'applications'],
}
program_schemas += {'Viewer': ['keyboard', 'pointer', 'open', 'service_registry']}
program_extra_flags += {'Viewer': skia_public_flags}
app_programs += ['Viewer']
package_manifests += files('viewer/viewer.json')

# What a camera sees, with photos of it, and the same from a command line. See
# drivers/camera.md#the-camera-application.
camera_sources = files('camera/picture.cpp', 'camera/stream.cpp')
program_sources += {
  'Camera': files('camera/main.cpp') + camera_sources,
  'cam': files('camera/cam.cpp') + camera_sources,
}
program_libraries += {
  'Camera': ['settings', 'ui', 'window', 'skia', 'drawing', 'locale', 'open', 'libturbojpeg'],
  'cam': ['libturbojpeg'],
}
program_schemas += {
  'Camera': ['cameras', 'camera', 'keyboard', 'pointer', 'open', 'service_registry', 'logger'],
  'cam': ['cameras', 'camera', 'service_registry', 'terminal', 'logger'],
}
camera_include_flags = ['-I' + src_root / 'external' / 'libjpeg-turbo' / 'src']
program_extra_flags += {'Camera': skia_public_flags + camera_include_flags, 'cam': camera_include_flags}
app_programs += ['Camera']
tool_programs += ['cam']
package_manifests += files('camera/camera.json', 'camera/cam.json')

# Recording, muting and choosing a microphone from a command line. See services/microphones.md.
program_sources += {'mic': files('microphone/mic.cpp', 'microphone/recording.cpp')}
program_schemas += {'mic': ['microphones', 'service_registry', 'terminal', 'logger']}
tool_programs += ['mic']
package_manifests += files('microphone/mic.json')

camera_format_test = executable(
  'camera-format-test',
  files('camera/format_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('camera formats', camera_format_test)

# The order a Viewer window shows its files in.
viewer_playlist_test = executable(
  'viewer-playlist-test',
  files('viewer/playlist_test.cpp', 'viewer/playlist.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('viewer playlist', viewer_playlist_test)

# The clock a film's pictures follow.
sound_clock_test = executable(
  'sound-clock-test',
  files('previewer/soundclock_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('film clock', sound_clock_test)

# Browses folders in a window, and connects shares other machines serve, for which it takes the SMB
# client's URLs and status codes; see apps/files/README.md.
program_sources += {
  'Files': files(
    '../library/smb/status.cpp',
    '../library/smb/url.cpp',
    'files/main.cpp',
    'files/shares.cpp',
    'files/sidebar.cpp',
    'files/thumbnails.cpp',
    'files/thumbnailstore.cpp',
    'files/trashview.cpp',
    'files/volumes.cpp',
  ),
}
program_libraries += {
  'Files': ['settings', 'ui', 'window', 'skia', 'drawing', 'locale', 'open', 'libwebp'],
}
program_schemas += {
  'Files': ['keyboard', 'pointer', 'open', 'service_registry', 'smbfs', 'vfs'],
}
program_extra_flags += {'Files': skia_public_flags + libwebp_include}
app_programs += ['Files']

# The thumbnails Files keeps on disk, over folders of the build machine's.
thumbnail_store_test = executable(
  'thumbnail-store-test',
  files('files/thumbnailstore.cpp', 'files/thumbnailstore_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('thumbnail store', thumbnail_store_test)
package_manifests += files('files/files.json')

# The helper previews decode pictures in, so that Files and the Open service's file dialogs parse
# no file's contents themselves; see library/ui/files.md#previews. It has no manifest: whoever
# starts it names exactly what it may do, which is to read the one file. Its schema is the interface
# it serves on its startup channel.
capnp_schemas += {'preview': 'apps/previewer/preview.capnp'}
program_sources += {
  'Previewer': files(
    'previewer/main.cpp',
    'previewer/font.cpp',
    'previewer/pdf.cpp',
    'previewer/sound.cpp',
    'previewer/svg.cpp',
    'previewer/archive.cpp',
    'previewer/thumbnail.cpp',
    'previewer/movie.cpp',
    'previewer/extensions.cpp',
  ) + media_sources,
}
program_schemas += {'Previewer': ['preview', 'playback', 'window', 'media', 'media_extension']}
program_archives += {'Previewer': media_archives}
program_libraries += {
  'Previewer': [
    'skia',
    'drawing',
    'harfbuzz',
    'pdfium',
    'opusfile',
    'libvorbisfile',
    'libvorbis',
    'libogg',
    'libarchive',
    'expat',
    'window',
    'mediaextension',
  ] + media_libraries,
}
program_extra_flags += {
  'Previewer': skia_public_flags + harfbuzz_include + pdfium_public_include + opusfile_include + libvorbis_include + libogg_include + libarchive_include + expat_include + media_include + [
    '-I' + opus_root / 'include',
    '-I' + src_root / 'external' / 'dr_libs',
    '-I' + src_root / 'library' / 'media' / 'extension',
  ],
}
tool_programs += ['Previewer']

# The items services publish on the bar, whose interface services implement and libbar.so carries;
# see library/bar/README.md. Registered here since library/ is read after the schemas are generated.
capnp_schemas += {'baritem': 'library/bar/baritem.capnp'}

# What a control is, which automation's interface and commands' output carry; see
# library/description/README.md. Registered here for the same reason.
capnp_schemas += {'description': 'library/description/description.capnp'}

# Windows' controls as programs outside them reach them, which the toolkit serves and
# libautomation.so carries; see library/automation/README.md. Registered here for the same reason.
capnp_schemas += {'automation': 'library/automation/automation.capnp'}

program_sources += {
  'Shell': files('shell/asleep.cpp', 'shell/main.cpp', 'shell/picker.cpp', 'shell/screenshots.cpp'),
}
program_libraries += {
  'Shell': [
    'settings',
    'ui',
    'window',
    'skia',
    'drawing',
    'applications',
    'open',
    'locale',
    'bar',
    'description',
    'automation',
  ],
}
program_schemas += {
  'Shell': ['baritem', 'open', 'service_registry', 'keyboard', 'lock', 'pointer', 'power', 'window'],
}
program_extra_flags += {'Shell': skia_public_flags + icon_include_flags}
program_generated_headers += {'Shell': icon_headers}
app_programs += ['Shell']
package_manifests += files('shell/shell.json')

# Keyboard hints: which of a window's controls are labeled, their labels, and narrowing them as they
# are typed, on the build machine.
shell_hints_test = executable(
  'shell-hints-test',
  files('shell/hints_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('shell hints', shell_hints_test)

# The emoji picker's table, search, grid and choices, on the build machine.
emoji_picker_test = executable(
  'emoji-picker-test',
  files('shell/emoji_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('emoji picker', emoji_picker_test)

# A manual application-playback diagnostic through the Audio service.
program_sources += {'sound-tone': files('audio/sound-tone.cpp')}
program_schemas += {'sound-tone': ['playback', 'service_registry', 'terminal', 'logger']}
tool_programs += ['sound-tone']
package_manifests += files('audio/sound-tone.json')

# How long sound takes to be heard, and how often it was cut short. See services/audio.md.
program_sources += {'sound': files('audio/sound.cpp')}
program_schemas += {'sound': ['playback', 'service_registry', 'terminal', 'logger']}
tool_programs += ['sound']
package_manifests += files('audio/sound.json')
