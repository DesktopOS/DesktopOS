#############################################################
#   Desktop Services
#
#   A service is a program declared by a manifest rather than launched
#   directly: the Loader reads the names it provides from JSON in the boot
#   archive and starts it when a caller opens one.
#
#   Declarations only. The Programs section of the top-level meson.build
#   compiles and links what is named here.
#############################################################

# desktopfs's on-disk layout, which mkdesktopfs also compiles to write an empty volume.
desktopfs_layout_source = files('desktopfs/desktopfs.cpp')

# FAT's, which mkfat compiles for the same.
fat_layout_source = files('fatfs/fat.cpp')

# desktopfs's cipher, which mkdesktopfs also compiles to write an encrypted volume and the test
# suite to check it on each architecture.
desktopfs_cipher_source = files('desktopfs/cipher.cpp')

# The slots of an encrypted volume's key area, over libcrypto, which mkdesktopfs compiles to make
# one and `lock` to open one; see services/encryption-proposal.md#the-key-area.
lock_slots_source = files('lock/slots.cpp')

# Lock's half of the TPM, sealing and unsealing through drivers/tpm, which the suite also compiles to
# check it against the TPM tools/run.py --tpm attaches; see lock.md#the-tpm.
lock_tpm_source = files('lock/tpm.cpp')

program_sources += {
  'Loader': files(
    'loader/loader.cpp',
    'loader/image.cpp',
    'loader/dynamic.cpp',
    'loader/images.cpp',
    'loader/reading.cpp',
    'loader/manifest.cpp',
    'loader/json.cpp',
  ) + boot_archive_source,
  'TestService': files('testservice/testservice.cpp'),
  # The filter is a separate file so what is kept and dropped can be tested on the build machine,
  # like manifest policy and mount point naming. Boost.JSON's implementation unit is included for
  # the configuration file.
  'Logger': files(
    'logger/logger.cpp',
    'logger/filter.cpp',
    'logger/keeper.cpp',
    'loader/json.cpp',
  ) + boot_archive_source,
  'Volumes': files('volumes/volumes.cpp', 'volumes/guidtable.cpp', 'volumes/bootentry.cpp'),
  'Terminal': files(
    'terminal/terminal.cpp',
    'terminal/reflow.cpp',
    'terminal/screen.cpp',
    'terminal/table.cpp',
    'terminal/tables.cpp',
    'terminal/transcript.cpp',
    'terminal/findbar.cpp',
    'terminal/outputs.cpp',
    'terminal/picking.cpp',
    'terminal/popupmenu.cpp',
  ) + terminal_input_source + terminal_discipline_source,
  # Compositing and placement are separate files so the screen contents and window placement can be
  # tested on the build machine, like the terminal's line discipline.
  'Compositor': files(
    'compositor/compositor.cpp',
    'compositor/gpu-backend.cpp',
    'compositor/scene.cpp',
    'compositor/layout.cpp',
    'compositor/floating.cpp',
    'compositor/workspaces.cpp',
    'compositor/workspace-file.cpp',
    'compositor/restores.cpp',
    'compositor/clipboard-pins.cpp',
    'compositor/seat.cpp',
    'compositor/idle.cpp',
    'compositor/gestures.cpp',
    'compositor/touchscreen.cpp',
    'compositor/pointer-acceleration.cpp',
    'compositor/wallpaper.cpp',
    'compositor/profile.cpp',
  ) + compositor_frame_source,
  # One program per format, each in its own directory like every service, since the file systems a
  # program reads are declared in its manifest and probed. Reading, caching and paging are shared in
  # library/filesystem; fat.cpp interprets the bytes and fatformat.cpp answers the library's three
  # questions.
  'FatFs': files(
    'fatfs/fatfs.cpp',
    'fatfs/fatformat.cpp',
  ) + fat_layout_source,
  # The copy-on-write format used by this system's own volumes: desktopfs.cpp interprets the bytes
  # and desktopformat.cpp answers the library's questions. See services/storage.md.
  'DesktopFs': files(
    'desktopfs/desktopfs_service.cpp',
    'desktopfs/desktopformat.cpp',
    'desktopfs/scrub.cpp',
    'desktopfs/power.cpp',
    'desktopfs/repair.cpp',
    'desktopfs/convert.cpp',
    'desktopfs/send.cpp',
    'desktopfs/receive.cpp',
    'desktopfs/stream.cpp',
  ) + desktopfs_layout_source + desktopfs_cipher_source + lz4_source,
  # The archive, a file system already in memory: its bytes are in a pageset before the program
  # starts, so a file is a window onto that pageset and the library is not needed.
  'ArchiveFs': files('archivefs/archivefs.cpp', 'archivefs/archive.cpp') + boot_archive_source,
  # Temporary files, a file system in memory with no device: a file is an anonymous pageset, so like
  # the archive it neither reads nor pages and the library is not needed. See services/files.md.
  'TmpFs': files('tmpfs/tmpfs.cpp'),
  # /dev and /etc, the names POSIX programs look for, made from services' state or forwarded to
  # fixed files on the system volume. See services/files.md#posix-names.
  'PosixFs': files('posixfs/posixfs.cpp'),
  # The naming and user volume rules are separate files so they can be tested on the build machine,
  # like manifest policy. The Loader's manifest parser is compiled again here, as the Device Manager
  # does, since the namespace needs to know which programs declare a file system, which each
  # program's manifest says.
  'Vfs': files(
    'vfs/vfs.cpp',
    'vfs/naming.cpp',
    'vfs/uservolume.cpp',
    'loader/manifest.cpp',
    'loader/json.cpp',
  ) + boot_archive_source,
  # The Loader's manifest parser, compiled again rather than copied: drivers and services share one
  # manifest schema, and each reader takes the keys it needs.
  'DeviceManager': files(
    'devicemanager/devicemanager.cpp',
    'loader/manifest.cpp',
    'loader/json.cpp',
  ) + boot_archive_source + device_table_source,
  # Machine statistics: one place that knows where each answer lives, so a program printing one
  # screen uses one schema rather than four. See services/stats.md.
  'Stats': files('stats/stats.cpp'),
}

# The Terminal draws, so it links the window client library, and takes its font from the appearance
# settings through the UI library. The Compositor implements the other side of that interface and
# does not link the window library.
program_libraries += {
  'Terminal': ['window', 'skia', 'drawing', 'settings', 'description', 'ui', 'open'],
  'Compositor': ['window', 'skia', 'drawing', 'settings', 'ui', 'gpu', 'applications', 'bar', 'open'],
  # A format program contains only the format; reading, caching and paging come from the library.
  # ArchiveFs is absent since an archive is already in memory.
  'FatFs': ['filesystem'],
  'DesktopFs': ['filesystem'],
}

# Paths from the source root, since the schema directory is also the --src-prefix for the capnp
# targets, which are built at the top level.
#
# Schemas live with the program that serves them, except filesystem.capnp: several programs serve
# it, so it sits at the top of services/, as drivers/ keeps block.capnp above the drivers
# implementing it.
capnp_schemas += {
  'loader': 'services/loader/loader.capnp',
  'service_registry': 'services/loader/service_registry.capnp',
  'testservice': 'services/testservice/testservice.capnp',
  'logger': 'services/logger/logger.capnp',
  'terminal': 'services/terminal/terminal.capnp',
  'window': 'services/compositor/window.capnp',
  # Imported by window and by the bar's baritem; see services/status.md.
  'status': 'library/window/status.capnp',
  'restore': 'library/window/restore.capnp',
  'device': 'services/devicemanager/device.capnp',
  'volume': 'services/volumes/volume.capnp',
  'filesystem': 'services/filesystem.capnp',
  'vfs': 'services/vfs/vfs.capnp',
  'stats': 'services/stats/stats.capnp',
}

