# OpenSSL, configured on the build machine by tools/openssl-port.py and compiled here object by
# object with the flags its Makefile would use. See README.md.
openssl_root = src_root / 'external' / 'openssl'
openssl_port_tool = files('../../tools/openssl-port.py')
if not fs.exists(openssl_root / 'Configure')
  error('Initialize OpenSSL: git submodule update --init --depth 1 external/openssl')
endif

# Configuring runs at Meson's configure time, since the source lists come from it. These register
# the inputs that can change them, so a submodule bump or a change to the tool reconfigures.
fs.read(openssl_root / 'VERSION.dat')
fs.read(openssl_port_tool[0])

openssl_configured = meson.current_build_dir() / 'configured'
run_command(
  libc_python,
  openssl_port_tool,
  'prepare',
  openssl_root,
  openssl_configured,
  arch,
  meson.get_compiler('c').cmd_array()[-1],
  check: true,
)

# The public headers: upstream's, and those Configure generated from templates.
openssl_include = ['-I' + openssl_configured / 'include', '-I' + openssl_root / 'include']

# One archive per set of flags. Upstream code, so this tree's warning flags are not applied; the
# visibility is default, and the version scripts the tool wrote decide what each library exports.
#
# Warnings are upstream's business, except those that mean the code does not do what it says: a
# function used with no prototype is assumed to return int, which truncates a pointer.
port_warning_flags = [
  '-Wno-everything',
  '-Werror=implicit-function-declaration',
  '-Werror=implicit-int',
  '-Werror=int-conversion',
  '-Werror=incompatible-pointer-types',
  '-Werror=return-type',
]
openssl_archives = {}
foreach product : ['libcrypto', 'libssl', 'openssl']
  archives = []
  groups = run_command(libc_python, openssl_port_tool, 'groups', openssl_configured, product, check: true)
  foreach group : groups.stdout().strip().split('\n')
    flags = run_command(libc_python, openssl_port_tool, 'flags', openssl_configured, group, check: true)
    upstream = run_command(libc_python, openssl_port_tool, 'sources', openssl_configured, group, check: true)
    sources = upstream.stdout().strip() == '' ? [] : files(upstream.stdout().strip().split('\n'))

    # What the configuration generated (assembly from the perlasm scripts, a few C files), copied
    # beside the archive so Meson compiles a target's output rather than a path into its own tree.
    generated = run_command(libc_python, openssl_port_tool, 'generated', openssl_configured, group, check: true)
    if generated.stdout().strip() != ''
      sources += custom_target(
        'openssl-generated-' + group,
        output: generated.stdout().strip().split('\n'),
        depend_files: openssl_port_tool,
        command: [libc_python, openssl_port_tool, 'copy', openssl_configured, group, '@OUTDIR@'],
      )
    endif

    archives += static_library(
      'openssl-' + product + '-' + group,
      sources,
      sources: system_call_generated_headers,
      c_args: user_flags + user_include + flags.stdout().strip().split('\n') + [
        '-D_GNU_SOURCE',
      ] + port_warning_flags,
      pic: product != 'openssl',
    )
  endforeach
  openssl_archives += {product: archives}
endforeach

# The public headers, as NAME=PATH, for the SDK.
openssl_sdk_headers = run_command(
  libc_python,
  openssl_port_tool,
  'headers',
  openssl_root,
  openssl_configured,
  check: true,
).stdout().strip().split('\n')
openssl_version = run_command(libc_python, openssl_port_tool, 'version', openssl_root, check: true).stdout().strip()

openssl_crypto_version_script = openssl_configured / 'libcrypto.ld'
openssl_ssl_version_script = openssl_configured / 'libssl.ld'

# The trust store OpenSSL reads by default, OPENSSLDIR/cert.pem: Mozilla's roots as curl
# distributes them, and in the test media the suite's own CA, which signs the certificate of the
# HTTPS fixture tools/run.py serves.
openssl_trust_stores = {
  'production': files('cacert.pem')[0],
  'test': custom_target(
    'test-cert.pem',
    output: 'test-cert.pem',
    input: files('cacert.pem', '../../apps/testsuite/tls/ca.pem'),
    command: ['cat', '@INPUT@'],
    capture: true,
  ),
}

# The command-line program, linked against the two libraries like any port's.
program_sources += {'openssl': []}
program_archives += {'openssl': openssl_archives['openssl']}
program_libraries += {'openssl': ['libssl', 'libcrypto']}
tool_programs += ['openssl']
package_manifests += files('openssl.json')
