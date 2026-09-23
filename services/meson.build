#############################################################
#   Desktop Services
#
#   A service is a program a manifest declared rather than a program somebody
#   launched: what it provides is named in JSON the Loader reads out of the boot
#   archive, and the Loader starts it when a caller opens one of those names.
#
#   Declarations only. The Programs section of the top-level meson.build
#   compiles and links what is named here.
#############################################################

program_sources += {
  'Loader': files(
    'loader/loader.cpp',
    'loader/image.cpp',
    'loader/dynamic.cpp',
    'loader/manifest.cpp',
    'loader/json.cpp',
  ) + boot_archive_source,
  'TestService': files('testservice/testservice.cpp'),
  # The filter is a file of its own so that what is kept and what is thrown away can be exercised on
  # the build machine, the way manifest policy and mount point naming are. Boost.JSON's one
  # implementation unit comes with it, for the configuration file.
  'Logger': files('logger/logger.cpp', 'logger/filter.cpp', 'loader/json.cpp') + boot_archive_source,
  'Volumes': files('volumes/volumes.cpp'),
  'Console': files('console/console.cpp', 'console/screen.cpp') + console_input_source,
  # Compositing and placement are files of their own so that what the screen is made of and where a
  # window goes can be exercised on the build machine, the way the console's line discipline is.
  'Compositor': files(
    'compositor/compositor.cpp',
    'compositor/scene.cpp',
    'compositor/layout.cpp',
    'compositor/seat.cpp',
  ) + compositor_frame_source,
  # One program per format -- a directory each, as every service has -- because what a program can
  # read is declared in its manifest and matched by asking it. The reading, the caching and the
  # paging are library/filesystem and are shared; fat.cpp says what the bytes mean and fatformat.cpp
  # answers the three questions the library asks.
  'FatFs': files(
    'fatfs/fatfs.cpp',
    'fatfs/fat.cpp',
    'fatfs/fatformat.cpp',
  ),
  # The copy-on-write format, which is the one this system's own volumes are: desktopfs.cpp says
  # what the bytes mean and desktopformat.cpp answers the questions the library asks. See
  # services/storage.md.
  'DesktopFs': files(
    'desktopfs/desktopfs_service.cpp',
    'desktopfs/desktopfs.cpp',
    'desktopfs/desktopformat.cpp',
  ) + lz4_source,
  # And the archive, which is a file system already in memory: its bytes are in a pageset before the
  # program starts, so a file of it is a window onto that pageset and none of the library applies.
  'ArchiveFs': files('archivefs/archivefs.cpp', 'archivefs/archive.cpp') + boot_archive_source,
  # The naming rule is a file of its own so that what a mount point is called can be exercised on
  # the build machine, the way manifest policy is.
  # The manifest parser is the Loader's, compiled again here for the reason the Device Manager
  # compiles it: the namespace has to know which programs declare a file system, and that is
  # declared in the one manifest each program already has.
  'Vfs': files(
    'vfs/vfs.cpp',
    'vfs/naming.cpp',
    'loader/manifest.cpp',
    'loader/json.cpp',
  ) + boot_archive_source,
  # The manifest parser is the Loader's, compiled again here rather than copied:
  # a driver's declaration and a service's are one schema in one file, and the
  # two readers take the keys each cares about.
  'DeviceManager': files(
    'devicemanager/devicemanager.cpp',
    'loader/manifest.cpp',
    'loader/json.cpp',
  ) + boot_archive_source + device_table_source,
  # What the machine says about itself: one place that knows where each answer lives, so that a
  # program printing one screen is written against one schema rather than four. See
  # services/stats.md.
  'Stats': files('stats/stats.cpp'),
}

# The Console draws, so it links the client half of the window system. The
# Compositor is the other side of that interface and does not: it answers the
# schema rather than calling it.
program_libraries += {
  'Console': ['window', 'font', 'skia', 'drawing'],
  'Compositor': ['font', 'skia', 'drawing', 'settings', 'gpu'],
  # A format program is the format and nothing else: the reading, the caching and
  # the paging are the library's. ArchiveFs is not here because an archive is
  # already in memory and none of that applies to it.
  'FatFs': ['filesystem'],
  'DesktopFs': ['filesystem'],
}

# Paths from the source root, because the schema's directory is also the
# --src-prefix the capnp targets are given and those are built at the top level.
#
# A schema lives with the program that serves it, except filesystem.capnp: three
# programs serve it, so it sits at the top of services/ the way drivers/ keeps
# block.capnp above the drivers that produce one.
capnp_schemas += {
  'loader': 'services/loader/loader.capnp',
  'service_registry': 'services/loader/service_registry.capnp',
  'testservice': 'services/testservice/testservice.capnp',
  'logger': 'services/logger/logger.capnp',
  'console': 'services/console/console.capnp',
  'window': 'services/compositor/window.capnp',
  'device': 'services/devicemanager/device.capnp',
  'volume': 'services/volumes/volume.capnp',
  'filesystem': 'services/filesystem.capnp',
  'vfs': 'services/vfs/vfs.capnp',
  'stats': 'services/stats/stats.capnp',
}

