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

#############################################################
# Architecture and machine selection
#
# The cross file is the single source of truth. `arch` is its cpu_family, and
# everything that varies between architectures is derived from it here: the
# target triple and the flag groups below, the cross tool prefix, the
# kernel/arch/ directory, the linker script and the QEMU command line.
#
# The `machine` option names the board only, and defaults to the one board that
# goes with the architecture, so that selecting an architecture is a matter of
# naming a cross file and nothing else. An explicit machine that belongs to a
# different architecture is a configuration error rather than something that
# fails later in the compiler.
#############################################################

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

# Ring three is built for both architectures. What differs between them is in
# library/base/arch/<cpu_family>/: the system call stubs, the process entry point
# and the thread trampoline, plus the thread pointer layout, since aarch64 is TLS
# variant I where x86-64 is variant II.
user_space_supported = true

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
mkarm64image_tool = find_program(meson.project_source_root() / 'tools' / 'mkarm64image.py')
mkbootarchive_tool = find_program(meson.project_source_root() / 'tools' / 'mkbootarchive.py')
mkdesktopfs_tool = find_program(meson.project_source_root() / 'tools' / 'mkdesktopfs.py')
mkdisk_tool = find_program(meson.project_source_root() / 'tools' / 'mkdisk.py')
mkfatimage_tool = find_program(meson.project_source_root() / 'tools' / 'mkfatimage.py')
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

# And how dense it is taken to be, in 120ths of a logical pixel: 120 is 1.0, 180 is 1.5, 240 is
# 2.0. There is nothing to ask -- virtio-gpu negotiates no EDID, so the device knows how many
# pixels it has and nothing about how large they are -- so like the size above it is decided here,
# once. 240 makes the numbers above a 1280 by 960 logical screen, on which the console's cell --
# Cascadia Code at fourteen logical units -- comes to sixteen pixels across and thirty-three down,
# so the screen is a hundred and sixty columns. See services/windows.md.
display_scale = 240

# And what boots. The test build starts the test suite, which runs everything and then starts a
# shell of its own with an environment it chooses; the product starts the shell directly, so the
# environment a shell needs has to come from here instead. Both are properties of an install, which
# is why they are configuration rather than constants in the Loader.
initial_program = testing ? 'Test' : 'zsh'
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
boot_configuration = configure_file(
  input: 'binaries/boot/Boot.json.in',
  output: 'Boot.json',
  configuration: boot_configuration_data,
)

# What the Logger keeps. A plain file rather than a configured one, there being nothing in it the
# build knows: it is the one place somebody says how much of what the system has to say they want to
# hear, and editing it and rebooting is the whole of changing that. See services/output.md.
log_configuration = files('binaries/boot/Log.json')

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
# rules rather than devices: what a key means, and what a sequence means. Compiled into Test as
# well as into the Console, which is what makes both checkable without a keyboard or a screen.
console_input_source = files('services/console/input.cpp', 'services/console/escape.cpp')

# What a window is wrapped in, which the Compositor draws and Test measures: the suite asks for a
# window and checks it was given the screen less exactly this frame. Compiled into both for the
# reason the line discipline above is -- one arithmetic, checked from both sides of it.
compositor_frame_source = files('services/compositor/frame.cpp')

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