# Channel logging uses the logger schema. Loader and Logger send their own
# diagnostics directly to the debug port to avoid a service dependency cycle.
program_schemas += {
  'Loader': [
    'loader',
    'service_registry',
    'vfs',
    'filesystem',
    'device',
    'logger',
    'power',
    'crashreporter',
  ],
  'TestService': ['testservice', 'service_registry', 'logger'],
  'Logger': ['logger', 'service_registry'],
  # vfs and filesystem are needed to open a file, which the Terminal does for its cell font, at startup
  # and again when the appearance names another family.
  'Terminal': [
    'loader',
    'open',
    'window',
    'keyboard',
    'device',
    'service_registry',
    'logger',
    'vfs',
    'filesystem',
  ],
  # vfs and filesystem are needed to open a file, which the Compositor does at startup for its caption
  # font and its settings, and again when system.appearance names another caption font.
  # acpi and power for firmware/0, which reports some laptops' brightness keys. open to give a
  # program the files dropped on its window. crashreporter to say that the GPU failed.
  'Compositor': [
    'window',
    'crashreporter',
    'policy',
    'open',
    'baritem',
    'playback',
    'microphones',
    'display',
    'acpi',
    'gpio',
    'power',
    'gpu',
    'keyboard',
    'pointer',
    'touchpad',
    'touchscreen',
    'device',
    'service_registry',
    'logger',
    'vfs',
    'filesystem',
  ],
  'DeviceManager': ['device', 'acpi', 'gpio', 'power', 'filesystem', 'vfs', 'service_registry', 'logger'],
  'Volumes': ['volume', 'block', 'device', 'service_registry', 'logger'],
  'FatFs': ['filesystem', 'volume', 'block', 'service_registry', 'logger'],
  'DesktopFs': ['filesystem', 'volume', 'block', 'service_registry', 'logger', 'power'],
  'ArchiveFs': ['filesystem', 'service_registry', 'logger'],
  'TmpFs': ['filesystem', 'service_registry', 'logger'],
  'PosixFs': ['filesystem', 'terminal', 'vfs', 'time', 'network', 'service_registry', 'logger'],
  'Vfs': ['vfs', 'filesystem', 'volume', 'block', 'service_registry', 'logger'],
  'Stats': ['stats', 'sensors', 'vfs', 'device', 'gpu', 'network', 'service_registry', 'logger'],
}

# The icon names for the frame pictures and the pointer; see icons/meson.build.
program_generated_headers += {'Compositor': icon_headers}

program_extra_flags += {
  # scene.h, layout.h and frame.h are beside the compositor.
  'Compositor': [
    '-I' + meson.current_source_dir() / 'compositor',
  ] + skia_public_flags + icon_include_flags,
  'Terminal': skia_public_flags,
  # Only the programs that read manifests or settings JSON get Boost's include tree.
  #
  # The Loader's arch directory describes this architecture's image format and relocation types. It
  # is on the include path rather than included relatively, so adding an architecture means adding a
  # directory.
  'DeviceManager': boost_include,
  'Logger': boost_include,
  'Vfs': boost_include,
  'Loader': boost_include + [
    '-I' + meson.current_source_dir() / 'loader' / 'arch' / host_machine.cpu_family(),
  ],
}

# The Loader is started by the kernel and binds every other image, so it cannot itself be
# dynamically linked.
static_programs += ['Loader']

service_programs += [
  'Loader',
  'Logger',
  'Terminal',
  'Compositor',
  'DeviceManager',
  'Volumes',
  'FatFs',
  'DesktopFs',
  'ArchiveFs',
  'TmpFs',
  'PosixFs',
  'Vfs',
  'Stats',
]

# The manifests declaring what each service provides and uses. The Loader reads them from
# /Desktop/Manifests rather than having them compiled in, so the set of services is data.
# Applications' manifests join them there; see apps/meson.build.
package_manifests += files(
  'logger/logger.json',
  'terminal/terminal.json',
  'compositor/compositor.json',
  'devicemanager/devicemanager.json',
  'volumes/volumes.json',
  'fatfs/fatfs.json',
  'desktopfs/desktopfs.json',
  'archivefs/archivefs.json',
  'tmpfs/tmpfs.json',
  'posixfs/posixfs.json',
  'vfs/vfs.json',
  'stats/stats.json',
  'power/power.json',
  'time/time.json',
)

# The service the suite checks the Loader's service handling against. Its manifest grants it most
# system rights, so the test media alone install it.
test_service_programs += ['TestService']
test_package_manifests += files('testservice/testservice.json')

# Shuts down the machine, and is the one interface for requesting it. It uses the firmware where
# there is one and the kernel otherwise, so it is built for both architectures although the Acpi
# service is not.
program_sources += {'Power': files('power/power.cpp')}
program_schemas += {
  'Power': [
    'power',
    'lock',
    'vms',
    'acpi',
    'gpio',
    'window',
    'loader',
    'vfs',
    'filesystem',
    'device',
    'service_registry',
    'logger',
    'baritem',
  ],
}
program_libraries += {'Power': ['settings', 'bar']}
service_programs += ['Power']

power_item_test = executable(
  'power-item-test',
  files('power/item_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + src_root / 'common-include',
    '-I' + src_root / 'user-include',
  ] + first_party_warning_flags,
)
test('bar battery', power_item_test)

# Both schemas are compiled on every architecture even though the service below is not. Interfaces
# have no architecture: Power describes batteries on both machines using the types the Acpi service
# fills in, so the generated code must exist wherever Power does.
capnp_schemas += {'power': 'services/power/power.capnp'}

# Opens programs as themselves and gives them the files a person chooses for them; see open.md. Its
# file dialogs are the UI library's, drawn in a dialog of the caller's window.
program_sources += {'Opener': files('open/open.cpp', 'open/chooser.cpp')}
program_schemas += {
  'Opener': [
    'open',
    'ssh',
    'crashreporter',
    'vms',
    'loader',
    'window',
    'keyboard',
    'pointer',
    'vfs',
    'filesystem',
    'service_registry',
    'logger',
  ],
}
program_libraries += {
  'Opener': ['applications', 'open', 'settings', 'ui', 'window', 'skia', 'drawing', 'locale'],
}
program_extra_flags += {'Opener': skia_public_flags}
service_programs += ['Opener']
package_manifests += files('open/opener.json')
capnp_schemas += {'open': 'services/open/open.capnp'}

# The Open service's helper, which reads files' contents for their types so the service parses none
# of it, started restricted to those files; see open.md#the-sniffer. It has no manifest: the service
# names exactly what it may do at each start.
program_sources += {'Sniffer': files('open/sniffer.cpp')}
program_schemas += {'Sniffer': ['open']}
program_libraries += {'Sniffer': ['applications', 'open']}
tool_programs += ['Sniffer']

# Keeps what a person approved applications to do and the files they chose for them, and asks them
# on the trusted path; see policy.md. It reads bundles' manifests with the Loader's parser, compiled
# again here, draws its review sheets with the UI library in the compositor's trusted window, and
# stamps bundles with libcrypto's SHA-256.
program_sources += {
  'Policy': files(
    'policy/policy.cpp',
    'policy/approvals.cpp',
    'policy/entries.cpp',
    'policy/recents.cpp',
    'policy/restores.cpp',
    'policy/folders.cpp',
    'policy/keyanswers.cpp',
    'policy/allowsheet.cpp',
    'policy/keysheet.cpp',
    'policy/pairingsheet.cpp',
    'policy/proposals.cpp',
    'policy/remoteitem.cpp',
    'policy/remotelogin.cpp',
    'policy/sheet.cpp',
    'policy/stamp.cpp',
    'ssh/publickey.cpp',
    'keys/wire.cpp',
    'loader/manifest.cpp',
    'loader/json.cpp',
  ),
}
program_schemas += {
  'Policy': [
    'policy',
    'baritem',
    'keys',
    'ssh',
    'open',
    'loader',
    'window',
    'keyboard',
    'pointer',
    'vfs',
    'filesystem',
    'service_registry',
    'logger',
  ],
}
program_libraries += {'Policy': ['bar', 'settings', 'ui', 'window', 'skia', 'drawing', 'libcrypto']}
program_extra_flags += {'Policy': skia_public_flags + boost_include + openssl_include}
service_programs += ['Policy']
package_manifests += files('policy/policy.json')

