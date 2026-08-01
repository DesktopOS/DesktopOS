#############################################################
#   Generated llvm-libc public headers
#
#   This directory holds no sources. It exists so that the headers hdrgen
#   produces get a build directory to themselves -- Meson writes a
#   custom_target's output into the build directory of the meson.build that
#   declares it, and <string.h>, <stdio.h> and friends must not share one with
#   the generated __config_site. See the subdir() call in ../meson.build.
#
#   Everything below reads variables set by the parent: libc_python, hdrgen and
#   libc_headers.
#
#   No --entry-point filtering: see the long note in ../meson.build for why a
#   sparse header breaks libc++ rather than merely under-declaring.
#############################################################

libc_generated_headers = []

foreach name : libc_headers
  libc_generated_headers += custom_target(
    name + '.h',
    output: name + '.h',
    input: llvm / 'libc' / 'include' / (name + '.yaml'),
    depfile: name + '.h.d',
    command: [
      libc_python,
      hdrgen,
      '--output',
      '@OUTPUT@',
      '--depfile',
      '@DEPFILE@',
      '--write-if-changed',
      '@INPUT@',
    ],
  )
endforeach

libc_headers_include = meson.current_build_dir()

# <sys/...> headers need their own directory for the same custom_target reason
# this directory exists at all.
subdir('sys')
