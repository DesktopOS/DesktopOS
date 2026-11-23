# rsync, client and server, from the unmodified openrsync submodule. rsync-port.py runs upstream's
# configure with configure.local's answers and writes the four sources DesktopOS changes. See
# README.md.
rsync_root = src_root / 'external' / 'openrsync'
rsync_port_tool = files('../../tools/rsync-port.py')
if not fs.exists(rsync_root / 'configure')
  error('Initialize openrsync: git submodule update --init --depth 1 external/openrsync')
endif

# The source list is read from upstream's Makefile at configure time. Reading the Makefile makes an
# upstream update that adds or removes sources configure again.
fs.read(rsync_root / 'Makefile')
rsync_upstream_sources = files(
  run_command(libc_python, rsync_port_tool, rsync_root, '--sources', check: true).stdout().strip().split('\n'),
)

rsync_generated = custom_target(
  'rsync-port-generated',
  input: [
    rsync_root / 'configure',
    'configure.local',
    rsync_root / 'main.c',
    rsync_root / 'flist.c',
    rsync_root / 'blocks.c',
    rsync_root / 'uploader.c',
  ],
  output: ['config.h', 'main.c', 'flist.c', 'blocks.c', 'uploader.c'],
  depend_files: rsync_port_tool,
  command: [
    libc_python,
    rsync_port_tool,
    rsync_root,
    '--answers',
    '@INPUT1@',
    '--make',
    find_program('make', native: true),
    '--work',
    meson.current_build_dir() / 'configure',
    '@OUTPUT@',
  ],
)

# Every upstream file rsync is compiled from, whose notices make /Desktop/Licenses/openrsync
# (license_notices in the top-level meson.build).
rsync_notice_sources = files(
  run_command(libc_python, rsync_port_tool, rsync_root, '--notices', check: true).stdout().strip().split('\n'),
)

program_sources += {'rsync': files('desktop.c')}
program_upstream_sources += {
  'rsync': rsync_upstream_sources + [rsync_generated[1], rsync_generated[2], rsync_generated[3], rsync_generated[4]],
}
program_generated_headers += {'rsync': [rsync_generated[0]]}
program_extra_c_flags += {
  'rsync': [
    # config.h, relative to the build directory, as toybox_include_flags in apps/meson.build
    # explains.
    '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()),
    '-I' + meson.current_source_dir(),
    '-I' + meson.current_source_dir() / 'include',
    '-I' + rsync_root,
    # config.h asks for these only on Linux, whose headers mlibc's resemble: mlibc declares
    # hcreate(), renameat() and program_invocation_short_name only with one or the other.
    '-D_GNU_SOURCE',
    '-D_DEFAULT_SOURCE',
  ] + zlib_include,
}
program_libraries += {'rsync': ['zlib']}
tool_programs += ['rsync']
# The network, for rsync:// servers and through ssh, and the person's SSH keys for the ssh it starts,
# as scp's and sftp's manifests have (ports/openssh/meson.build).
package_manifests += files('rsync.json')