# The lock screen, and the person's password, set on the trusted path and kept in the user
# volume's key area; see lock.md. Named apart from the `lock` command, which a build directory on a
# volume that ignores case could not otherwise hold beside it.
program_sources += {'LockScreen': files('lock/service.cpp') + lock_slots_source + lock_tpm_source}
program_schemas += {
  'LockScreen': [
    'lock',
    'power',
    'device',
    'tpm',
    'window',
    'keyboard',
    'pointer',
    'vfs',
    'filesystem',
    'service_registry',
    'logger',
  ],
}
program_libraries += {
  'LockScreen': ['settings', 'ui', 'window', 'skia', 'drawing', 'locale', 'libcrypto'],
}
program_extra_flags += {'LockScreen': skia_public_flags + openssl_include}
service_programs += ['LockScreen']
package_manifests += files('lock/lockscreen.json')
capnp_schemas += {'lock': 'services/lock/lock.capnp'}
capnp_schemas += {'policy': 'services/policy/policy.capnp'}

# Lets other computers log in while Remote Login is on; see ssh.md. What speaks SSH is OpenSSH's, in
# programs of its own and in the check of a signature, which ports/openssh builds.
program_sources += {
  'SshServer': files(
    'keys/wire.cpp',
    'ssh/connection.cpp',
    'ssh/guard.cpp',
    'ssh/server.cpp',
  ),
}
program_schemas += {
  'SshServer': [
    'ssh',
    'network',
    'open',
    'keys',
    'policy',
    'power',
    'loader',
    'vfs',
    'filesystem',
    'service_registry',
    'logger',
  ],
}
program_libraries += {'SshServer': ['settings', 'libcrypto', 'zlib']}
service_programs += ['SshServer']
package_manifests += files('ssh/sshserver.json')
capnp_schemas += {'ssh': 'services/ssh/ssh.capnp'}

# Keeps the person's keys and uses them for programs, speaking the ssh-agent protocol on
# /dev/ssh-agent and the Keys interface for the rest; see keys.md. libcrypto signs.
program_sources += {
  'KeyAgent': files(
    'keys/keys.cpp',
    'keys/agent.cpp',
    'keys/applicationkey.cpp',
    'keys/keeper.cpp',
    'keys/sshkey.cpp',
    'keys/wire.cpp',
    'keys/store.cpp',
  ) + smb_ntlm_sources,
}
program_schemas += {
  'KeyAgent': ['keys', 'policy', 'open', 'loader', 'service_registry', 'logger', 'lock'],
}
program_libraries += {'KeyAgent': ['settings', 'libcrypto']}
program_extra_flags += {'KeyAgent': openssl_include}
service_programs += ['KeyAgent']
package_manifests += files('keys/keyagent.json')
capnp_schemas += {'keys': 'services/keys/keys.capnp'}

# Mounts shares other machines serve over SMB under /Volumes, through the SMB client and the file
# system library, logging on with the key agent; see smb.md.
program_sources += {'SmbFs': files('smbfs/smbfs.cpp', 'smbfs/format.cpp') + smb_sources}
program_schemas += {
  'SmbFs': ['smbfs', 'filesystem', 'vfs', 'keys', 'network', 'service_registry', 'logger'],
}
program_libraries += {'SmbFs': ['filesystem', 'libcrypto', 'settings']}
program_extra_flags += {'SmbFs': openssl_include}
service_programs += ['SmbFs']
package_manifests += files('smbfs/smbfs.json')
capnp_schemas += {'smbfs': 'services/smbfs/smbfs.capnp'}

# Publishes the system's time zone for every program's C library; see time.md.
program_sources += {'Time': files('time/time.cpp')}
program_schemas += {'Time': ['time', 'vfs', 'filesystem', 'service_registry', 'logger']}
program_libraries += {'Time': ['settings']}
service_programs += ['Time']
capnp_schemas += {'time': 'services/time/time.capnp'}

# Names where every thread of a crashed process was, logs it and writes its reports; see crashreporter.md.
crashreporter_portable_sources = files(
  'crashreporter/frames.cpp',
  'crashreporter/item.cpp',
  'crashreporter/minidump.cpp',
  'crashreporter/record.cpp',
  'crashreporter/symbols.cpp',
)
program_sources += {
  'CrashReporter': crashreporter_portable_sources + files('crashreporter/capture.cpp', 'crashreporter/crashreporter.cpp'),
}
program_schemas += {
  'CrashReporter': ['crashreporter', 'baritem', 'loader', 'service_registry', 'logger', 'window'],
}
program_libraries += {'CrashReporter': ['bar']}
# GWP-ASan's headers, for what the guarded heap's allocator keeps; see capture.cpp.
program_extra_flags += {'CrashReporter': ['-I' + llvm_compiler_rt / 'lib']}
service_programs += ['CrashReporter']
package_manifests += files('crashreporter/crashreporter.json')

# The meters on the bar: the processors', memory's and GPU's use as graphs, read and reckoned with
# Activity's reader and model so the bar and the window agree, and formatted as the statistics tools
# do. See services/meters.md.
meters_include_flags = ['-I' + src_root / 'apps' / 'activity', '-I' + src_root / 'apps' / 'stats']
meters_shared_sources = files('../apps/activity/model.cpp', '../apps/stats/text.cpp')
program_sources += {
  'Meters': files('meters/meters.cpp', 'meters/item.cpp', '../apps/activity/reader.cpp') + meters_shared_sources,
}
program_schemas += {'Meters': ['baritem', 'open', 'service_registry', 'logger']}
program_libraries += {'Meters': ['settings', 'bar']}
program_extra_flags += {'Meters': meters_include_flags}
service_programs += ['Meters']
package_manifests += files('meters/meters.json')

# The Media service, which starts media extensions for Previewer, each restricted to the channel it
# serves. See services/media.md.
capnp_schemas += {'media': 'services/media/media.capnp'}
program_sources += {'Media': files('media/media.cpp')}
program_schemas += {'Media': ['media', 'loader', 'service_registry', 'logger']}
program_libraries += {'Media': ['applications', 'settings']}
service_programs += ['Media']
package_manifests += files('media/media.json')

