# libcurl and the curl tool from the unmodified submodule, configured by curl_config.h beside this
# file rather than by upstream's configure. See README.md.
curl_root = src_root / 'external' / 'curl'
curl_port_tool = files('../../tools/curl-port.py')
if not fs.exists(curl_root / 'lib' / 'Makefile.inc')
  error('Initialize curl: git submodule update --init --depth 1 external/curl')
endif

# The source-list reader runs at configure time. Register its inputs so an upstream update that
# adds or removes sources reconfigures.
fs.read(curl_root / 'lib' / 'Makefile.inc')
fs.read(curl_root / 'src' / 'Makefile.inc')

curl_include = ['-I' + curl_root / 'include']

# The public headers, as NAME=PATH, and the release, for the SDK.
curl_sdk_headers = run_command(libc_python, curl_port_tool, curl_root, '--headers', check: true).stdout().strip().split(
  '\n',
)
curl_version = run_command(libc_python, curl_port_tool, curl_root, '--version', check: true).stdout().strip()
fs.read(curl_root / 'include' / 'curl' / 'curlver.h')
curl_flags = [
  '-I' + meson.current_source_dir(),
  '-I' + curl_root / 'lib',
  '-DHAVE_CONFIG_H',
] + port_warning_flags + curl_include + openssl_include + zlib_include + zstd_include + brotli_include

curl_library_sources = files(
  run_command(libc_python, curl_port_tool, curl_root, '--sources', 'lib', check: true).stdout().strip().split('\n'),
)

# tool_hugehelp.c and tool_ca_embed.c for the tool, and for libcurl, netrc.c with its lookup renamed
# so that netrc-agent.c can ask the key agent for what the netrc file does not answer.
curl_generated = custom_target(
  'curl-port-generated',
  input: curl_root / 'lib' / 'netrc.c',
  output: ['tool_hugehelp.c', 'tool_ca_embed.c', 'netrc.c'],
  depend_files: curl_port_tool,
  command: [libc_python, curl_port_tool, curl_root, '@OUTPUT@'],
)
curl_library = static_library(
  'curl',
  curl_library_sources + [curl_generated[2]] + files('netrc-agent.c'),
  sources: system_call_generated_headers,
  c_args: user_flags + user_visibility_flags + user_include + curl_flags + ['-DBUILDING_LIBCURL'],
  pic: true,
)

program_sources += {'curl': []}
program_upstream_sources += {
  'curl': files(
    run_command(libc_python, curl_port_tool, curl_root, '--sources', 'tool', check: true).stdout().strip().split('\n'),
  ) + [curl_generated[0], curl_generated[1]],
}
program_extra_c_flags += {'curl': curl_flags + ['-I' + curl_root / 'src']}
program_libraries += {'curl': ['libcurl']}
tool_programs += ['curl']
package_manifests += files('curl.json')
