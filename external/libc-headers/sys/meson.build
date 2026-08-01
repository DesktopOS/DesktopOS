#############################################################
#   Generated llvm-libc <sys/...> headers
#
#   A directory of its own for the same reason the parent has one: a Meson
#   custom_target output cannot contain a path separator, so "sys/mman.h" has to
#   be "mman.h" declared from inside a sys/ directory.
#
#   Only the ones something actually includes. The rest of what surviving code
#   reaches for -- sys/param.h, sys/times.h, sys/timeb.h, sys/sysinfo.h, and the
#   BSD and QNX spellings sys/libkern.h, sys/systm.h, sys/ctype.h,
#   sys/neutrino.h -- has no llvm-libc equivalent, and every one of those
#   includes sits in a boost or ACPICA portability branch this target never
#   takes.
#
#   sys/types.h is dropped for a third reason: it pulls in the whole
#   llvm-libc-types/pthread_*.h set, and those are the headers that #error on a
#   non-Linux target. Nothing outside dead portability branches includes it.
#
#   Two are owned by the kernel instead, in common-include/libc/sys/. mman.h,
#   because llvm-libc's opens with #include <linux/mman.h> and #errors without
#   it; and syscall.h, because llvm-libc's defines all 587 names in terms of the
#   Linux __NR_ numbering, leaving every one of them defined but unusable.
#############################################################

libc_sys_headers = [
  'ioctl',
  'resource',
  'stat',
  'time',
  'uio',
]

foreach name : libc_sys_headers
  libc_generated_headers += custom_target(
    'sys_' + name + '.h',
    output: name + '.h',
    input: llvm / 'libc' / 'include' / 'sys' / (name + '.yaml'),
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
