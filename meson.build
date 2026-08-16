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

#############################################################
# Toolchain discovery
#
# The old Makefile hardcoded /opt/homebrew/bin/x86_64-elf-{ld,objcopy}, which
# broke on Intel Macs and gave a bare "file not found" when binutils was
# missing. Discover instead, and fail with something actionable.
#############################################################

extra_bin_dirs = ['/opt/homebrew/bin', '/usr/local/bin', '/usr/bin']

cross_tool_help = {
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

# The linker is ld.lld rather than x86_64-elf-ld, and the reason is the
# -flto=thin in standard_flags below: every object this build produces is LLVM
# bitcode, and a linker that cannot read bitcode cannot link them. GNU ld reads
# it only through the LLVM plugin (LLVMgold), which upstream does not build on
# macOS, so binutils is not an option here regardless of version.
#
# The archives are written by llvm-ar for the same reason, and the cross file
# names it. binutils ar cannot see a symbol inside a bitcode member, so the
# index it wrote for the base library described the 16 symbols in its assembly
# objects and left the other 2855 out. lld covered for that by scanning the
# members itself -- the images either way are identical section for section --
# but a correct index is not something to leave resting on a fallback.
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
mkbootarchive_tool = find_program(meson.project_source_root() / 'tools' / 'mkbootarchive.py')
mkiso_tool = find_program(meson.project_source_root() / 'tools' / 'mkiso.py')
syscalls_tool = find_program(meson.project_source_root() / 'tools' / 'syscalls.py')

#############################################################
# Flag groups  (old Makefile lines 8-19)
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
standard_flags = [
  '-integrated-as',
  '-march=core2',
  '-target',
  'x86_64-pc-elf',
  '-O3',
  '-g',
  '-flto=thin',
  '-ffunction-sections',
  '-fdata-sections',
  '-fwhole-program-vtables',
]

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
preproc_flags = standard_flags + [
  '-mno-red-zone',
  '-ffreestanding',
  '-fexceptions',
  '-D__ELF__',
  '-D__LLVM_LIBC__=1',
  '-DDBG',
]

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
kernel_flags = [
  '-mcmodel=large',
  '-D_LIBUNWIND_IS_NATIVE_ONLY',
  '-D_LIBCPP_BUILDING_LIBRARY',
  '-DLIBCXX_BUILDING_LIBCXXABI',
  '-DKERNEL',
]

# What everything in ring three is compiled with -- the libraries in library/
# and the programs in programs/ -- less the choice about position independence,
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

src_root = meson.project_source_root()

# The libcxx*/libunwind include variables and the generated __config_site all
# come from here. The public headers of libc++abi (cxxabi.h) and libunwind
# (unwind.h, libunwind.h, __libunwind_config.h, mach-o/) used to sit in
# kernel/include, reachable via -Iinclude; they now come from upstream directly.
subdir('external')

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
# libc++ precedes the C library rather than following it, and that order is load
# bearing twice over. libc++ ships its own <wchar.h> and <math.h> which reach the
# C library's underneath with #include_next, so being second would make them
# include themselves; and __mbstate_t.h finds mbstate_t by that same path, which
# is how libc++ gets it from a C library it does not recognise by name.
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
  '-I' + libcxx_include,
  '-I' + libcxxabi_include,
  '-I' + libunwind_include,
] + mlibc_c_include

#############################################################
# Subdirectories
#############################################################

subdir('kernel')

# Before programs, which link against the base library it builds.
subdir('library')
subdir('programs')

