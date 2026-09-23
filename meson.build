#############################################################
#   Desktop Operating System
#
#   Top-level build definition.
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
    'DesktopOS must be configured with a cross file:\n' + '    meson setup build-x86_64  --cross-file cross/x86_64-elf.ini\n' + '    meson setup build-aarch64 --cross-file cross/aarch64-elf.ini',
  )
endif

# Derive architecture from the cross file and select its default board.
# Reject an explicit board that belongs to another architecture.

arch = host_machine.cpu_family()

machine_arch = {
  'pc': 'x86_64',
  'qemuarm64': 'aarch64',
}

default_machine = {
  'x86_64': 'pc',
  'aarch64': 'qemuarm64',
}

if not default_machine.has_key(arch)
  error(
    'Unsupported architecture "' + arch + '".\n' + 'The cross file\'s cpu_family must be one of: ' + ', '.join(
      default_machine.keys(),
    ),
  )
endif

machine = get_option('machine')
if machine == 'auto'
  machine = default_machine[arch]
elif machine_arch[machine] != arch
  error(
    'Machine "' + machine + '" is a ' + machine_arch[machine] + ' board, but the cross file selects ' + arch + '.\n' + 'Use -Dmachine=' + default_machine[arch] + ', or configure with cross/' + machine_arch[machine] + '-elf.ini.',
  )
endif

# What this build is for, which decides two things and only two: whether DBG is defined, and which
# program the Loader starts once the system volume is mounted. Everything else is built the same
# way in both, so a test build and the product differ in what runs and not in what was compiled
# around it.
build_mode = get_option('build_mode')
testing = build_mode == 'test'

message('Building for ' + arch + ', machine ' + machine)

#############################################################
# Toolchain discovery
#############################################################

extra_bin_dirs = ['/opt/homebrew/bin', '/usr/local/bin', '/usr/bin']

cross_tool_prefix = arch + '-elf-'
binutils_formula = cross_tool_prefix + 'binutils'

cross_tool_help = {
  'objcopy': binutils_formula,
  'nm': binutils_formula,
  'readelf': binutils_formula,
}

cross_tools = {}
foreach tool, formula : cross_tool_help
  prog_name = cross_tool_prefix + tool
  prog = find_program(prog_name, dirs: extra_bin_dirs, required: false)
  if not prog.found()
    error(
      'Required cross tool "' + prog_name + '" was not found on PATH.\n' + 'Install it with:  brew install ' + formula,
    )
  endif
  cross_tools += {tool: prog}
endforeach

cross_tools += {'ld': find_program('ld.lld', dirs: extra_bin_dirs, required: false)}
if not cross_tools['ld'].found()
  error(
    'Required cross tool "ld.lld" was not found on PATH.\n' + 'Install it with:  brew install lld',
  )
endif

# The same lld under its PE driver, which is what links the EFI boot loader. It is beside ld.lld
# because it is the same program, so a tree that can link the kernel can link the loader.
if arch == 'x86_64'
  lld_link = find_program('lld-link', dirs: extra_bin_dirs, required: false)
  if not lld_link.found()
    error(
      'Required cross tool "lld-link" was not found on PATH.\n' + 'Install it with:  brew install lld',
    )
  endif
endif

# The compiler, the archiver, the linker and external/llvm-project are four
# separate installs, and -flto=thin makes the first three pieces of one code
# generator rather than independent tools. Check they are one LLVM here, where
# the error can say so, rather than at a link that fails in the bitcode verifier
# holding a translation unit that compiled without complaint. See the script.
#
# find_program('ar') resolves to the cross file's entry, which is how the check
# ends up looking at the llvm-ar the static libraries are actually written by
# rather than at whatever a PATH search would turn up.
toolchain_check = run_command(
  find_program(meson.project_source_root() / 'tools' / 'check-toolchain.py'),
  '--compiler',
  meson.get_compiler('c').cmd_array()[0],
  '--archiver',
  find_program('ar').full_path(),
  '--linker',
  cross_tools['ld'].full_path(),
  '--llvm-project',
  meson.project_source_root() / 'external' / 'llvm-project',
  check: false,
)
if toolchain_check.returncode() != 0
  error('\n' + toolchain_check.stderr().strip())
endif
message('Toolchain: ' + toolchain_check.stdout().strip())

asmoffsets_tool = find_program(meson.project_source_root() / 'tools' / 'asmoffsets.py')
inline_offsets_tool = find_program(meson.project_source_root() / 'tools' / 'inline-offsets.py')
link_tool = find_program(meson.project_source_root() / 'tools' / 'link-and-split.py')
link_efi_tool = find_program(meson.project_source_root() / 'tools' / 'link-efi.py')
mkarm64image_tool = find_program(meson.project_source_root() / 'tools' / 'mkarm64image.py')
mkbootarchive_tool = find_program(meson.project_source_root() / 'tools' / 'mkbootarchive.py')
mkdesktopfs_tool = find_program(meson.project_source_root() / 'tools' / 'mkdesktopfs.py')
# The self-describing sector both image writers import for their --fixture files. It runs as part
# of them rather than on its own, so the targets that write an image depend on it as a file.
mkdisk_source = files('tools/mkdisk.py')
mkdiskimage_tool = find_program(meson.project_source_root() / 'tools' / 'mkdiskimage.py')
mkfatimage_tool = find_program(meson.project_source_root() / 'tools' / 'mkfatimage.py')
# The partition tables both image writers build on, and the volume layout mkdiskimage reads a
# superblock through. Imported rather than run, so targets depend on them as files.
mkimage_sources = files('tools/gpt.py', 'tools/desktopfs.py')
syscalls_tool = find_program(meson.project_source_root() / 'tools' / 'syscalls.py')
write_qemu_command_tool = find_program(
  meson.project_source_root() / 'tools' / 'write-qemu-command.py',
)

# One identity written into both the volume's own metadata and the configuration in the boot
# archive. The archive is how the namespace learns which of several volumes is the system volume;
# keeping the value here makes it impossible for the two build products to drift apart.
#
# A UUID rather than a serial, because the system volume is desktopfs and that is the identity the
# format records. What the namespace compares is the whole qualified string, format and all, so the
# two formats cannot collide however their own identities are spelled.
system_volume_uuid = '9ea9a1d0-4c1f-4d9a-9a1e-7a5f0d2b6c31'
system_volume_identifier = 'desktopfs:' + system_volume_uuid

# And the boot partition's, which is named for the same reason and mounted the same way: it holds
# the kernel this machine is running and the archive it started from, and a system that can
# overwrite those is one bad program away from not booting.
boot_volume_serial = '424f4f54'
boot_volume_identifier = 'fat:' + boot_volume_serial

# And the data volume's, which has to differ from it: the namespace refuses to start when two
# volumes answer to the system identity.
data_volume_uuid = '44415441-0000-4000-8000-000000000001'

# And which volume user state belongs on, which is the data volume because it is the only one
# that can be written to. Named by identity for the reason the other two are: a label is a display
# name and enumeration order belongs to the machine, so neither says which bytes were meant.
home_volume_identifier = 'desktopfs:' + data_volume_uuid

# How big the screen starts out.
#
# QEMU's window, and nothing else: the display driver reads the mode back out of the device rather
# than compiling one in, and the console lays itself out on whatever it is told -- so this is where
# the resolution is decided, once, and a person dragging the window decides it again afterwards.
# The test build is given the same numbers, which is how it checks that the driver reported what it
# was asked for instead of a constant of its own.
display_width = 2560
display_height = 1920

# Production starts the desktop shell; tests start TestSuite. The desktop shell
# passes this session environment to applications and Console launches.
initial_program = testing ? 'TestSuite' : 'Shell'
initial_environment = testing ? [] : [
  'PATH=/Desktop/Apps',
  'HOME=/Home',
  'TMPDIR=/Home',
  # xterm-256color rather than a name of this console's own. TERM is a name in a namespace
  # everybody else's terminals are in too, and a program that meets an unknown one has nowhere to
  # look: CPython's line editor carries built-in capability tables keyed by name, finds nothing for
  # a name it has never heard of, falls back to `dumb` and refuses to run. Claiming the name every
  # terminal emulator claims says "I speak what xterm speaks", which is what services/terminal.md
  # describes and what ports/zsh/termcap.c answers for.
  'TERM=xterm-256color',
  'COLORTERM=truecolor',
  'PWD=/Home',
]

quoted_environment = []
foreach entry : initial_environment
  quoted_environment += '"' + entry + '"'
endforeach

boot_configuration_data = configuration_data()
boot_configuration_data.set('SYSTEM_VOLUME_IDENTIFIER', system_volume_identifier)
boot_configuration_data.set('BOOT_VOLUME_IDENTIFIER', boot_volume_identifier)
boot_configuration_data.set('HOME_VOLUME_IDENTIFIER', home_volume_identifier)
boot_configuration_data.set('INITIAL_PROGRAM', initial_program)
boot_configuration_data.set('INITIAL_ENVIRONMENT', '[' + ', '.join(quoted_environment) + ']')

# What is measured. A configuration key rather than a compiled-in constant, for the reason the log
# level is one: what somebody wants to know about a run is decided after the build that produced it.
boot_configuration_data.set('TRACE_CATEGORIES', get_option('trace_categories'))

