#############################################################
#   Desktop Operating System
#
#   Top-level build definition.
#
#   Ported from the original recursive Makefiles. Every compiler flag below is
#   transcribed verbatim from the old root Makefile so that the produced
#   binaries stay comparable to the last known-good build. Do not "tidy" the
#   flag groups -- the asymmetries between them are intentional and documented.
#############################################################

project(
  'DesktopOS',
  'c',
  'cpp',
  version: '0.1',
  meson_version: '>= 1.1',
  default_options: [
    'buildtype=plain',
    'warning_level=0',
    'b_staticpic=false',
    'default_library=static',
  ],
)

if not meson.is_cross_build()
  error(
    'DesktopOS must be configured with the cross file:\n' + '    meson setup build --cross-file cross/x86_64-elf.ini',
  )
endif

# boot/boot.asm is the only NASM source in the tree.
add_languages('nasm', native: false)

#############################################################
# Toolchain discovery
#
# The old Makefile hardcoded /opt/homebrew/bin/x86_64-elf-{ld,objcopy}, which
# broke on Intel Macs and gave a bare "file not found" when binutils was
# missing. Discover instead, and fail with something actionable.
#############################################################

extra_bin_dirs = ['/opt/homebrew/bin', '/usr/local/bin', '/usr/bin']

cross_tool_help = {
  'ld': 'x86_64-elf-binutils',
  'objcopy': 'x86_64-elf-binutils',
  'nm': 'x86_64-elf-binutils',
  'readelf': 'x86_64-elf-binutils',
}

cross_tools = {}
foreach tool, formula : cross_tool_help
  prog_name = 'x86_64-elf-' + tool
  prog = find_program(prog_name, dirs: extra_bin_dirs, required: false)
  if not prog.found()
    error(
      'Required cross tool "' + prog_name + '" was not found on PATH.\n' + 'Install it with:  brew install ' + formula,
    )
  endif
  cross_tools += {tool: prog}
endforeach

asmoffsets_tool = find_program(meson.project_source_root() / 'tools' / 'asmoffsets.py')
link_tool = find_program(meson.project_source_root() / 'tools' / 'link-and-split.py')
mkiso_tool = find_program(meson.project_source_root() / 'tools' / 'mkiso.py')

#############################################################
# Flag groups  (old Makefile lines 8-19)
#############################################################

standard_flags = [
  '-integrated-as',
  '-march=core2',
  '-target',
  'x86_64-pc-elf',
  '-O3',
  '-g',
]

preproc_flags = standard_flags + [
  '-mno-red-zone',
  '-ffreestanding',
  '-fexceptions',
  '-D_LIBCPP_HAS_MUSL_LIBC',
  '-D_LIBCPP_HAS_THREAD_API_PTHREAD',
  '-D__CLANG_MAX_ALIGN_T_DEFINED',
  '-D__need_size_t',
  '-D__ELF__',
  '-DDBG',
]

c_flags = preproc_flags + [
  '-nostdlibinc',
  '-fvisibility=hidden',
]

# Applied to the kernel proper. Note the drivers deliberately do NOT get these
# -- see drivers/meson.build.
kernel_flags = [
  '-mcmodel=large',
  '-D_LIBCPP_BUILDING_LIBRARY',
  '-DLIBCXX_BUILDING_LIBCXXABI',
  '-DKERNEL',
]

cxx_flags = ['-std=gnu++1z', '-Wall']

src_root = meson.project_source_root()

# libcxx_include / libcxxabi_include point into the llvm-project submodule; see
# external/meson.build. libcxxabi's two public headers (cxxabi.h,
# __cxxabi_config.h) used to sit in kernel/include, where they were reachable
# via -Iinclude; they now come from upstream directly.
subdir('external')

kernel_include = [
  '-I' + src_root / 'kernel-include',
  '-I' + src_root / 'common-include',
  '-I' + libcxx_include,
  '-I' + libcxxabi_include,
  '-I' + src_root / 'common-include' / 'musl',
  '-I' + src_root / 'common-include' / 'musl' / 'x86_64',
]

#############################################################
# Subdirectories
#############################################################

subdir('kernel')
subdir('drivers')

#############################################################
# Bootable ISO + QEMU
#
# NOTE: `qemu -kernel` cannot boot this kernel. kernel/boot/main.cpp emits only
# a Multiboot2 header (MULTIBOOT2_HEADER_MAGIC) with no Multiboot1 fallback, and
# QEMU's -kernel loader implements Multiboot1 only. Hence a real GRUB ISO.
#############################################################

grub_cfg = src_root / 'binaries' / 'boot' / 'grub' / 'grub.cfg'
driver_db = src_root / 'binaries' / 'Configuration' / 'DriverDatabase.json'

iso = custom_target(
  'Desktop.iso',
  output: 'Desktop.iso',
  input: [kernel_image] + driver_bins,
  command: [
    mkiso_tool,
    '--output',
    '@OUTPUT@',
    '--staging',
    meson.current_build_dir() / 'staging',
    '--grub-cfg',
    grub_cfg,
    '--driver-database',
    driver_db,
    '--kernel',
    kernel_image,
    '--drivers',
    driver_bins,
  ],
  depend_files: [grub_cfg, driver_db],
  build_by_default: false,
  console: true,
)

alias_target('iso', iso)

qemu = find_program('qemu-system-x86_64', dirs: extra_bin_dirs, required: false)

if qemu.found()
  qemu_common = [
    qemu,
    '-cdrom',
    iso.full_path(),
    '-m',
    get_option('qemu_memory'),
    '-serial',
    'stdio',
    '-no-reboot',
    '-no-shutdown',
  ] + get_option('qemu_extra_args')

  run_target('run', command: qemu_common, depends: iso)

  # Halted at reset with a gdbstub on :1234. This is what the VS Code F5
  # configuration attaches to.
  run_target('debug', command: qemu_common + ['-s', '-S'], depends: iso)
else
  warning('qemu-system-x86_64 not found: the "run" and "debug" targets are unavailable.')
endif
