# What sysinstall, mkdesktopfs, mkfat, partition, fsck and Setup do to disks, linked into each as a
# static library rather than shared, since only they use it. Linked as an archive, so a program takes
# the files it uses: only one that fetches builds needs libcurl, and one that formats or installs,
# libcrypto. See README.md.
#
# The layouts of an empty desktopfs volume and a FAT one, and an encrypted one's key area, are the
# services' own sources.
setup_archives = {}
foreach build, options : library_builds
  setup_archives += {
    build: static_library(
      options['prefix'] + 'setup',
      files(
        'bootfiles.cpp',
        'digest.cpp',
        'disks.cpp',
        'fetched.cpp',
        'firmware.cpp',
        'format.cpp',
        'install.cpp',
        'partition.cpp',
        'prepare.cpp',
        'report.cpp',
        'running.cpp',
      ) + boot_archive_source + desktopfs_layout_source + fat_layout_source + desktopfs_cipher_source + lock_slots_source,
      sources: system_call_generated_headers + [
        capnp_generated['block'][0],
        capnp_rpc_generated['block'],
        capnp_generated['service_registry'][0],
        capnp_rpc_generated['service_registry'],
        capnp_generated['vfs'][0],
        capnp_rpc_generated['vfs'],
        capnp_generated['volume'][0],
        capnp_rpc_generated['volume'],
      ],
      cpp_args: program_flags + user_cxx_flags + capnp_include + capnp_defines + curl_include + openssl_include + first_party_warning_flags + options['flags'],
      pic: false,
    ),
  }
endforeach
user_archives += {'setup': setup_archives}