# The system.boot settings schema, whose defaults are these values. See library/settings.md for why
# it is read only.
boot_configuration = configure_file(
  input: 'services/loader/boot.json.in',
  output: 'Boot.json',
  configuration: boot_configuration_data,
)

# What the Logger keeps. Info for a test build, where a working boot is what the console is for, and
# warning for the product, where it is what went wrong. That one decision is the build's; everything
# else about the file is the reader's, and editing the installed copy and rebooting is the whole of
# changing it. See services/output.md.
log_configuration_data = configuration_data()
log_configuration_data.set('LOG_LEVEL', testing ? 'info' : 'warning')

# The system.log settings schema, read only for the reason system.boot is.
log_configuration = configure_file(
  input: 'services/logger/log.json.in',
  output: 'Log.json',
  configuration: log_configuration_data,
)

# And what a shell starts with, which is a plain file for the same reason: nothing in it is the
# build's to decide. It is seeded into the home volume rather than installed under /Desktop,
# because a startup file is the user's to edit and /Desktop cannot be written to. See the Data
# section below and ports/zsh/README.md.
zsh_default_zshrc = files('ports/zsh/zshrc')[0]

# mtools formats and fills the volume image's FAT partition. Checked here rather than left to fail
# inside the writer, so that a missing tool is a configuration error naming the install line and not
# a build that gets as far as making an image and then cannot put anything in it. See the docstring
# in tools/mkfatimage.py for why the partition table is written there and the filesystem is not.
foreach tool : ['mformat', 'mmd', 'mcopy']
  if not find_program(tool, dirs: extra_bin_dirs, required: false).found()
    error(
      'Required tool "' + tool + '" was not found on PATH.\n' + 'Install it with:  brew install mtools',
    )
  endif
endforeach

# One parser built into each side of the system. The kernel and user mode have different C
# libraries and cannot share an object, but they compile this exact source rather than carrying
# separate implementations of the boot archive format.
boot_archive_source = files('common/boot_archive.cpp')

# The two halves of what the console is when it is a terminal, and the two things in it that are
# rules rather than devices: what a key means, and what a sequence means. Compiled into TestSuite
# as well as into the Console, which is what makes both checkable without a keyboard or a screen.
console_input_source = files('services/console/input.cpp', 'services/console/escape.cpp')

# What a window is wrapped in, which the Compositor draws and TestSuite measures: the suite asks for
# a window and checks it was given the screen less exactly this frame. Compiled into both for the
# reason the line discipline above is -- one arithmetic, checked from both sides of it.
compositor_frame_source = files('services/compositor/frame.cpp')

# What a USB HID device says it will report, compiled into TestSuite as well as into the two drivers
# that read it: what a descriptor means is arithmetic over bits, and the two devices QEMU has are
# not enough of it to be sure the rest is right.
usb_hid_report_source = files('drivers/usbhid/report.cpp')

# The same arrangement for the device table, and for the same reason: the kernel writes it and a
# program reads it, and they cannot share an object.
device_table_source = files('common/device_table.cpp')

# And the same again for LZ4's block format, which both sides now produce as well as read: the
# volume writer compresses in tools/lz4.py and DesktopFs expands what it wrote, while the kernel's
# compressed page store does both within itself. One implementation on this side of the line rather
# than the decompressor DesktopFs used to carry and no compressor at all.
lz4_source = files('common/lz4.cpp')

# The fonts the system draws with, installed at /Desktop/Fonts and opened there by library/font.
# Noto Sans for chrome and Cascadia Code for the console, each in a regular and a bold. Committed
# under fonts/ rather than taken from a submodule, and fonts/README.md says why and records where
# every one of them came from.
font_files = [
  'NotoSans-Regular.ttf',
  'NotoSans-Bold.ttf',
  'CascadiaCode-Regular.ttf',
  'CascadiaCode-Bold.ttf',
]

#############################################################
# Flag groups
#############################################################

# ThinLTO enables optimization across translation units while retaining parallel,
# incremental links. Function/data sections permit dead-section removal after
# whole-archive links. Apply vtable metadata flags consistently across participating
# C++ objects. Whole-program visibility is appropriate only for closed static links.
# Architecture baselines must agree with the selected QEMU CPU.
arch_target_flags = {
  'x86_64': ['-target', 'x86_64-pc-elf', '-march=x86-64-v3'],
  'aarch64': ['-target', 'aarch64-unknown-elf', '-march=armv8-a'],
}

standard_flags = [
  '-integrated-as',
  '-O3',
  '-g',
  '-flto=thin',
  '-ffunction-sections',
  '-fdata-sections',
  '-fwhole-program-vtables',
] + arch_target_flags[arch]

# libc++ configuration booleans come from generated __config_site. __LLVM_LIBC__
# must also be defined before libc++ headers select locale and errno support.
# Disable the x86-64 red zone because interrupts use the kernel stack; AAPCS64
# has no red zone and does not accept that compiler flag.
arch_preproc_flags = {
  'x86_64': ['-mno-red-zone'],
  'aarch64': [],
}

preproc_flags = standard_flags + arch_preproc_flags[arch] + [
  '-ffreestanding',
  '-fexceptions',
  '-D__ELF__',
  '-D__LLVM_LIBC__=1',
] + (testing ? ['-DDBG'] : [])

c_flags = preproc_flags + [
  '-nostdlibinc',
  '-fvisibility=hidden',
]

# Kernel flags. Keep _LIBUNWIND_IS_NATIVE_ONLY consistent across libunwind and
# its callers: it controls unwind cursor size and limits kernel stack use.
# x86-64 uses the large code model; aarch64 uses its default PC-relative model.
# Runtime math code uses FP/SIMD, so the trap frame saves those registers instead
# of applying -mgeneral-regs-only to only part of the kernel.
arch_kernel_flags = {
  'x86_64': ['-mcmodel=large'],
  'aarch64': [],
}

kernel_flags = arch_kernel_flags[arch] + [
  '-D_LIBUNWIND_IS_NATIVE_ONLY',
  '-D_LIBCPP_BUILDING_LIBRARY',
  '-DLIBCXX_BUILDING_LIBCXXABI',
  '-DKERNEL',
]

# User-space flags use mlibc headers rather than the kernel's llvm-libc headers.
# Stack protection is disabled here because early libc startup initializes the TCB
# that would hold the canary. Unwind tables are needed even for C frames crossed by
# exceptions. ThinLTO requires a matching compiler and linker version.
# _LIBUNWIND_IS_NATIVE_ONLY must match in libunwind and every caller because it
# changes unw_cursor_t's layout.
user_flags = standard_flags + [
  '-ffreestanding',
  '-nostdlibinc',
  '-fno-stack-protector',
  '-funwind-tables',
  '-D_LIBUNWIND_IS_NATIVE_ONLY',
]

# Libraries use PIC and share those objects with static archives. Program images
# are linked at fixed addresses, so explicitly disable compiler-default PIC here.
user_program_flags = user_flags + ['-fno-pic']

# Hide first-party symbols unless marked Export. Inline definitions are hidden
# as well. mlibc's public/internal distinction is handled by the link version
# script rather than applying this flag to all of its source.
user_visibility_flags = ['-fvisibility=hidden', '-fvisibility-inlines-hidden']

# Export vtables and RTTI so exception types such as kj::Exception retain one
# identity across shared libraries. Functions keep hidden visibility.
# Clang exposes this option only through -Xclang.
user_type_visibility_flags = ['-Xclang', '-ftype-visibility=default']

# Exceptions and RTTI, now that library/cxx supplies libc++abi and libunwind to
# resolve the __cxa_* and _Unwind_* a throw or a typeid produces.
#
# Both belong here rather than being turned on per target. RTTI decides whether a
# class with virtual functions gets a typeinfo at all, and exceptions decide
# whether a call site gets a landing pad; a translation unit compiled one way
# and linked against one compiled the other agrees about names and disagrees
# about what is behind them. mlibc is compiled the same way for that reason,
# even though nothing in it throws -- an exception raised above it still has to
# unwind through its frames, which is what -funwind-tables in user_flags is for.
user_cxx_flags = ['-std=gnu++23', '-Wall', '-fexceptions', '-frtti']

# C++23 for the kernel. libc++/libc++abi already build at gnu++23
# in this tree (see kernel/meson.build), so the standard library side was
# already proven; this brings first-party code up to the same level and is what
# the constexpr page table construction in kernel/memory depends on.
cxx_flags = ['-std=gnu++23', '-Wall']

# Apply -Wall -Werror to first-party targets after inherited warning flags.
# Compile upstream sources separately so their warning policy does not suppress
# ours or make dependency updates fail on unrelated diagnostics.
first_party_warning_flags = ['-Wall', '-Werror']

src_root = meson.project_source_root()

# The libcxx*/libunwind include variables and the generated __config_site all
# come from here. The public headers of libc++abi (cxxabi.h) and libunwind
# (unwind.h, libunwind.h, __libunwind_config.h, mach-o/) used to sit in
# kernel/include, reachable via -Iinclude; they now come from upstream directly.
subdir('external')

# The archive writer runs on the build machine, so its format and path tests do too. Reuse the
# configured Python that already generates llvm-libc's headers rather than adding another toolchain
# discovery path.
test(
  'boot archive writer',
  libc_python,
  args: files('tools/mkbootarchive_test.py'),
)

