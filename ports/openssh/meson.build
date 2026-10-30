# OpenSSH's client programs from the unmodified submodule, configured by config.h beside this file
# rather than by upstream's configure. See README.md.
openssh_root = src_root / 'external' / 'openssh'
openssh_port_tool = files('../../tools/openssh-port.py')
if not fs.exists(openssh_root / 'Makefile.in')
  error('Initialize OpenSSH: git submodule update --init external/openssh')
endif

# The source-list reader runs at configure time. Register its inputs so an upstream update that
# adds or removes sources reconfigures.
fs.read(openssh_root / 'Makefile.in')
fs.read(openssh_root / 'openbsd-compat' / 'Makefile.in')

openssh_version = run_command(libc_python, openssh_port_tool, openssh_root, '--version', check: true).stdout().strip()
fs.read(openssh_root / 'version.h')

openssh_flags = [
  '-I' + meson.current_source_dir(),
  '-I' + meson.current_source_dir() / 'include',
  '-I' + openssh_root,
  '-D_GNU_SOURCE',
  '-D_DEFAULT_SOURCE',
  '-D_BSD_SOURCE',
] + port_warning_flags + openssl_include + zlib_include

openssh_sources = {}
foreach part : ['compat', 'libssh', 'ssh', 'scp', 'sftp', 'ssh-add', 'ssh-keygen', 'ssh-keyscan']
  openssh_sources += {
    part: files(
      run_command(libc_python, openssh_port_tool, openssh_root, '--sources', part, check: true).stdout().strip().split(
        '\n',
      ),
    ),
  }
endforeach

# What upstream's configure would put first on the include path: config.h, and the headers it
# writes where the system lacks them or has a lesser one, <glob.h> among them. They must come
# before the C library's, so these objects are compiled here rather than by the program loop, which
# puts this tree's include path first.
openssh_c_args = openssh_flags + user_program_flags + user_visibility_flags + user_include

# scp.c and sftp.c, starting ssh with posix_spawn rather than fork, and authfile.c and readconf.c,
# without the file mode checks.
openssh_generated = custom_target(
  'openssh-port-generated',
  input: [
    openssh_root / 'scp.c',
    openssh_root / 'sftp.c',
    openssh_root / 'authfile.c',
    openssh_root / 'readconf.c',
  ],
  output: ['scp.c', 'sftp.c', 'authfile.c', 'readconf.c'],
  depend_files: openssh_port_tool,
  command: [libc_python, openssh_port_tool, openssh_root, '@OUTPUT@'],
)

# libssh and openbsd-compat, upstream's two archives, which each program links as archives, as
# upstream's do: a program's own definition of a function the archive also has wins.
# openbsd-compat's sources find their own headers with angle brackets, as upstream compiles them
# from within that directory.
openssh_libraries = [
  static_library(
    'openssh',
    openssh_sources['libssh'] + [openssh_generated[2]],
    sources: system_call_generated_headers,
    c_args: openssh_c_args,
    pic: false,
  ),
  static_library(
    'openssh-compat',
    openssh_sources['compat'] + files('getrrsetbyname.c'),
    sources: system_call_generated_headers,
    c_args: ['-I' + openssh_root / 'openbsd-compat'] + openssh_c_args,
    pic: false,
  ),
]

# What each program uses, as its manifest's ceiling: the network, and for ssh and what starts it,
# the person's SSH keys through the key agent (services/keys.md); ssh-add changes what the agent
# keeps. ssh-keygen works on local files only, so it needs no manifest and runs with its launcher's
# authority.
openssh_uses = {
  'ssh': ['network:internet', 'network:local', 'keys:ssh'],
  'scp': ['network:internet', 'network:local', 'keys:ssh'],
  'sftp': ['network:internet', 'network:local', 'keys:ssh'],
  'ssh-add': ['keys:ssh', 'keys:manage'],
  'ssh-keyscan': ['network:internet', 'network:local'],
}

foreach name : ['ssh', 'scp', 'sftp', 'ssh-add', 'ssh-keygen', 'ssh-keyscan']
  rewritten = {
    'scp': [openssh_generated[0]],
    'sftp': [openssh_generated[1]],
    'ssh': [openssh_generated[3]],
  }.get(name, [])
  program_sources += {name: []}
  program_archives += {
    name: [
      static_library(
        'openssh-' + name,
        openssh_sources[name] + rewritten,
        sources: system_call_generated_headers,
        c_args: openssh_c_args,
        pic: false,
      ),
    ],
  }
  program_link_archives += {name: openssh_libraries}
  program_libraries += {name: ['libcrypto', 'zlib']}
  app_programs += [name]
  if name in openssh_uses
    quoted_uses = []
    foreach use : openssh_uses[name]
      quoted_uses += '"' + use + '"'
    endforeach
    package_manifests += configure_file(
      input: 'manifest.json.in',
      output: name + '.json',
      configuration: {'PROGRAM': name, 'USES': ', '.join(quoted_uses)},
    )
  endif
endforeach