# Channel logging uses the logger schema. Loader and Logger send their own
# diagnostics directly to the debug port to avoid a service dependency cycle.
program_schemas += {
  'Loader': ['loader', 'service_registry', 'vfs', 'filesystem', 'device'],
  'TestService': ['testservice', 'service_registry', 'logger'],
  'Logger': ['logger', 'service_registry'],
  # vfs and filesystem are what opening a file takes, which the Console does once
  # at startup for the font its cells are drawn in.
  'Console': [
    'loader',
    'console',
    'window',
    'keyboard',
    'device',
    'service_registry',
    'logger',
    'vfs',
    'filesystem',
  ],
  # vfs and filesystem are what opening a file takes, which the Compositor does
  # once at startup for the font its caption is drawn in.
  'Compositor': [
    'window',
    'display',
    'gpu',
    'keyboard',
    'pointer',
    'device',
    'service_registry',
    'logger',
    'vfs',
    'filesystem',
  ],
  'DeviceManager': ['device', 'service_registry', 'logger'],
  'Volumes': ['volume', 'block', 'device', 'service_registry', 'logger'],
  'FatFs': ['filesystem', 'volume', 'block', 'service_registry', 'logger'],
  'DesktopFs': ['filesystem', 'volume', 'block', 'service_registry', 'logger'],
  'ArchiveFs': ['filesystem', 'service_registry', 'logger'],
  'Vfs': ['vfs', 'filesystem', 'volume', 'service_registry', 'logger'],
  'Stats': ['stats', 'vfs', 'device', 'service_registry', 'logger'],
}

# Boost is here because the Loader reads the service manifests with boost::json
# and nothing else does; putting it on every program's command line would cost
# the rest a large include tree they never reach into.
#
# The arch directory is the Loader's own: it says what an image for this machine
# looks like and which relocation types mean what. It is a directory on the
# include path rather than a relative include, so that adding an architecture
# adds a directory and changes nothing else.
# The names in the icon sets the frames and the pointer are drawn with; see icons/meson.build.
program_generated_headers += {'Compositor': icon_headers}

program_extra_flags += {
  # scene.h, layout.h and frame.h are beside the compositor. The screen's density is not here: it
  # comes from system.display.scale at startup, since there is no EDID and no other way to learn
  # how dense a screen is. See library/settings.md.
  'Compositor': [
    '-I' + meson.current_source_dir() / 'compositor',
  ] + skia_public_flags + icon_include_flags,
  'Console': skia_public_flags,
  'DeviceManager': boost_include,
  'Logger': boost_include,
  'Vfs': boost_include,
  'Loader': boost_include + [
    '-I' + meson.current_source_dir() / 'loader' / 'arch' / host_machine.cpu_family(),
  ],
}

# The Loader is what the kernel starts and what binds every other image, so it is
# the one program that cannot be bound itself.
static_programs += ['Loader']

service_programs += [
  'Loader',
  'TestService',
  'Logger',
  'Console',
  'Compositor',
  'DeviceManager',
  'Volumes',
  'FatFs',
  'DesktopFs',
  'ArchiveFs',
  'Vfs',
  'Stats',
]

# The manifests, which declare what each service program provides. They are read
# by the Loader out of the boot archive rather than compiled into anything, which
# is the point: what services exist is data.
service_manifests += files(
  'testservice/testservice.json',
  'logger/logger.json',
  'console/console.json',
  'compositor/compositor.json',
  'devicemanager/devicemanager.json',
  'volumes/volumes.json',
  'fatfs/fatfs.json',
  'desktopfs/desktopfs.json',
  'archivefs/archivefs.json',
  'vfs/vfs.json',
  'stats/stats.json',
  'power/power.json',
)

# What stops the machine, and the one interface anything else asks for a stop through. It reaches
# the firmware where there is one and the kernel where there is not, which is why it is built for
# both architectures although the Acpi service is not.
program_sources += {'Power': files('power/power.cpp')}
program_schemas += {
  'Power': [
    'power',
    'acpi',
    'window',
    'loader',
    'vfs',
    'filesystem',
    'device',
    'service_registry',
    'logger',
  ],
}
service_programs += ['Power']

# Both schemas are compiled on every architecture even though the service below is not. An interface
# has no architecture: Power describes a battery on both machines and names the shape the Acpi
# service fills in, so the generated code has to exist wherever Power does.
capnp_schemas += {'power': 'services/power/power.capnp'}
capnp_schemas += {'acpi': 'services/acpi/acpi.capnp'}