# -flto=thin makes every object a bitcode module and moves code generation to
# the link, where inlining and constant propagation can cross a translation
# unit. It applies to both sides of the system: the kernel links libc++,
# libc++abi, libunwind and llvm-libc into one image, and a program links the
# whole of mlibc, so in both cases the C and C++ libraries are inside the LTO
# unit rather than opaque archives.
#
# ThinLTO rather than full LTO because the link stays parallel and incremental.
#
# -ffunction-sections and -fdata-sections are what --gc-sections needs to work
# at anything finer than object granularity, and both links pass it. They matter
# more here than in a hosted build: the kernel takes every archive with
# --whole-archive, so nothing is dropped at the archive level and dead code
# leaves the image only by being collected.
#
# -fwhole-program-vtables turns a virtual call whose type has exactly one
# implementation in the LTO unit into a direct one, which then becomes an
# inlining candidate. It records the class hierarchy as type metadata on each
# vtable, and both links pass --lto-whole-program-visibility to say that the
# hierarchy the metadata describes is the whole of it -- true for an image that
# is statically linked and loads no code into itself.
#
# It belongs here, applied to every translation unit, rather than beside the
# other C++ flags. A derived class compiled without it carries no type metadata,
# so the devirtualisation pass cannot see that it overrides anything, and is
# free to conclude that a call has one target when it has two. Uniform is what
# makes it correct, not just what makes it effective.
#
# The target triple and the processor baseline are the only architecture
# specific entries, and this is the only place either appears. Each -march is
# the lowest thing this build is willing to run on, and each is matched by the
# -cpu on the QEMU command line at the bottom of this file, so that the VM
# implements what the compiler is entitled to emit: core2/core2duo and
# armv8-a/cortex-a72.
arch_target_flags = {
  'x86_64': ['-target', 'x86_64-pc-elf', '-march=core2'],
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

# _LIBCPP_HAS_MUSL_LIBC and _LIBCPP_HAS_THREAD_API_PTHREAD used to be set here.
# They are #cmakedefine01 booleans in libc++ 22 and now come from the generated
# __config_site (external/meson.build) instead; setting them here as well would
# be a -Wmacro-redefined conflict with it.
# __LLVM_LIBC__ identifies the C library to libc++, which keys two things on it:
# _LIBCPP_PROVIDES_DEFAULT_RUNE_TABLE (without which <__locale> stops at
# "unknown rune table for this platform") and the _LIBCPP_ELAST value in
# src/include/config_elast.h. llvm-libc defines the macro itself, in
# __llvm-libc-common.h -- but libc++ tests for it in <__config>, which is
# included long before any C header, so on its own it is always still undefined
# at the point that matters. Defining it here is not a claim about the target
# beyond the one this build already makes everywhere else.
# -D__CLANG_MAX_ALIGN_T_DEFINED and -D__need_size_t are gone with musl. Both
# existed to stop clang's own <stddef.h> from defining things musl's headers
# also defined: the first suppresses max_align_t, the second cuts stddef.h down
# to size_t alone. llvm-libc does not define either -- it expects the compiler
# to -- so leaving them in left libc++ with an unresolved max_align_t, which
# surfaces as "reference to unresolved using declaration" from <memory_resource>
# rather than as anything that names the real problem.
# -mno-red-zone is x86-64 only, and not merely unnecessary elsewhere: clang
# rejects the flag outright for aarch64. The red zone is a property of the
# System V x86-64 ABI, and an interrupt that lands on a kernel stack would
# otherwise scribble on it. AAPCS64 has no equivalent.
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

# Applied to the kernel proper.
#
# -D_LIBUNWIND_IS_NATIVE_ONLY is what upstream's libunwind/CMakeLists.txt adds
# for every real build, and it is not optional here. Without it,
# _LIBUNWIND_HIGHEST_DWARF_REGISTER is the maximum across every architecture
# libunwind supports -- 287, from ARM -- rather than x86_64's 32, so
# CFI_Parser::PrologInfo carries a savedRegisters[288] array and the four
# frames of the unwind path add up to roughly 18 KB. The kernel stack is four
# pages, so the first throw ran off the end of it and double-faulted on the
# guard page. It also has to be defined for every kernel translation unit
# rather than just libunwind's own, because it changes the size of
# unw_cursor_t in <libunwind.h>, which kernel/kernel/panic.cpp includes.
#
# The code model differs by architecture. x86-64 needs -mcmodel=large because
# the kernel is linked at 0xffffffff80000000 and the small model's 32-bit
# displacements cannot reach across the image from there; that model is also
# what puts code and data in .ltext/.lrodata/.ldata/.lbss, which is why the
# linker script is per-architecture.
#
# aarch64 needs no code model flag at all. Its default small model addresses
# +/-4 GB PC-relative through ADRP, which covers a kernel image wherever the
# high half puts it, and absolute addresses in data are R_AARCH64_ABS64 with no
# reach limit. aarch64's own -mcmodel=large is a different thing -- movz/movk
# sequences for absolute addressing -- and would cost size and speed for nothing.
#
# Deliberately no -mgeneral-regs-only, tempting as it is: these flags reach
# kernel_libc as well as kernel_main, and llvm-libc's math functions cannot be
# compiled without floating point. Applying it to only some of the archives
# would be worse than not applying it -- an interrupt handler compiled without
# FP is no protection when the libc code it interrupts uses NEON freely. The
# trap frame saves the full FP state instead, as it does on x86-64.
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

# What everything in ring three is compiled with -- the libraries in library/
# and the programs in services/ and apps/ -- less the choice about position independence,
# which is below because the two differ on it.
#
# Built on standard_flags rather than c_flags because user mode's C library is
# mlibc and the kernel's is llvm-libc; they share no header and no object.
#
# No -mcmodel=large: nothing in ring three is linked above the low four
# gigabytes, so the small model reaches everything.
#
# -fno-stack-protector because the canary lives in the thread control block, at
# a fixed offset from the thread pointer. mlibc allocates that block and sets
# fs on the way to main, so a program is entitled to a canary -- but the C
# library itself is not, since it is what does the allocating, and the flag is
# applied uniformly here rather than being turned back on for programs alone.
#
# -funwind-tables is not implied by this target: without it nothing here emits
# .eh_frame at all. It is separate from -fexceptions, and is needed by code that
# cannot throw as much as by code that can -- an exception raised in a program
# has to unwind *through* the C library frames between it and its handler, and a
# frame with no unwind information is where the unwinder stops and terminate
# runs. So it belongs here, applied to mlibc and to programs alike, rather than
# beside the C++ flags.
#
# Link time optimisation and the vtable flags are inherited from
# standard_flags, so user mode and the kernel are compiled the same way. They
# were off here for as long as the compiler was whichever clang PATH turned up:
# that was Apple's, an LLVM older than the ld.lld reading its bitcode, and a
# coroutine was enough to break the pairing, because llvm.coro.end had gained an
# argument between the two. The cross file now names Homebrew's clang and the
# top-level check enforces the match, so the reason is gone.
#
# -D_LIBUNWIND_IS_NATIVE_ONLY is applied to every translation unit rather than to
# libunwind's own, for the reason the kernel applies it everywhere: it changes
# the size of unw_cursor_t in <libunwind.h>, so a caller that includes that
# header without it disagrees with the library about how large a cursor is.
# Without it _LIBUNWIND_HIGHEST_DWARF_REGISTER is the maximum across every
# architecture libunwind supports rather than x86_64's, which is several
# kilobytes of stack per unwind frame.
user_flags = standard_flags + [
  '-ffreestanding',
  '-nostdlibinc',
  '-fno-stack-protector',
  '-funwind-tables',
  '-D_LIBUNWIND_IS_NATIVE_ONLY',
]

# Position independence is where the two sides of user mode part company, and it
# is stated as the `pic` kwarg on each target rather than as a flag here: Meson
# emits the compiler's own PIC option for it, and warns if it finds -fPIC passed
# by hand as well.
#
# A library is position independent because a shared object has to be: it is
# mapped wherever the loader puts it, and code that named an address at link time
# would be code that only works at one. The static archives come out of those
# same objects rather than a second build of mlibc and libc++ -- a non-PIE
# executable links a position independent archive perfectly well, and the price
# is an indirection through the global offset table that nothing here is
# measuring.
#
# A program is not, and says so, because b_staticpic and a compiler default are
# two ways of not deciding. An image is loaded at the address it was linked for,
# so ordinary small-model absolute addressing is what it wants, and there is no
# loader yet that could place one anywhere else.
user_program_flags = user_flags + ['-fno-pic']

# Applied to first party user mode code -- the two base libraries and the
# programs -- and deliberately not to mlibc, which is why it is separate from
# user_flags rather than part of it.
#
# Hiding by default and marking the exports is what keeps the list of them
# finite: desktop/export.h has the macro, and a symbol that is not marked is one
# nothing outside its own library can resolve. It costs nothing while a program
# is one static image, since visibility describes a dynamic symbol table and
# there is not one yet.
#
# mlibc is left as upstream compiles it because the flag cannot tell its public
# names from its internals, and roughly two thirds of what it defines is the C
# API the base library exists to provide. Separating those two is a version
# script at the link, not a compiler flag. Its rtld group is the exception and
# already carries both of these, from upstream's own build.
#
# -fvisibility-inlines-hidden goes with it: an inline member emitted in a caller
# is not something anything should be resolving across a library boundary.
user_visibility_flags = ['-fvisibility=hidden', '-fvisibility-inlines-hidden']

# -ftype-visibility=default undoes the above for vtables and RTTI alone, and is
# the same decision library/capnp/meson.build makes about upstream's headers,
# seen from the other side. A class an upstream header declares without an export
# annotation -- kj::Exception is the one that matters -- has vague linkage, so
# hidden visibility leaves one object holding a private copy of its type_info
# while libbase-cpp.so holds another. A catch clause compares type_info by
# address, so catch (const kj::Exception &) then matches nothing. Functions stay
# hidden: this is about identity, not surface.
#
# Everything that catches such a type carries it -- the programs, the schema
# archives, and every library above the encoding. The alternative was dropping
# user_visibility_flags from all of them, which answers the same question by
# making every symbol preemptible.
#
# -Xclang because clang exposes this to the front end only.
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

# A warning in first party code is a build failure. Separate from the -Wall in
# the two groups above rather than part of them, because those groups also
# compile the submodules -- mlibc, Cap'n Proto, libunwind, ACPICA -- and
# upstream code is warning clean against its own build flags rather than
# against this tree's. Making a submodule bump able to fail the build over a
# warning nobody here can fix is the thing this separation avoids.
#
# It carries its own -Wall rather than relying on the C++ groups above for one,
# because those groups are C++ only: a first party C or assembly source took
# -Werror against the default warning set alone, which is most of the useful
# diagnostics switched off. It goes last on the command line for the same
# reason -- after any -Wno- an upstream flag group contributed, since a port
# compiled with the C library's flags is held to this tree's standard and not
# to mlibc's.
#
# It is named at each first party target instead, which is also what decides
# where the line between the two runs: a target that mixes upstream sources
# with ours does not get it, so kernel/meson.build compiles ACPICA and
# libunwind in an archive of their own.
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

# The whole of what user mode sees. common-include supplies the system call
# interface it shares with the kernel, under base/system/, together with the
# generated part of it; user-include supplies the base library's own headers,
# under base/; libc++ supplies the C++ standard library; and mlibc_c_include
# supplies the C library. None of them shadows a header in another -- which is
# why the shared interface sits one level down, in base/system/, rather than
# beside <base/console.h> and <base/process.h>.
#
# libc++ precedes the C library rather than following it. libc++ ships its own
# <wchar.h> and <math.h> which reach the C library's underneath with #include_next,
# so being second would make them include themselves; and __mbstate_t.h finds
# mbstate_t by that same path, which is how libc++ gets it from a C library it
# does not recognise by name.
#
# mlibc_c_include rather than mlibc_include: the latter carries frigg and the
# freestanding C++ header set, which are how mlibc is compiled without a standard
# library. Above mlibc there is one, and the two must not both be reachable.
#
# There is still no kernel_include here, and the C library is not the kernel's:
# the kernel uses llvm-libc and user mode uses mlibc, they share no header and
# no object, and from the kernel's side of the trap a program is still just an
# image with an entry point.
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

if user_space_supported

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
  app_programs = []
  service_programs = []
  capnp_schemas = {}
  service_manifests = []

  #############################################################
  # The same thing for the build machine
  #
  # What a face measures and what a glyph covers is arithmetic over memory, so it is checked here
  # rather than only on a screen -- which is the arrangement services/compositor already has for
  # compositing, placement, frames and seats. It is also what lets those four keep drawing a real
  # caption in their own native tests.
  #
  # FreeType is compiled a second time for the host rather than shared with the target: the two have
  # different C libraries and a different pointer to a different malloc, which is the same reason
  # common/boot_archive.cpp is compiled twice.
  #############################################################

  freetype_native_library = static_library(
    'freetype-native',
    freetype_sources,
    sources: [freetype_ftmodule_h],
    c_args: freetype_include + freetype_defines + freetype_warning_flags,
    native: true,
  )

  font_native_library = static_library(
    'font-native',
    files('library/font/face.cpp'),
    cpp_args: [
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

  subdir('services')
  subdir('drivers')
  subdir('apps')

  program_flags = user_program_flags + user_visibility_flags + user_type_visibility_flags + user_include + [
    '-fmacro-prefix-map=../services/=',
    '-fmacro-prefix-map=../apps/=',
  ]

  # Schemas are compiled by the host tool into a header and a source, both of
  # which the program compiles. capnp writes them next to the schema's path
  # relative to --src-prefix, so the prefix is what keeps them at the top of the
  # output directory rather than under a copy of the source tree.
  #
  # capnp_defines rather than nothing, because CAPNP_LITE is read by the generated
  # header as well as by the runtime: a consumer that disagrees with the library
  # about it gets declarations for an API that was not built.
  #
  # Keyed by schema rather than by program, and named by program_schemas, because an
  # interface has two sides: loader.capnp is the Loader's to answer and a client's to
  # call, and generating it once per program that mentioned it would be two targets
  # writing the same header.
  capnp_generated = {}
  capnp_rpc_generated = {}

  # Where an interface schema reaches /base/rpc/desktop.capnp, which declares the handle
  # annotation, and where one reaches another's types. A device class defines what a key and a
  # button are; the window system delivers both, and importing them is what keeps one definition of
  # each rather than two that can drift.
  capnp_import_paths = [src_root / 'user-include', src_root / 'drivers']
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

  # One archive per schema, rather than the generated source compiled again into
  # every program that names the interface. Both sides of an interface link the
  # same object, and so does every library that speaks it, which is what makes an
  # interface one thing in the build as well as one file on disk.
  #
  # Compiled as a library rather than with program_flags, because this is linked
  # into shared objects as well as into programs and so is position independent.
  #
  # No user_visibility_flags, for the reason library/capnp does without them: a
  # program includes the generated header, so what it declares has to be
  # reachable -- and libbase-cpp.so exports the seven schemas it carries to the
  # programs that would otherwise each hold a copy.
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

  # The interfaces libbase-cpp.so carries, because the descriptor table, the
  # Logger client and the entropy client are in it and speak them. A dynamic
  # program resolves these against that object rather than linking a second copy;
  # the Loader, which is static, links the archives like any other.
  base_cpp_schemas = [
    'service_registry',
    'logger',
    'entropy',
    'device',
    'vfs',
    'filesystem',
    'console',
    'stats',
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

  # The link address. It has to be page aligned, comfortably above zero so that a
  # null dereference still faults, and inside the lower half.
  #
  # Given as the image base rather than as the address of .text, so that it is the
  # whole image the address describes. Naming .text alone leaves the ELF headers
  # and the read-only segment in front of it at the linker's own default base,
  # which is a lower address than this one and not one anything here chose.
  program_load_address = '0x400000'

  program_bin_map = {}
  program_bins = []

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

    # ld defaults its entry point to the symbol _start, which the start-up archive
    # defines. --undefined is what makes it pull that member out of the archive:
    # nothing in the program itself refers to _start, and leaving the extraction
    # to the entry symbol alone is how an image comes to enter at zero.
    #
    # The program's own archive is taken whole, having no undefined symbol for the
    # linker to find it by. Nothing after it is, so a program carries only the
    # parts of each that it reaches -- the interfaces included: a schema a program
    # names but half uses costs it half.
    #
    # The schema archives sit between what refers to them and the encoding they
    # call. In a dynamic link that is immediately after the program; in the
    # Loader's it is after libbase-cpp's archive too, since the descriptor table
    # and the namespace walk in there speak an interface as well.
    #
    # The order is the dependency order: start-up calls mlibc's own start-up path
    # and the C library, base-rpc calls the executor and the encoding, base-cpp
    # calls libc++ and the base library, capnp calls kj, kj calls libc++ and the
    # base library, libc++ calls the base library, and the base library calls
    # nobody. compiler-rt is last: it answers calls the compiler emitted and makes
    # none of its own. A dynamic link says the same thing with fewer names, the
    # middle of that list having become one shared object.
    # An archive only answers the undefined symbols outstanding when the linker
    # reaches it, so a library placed before the one that needs it contributes
    # nothing.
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

    program_bins += target[0]
    program_bin_map += {name: target[0]}
  endforeach

  #############################################################
  # Boot archive
  #
  # Everything the system needs before it can read a file system, packed into one
  # blob by tools/mkbootarchive.py. The PC gets it as a single Multiboot2 module;
  # a machine whose firmware has no module concept gets the same bytes as a
  # ramdisk. See the docstring in that script for the format.
  #
  # Loader is what the kernel starts, from /Desktop/Services. What goes in beside it
  # is the one rule this list follows: a program belongs here if the system volume
  # cannot be mounted without it. Mounting is the Loader's first act, and every
  # image the machine runs afterwards comes off the volume -- so an entry that is
  # not on the path to a mounted volume is a file duplicated into the archive for
  # no reason, and the Test in apps/test/test.cpp asserts that there are none.
  #
  # The Logger is the exception, and is here as the system's own voice during the
  # one phase that has no other way to be watched.
  #
  # The manifests are a separate question and every driver's is here, including the
  # drivers that are not. The Device Manager matches devices against the manifests
  # it read out of the archive, so it needs virtiogpu.json to know what VirtioGpu
  # claims even though VirtioGpu itself is read off the volume afterwards. What is
  # deferred is the image, not the declaration. archivefs.json is deliberately not
  # among them: Vfs would try to open filesystem.archive at boot, and no archive
  # this small can answer that.
  #
  # The shared objects are here because every program but the Loader is bound
  # against them, and the archive is how anything reaches the machine before there
  # is a file system. They are named by their sonames, which is both what a
  # DT_NEEDED entry in one of them says about another and what the Loader looks
  # them up by, within /Desktop/Libraries.
  #############################################################

  boot_service_programs = [
    'Loader',
    'Logger',
    'DeviceManager',
    'Volumes',
    'FatFs',
    'DesktopFs',
    'Vfs',
    'PciBus',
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
    'drivers/nulldriver/nulldriver.json',
    'drivers/pcibus/pcibus.json',
    'drivers/xhci/xhci.json',
    'drivers/usbstorage/usbstorage.json',
    'drivers/virtioentropy/virtioentropy.json',
    'drivers/virtioblock/virtioblock.json',
    'drivers/virtiogpu/virtiogpu.json',
    'drivers/virtiokeyboard/virtiokeyboard.json',
    'drivers/virtiopointer/virtiopointer.json',
  )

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
    '/Desktop/Configuration/Boot.json',
    boot_configuration,
    '--entry',
    '/Desktop/Configuration/Log.json',
    log_configuration[0],
  ]

  boot_archive = custom_target(
    'Boot.img',
    output: 'Boot.img',
    input: boot_program_bins + boot_service_manifests + [
      base_shared_library[0],
      cxx_shared_library[0],
      base_cpp_shared_library[0],
      boot_configuration,
      log_configuration[0],
    ],
    command: boot_archive_command,
    build_by_default: true,
  )

  #############################################################
  # Boot medium
  #
  # NOTE: `qemu -kernel` cannot boot this kernel on the PC. kernel/machine/pc/main.cpp
  # emits only a Multiboot2 header (MULTIBOOT2_HEADER_MAGIC) with no Multiboot1
  # fallback, and QEMU's -kernel loader implements Multiboot1 only. So there is a real
  # GRUB, installed into the boot disk's boot sector and the gap behind it, reading its
  # configuration off the FAT partition -- which is also what a PC booting this off a
  # USB stick would do.
  #############################################################

  grub_cfg = src_root / 'binaries' / 'boot' / 'grub' / 'grub.cfg'
  pi_configuration = src_root / 'binaries' / 'boot' / 'config.txt'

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

  #############################################################
  # Boot disk
  #
  # What firmware reads before anything of ours runs, and the one volume that has to be FAT: the
  # Pi's boot ROM reads FAT and nothing else, and a UEFI system partition is FAT by definition.
  # GRUB's own files go here, and so do the kernel and the boot archive, at the paths
  # binaries/boot/grub/grub.cfg names.
  #
  # A disk of its own, and so are the two volumes below. One file holding all three would be a
  # second copy of every partition on the host for no gain here -- QEMU is as happy with three
  # drives as with one -- and assembling the medium a real machine boots from is a step that
  # belongs where that medium is made rather than in every build.
  #############################################################

  boot_disk_command = [
    mkfatimage_tool,
    '--output',
    '@OUTPUT@',
    # The whole disk: a megabyte in front for the boot code, and the partition behind it. What is
    # left is above the FAT32 floor with room to spare, and not because the files need it -- below
    # about 33 MB the same bytes are a FAT16 volume and a strict reader is right to refuse them.
    # See the note in tools/mkfatimage.py.
    '--size',
    '50331648',
    '--label',
    'BOOT',
    '--serial',
    boot_volume_serial,
  ]

  if machine == 'pc'
    boot_disk_inputs = [kernel_image, boot_archive]
    boot_disk_command += [
      # GRUB in the boot sector and the gap behind it, told where to find the rest of itself. The
      # virt board has no firmware that reads a disk, so there it is left out and the record is a
      # partition table and nothing else.
      '--boot-code',
      '(hd0,msdos1)/boot/grub',
      '--entry',
      '/boot/grub/grub.cfg',
      grub_cfg,
      '--entry',
      '/Desktop/System/Kernel',
      '@INPUT0@',
      '--entry',
      '/Desktop/System/Boot.img',
      '@INPUT1@',
    ]
  else
    # What the Raspberry Pi's firmware reads: a configuration file, the kernel under the name it
    # insists on, and the ramdisk. The virt board reads none of it -- it has no firmware that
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
    depend_files: machine == 'pc' ? [grub_cfg] : [pi_configuration],
    build_by_default: true,
  )

  #############################################################
  # Disk
  #
  # A disk for the virt board's virtio-blk, made rather than checked in: it is a
  # megabyte of pattern that tools/mkdisk.py describes in one page, where a
  # binary in the tree would be a megabyte nobody could read.
  #############################################################

  disk_image = custom_target(
    'Disk.img',
    output: 'Disk.img',
    command: [mkdisk_tool, '--output', '@OUTPUT@', '--sectors', '2048'],
    build_by_default: true,
  )

  #############################################################
  # Volume
  #
  # The disk the system reads files off, as against the one above, which exists to be read rather
  # than to hold anything. One MBR partition holding a desktopfs volume: tools/mkdesktopfs.py writes
  # both, and tools/mkdesktopfs.py --check reads the result back and verifies every hash in it.
  #
  # A disk with one partition rather than a bare volume, because that is what the partition layer
  # is for: block zero of a volume is not block zero of the disk it is on, and a volume written at
  # nothing would never say so.
  #
  # desktopfs rather than FAT because this is the install, and what an install wants is what the
  # format was written for: every file laid down contiguously so that reading one is arithmetic, and
  # a tree of checksums whose root covers every byte of it. See services/storage.md.
  #
  # This is the complete system install rooted at the eventual /Desktop: applications, services,
  # libraries, package manifests, and boot configuration. Its bootstrap subset is duplicated in the
  # boot archive so the Loader can reach and hand its catalog over to this install. Sectors.txt is
  # beside them because a file of one block cannot show that a tree is walked correctly; it is the
  # same self-describing sectors Disk.img is made of, so a wrong block reads as a wrong sector
  # number rather than as plausible bytes.
  #############################################################

  volume_command = [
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
  volume_inputs = []

  foreach name : app_programs
    volume_command += ['--entry', '/Apps/' + name, program_bin_map[name]]
    volume_inputs += program_bin_map[name]
  endforeach

  # Python's standard library, beside the interpreter rather than under a lib/ of its own: it is
  # one file, and /Desktop/Apps is where ports/python/main.c tells the interpreter to look. See
  # apps/meson.build for why it is a zip and not a tree.
  volume_command += ['--entry', '/Apps/' + python_stdlib_name, python_stdlib]
  volume_inputs += python_stdlib

  foreach name, file : system_libraries
    volume_command += ['--entry', '/Libraries/' + name, file]
    volume_inputs += file
  endforeach

  # The installed fonts, which library/font opens at /Desktop/Fonts. On the volume rather than in
  # the boot archive for the reason libfont.so and libwindow.so are: nothing that boots draws.
  # fonts/README.md says where each file came from and what it is for.
  foreach name : font_files
    volume_command += ['--entry', '/Fonts/' + name, files('fonts' / name)[0]]
    volume_inputs += files('fonts' / name)
  endforeach

  volume_command += [
    '--entry',
    '/Configuration/Boot.json',
    boot_configuration,
    '--entry',
    '/Configuration/Log.json',
    log_configuration[0],
  ]
  volume_inputs += boot_configuration
  volume_inputs += log_configuration

  # Every toybox command, linked to the one binary that holds them all. This is how upstream
  # installs a multicall binary and it is the whole of what gives a command a name: the shell finds
  # the link on PATH, the Loader walks through it to the image, and the image reads the name it was
  # entered under out of argv[0]. Nothing in the shell has to know the list.
  foreach name : toybox_commands
    volume_command += ['--symlink', '/Apps/' + name, 'toybox']
  endforeach

  foreach name : service_programs
    volume_command += ['--entry', '/Services/' + name, program_bin_map[name]]
    volume_inputs += program_bin_map[name]
  endforeach

  foreach manifest : service_manifests
    volume_command += [
      '--entry',
      '/Manifests/Packages/' + fs.name(manifest),
      manifest,
    ]
    volume_inputs += manifest
  endforeach

  volume_command += ['--fixture', '/Test/Sectors.txt', '600']

  # Two links to that fixture, one named from where it sits and one from the root, because those
  # are the two things a walk has to do differently: a relative target continues from the directory
  # the link was found in, and an absolute one starts again from the root the walk was given.
  volume_command += [
    '--symlink',
    '/Test/Relative.txt',
    'Sectors.txt',
    '--symlink',
    '/Test/Absolute.txt',
    '/Desktop/Test/Sectors.txt',
  ]

  volume_image = custom_target(
    'Volume.img',
    output: 'Volume.img',
    input: volume_inputs,
    command: volume_command,
    build_by_default: true,
  )

  #############################################################
  # Data
  #
  # A second desktopfs volume, mounted under /Volumes, and the one thing on the machine that can be
  # written to: the volume above is /Desktop, the system's own install, and it is mounted read-only,
  # so without this there would be no writable file system to test writing against, or to use.
  #
  # It is also the home volume, which Boot.json names by the same identity it names the other two
  # by, and /Home is a link to the directory below. The shell's startup file is seeded here rather
  # than installed beside the binary: everything under a home is the user's to change, so it goes
  # on the volume that can be changed and is written once, when the image is made.
  #
  # One file beside it, so that a test has something to overwrite as well as something to create.
  #############################################################

  data_image = custom_target(
    'Data.img',
    output: 'Data.img',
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
  alias_target('disk', boot_disk, volume_image, data_image, usb_test_image)

endif  # user_space_supported

# The boot medium is what differs most between the two machines, and it is not a
# preference. The PC needs a GRUB ISO because it boots Multiboot2 and QEMU's
# -kernel implements Multiboot1 only (see the note above the ISO target). The
# virt board takes the architecture's own flat image, which tools/mkarm64image.py
# wraps the kernel ELF in -- the ELF the same loader will also accept is a
# dead end, because that path hands over neither the devicetree nor the ramdisk.
if machine == 'pc'
  qemu_binary = 'qemu-system-x86_64'

  # -cpu core2duo to match the -march=core2 in standard_flags. QEMU's default
  # model is qemu64, which is deliberately conservative and stops short of
  # SSSE3 -- so a build that targets core2 was always entitled to emit
  # instructions this VM does not implement.
  # q35 rather than QEMU's default i440FX, which is the difference between a PC
  # whose PCI configuration space can be reached from ring three and one whose
  # cannot. i440FX publishes no MCFG table, so configuration space is only at the
  # CF8/CFC I/O ports -- and a program cannot touch a port, by two independent
  # mechanisms. q35 memory maps it, which is what every machine built this century
  # does and what a user mode bus driver needs.
  qemu_machine_args = [
    '-M',
    'q35',
    # Everything the kernel emits goes out QEMU's debug console at port 0xe9 --
    # see kernel/machine/pc/debugcon.cpp. The 16550 at 0x3f8 is left alone
    # rather than removed with -serial none: nothing drives it any more, but it
    # is still a device ACPI describes, and taking it away is one device fewer
    # in the table and the end of the only acpi:PNP0501 drivers/nulldriver has
    # to decline.
    '-debugcon',
    'stdio',
    '-cpu',
    'core2duo',
    '-smp',
    '4',
    # The same devices the virt board is given, on the bus this machine has them
    # on.
    '-device',
    'virtio-rng-pci',
    '-device',
    'qemu-xhci,id=xhci,msi=off,msix=on',
    # The display. -vga none because QEMU would otherwise give this machine a
    # second display adapter nothing drives, and two of them are two consoles in
    # the window with only one of them painted. The kernel's VGA text mode went
    # with kernel::console -- see services/output.md -- so there is nothing left
    # that wants the standard adapter.
    '-vga',
    'none',
    '-device',
    'virtio-gpu-pci,xres=@0@,yres=@1@'.format(display_width, display_height),
    '-device',
    'virtio-keyboard-pci',
    # A tablet rather than a mouse, so that the pointer reports where it is instead of how far it
    # moved. In a virtual machine that is what makes the host's cursor and the guest's coincide
    # without a pointer grab, and it is what lets a test drive the pointer over VNC -- whose own
    # PointerEvent carries an absolute position -- and then assert where it ended up.
    '-device',
    'virtio-tablet-pci',
    # The boot disk, which SeaBIOS runs GRUB out of. bootindex says to boot it rather than any of
    # the drives behind it, none of which has a boot sector.
    '-drive',
    'if=none,format=raw,id=boot0,file=' + boot_disk.full_path(),
    '-device',
    'virtio-blk-pci,drive=boot0,bootindex=0',
    # The system install, and the volume anything is allowed to write to. A drive apiece rather
    # than partitions of the one above, so that a build costs one copy of each.
    '-drive',
    'if=none,format=raw,id=volume0,file=' + volume_image.full_path(),
    '-device',
    'virtio-blk-pci,drive=volume0',
    '-drive',
    'if=none,format=raw,id=data0,file=' + data_image.full_path(),
    '-device',
    'virtio-blk-pci,drive=data0',
    # And the pattern disk, which is the block driver's fixture: it holds no file system and is
    # here to check that a read comes back with the sector that was asked for.
    '-drive',
    'if=none,format=raw,id=disk0,file=' + disk_image.full_path(),
    '-device',
    'virtio-blk-pci,drive=disk0',
  ]
  qemu_depends = [boot_disk, volume_image, data_image, disk_image, usb_test_image]
else
  qemu_binary = 'qemu-system-aarch64'

  # The host processor, where it is the same processor. Hypervisor.framework runs
  # aarch64 guest code on Apple silicon outright rather than translating it, which
  # is what the port is checked against real hardware with short of booting a
  # board: caches, memory ordering and speculation become the machine's rather
  # than an emulator's idea of them, and the two bugs the timer and Pte::update
  # comments describe are what that found.
  #
  # Off by default all the same, because it is not faster here: a test run takes
  # 25 seconds against 17. Guest code runs faster, so what costs more is
  # everything that leaves the guest -- a device register is a trap here and a
  # function call under emulation. Which device work is not settled; the volume
  # is ruled out, since removing 97% of the block transfers left the ratio
  # unmoved. README.md in kernel/arch/aarch64 has the numbers.
  #
  # Two things follow from asking for it and neither is a preference. -cpu host,
  # because a hypervisor cannot present a processor the host is not; the kernel
  # targets armv8-a, which every Apple core is. And msi=gicv2m, because the
  # interrupt controller is the host's own and has no translation service to
  # offer: QEMU refuses "ITS not supported on HVF when using the hardware vGIC"
  # and answers with a GICv2m frame instead, which arch/aarch64/v2m.cpp drives.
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
  qemu_machine_args = [
    '-M',
    qemu_accelerated ? 'virt,gic-version=3,msi=gicv2m,accel=hvf' : 'virt,gic-version=3',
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
    # guessing -- see devicetreeInitrd. The PC gets the same bytes as the sole
    # Multiboot2 module instead.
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
    '-device',
    'virtio-keyboard-device',
    # And a pointer, absolute for the reason the q35 line above gives.
    '-device',
    'virtio-tablet-device',
    # And a disk, whose every sector says which sector it is -- see
    # tools/mkdisk.py. There is no filesystem, so what a block driver is checked
    # against is that the bytes at a sector are the bytes written to that sector,
    # which an image of identical sectors could not show.
    '-drive',
    'if=none,format=raw,id=disk0,file=' + disk_image.full_path(),
    '-device',
    'virtio-blk-device,drive=disk0',
    # And the three media, the same files a Pi would be given. This board reads nothing off the
    # boot disk -- it has no firmware that touches one, which is why the kernel and the archive are
    # handed over above -- but it is attached anyway, because what is on it is mounted like any
    # other volume once the system is up.
    '-drive',
    'if=none,format=raw,id=boot0,file=' + boot_disk.full_path(),
    '-device',
    'virtio-blk-device,drive=boot0',
    '-drive',
    'if=none,format=raw,id=volume0,file=' + volume_image.full_path(),
    '-device',
    'virtio-blk-device,drive=volume0',
    '-drive',
    'if=none,format=raw,id=data0,file=' + data_image.full_path(),
    '-device',
    'virtio-blk-device,drive=data0',
    # The PL011 is this board's console and its debug port both, so unlike the
    # PC there is one stream and it is a serial one.
    '-serial',
    'stdio',
  ]
  qemu_depends = [
    arm64_image,
    boot_archive,
    boot_disk,
    volume_image,
    data_image,
    disk_image,
    usb_test_image,
  ]
endif

qemu = find_program(qemu_binary, dirs: extra_bin_dirs, required: false)

if qemu.found()
  # The window, on the one host this is developed on.
  #
  # QEMU's Cocoa display creates its window without a resize control and only ever adds one under
  # "Zoom To Fit" -- zoomToFit: exclusive-ors NSWindowStyleMaskResizable onto the style mask, and
  # nothing else sets it -- so without this there is no corner to drag, and a display driver that
  # asks the device its mode has nothing that would ever change the answer.
  #
  # Only on macOS: cocoa is not a display type a QEMU built for another host has, and naming one it
  # does not have is a run target that refuses to start.
  #
  # Before qemu_extra_args and not after, because the last -display QEMU is given is the one it
  # uses. That is what lets -Dqemu_extra_args name a different one, and what lets tools/run.py add
  # "-display none" for a headless run.
  qemu_display_arguments = (
    build_machine.system() == 'darwin' ? ['-display', 'cocoa,zoom-to-fit=off'] : []
  )

  qemu_common_arguments = qemu_machine_args + [
    '-m',
    get_option('qemu_memory'),
    '-no-reboot',
    '-no-shutdown',
  ] + qemu_display_arguments + get_option('qemu_extra_args')
  qemu_common = [qemu] + qemu_common_arguments

  run_target('run', command: qemu_common, depends: qemu_depends)

  # Halted at reset with a gdbstub on :1234. This is what the VS Code F5
  # configuration attaches to.
  run_target('debug', command: qemu_common + ['-s', '-S'], depends: qemu_depends)

  # And the same command line as a file, because a run_target is only runnable:
  # nothing can read what it was given, so a script that wants this machine with
  # one argument changed -- no window, a gdb stub -- would have to assemble it a
  # second time. tools/run.py reads this instead, and runs it from this directory
  # the way ninja does.
  custom_target(
    'qemu-command.txt',
    output: 'qemu-command.txt',
    command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + qemu_common_arguments,
    build_by_default: true,
  )
else
  warning(
    qemu_binary + ' not found: the "run" and "debug" targets are unavailable.',
  )
endif