#############################################################
# Boot archive
#
# Everything the kernel needs before it can read a file system, packed into one
# blob by tools/mkbootarchive.py. The PC gets it as a single Multiboot2 module;
# a machine whose firmware has no module concept gets the same bytes as a
# ramdisk. See the docstring in that script for the format.
#
# Loader is what the kernel starts: it builds a process from that image and hands
# the archive on to it as a pageset. Everything after that the Loader starts
# itself, out of this same archive, which is why Test and Hello are here rather
# than being something the kernel is told about -- Test because the Loader starts
# it, and Hello because Test asks the Loader to.
#
# The order below is the order the entries are written and the order a reader
# walks them, so Loader is first.
#
# The shared objects ride along without being loaded. Nothing loads one yet: the
# Loader parses ELF and builds pagesets in user mode, but only for the static
# images it starts, and the dynamic half of that is a later phase. The archive is
# how anything reaches the machine before there is a file system, so having them
# here already is what makes writing that half a matter of writing it rather than
# also arranging for its input to exist. They are named by their sonames, which
# is what a DT_NEEDED entry in one of them says about another.
#############################################################

boot_archive = custom_target(
  'Boot.img',
  output: 'Boot.img',
  input: program_bins + service_manifests + [
    base_shared_library[0],
    cxx_shared_library[0],
    base_cpp_shared_library[0],
  ],
  command: [
    mkbootarchive_tool,
    '--output',
    '@OUTPUT@',
    '--entry',
    'Loader',
    program_bin_map['Loader'],
    '--entry',
    'Test',
    program_bin_map['Test'],
    '--entry',
    'Hello',
    program_bin_map['Hello'],
    '--entry',
    'Smoker',
    program_bin_map['Smoker'],
    # The manifest, whose name ends in .json because that is how the Loader
    # finds it: it walks the archive rather than being told where to look, so
    # declaring a service is adding a file here and nothing else.
    '--entry',
    'smoker.json',
    service_manifests[0],
    '--entry',
    'libbase.so',
    base_shared_library[0],
    '--entry',
    'libc++.so',
    cxx_shared_library[0],
    '--entry',
    'libbase-cpp.so',
    base_cpp_shared_library[0],
  ],
  build_by_default: true,
)

#############################################################
# Bootable ISO + QEMU
#
# NOTE: `qemu -kernel` cannot boot this kernel. kernel/machine/pc/main.cpp emits only
# a Multiboot2 header (MULTIBOOT2_HEADER_MAGIC) with no Multiboot1 fallback, and
# QEMU's -kernel loader implements Multiboot1 only. Hence a real GRUB ISO.
#############################################################

grub_cfg = src_root / 'binaries' / 'boot' / 'grub' / 'grub.cfg'

iso = custom_target(
  'Desktop.iso',
  output: 'Desktop.iso',
  input: [kernel_image, boot_archive],
  command: [
    mkiso_tool,
    '--output',
    '@OUTPUT@',
    '--staging',
    meson.current_build_dir() / 'staging',
    '--grub-cfg',
    grub_cfg,
    '--kernel',
    kernel_image,
    '--boot-archive',
    boot_archive,
  ],
  depend_files: [grub_cfg],
  # Not built by a bare `ninja`. Mastering the image is the slowest step here and
  # nothing but booting needs it, so it is left to the two targets that do: `ninja
  # iso` and `ninja run`, which depends on it. The trap that costs is running qemu
  # by hand after a plain build -- Desktop.iso is then whatever the last `ninja
  # run` left behind, and the boot is of a kernel that is no longer the one in the
  # tree.
  build_by_default: false,
  console: true,
)

alias_target('iso', iso)

qemu = find_program('qemu-system-x86_64', dirs: extra_bin_dirs, required: false)

if qemu.found()
  # -cpu core2duo to match the -march=core2 in standard_flags. QEMU's default
  # model is qemu64, which is deliberately conservative and stops short of
  # SSSE3 -- so a build that targets core2 was always entitled to emit
  # instructions this VM does not implement. Nothing noticed while the C library
  # was musl, because its string routines were hand-written assembly that never
  # went past SSE2. llvm-libc's are ordinary C++, and the first memset the
  # kernel executed died on a pshufb with an invalid opcode exception.
  qemu_common = [
    qemu,
    '-cdrom',
    iso.full_path(),
    '-cpu',
    'core2duo',
    '-m',
    get_option('qemu_memory'),
    '-serial',
    'stdio',
    '-smp',
    '4',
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