test(
  'partition tables',
  libc_python,
  args: files('tools/gpt_test.py'),
)

test(
  'deployment rules',
  libc_python,
  args: files('tools/deploy_test.py'),
)

test(
  'volume image writer',
  libc_python,
  args: files('tools/mkfatimage_test.py'),
)

test(
  'desktopfs image writer',
  libc_python,
  args: files('tools/mkdesktopfs_test.py'),
)

test(
  'block compression',
  libc_python,
  args: files('tools/lz4_test.py'),
)

# The same format from the other side. tools/lz4_test.py checks that the Python compressor and the
# Python decompressor agree; this checks that the C++ pair do, and that the C++ decompressor refuses
# input it should -- which the Python suite cannot ask, because nothing in Python is ever handed a
# block it did not make. What holds the two implementations to one format is the running system
# reading a compressed install volume byte for byte.
lz4_native_test = executable(
  'lz4-test',
  files('common/lz4_test.cpp', 'common/lz4.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
  ] + first_party_warning_flags,
)
test('block compression in C++', lz4_native_test)

test(
  'toybox port generator',
  libc_python,
  args: files('tools/toybox_port_test.py'),
)

test(
  'trace decoding and reporting',
  libc_python,
  args: files('tools/trace_report_test.py'),
)

# Generates the system call numbers, dispatch and stubs from the declarations in
# common-include/base/system. Before the include lists below, which pick up the
# build directory it writes into, and before both consumers.
subdir('common-include')

# The last three entries are the C library, and their order matters.
# common-include/libc holds the headers the kernel owns outright -- currently
# just <pthread.h>, which llvm-libc cannot supply for a non-Linux target -- and
# comes first so it wins. Then the headers generated from llvm-libc's YAML, then
# llvm-libc's own include root, which is where those generated headers find the
# llvm-libc-types/ and llvm-libc-macros/ fragments they include by name.
#
# These replace -Icommon-include/musl and its x86_64 arch directory. See the
# llvm-libc section of external/meson.build for what the swap involved.
kernel_include = [
  '-I' + src_root / 'common-include',
  # The generated half of common-include/base/system. It mirrors the source
  # directory, so the generated and hand written headers are both <base/system/...>.
  '-I' + generated_include,
  '-I' + libcxx_config_include,
  '-I' + libcxx_include,
  '-I' + libcxxabi_include,
  '-I' + libunwind_include,
  '-I' + src_root / 'common-include' / 'libc',
  '-I' + libc_headers_include,
  '-I' + llvm_libc_headers_root,
  # llvm-libc's <sys/...> headers reach back up with "../__llvm-libc-common.h"
  # and "../llvm-libc-macros/...", which resolve only from inside a sys/
  # directory. Upstream gets that for free by installing everything into one
  # tree; here the generated headers and the fragments they include live in
  # different trees, so the source-side sys/ directory goes on the path purely
  # to make those two ".." hops land in include/.
  '-I' + llvm_libc_headers_root / 'sys',
]

# One include root per Boost library, since the superproject has no combined
# one. Appended rather than listed above because Meson cannot splice an array
# into a list literal. Order does not matter: no two Boost libraries claim the
# same header, and none of them shadows anything in the roots above.
kernel_include += boost_include

# User-space includes: shared syscall ABI, generated headers, base headers,
# libc++ and mlibc. libc++ precedes mlibc for its #include_next wrappers.
# Use mlibc_c_include, excluding the freestanding C++ headers used to build mlibc.
# Kernel and user-space C library headers must remain separate.
user_include = [
  '-I' + src_root / 'common-include',
  '-I' + generated_include,
  '-I' + src_root / 'user-include',
  '-I' + libcxx_user_config_include,
  '-I' + libcxx_user_override_include,
  '-I' + libcxx_include,
  '-I' + libcxxabi_include,
  '-I' + libunwind_include,
] + mlibc_c_include

#############################################################
# Subdirectories
#############################################################

subdir('kernel')

#############################################################
# Programs
#
# A program is an image the Loader builds a process from, and every one but the
# Loader itself names libbase.so and libbase-cpp.so and is bound before it runs.
#
# services/ and apps/ hold the sources and declare what is built from them; the
# building is here, once, because a service and an application differ in what
# starts them and not in how they are compiled or linked.
#############################################################

# Filled in by the three subdirectories below. Sources are files() so that each
# declares paths relative to itself; the rest are keyed by program name.
program_sources = {}
# The upstream half of a program that is a port. Compiled into an archive of
# its own, for the reason kernel/meson.build gives ACPICA and libunwind one:
# zsh's and toybox's sources are warning clean against their own build flags
# rather than against this tree's, so a submodule bump must not be able to fail
# the build over a warning nobody here can fix.
program_upstream_sources = {}
program_schemas = {}
# The first-party libraries a program links, by the name library/ registers
# them under. Names rather than targets, because these are declared before
# library/ is read -- which is what lets a library name a generated schema.
# libbase, libc++ and libbase-cpp are not among them: every program links those
# three and saying so would be saying it eighteen times.
program_libraries = {}
program_extra_flags = {}
program_extra_c_flags = {}
program_generated_headers = {}
static_programs = []

# Programs whose own names go into their dynamic symbol table, for an object opened later to bind
# against. Ordinarily nothing of a program is exported: it is the end of the graph and nothing is
# loaded after it. An interpreter with extension modules beside it is the exception -- the module
# calls back into the image that opened it, so that image has to export what it offers.
#
# The export set is what carries default visibility past -fvisibility=hidden, so it is the
# program's to decide by annotation rather than this list's. CPython annotates its public API
# PyAPI_FUNC and PyAPI_DATA, which is exactly that.
exporting_programs = []

app_programs = []
service_programs = []
capnp_schemas = {}
service_manifests = []

# Build FreeType for native font and compositor tests as well as the target.
# The host build uses its own C library and allocator.

freetype_native_library = static_library(
  'freetype-native',
  freetype_sources,
  sources: [freetype_ftmodule_h],
  c_args: ['-O3'] + freetype_include + freetype_defines + freetype_warning_flags,
  native: true,
)

# Host glyph rasterization uses the target optimization level.
font_native_library = static_library(
  'font-native',
  files('library/font/face.cpp'),
  cpp_args: [
    '-O3',
    '-std=gnu++23',
    '-I' + src_root / 'common-include',
    '-I' + src_root / 'user-include',
  ] + freetype_include + freetype_defines + first_party_warning_flags,
  native: true,
)

# Where the installed fonts are on the build machine, for a test that wants a real face. The same
# four files the system volume carries; see fonts/README.md.
font_native_flags = [
  '-std=gnu++23',
  '-I' + src_root / 'common-include',
  '-I' + src_root / 'user-include',
  '-DFONT_DIRECTORY="' + src_root / 'fonts' + '/"',
]

subdir('ports/skia')
subdir('ports/vulkan-loader')
drawing_host_library = static_library(
  'drawing-host',
  files('library/drawing/text.cpp', 'library/drawing/icons.cpp'),
  cpp_args: skia_flags + font_native_flags + first_party_warning_flags,
  native: true,
)

# The icon sets, compiled from SVG before anything that draws one is compiled: the Compositor and
# its tests include the names generated beside each bundle.
subdir('icons')

subdir('services')
subdir('drivers')
subdir('apps')

program_flags = user_program_flags + user_visibility_flags + user_type_visibility_flags + user_include + [
  '-fmacro-prefix-map=../services/=',
  '-fmacro-prefix-map=../apps/=',
]

# Generate each schema once, shared by its clients and server. --src-prefix keeps
# outputs at the target directory root. Consumers need the same CAPNP_LITE define
# as the runtime so declarations match the built API.
capnp_generated = {}
capnp_rpc_generated = {}

# Where an interface schema reaches /base/rpc/desktop.capnp, which declares the handle
# annotation, and where one reaches another's types. A device class defines what a key and a
# button are; the window system delivers both, and importing them is what keeps one definition of
# each rather than two that can drift.
#
# Every registered schema's own directory is on the path too, so that a schema is imported by its
# file name wherever it lives -- "/power.capnp", the way "/keyboard.capnp" already is. That name is
# also what the generated header is called, so a flat import is the only one whose #include resolves.
capnp_import_paths = [src_root / 'user-include', src_root / 'drivers']
foreach name, schema : capnp_schemas
  capnp_import_paths += src_root / fs.parent(schema)
endforeach

capnp_import_flags = []
capnp_rpc_import_flags = []
foreach path : capnp_import_paths
  capnp_import_flags += '--import-path=' + path
  capnp_rpc_import_flags += ['--import-path', path]
endforeach

foreach name, schema : capnp_schemas
  capnp_generated += {
    name: custom_target(
      name + '-schema',
      input: files(schema),
      output: [fs.name(schema) + '.h', fs.name(schema) + '.c++'],
      command: [
        capnp_tool,
        'compile',
        '-oc++:' + meson.current_build_dir(),
        '--src-prefix=' + meson.current_source_dir() / fs.parent(schema),
      ] + capnp_import_flags + ['@INPUT@'],
    ),
  }

  # The part capnp does not emit: ordinals, the interface identifier, and the handle fields. It
  # includes the header above, which is why that target is named as an input rather than merely
  # happening first.
  capnp_rpc_generated += {
    name: custom_target(
      name + '-rpc',
      input: files(schema),
      output: fs.stem(fs.name(schema)) + '.rpc.h',
      depends: capnp_generated[name],
      command: [
        rpc_python,
        rpc_describe_tool,
        '--output',
        '@OUTPUT@',
        '--capnp',
        capnp_tool,
        '--schema-header',
        fs.name(schema) + '.h',
      ] + capnp_rpc_import_flags + ['@INPUT@'],
    ),
  }