# Linux in a virtual machine: VmManager, the VmWorker it starts for the guest, and the
# `linux` command; see vms.md. VmWorker runs guests of its own architecture, and has no
# manifest: the service names exactly what it may do at each start.
capnp_schemas += {'vms': 'services/vms/vms.capnp'}
program_sources += {
  'VmManager': files(
    'vms/vmmanager.cpp',
    'vms/commands.cpp',
    'vms/controllers.cpp',
    'vms/volume.cpp',
    'vms/docker.cpp',
    'vms/guests.cpp',
    'vms/servers.cpp',
  ),
}
program_schemas += {
  'VmManager': [
    'vms',
    'device',
    'filesystem',
    'vfs',
    'policy',
    'open',
    'loader',
    'window',
    'service_registry',
    'logger',
  ],
}
program_libraries += {'VmManager': ['applications', 'filesystem', 'settings']}
service_programs += ['VmManager']
package_manifests += files('vms/vmmanager.json')
program_sources += {'linux': files('vms/linux.cpp', 'vms/programs.cpp')}
program_schemas += {'linux': ['vms', 'service_registry', 'logger']}
program_libraries += {'linux': ['settings']}
tool_programs += ['linux']
worker_sources = files(
  'vms/worker/aperture.cpp',
  'vms/worker/applications.cpp',
  'vms/worker/balloon.cpp',
  'vms/worker/bridge.cpp',
  'vms/worker/controllers.cpp',
  'vms/worker/devices.cpp',
  'vms/worker/exchange.cpp',
  'vms/worker/disk.cpp',
  'vms/worker/files.cpp',
  'vms/worker/gpu.cpp',
  'vms/worker/holding.cpp',
  'vms/worker/hotplug.cpp',
  'vms/worker/machine.cpp',
  'vms/worker/main.cpp',
  'vms/worker/memory.cpp',
  'vms/worker/saving.cpp',
  'vms/worker/sockets.cpp',
  'vms/worker/sound.cpp',
  'vms/worker/tray.cpp',
  'vms/worker/virtio.cpp',
  'vms/worker/watcher.cpp',
  'vms/worker/window.cpp',
) + files('../drivers/hid/report.cpp')
if host_machine.cpu_family() == 'x86_64'
  worker_sources += files(
    'vms/worker/decode.cpp',
    'vms/worker/identity.cpp',
    'vms/worker/ioapic.cpp',
    'vms/worker/x86_64.cpp',
  )
else
  worker_sources += files(
    'vms/worker/aarch64.cpp',
    'vms/worker/distributor.cpp',
    'vms/worker/fdt.cpp',
  )
endif
program_sources += {'VmWorker': worker_sources}
program_schemas += {
  'VmWorker': [
    'vms',
    'device',
    'filesystem',
    'gpu',
    'hid',
    'open',
    'playback',
    'power',
    'window',
    'service_registry',
    'vfs',
    'baritem',
    'logger',
  ],
}
program_libraries += {'VmWorker': ['window', 'applications', 'bar']}
program_generated_headers += {'VmWorker': icon_headers}
tool_programs += ['VmWorker']

# What a guest's processors say they are, for hosts of every kind.
guest_identity_test = executable(
  'guest-identity-test',
  files('vms/worker/identity_test.cpp', 'vms/worker/identity.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('guest processor identity', guest_identity_test)

guest_places_test = executable(
  'guest-places-test',
  files('vms/worker/places_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + src_root / 'common-include',
    '-I' + src_root / 'user-include',
  ] + first_party_warning_flags,
)
test('Linux\'s files on the host', guest_places_test)

isolated_guests_test = executable(
  'isolated-guests-test',
  files('vms/guests_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + src_root / 'common-include',
    '-I' + src_root / 'user-include',
  ] + first_party_warning_flags,
)
test('isolated guests', isolated_guests_test)

guest_authority_test = executable(
  'guest-authority-test',
  files('vms/authority_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + src_root / 'common-include',
    '-I' + src_root / 'user-include',
  ] + first_party_warning_flags,
)
test('commands for Linux', guest_authority_test)

meters_item_test = executable(
  'meters-item-test',
  files('meters/item_test.cpp', 'meters/item.cpp') + meters_shared_sources + system_call_generated_headers,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + src_root / 'common-include',
    '-I' + meson.project_build_root() / 'common-include',
    '-I' + src_root / 'user-include',
  ] + meters_include_flags + first_party_warning_flags,
)
test('bar meters', meters_item_test)
capnp_schemas += {'crashreporter': 'services/crashreporter/crashreporter.capnp'}

# The system's interface headers, and their generated .calls.h, describe the reports and registers
# it reads, and <bar/item.h> the item; nothing here makes a call.
crashreporter_test = executable(
  'crashreporter-test',
  crashreporter_portable_sources + files('crashreporter/crashreporter_test.cpp') + system_call_generated_headers,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + src_root / 'common-include',
    '-I' + meson.project_build_root() / 'common-include',
    '-I' + src_root / 'user-include',
  ] + first_party_warning_flags,
)
test('crash reporter', crashreporter_test)
capnp_schemas += {'acpi': 'services/acpi/acpi.capnp'}

# The ACPI service, x86-64 only: an aarch64 machine describes itself with a devicetree, which the
# Devicetree service reads.
#
# ACPICA is compiled as the kernel compiles it, from the same submodule and against the same
# generated acenv.h; acdesktop.h takes its other branch, since KERNEL is not defined for a program.
# It is upstream code, so it is compiled without first_party_warning_flags via
# program_upstream_sources.
if host_machine.cpu_family() == 'x86_64'
  program_sources += {
    'Acpi': files(
      'acpi/main.cpp',
      'acpi/acpi_os.cpp',
      'acpi/tables.cpp',
      'acpi/devices.cpp',
      'acpi/battery.cpp',
      'acpi/lid.cpp',
      'acpi/video.cpp',
      'acpi/worker.cpp',
      'acpi/ec.cpp',
      'acpi/processor.cpp',
      'acpi/sleep.cpp',
      'acpi/pmc.cpp',
      'acpi/pci.cpp',
      'acpi/hidevents.cpp',
      'acpi/dellkeys.cpp',
      'acpi/sensors.cpp',
      'acpi/wirelessbutton.cpp',
      'acpi/variables.cpp',
    ),
  }
  program_upstream_sources += {'Acpi': acpica_sources}
  program_extra_c_flags += {'Acpi': acpica_include}
  program_extra_flags += {'Acpi': acpica_include}

  # acpi.h is included by both halves of the service and includes the generated acenv.h, so that
  # target must run before either compiles.
  program_generated_headers += {'Acpi': [acpica_acenv]}

  program_schemas += {
    'Acpi': ['acpi', 'gpio', 'power', 'device', 'sensors', 'service_registry', 'logger'],
  }

  service_programs += ['Acpi']
  package_manifests += files('acpi/acpi.json')
endif

# The Devicetree service, its counterpart on aarch64. Its answers about the tree are a file of their
# own so they can be tested on the build machine, of either architecture.
capnp_schemas += {'devicetree': 'services/devicetree/devicetree.capnp'}
if host_machine.cpu_family() == 'aarch64'
  program_sources += {
    'Devicetree': files(
      'devicetree/main.cpp',
      'devicetree/powerchip.cpp',
      'devicetree/tree.cpp',
    ) + devicetree_source,
  }
  program_schemas += {
    'Devicetree': ['devicetree', 'gpio', 'device', 'service_registry', 'logger'],
  }
  service_programs += ['Devicetree']
  package_manifests += files('devicetree/devicetree.json')
endif

devicetree_tree_test = executable(
  'devicetree-tree-test',
  files(
    'devicetree/tree_test.cpp',
    'devicetree/powerchip.cpp',
    'devicetree/tree.cpp',
  ) + devicetree_source,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'common',
  ] + first_party_warning_flags,
)
test('devicetree devices', devicetree_tree_test)

# Manifest policy is ordinary JSON and can be tested on the build machine without booting an image.
# Boost.JSON's implementation unit is compiled beside it, as for the Loader.
manifest_test = executable(
  'manifest-test',
  files('loader/manifest_test.cpp', 'loader/manifest.cpp', 'loader/json.cpp'),
  native: true,
  # Manifests use the rights in <base/system/handle.h>, which includes the generated handle.calls.h, so the
  # generator must run first even though nothing here makes a system call. The two tests below
  # include no generated header and need no dependency.
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + generated_include,
    '-I' + meson.project_source_root() / 'user-include',
  ] + boost_include + first_party_warning_flags,
)
test('service manifests', manifest_test)

