#############################################################
#   Headers shared by the kernel and user mode
#
#   Almost everything here is a plain header and needs no build rule. The
#   exception is the system call interface under base/system/, from which
#   tools/syscalls.py produces the call numbers, the kernel's dispatch and user
#   mode's stubs.
#
#   This file exists to give those generated files a build directory whose
#   layout mirrors this one -- Meson writes a custom_target's output into the
#   build directory of the meson.build that declares it -- so that the generated
#   headers are reached as <base/system/...> alongside the hand written ones.
#   Same arrangement as external/libc-headers/, and for the same reason.
#############################################################

generated_include = meson.current_build_dir()

subdir('base')