endforeach

# One PIC archive per schema, shared by all consumers. Keep declarations exported
# because generated headers are also included across shared-library boundaries.
schema_flags = user_flags + user_include + user_cxx_flags + capnp_include + capnp_defines

schema_libraries = {}
foreach name, schema : capnp_schemas
  schema_libraries += {
    name: static_library(
      'schema-' + name,
      capnp_generated[name][1],
      sources: capnp_generated[name][0],
      cpp_args: schema_flags + first_party_warning_flags,
      pic: true,
    ),
  }
endforeach

# The interfaces libbase-cpp.so carries, because the descriptor table and the
# Logger client are in it and speak them. A dynamic
# program resolves these against that object rather than linking a second copy;
# the Loader, which is static, links the archives like any other.
base_cpp_schemas = [
  'service_registry',
  'logger',
  'vfs',
  'filesystem',
  'console',
  'stats',
  'power',
  # spawn.cpp starts a program, which is the Loader's, and serves the started
  # program its streams, which is console's Stream.
  'loader',
]

# Filled in by library/, keyed by the name a program uses in program_libraries:
# the shared object to link, and what interfaces it already carries so that a
# program naming one does not link a second copy.
user_libraries = {}
user_library_schemas = {}

# The libraries, which link against the base library and against the interfaces
# they speak. After the three subdirectories above rather than before them, and
# after the schemas: what interfaces exist is declared in services/, drivers/
# and apps/, and a library that could not name a generated header is a library
# that had to be a list of source files instead.
subdir('library')

#############################################################
# The runtime loading fixture
#
# A shared object nothing links against, placed beside the libraries on the
# system volume so that the test suite can open it while it is running. Here
# rather than in apps/meson.build because that is read before library/, and
# this links against three shared objects that do not exist until it has been.
#
# See apps/testsuite/plugin.cpp for what the suite asks of it.
#############################################################

test_plugin_flags = user_flags + user_type_visibility_flags + user_include + [
  '-fmacro-prefix-map=../apps/=',
]