# The ACPI service, which is x86-64 alone: the aarch64 boards this runs on describe themselves with
# a devicetree the kernel reads and publish no ACPI tables at all.
#
# ACPICA is compiled here the way the kernel compiles it, from the same submodule and against the
# same generated acenv.h -- acdesktop.h takes its other branch, because KERNEL is not defined for a
# program. It is upstream's, so it is compiled without first_party_warning_flags, which is what
# program_upstream_sources is for.
if host_machine.cpu_family() == 'x86_64'
  program_sources += {
    'Acpi': files(
      'acpi/main.cpp',
      'acpi/acpi_os.cpp',
      'acpi/tables.cpp',
      'acpi/devices.cpp',
      'acpi/battery.cpp',
      'acpi/worker.cpp',
      'acpi/ec.cpp',
    ),
  }
  program_upstream_sources += {'Acpi': acpica_sources}
  program_extra_c_flags += {'Acpi': acpica_include}
  program_extra_flags += {'Acpi': acpica_include}

  # acpi.h is included by both halves of the service, and it reaches the generated acenv.h, so that
  # target has to have run before either compiles.
  program_generated_headers += {'Acpi': [acpica_acenv]}

  program_schemas += {'Acpi': ['acpi', 'power', 'device', 'service_registry', 'logger']}

  service_programs += ['Acpi']
  service_manifests += files('acpi/acpi.json')
endif

# Manifest policy is ordinary JSON and can be exercised on the build machine without booting an
# image. Compile Boost.JSON's one implementation unit beside it, exactly as Loader does.
manifest_test = executable(
  'manifest-test',
  files('loader/manifest_test.cpp', 'loader/manifest.cpp', 'loader/json.cpp'),
  native: true,
  # A manifest is declared in terms of the rights in <base/system/handle.h>, which
  # ends by including the generated calls.h -- so this needs the generator to have
  # run even though nothing here makes a system call. The two tests below reach no
  # generated header and take no edge.
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_build_root() / 'common-include',
  ] + boost_include + first_party_warning_flags,
)
test('service manifests', manifest_test)

# What a log filter keeps, which is the one part of the Logger that is a decision rather than
# plumbing. Boost.JSON's implementation unit comes with it for the system.log schema, exactly as
# above.
log_filter_test = executable(
  'log-filter-test',
  files('logger/filter_test.cpp', 'logger/filter.cpp', 'loader/json.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_build_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'logger',
  ] + boost_include + first_party_warning_flags,
)
test('log filtering', log_filter_test)

# And what a mount point is called, which is policy of the same kind and testable the same way.
naming_test = executable(
  'naming-test',
  files('vfs/naming_test.cpp', 'vfs/naming.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'vfs',
  ] + first_party_warning_flags,
)
test('mount point naming', naming_test)

# What a screen is made of, which is arithmetic over memory and needs no display to check. The
# Scene composites into an ordinary allocation and the pixels are read back.
scene_test = executable(
  'scene-test',
  files('compositor/scene_test.cpp', 'compositor/scene.cpp', 'compositor/frame.cpp'),
  link_with: [drawing_host_library, font_native_library, freetype_native_library, skia_native_library],
  sources: icon_headers,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + icon_native_flags + skia_public_flags + first_party_warning_flags,
)
test('compositing', scene_test)

# And where a window goes, which is policy of the same kind and testable the same way.
layout_test = executable(
  'layout-test',
  files('compositor/layout_test.cpp', 'compositor/layout.cpp', 'compositor/scene.cpp', 'compositor/frame.cpp'),
  link_with: [drawing_host_library, font_native_library, freetype_native_library, skia_native_library],
  sources: icon_headers,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + icon_native_flags + skia_public_flags + first_party_warning_flags,
)
test('window placement', layout_test)

# And what a window is wrapped in, which is the third: a frame is insets, a hit test and a picture,
# and none of the three needs a display to be checked.
frame_test = executable(
  'frame-test',
  files('compositor/frame_test.cpp') + compositor_frame_source,
  link_with: [drawing_host_library, font_native_library, freetype_native_library, skia_native_library],
  sources: icon_headers,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
    '-DFONT_DIRECTORY="' + meson.project_source_root() / 'fonts' + '/"',
  ] + icon_native_flags + skia_public_flags + first_party_warning_flags,
)
test('window frames', frame_test)

# And who an event goes to, which is the fourth: a seat has no schema and no display in it, so where
# a click lands is checked without either.
seat_test = executable(
  'seat-test',
  files('compositor/seat_test.cpp', 'compositor/seat.cpp', 'compositor/scene.cpp', 'compositor/frame.cpp'),
  link_with: [drawing_host_library, font_native_library, freetype_native_library, skia_native_library],
  sources: icon_headers,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + icon_native_flags + skia_public_flags + first_party_warning_flags,
)
test('input routing', seat_test)