# When the Loader gives up on a service that keeps failing, and how long it waits between restarts.
failures_test = executable(
  'failures-test',
  files('loader/failures_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('service failures', failures_test)

# How the Loader reads a #! line and maps /bin and /usr/bin to the system's programs.
interpreter_test = executable(
  'interpreter-test',
  files('loader/interpreter_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + meson.project_source_root() / 'user-include'] + first_party_warning_flags,
)
test('loader interpreter lines', interpreter_test)

# The same parser run over every manifest the build installs; the top-level meson.build makes the
# images depend on it, so a mistake fails the build rather than the boot.
manifest_check = executable(
  'manifest-check',
  files(
    'loader/manifest_check.cpp',
    'loader/manifest.cpp',
    'loader/json.cpp',
    '../library/applications/types.cpp',
  ),
  native: true,
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + generated_include,
    '-I' + meson.project_source_root() / 'user-include',
  ] + boost_include + first_party_warning_flags,
)

# The log filter, the one part of the Logger that makes decisions. Boost.JSON's implementation unit
# is included for the system.log schema, as above.
log_filter_test = executable(
  'log-filter-test',
  files('logger/filter_test.cpp', 'logger/filter.cpp', 'loader/json.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + generated_include,
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'logger',
  ] + boost_include + first_party_warning_flags,
)
test('log filtering', log_filter_test)

# The recent documents the Policy service keeps for applications, tested the same way, with the
# settings library's JSON, which the service saves them in.
recents_test = executable(
  'recents-test',
  files(
    'policy/recents_test.cpp',
    'policy/recents.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
    '../library/settings/json.cpp',
  ),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
  ] + boost_include + first_party_warning_flags,
)
test('policy recent documents', recents_test)

# The records of how programs come back to their windows, tested the same way.
restores_test = executable(
  'restores-test',
  files(
    'policy/restores_test.cpp',
    'policy/restores.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
    '../library/settings/json.cpp',
  ),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
  ] + boost_include + first_party_warning_flags,
)
test('policy restore records', restores_test)

# The folders the Policy service keeps for applications, tested the same way.
folders_test = executable(
  'folders-test',
  files(
    'policy/folders_test.cpp',
    'policy/folders.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
    '../library/settings/json.cpp',
  ),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
  ] + boost_include + first_party_warning_flags,
)
test('policy folders', folders_test)

# The launch entries applications keep for themselves, kept by the Policy service, tested with the
# Loader's manifest parser, whose format they share with manifests' launch entries.
entries_test = executable(
  'entries-test',
  files(
    'policy/entries_test.cpp',
    'policy/entries.cpp',
    'loader/manifest.cpp',
    'loader/json.cpp',
  ),
  native: true,
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + generated_include,
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'loader',
  ] + boost_include + first_party_warning_flags,
)
test('policy entries', entries_test)

# What a person approved for applications, kept by the Policy service, tested the same way, with
# the Loader's manifest rules, which say what a person is asked about. The settings library's
# json.cpp compiles Boost.JSON's implementation for both.
approvals_test = executable(
  'approvals-test',
  files(
    'policy/approvals_test.cpp',
    'policy/approvals.cpp',
    'loader/manifest.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
    '../library/settings/json.cpp',
  ),
  native: true,
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + generated_include,
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'loader',
  ] + boost_include + first_party_warning_flags,
)
test('policy approvals', approvals_test)

# What a person answered about their keys, kept by the Policy service, tested the same way.
key_answers_test = executable(
  'key-answers-test',
  files(
    'policy/keyanswers_test.cpp',
    'policy/keyanswers.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
    '../library/settings/json.cpp',
  ),
  native: true,
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + generated_include,
    '-I' + meson.project_source_root() / 'user-include',
  ] + boost_include + first_party_warning_flags,
)
test('policy key answers', key_answers_test)

# The settings a program proposes to change, which the Policy service asks a person about, tested the
# same way with the settings library.
proposals_test = executable(
  'proposals-test',
  files(
    'policy/proposals_test.cpp',
    'policy/proposals.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
    '../library/settings/files.cpp',
    '../library/settings/settings.cpp',
    '../library/settings/json.cpp',
    '../library/settings/registry.cpp',
  ),
  native: true,
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + generated_include,
    '-I' + meson.project_source_root() / 'user-include',
  ] + boost_include + first_party_warning_flags,
)
test('policy proposed settings', proposals_test)

# Whose connections the SSH server answers and what logs a client in, tested the same way.
ssh_guard_test = executable(
  'ssh-guard-test',
  files('keys/wire.cpp', 'ssh/guard.cpp', 'ssh/guard_test.cpp'),
  native: true,
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + generated_include,
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('ssh guard', ssh_guard_test)

# Who may log in from another computer, kept by the Policy service, and the public keys a person
# gives it, tested the same way.
remote_login_test = executable(
  'remote-login-test',
  files(
    'policy/remotelogin_test.cpp',
    'policy/remoteitem.cpp',
    'policy/remotelogin.cpp',
    'ssh/publickey.cpp',
    'keys/wire.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
    '../library/settings/json.cpp',
  ),
  native: true,
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + generated_include,
    '-I' + meson.project_source_root() / 'user-include',
  ] + boost_include + first_party_warning_flags,
)
test('policy remote login', remote_login_test)

# The records the key agent keeps and how it names keys, tested the same way.
key_store_test = executable(
  'key-store-test',
  files(
    'keys/store_test.cpp',
    'keys/store.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
    '../library/settings/json.cpp',
  ),
  native: true,
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + generated_include,
    '-I' + meson.project_source_root() / 'user-include',
  ] + boost_include + first_party_warning_flags,
)
test('key store', key_store_test)

# Mount point naming, policy tested the same way.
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

# Choosing the user volume, the same way.
uservolume_test = executable(
  'uservolume-test',
  files('vfs/uservolume_test.cpp', 'vfs/uservolume.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'vfs',
  ] + first_party_warning_flags,
)
test('user volume choice', uservolume_test)

# What the partition layer writes to a GUID partition table, done to an image on the build machine
# for tools/guidtable_test.py to check against tools/gpt.py.
guidtable_tool = executable(
  'guidtable-tool',
  files('volumes/guidtable_test.cpp', 'volumes/guidtable.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'volumes',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test(
  'partition tables laid out, taken and restored',
  libc_python,
  args: [files('../tools/guidtable_test.py'), guidtable_tool],
)

# What the partition layer makes of the firmware's boot entries, and how it adds one.
bootentry_test = executable(
  'bootentry-test',
  files('volumes/bootentry_test.cpp', 'volumes/bootentry.cpp', 'volumes/guidtable.cpp') + system_call_generated_headers,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'volumes',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.project_source_root() / 'common-include',
  ] + first_party_warning_flags,
)
test('boot entries', bootentry_test)

# The empty volume mkdesktopfs writes on the running system, written here on the build machine for
# tools/emptyvolume_test.py to compare with what tools/mkdesktopfs.py writes and to check with its
# reader.
emptyvolume_test = executable(
  'emptyvolume-test',
  files('desktopfs/emptyvolume_test.cpp') + desktopfs_layout_source + desktopfs_cipher_source,
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
# The empty volume mkfat writes, for tools/fatvolume_test.py to read back and have mtools use.
fatvolume_tool = executable(
  'fatvolume-tool',
  files('fatfs/emptyvolume_test.cpp') + fat_layout_source,
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + meson.project_source_root() / 'user-include'] + first_party_warning_flags,
)
test(
  'FAT empty volume',
  libc_python,
  args: [files('../tools/fatvolume_test.py'), fatvolume_tool],
  timeout: 120,
)