test_plugin_object = static_library(
  'testplugin',
  files('apps/testsuite/plugin.cpp'),
  sources: system_call_generated_headers,
  cpp_args: test_plugin_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

test_plugin_library = custom_target(
  'libtestplugin.so',
  output: ['libtestplugin.so', 'libtestplugin.so.dbg'],
  input: [
    test_plugin_object,
    cxx_shared_library[0],
    base_shared_library[0],
  ],
  build_by_default: true,
  command: [
    link_tool,
    '--ld',
    cross_tools['ld'],
    '--objcopy',
    cross_tools['objcopy'],
    '--output',
    '@OUTPUT0@',
    '--debug-output',
    '@OUTPUT1@',
    '--style',
    'shared',
    '--',
    '-shared',
    '-soname',
    'libtestplugin.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    '@INPUT1@',
    '@INPUT2@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)

# The link address. It has to be page aligned, comfortably above zero so that a
# null dereference still faults, and inside the lower half.
#
# Given as the image base rather than as the address of .text, so that it is the
# whole image the address describes. Naming .text alone leaves the ELF headers
# and the read-only segment in front of it at the linker's own default base,
# which is a lower address than this one and not one anything here chose.
program_load_address = '0x400000'

program_bin_map = {}

foreach name, sources : program_sources
  # What the shared objects this program links already carry. A program that
  # named one of those interfaces resolves it there; a static program links
  # nothing shared and so carries every interface it names.
  program_library_objects = []
  carried_schemas = static_programs.contains(name) ? [] : base_cpp_schemas
  foreach library : program_libraries.get(name, [])
    program_library_objects += user_libraries[library]
    carried_schemas += user_library_schemas[library]
  endforeach

  schema_archives = []
  schema_headers = []
  foreach schema : program_schemas.get(name, [])
    schema_headers += [capnp_generated[schema][0], capnp_rpc_generated[schema]]
    if not carried_schemas.contains(schema)
      schema_archives += schema_libraries[schema]
    endif
  endforeach

  # The interface headers end with the generated calls.h, so it has to be
  # written before a program that makes a call compiles. The schema's header is
  # here for the same reason. Both archives of a port wait on the same set.
  program_edges = system_call_generated_headers + schema_headers + program_generated_headers.get(name, [])

  # Upstream's sources, compiled exactly as the program's own are but without
  # first_party_warning_flags.
  upstream_sources = program_upstream_sources.get(name, [])
  upstream_libs = []
  if upstream_sources.length() > 0
    upstream_libs = [
      static_library(
        'program_' + name + '_upstream',
        upstream_sources,
        sources: program_edges,
        c_args: program_flags + program_extra_c_flags.get(name, []),
        cpp_args: program_flags + user_cxx_flags + capnp_include + capnp_defines + program_extra_flags.get(name, []),
        pic: false,
      ),
    ]
  endif

  lib = static_library(
    'program_' + name,
    sources,
    sources: program_edges,
    # Taken whole rather than linked, so that a port is one archive by the time
    # the link below reaches it and that link stays one name per program.
    link_whole: upstream_libs,
    c_args: program_flags + program_extra_c_flags.get(name, []) + first_party_warning_flags,
    cpp_args: program_flags + user_cxx_flags + capnp_include + capnp_defines + program_extra_flags.get(name, []) + first_party_warning_flags,
    pic: false,
  )

  # Force extraction of _start and include all program objects. Resolve dependencies
  # in order, placing schema archives before their encoding libraries and compiler-rt
  # last. Dynamic programs use shared libraries; the Loader uses static archives.
  if static_programs.contains(name)
    # The Loader's, and only the Loader's. It is the reason base-rpc, capnp and
    # kj are still built as archives at all.
    link_libraries = [
      base_startup_library,
      mlibc_rtld_library,
      base_rpc_library,
      base_cpp_library,
    ] + schema_archives + [
      capnp_library,
      kj_library,
      cxx_library,
      base_library,
      compiler_rt_library,
    ]
  else
    # The archives first and the shared objects after, which is the same
    # dependency order the static link uses: an archive only answers the
    # undefined symbols outstanding when the linker reaches it.
    #
    # base-rpc, capnp and kj are not named. They are inside libbase-cpp.so, and
    # a program that reaches the encoding reaches it there.
    link_libraries = schema_archives + [base_dynamic_library] + program_library_objects + [
      base_cpp_shared_library[0],
      cxx_shared_library[0],
      base_shared_library[0],
      compiler_rt_library,
    ]
  endif

  # Named positionally, because how many schemas a program speaks is the
  # program's to say and not something this list can be written out for.
  link_inputs = [lib] + link_libraries
  link_arguments = ['--whole-archive', '@INPUT0@', '--no-whole-archive']
  position = 1
  foreach input : link_libraries
    link_arguments += '@INPUT' + position.to_string() + '@'
    position += 1
  endforeach

  # A static program is one image and its class hierarchy ends at this link, so
  # the optimiser may devirtualise across the whole of it. A dynamic one shares
  # its classes with the objects it is linked against and no such claim is true.
  # The Loader is the only program the first sentence is about.
  visibility_arguments = []
  if static_programs.contains(name)
    visibility_arguments = ['--lto-whole-program-visibility']
  endif

  # And what is kept and named for something opened later to find. --gc-sections would otherwise
  # drop most of it, an exported symbol nothing in the image calls being unreachable from _start.
  if exporting_programs.contains(name)
    visibility_arguments += '--export-dynamic'
  endif

  target = custom_target(
    name,
    output: [name, name + '.dbg'],
    input: link_inputs,
    build_by_default: true,
    command: [
      link_tool,
      '--ld',
      cross_tools['ld'],
      '--objcopy',
      cross_tools['objcopy'],
      '--output',
      '@OUTPUT0@',
      '--debug-output',
      '@OUTPUT1@',
      '--style',
      'program',
      '--',
      '-z',
      'max-page-size=0x1000',
      '--image-base=' + program_load_address,
      '--gc-sections',
      # PT_GNU_EH_FRAME. It is how an unwinder finds the frame descriptions at
      # run time: the tables themselves are in .eh_frame, but nothing can look
      # anything up in them without the index this builds.
      '--eh-frame-hdr',
      '--undefined',
      '_start',
    ] + visibility_arguments + link_arguments,
  )

  program_bin_map += {name: target[0]}
endforeach

# Python's extension modules that are not in the interpreter. One object each, named for the ABI
# tag its importer looks for and placed on the volume beside the standard library.
#
# Position independent, unlike a program, because these are placed wherever there is room. Linked
# without --no-undefined, which every other shared object here uses: the Py* API these call is in
# the interpreter, and an opened object binds against the process that opened it rather than
# against anything this link can name. Binding is eager, so a name nothing answers fails the open
# -- the check moves from the link to the first import and does not disappear.
python_module_bins = {}
foreach name, sources : python_shared_modules
  module_name = name + python_module_suffix

  module = static_library(
    'python_module_' + name,
    sources,
    sources: system_call_generated_headers + [python_generated[1]],
    c_args: user_flags + user_visibility_flags + user_include + python_module_flags,
    pic: true,
  )

  module_target = custom_target(
    module_name,
    output: [module_name, module_name + '.dbg'],
    input: [module, base_shared_library[0], compiler_rt_library],
    build_by_default: true,
    command: [
      link_tool,
      '--ld',
      cross_tools['ld'],
      '--objcopy',
      cross_tools['objcopy'],
      '--output',
      '@OUTPUT0@',
      '--debug-output',
      '@OUTPUT1@',
      '--style',
      'shared',
      '--',
      '-shared',
      '-soname',
      module_name,
      '--whole-archive',
      '@INPUT0@',
      '--no-whole-archive',
      '@INPUT1@',
      '@INPUT2@',
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
    ],
  )

  python_module_bins += {module_name: module_target[0]}
endforeach

# Boot archive: Loader, libraries and services needed to mount the system volume,
# plus Logger for bootstrap diagnostics. Later programs load from the volume.
# All driver manifests are included so Device Manager can defer non-bootstrap
# images until the volume is mounted. ArchiveFs is excluded from this catalog.
# Shared libraries are stored under their sonames in /Desktop/Libraries.

boot_service_programs = [
  'Loader',
  'Logger',
  'DeviceManager',
  'Volumes',
  'FatFs',
  'DesktopFs',
  'Vfs',
  'PciBus',
  'Ahci',
  'AtaDisk',
  'Xhci',
  'UsbStorage',
  'VirtioBlock',
]
boot_service_manifests = files(
  'services/logger/logger.json',
  'services/console/console.json',
  'services/compositor/compositor.json',
  'services/devicemanager/devicemanager.json',
  'services/volumes/volumes.json',
  'services/fatfs/fatfs.json',
  'services/desktopfs/desktopfs.json',
  'services/vfs/vfs.json',
  'drivers/pcibus/pcibus.json',
  'drivers/ahci/ahci.json',
  'drivers/ahci/atadisk.json',
  'drivers/xhci/xhci.json',
  'drivers/usbstorage/usbstorage.json',
  'drivers/usbhid/usbkeyboard.json',
  'drivers/usbhid/usbpointer.json',
  'drivers/virtioentropy/virtioentropy.json',
  'drivers/virtioblock/virtioblock.json',
  'drivers/firmwarefb/firmwarefb.json',
  'drivers/virtiogpu/virtiogpu.json',
  'drivers/virtiokeyboard/virtiokeyboard.json',
  'drivers/virtiopointer/virtiopointer.json',
)

# The ACPI service, on the one architecture that has an ACPI namespace. Its image is here and not
# only on the volume, because every device the namespace describes is behind it: the PCI host bridge
# PciBus is bound to is one of them, and the disk the volume is on is behind that.
if arch == 'x86_64'
  boot_service_programs += ['Acpi']
  boot_service_manifests += files('services/acpi/acpi.json')
endif

# The PS/2 trio, on the one architecture that has an 8042 to drive. Their manifests are here
# rather than only on the volume for the reason every driver manifest is: the Device Manager
# matches against these, and only the images were deferred.
if ps2_drivers
  boot_service_manifests += files(
    'drivers/i8042/i8042.json',
    'drivers/ps2/ps2keyboard.json',
    'drivers/ps2/ps2mouse.json',
  )
endif

boot_archive_command = [mkbootarchive_tool, '--output', '@OUTPUT@']
boot_program_bins = []

# Every shared object, which is what the volume carries: a program is bound
# against the ones its DT_NEEDED entries name, and they are looked up by soname
# within /Desktop/Libraries.
system_libraries = {
  'libbase.so': base_shared_library[0],
  'libc++.so': cxx_shared_library[0],
  'libbase-cpp.so': base_cpp_shared_library[0],
  'libfilesystem.so': filesystem_shared_library[0],
  'libpci.so': pci_shared_library[0],
  'libvirtio.so': virtio_shared_library[0],
  'libwindow.so': window_shared_library[0],
  'libfont.so': font_shared_library[0],
  'libtestplugin.so': test_plugin_library[0],
  'libgpu.so': gpu_shared_library[0],
  'libvulkan.so.1': vulkan_loader_shared_library[0],
  'libskia.so': skia_shared_library[0],
  'libdrawing.so': drawing_shared_library[0],
  'libui.so': ui_shared_library[0],
  'libsettings.so': settings_shared_library[0],
}

# And the ones the archive carries: the three every program links, and the three
# that mounting the system volume takes -- the file system library FatFs and
# DesktopFs are built on, and the two the driver that reaches the disk is.
# Nothing that boots draws, so libwindow.so is read off the volume with the
# Console and the Compositor that need it.
boot_libraries = {
  'libbase.so': base_shared_library[0],
  'libc++.so': cxx_shared_library[0],
  'libbase-cpp.so': base_cpp_shared_library[0],
  'libfilesystem.so': filesystem_shared_library[0],
  'libpci.so': pci_shared_library[0],
  'libvirtio.so': virtio_shared_library[0],
}
foreach name, file : boot_libraries
  boot_archive_command += ['--entry', '/Desktop/Libraries/' + name, file]
endforeach

foreach name : boot_service_programs
  boot_archive_command += [
    '--entry',
    '/Desktop/Services/' + name,
    program_bin_map[name],
  ]
  boot_program_bins += program_bin_map[name]
endforeach

# Only declarations needed before the handoff belong here. The system volume still receives
# service_manifests in full below.
foreach manifest : boot_service_manifests
  boot_archive_command += [
    '--entry',
    '/Desktop/Manifests/Packages/' + fs.name(manifest),
    manifest,
  ]
endforeach

boot_archive_command += [
  '--entry',
  '/Desktop/Settings/System/Boot.json',
  boot_configuration,
  '--entry',
  '/Desktop/Settings/System/Log.json',
  log_configuration,
]

boot_archive = custom_target(
  'Boot.img',
  output: 'Boot.img',
  input: boot_program_bins + boot_service_manifests + [
    base_shared_library[0],
    cxx_shared_library[0],
    base_cpp_shared_library[0],
    boot_configuration,
    log_configuration,
  ],
  command: boot_archive_command,
  build_by_default: true,
)

#############################################################
# Boot medium
#
# One protocol per architecture, and neither is a preference: the PC requires UEFI,
# so it boots the EFI application below off an EFI system partition, and an ARM board
# -- QEMU virt and, when it comes, the Raspberry Pi -- takes the architecture's own
# flat image with a devicetree. See kernel/boot.md.
#############################################################

pi_configuration = src_root / 'binaries' / 'boot' / 'config.txt'

if machine == 'pc'
  # The boot loader, which is a PE32+ EFI application rather than an ELF and so is built
  # by explicit compiler and linker commands. See tools/link-efi.py for why.
  efi_loader = custom_target(
    'BOOTX64.EFI',
    output: 'BOOTX64.EFI',
    input: files('kernel/machine/pc/efi/loader.cpp'),
    depend_files: files(
      'kernel/machine/pc/efi/efi.h',
      'common-include/desktop/framebuffer.h',
      'kernel/machine/pc/include/machine/boot_info.h',
    ),
    command: [
      link_efi_tool,
      '--clang',
      meson.get_compiler('cpp').cmd_array()[0],
      '--link',
      lld_link.full_path(),
      '--include',
      src_root / 'kernel' / 'machine' / 'pc' / 'include',
      '--include',
      src_root / 'common-include',
      '--output',
      '@OUTPUT@',
      '@INPUT@',
    ],
    build_by_default: true,
  )
endif

if machine != 'pc'
  # The kernel, wrapped in the arm64 boot header the flat image protocol wants.
  # The addresses are the two the linker script fixes: RAM starts at 0x40000000
  # and the kernel is linked to load a megabyte and a half above it, which
  # leaves the megabyte in between for the header and its padding. See the
  # script for why the kernel is wrapped rather than built this way.
  arm64_image = custom_target(
    'kernel8.img',
    output: 'kernel8.img',
    input: kernel_image,
    build_by_default: true,
    command: [
      mkarm64image_tool,
      '--kernel',
      '@INPUT@',
      '--output',
      '@OUTPUT@',
      '--ram-base',
      '0x40000000',
      '--load-address',
      '0x40100000',
    ],
  )
endif

# The FAT boot disk: an EFI system partition on the PC, and what the Raspberry Pi's
# firmware reads on ARM. QEMU attaches this and the system/data volumes as separate disks.

boot_disk_command = [
  mkfatimage_tool,
  '--output',
  '@OUTPUT@',
  # The whole disk: a megabyte in front for the partition table, and the partition behind it.
  # What is left is above the FAT32 floor with room to spare, and not because the files need it
  # -- below about 33 MB the same bytes are a FAT16 volume and a strict reader is right to refuse
  # them. See the note in tools/mkfatimage.py.
  '--size',
  '50331648',
  '--label',
  'BOOT',
  '--serial',
  boot_volume_serial,
]

if machine == 'pc'
  # A GPT with one EFI system partition, which is what a UEFI machine expects of a disk it is
  # asked to boot: the firmware looks for the removable-media path on a partition of that type
  # and runs what it finds there, which is the loader that reads the other two files. The command
  # line is not here -- tools/run.py writes /Desktop/System/CommandLine.txt into the partition on
  # every run, and the loader treats its absence as an empty line.
  boot_disk_inputs = [efi_loader, kernel_image, boot_archive]
  boot_disk_command += [
    '--scheme',
    'gpt',
    '--esp',
    '--entry',
    '/EFI/BOOT/BOOTX64.EFI',
    '@INPUT0@',
    '--entry',
    '/Desktop/System/Kernel',
    '@INPUT1@',
    '--entry',
    '/Desktop/System/Boot.img',
    '@INPUT2@',
  ]
else
  # What the Raspberry Pi's firmware reads, on the master boot record it is the only thing that
  # understands: a configuration file, the kernel under the name it insists on, and the ramdisk. The virt board reads none of it -- it has no firmware that
  # touches a disk, so QEMU is handed the same two files directly -- which means **nothing here
  # exercises this path**. It is laid out for the machine it is for.
  boot_disk_inputs = [arm64_image, boot_archive]
  boot_disk_command += [
    '--entry',
    '/config.txt',
    pi_configuration,
    '--entry',
    '/kernel8.img',
    '@INPUT0@',
    '--entry',
    '/Boot.img',
    '@INPUT1@',
  ]
endif

# Boot.disk rather than Boot.img, which is the boot archive that goes inside it.
boot_disk = custom_target(
  'Boot.disk',
  output: 'Boot.disk',
  input: boot_disk_inputs,
  command: boot_disk_command,
  depend_files: (machine == 'pc' ? [] : [pi_configuration]) + mkdisk_source,
  build_by_default: true,
)

# The /Desktop install, which is what the image is named for: one MBR partition holding it
# complete. The boot archive duplicates only bootstrap dependencies. Sectors.txt exercises
# multi-block reads with self-identifying data. tools/mkdesktopfs.py --check
# validates the generated image; see services/storage.md.

desktop_command = [
  mkdesktopfs_tool,
  '--output',
  '@OUTPUT@',
  '--label',
  'DESKTOPOS',
  '--uuid',
  system_volume_uuid,
  '--partition-offset',
  '1048576',
  # Sealed, which is what makes /Desktop read only in the format rather than only in the
  # namespace's policy: a digest of a volume that then changed would be a digest of nothing, so
  # a sealed volume refuses every write however it is mounted. See services/storage.md.
  '--seal',
  # And compressed, which an install can afford because it is built once and read for ever
  # afterwards. It also makes the seal cheaper: what is verified at mount is what is stored.
  '--compress',
]
desktop_inputs = []

foreach name : app_programs
  desktop_command += ['--entry', '/Apps/' + name, program_bin_map[name]]
  desktop_inputs += program_bin_map[name]
endforeach

# The settings schemas, which are the contract the GUI, CLI and automation all read rather than
# embedding a copy of, and which carry the defaults the system ships. Each entry maps a domain name
# to the schema its owner wrote: the installed path is the domain's, so
# services/compositor/display.json becomes /Desktop/Settings/System/Display.json and answers for the
# keys under system.display. See library/settings.md.
#
# system.boot and system.log are generated above and are also in the boot archive, at the same
# paths, for the services that read them before this volume is mounted.
settings_schemas = {
  'system.boot': boot_configuration,
  'system.display': files('services/compositor/display.json')[0],
  'system.log': log_configuration,
}

foreach name, schema_file : settings_schemas
  components = []
  foreach component : name.split('.')
    components += component.substring(0, 1).to_upper() + component.substring(1)
  endforeach
  desktop_command += ['--entry', '/Settings/' + '/'.join(components) + '.json', schema_file]
  desktop_inputs += schema_file
endforeach

# Python's standard library, beside the interpreter rather than under a lib/ of its own: it is
# one file, and /Desktop/Apps is where ports/python/main.c tells the interpreter to look. See
# apps/meson.build for why it is a zip and not a tree.
desktop_command += ['--entry', '/Apps/' + python_stdlib_name, python_stdlib]
desktop_inputs += python_stdlib

# And the extension modules that are not in the interpreter, in a directory of their own beside
# it. Not in /Desktop/Libraries: the Loader maps every file of that directory once per install
# and shares it with every process, and nothing but Python opens these.
foreach name, file : python_module_bins
  desktop_command += ['--entry', python_module_directory.replace('/Desktop', '') + '/' + name, file]
  desktop_inputs += file
endforeach

foreach name, file : system_libraries
  desktop_command += ['--entry', '/Libraries/' + name, file]
  desktop_inputs += file
endforeach

# The compiled icon sets, which library/drawing opens at /Desktop/Icons. On the volume for the
# reason the fonts are. icons/README.md says what a set is made from.
foreach name, bundle : icon_bundles
  desktop_command += ['--entry', '/Icons/' + name + '.icons', bundle]
  desktop_inputs += bundle
endforeach

# The installed fonts, which library/font opens at /Desktop/Fonts. On the volume rather than in
# the boot archive for the reason libfont.so and libwindow.so are: nothing that boots draws.
# fonts/README.md says where each file came from and what it is for.
foreach name : font_files
  desktop_command += ['--entry', '/Fonts/' + name, files('fonts' / name)[0]]
  desktop_inputs += files('fonts' / name)
endforeach

# Every toybox command, linked to the one binary that holds them all. This is how upstream
# installs a multicall binary and it is the whole of what gives a command a name: the shell finds
# the link on PATH, the Loader walks through it to the image, and the image reads the name it was
# entered under out of argv[0]. Nothing in the shell has to know the list.
foreach name : toybox_commands
  desktop_command += ['--symlink', '/Apps/' + name, 'toybox']
endforeach

foreach name : service_programs
  desktop_command += ['--entry', '/Services/' + name, program_bin_map[name]]
  desktop_inputs += program_bin_map[name]
endforeach

foreach manifest : service_manifests
  desktop_command += [
    '--entry',
    '/Manifests/Packages/' + fs.name(manifest),
    manifest,
  ]
  desktop_inputs += manifest
endforeach

desktop_command += ['--fixture', '/Test/Sectors.txt', '600']

# Files for the concurrent fill test in apps/testsuite, each stored as more than one block and each
# a different number of chunks, so that a fill handed another file's leaf cannot read as right.
foreach index : range(8)
  desktop_command += [
    '--fixture',
    '/Test/Concurrent/@0@.txt'.format(index),
    '@0@'.format(330 + 130 * index),
  ]
endforeach

# Two links to that fixture, one named from where it sits and one from the root, because those
# are the two things a walk has to do differently: a relative target continues from the directory
# the link was found in, and an absolute one starts again from the root the walk was given.
desktop_command += [
  '--symlink',
  '/Test/Relative.txt',
  'Sectors.txt',
  '--symlink',
  '/Test/Absolute.txt',
  '/Desktop/Test/Sectors.txt',
]

desktop_image = custom_target(
  'Desktop.img',
  output: 'Desktop.img',
  depend_files: mkdisk_source,
  input: desktop_inputs,
  command: desktop_command,
  build_by_default: true,
)

# Writable Data volume, including the home directory named by system.boot.homeVolume.
# Seed the user's .zshrc when creating the image, plus a file for write tests.

data_image = custom_target(
  'Data.img',
  output: 'Data.img',
  depend_files: mkdisk_source,
  input: zsh_default_zshrc,
  command: [
    mkdesktopfs_tool,
    '--output',
    '@OUTPUT@',
    '--label',
    'Data',
    '--uuid',
    data_volume_uuid,
    '--partition-offset',
    '1048576',
    '--entry',
    '/Home/.zshrc',
    zsh_default_zshrc,
    '--fixture',
    '/Fixture.txt',
    '8',
  ],
  build_by_default: true,
)

usb_test_image = custom_target(
  'UsbTest.img',
  output: 'UsbTest.img',
  depend_files: mkdisk_source,
  command: [
    mkfatimage_tool,
    '--output',
    '@OUTPUT@',
    '--label',
    'USBTEST',
    '--serial',
    '55534231',
    '--fixture',
    '/UsbFixture.txt',
    '16',
  ],
  build_by_default: true,
)

# The four media, which a plain `ninja` already builds. The name is kept because that is what
# .vscode/tasks.json and habit ask for.
alias_target('disk', boot_disk, desktop_image, data_image, usb_test_image)

if machine == 'pc'
  # One disk holding everything the machine needs: the EFI system partition it boots, and the two
  # volumes it mounts afterwards. A physical PC has one port to plug a stick into, and the drivers
  # that reach the stick after boot -- Xhci and UsbStorage -- are already in the boot archive, so
  # what QEMU exercises through --usb-image is the path a real machine takes.
  #
  # Not built by default: it is the same bytes again, and a plain ninja should not pay for them.
  # `ninja usb` or tools/deploy.py asks for it.
  usb_image = custom_target(
    'Desktop.usb',
    output: ['Desktop.usb', 'Desktop.usb.map.json'],
    input: [efi_loader, kernel_image, boot_archive, desktop_image, data_image],
    depend_files: mkimage_sources + mkdisk_source,
    command: [
      mkdiskimage_tool,
      '--output',
      '@OUTPUT0@',
      '--map',
      '@OUTPUT1@',
      '--entry',
      '/EFI/BOOT/BOOTX64.EFI',
      '@INPUT0@',
      '--entry',
      '/Desktop/System/Kernel',
      '@INPUT1@',
      '--entry',
      '/Desktop/System/Boot.img',
      '@INPUT2@',
      '--volume',
      '@INPUT3@',
      '--volume',
      '@INPUT4@',
    ],
    build_by_default: false,
  )

  alias_target('usb', usb_image)
endif

# The boot medium is what differs most between the two machines, and it is not a
# preference. The PC requires UEFI, so QEMU runs the same edk2 firmware a real
# machine has and boots the EFI system partition on Boot.disk. The virt board
# takes the architecture's own flat image, which tools/mkarm64image.py wraps the
# kernel ELF in -- the ELF the same loader will also accept is a dead end,
# because that path hands over neither the devicetree nor the ramdisk.
if machine == 'pc'
  qemu_binary = 'qemu-system-x86_64'

  # The firmware, which the machine needs before any of its arguments can be written. A package
  # manager puts it beside the emulator it ships with, so it is found from there unless a build
  # names a directory of its own.
  uefi_firmware = get_option('uefi_firmware')
  if uefi_firmware == ''
    qemu_for_firmware = find_program(qemu_binary, dirs: extra_bin_dirs, required: false)
    if qemu_for_firmware.found()
      uefi_firmware = fs.parent(fs.parent(qemu_for_firmware.full_path())) / 'share' / 'qemu'
    endif
  endif

  # Split code and variables, which is how edk2 is packaged and what lets the store be per build
  # directory: the code is read only and shared, and the copy below is what the firmware writes its
  # boot entries into. A fresh store has none, which is why the loader is at the removable-media
  # path the firmware falls back to.
  uefi_code = uefi_firmware / 'edk2-x86_64-code.fd'
  uefi_variables_template = uefi_firmware / 'edk2-i386-vars.fd'
  if uefi_firmware == '' or not fs.exists(uefi_code)
    error(
      'The UEFI firmware this machine boots under was not found at "' + uefi_code + '".\n' + 'Install it with:  brew install qemu\n' + 'Or name the directory holding it with -Duefi_firmware=<path>.',
    )
  endif

  uefi_variables = custom_target(
    'Uefi-vars.fd',
    output: 'Uefi-vars.fd',
    command: [find_program('cp'), uefi_variables_template, '@OUTPUT@'],
    build_by_default: true,
  )

  # Haswell-v2 supplies x86-64-v3. Disable optional features unavailable under TCG;
  # enforce prevents silently running with missing requested instructions.
  # q35 rather than QEMU's default i440FX, which is the difference between a PC
  # whose PCI configuration space can be reached from ring three and one whose
  # cannot. i440FX publishes no MCFG table, so configuration space is only at the
  # CF8/CFC I/O ports -- and a program cannot touch a port, by two independent
  # mechanisms. q35 memory maps it, which is what every machine built this century
  # does and what a user mode bus driver needs.
  # The machine itself, which the two device sets cannot share: an 8042 is part
  # of a PC rather than something plugged into one, so the only way to keep the
  # virtio set free of PS/2 devices is to build the machine without the
  # controller. The entropy device goes with it. A PC has none, and the hardware
  # set leaving it out checks that getentropy does not need one -- see
  # kernel/random.md.
  qemu_virtio_machine_args = ['-M', 'q35,i8042=off', '-device', 'virtio-rng-pci']
  qemu_hardware_machine_args = ['-M', 'q35']

  qemu_machine_args = [
    # The firmware. Its variable store is a copy rather than the installed file, because the
    # firmware writes to it and a build directory may not write into a package manager's prefix.
    '-drive',
    'if=pflash,unit=0,format=raw,readonly=on,file=' + uefi_code,
    '-drive',
    'if=pflash,unit=1,format=raw,file=' + uefi_variables.full_path(),
    # Everything the kernel emits goes out QEMU's debug console at port 0xe9 --
    # see kernel/machine/pc/debugcon.cpp. The 16550 at 0x3f8 is left alone
    # rather than removed with -serial none: nothing drives it, but it is still
    # a device ACPI describes, and a device in the table that no driver claims
    # is worth having one of.
    '-debugcon',
    'stdio',
    '-cpu',
    'Haswell-v2,pcid=off,x2apic=off,tsc-deadline=off,invpcid=off,enforce',
    '-smp',
    '4',
    # Eight root ports rather than the four qemu-xhci offers by default. The hotplug test takes
    # ports 1 and 2, the keyboard and tablet 3 and 4, and a boot stick needs one of its own; a
    # controller in a real machine has more than four in any case. The driver scans as many as the
    # controller reports.
    '-device',
    'qemu-xhci,id=xhci,msi=off,msix=on,p2=8,p3=8',
  ]
  qemu_virtio_display_args = [
    '-vga',
    'none',
    '-device',
    'virtio-gpu-pci,xres=@0@,yres=@1@'.format(display_width, display_height),
  ]
  # OVMF initializes standard VGA through GOP. The OS only uses the inherited
  # framebuffer, exactly as it does with a physical UEFI graphics adapter.
  qemu_hardware_display_args = [
    '-vga',
    'none',
    '-device',
    'VGA,vgamem_mb=32,xres=@0@,yres=@1@'.format(display_width, display_height),
  ]

  # The three images, on the bus the virtio device set puts them on.
  #
  # The boot disk is where the EFI system partition the firmware runs the loader out of is;
  # bootindex says to boot it rather than any of the drives behind it, none of which the firmware
  # can start. The system install and the volume anything may write to are a drive apiece rather
  # than partitions of it, so that a build costs one copy of each.
  qemu_virtio_storage_args = [
    '-drive',
    'if=none,format=raw,id=boot0,file=' + boot_disk.full_path(),
    '-device',
    'virtio-blk-pci,drive=boot0,bootindex=0',
    '-drive',
    'if=none,format=raw,id=desktop0,file=' + desktop_image.full_path(),
    '-device',
    'virtio-blk-pci,drive=desktop0',
    '-drive',
    'if=none,format=raw,id=data0,file=' + data_image.full_path(),
    '-device',
    'virtio-blk-pci,drive=data0',
  ]

  # And the same three on SATA, which is what a machine with a real disk in it has. q35 carries an
  # ICH9 AHCI controller of its own at 00:1f.2 and its six ports are `ide.0` upwards, so unlike the
  # virt board below there is no controller to add -- the drives simply plug into the one the
  # machine already has, and the firmware boots the first of them through its own AHCI driver.
  qemu_hardware_storage_args = [
    '-drive',
    'if=none,format=raw,id=boot0,file=' + boot_disk.full_path(),
    '-device',
    'ide-hd,drive=boot0,bus=ide.0,bootindex=0',
    '-drive',
    'if=none,format=raw,id=desktop0,file=' + desktop_image.full_path(),
    '-device',
    'ide-hd,drive=desktop0,bus=ide.1',
    '-drive',
    'if=none,format=raw,id=data0,file=' + data_image.full_path(),
    '-device',
    'ide-hd,drive=data0,bus=ide.2',
  ]

  # Everything on one USB stick, which is the whole of what a physical machine is given: firmware
  # boots the EFI system partition off it, and Xhci and UsbStorage then reach the same device for
  # the volumes. Port 5 because 1 and 2 are where the hotplug test plugs its own drive and 3 and 4
  # carry the keyboard and tablet. A block node rather than a -drive, for the reason
  # tools/run.py's own --usb path gives: a node stays whether or not anything holds it.
  qemu_usb_storage_args = [
    '-blockdev',
    'driver=file,node-name=stickfile,filename=' + usb_image[0].full_path(),
    '-blockdev',
    'driver=raw,node-name=stick,file=stickfile',
    '-device',
    'usb-storage,id=stick,bus=xhci.0,port=5,drive=stick,bootindex=0',
  ]

  # A tablet rather than a mouse, so that the pointer reports where it is instead of how far it
  # moved. In a virtual machine that is what makes the host's cursor and the guest's coincide
  # without a pointer grab, and it is what lets a test drive the pointer over VNC -- whose own
  # PointerEvent carries an absolute position -- and then assert where it ended up.
  qemu_virtio_input_args = [
    '-device',
    'virtio-keyboard-pci',
    '-device',
    'virtio-tablet-pci',
  ]
  qemu_depends = [
    boot_disk,
    uefi_variables,
    desktop_image,
    data_image,
    usb_test_image,
  ]
else
  qemu_binary = 'qemu-system-aarch64'

  # HVF on Apple silicon runs guest instructions directly. Use the host CPU and
  # GICv2m because the hardware vGIC does not provide ITS. Keep acceleration
  # optional: device exits can outweigh faster guest execution for this workload.
  qemu_accelerated = (
    get_option('qemu_hardware_acceleration')
    and build_machine.system() == 'darwin'
    and build_machine.cpu_family() == 'aarch64'
  )

  # gic-version pinned rather than left to default: the virt board's default has
  # moved between QEMU releases, and the kernel programs a GICv3 CPU interface
  # through system registers. Those registers are also why v3 is worth asking
  # for -- ICC_PMR_EL1 is an 8-bit priority mask that the Irql abstraction maps
  # onto directly, and being system registers rather than MMIO they are usable
  # before there is a memory manager to map anything with.
  #
  # Four processors, which the kernel turns on itself: the virt board holds them
  # powered off until it issues a PSCI CPU_ON, and where they are and how to ask
  # come out of the devicetree.
  # The same board both ways. The virt board has no I/O space and so nothing like
  # the 8042 the PC's two sets differ over; this pair exists so that the two
  # machines assemble their command lines the same way.
  qemu_virtio_machine_args = [
    '-M',
    qemu_accelerated ? 'virt,gic-version=3,msi=gicv2m,accel=hvf' : 'virt,gic-version=3',
  ]
  qemu_hardware_machine_args = qemu_virtio_machine_args

  qemu_machine_args = [
    '-cpu',
    qemu_accelerated ? 'host' : 'cortex-a72',
    '-smp',
    '4',
    # A window, because there is a display in it now: virtio-gpu-device below is
    # the same device the PC gets on PCI, and the console draws into what its
    # driver hands out. Before there was one this said -display none, the virt
    # board having nothing to show.
    '-kernel',
    arm64_image.full_path(),
    # The boot archive, which this board takes as a ramdisk. QEMU records where
    # it put it in /chosen, and the kernel reads it from there rather than
    # guessing -- see devicetreeInitrd. On the PC the EFI loader reads the same
    # bytes off the boot volume instead.
    '-initrd',
    boot_archive.full_path(),
    # Modern virtio, which is what drivers/virtio implements. QEMU's virtio-mmio
    # defaults force-legacy on, and a legacy transport is a different register
    # interface: one page-frame-number register instead of three addresses, a
    # guest page size to write, and a queue whose three rings have to be laid out
    # contiguously. There is no reason to carry both when the machine is ours to
    # configure, and the transport says so rather than guessing when it sees a
    # version it does not implement.
    '-global',
    'virtio-mmio.force-legacy=false',
    # Something on one of the thirty-two transports. Entropy because it is the
    # simplest device virtio defines: one queue, no configuration space worth
    # reading, and a request that is one buffer the device fills.
    '-device',
    'virtio-rng-device',
    '-device',
    'qemu-xhci,id=xhci,msi=off,msix=on',
    # And the display, which is the PC's virtio-gpu-pci on this board's transport.
    '-device',
    'virtio-gpu-device,xres=@0@,yres=@1@'.format(display_width, display_height),
    # The PL011 is this board's console and its debug port both, so unlike the
    # PC there is one stream and it is a serial one.
    '-serial',
    'stdio',
  ]

  qemu_virtio_display_args = []
  qemu_hardware_display_args = []

  # The three images, on this board's transport: the same files a Pi would be given. This board
  # reads nothing off the boot disk -- it has no firmware that touches one, which is why the kernel
  # and the archive are handed over above -- but it is attached anyway, because what is on it is
  # mounted like any other volume once the system is up.
  qemu_virtio_storage_args = [
    '-drive',
    'if=none,format=raw,id=boot0,file=' + boot_disk.full_path(),
    '-device',
    'virtio-blk-device,drive=boot0',
    '-drive',
    'if=none,format=raw,id=desktop0,file=' + desktop_image.full_path(),
    '-device',
    'virtio-blk-device,drive=desktop0',
    '-drive',
    'if=none,format=raw,id=data0,file=' + data_image.full_path(),
    '-device',
    'virtio-blk-device,drive=data0',
  ]

  # And the same three on SATA. This board has no storage controller of its own, so unlike q35 the
  # AHCI one is added here; it is the same ICH9 part, on this machine's PCIe bus. It carries an MSI
  # capability, which is what makes it usable here: a message is the only interrupt a PCI function
  # on this board can raise, its pin being routed through tables neither firmware description
  # publishes.
  qemu_hardware_storage_args = [
    '-device',
    'ich9-ahci,id=ahci',
    '-drive',
    'if=none,format=raw,id=boot0,file=' + boot_disk.full_path(),
    '-device',
    'ide-hd,drive=boot0,bus=ahci.0',
    '-drive',
    'if=none,format=raw,id=desktop0,file=' + desktop_image.full_path(),
    '-device',
    'ide-hd,drive=desktop0,bus=ahci.1',
    '-drive',
    'if=none,format=raw,id=data0,file=' + data_image.full_path(),
    '-device',
    'ide-hd,drive=data0,bus=ahci.2',
  ]

  # The same pair the PC gets, on this board's transport, and absolute for the same reason.
  qemu_virtio_input_args = [
    '-device',
    'virtio-keyboard-device',
    '-device',
    'virtio-tablet-device',
  ]
  qemu_depends = [
    arm64_image,
    boot_archive,
    boot_disk,
    desktop_image,
    data_image,
    usb_test_image,
  ]
endif

qemu = find_program(qemu_binary, dirs: extra_bin_dirs, required: false)

if qemu.found()
  # Enable a resizable Cocoa window on macOS. Place this before qemu_extra_args so
  # callers, including headless tools/run.py, can override the display.
  qemu_display_arguments = (
    build_machine.system() == 'darwin' ? ['-display', 'cocoa,zoom-to-fit=off'] : []
  )

  # The second device set's input half. Its storage half is
  # qemu_hardware_storage_args above, which puts the same four images on SATA.
  #
  # The PC also selects a firmware framebuffer display in this set. Everything
  # not named in these device sets is the same machine both ways, so what a
  # run in this set proves is the drivers that differ and nothing else. Devices
  # join it as their drivers arrive; the set is not a claim that this is a real
  # machine.
  if machine == 'pc'
    # The PS/2 keyboard and mouse q35 already has: an i8042 is part of the
    # machine rather than something plugged into it, so this set adds nothing
    # and only stops the virtio pair from being there instead. That is what a
    # laptop's built-in keyboard and touchpad are, and it is the one input path
    # a PC has before any bus is enumerated.
    #
    # The mouse is relative where the tablet the virtio set uses is absolute,
    # which is the other thing this covers: a device that says how far it moved
    # rather than where it is. Nothing drives it over VNC for that reason -- see
    # the pointer tests in apps/testsuite.
    qemu_hardware_input_args = []
  else
    # The virt board has no I/O space and so no 8042. A USB keyboard and a USB
    # tablet on the xHCI it already carries stand in, which is what makes
    # drivers/usbhid run at all: QEMU's virtio input devices are the only other
    # input this board has. Ports 3 and 4 because 1 and 2 are where a storage
    # device is plugged, by the headless hotplug test and by hand -- see
    # tools/run.py.
    qemu_hardware_input_args = [
      '-device',
      'usb-kbd,bus=xhci.0,port=3',
      '-device',
      'usb-tablet,bus=xhci.0,port=4',
    ]
  endif

  qemu_tail_arguments = [
    '-m',
    get_option('qemu_memory'),
    '-no-reboot',
    '-no-shutdown',
  ] + qemu_display_arguments + get_option('qemu_extra_args')

  qemu_common_arguments = (
    qemu_virtio_machine_args + qemu_machine_args + qemu_virtio_display_args + qemu_virtio_storage_args + qemu_virtio_input_args + qemu_tail_arguments
  )
  qemu_hardware_arguments = (
    qemu_hardware_machine_args + qemu_machine_args + qemu_hardware_display_args + qemu_hardware_storage_args + qemu_hardware_input_args + qemu_tail_arguments
  )
  qemu_common = [qemu] + qemu_common_arguments

  run_target('run', command: qemu_common, depends: qemu_depends)
  run_target(
    'run-hardware',
    command: [qemu] + qemu_hardware_arguments,
    depends: qemu_depends,
  )

  # Halted at reset with a gdbstub on :1234. This is what the VS Code F5
  # configuration attaches to.
  run_target('debug', command: qemu_common + ['-s', '-S'], depends: qemu_depends)

  # And the same command lines as files, because a run_target is only runnable:
  # nothing can read what it was given, so a script that wants this machine with
  # one argument changed -- no window, a gdb stub -- would have to assemble it a
  # second time. tools/run.py reads these instead, and runs them from this
  # directory the way ninja does.
  custom_target(
    'qemu-command.txt',
    output: 'qemu-command.txt',
    command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + qemu_common_arguments,
    build_by_default: true,
  )
  custom_target(
    'qemu-command-hardware.txt',
    output: 'qemu-command-hardware.txt',
    command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + qemu_hardware_arguments,
    build_by_default: true,
  )

  # The hardware device set with one USB stick in place of its three drives. The PC's alone: the
  # stick is a medium firmware boots, and the virt board has no firmware that boots anything -- it
  # is handed the kernel and the archive directly, so there is no usb_image to point at either.
  if machine == 'pc'
    custom_target(
      'qemu-command-usb.txt',
      output: 'qemu-command-usb.txt',
      command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + (
        qemu_hardware_machine_args + qemu_machine_args + qemu_hardware_display_args + qemu_usb_storage_args + qemu_hardware_input_args + qemu_tail_arguments
      ),
      build_by_default: true,
    )
  endif
else
  warning(
    qemu_binary + ' not found: the "run", "run-hardware" and "debug" targets are unavailable.',
  )
endif
