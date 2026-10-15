# Headers shared by kernel and user mode. Syscall generation runs in base/system
# so generated headers use the same <base/system/...> paths as source headers.

# Relative to the build directory, as toybox_include_flags in apps/meson.build explains, since the
# system call headers here are generated during the build.
generated_include = fs.relative_to(meson.current_build_dir(), meson.global_build_root())

subdir('base')