# desktopfs's cipher against its known answers, on the build machine's AES instructions.
cipher_test = executable(
  'cipher-test',
  files('desktopfs/cipher_test.cpp') + desktopfs_layout_source + desktopfs_cipher_source,
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('desktopfs cipher', cipher_test)

# desktopfs's sparse pointer lists against plain vectors, at the edges of their runs.
pointers_test = executable(
  'pointers-test',
  files('desktopfs/pointers_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('desktopfs pointers', pointers_test)

# desktopfs's crash points: random workloads driven through DesktopFormat as the library drives it,
# over a device in memory that records every write and flush, and every volume a stop could leave
# mounted, read and repaired. See fuzzing.md#desktopfs-crash-points. The format's sources build as
# they are, except power.cpp, which asks a service and which the harness answers instead; the base
# library's executor, logging and clock come from host.cpp, and the Reader from memoryreader.cpp.
# getentropy is declared by <sys/random.h> on the build machine rather than <unistd.h>.
desktopfs_crashpoints = executable(
  'desktopfs-crashpoints',
  files(
    'desktopfs/crashpoints.cpp',
    'desktopfs/desktopformat.cpp',
    'desktopfs/scrub.cpp',
    'desktopfs/repair.cpp',
    'desktopfs/convert.cpp',
    'desktopfs/send.cpp',
    'desktopfs/receive.cpp',
    'desktopfs/stream.cpp',
    '../library/base-cpp/host.cpp',
    '../library/filesystem/memoryreader.cpp',
  ) + desktopfs_layout_source + desktopfs_cipher_source + lz4_source,
  native: true,
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-O2',
    '-include',
    'sys/random.h',
    '-I' + src_root / 'common-include',
    '-I' + generated_include,
    '-I' + src_root / 'user-include',
    '-I' + src_root / 'library',
  ] + first_party_warning_flags,
)
test('desktopfs crash points', desktopfs_crashpoints, args: ['--workloads', '32'], timeout: 300)
test(
  'desktopfs send and receive',
  desktopfs_crashpoints,
  args: ['--send', '--workloads', '64'],
  timeout: 300,
)
test(
  'desktopfs growing',
  desktopfs_crashpoints,
  args: ['--grow', '--workloads', '16'],
  timeout: 300,
)
test(
  'desktopfs sparse files',
  desktopfs_crashpoints,
  args: ['--sparse', '--workloads', '16'],
  timeout: 300,
)
test(
  'desktopfs full volumes',
  desktopfs_crashpoints,
  args: ['--full', '--workloads', '2000', '--operations', '80'],
  timeout: 300,
)

# Volumes changed on purpose: a FAT and a desktopfs volume made through the formats' own code, a few
# bytes of each changed, and each mounted, read, changed and repaired, every case in a process of
# its own. See fuzzing.md#volume-mutations. Built with the build machine's address and
# undefined-behavior sanitizers where its compiler has them, so a read or write outside a buffer
# fails the case rather than passing unnoticed.
volume_mutations_sanitizers = []
if meson.get_compiler('cpp', native: true).has_multi_link_arguments('-fsanitize=address,undefined')
  volume_mutations_sanitizers = [
    '-fsanitize=address,undefined',
    '-fno-sanitize-recover=undefined',
    '-fno-omit-frame-pointer',
  ]
endif
volume_mutations = executable(
  'volume-mutations',
  files(
    '../library/filesystem/mutations.cpp',
    'fatfs/fatformat.cpp',
    'desktopfs/desktopformat.cpp',
    'desktopfs/scrub.cpp',
    'desktopfs/repair.cpp',
    'desktopfs/convert.cpp',
    'desktopfs/send.cpp',
    'desktopfs/receive.cpp',
    'desktopfs/stream.cpp',
    '../library/base-cpp/host.cpp',
    '../library/filesystem/memoryreader.cpp',
  ) + fat_layout_source + desktopfs_layout_source + desktopfs_cipher_source + lz4_source,
  native: true,
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-O1',
    '-g',
    '-include',
    'sys/random.h',
    '-I' + src_root / 'common-include',
    '-I' + generated_include,
    '-I' + src_root / 'user-include',
    '-I' + src_root / 'library',
    '-I' + src_root / 'services',
  ] + volume_mutations_sanitizers + first_party_warning_flags,
  link_args: volume_mutations_sanitizers,
)
test(
  'volume mutations',
  volume_mutations,
  args: ['--cases', '300', '--seconds', '120'],
  timeout: 900,
)

test(
  'desktopfs empty volume',
  libc_python,
  args: [files('../tools/emptyvolume_test.py'), emptyvolume_test],
  timeout: 120,
)

# Screen composition, which is arithmetic over memory and needs no display. The Scene composites
# into an ordinary allocation and the pixels are read back.
scene_test = executable(
  'scene-test',
  files('compositor/scene_test.cpp', 'compositor/scene.cpp', 'compositor/frame.cpp', 'compositor/wallpaper.cpp'),
  link_with: [drawing_host_library, skia_native_library],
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

# Window placement, policy tested the same way.
layout_test = executable(
  'layout-test',
  files('compositor/layout_test.cpp', 'compositor/layout.cpp', 'compositor/scene.cpp', 'compositor/frame.cpp'),
  link_with: [drawing_host_library, skia_native_library],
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

# The floating layer: where hand-placed windows go, moved and stretched within the screen.
floating_test = executable(
  'floating-test',
  files('compositor/floating_test.cpp', 'compositor/floating.cpp') + compositor_frame_source,
  link_with: [drawing_host_library, skia_native_library],
  sources: icon_headers,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + icon_native_flags + skia_public_flags + first_party_warning_flags,
)
test('floating windows', floating_test)

# Workspaces: which windows each holds, where they go when one is deleted or a window is sent, where
# an application's windows go back to, and what is saved. The saved form is a settings Value, so the
# settings library's value and JSON sources are compiled beside it.
workspaces_test = executable(
  'workspaces-test',
  files(
    'compositor/workspaces_test.cpp',
    'compositor/workspaces.cpp',
    'compositor/layout.cpp',
    'compositor/floating.cpp',
    'compositor/scene.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
    '../library/settings/json.cpp',
  ) + compositor_frame_source,
  link_with: [drawing_host_library, skia_native_library],
  sources: icon_headers,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + icon_native_flags + skia_public_flags + boost_include + first_party_warning_flags,
)
test('workspaces', workspaces_test)

# Window frames: insets, hit testing and drawing, none of which needs a display to check.
frame_test = executable(
  'frame-test',
  files('compositor/frame_test.cpp') + compositor_frame_source,
  link_with: [drawing_host_library, skia_native_library],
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

# Event routing: a seat has no schema or display, so where a click lands is checked without either.
seat_test = executable(
  'seat-test',
  files('compositor/seat_test.cpp', 'compositor/seat.cpp', 'compositor/scene.cpp', 'compositor/frame.cpp'),
  link_with: [drawing_host_library, skia_native_library],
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

# Idle blanking: when the screen goes dark and what waking it swallows, with the clock passed in.
idle_test = executable(
  'idle-test',
  files('compositor/idle_test.cpp', 'compositor/idle.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('idle blanking', idle_test)

# Where a swipe takes the workspaces, and which it settles on.
swipe_test = executable(
  'swipe-test',
  files('compositor/swipe_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('workspace swipes', swipe_test)

# Touchpad gestures: pointer input and workspace swipes, from frames with their times passed in.
gestures_test = executable(
  'gestures-test',
  files(
    'compositor/gestures_test.cpp',
    'compositor/gestures.cpp',
    'compositor/pointer-acceleration.cpp',
  ),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('touchpad gestures', gestures_test)

# Touchscreen gestures: taps, presses, drags and scrolling, from frames with their times passed in.
touchscreen_test = executable(
  'touchscreen-test',
  files(
    'compositor/touchscreen_test.cpp',
    'compositor/touchscreen.cpp',
    'compositor/gestures.cpp',
    'compositor/pointer-acceleration.cpp',
  ),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('touchscreen gestures', touchscreen_test)

# Pointer and wheel acceleration: speed measured from report times, the curves, and what the
# settings do, with reports passed in.
pointer_acceleration_test = executable(
  'pointer-acceleration-test',
  files('compositor/pointer-acceleration_test.cpp', 'compositor/pointer-acceleration.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('pointer acceleration', pointer_acceleration_test)

# GPU pass pacing: when a pass starts relative to the refreshes, with the clock passed in.
pacing_test = executable(
  'pacing-test',
  files('compositor/pacing_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('GPU pass pacing', pacing_test)

# When the night light is on: sunrise and sunset, the hours, and the gains it warms colors by.
night_test = executable(
  'night-test',
  files('compositor/night_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('Night light', night_test)

# Display profiles read with skcms into a matrix and the curve that encodes for the display, from
# profiles written by hand.
profile_test = executable(
  'profile-test',
  files('compositor/profile_test.cpp', 'compositor/profile.cpp'),
  link_with: skia_native_library,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + skia_public_flags + first_party_warning_flags,
)
test('Display profiles', profile_test)

# What a window's color description is drawn as, and the space an output with nothing to convert
# for it composes in, with pixels drawn through Skia.
description_test = executable(
  'description-test',
  files('compositor/description_test.cpp'),
  link_with: [drawing_host_library, skia_native_library],
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + skia_public_flags + first_party_warning_flags,
)
test('Window color descriptions', description_test)

# HDR on the built-in panel: how far its backlight rises and when, and the table that keeps ordinary
# colors as they were meanwhile.
headroom_test = executable(
  'headroom-test',
  files('compositor/headroom_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('panel headroom', headroom_test)

# When composition goes back to the GPU after falling back to the CPU, with the clock passed in.
recovery_test = executable(
  'recovery-test',
  files('compositor/recovery_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('GPU recovery', recovery_test)

# Each display's scale: from its EDID's size, and which of the settings decides it.
display_scale_test = executable(
  'display-scale-test',
  files('compositor/display-scale_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('Display scales', display_scale_test)

# Where displays sit beside each other.
arrangement_test = executable(
  'arrangement-test',
  files('compositor/arrangement_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('Display arrangement', arrangement_test)

# The cursor the display draws: what is told to it and when.
cursor_plane_test = executable(
  'cursor-plane-test',
  files('compositor/cursor-plane_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('display cursor', cursor_plane_test)

# Brightness keys: where one press moves the brightness setting.
brightness_test = executable(
  'brightness-test',
  files('compositor/brightness_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('brightness', brightness_test)

# Window management shortcuts: which keys the Super key keeps from windows.
shortcuts_test = executable(
  'shortcuts-test',
  files('compositor/shortcuts_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('window shortcuts', shortcuts_test)

# Drawing a screenshot's selection: the rectangle between a press and the pointer, on one output.
selection_test = executable(
  'selection-test',
  files('compositor/selection_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
    '-I' + src_root / 'user-include',
  ] + first_party_warning_flags,
)
test('screenshot selection', selection_test)

# The trusted path: which keys and buttons reach a trusted window, with the clock passed in.
trusted_test = executable(
  'trusted-test',
  files('compositor/trusted_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('trusted path input', trusted_test)

# Which programs may bring a window forward, with the clock passed in.
activation_test = executable(
  'activation-test',
  files('compositor/activation_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('window activation', activation_test)

# What becomes of what windows say they are doing, with the clock and who is looking passed in.
statuses_test = executable(
  'statuses-test',
  files('compositor/statuses_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('window statuses', statuses_test)

# What a Terminal's window says about the programs in it, from what they write.
reports_test = executable(
  'reports-test',
  files('terminal/reports_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('terminal reports', reports_test)

# What a Terminal finds in its text to open, copy or type.
targets_test = executable(
  'targets-test',
  files('terminal/targets_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('terminal targets', targets_test)

# Which band each program's windows give it.
bands_test = executable(
  'bands-test',
  files('compositor/bands_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('program bands', bands_test)

# Which program a media key goes to.
media_players_test = executable(
  'media-players-test',
  files('compositor/media-players_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('media key routing', media_players_test)

# The clipboard's history and what a copy is shown as.
clipboard_history_test = executable(
  'clipboard-history-test',
  files('compositor/clipboard-history_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('clipboard history', clipboard_history_test)

# The index pinned copies are kept by, read back as it was written and refused where it is not.
clipboard_index_test = executable(
  'clipboard-index-test',
  files(
    'compositor/clipboard-index_test.cpp',
    '../library/settings/value.cpp',
    '../library/settings/path.cpp',
  ),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'compositor',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('clipboard pinned index', clipboard_index_test)

# Where carried windows were dropped, for their programs to use once, with the clock passed in.
placements_test = executable(
  'placements-test',
  files('compositor/placements_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir() / 'compositor',
  ] + first_party_warning_flags,
)
test('carried window placement', placements_test)

# Application playback owns one device connection and mixes shared input pools.
capnp_schemas += {'playback': 'services/audio/playback.capnp'}
program_libraries += {'Audio': ['settings', 'bar']}
program_sources += {'Audio': files('audio/audio.cpp', 'audio/mixer.cpp')}
program_schemas += {
  'Audio': ['playback', 'audio', 'device', 'service_registry', 'logger', 'baritem', 'power', 'window'],
}
service_programs += ['Audio']
package_manifests += files('audio/audio.json')

# Interfaces, addresses and the TCP/IP stack; see services/network.md. lwIP is upstream C compiled into
# the program, configured by lwipopts.h and arch/cc.h beside the service, and is the one copy in the
# system: nothing else links it.
lwip_root = src_root / 'external' / 'lwip'
if not fs.exists(lwip_root / 'src' / 'core' / 'init.c')
  error(
    'The lwip submodule is empty.\n' + 'Populate it with:  git submodule update --init --depth 1 external/lwip',
  )
endif
lwip_sources = files(
  lwip_root / 'src' / 'core' / 'def.c',
  lwip_root / 'src' / 'core' / 'inet_chksum.c',
  lwip_root / 'src' / 'core' / 'init.c',
  lwip_root / 'src' / 'core' / 'ip.c',
  lwip_root / 'src' / 'core' / 'mem.c',
  lwip_root / 'src' / 'core' / 'memp.c',
  lwip_root / 'src' / 'core' / 'netif.c',
  lwip_root / 'src' / 'core' / 'pbuf.c',
  lwip_root / 'src' / 'core' / 'raw.c',
  lwip_root / 'src' / 'core' / 'stats.c',
  lwip_root / 'src' / 'core' / 'sys.c',
  lwip_root / 'src' / 'core' / 'tcp.c',
  lwip_root / 'src' / 'core' / 'tcp_in.c',
  lwip_root / 'src' / 'core' / 'tcp_out.c',
  lwip_root / 'src' / 'core' / 'timeouts.c',
  lwip_root / 'src' / 'core' / 'udp.c',
  lwip_root / 'src' / 'core' / 'ipv4' / 'acd.c',
  lwip_root / 'src' / 'core' / 'ipv4' / 'dhcp.c',
  lwip_root / 'src' / 'core' / 'ipv4' / 'etharp.c',
  lwip_root / 'src' / 'core' / 'ipv4' / 'icmp.c',
  lwip_root / 'src' / 'core' / 'ipv4' / 'igmp.c',
  lwip_root / 'src' / 'core' / 'ipv4' / 'ip4.c',
  lwip_root / 'src' / 'core' / 'ipv4' / 'ip4_addr.c',
  lwip_root / 'src' / 'core' / 'ipv4' / 'ip4_frag.c',
  lwip_root / 'src' / 'core' / 'ipv6' / 'ethip6.c',
  lwip_root / 'src' / 'core' / 'ipv6' / 'icmp6.c',
  lwip_root / 'src' / 'core' / 'ipv6' / 'inet6.c',
  lwip_root / 'src' / 'core' / 'ipv6' / 'ip6.c',
  lwip_root / 'src' / 'core' / 'ipv6' / 'ip6_addr.c',
  lwip_root / 'src' / 'core' / 'ipv6' / 'ip6_frag.c',
  lwip_root / 'src' / 'core' / 'ipv6' / 'mld6.c',
  lwip_root / 'src' / 'core' / 'ipv6' / 'nd6.c',
  lwip_root / 'src' / 'netif' / 'ethernet.c',
)
lwip_include = [
  '-I' + meson.current_source_dir() / 'network',
  '-I' + lwip_root / 'src' / 'include',
]
capnp_schemas += {'network': 'services/network/network.capnp'}
program_sources += {
  'Network': files(
    'network/network.cpp',
    'network/stack.cpp',
    'network/timeouts.cpp',
    'network/interface.cpp',
    'network/resolver.cpp',
    'network/messages.cpp',
    'network/localnames.cpp',
    'network/multicast.cpp',
    'network/domains.cpp',
    'network/clock.cpp',
    'network/socket.cpp',
    'network/reach.cpp',
    'network/routes.cpp',
    'network/tunnel.cpp',
    'network/providers.cpp',
    'network/acknowledgments.cpp',
  ),
}
program_upstream_sources += {'Network': lwip_sources}
program_libraries += {'Network': ['settings']}
program_extra_c_flags += {'Network': lwip_include}
program_extra_flags += {'Network': lwip_include}
program_schemas += {
  'Network': ['network', 'ethernet', 'device', 'service_registry', 'logger', 'open'],
}
service_programs += ['Network']
package_manifests += files('network/network.json')

network_reach_test = executable(
  'network-reach-test',
  files('network/reach_test.cpp', 'network/reach.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include'] + first_party_warning_flags,
)
test('network reach', network_reach_test)

network_routes_test = executable(
  'network-routes-test',
  files('network/routes_test.cpp', 'network/routes.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include'] + first_party_warning_flags,
)
test('network routes', network_routes_test)

network_domains_test = executable(
  'network-domains-test',
  files('network/domains_test.cpp', 'network/domains.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include'] + first_party_warning_flags,
)
test('network domains', network_domains_test)

network_local_names_test = executable(
  'network-local-names-test',
  files(
    'network/localnames_test.cpp',
    'network/localnames.cpp',
    'network/messages.cpp',
    'network/domains.cpp',
  ),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include'] + first_party_warning_flags,
)
test('network local names', network_local_names_test)

network_acknowledgments_test = executable(
  'network-acknowledgments-test',
  files('network/acknowledgments_test.cpp', 'network/acknowledgments.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('network acknowledgments', network_acknowledgments_test)

# Which Wi-Fi network each radio joins: policy over the radios' Wireless interfaces, with known
# networks in system.wireless. See drivers/wireless.md, The wireless service.
capnp_schemas += {'wirelessnetworks': 'services/wireless/wirelessnetworks.capnp'}
program_sources += {'Wireless': files('wireless/wireless.cpp', 'wireless/policy.cpp')}
# libcrypto for PBKDF2, which turns a passphrase into the key a radio joins with, which the key agent
# keeps.
program_libraries += {'Wireless': ['settings', 'libcrypto', 'bar']}
program_extra_flags += {'Wireless': openssl_include}
# acpi, with the power and gpio schemas it imports, for firmware/0, which reports some laptops'
# wireless key.
program_schemas += {
  'Wireless': [
    'wirelessnetworks',
    'keys',
    'baritem',
    'wireless',
    'ethernet',
    'device',
    'acpi',
    'gpio',
    'power',
    'service_registry',
    'logger',
  ],
}
service_programs += ['Wireless']
package_manifests += files('wireless/wireless.json')

# The devices each Bluetooth controller pairs with, kept across boots: policy over the controllers'
# Bluetooth interfaces, with paired devices in system.bluetooth and their keys in the key agent,
# and the advertisements of phones offering passkeys (bluetoothpasskeys.capnp). See
# drivers/bluetooth.md#mechanism-in-the-driver-policy-in-a-bluetooth-service.
capnp_schemas += {'bluetoothdevices': 'services/bluetooth/bluetoothdevices.capnp'}
capnp_schemas += {'bluetoothpasskeys': 'services/bluetooth/bluetoothpasskeys.capnp'}
program_sources += {'BluetoothDevices': files('bluetooth/bluetooth.cpp')}
program_libraries += {'BluetoothDevices': ['settings', 'bar']}
program_schemas += {
  'BluetoothDevices': [
    'bluetoothdevices',
    'bluetoothpasskeys',
    'baritem',
    'bluetooth',
    'playback',
    'window',
    'keys',
    'policy',
    'open',
    'loader',
    'device',
    'service_registry',
    'logger',
  ],
}
service_programs += ['BluetoothDevices']
package_manifests += files('bluetooth/bluetoothdevices.json')

# The machine's cameras, shared between the programs that use them and named on the bar while one
# does. See drivers/camera.md#the-camera-service.
capnp_schemas += {'cameras': 'services/cameras/cameras.capnp'}
program_sources += {'Cameras': files('cameras/cameras.cpp')}
program_libraries += {'Cameras': ['bar']}
program_schemas += {
  'Cameras': ['cameras', 'camera', 'baritem', 'device', 'service_registry', 'logger'],
}
service_programs += ['Cameras']
package_manifests += files('cameras/cameras.json')

cameras_test = executable(
  'cameras-test',
  files('cameras/cameras_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include'] + first_party_warning_flags,
)
test('camera service', cameras_test)

# The machine's microphones, shared between the programs that record and named on the bar while one
# does. The mixer's resampler gives each program the rate it asked for. See services/microphones.md.
capnp_schemas += {'microphones': 'services/microphones/microphones.capnp'}
program_sources += {'Microphones': files('microphones/microphones.cpp', 'audio/mixer.cpp')}
program_libraries += {'Microphones': ['settings', 'bar']}
program_schemas += {
  'Microphones': ['microphones', 'audio', 'baritem', 'device', 'power', 'service_registry', 'logger'],
}
service_programs += ['Microphones']
package_manifests += files('microphones/microphones.json')

microphones_test = executable(
  'microphones-test',
  files('microphones/microphones_test.cpp', 'audio/mixer.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include'] + first_party_warning_flags,
)
test('microphone service', microphones_test)

bluetooth_item_test = executable(
  'bluetooth-item-test',
  files('bluetooth/item_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include'] + first_party_warning_flags,
)
test('bar bluetooth', bluetooth_item_test)

wireless_policy_test = executable(
  'wireless-policy-test',
  files('wireless/policy_test.cpp', 'wireless/policy.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('wireless network choice', wireless_policy_test)

wireless_item_test = executable(
  'wireless-item-test',
  files('wireless/item_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include'] + first_party_warning_flags,
)
test('bar wireless', wireless_item_test)

mixer_test = executable(
  'mixer-test',
  files('audio/mixer_test.cpp', 'audio/mixer.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include'] + first_party_warning_flags,
)
test('audio mixing', mixer_test)

keeping_test = executable(
  'keeping-test',
  files('audio/keeping_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('audio keeping the machine awake', keeping_test)

interruptions_test = executable(
  'audio-interruptions-test',
  files('audio/interruptions_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('audio interruptions', interruptions_test)

pacing_test = executable(
  'audio-pacing-test',
  files('audio/pacing_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('audio pacing', pacing_test)

choice_test = executable(
  'choice-test',
  files('audio/choice_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('audio output choice', choice_test)

levels_test = executable(
  'audio-levels-test',
  files('audio/levels_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include'] + first_party_warning_flags,
)
test('audio volumes', levels_test)
