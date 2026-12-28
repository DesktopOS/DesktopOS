# OpenSSH's client programs from the unmodified submodule, and the programs of the SSH server
# (services/ssh.md) that speak SSH, made from its sources, configured by config.h beside this file
# rather than by upstream's configure. See README.md.
openssh_root = src_root / 'external' / 'openssh'
openssh_port_tool = files('../../tools/openssh-port.py')
if not fs.exists(openssh_root / 'Makefile.in')
  error('Initialize OpenSSH: git submodule update --init --depth 1 external/openssh')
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
foreach part : [
  'compat',
  'libssh',
  'server',
  'ssh',
  'scp',
  'sftp',
  'ssh-add',
  'ssh-keygen',
  'ssh-keyscan',
  'sftp-server',
]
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

# scp.c and sftp.c, starting ssh with posix_spawn rather than fork, session.c, starting shells and
# commands with it, and serverloop.c, giving SshSession what the client sends first and waiting for
# what else it serves.
openssh_generated = custom_target(
  'openssh-port-generated',
  input: [
    openssh_root / 'scp.c',
    openssh_root / 'sftp.c',
    openssh_root / 'session.c',
    openssh_root / 'serverloop.c',
  ],
  output: ['scp.c', 'sftp.c', 'session.c', 'serverloop.c'],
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
    openssh_sources['libssh'],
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
# keeps. ssh-keygen and sftp-server, which SshSession starts for scp and sftp, work on local files
# only, so they need no manifest and run with their launcher's authority.
openssh_uses = {
  'ssh': ['network:internet', 'network:local', 'keys:ssh'],
  'scp': ['network:internet', 'network:local', 'keys:ssh'],
  'sftp': ['network:internet', 'network:local', 'keys:ssh'],
  'ssh-add': ['keys:ssh', 'keys:manage'],
  'ssh-keyscan': ['network:internet', 'network:local'],
}

foreach name : ['ssh', 'scp', 'sftp', 'ssh-add', 'ssh-keygen', 'ssh-keyscan', 'sftp-server']
  rewritten = {
    'scp': [openssh_generated[0]],
    'sftp': [openssh_generated[1]],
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
  tool_programs += [name]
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

# The SSH server's own: SshLogin and SshSession, which speak SSH for SshServer (services/ssh.md), and
# the check of a signature SshServer makes itself. Neither program has a manifest: SshServer names
# exactly what each may do as it starts it. Upstream's server sources are an archive, so each program
# holds only what it uses.
openssh_server = static_library(
  'openssh-server',
  openssh_sources['server'] + [openssh_generated[2], openssh_generated[3]] + files('server/server.c'),
  sources: system_call_generated_headers,
  c_args: openssh_c_args + ['-I' + meson.current_source_dir() / 'server'],
  pic: false,
)
foreach name, sources : {
  'SshLogin': files('server/sshlogin.c'),
  'SshSession': files('server/sshsession.c', 'server/terminals.c'),
}
  program_sources += {name: (name == 'SshSession') ? files('server/second.cpp') : []}
  program_archives += {
    name: [
      static_library(
        'openssh-' + name,
        sources,
        sources: system_call_generated_headers,
        c_args: openssh_c_args,
        pic: false,
      ),
    ],
  }
  program_link_archives += {name: [openssh_server] + openssh_libraries}
  program_libraries += {name: ['libcrypto', 'zlib']}
  tool_programs += [name]
endforeach

program_link_archives += {
  'SshServer': [
    static_library(
      'openssh-verify',
      files('server/verify.c'),
      sources: system_call_generated_headers,
      c_args: openssh_c_args,
      pic: false,
    ),
  ] + openssh_libraries,
}
