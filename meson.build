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
  meson_version: '>= 1.3',
  default_options: [
    'buildtype=plain',
    'warning_level=0',
    'b_staticpic=false',
    'default_library=static',
  ],
)

if not meson.is_cross_build()
  error(
    'DesktopOS must be configured with a cross file:\n' + '    meson setup build/x86_64  --cross-file cross/x86_64-elf.ini\n' + '    meson setup build/aarch64 --cross-file cross/aarch64-elf.ini',
  )
endif

# Derive architecture from the cross file and select its default board.
# Reject an explicit board that belongs to another architecture.

arch = host_machine.cpu_family()

machine_arch = {
  'pc': 'x86_64',
  'arm64': 'aarch64',
}

default_machine = {
  'x86_64': 'pc',
  'aarch64': 'arm64',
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

# What the media are for. One build makes both modes' media from the same sources and upstream
# libraries; a mode decides whether the kernel defines DBG (DbgPrintf, the kernel self-tests and the
# checking that goes with them), whether first-party code is built with the undefined behavior
# checks (trap_sanitizer_flags), which program the Loader starts once the system volume is mounted,
# the log level, and whether the test suite and its fixtures are installed. "test" boots the suite, which starts a
# shell once it has passed; "production" is the product, and boots the shell. Each mode's media are
# staged in out/<arch>/<mode>; see building.md#the-build-directories.
build_modes = ['test', 'production']

# Where the build puts what it makes for people and tools: out/<arch>/sdk and out/<arch>/<mode>.
out_root = meson.project_source_root() / 'out' / arch

message('Building for ' + arch + ', machine ' + machine)

#############################################################
# Toolchain discovery
#############################################################

extra_bin_dirs = ['/opt/homebrew/bin', '/usr/local/bin', '/usr/bin']

# How an error about a missing host tool says to install it. README.md#build-it lists everything the build needs.
install_command = build_machine.system() == 'darwin' ? 'brew install ' : 'sudo apt install '

# The compiler, linker and binary tools are built from external/llvm-project by tools/toolchain.py, so they and the
# runtimes built below are one LLVM revision, and ThinLTO's bitcode never crosses a version. The cross file names the
# compiler and archiver from the same directory. See toolchain/README.md.
toolchain_bin = meson.project_source_root() / 'build' / 'toolchain' / 'install' / 'bin'

# Checked before anything is looked up, so a missing or stale toolchain is one error naming the command that builds it.
# find_program('ar') resolves to the cross file's entry, so what is checked is what writes the static libraries.
# rustc and cargo are checked too, since the SDK exports them and the test media hold its Rust fixture, and Go,
# which the SDK runs and builds the Go fixture with.
toolchain_check = run_command(
  find_program(meson.project_source_root() / 'tools' / 'check-toolchain.py'),
  '--toolchain-bin',
  toolchain_bin,
  '--rust',
  '--go',
  meson.get_compiler('c').cmd_array()[-1],
  meson.get_compiler('cpp').cmd_array()[-1],
  find_program('ar').full_path(),
  check: false,
)
if toolchain_check.returncode() != 0
  error('\n' + toolchain_check.stderr().strip())
endif

# ld.lld links every image directly (see tools/link-and-split.py), and objcopy splits each one's debug data out.
cross_tools = {
  'ld': find_program(toolchain_bin / 'ld.lld'),
  'objcopy': find_program(toolchain_bin / 'llvm-objcopy'),
}

# The same lld under its PE driver, which links the EFI boot loader.
lld_link = find_program(toolchain_bin / 'lld-link')

message('Toolchain: ' + toolchain_check.stdout().strip())

asmoffsets_tool = find_program(meson.project_source_root() / 'tools' / 'asmoffsets.py')
inline_offsets_tool = find_program(meson.project_source_root() / 'tools' / 'inline-offsets.py')
link_tool = find_program(meson.project_source_root() / 'tools' / 'link-and-split.py')
link_efi_tool = find_program(meson.project_source_root() / 'tools' / 'link-efi.py')
mkarm64image_tool = find_program(meson.project_source_root() / 'tools' / 'mkarm64image.py')
mkbootarchive_tool = find_program(meson.project_source_root() / 'tools' / 'mkbootarchive.py')
mkdesktopfs_tool = find_program(meson.project_source_root() / 'tools' / 'mkdesktopfs.py')
# The self-describing sector both image writers import for their --fixture files. It is imported
# rather than run, so image targets depend on it as a file.
mkdisk_source = files('tools/mkdisk.py')
mkdiskimage_tool = find_program(meson.project_source_root() / 'tools' / 'mkdiskimage.py')
mkfatimage_tool = find_program(meson.project_source_root() / 'tools' / 'mkfatimage.py')
# The partition tables both image writers use, the volume layout mkdiskimage reads superblocks
# with, and the case folding mkdesktopfs matches names by. Read rather than run, so targets depend
# on them as files.
mkimage_sources = files('tools/gpt.py', 'tools/desktopfs.py', 'user-include/text/casefold.h')
syscalls_tool = find_program(meson.project_source_root() / 'tools' / 'syscalls.py')
write_qemu_command_tool = find_program(
  meson.project_source_root() / 'tools' / 'write-qemu-command.py',
)

# The system volume's UUID. Nothing selects the volume by it: the namespace takes the volume whose
# seal the boot archive records (Desktop.seal below). Fixed rather than random so the image is the
# same for the same inputs and commit.
system_volume_uuid = '9ea9a1d0-4c1f-4d9a-9a1e-7a5f0d2b6c31'

# The FAT serial of the EFI system partition the build writes. Nothing selects the partition by it:
# it is mounted under /Volumes like any other volume.
boot_volume_serial = '424f4f54'

# The data volume's identity. Every build's data volume has this one; it is marked as a user volume,
# which is how the namespace finds it (services/storage.md#the-system-and-user-volumes). On the disk
# the system booted from, the namespace gives it one of its own (services/storage.md#a-first-boot),
# so it reaches the boot settings as firstBootVolume.
data_volume_uuid = '44415441-0000-4000-8000-000000000001'

# The initial screen size.
#
# Only QEMU's window uses it: the display driver reads the mode from the device, and the terminal
# lays out for whatever size it is given, so the resolution is decided here once and changes when
# the window is resized. The test suite is given the same values so it can check that the driver
# reported what was requested rather than a built-in constant.
display_width = 2560
display_height = 1920

# Production starts the desktop shell; tests start TestSuite. The desktop shell passes this session
# environment to applications and Terminal launches.
initial_programs = {'test': 'TestSuite', 'production': 'Shell'}
shell_environment = [
  'PATH=/Desktop/Tools:/Desktop/Apps',
  'HOME=/Home',
  # What programs that run a command or a shell for the person run, such as Vim and fzf.
  'SHELL=/Desktop/Tools/zsh',
  # In memory, so temporary files never reach a disk; see services/files.md#temporary-files.
  'TMPDIR=/tmp',
  # xterm-256color rather than a name unique to this terminal. TERM names share one namespace with
  # every other terminal, and a program seeing an unknown name has nothing to look up: CPython's
  # line editor keeps built-in capability tables keyed by name and falls back to `dumb`, refusing to
  # run. Using the name every terminal emulator uses declares xterm compatibility, which
  # services/terminal.md describes and ports/zsh/termcap.c implements.
  'TERM=xterm-256color',
  'COLORTERM=truecolor',
  # LANG is left unset, so programs follow the region settings (library/locale.md#the-c-library).
  # Every locale's LC_CTYPE is UTF-8 (library/text.md); naming it here tells programs that look for
  # UTF-8 in the variables rather than asking for the codeset, and is what ssh forwards.
  'LC_CTYPE=C.UTF-8',
  # The key agent, which ssh and git reach for the person's keys; see services/keys.md.
  'SSH_AUTH_SOCK=/dev/ssh-agent',
  'PWD=/Home',
]
initial_environments = {'test': [], 'production': shell_environment}

# The system.log settings schema, whose default level (info) is the same in both modes. See
# services/output.md.
log_schema = files('services/logger/log.schema.json')[0]

# Each mode's system.boot settings schema, whose defaults are these values. See library/settings.md
# for why it is read-only.
boot_configurations = {}
foreach mode : build_modes
  quoted_environment = []
  foreach entry : initial_environments[mode]
    quoted_environment += '"' + entry + '"'
  endforeach

  boot_configuration_data = configuration_data()
  boot_configuration_data.set('INITIAL_PROGRAM', initial_programs[mode])
  boot_configuration_data.set('FIRST_BOOT_VOLUME', 'desktopfs:' + data_volume_uuid)
  boot_configuration_data.set('INITIAL_ENVIRONMENT', '[' + ', '.join(quoted_environment) + ']')

  # Trace categories. A configuration key rather than a compiled-in constant, like the log level,
  # since what to measure is decided after the build.
  boot_configuration_data.set('TRACE_CATEGORIES', get_option('trace_categories'))

  boot_configurations += {
    mode: configure_file(
      input: 'services/loader/boot.json.in',
      output: mode + '-Boot.json',
      configuration: boot_configuration_data,
    ),
  }
endforeach

# The shell's startup files, plain files for the same reason: nothing in them is the build's
# decision. The system's settings are installed under /Desktop/Data, and the user's .zshrc, which
# sources them, is seeded into the user volume, since it is the user's to edit and /Desktop is
# read-only. See the Data section below and ports/zsh/README.md.
zsh_system_zshrc = files('ports/zsh/zshrc')[0]
zsh_default_zshrc = files('ports/zsh/home.zshrc')[0]

# mtools formats and fills the volume image's FAT partition. Checked here so a missing tool is a
# configuration error naming the install command, rather than a build failing partway through
# writing an image. See tools/mkfatimage.py's docstring for why the partition table is written there
# and not the file system.
foreach tool : ['mformat', 'mmd', 'mcopy']
  if not find_program(tool, dirs: extra_bin_dirs, required: false).found()
    error(
      'Required tool "' + tool + '" was not found on PATH.\n' + 'Install it with:  ' + install_command + 'mtools',
    )
  endif
endforeach

# One parser built into each side of the system. The kernel and user space have different C
# libraries and cannot share an object, but both compile this source rather than separate
# implementations of the boot archive format.
boot_archive_source = files('common/boot_archive.cpp')

# The two parts of the terminal that are rules rather than device code: key interpretation and
# escape sequence parsing. Also compiled into TestSuite, so both can be checked without a keyboard
# or screen, as is the line discipline, which libbase-cpp has but does not export.
terminal_input_source = files('services/terminal/keys.cpp', 'services/terminal/escape.cpp')
terminal_discipline_source = files('library/base-cpp/discipline.cpp')

# Window frame geometry, which the Compositor draws and TestSuite measures: the suite requests a
# window and checks it received the screen minus exactly this frame. Compiled into both, like the
# line discipline above.
compositor_frame_source = files('services/compositor/frame.cpp')

# HID report descriptor parsing, compiled into TestSuite as well as the drivers using it: descriptor
# interpretation is arithmetic over bits, and QEMU's two devices do not exercise enough of it.
hid_report_source = files('drivers/hid/report.cpp')

# The same arrangement for the device table, for the same reason: the kernel writes it, a program
# reads it, and they cannot share an object.
device_table_source = files('common/device_table.cpp')

# The same for a devicetree, which the kernel starts from and the Devicetree service reads devices
# out of.
devicetree_source = files('common/devicetree.cpp')

# The same for LZ4's block format, which both sides produce and read: the volume writer compresses
# with tools/lz4.py and DesktopFs decompresses, while the kernel's compressed page store does both.
# One implementation serves user space.
lz4_source = files('common/lz4.cpp')

# The fonts the system draws with, installed at /Desktop/Fonts and found there by drawing's font
# manager (library/drawing/README.md#text): Noto Sans for the UI, JetBrainsMono Nerd Font Mono for
# the terminal, the fonts drawn to the metrics of the families pages name (Arial's and Times New
# Roman's among them) and Roboto, and the Noto fonts fallback draws other scripts, symbols, math and
# emoji with. Committed under fonts/ rather than taken from a submodule; fonts/README.md explains why
# and records each font's source and use.
font_files = [
  'NotoSans.ttf',
  'NotoSans-Italic.ttf',
  'CascadiaCode-Regular.ttf',
  'CascadiaCode-Bold.ttf',
  'JetBrainsMonoNerdFontMono-Regular.ttf',
  'JetBrainsMonoNerdFontMono-Bold.ttf',
  'Arimo.ttf',
  'Arimo-Italic.ttf',
  'Tinos-Regular.ttf',
  'Tinos-Bold.ttf',
  'Tinos-Italic.ttf',
  'Tinos-BoldItalic.ttf',
  'Cousine-Regular.ttf',
  'Cousine-Bold.ttf',
  'Cousine-Italic.ttf',
  'Cousine-BoldItalic.ttf',
  'Carlito-Regular.ttf',
  'Carlito-Bold.ttf',
  'Carlito-Italic.ttf',
  'Carlito-BoldItalic.ttf',
  'Caladea-Regular.ttf',
  'Caladea-Bold.ttf',
  'Caladea-Italic.ttf',
  'Caladea-BoldItalic.ttf',
  'Gelasio.ttf',
  'Gelasio-Italic.ttf',
  'ComicRelief-Regular.ttf',
  'ComicRelief-Bold.ttf',
  'Roboto.ttf',
  'Roboto-Italic.ttf',
  'NotoSansArabic.ttf',
  'NotoSansArmenian.ttf',
  'NotoSansBengali.ttf',
  'NotoSansDevanagari.ttf',
  'NotoSansEthiopic.ttf',
  'NotoSansGeorgian.ttf',
  'NotoSansGujarati.ttf',
  'NotoSansGurmukhi.ttf',
  'NotoSansHebrew.ttf',
  'NotoSansKannada.ttf',
  'NotoSansKhmer.ttf',
  'NotoSansLao.ttf',
  'NotoSansMalayalam.ttf',
  'NotoSansMyanmar.ttf',
  'NotoSansOriya.ttf',
  'NotoSansSinhala.ttf',
  'NotoSansTamil.ttf',
  'NotoSansTelugu.ttf',
  'NotoSansThai.ttf',
  'NotoSansCJK-Regular.ttc',
  'NotoSansSymbols.ttf',
  'NotoSansSymbols2-Regular.ttf',
  'NotoSansMath-Regular.ttf',
  'Noto-COLRv1.ttf',
]

#############################################################
# Flag groups
#############################################################

# ThinLTO enables optimization across translation units while retaining parallel, incremental links.
# Function and data sections permit dead-section removal after whole-archive links. Apply vtable
# metadata flags consistently across participating C++ objects. Whole-program visibility is
# appropriate only for closed static links. Architecture baselines must agree with the selected QEMU
# CPU.
arch_baseline_flags = {
  'x86_64': ['-march=x86-64-v3'],
  'aarch64': ['-march=armv8-a'],
}

# Every function keeps a frame record, leaf functions included, which is what the sampling profiler
# walks (library/trace.md#frame-records). Clang already keeps them for both triples except in
# aarch64 leaf functions, where a sample would skip the caller; naming both flags keeps the walk
# independent of the driver's defaults. The SDK passes them on to the ports.
frame_pointer_flags = ['-fno-omit-frame-pointer', '-mno-omit-leaf-frame-pointer']

# The version of DesktopOS this tree is: a release's name, or with +dev the release it follows
# (building.md#releases, tools/version.py). The kernel prints it as it starts, uname and
# /etc/os-release give it to programs, and the SDK's description carries it. Only the tree says what
# it is, never the checkout's history, so a commit alone compiles nothing again.
fs = import('fs')
desktop_version = fs.read('version.txt').strip()
desktop_version_flag = '-DDESKTOP_VERSION="' + desktop_version + '"'

# No file name compiled into an object names a directory of the build machine, so an image says
# nothing about where it was built and is the same from any checkout. Files are named relative to
# the repository (building.md#file-names). Meson names the sources relative to the build directory
# (../../kernel/...), and an absolute include path names headers by the checkout's directory, so
# __FILE__, which asserts and panics print, loses either prefix. Debug data records the build
# directory relative to the repository (build/<arch>) and the repository relative to the build
# directory, so a debugger or llvm-symbolizer run from the repository finds the sources. A more
# specific map, such as the kernel's, wins over these. The SDK does not pass them on: desktop-cc
# maps the SDK's directory and the port's (library/sdk.md#file-names).
build_to_source = fs.relative_to(meson.project_source_root(), meson.project_build_root())
file_prefix_flags = [
  '-fmacro-prefix-map=' + meson.project_source_root() + '/=',
  '-fmacro-prefix-map=' + build_to_source + '/=',
  '-fdebug-prefix-map=' + meson.project_source_root() + '/=' + build_to_source + '/',
  '-fdebug-compilation-dir=' + fs.relative_to(meson.project_build_root(), meson.project_source_root()),
]

standard_flags = [
  '-integrated-as',
  '-O3',
  '-g',
  '-flto=thin',
  '-ffunction-sections',
  '-fdata-sections',
  '-fwhole-program-vtables',
] + frame_pointer_flags + arch_baseline_flags[arch] + file_prefix_flags

# The kernel is compiled for bare-metal ELF. User space is compiled for the DesktopOS target, which
# the toolchain's patches add (toolchain/README.md#the-target): the same ABI, with the system's
# predefined macros, and a driver that links against a sysroot such as the SDK.
kernel_target_flags = ['-target', {'x86_64': 'x86_64-pc-elf', 'aarch64': 'aarch64-unknown-elf'}[arch]]
user_triple = arch + '-unknown-desktopos'
user_target_flags = ['--target=' + user_triple]

# libc++ configuration booleans come from generated __config_site. __LLVM_LIBC__
# must also be defined before libc++ headers select locale and errno support.
# Disable the x86-64 red zone because interrupts use the kernel stack; AAPCS64
# has no red zone and does not accept that compiler flag.
arch_preproc_flags = {
  'x86_64': ['-mno-red-zone'],
  'aarch64': [],
}

# Hosted rather than -ffreestanding, as user space is and as Linux is on these architectures, so the
# compiler may treat the C library's functions as builtins, copying a few bytes inline rather than
# calling memcpy. It may also call those it knows of, and the kernel defines them: memcpy, memmove,
# memset, memcmp and strlen from llvm-libc, which kernel_libc compiles freestanding so none calls
# itself, and malloc, calloc, realloc, free, abort and what printf and fprintf become; a call to any
# other fails the link.
# No C++ runs before the MMU is on, where llvm-libc's unaligned loads and stores would fault on
# aarch64.
preproc_flags = standard_flags + kernel_target_flags + arch_preproc_flags[arch] + [
  '-fexceptions',
  '-D__ELF__',
  '-D__LLVM_LIBC__=1',
]

# Undefined behavior checks that execute a trap instruction instead of calling a runtime, for code
# that only ships in test media. The trap arrives as an exception, which the kernel's fault report
# already locates. Keeping the checks unmerged costs a little size but lets the report name the line
# that failed. vptr needs a runtime and is left out. So is function, which reads the word before
# every function pointer it calls through: a page fault of its own for code at the start of a
# mapping, such as what a JIT or the suite's execution tests write.
trap_sanitizer_flags = [
  '-fsanitize=undefined',
  '-fsanitize-trap=undefined',
  '-fno-sanitize=vptr,function',
  '-fno-sanitize-merge=undefined',
]

# What the kernel's own code adds per mode; see kernel/meson.build.
kernel_mode_flags = {
  'test': ['-DDBG', desktop_version_flag] + trap_sanitizer_flags,
  'production': [desktop_version_flag],
}

c_flags = preproc_flags + [
  '-nostdlibinc',
  '-fvisibility=hidden',
]

# Kernel flags. Keep _LIBUNWIND_IS_NATIVE_ONLY consistent across libunwind and
# its callers: it controls unwind cursor size and limits kernel stack use.
# Runtime math code uses FP/SIMD, so the trap frame saves those registers instead
# of applying -mgeneral-regs-only to only part of the kernel.
#
# The kernel is position independent, in each architecture's default code model, so boot can run it
# wherever it chooses (kernel/layout.md): code reaches the image relative to itself, and only the
# pointers stored in it need relocating. -fstack-protector-strong guards every function with an
# array or an address-taken local against its frame being overwritten past its end, with the canary
# in kernel/kernel/interop.cpp. It covers the kernel's libc++, libc++abi, libunwind and llvm-libc as
# well as its own code. See hardening.md.
kernel_flags = [
  '-fPIE',
  '-fstack-protector-strong',
  '-D_LIBUNWIND_IS_NATIVE_ONLY',
  '-D_LIBCPP_BUILDING_LIBRARY',
  '-DLIBCXX_BUILDING_LIBCXXABI',
  '-DKERNEL',
]

# User-space flags use mlibc headers rather than the kernel's llvm-libc headers. Hosted, so the
# compiler may treat the C library's functions as builtins, copying a few bytes inline rather than
# calling memcpy, and main is the C library's entry point whatever its signature. What implements
# those functions, mlibc, compiler-rt's builtins and llvm-libc's memory functions, is freestanding,
# as each upstream builds it, which also keeps each from being compiled into a call to itself.
# -fstack-protector-strong guards frames with a canary the C library keeps in the global
# __stack_chk_guard, seeded from AT_RANDOM before anything else runs (hardening.md); the SDK passes
# it on to ports. Unwind tables are needed even for C frames crossed by exceptions. ThinLTO requires
# a matching compiler and linker version. _LIBUNWIND_IS_NATIVE_ONLY must match in libunwind and
# every caller because it changes unw_cursor_t's layout.
user_flags = standard_flags + user_target_flags + [
  '-nostdlibinc',
  '-fstack-protector-strong',
  '-funwind-tables',
  '-D_LIBUNWIND_IS_NATIVE_ONLY',
]

# Libraries use PIC and share those objects with static archives. Programs are position-independent
# executables, placed wherever the Loader finds room, which is never in the low 4 GB
# (kernel/memory/reservations.md#the-low-4-gb).
user_program_flags = user_flags + ['-fPIE']

# Hide first-party symbols unless marked Export. Inline definitions are hidden
# as well. mlibc's public/internal distinction is handled by the link version
# script rather than applying this flag to all of its source.
user_visibility_flags = ['-fvisibility=hidden', '-fvisibility-inlines-hidden']

# Export vtables and RTTI so exception types such as kj::Exception retain one
# identity across shared libraries. Functions keep hidden visibility.
# Clang exposes this option only through -Xclang.
user_type_visibility_flags = ['-Xclang', '-ftype-visibility=default']

# Exceptions and RTTI, supported by library/cxx supplying libc++abi and libunwind for the __cxa_*
# and _Unwind_* symbols that throw and typeid need.
#
# Both are set here rather than per target. RTTI decides whether a class with virtual functions gets
# a typeinfo, and exceptions decide whether a call site gets a landing pad; translation units
# compiled differently agree about names but not about what is behind them. mlibc is compiled the
# same way for that reason, even though nothing in it throws: an exception raised above it must
# unwind through its frames, which -funwind-tables in user_flags provides.
user_cxx_flags = ['-std=gnu++23', '-Wall', '-fexceptions', '-frtti']

# C++23 for the kernel, matching the gnu++23 libc++ and libc++abi are built with (see
# kernel/meson.build). The constexpr page table construction in kernel/memory depends on it.
cxx_flags = ['-std=gnu++23', '-Wall']

# Apply -Wall -Werror to first-party targets after inherited warning flags.
# Compile upstream sources separately so their warning policy does not suppress
# ours or make dependency updates fail on unrelated diagnostics.
first_party_warning_flags = ['-Wall', '-Werror']

src_root = meson.project_source_root()

# The libcxx*/libunwind include variables and the generated __config_site come from here. The public
# headers of libc++abi (cxxabi.h) and libunwind (unwind.h, libunwind.h, __libunwind_config.h,
# mach-o/) come directly from upstream.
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
  'ramdisk writer',
  libc_python,
  args: files('tools/mkinitrd_test.py'),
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
  'install publishing',
  libc_python,
  args: files('tools/publish_test.py'),
)

test(
  'desktop driver',
  libc_python,
  args: files('tools/drive_test.py'),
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
  timeout: 120,
)

test(
  'unicode tables',
  libc_python,
  args: files('tools/unicode_tables_test.py'),
  timeout: 120,
)

test(
  'block compression',
  libc_python,
  args: files('tools/lz4_test.py'),
)

# The same format from the C++ side. tools/lz4_test.py checks that the Python compressor and
# decompressor agree; this checks the C++ pair, and that the C++ decompressor rejects invalid input,
# which the Python suite cannot test since the Python decompressor only sees blocks it made. The
# running system reading a compressed install volume is what holds the two implementations to one
# format.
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

# The EFI loader's TFTP client against a simulated server that loses datagrams. The client is
# independent of UEFI for this reason; QEMU's own TFTP server grants no windows and loses nothing,
# so a network boot under QEMU exercises only part of it.
tftp_native_test = executable(
  'tftp-test',
  files('kernel/machine/efi/tftp_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('network boot TFTP client', tftp_native_test)

# What the EFI loader adds to an ARM machine's devicetree, read back as the kernel reads it.
loader_devicetree_native_test = executable(
  'loader-devicetree-test',
  devicetree_source + files('kernel/machine/efi/devicetree_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common',
    '-I' + meson.project_source_root() / 'common-include',
  ] + first_party_warning_flags,
)
test('loader devicetree', loader_devicetree_native_test)

# The kernel's choice of idle state, against the XPS 13's states and the patterns of idle periods
# that shaped it. Of QEMU's machines only the Mac model gives its processors more than one.
idle_choice_native_test = executable(
  'idle-choice-test',
  files('kernel/kernel/idlechoice_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'kernel/include',
  ] + first_party_warning_flags,
)
test('idle state choice', idle_choice_native_test)

# The kernel's choice of a processor's frequency, and that of a cluster of them, which QEMU shows
# nothing of outside the Mac model.
governor_native_test = executable(
  'governor-test',
  files('kernel/kernel/governor_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'kernel/include',
  ] + first_party_warning_flags,
)
test('processor speed choice', governor_native_test)

# The reader every ARM machine's description comes through, with what the virt board's tree has none
# of. Built for either architecture, since it touches no hardware.
devicetree_native_test = executable(
  'devicetree-test',
  devicetree_source + files('common/devicetree_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
  ] + first_party_warning_flags,
)
test('devicetree reading', devicetree_native_test)

# How the kernel tags each architecture's translations, against a model of the processors' TLBs.
# QEMU emulates no PCIDs, and a run uses up the ASIDs only when tlbtags= leaves it few. Both are
# built for either architecture, since neither header touches hardware.
foreach tagged_arch, tags : {'x86_64': 'PCID', 'aarch64': 'ASID'}
  test(
    tags + ' allocation',
    executable(
      tags.to_lower() + '-test',
      files('kernel/arch' / tagged_arch / 'tlb_test.cpp'),
      native: true,
      dependencies: dependency('threads', native: true),
      cpp_args: [
        '-std=gnu++23',
        '-I' + meson.project_source_root() / 'kernel/arch' / tagged_arch / 'include',
      ] + first_party_warning_flags,
    ),
  )
endforeach

# The local interrupt controller the kernel gives a guest's processors, whose registers are the
# guest's to write as it likes. Built for either architecture, since the header touches no hardware.
test(
  'guest interrupt controller',
  executable(
    'guest-apic-test',
    files('kernel/arch/x86_64/guest_apic_test.cpp'),
    native: true,
    cpp_args: [
      '-std=gnu++23',
      '-I' + meson.project_source_root() / 'kernel/arch/x86_64/include',
    ] + first_party_warning_flags,
  ),
)

test(
  'toybox port generator',
  libc_python,
  args: files('tools/toybox_port_test.py'),
)

test(
  'SDK driver and export',
  libc_python,
  args: files('tools/sdk_test.py'),
)

test(
  'trace decoding and reporting',
  libc_python,
  args: files('tools/trace_report_test.py'),
)

# Decoding traced messages needs pycapnp and the capnp compiler, as describing a schema does, to
# build the messages it decodes and the description it decodes them with.
test(
  'RPC message decoding',
  rpc_python,
  args: [files('tools/rpc_messages_test.py'), '--capnp', capnp_tool],
)

# Generates system call numbers, dispatch and stubs from the declarations in
# common-include/base/system. Placed before the include lists below, which include its output
# directory, and before both consumers.
subdir('common-include')

# The last three entries are the C library, and their order matters. common-include/libc holds
# headers the kernel owns outright (currently <pthread.h>, which llvm-libc cannot supply for a
# non-Linux target) and comes first so it takes precedence. Then the headers generated from
# llvm-libc's YAML, then llvm-libc's include root, where those generated headers find the
# llvm-libc-types/ and llvm-libc-macros/ fragments they include by name.
#
# See the llvm-libc section of external/meson.build.
kernel_include = [
  '-I' + src_root / 'common-include',
  # The generated half of common-include/base/system. It mirrors the source directory, so generated
  # and hand-written headers are both <base/system/...>.
  '-I' + generated_include,
  '-I' + libcxx_config_include,
  '-I' + libcxx_include,
  '-I' + libcxxabi_include,
  '-I' + libunwind_include,
  '-I' + src_root / 'common-include' / 'libc',
  '-I' + libc_headers_include,
  '-I' + llvm_libc_headers_root,
  # llvm-libc's <sys/...> headers include "../__llvm-libc-common.h" and "../llvm-libc-macros/...",
  # which resolve only from inside a sys/ directory. Upstream installs everything into one tree;
  # here the generated headers and their fragments are in different trees, so the source-side sys/
  # directory is on the path only to make those ".." paths land in include/.
  '-I' + llvm_libc_headers_root / 'sys',
]

# One include root per Boost library, since the superproject has none combined. Appended rather than
# listed above since Meson cannot splice an array into a list literal. Order does not matter: no two
# Boost libraries provide the same header, and none shadows anything in the roots above.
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
# A program is an image the Loader builds a process from; every one except the
# Loader links libbase.so and libbase-cpp.so and is bound before it runs.
#
# services/ and apps/ hold the sources and declare what is built; building
# happens here, once, since services and applications differ in what starts
# them, not in how they are compiled or linked.
#############################################################

# Filled in by the declarations below. Sources are files() so each subdirectory uses paths
# relative to itself; everything else is keyed by program name.
program_sources = {}
# The upstream half of a ported program, compiled into its own archive, for the reason
# kernel/meson.build gives ACPICA and libunwind their own: ports compile upstream code
# against its own flags, not this tree's, so a submodule bump must not fail the build over
# warnings nobody here can fix.
program_upstream_sources = {}
# Archives already compiled with a port's own flags, linked whole into the program, for a port whose
# objects need more than one set of flags.
program_archives = {}
# Archives a program links as archives rather than whole, after its own objects, so only the members
# it needs are extracted. Upstream builds that link their own static libraries rely on this: a
# program defining a function the library also has keeps its own.
program_link_archives = {}
# First-party static libraries a program links the same way, by the names library/ registers them
# under in user_archives.
program_static_libraries = {}
program_schemas = {}
# The first-party libraries a program links, by the names library/ registers them under. Names
# rather than targets, since these are declared before library/ is read, which lets a library use a
# generated schema. libbase, libc++ and libbase-cpp are not listed, since every program links them.
program_libraries = {}
program_extra_flags = {}
program_extra_c_flags = {}
program_stack_sizes = {}
program_generated_headers = {}
static_programs = []

# Programs whose own symbols go into their dynamic symbol table, for objects opened later to bind
# against. Normally a program exports nothing, since nothing is loaded after it. An interpreter with
# extension modules is the exception: modules call back into the image that opened them, so it must
# export its API.
#
# The export set is whatever keeps default visibility despite -fvisibility=hidden, so the program
# decides by annotation rather than this list. CPython annotates its public API with PyAPI_FUNC and
# PyAPI_DATA.
exporting_programs = []

# Single symbols a program exports, by name, for an object it opens to bind against in place of the
# object's own: --export-dynamic-symbol for each, without exporting everything else. Each needs
# default visibility in the source, since a hidden symbol cannot be exported.
program_exports = {}

# Where each program is installed: the applications, which a person opens and the catalog lists, in
# /Desktop/Apps, the command-line programs and helpers in /Desktop/Tools, and the services in
# /Desktop/Services. See library/loader.md.
app_programs = []
tool_programs = []
service_programs = []
capnp_schemas = {}
package_manifests = []

# What only the test media install: the suite, the programs and services it starts, and their
# manifests. Compiled with everything else; only installing them depends on the mode.
test_app_programs = []
test_tool_programs = []
test_service_programs = []
test_package_manifests = []

# Build FreeType for native font and compositor tests as well as the target.
# The host build uses its own C library and allocator.

freetype_native_library = static_library(
  'freetype-native',
  freetype_sources,
  sources: [freetype_ftmodule_h],
  c_args: ['-O3'] + freetype_include + freetype_defines + freetype_warning_flags,
  native: true,
)

# -fvisibility=hidden applies to FreeType but not to mlibc: mlibc's public names are the C ABI
# libbase exists to provide, while FreeType is an implementation detail of the libraries that link
# it, and nothing outside them calls FT_ functions. Functions upstream marks FT_EXPORT keep default
# visibility; hiding those too would need a version script, which is not worth it yet.
freetype_flags = user_flags + ['-fvisibility=hidden'] + user_include + freetype_include + freetype_defines + freetype_warning_flags

# Upstream's. -Wall -Werror is deliberately not in this list; see the header.
freetype_library = static_library(
  'freetype',
  freetype_sources,
  # ftmodule.h is generated by its own target and must exist before compiling against it;
  # src/base/ftinit.c reads it.
  sources: [freetype_ftmodule_h],
  c_args: freetype_flags,
  pic: true,
)

# The installed fonts' location on the build machine, for tests needing a real face: the same
# files the system volume holds; see fonts/README.md.
font_native_flags = [
  '-std=gnu++23',
  '-I' + src_root / 'common-include',
  '-I' + src_root / 'user-include',
  '-DFONT_DIRECTORY="' + src_root / 'fonts' + '/"',
]

subdir('ports/harfbuzz')
subdir('ports/icu')
subdir('ports/skia')
subdir('ports/vulkan-loader')
subdir('ports/zlib')
subdir('ports/expat')
subdir('ports/zstd')
subdir('ports/brotli')
subdir('ports/libwebp')
subdir('ports/dav1d')
subdir('ports/libavif')
subdir('ports/opus')
subdir('ports/libogg')
subdir('ports/libvorbis')
subdir('ports/opusfile')
subdir('ports/libavc')
subdir('ports/alac')
subdir('ports/fdk-aac')
subdir('ports/libhevc')
subdir('ports/libvpx')
subdir('ports/libwebm')
subdir('ports/libva')
subdir('ports/libpng')
subdir('ports/libjpeg-turbo')
subdir('ports/pdfium')
subdir('ports/bzip2')
subdir('ports/xz')
subdir('ports/libarchive')
subdir('ports/openssl')
subdir('ports/curl')
subdir('ports/sqlite')
subdir('ports/openssh')
subdir('ports/tz')
drawing_host_library = static_library(
  'drawing-host',
  files(
    'library/drawing/text.cpp',
    'library/drawing/icons.cpp',
    'library/drawing/fit.cpp',
    'library/drawing/glass.cpp',
    'library/drawing/tone.cpp',
    'library/drawing/cube.cpp',
    'library/drawing/status.cpp',
  ),
  cpp_args: skia_flags + font_native_flags + icu_public_flags + first_party_warning_flags + [
    '-DICU_DATA_DIRECTORY="' + icu_data_directory + '"',
  ],
  native: true,
)

drawing_text_test = executable(
  'drawing-text-test',
  files('library/drawing/text_test.cpp'),
  link_with: [drawing_host_library, skia_native_library],
  cpp_args: skia_flags + font_native_flags + first_party_warning_flags,
  native: true,
)
test('drawing text', drawing_text_test)

# HDR pictures drawn on a canvas of ordinary range, through the filter that tone maps them.
drawing_tone_test = executable(
  'drawing-tone-test',
  files('library/drawing/tone_test.cpp'),
  link_with: [drawing_host_library, skia_native_library],
  cpp_args: skia_flags + font_native_flags + first_party_warning_flags,
  native: true,
)
test('tone mapping', drawing_tone_test)

# What is seen through the desktop's smoked glass: how bright, how colorful and how blurred.
drawing_glass_test = executable(
  'drawing-glass-test',
  files('library/drawing/glass_test.cpp'),
  link_with: [drawing_host_library, skia_native_library],
  cpp_args: skia_flags + font_native_flags + first_party_warning_flags,
  native: true,
)
test('smoked glass', drawing_glass_test)

# The icon sets, compiled from SVG before anything that draws them: the Compositor and its tests
# include the names generated beside each bundle.
subdir('icons')

# The SMB client's sources, which programs in services/ and apps/ compile in.
subdir('library/smb')
subdir('library/media')

subdir('services')
subdir('drivers')
subdir('apps')
subdir('ports/jq')
subdir('ports/rsync')
subdir('ports/vim')

program_flags = user_program_flags + user_visibility_flags + user_type_visibility_flags + user_include

# Generate each schema once, shared by its clients and server. --src-prefix keeps outputs at the
# target directory root. Consumers need the same CAPNP_LITE define as the runtime so declarations
# match the built API.
capnp_generated = {}
capnp_rpc_generated = {}

# Where interface schemas find /base/rpc/desktop.capnp, which declares the handle annotation, and
# each other's types. A device class defines what a key and a button are; the window system delivers
# both, and importing them keeps one definition of each.
#
# Every registered schema's directory is also on the path, so a schema is imported by file name
# wherever it lives ("/power.capnp", like "/keyboard.capnp"). The generated header has the same
# name, so only a flat import produces an #include that resolves.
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

# The status, restore and description schemas first, and every other after them: several interfaces
# carry their records, so whatever includes the header of one includes theirs.
foreach first : [true, false]
  foreach name, schema : capnp_schemas
    if (name in ['status', 'restore', 'description']) != first
      continue
    endif

    capnp_generated += {
      name: custom_target(
        name + '-schema',
        input: files(schema),
        output: [fs.name(schema) + '.h', fs.name(schema) + '.c++'],
        depends: first ? [] : [
          capnp_generated['status'],
          capnp_generated['restore'],
          capnp_generated['description'],
        ],
        depend_files: capnp_version_header,
        command: [
          capnp_tool,
          'compile',
          '-o' + capnp_cxx_tool.full_path() + ':' + meson.current_build_dir(),
          '--src-prefix=' + meson.current_source_dir() / fs.parent(schema),
        ] + capnp_import_flags + ['@INPUT@'],
      ),
    }

    # What capnp does not emit: ordinals, the interface identifier, and handle fields. It includes the
    # header above, so that target is named as an input rather than merely ordered first.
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
endforeach

# The service fuzzer's generators (fuzzing.md#service-interfaces): for each schema whose interfaces a
# bundle reaches, directly or through a channel one returns, a function per struct its methods take
# that fills a builder at random, and a table of its methods. Only apps/fuzz includes them.
capnp_fuzz_tool = files('tools/capnpc-fuzz.py')
fuzz_schemas = [
  'service_registry',
  'logger',
  'vfs',
  'filesystem',
  'loader',
  'time',
  'window',
  'playback',
  'network',
  'stats',
  'open',
  'keys',
  'device',
  'gpu',
  'wirelessnetworks',
  'power',
]
capnp_fuzz_generated = []
foreach name : fuzz_schemas
  schema = capnp_schemas[name]
  capnp_fuzz_generated += custom_target(
    name + '-fuzz',
    input: files(schema),
    output: fs.stem(fs.name(schema)) + '.fuzz.h',
    depends: capnp_generated[name],
    depend_files: rpc_describe_tool,
    command: [
      rpc_python,
      capnp_fuzz_tool,
      '--output',
      '@OUTPUT@',
      '--capnp',
      capnp_tool,
      '--schema-header',
      fs.name(schema) + '.h',
    ] + capnp_rpc_import_flags + ['@INPUT@'],
  )
endforeach
program_generated_headers += {'Fuzz': capnp_fuzz_generated}
program_extra_flags += {'Fuzz': ['-I' + src_root / 'apps' / 'fuzz']}

# Every schema's interfaces, structs and enums as JSON, which tools/trace-report.py --messages decodes
# traced messages with (library/trace.md#messages). It goes into no image; each mode's system target
# builds it so the report finds it beside the build that ran.
rpc_schema_sources = []
foreach name, schema : capnp_schemas
  rpc_schema_sources += files(schema)
endforeach

rpc_schemas_description = custom_target(
  'rpc-schemas',
  input: rpc_schema_sources,
  output: 'rpc-schemas.json',
  command: [
    rpc_python,
    rpc_describe_tool,
    '--describe',
    '--output',
    '@OUTPUT@',
    '--capnp',
    capnp_tool,
  ] + capnp_rpc_import_flags + ['@INPUT@'],
  build_by_default: true,
)

# One PIC archive per schema, shared by all consumers. Declarations stay exported since generated
# headers are also included across shared-library boundaries.
schema_flags = user_flags + user_include + user_cxx_flags + capnp_include + capnp_defines

# A generated header includes the headers of the schemas it imports, so each archive's compile waits
# for every schema's header rather than only its own.
capnp_generated_headers = []
foreach name, schema : capnp_schemas
  capnp_generated_headers += capnp_generated[name][0]
endforeach

schema_libraries = {}
foreach name, schema : capnp_schemas
  schema_libraries += {
    name: static_library(
      'schema-' + name,
      capnp_generated[name][1],
      sources: capnp_generated_headers,
      cpp_args: schema_flags + first_party_warning_flags,
      pic: true,
    ),
  }
endforeach

# The interfaces libbase-cpp.so includes, since the descriptor table and Logger client in it use
# them. Dynamic programs resolve these against that object rather than linking a second copy; the
# static Loader links the archives directly.
base_cpp_schemas = [
  'service_registry',
  'logger',
  'vfs',
  'filesystem',
  'terminal',
  'stats',
  'sensors',
  'power',
  # spawn.cpp starts programs through the Loader and serves the started program's streams through
  # the terminal's Stream.
  'loader',
  # sockets.cpp opens sockets through the network service.
  'network',
  # zone.cpp asks the Time service for the system's time zone.
  'time',
]

# Filled in by library/, keyed by the names programs use in program_libraries: the shared object to
# link, and the interfaces it already includes so a program naming one does not link a second copy.
user_libraries = {}

# Each first-party library is built for production and, with the undefined behavior checks, for the
# test media, under its name with test- in front. Its build there links the test builds of the
# first-party libraries below it, so building the test media needs only the production builds that
# upstream libraries link against.
library_builds = {
  'production': {'prefix': '', 'flags': []},
  'test': {'prefix': 'test-', 'flags': trap_sanitizer_flags},
}
test_user_libraries = {}
user_library_schemas = {}
# Likewise, the static libraries programs name in program_static_libraries: for each, its production
# and test builds.
user_archives = {}
# The other libraries in user_libraries a library's public headers use, which its pkg-config
# package in the SDK requires.
user_library_requires = {}

# The libraries, which link against the base library and the interfaces they use. After the three
# subdirectories and the schemas, since services/, drivers/ and apps/ declare the interfaces, and a
# library that could not use a generated header would have to be a list of source files instead.
subdir('library')

#############################################################
# The runtime loading fixture
#
# A shared object nothing links against, placed beside the libraries on the
# system volume so the test suite can open it at run time. Here rather than in
# apps/meson.build, which is read before library/, since this links against
# three shared objects that library/ defines.
#
# See apps/testsuite/plugin.cpp for what the suite does with it.
#############################################################

test_plugin_flags = user_flags + user_type_visibility_flags + user_include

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

# A second fixture, which needs the first; use descriptors on x86-64 as well as AArch64.
# LLVM's LTO backend does not retain the x86 TLS dialect, so compile this fixture to machine code.
test_dependent_flags = host_machine.cpu_family() == 'x86_64' ? [
  '-mtls-dialect=gnu2',
  '-fno-lto',
  '-fno-whole-program-vtables',
] : []
test_dependent_object = static_library(
  'testdependent',
  files('apps/testsuite/dependent.cpp'),
  cpp_args: test_plugin_flags + user_cxx_flags + first_party_warning_flags + test_dependent_flags,
  pic: true,
)

test_dependent_library = custom_target(
  'libtestdependent.so',
  output: ['libtestdependent.so', 'libtestdependent.so.dbg'],
  input: [test_dependent_object, test_plugin_library[0], base_shared_library[0]],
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
    'libtestdependent.so',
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

# A third, which needs the first and is opened globally while the first is opened only locally.
test_global_dependent_object = static_library(
  'testglobaldependent',
  files('apps/testsuite/global_dependent.cpp'),
  cpp_args: test_plugin_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

test_global_dependent_library = custom_target(
  'libtestglobaldependent.so',
  output: ['libtestglobaldependent.so', 'libtestglobaldependent.so.dbg'],
  input: [test_global_dependent_object, test_plugin_library[0], base_shared_library[0]],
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
    'libtestglobaldependent.so',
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

# Fixed-offset TLS cannot be added to a running thread's static block.
test_tls_rejected_object = static_library(
  'testtlsrejected',
  files('apps/testsuite/tls_rejected.cpp'),
  sources: system_call_generated_headers,
  cpp_args: test_plugin_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

test_tls_rejected_library = custom_target(
  'libtesttlsrejected.so',
  output: ['libtesttlsrejected.so', 'libtesttlsrejected.so.dbg'],
  input: [
    test_tls_rejected_object,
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
    'libtesttlsrejected.so',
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

# The Loader's link address. Every other program is a PIE, but the Loader is a static image the
# kernel places at its link address, and the C library's static startup takes its load bias to be
# zero. Page-aligned and above the low 4 GB and 64 KB the kernel keeps unmapped (kUserArenaStart in
# kernel/include/kernel/memory.h).
#
# Given as the image base rather than .text's address, so it describes the whole image. Specifying
# .text alone would leave the ELF headers and read-only segment before it at the linker's default
# base, a lower address nothing here chose.
loader_load_address = '0x100010000'

#############################################################
# The SDK
#
# Headers, libraries, the compiler driver, cross files and pkg-config files for
# building programs outside this tree, written to out/<arch>/sdk from the same
# variables the programs above are built with. Its consumers below, lldb-server
# and the test media's fixtures, are what build it by default; `ninja sdk`
# builds it alone. See library/sdk.md.
#############################################################

mksdk_tool = find_program(src_root / 'tools' / 'mksdk.py')
sdk_directory = out_root / 'sdk'

# Hosted, as the tree is. -Wall is the tree's warning policy, not part of the ABI.
#
# The driver supplies the target and the SDK as its sysroot, which replaces -nostdlibinc and the
# tree's include roots.
sdk_compile_flags = []
foreach flag : user_flags + user_type_visibility_flags + capnp_defines
  if flag not in ['-nostdlibinc'] + user_target_flags + file_prefix_flags
    sdk_compile_flags += flag
  endif
endforeach
sdk_cxx_flags = []
foreach flag : user_cxx_flags
  if flag != '-Wall'
    sdk_cxx_flags += flag
  endif
endforeach

sdk_command = [
  mksdk_tool,
  '--source-root',
  src_root,
  '--output',
  sdk_directory,
  '--stamp',
  '@OUTPUT@',
  '--depfile',
  '@DEPFILE@',
  '--architecture',
  arch,
  '--triple',
  user_triple,
  '--version',
  desktop_version,
  '--tool=clang=' + meson.get_compiler('c').cmd_array()[-1],
  '--tool=clang++=' + meson.get_compiler('cpp').cmd_array()[-1],
  '--tool=ld=' + cross_tools['ld'].full_path(),
  '--tool=ar=' + find_program('ar').full_path(),
  '--tool=objcopy=' + cross_tools['objcopy'].full_path(),
  '--tool=strip=' + find_program('strip').full_path(),
  '--tool=nm=' + toolchain_bin / 'llvm-nm',
  '--driver',
  src_root / 'tools' / 'desktop-cc.py',
  '--link-tool',
  src_root / 'tools' / 'link-and-split.py',
  '--icon-tool',
  src_root / 'tools' / 'mkicons.py',
  # The font manager's source, for a program that builds its own Skia; see ports/skia/README.md.
  '--share=skia/fonts.cpp=' + src_root / 'ports' / 'skia' / 'fonts.cpp',
  '--share=skia/include/skia/fonts.h=' + src_root / 'user-include' / 'skia' / 'fonts.h',
  # The client of the xe native context, for the Mesa that Linux in a virtual machine loads; see
  # ports/mesa/README.md#anv.
  '--share=mesa/xe_virtio_desktop.c=' + src_root / 'ports' / 'mesa' / 'xe_virtio_desktop.c',
  # What collects the notices of sources that keep their licenses in each file, as Mesa's do.
  '--share=license_notices.py=' + src_root / 'tools' / 'license_notices.py',
  # Rust: cargo and rustc from the toolchain, the cargo driver, and the libc crate the toolchain's
  # standard library was built with. See toolchain/README.md#rust.
  '--tool=cargo=' + toolchain_bin / 'cargo',
  '--tool=rustc=' + toolchain_bin / 'rustc',
  '--cargo-driver',
  src_root / 'tools' / 'desktop-cargo.py',
  '--rust-stamp',
  toolchain_bin / '..' / 'rust.json',
  '--rust-libc',
  src_root / 'build' / 'toolchain' / 'libc-src',
  # Go: the go driver and the toolchain it runs. See toolchain/README.md#go.
  '--go-driver',
  src_root / 'tools' / 'desktop-go.py',
  '--go-root',
  toolchain_bin / '..' / 'go',
  '--go-stamp',
  toolchain_bin / '..' / 'go.json',
  '--go-x-sys',
  src_root / 'build' / 'toolchain' / 'x-sys-src',
]
foreach flag : sdk_compile_flags
  sdk_command += '--compile-flag=' + flag
endforeach
foreach flag : sdk_cxx_flags
  sdk_command += '--cxx-flag=' + flag
endforeach
# libc++'s roots become the sysroot's include/c++/v1, and the rest its include/.
sdk_cxx_include = [
  '-I' + libcxx_user_config_include,
  '-I' + libcxx_user_override_include,
  '-I' + libcxx_include,
  '-I' + libcxxabi_include,
]
foreach flag : sdk_cxx_include
  sdk_command += '--cxx-include=' + flag
endforeach
foreach flag : user_include + capnp_include
  if flag not in sdk_cxx_include
    sdk_command += '--include=' + flag
  endif
endforeach

# Generated headers outside the include roots: every interface's, and the icon names. Exported into
# one directory, since in-tree code finds both through the build root.
sdk_inputs = [zlib_zconf, libpng_config, libjpeg_config, sqlite_generated[1], sqlite_generated[2]]
sdk_depends = system_call_generated_headers + icon_headers
foreach name, schema : capnp_schemas
  sdk_depends += [capnp_generated[name], capnp_rpc_generated[name]]
  sdk_command += [
    '--header=' + fs.name(schema) + '.h=' + capnp_generated[name][0].full_path(),
    '--header=' + fs.stem(fs.name(schema)) + '.rpc.h=' + capnp_rpc_generated[name].full_path(),
  ]
endforeach
foreach header : icon_headers
  sdk_command += '--header=icons/' + fs.name(header.full_path()) + '=' + header.full_path()
endforeach

# Only public third-party headers belong in the SDK; private source headers stay in the port.
sdk_command += [
  '--header=zlib.h=' + zlib_root / 'zlib.h',
  '--header=zconf.h=' + zlib_zconf.full_path(),
  '--header=png.h=' + libpng_root / 'png.h',
  '--header=pngconf.h=' + libpng_root / 'pngconf.h',
  '--header=pnglibconf.h=' + libpng_config.full_path(),
]
sdk_command += '--header=jconfig.h=' + libjpeg_config.full_path()
foreach header : ['jpeglib.h', 'jmorecfg.h', 'jerror.h', 'turbojpeg.h']
  sdk_command += '--header=' + header + '=' + libjpeg_root / 'src' / header
endforeach
foreach header : openssl_sdk_headers + curl_sdk_headers + sqlite_sdk_headers + zstd_sdk_headers + brotli_sdk_headers + libwebp_sdk_headers + dav1d_sdk_headers + libavif_sdk_headers + opus_sdk_headers + libva_sdk_headers
  sdk_command += '--header=' + header
endforeach

# Skia's public headers, which are found as "include/core/...", so they keep that directory, and the
# two skcms headers that SkColorSpace.h and SkCodec.h include.
sdk_command += '--tree=skia/include=' + skia_root / 'include'
foreach header : ['skcms.h', 'src/skcms_public.h']
  sdk_command += '--header=skia/modules/skcms/' + header + '=' + skia_root / 'modules' / 'skcms' / header
endforeach

# Khronos's Vulkan headers, the version Mesa and the loader are built with, which
# <vulkan/vulkan_desktop.h> includes. vulkan_core.h finds the video codec headers as "vk_video/...",
# beside its own directory. Other window systems' headers are left out: vulkan.h includes them only
# for the platforms a program asks for with VK_USE_PLATFORM_*.
foreach header : ['vk_platform.h', 'vulkan.h', 'vulkan_core.h']
  sdk_command += '--header=vulkan/' + header + '=' + src_root / 'external' / 'mesa' / 'include' / 'vulkan' / header
endforeach
foreach header : [
  'vulkan_video_codec_av1std.h',
  'vulkan_video_codec_av1std_decode.h',
  'vulkan_video_codec_av1std_encode.h',
  'vulkan_video_codec_h264std.h',
  'vulkan_video_codec_h264std_decode.h',
  'vulkan_video_codec_h264std_encode.h',
  'vulkan_video_codec_h265std.h',
  'vulkan_video_codec_h265std_decode.h',
  'vulkan_video_codec_h265std_encode.h',
  'vulkan_video_codec_vp9std.h',
  'vulkan_video_codec_vp9std_decode.h',
  'vulkan_video_codecs_common.h',
]
  sdk_command += '--header=vk_video/' + header + '=' + src_root / 'external' / 'mesa' / 'include' / 'vk_video' / header
endforeach

# What the SDK adds to clang's links. The driver supplies the rest of what the program loop below
# passes ld.lld (the image base, page size, start archive and base libraries), so this is only the
# tree's own choice beyond it.
sdk_command += '--program-link-arg=-Wl,--gc-sections'

# Every shared object a program can link: the system's libraries but the fixtures and drivers.
sdk_shared_libraries = [
  base_shared_library[0],
  cxx_shared_library[0],
  base_cpp_shared_library[0],
  vulkan_loader_shared_library[0],
]
foreach name, library : user_libraries
  sdk_shared_libraries += library
endforeach
foreach library : sdk_shared_libraries
  sdk_command += '--shared-library=' + library.full_path()
  sdk_inputs += library
endforeach

sdk_command += [
  '--archive=libbase-dynamic.a=' + base_dynamic_library.full_path(),
  '--archive=libclang_rt.builtins.a=' + compiler_rt_library.full_path(),
]
sdk_inputs += [base_dynamic_library, compiler_rt_library]

# pkg-config. Every library has a package of its own name requiring the libraries its headers use.
# base-cpp names nothing to link, since every program links it already.
sdk_command += '--package=base-cpp='
sdk_command += ['--package-version=libpng=1.6.59', '--package-version=zlib=1.4']

sdk_command += ['--package-version=libjpeg=' + libjpeg_version, '--package-version=libturbojpeg=' + libjpeg_version]

# OpenSSL's libraries under the names its own build gives their packages, and the openssl package
# requiring both.
sdk_command += [
  '--package-version=libcrypto=' + openssl_version,
  '--package-version=libssl=' + openssl_version,
  '--package=openssl=',
  '--package-requires=openssl=libssl',
  '--package-requires=openssl=libcrypto',
  '--package-version=openssl=' + openssl_version,
  '--package-version=libcurl=' + curl_version,
  '--package-version=sqlite3=' + sqlite_version,
  '--package-version=libzstd=' + zstd_version,
  '--package-version=libbrotlicommon=' + brotli_version,
  '--package-version=libbrotlidec=' + brotli_version,
  '--package-version=libbrotlienc=' + brotli_version,
  '--package-version=libsharpyuv=' + libwebp_version,
  '--package-version=libwebp=' + libwebp_version,
  '--package-version=libwebpdemux=' + libwebp_version,
  '--package-version=libwebpmux=' + libwebp_version,
  '--package-version=dav1d=' + dav1d_version,
  '--package-version=libavif=' + libavif_version,
  '--package-version=opus=' + opus_version,
  # As upstream's packages give them, the interface's version rather than the release's.
  '--package-version=libva=' + '.'.join(libva_api_version),
  '--package-version=libva-desktop=' + '.'.join(libva_api_version),
  # As upstream's packages give them: libavif's callers define AVIF_DLL, libsharpyuv's include its
  # headers as <sharpyuv/sharpyuv.h>, from the webp/ directory, and opus's include its headers
  # without the directory they are installed in, as <opus.h>.
  '--package-cflag=libavif=-DAVIF_DLL',
  '--package-cflag=libsharpyuv=-I' + libwebp_root / 'src' / 'webp',
  '--package-cflag=opus=-I' + opus_root / 'include',
]
foreach name, library : user_libraries
  sdk_command += '--package=' + name + '=' + fs.name(library.full_path())
  foreach required : user_library_requires.get(name, [])
    sdk_command += '--package-requires=' + name + '=' + required
  endforeach
endforeach
foreach flag : skia_public_flags
  sdk_command += '--package-cflag=skia=' + flag
endforeach

# One package per interface, capnp-<schema>. A schema inside a shared object is used from there, as
# a program in the tree resolves it, so its package requires that library; any other links its
# archive.
foreach name, schema : capnp_schemas
  carrier = base_cpp_schemas.contains(name) ? 'base-cpp' : ''
  foreach library, schemas : user_library_schemas
    if carrier == '' and schemas.contains(name)
      carrier = library
    endif
  endforeach
  if carrier == ''
    sdk_command += [
      '--package=capnp-' + name + '=libcapnp-' + name + '.a',
      '--package-requires=capnp-' + name + '=base-cpp',
      '--archive=libcapnp-' + name + '.a=' + schema_libraries[name].full_path(),
    ]
    sdk_inputs += schema_libraries[name]
  else
    sdk_command += ['--package=capnp-' + name + '=', '--package-requires=capnp-' + name + '=' + carrier]
  endif
endforeach

sdk_export = custom_target(
  'sdk-export',
  output: 'sdk.stamp',
  depfile: 'sdk.d',
  input: sdk_inputs,
  depends: sdk_depends,
  depend_files: files(
    'tools/desktop-cc.py',
    'tools/desktop-cargo.py',
    'tools/desktop-go.py',
    'tools/license_notices.py',
    'tools/link-and-split.py',
    'tools/mkicons.py',
    'ports/mesa/xe_virtio_desktop.c',
    'ports/skia/fonts.cpp',
    'user-include/skia/fonts.h',
    toolchain_bin / '..' / 'rust.json',
    toolchain_bin / '..' / 'go.json',
    toolchain_bin / '..' / '..' / 'x-sys-source.json',
  ),
  command: sdk_command,
  build_by_default: false,
)
alias_target('sdk', sdk_export)

# The SDK's in-tree consumers, which only the test media hold: the application bundle fixture and a
# program using libui and Skia, built by Meson from the SDK's cross file alone. libbundlefixture.so
# is built twice with one soname: the system's copy answers 1 and the bundle's 42, so
# BundleFixture's exit code says which copy the Loader bound. See apps/testsuite/sdk/meson.build.
sdk_fixtures = custom_target(
  'sdk-fixtures',
  output: [
    'BundleFixture',
    'libbundlefixture-system.so',
    'libbundlefixture-bundled.so',
    'UiFixture',
    'PngFixture',
    'JpegFixture',
    'SettingsFixture',
    'CompressionFixture',
    'ImageFixture',
    'OpusFixture',
    'MediaFixture',
  ],
  input: sdk_export,
  depend_files: files(
    'apps/testsuite/sdk/meson.build',
    'apps/testsuite/sdk/system/meson.build',
    'apps/testsuite/sdk/bundled/meson.build',
    'apps/testsuite/sdk/bundle.cpp',
    'apps/testsuite/sdk/bundle_library.cpp',
    'apps/testsuite/sdk/ui.cpp',
    'apps/testsuite/sdk/png.c',
    'apps/testsuite/sdk/jpeg.c',
    'apps/testsuite/sdk/settings.cpp',
    'apps/testsuite/sdk/compression.c',
    'apps/testsuite/sdk/image.cpp',
    'apps/testsuite/sdk/opus.c',
    'apps/testsuite/sdk/media.cpp',
  ),
  command: [
    find_program(src_root / 'tools' / 'build-with-sdk.py'),
    '--sdk',
    sdk_directory,
    '--stamp',
    '@INPUT@',
    '--source',
    src_root / 'apps' / 'testsuite' / 'sdk',
    '--build',
    meson.current_build_dir() / 'sdk-fixtures',
    'BundleFixture=@OUTPUT0@',
    'system/libbundlefixture.so=@OUTPUT1@',
    'bundled/libbundlefixture.so=@OUTPUT2@',
    'UiFixture=@OUTPUT3@',
    'PngFixture=@OUTPUT4@',
    'JpegFixture=@OUTPUT5@',
    'SettingsFixture=@OUTPUT6@',
    'CompressionFixture=@OUTPUT7@',
    'ImageFixture=@OUTPUT8@',
    'OpusFixture=@OUTPUT9@',
    'MediaFixture=@OUTPUT10@',
  ],
  build_by_default: true,
)

# The Rust fixture, a cargo package built for the same target and linked by the SDK's driver.
rust_fixtures = custom_target(
  'rust-fixtures',
  output: ['RustFixture'],
  input: sdk_export,
  depend_files: files(
    'apps/testsuite/sdk/rust/Cargo.toml',
    'apps/testsuite/sdk/rust/Cargo.lock',
    'apps/testsuite/sdk/rust/src/main.rs',
    'tools/build-with-cargo.py',
    toolchain_bin / '..' / 'rust.json',
  ),
  command: [
    find_program(src_root / 'tools' / 'build-with-cargo.py'),
    '--sdk',
    sdk_directory,
    '--stamp',
    '@INPUT@',
    '--manifest',
    src_root / 'apps' / 'testsuite' / 'sdk' / 'rust' / 'Cargo.toml',
    '--build',
    meson.current_build_dir() / 'rust-fixtures',
    'RustFixture=@OUTPUT0@',
  ],
  build_by_default: true,
)

# The Go fixture, a Go module built by the SDK's desktop-go and linked by its driver, with cgo and
# without. See toolchain/README.md#go.
go_fixtures = custom_target(
  'go-fixtures',
  output: ['GoFixture', 'GoFixtureNoCgo'],
  input: sdk_export,
  depend_files: files(
    'apps/testsuite/sdk/go/go.mod',
    'apps/testsuite/sdk/go/main.go',
    'apps/testsuite/sdk/go/cgo.go',
    'apps/testsuite/sdk/go/cgo.c',
    'apps/testsuite/sdk/go/nocgo.go',
    'tools/build-with-go.py',
    toolchain_bin / '..' / 'go.json',
  ),
  command: [
    find_program(src_root / 'tools' / 'build-with-go.py'),
    '--sdk',
    sdk_directory,
    '--stamp',
    '@INPUT@',
    '--module',
    src_root / 'apps' / 'testsuite' / 'sdk' / 'go',
    '--build',
    meson.current_build_dir() / 'go-fixtures',
    '--output',
    '@OUTPUT0@',
    '--no-cgo-output',
    '@OUTPUT1@',
  ],
  build_by_default: true,
)

# The SDK's golang.org/x/sys checked against the SDK's headers and libbase.so by a program generated
# from it, which the suite runs. See toolchain/README.md#golangorgxsys.
x_sys_test = custom_target(
  'x-sys-test',
  output: ['XSysTest'],
  input: sdk_export,
  depend_files: files(
    'toolchain/x-sys-test/go.mod',
    'toolchain/x-sys-test/main.go',
    'tools/build-x-sys-test.py',
    'tools/build-with-go.py',
    'tools/go-tables.py',
    toolchain_bin / '..' / 'go.json',
    toolchain_bin / '..' / '..' / 'x-sys-source.json',
  ),
  command: [
    find_program(src_root / 'tools' / 'build-x-sys-test.py'),
    '--sdk',
    sdk_directory,
    '--stamp',
    '@INPUT@',
    '--module',
    src_root / 'toolchain' / 'x-sys-test',
    '--build',
    meson.current_build_dir() / 'x-sys-test',
    '--output',
    '@OUTPUT0@',
  ],
  build_by_default: true,
)

# The libc crate's DesktopOS module checked against the SDK's headers by ctest, which the suite
# runs. See toolchain/README.md#the-libc-crate.
libc_test = custom_target(
  'libc-test',
  output: ['LibcTest'],
  input: sdk_export,
  depend_files: files(
    'toolchain/libc-test/Cargo.toml',
    'toolchain/libc-test/Cargo.lock',
    'toolchain/libc-test/build.rs',
    'toolchain/libc-test/src/main.rs',
    'tools/build-with-cargo.py',
    toolchain_bin / '..' / 'rust.json',
    toolchain_bin / '..' / '..' / 'libc-source.json',
  ),
  command: [
    find_program(src_root / 'tools' / 'build-with-cargo.py'),
    '--sdk',
    sdk_directory,
    '--stamp',
    '@INPUT@',
    '--manifest',
    src_root / 'toolchain' / 'libc-test' / 'Cargo.toml',
    '--build',
    meson.current_build_dir() / 'libc-test',
    'LibcTest=@OUTPUT0@',
  ],
  build_by_default: true,
)

# The debugger's server, cross-compiled from the toolchain's lldb worktree by LLVM's own CMake build
# against the SDK. It is a system program rather than a port because its process plugin is built on
# the kernel's exception and suspension calls, which change with the kernel. See
# ports/lldb/README.md.
lldb_server = custom_target(
  'lldb-server',
  output: 'lldb-server',
  input: sdk_export,
  depend_files: files(
    'tools/build-lldb-server.py',
    'tools/toolchain.py',
    toolchain_bin / '..' / '..' / 'lldb-source.json',
  ),
  command: [
    find_program(src_root / 'tools' / 'build-lldb-server.py'),
    '--sdk',
    sdk_directory,
    '--stamp',
    '@INPUT@',
    '--build',
    meson.current_build_dir() / 'lldb',
    '--output',
    '@OUTPUT@',
  ],
  console: true,
  build_by_default: true,
)
package_manifests += files('ports/lldb/lldb-server.json')

# Intel's media driver, which is built against the SDK as lldb-server is.
subdir('library/media-driver')

program_bin_map = {}
test_program_bin_map = {}

foreach name, sources : program_sources
  # The interfaces the program's shared objects already include. A program using one of those
  # resolves it there; a static program links nothing shared and so includes every interface it
  # uses.
  carried_schemas = static_programs.contains(name) ? [] : base_cpp_schemas
  foreach library : program_libraries.get(name, [])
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

  # The interface headers include their generated .calls.h, so it must be generated before a program
  # making calls compiles. The schema headers are listed for the same reason. Both archives of a
  # port wait on the same set.
  program_edges = system_call_generated_headers + schema_headers + program_generated_headers.get(name, [])

  # Upstream sources, compiled like the program's own but without first_party_warning_flags.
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

  # A program with source of its own is built twice, plainly for production and with the undefined
  # behavior checks for test media (see trap_sanitizer_flags). The test media are the only place
  # those run, so the checks cost production nothing. A program only the test media hold has just
  # the checked build, under its plain name, and a port with no source of its own just the one.
  if (test_app_programs.contains(name) or test_tool_programs.contains(name) or test_service_programs.contains(name))
    program_variants = ['test']
  elif sources.length() == 0
    program_variants = ['production']
  else
    program_variants = ['production', 'test']
  endif

  foreach variant : program_variants
    variant_flags = (variant == 'test') ? trap_sanitizer_flags : []
    variant_prefix = (variant == 'test' and program_variants.length() > 1) ? 'test-' : ''

    lib = static_library(
      'program_' + variant_prefix + name,
      sources,
      sources: program_edges,
      # Linked whole, so a port is one archive by the final link and that link names one archive per
      # program.
      link_whole: upstream_libs + program_archives.get(name, []),
      c_args: program_flags + program_extra_c_flags.get(name, []) + first_party_warning_flags + variant_flags,
      cpp_args: program_flags + user_cxx_flags + capnp_include + capnp_defines + program_extra_flags.get(name, []) + first_party_warning_flags + variant_flags,
      pic: false,
    )

    # Each build links the same build of the libraries it names.
    build = (variant == 'test') ? 'test' : 'production'
    variant_archives = program_link_archives.get(name, [])
    foreach library : program_static_libraries.get(name, [])
      variant_archives += user_archives[library][build]
    endforeach
    variant_library_objects = []
    foreach library : program_libraries.get(name, [])
      variant_library_objects += (build == 'test' and test_user_libraries.has_key(library)) ? test_user_libraries[library] : user_libraries[library]
    endforeach

    # Force extraction of _start and include all program objects. Resolve dependencies in order,
    # placing schema archives before their encoding libraries and compiler-rt last. Dynamic programs
    # use shared libraries; the Loader uses static archives.
    if static_programs.contains(name)
      # Only the Loader's. It is why base-rpc, capnp and kj are still built as archives.
      link_libraries = [
        base_startup_libraries[build],
        mlibc_rtld_library,
        base_rpc_libraries[build],
        base_cpp_libraries[build],
      ] + schema_archives + [
        capnp_library,
        kj_library,
        cxx_library,
        base_libraries[build],
        compiler_rt_library,
      ]
    else
      # Archives first, then shared objects, the same dependency order as the static link: an archive
      # only resolves the undefined symbols outstanding when the linker reaches it.
      #
      # base-rpc, capnp and kj are not listed, since they are inside libbase-cpp.so.
      link_libraries = variant_archives + schema_archives + [base_dynamic_libraries[build]] + variant_library_objects + [
        base_cpp_shared_libraries[build][0],
        cxx_shared_library[0],
        base_shared_libraries[build][0],
        compiler_rt_library,
      ]
    endif

    # Passed positionally, since how many schemas a program uses varies.
    link_inputs = [lib] + link_libraries
    link_arguments = ['--whole-archive', '@INPUT0@', '--no-whole-archive']
    position = 1
    foreach input : link_libraries
      link_arguments += '@INPUT' + position.to_string() + '@'
      position += 1
    endforeach

    # A static program is one image whose class hierarchy ends at this link, so the optimizer may
    # devirtualize across all of it. A dynamic program shares classes with the objects it links
    # against, so that is not true. The Loader is the only static program.
    #
    # It is also the only one linked at a fixed address. Its code is generated position-independent
    # anyway, since lld otherwise generates ThinLTO code for a fixed address with 32-bit absolute
    # references, which x86-64 cannot link above 4 GB.
    visibility_arguments = []
    #
    # frigg declares frg_panic weak and calls it only if it is defined, and an archive member is not
    # extracted for a weak reference, so a static link leaves it at zero, which x86-64 code above 4 GB
    # cannot reach with a 32-bit call. Pulling in mlibc's definition reports frigg's assertions too.
    if static_programs.contains(name)
      placement_arguments = [
        '--image-base=' + loader_load_address,
        '-mllvm',
        '-relocation-model=pic',
        '--undefined',
        'frg_panic',
      ]
      visibility_arguments = ['--lto-whole-program-visibility']
    else
      placement_arguments = ['-pie']
    endif

    # The symbols kept and exported for objects opened later. --gc-sections would otherwise drop most
    # of them, since an exported symbol nothing in the image calls is unreachable from _start.
    if exporting_programs.contains(name)
      visibility_arguments += '--export-dynamic'
    endif
    foreach symbol : program_exports.get(name, [])
      visibility_arguments += '--export-dynamic-symbol=' + symbol
    endforeach

    target = custom_target(
      variant_prefix + name,
      output: [variant_prefix + name, variant_prefix + name + '.dbg'],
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
      ] + placement_arguments + [
        '--gc-sections',
        # PT_GNU_EH_FRAME, which an unwinder uses to find frame descriptions at run time: the tables
        # are in .eh_frame, but looking anything up in them needs the index this builds.
        '--eh-frame-hdr',
        '--undefined',
        '_start',
      ] + (program_stack_sizes.has_key(name) ? ['-z', 'stack-size=' + program_stack_sizes[name].to_string()] : []) + visibility_arguments + link_arguments,
    )


    if variant == 'test'
      test_program_bin_map += {name: target[0]}
    else
      program_bin_map += {name: target[0]}
    endif
  endforeach
endforeach

# Python's extension modules not built into the interpreter. One object each, named with the ABI tag
# the importer looks for and installed beside the standard library.
#
# Position-independent, unlike programs, since they are placed wherever there is room. Linked
# without --no-undefined, unlike every other shared object here: the Py* API they call is in the
# interpreter, and an opened object binds against the process that opened it rather than anything
# this link can name. Binding is eager, so an unresolved name fails the open; the check moves from
# link time to first import rather than disappearing.
python_module_bins = {}
foreach name, sources : python_shared_modules
  module_name = name + python_module_suffix

  module = static_library(
    'python_module_' + name,
    sources,
    sources: system_call_generated_headers + [python_generated[1]] + python_module_headers.get(name, []),
    c_args: user_flags + user_visibility_flags + user_include + python_module_flags + python_module_includes.get(
      name,
      [],
    ),
    pic: true,
  )

  module_libraries = []
  module_library_arguments = []
  foreach library : python_module_libraries.get(name, [])
    module_libraries += user_libraries[library]
    module_library_arguments += '@INPUT' + (module_libraries.length() + 2).to_string() + '@'
  endforeach

  module_target = custom_target(
    module_name,
    output: [module_name, module_name + '.dbg'],
    input: [module, base_shared_library[0], compiler_rt_library] + module_libraries,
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
    ] + module_library_arguments + [
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
    ],
  )

  python_module_bins += {module_name: module_target[0]}
endforeach

# Boot archive: Loader, libraries and services needed to mount the system volume,
# plus Logger for bootstrap diagnostics. Later programs load from the volume.
# Manifests are those of the archive's programs, plus the Terminal and Compositor;
# the Device Manager reads other drivers' manifests off the volume at rescan.
# ArchiveFs is excluded from this catalog.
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
  'Nvme',
  'Xhci',
  'UsbStorage',
  'VirtioBlock',
]
boot_service_manifests = files(
  'services/logger/logger.json',
  'services/terminal/terminal.json',
  'services/compositor/compositor.json',
  'services/devicemanager/devicemanager.json',
  'services/volumes/volumes.json',
  'services/fatfs/fatfs.json',
  'services/desktopfs/desktopfs.json',
  'services/vfs/vfs.json',
  'drivers/pcibus/pcibus.json',
  'drivers/ahci/ahci.json',
  'drivers/ahci/atadisk.json',
  'drivers/nvme/nvme.json',
  'drivers/xhci/xhci.json',
  'drivers/usbstorage/usbstorage.json',
  'drivers/virtioblock/virtioblock.json',
)

# The ACPI service, on the one architecture with an ACPI namespace. Its image is in the archive, not
# only on the volume, since every device the namespace describes depends on it: PciBus binds to the
# PCI host bridge it publishes, and the system disk is behind that.
if arch == 'x86_64'
  boot_service_programs += ['Acpi']
  boot_service_manifests += files('services/acpi/acpi.json')
endif

# Its counterpart on a machine that describes itself with a devicetree, for the same reason, and the
# driver of a Mac's SSD.
if arch == 'aarch64'
  boot_service_programs += ['Devicetree', 'AppleNvme']
  boot_service_manifests += files(
    'services/devicetree/devicetree.json',
    'drivers/applenvme/applenvme.json',
  )
endif

# The RAM disk driver. When a boot loader has placed disks in memory, they hold the system volume, so
# its image is needed before mounting.
boot_service_programs += ['RamDisk']
boot_service_manifests += files('drivers/ramdisk/ramdisk.json')

boot_archive_command = [mkbootarchive_tool, '--output', '@OUTPUT@']

# Every shared object, as the volume holds them: a program is bound against those its DT_NEEDED
# entries name, looked up by soname in /Desktop/Libraries.
system_libraries = {
  'libbase.so': base_shared_library[0],
  'libz.so': zlib_shared_library[0],
  'libpng.so': libpng_shared_library[0],
  'libjpeg.so': libjpeg_shared_library[0],
  'libturbojpeg.so': libturbojpeg_shared_library[0],
  'libzstd.so': zstd_shared_library[0],
  'libbrotlicommon.so': brotli_shared_libraries['brotlicommon'][0],
  'libbrotlidec.so': brotli_shared_libraries['brotlidec'][0],
  'libbrotlienc.so': brotli_shared_libraries['brotlienc'][0],
  'libsharpyuv.so': libwebp_shared_libraries['sharpyuv'][0],
  'libwebp.so': libwebp_shared_libraries['webp'][0],
  'libwebpdemux.so': libwebp_shared_libraries['webpdemux'][0],
  'libwebpmux.so': libwebp_shared_libraries['webpmux'][0],
  'libdav1d.so': dav1d_shared_library[0],
  'libavif.so': libavif_shared_library[0],
  'libopus.so': opus_shared_library[0],
  'libexpat.so': expat_shared_library[0],
  'libbz2.so': bzip2_shared_library[0],
  'liblzma.so': xz_shared_library[0],
  'libarchive.so': libarchive_shared_library[0],
  'libogg.so': libogg_shared_library[0],
  'libvorbis.so': libvorbis_shared_library[0],
  'libvorbisfile.so': libvorbisfile_shared_library[0],
  'libvorbisenc.so': libvorbisenc_shared_library[0],
  'libopusfile.so': opusfile_shared_library[0],
  'libavcdec.so': libavc_shared_library[0],
  'libalac.so': alac_shared_library[0],
  'libfdk-aac.so': fdk_aac_shared_library[0],
  'libhevcdec.so': libhevc_shared_library[0],
  'libvpx.so': libvpx_shared_library[0],
  'libwebm.so': libwebm_shared_library[0],
  'libva.so': libva_shared_library[0],
  'libva-desktop.so': libva_desktop_shared_library[0],
  'libcrypto.so': openssl_crypto_library[0],
  'libssl.so': openssl_ssl_library[0],
  'libcurl.so': curl_shared_library[0],
  'libsqlite3.so': sqlite_shared_library[0],
  'libc++.so': cxx_shared_library[0],
  'libbase-cpp.so': base_cpp_shared_library[0],
  'libfilesystem.so': filesystem_shared_library[0],
  'libpci.so': pci_shared_library[0],
  'libvirtio.so': virtio_shared_library[0],
  'libwindow.so': window_shared_library[0],
  'libdescription.so': description_shared_library[0],
  'libautomation.so': automation_shared_library[0],
  'libgpu.so': gpu_shared_library[0],
  'libvulkan.so': vulkan_loader_shared_library[0],
  'libvulkan_virtio.so': mesa_icds[0],
  'vulkan/icd.d/virtio_icd.json': mesa_icds[1],
  'libharfbuzz.so': harfbuzz_shared_library[0],
  'libharfbuzz-subset.so': harfbuzz_subset_shared_library[0],
  'libicuuc.so': icuuc_shared_library[0],
  'libicui18n.so': icui18n_shared_library[0],
  'libpdfium.so': pdfium_shared_library[0],
  'liblocale.so': locale_shared_library[0],
  'libskia.so': skia_shared_library[0],
  'libdrawing.so': drawing_shared_library[0],
  'libui.so': ui_shared_library[0],
  'libsettings.so': settings_shared_library[0],
  'libapplications.so': applications_shared_library[0],
  'libmediaextension.so': media_extension_shared_libraries['production'][0],
  'libopen.so': open_shared_library[0],
  'libbar.so': bar_shared_library[0],
}

# The test media's own builds of the first-party libraries, which replace these there.
test_library_builds = {
  'libbase.so': base_shared_libraries['test'][0],
  'libbase-cpp.so': base_cpp_shared_libraries['test'][0],
  'libfilesystem.so': filesystem_shared_libraries['test'][0],
  'libpci.so': pci_shared_libraries['test'][0],
  'libvirtio.so': virtio_shared_libraries['test'][0],
  'libwindow.so': window_shared_libraries['test'][0],
  'libdescription.so': description_shared_libraries['test'][0],
  'libautomation.so': automation_shared_libraries['test'][0],
  'libgpu.so': gpu_shared_libraries['test'][0],
  'liblocale.so': locale_shared_libraries['test'][0],
  'libdrawing.so': drawing_shared_libraries['test'][0],
  'libui.so': ui_shared_libraries['test'][0],
  'libsettings.so': settings_shared_libraries['test'][0],
  'libapplications.so': applications_shared_libraries['test'][0],
  'libmediaextension.so': media_extension_shared_libraries['test'][0],
  'libopen.so': open_shared_libraries['test'][0],
  'libbar.so': bar_shared_libraries['test'][0],
}

# The suite's run-time loading fixtures, which belong only to the test media.
test_system_libraries = {
  'libtestplugin.so': test_plugin_library[0],
  'libtestdependent.so': test_dependent_library[0],
  'libtestglobaldependent.so': test_global_dependent_library[0],
  'libtesttlsrejected.so': test_tls_rejected_library[0],
  'libbundlefixture.so': sdk_fixtures[1],
}

if arch == 'aarch64'
  system_libraries += {
    'libvulkan_asahi.so': mesa_icds[3],
    'vulkan/icd.d/asahi_icd.json': mesa_icds[4],
  }
endif
if mesa_radv
  system_libraries += {
    'libvulkan_radeon.so': mesa_icds[3],
    'vulkan/icd.d/radeon_icd.json': mesa_icds[4],
    'radeonsi_drv_video.so': mesa_icds[6],
    'libvulkan_intel.so': mesa_icds[8],
    'vulkan/icd.d/intel_icd.json': mesa_icds[9],
    'libintel_virtio.so': mesa_icds[11],
  }
endif
if media_driver_built
  system_libraries += {
    'iHD_drv_video.so': media_driver[0],
    'libigdgmm.so.12': media_driver[2],
  }
endif

# The archive's shared objects: the three every program links, and the three needed to mount the
# system volume (the file system library FatFs and DesktopFs use, and the two the disk driver uses).
# Nothing that runs before mounting draws, so libwindow.so is loaded from the volume along with the
# Terminal and Compositor.
boot_libraries = {
  'libbase.so': base_shared_library[0],
  'libc++.so': cxx_shared_library[0],
  'libbase-cpp.so': base_cpp_shared_library[0],
  'libfilesystem.so': filesystem_shared_library[0],
  'libpci.so': pci_shared_library[0],
  'libvirtio.so': virtio_shared_library[0],
}
# Only declarations needed before the handover belong here. The system volume still receives all
# package_manifests below.
foreach manifest : boot_service_manifests
  boot_archive_command += [
    '--entry',
    '/Desktop/Manifests/' + fs.name(manifest),
    manifest,
  ]
endforeach

# The /Desktop install the image is named for: one MBR partition holding it complete. The boot
# archive duplicates only bootstrap dependencies. tools/mkdesktopfs.py --check validates the
# generated image; see services/storage.md.
#
# What both modes install is gathered first, and what only the test media install beside it in
# test_desktop_command; each mode's image is written further down.

# When the latest commit was made, in seconds since 1970, which dates everything on the system volume
# (building.md#the-system-volumes-dates). Asked on every build, and written only when it changed, so
# a build at the same commit does not write the images again. The fallback, 2000-01-01, is for a
# tree with no history. The data volume does not take it: a new Data.img discards what runs wrote.
commit_date = vcs_tag(
  command: ['git', 'log', '-1', '--format=%ct'],
  input: 'tools/commit-date.txt.in',
  output: 'commit-date.txt',
  fallback: '946684800',
)

desktop_command = [
  mkdesktopfs_tool,
  '--output',
  '@OUTPUT0@',
  '--date-file',
  commit_date,
  '--label',
  'DESKTOPOS',
  '--uuid',
  system_volume_uuid,
  '--partition-offset',
  '1048576',
  # Sealed, which makes /Desktop read-only in the format itself, not just in the namespace's policy:
  # a sealed volume refuses every write however it is mounted. See services/storage.md.
  '--seal',
  # Compressed, which suits an install built once and read many times. It also makes verifying the
  # seal cheaper, since what is verified at mount is what is stored.
  '--compress',
]
desktop_inputs = [commit_date]
test_desktop_command = []
test_desktop_inputs = []

# Where each program goes on the system volume. Each mode's media take that mode's build of it.
desktop_programs = {}
test_desktop_programs = {}
foreach name : app_programs
  desktop_programs += {'/Apps/' + name: name}
endforeach
foreach name : test_app_programs
  test_desktop_programs += {'/Apps/' + name: name}
endforeach
foreach name : tool_programs
  desktop_programs += {'/Tools/' + name: name}
endforeach
foreach name : test_tool_programs
  test_desktop_programs += {'/Tools/' + name: name}
endforeach

# Built through the SDK rather than the program rules above, and run from the system install as
# well as from bundles; see apps/testsuite/sdk.
test_desktop_command += ['--executable', '/Tools/BundleFixture', sdk_fixtures[0]]
test_desktop_inputs += sdk_fixtures[0]

# The settings schemas, the contract the GUI, CLI and automation read rather than embedding copies,
# carrying the shipped defaults. Each entry maps a domain name to its owner's schema; the installed
# path follows the domain, so services/compositor/display.json becomes
# /Desktop/Settings/System/Display.schema.json and covers the keys under system.display. See
# library/settings.md.
#
# system.boot and system.log are each mode's, generated above, so they are added with the image
# below. They are also placed in the boot archive at the same paths, for services that read them
# before this volume is mounted.
settings_schemas = {
  'apps.activity': files('apps/activity/settings.json')[0],
  'apps.editor': files('apps/editor/settings.json')[0],
  'apps.files': files('apps/files/settings.json')[0],
  'apps.terminal': files('services/terminal/settings.json')[0],
  'apps.viewer': files('apps/viewer/settings.json')[0],
  'system.appearance': files('library/ui/appearance.json')[0],
  'system.audio': files('services/audio/volume.json')[0],
  'system.bluetooth': files('services/bluetooth/settings.json')[0],
  'system.display': files('services/compositor/display.json')[0],
  'system.files': files('library/ui/files.json')[0],
  'system.launcher': files('apps/shell/launcher.json')[0],
  'system.linux': files('services/vms/settings.json')[0],
  'system.lock': files('services/lock/settings.json')[0],
  'system.clipboard': files('services/compositor/clipboard.json')[0],
  'system.media': files('services/media/settings.json')[0],
  'system.microphone': files('services/microphones/settings.json')[0],
  'system.meters': files('services/meters/settings.json')[0],
  'system.mouse': files('services/compositor/mouse.json')[0],
  'system.network': files('services/network/settings.json')[0],
  'system.opening': files('services/open/opening.json')[0],
  'system.plumbing': files('services/open/plumbing.json')[0],
  'system.panel': files('apps/shell/panel.json')[0],
  'system.power': files('services/power/settings.json')[0],
  'system.region': region_schema,
  'system.sandbox': files('apps/sandbox/profiles.json')[0],
  'system.screenshots': files('apps/shell/screenshots.json')[0],
  'system.shares': files('services/smbfs/settings.json')[0],
  'system.time': files('services/time/settings.json')[0],
  'system.touchpad': files('services/compositor/touchpad.json')[0],
  'system.windows': files('services/compositor/windows.json')[0],
  'system.wireless': files('services/wireless/settings.json')[0],
}

foreach name, schema_file : settings_schemas
  components = []
  foreach component : name.split('.')
    components += component.substring(0, 1).to_upper() + component.substring(1)
  endforeach
  desktop_command += ['--entry', '/Settings/' + '/'.join(components) + '.schema.json', schema_file]
  desktop_inputs += schema_file
endforeach

# The test media keep the network service off the uplink the simulated radio's access points bridge
# to, as a system override; see drivers/wireless.md.
test_network_settings = files('drivers/wireless/sim/network.json')[0]
test_desktop_command += ['--entry', '/Settings/System/Network.json', test_network_settings]
test_desktop_inputs += test_network_settings

# Python's standard library, where ports/python/main.c tells the interpreter to look, and its
# extension modules in lib-dynload there. Not in /Desktop/Libraries, since the Loader maps every file
# there once per install and shares it with every process, and only Python opens these.
desktop_command += ['--tree', python_stdlib_path.replace('/Desktop', ''), python_stdlib_directory]
desktop_inputs += python_stdlib
foreach name, file : python_module_bins
  desktop_command += ['--entry', python_module_directory.replace('/Desktop', '') + '/' + name, file]
  desktop_inputs += file
endforeach

desktop_command += ['--executable', '/Tools/lldb-server', lldb_server]
desktop_inputs += lldb_server

foreach name, file : test_system_libraries
  test_desktop_command += ['--entry', '/Libraries/' + name, file]
  test_desktop_inputs += file
endforeach

# The compiled icon sets, which library/drawing opens at /Desktop/Icons. On the volume for the same
# reason as the fonts. icons/README.md describes what a set is built from.
foreach name, bundle : icon_bundles
  desktop_command += ['--entry', '/Icons/' + name + '.icons', bundle]
  desktop_inputs += bundle
endforeach

# The installed fonts, which drawing's font manager reads at /Desktop/Fonts, with what it knows of
# them beyond what they say (Families.txt), the license each requires to travel with it and the
# Nerd Font README that records its icons' attribution. On the
# volume rather than in the boot archive, like libskia.so and libwindow.so, since nothing that runs
# before mounting draws. fonts/README.md records each file's source and purpose.
foreach name : font_files + [
  'Families.txt',
  'OFL-Arimo.txt',
  'OFL-Caladea.txt',
  'OFL-Carlito.txt',
  'OFL-CascadiaCode.txt',
  'OFL-ComicRelief.txt',
  'OFL-Cousine.txt',
  'OFL-Gelasio.txt',
  'OFL-JetBrainsMono.txt',
  'OFL-Noto.txt',
  'OFL-NotoEmoji.txt',
  'OFL-NotoSansCJK.txt',
  'OFL-Roboto.txt',
  'OFL-Tinos.txt',
  'README-JetBrainsMono-NerdFont.md',
]
  desktop_command += ['--entry', '/Fonts/' + name, files('fonts' / name)[0]]
  desktop_inputs += files('fonts' / name)
endforeach

font_index_inputs = []
foreach name : font_files
  font_index_inputs += files('fonts' / name)
endforeach
# What the font manager would otherwise read every font file for in each process that draws. Only
# /Desktop can hold it, since the sealed volume is the one font directory that cannot change after
# the build.
font_index = custom_target(
  'font-index',
  input: font_index_inputs,
  output: 'Index.txt',
  command: [skia_font_index_tool, '@OUTPUT@', '@INPUT@'],
)
desktop_command += ['--entry', '/Fonts/Index.txt', font_index]
desktop_inputs += font_index

# The default wallpaper, the boot splash's scene rendered for a 2160-line screen, which
# system.appearance names. artwork/README.md describes how it is made.
desktop_command += ['--entry', '/Wallpapers/Hills.jpg', files('artwork/wallpapers/Hills.jpg')[0]]
desktop_inputs += files('artwork/wallpapers/Hills.jpg')

# The GPU firmware drivers hand to their devices, which drivers/amdgpu reads at
# /Desktop/Firmware/amdgpu, with the license its redistribution requires beside it. x86-64 only,
# since the only chips it serves are integrated in x86 processors. firmware/README.md records each
# file's source.
if arch == 'x86_64'
  foreach name : [
    'picasso_asd.bin',
    'picasso_ce.bin',
    'picasso_gpu_info.bin',
    'picasso_me.bin',
    'picasso_mec.bin',
    'picasso_mec2.bin',
    'picasso_pfp.bin',
    'picasso_rlc.bin',
    'picasso_rlc_am4.bin',
    'picasso_sdma.bin',
    'picasso_vcn.bin',
    'LICENSE.amdgpu',
  ]
    desktop_command += ['--entry', '/Firmware/amdgpu/' + name, files('firmware/amdgpu' / name)[0]]
    desktop_inputs += files('firmware/amdgpu' / name)
  endforeach

  # The display microcontroller's firmware drivers/intelgpu loads for the XPS 13's display, under
  # the name linux-firmware gives it, with its license beside it.
  foreach name : ['xe3lpd_3002_dmc.bin', 'LICENSE.i915']
    desktop_command += ['--entry', '/Firmware/i915/' + name, files('firmware/i915' / name)[0]]
    desktop_inputs += files('firmware/i915' / name)
  endforeach

  # The GuC firmware drivers/intelgpu loads into both of the XPS 13's GTs and the HuC firmware it
  # loads into the media GT, under the names linux-firmware gives them, with their license beside
  # them.
  foreach name : ['ptl_guc_70.bin', 'ptl_huc.bin', 'LICENSE.xe']
    desktop_command += ['--entry', '/Firmware/xe/' + name, files('firmware/xe' / name)[0]]
    desktop_inputs += files('firmware/xe' / name)
  endforeach

  # The firmware and tunings drivers/intelaudio downloads into the XPS 13's speaker amplifiers,
  # under the names linux-firmware gives them, with their license beside them.
  cirrus_firmware = ['CS35L56_Rev4.5.9.wmfw', 'LICENSE.cirrus']
  foreach speaker : ['spkid1', 'spkid2', 'spkid3']
    foreach amplifier : ['ampl', 'ampr']
      cirrus_firmware += 'cs35l56-b2-dsp1-misc-10280e53-' + speaker + '-' + amplifier + '.bin'
    endforeach
  endforeach
  foreach name : cirrus_firmware
    desktop_command += ['--entry', '/Firmware/cirrus/' + name, files('firmware/cirrus' / name)[0]]
    desktop_inputs += files('firmware/cirrus' / name)
  endforeach

  # The audio DSP's firmware, its module library and the topologies drivers/intelaudio runs the
  # XPS 13's speakers and microphones with, and their license.
  foreach name : [
    'sof-wcl.ri',
    'sof-wcl-openmodules.ri',
    'sof-sdca-1amp-id2.tplg',
    'sof-sdca-mic-id4.tplg',
    'sof-hdmi-pcm5-id5.tplg',
    'LICENCE.Intel',
  ]
    desktop_command += ['--entry', '/Firmware/sof/' + name, files('firmware/sof' / name)[0]]
    desktop_inputs += files('firmware/sof' / name)
  endforeach

  # libdrm's table of AMD product names, where libdrm's own build installs it under its data
  # directory. drivers/amdgpu names the device from it, as libdrm's amdgpu_get_marketing_name does.
  desktop_command += [
    '--entry',
    '/Data/libdrm/amdgpu.ids',
    files('external/libdrm/data/amdgpu.ids')[0],
  ]
  desktop_inputs += files('external/libdrm/data/amdgpu.ids')
endif

# The Wi-Fi firmware the iwm and iwlmld drivers in drivers/wireless hand their cards, under the names
# linux-firmware gives them, with the license their redistribution requires beside them.
# firmware/README.md records their source.
foreach name : ['iwlwifi-9260-th-b0-jf-b0-46.ucode', 'iwlwifi-bz-b0-wh-b0-c109.ucode', 'LICENCE.iwlwifi_firmware']
  desktop_command += ['--entry', '/Firmware/iwlwifi/' + name, files('firmware/iwlwifi' / name)[0]]
  desktop_inputs += files('firmware/iwlwifi' / name)
endforeach

# The firmware drivers/bluetooth loads into the same card's Bluetooth half and into the XPS 13's
# integrated controller, with its license beside it. firmware/README.md records its source.
foreach name : [
  'ibt-18-16-1.sfi',
  'ibt-18-16-1.ddc',
  'ibt-1190-01a1-iml.sfi',
  'ibt-1190-01a1-pci.sfi',
  'ibt-1190-01a1-pci.ddc',
  'LICENCE.ibt_firmware',
]
  desktop_command += [
    '--entry',
    '/Firmware/intel-bluetooth/' + name,
    files('firmware/intel-bluetooth' / name)[0],
  ]
  desktop_inputs += files('firmware/intel-bluetooth' / name)
endforeach

# Every toybox command, linked to the single binary containing them all, as upstream installs a
# multicall binary. The shell finds the link on PATH, the Loader follows it to the image, and the
# image reads its name from argv[0]. The shell needs no list of commands.
foreach name : toybox_commands
  desktop_command += ['--symlink', '/Tools/' + name, 'toybox']
endforeach

# sh, a link to zsh, which emulates a POSIX shell when it is started under that name, as upstream
# intends. Scripts written for sh run with `sh script` or `sh -c`; see ports/zsh/README.md#sh.
desktop_command += ['--symlink', '/Tools/sh', 'zsh']

# The names Vim is started under, each of which chooses how it starts; see ports/vim/README.md.
foreach name : ['vi', 'view', 'ex', 'vimdiff']
  desktop_command += ['--symlink', '/Tools/' + name, 'vim']
endforeach

# python3, the name scripts' `#!/usr/bin/env python3` lines and other programs look for, as upstream
# installs it beside python. See ports/python/README.md.
desktop_command += ['--symlink', '/Tools/python3', 'python']

foreach name : service_programs
  desktop_programs += {'/Services/' + name: name}
endforeach
foreach name : test_service_programs
  test_desktop_programs += {'/Services/' + name: name}
endforeach

foreach file : jq_test_files
  test_desktop_command += ['--entry', '/Test/jq/' + fs.relative_to(file, src_root / 'external/jq/tests'), file]
  test_desktop_inputs += file
endforeach

# OpenSSL's configuration, in the OPENSSLDIR its build names, beside the mode's trust store, which
# is added with the image below; see ports/openssl/README.md.
desktop_command += ['--entry', '/Data/ssl/openssl.cnf', files('external/openssl/apps/openssl.cnf')[0]]
desktop_inputs += files('external/openssl/apps/openssl.cnf')

# ICU's data, where libicuuc.so opens it by its package name; see ports/icu/README.md.
desktop_command += ['--entry', '/Data/ICU/' + icu_data_name, icu_data[0]]
desktop_inputs += icu_data

# The C library's locales; see library/locale.md#the-c-library.
desktop_command += ['--entry', '/Data/Locales/locale-archive', locale_archive]
desktop_inputs += locale_archive

# The registry of file types, which the system's programs read as they are and nothing adds to; see
# services/open.md#file-types.
desktop_command += ['--entry', '/Data/Types.json', types_registry]
desktop_inputs += types_registry

# zsh's settings, which the seeded .zshrc sources, and its function library, completion included,
# the directory its fpath starts with; see ports/zsh/README.md.
desktop_command += ['--entry', '/Data/Zsh/zshrc', zsh_system_zshrc]
desktop_inputs += zsh_system_zshrc
desktop_command += ['--tree', '/Data/Zsh/Functions', zsh_functions_directory]
desktop_inputs += zsh_functions

# Vim's syntax highlighting, manual and other files of its own; see ports/vim/README.md.
desktop_command += ['--tree', '/Data/Vim', vim_runtime_directory]
desktop_inputs += vim_runtime

# The time zone database, a TZif file per zone; see ports/tz/README.md.
desktop_command += ['--tree', '/Data/Zoneinfo', tz_zoneinfo_directory]
desktop_inputs += tz_zoneinfo

# The fixed names POSIX programs look for under /etc and /usr, which the namespace reaches here:
# /etc through PosixFs, which adds the names it makes, and /usr through a link. The links name the
# installed trust store, zones and Python library by the paths ports look for them under, and
# /usr/bin the system's programs, as the namespace's /bin does. See services/files.md#posix-names.
foreach name : ['hosts', 'protocols', 'services', 'shells']
  desktop_command += ['--entry', '/Data/Posix/etc/' + name, files('services/posixfs/etc' / name)[0]]
  desktop_inputs += files('services/posixfs/etc' / name)
endforeach
# os-release names the version as uname does. VERSION_ID takes only a release's own characters, so
# it leaves +dev to VERSION.
os_release = configure_file(
  input: 'services/posixfs/os-release.in',
  output: 'os-release',
  configuration: {
    'VERSION': desktop_version,
    'VERSION_ID': desktop_version.split('+')[0],
  },
)
desktop_command += ['--entry', '/Data/Posix/etc/os-release', os_release]
desktop_inputs += os_release
desktop_command += [
  '--symlink',
  '/Data/Posix/etc/ssl',
  '/Desktop/Data/ssl',
  '--symlink',
  '/Data/Posix/usr/share/zoneinfo',
  '/Desktop/Data/Zoneinfo',
  '--symlink',
  '/Data/Posix/usr/bin',
  '/Desktop/Tools',
  '--symlink',
  '/Data/Posix/usr/lib/python' + python_version,
  python_stdlib_path,
]

# The license notices that the system's own code and the third-party code built into the image
# require in a binary copy, installed under /Desktop/Licenses. licenses.md gives the rule and
# names the components that need none. The fonts' and the firmware's licenses are installed beside
# them instead.
#
# First, each component's own license file, by the name it is installed under.
license_files = {
  'DesktopOS': 'LICENSE',
  'brotli': 'external/brotli/LICENSE',
  'capnproto': 'external/capnproto/LICENSE',
  'bzip2': 'external/bzip2/LICENSE',
  # Chromium's video decoders and parsers, and Intel's VA-API header they name; see
  # external/chromium/README.md.
  'chromium/LICENSE': 'external/chromium/LICENSE',
  'chromium/libva_protected_content': 'external/chromium/third_party/libva_protected_content/LICENSE',
  'curl': 'external/curl/COPYING',
  'expat': 'external/expat/expat/COPYING',
  'dav1d': 'external/dav1d/COPYING',
  'freetype/LICENSE.TXT': 'external/freetype/LICENSE.TXT',
  'freetype/FTL.TXT': 'external/freetype/docs/FTL.TXT',
  'frigg': 'external/frigg/LICENSE',
  'harfbuzz': 'external/harfbuzz/COPYING',
  'icu': 'external/icu/LICENSE',
  'jq/COPYING': 'external/jq/COPYING',
  'jq/decNumber.html': 'external/jq/vendor/decNumber/ICU-license.html',
  'jq/Oniguruma': 'external/jq/vendor/oniguruma/COPYING',
  'libarchive': 'external/libarchive/COPYING',
  'libavif': 'external/libavif/LICENSE',
  'libjpeg-turbo/LICENSE.md': 'external/libjpeg-turbo/LICENSE.md',
  'libjpeg-turbo/README.ijg': 'external/libjpeg-turbo/README.ijg',
  'libsbc': 'external/libsbc/LICENSE',
  'libsmarter': 'external/libsmarter/LICENSE',
  'libva': 'external/libva/COPYING',
  'libwebp': 'external/libwebp/COPYING',
  'llvm/libc++': 'external/llvm-project/libcxx/LICENSE.TXT',
  'llvm/libc++abi': 'external/llvm-project/libcxxabi/LICENSE.TXT',
  'llvm/libunwind': 'external/llvm-project/libunwind/LICENSE.TXT',
  'lwip': 'external/lwip/COPYING',
  'mimalloc': 'external/mimalloc/LICENSE',
  'mlibc': 'external/mlibc/LICENSE',
  'openssh': 'external/openssh/LICENCE',
  'opus': 'external/opus/COPYING',
  'opusfile': 'external/opusfile/COPYING',
  # The Bluetooth host stack, Sapphire, with the Pigweed modules under it, the Emboss runtime its
  # packet views use and Fuchsia's fit and stdcompat; see drivers/bluetooth/sapphire/meson.build.
  'pigweed/LICENSE': 'external/pigweed/LICENSE',
  'pigweed/emboss': 'external/emboss/LICENSE',
  'pigweed/fuchsia': 'external/pigweed/third_party/fuchsia/repo/LICENSE',
  'libavc/LICENSE': 'external/libavc/LICENSE',
  'alac': 'external/alac/LICENSE',
  'libavc/NOTICE': 'external/libavc/NOTICE',
  'fdk-aac': 'external/fdk-aac/NOTICE',
  'libhevc/LICENSE': 'external/libhevc/LICENSE',
  'libhevc/NOTICE': 'external/libhevc/NOTICE',
  'libvpx/LICENSE': 'external/libvpx/LICENSE',
  'libvpx/PATENTS': 'external/libvpx/PATENTS',
  # Its parser of AV1 streams, which Chromium's AV1 decoder reads with; see
  # library/media/chromium/README.md.
  'libgav1': 'external/libgav1/LICENSE',
  'libwebm/LICENSE': 'external/libwebm/LICENSE.TXT',
  'libwebm/PATENTS': 'external/libwebm/PATENTS.TXT',
  'libogg': 'external/libogg/COPYING',
  'libvorbis': 'external/libvorbis/COPYING',
  'pdfium/LICENSE': 'external/pdfium/LICENSE',
  'pdfium/abseil-cpp': 'external/abseil-cpp/LICENSE',
  'pdfium/agg23': 'external/pdfium/third_party/agg23/copying',
  'pdfium/dragonbox': 'external/dragonbox/LICENSE-Boost',
  'pdfium/fast_float': 'external/fast_float/LICENSE-MIT',
  'pdfium/highway': 'external/highway/LICENSE',
  'pdfium/lcms': 'external/pdfium/third_party/lcms/src/LICENSE',
  'pdfium/libopenjpeg': 'external/pdfium/third_party/libopenjpeg/src/LICENSE',
  'openssl': 'external/openssl/LICENSE.txt',
  'python/LICENSE': 'external/cpython/LICENSE',
  'python/license.rst': 'external/cpython/Doc/license.rst',
  'skia': 'external/skia/LICENSE',
  'sqlite': 'external/sqlite/LICENSE.md',
  'vim': 'external/vim/LICENSE',
  'vulkan-loader': 'external/vulkan-loader/LICENSE.txt',
  'vulkanmemoryallocator': 'external/vulkanmemoryallocator/LICENSE.txt',
  'wuffs': 'external/wuffs/LICENSE',
  'xz': 'external/xz/COPYING.0BSD',
  'zstd': 'external/zstd/LICENSE',
  'zsh': 'external/zsh/LICENCE',
  'ca-certificates': 'ports/openssl/cacert.pem.license',
}
if arch == 'x86_64'
  license_files += {'acpica': 'external/acpica/LICENSE.BSD-3-Clause'}
endif
if media_driver_built
  license_files += {
    'gmmlib': 'external/gmmlib/LICENSE.md',
    'media-driver': 'external/media-driver/LICENSE.md',
  }
endif
foreach name, path : license_files
  desktop_command += ['--entry', '/Licenses/' + name, files(path)[0]]
  desktop_inputs += files(path)
endforeach

# Then the components with no license file naming their copyright holders, whose files each carry
# their own notice, collected from those files by tools/license_notices.py. library/mesa collects
# Mesa's and libdrm's, since it knows which sources the ICDs are linked from.
license_notices_tool = find_program('tools/license_notices.py')
license_notices = {
  'mesa': mesa_icds[mesa_notices_index],
  'libdrm': mesa_icds[mesa_notices_index + 1],
  # Every file of the import, which tools/openbsd-import.py replaces as a whole and records the
  # commit of.
  'openbsd': custom_target(
    'openbsd-notices',
    output: 'openbsd-notices.txt',
    input: files('external/openbsd/COMMIT'),
    command: [
      license_notices_tool,
      '--title',
      'OpenBSD',
      '--root',
      src_root / 'external/openbsd/sys',
      '--output',
      '@OUTPUT@',
      src_root / 'external/openbsd/sys',
    ],
  ),
  # openrsync, whose license file names only its author. compats.c and the config.h ports/rsync
  # generates each join several projects' sources, so every notice in them counts.
  'openrsync': custom_target(
    'openrsync-notices',
    output: 'openrsync-notices.txt',
    input: rsync_notice_sources + [rsync_generated[0]],
    command: [
      license_notices_tool,
      '--title',
      'openrsync',
      '--root',
      rsync_root,
      '--output',
      '@OUTPUT@',
      '--every',
      rsync_root / 'compats.c',
      '--every',
      rsync_generated[0],
      rsync_notice_sources,
    ],
  ),
  # HACL*, which the interpreter's hash modules are built from. refresh.sh records its revision.
  'python/HACL': custom_target(
    'hacl-notices',
    output: 'hacl-notices.txt',
    input: files('external/cpython/Modules/_hacl/refresh.sh'),
    command: [
      license_notices_tool,
      '--title',
      'HACL*',
      '--root',
      src_root / 'external/cpython/Modules/_hacl',
      '--output',
      '@OUTPUT@',
      src_root / 'external/cpython/Modules/_hacl',
    ],
  ),
  # What drivers/bluetooth takes from Linux's hci_bcm4377: the rings a Mac's Broadcom controller
  # shares with its host, and how it is started. Each file carries Asahi Linux's notice.
  'bluetooth': custom_target(
    'bluetooth-notices',
    output: 'bluetooth-notices.txt',
    input: files(
      'drivers/bluetooth/broadcom.cpp',
      'drivers/bluetooth/broadcom.h',
      'drivers/bluetooth/broadcom_firmware.h',
      'drivers/bluetooth/broadcom_rings.h',
    ),
    command: [
      license_notices_tool,
      '--title',
      'Broadcom Bluetooth',
      '--root',
      src_root / 'drivers/bluetooth',
      '--output',
      '@OUTPUT@',
      '@INPUT@',
    ],
  ),
  # What drivers/applephy takes from Linux's phy/apple/atc.c: how the PHY of a Mac's USB-C or HDMI
  # port is started. Both files carry Asahi Linux's notice.
  'applephy': custom_target(
    'applephy-notices',
    output: 'applephy-notices.txt',
    input: files('drivers/applephy/phy.cpp', 'drivers/applephy/phy.h'),
    command: [
      license_notices_tool,
      '--title',
      'Apple PHY',
      '--root',
      src_root / 'drivers/applephy',
      '--output',
      '@OUTPUT@',
      '@INPUT@',
    ],
  ),
  # What drivers/applegpu takes from Asahi Linux's gpu/drm/asahi: what a Mac's GPU and its firmware
  # are given. Each file carries its notice.
  'applegpu': custom_target(
    'applegpu-notices',
    output: 'applegpu-notices.txt',
    input: files(
      'drivers/applegpu/channel.h',
      'drivers/applegpu/client.cpp',
      'drivers/applegpu/client.h',
      'drivers/applegpu/compute.cpp',
      'drivers/applegpu/firmware.h',
      'drivers/applegpu/gpu.cpp',
      'drivers/applegpu/gpu.h',
      'drivers/applegpu/jobs.h',
      'drivers/applegpu/mmu.cpp',
      'drivers/applegpu/mmu.h',
      'drivers/applegpu/pagetable.cpp',
      'drivers/applegpu/pagetable.h',
      'drivers/applegpu/queue.cpp',
      'drivers/applegpu/queue.h',
      'drivers/applegpu/render.cpp',
      'drivers/applegpu/submitting.h',
      'drivers/applegpu/tiler.cpp',
      'drivers/applegpu/tiler.h',
    ),
    command: [
      license_notices_tool,
      '--title',
      'Apple GPU',
      '--root',
      src_root / 'drivers/applegpu',
      '--output',
      '@OUTPUT@',
      '@INPUT@',
    ],
  ),
  # What drivers/appledcp takes from Linux's gpu/drm/apple and its display crossbar: what a Mac's
  # display coprocessors are called with. Each file carries Asahi Linux's notice.
  'appledcp': custom_target(
    'appledcp-notices',
    output: 'appledcp-notices.txt',
    input: files(
      'drivers/appledcp/engine.cpp',
      'drivers/appledcp/messages.h',
      'drivers/appledcp/port.cpp',
      'drivers/appledcp/port.h',
      'drivers/appledcp/services.cpp',
      'drivers/appledcp/services.h',
    ),
    command: [
      license_notices_tool,
      '--title',
      'Apple display coprocessor',
      '--root',
      src_root / 'drivers/appledcp',
      '--output',
      '@OUTPUT@',
      '@INPUT@',
    ],
  ),
  # What a Mac's sound takes from OpenBSD's aplaudio drivers, which is its ports, clocks and DMA
  # controllers, from Asahi Linux's soc/apple/aop, which is the processor its microphones are
  # behind, with the rings drivers/appledcp uses too, and from its speakersafetyd, which is how hot its
  # speakers get. Each file carries its notice.
  'applesound': custom_target(
    'applesound-notices',
    output: 'applesound-notices.txt',
    input: files(
      'drivers/admac/admac.cpp',
      'drivers/admac/admac.h',
      'drivers/appleaop/endpoint.cpp',
      'drivers/appleaop/endpoint.h',
      'drivers/appleaop/microphones.cpp',
      'drivers/appleaop/microphones.h',
      'drivers/applesound/clock.cpp',
      'drivers/applesound/clock.h',
      'drivers/applesound/port.cpp',
      'drivers/applesound/port.h',
      'drivers/rtkit/rings.cpp',
      'drivers/rtkit/rings.h',
      'drivers/speakers/heat.cpp',
      'drivers/speakers/heat.h',
      'drivers/speakers/machines.h',
    ),
    command: [
      license_notices_tool,
      '--title',
      'Apple sound',
      '--root',
      src_root / 'drivers',
      '--output',
      '@OUTPUT@',
      '@INPUT@',
    ],
  ),
}
if arch == 'x86_64'
  # What drivers/amdgpu takes from Linux's amdgpu: the GFX9 clear state, register offsets and
  # masks, the AtomBIOS interpreter, the golden settings, the display engine's bandwidth
  # calculation and the video engine's interface. Each file carries AMD's notice.
  license_notices += {
    'amdgpu': custom_target(
      'amdgpu-notices',
      output: 'amdgpu-notices.txt',
      input: files(
        'drivers/amdgpu/atom.cpp',
        'drivers/amdgpu/atom.h',
        'drivers/amdgpu/clearstate_gfx9.h',
        'drivers/amdgpu/dcn.h',
        'drivers/amdgpu/dml/dcn_calc_auto.c',
        'drivers/amdgpu/dml/dcn_calc_auto.h',
        'drivers/amdgpu/dml/dcn_calc_math.c',
        'drivers/amdgpu/dml/dcn_calc_math.h',
        'drivers/amdgpu/dml/dcn_calcs.h',
        'drivers/amdgpu/dml/display_mode_enums.h',
        'drivers/amdgpu/dml/display_mode_structs.h',
        'drivers/amdgpu/dml/dml1_display_rq_dlg_calc.c',
        'drivers/amdgpu/dml/dml1_display_rq_dlg_calc.h',
        'drivers/amdgpu/dml/dml_inline_defs.h',
        'drivers/amdgpu/gfx.cpp',
        'drivers/amdgpu/registers.h',
        'drivers/amdgpu/sdma.cpp',
        'drivers/amdgpu/vcn.cpp',
      ),
      command: [
        license_notices_tool,
        '--title',
        'AMD GPU',
        '--root',
        src_root / 'drivers/amdgpu',
        '--output',
        '@OUTPUT@',
        '@INPUT@',
      ],
    ),
    # What drivers/intelgpu takes from Linux's xe and i915: the GT's rule tables, the GuC's
    # interface, register names and fields, the C10 PHY's tables and the logical ring context.
    # Each file carries Intel's notice.
    'intelgpu': custom_target(
      'intelgpu-notices',
      output: 'intelgpu-notices.txt',
      input: files(
        'drivers/intelgpu/gt_registers.h',
        'drivers/intelgpu/gt_setup.cpp',
        'drivers/intelgpu/gt_setup.h',
        'drivers/intelgpu/guc_abi.h',
        'drivers/intelgpu/lrc.cpp',
        'drivers/intelgpu/lrc.h',
        'drivers/intelgpu/phy.cpp',
        'drivers/intelgpu/phy.h',
        'drivers/intelgpu/registers.h',
      ),
      command: [
        license_notices_tool,
        '--title',
        'Intel GPU',
        '--root',
        src_root / 'drivers/intelgpu',
        '--output',
        '@OUTPUT@',
        '@INPUT@',
      ],
    ),
  }
endif
foreach name, notices : license_notices
  desktop_command += ['--entry', '/Licenses/' + name, notices]
  desktop_inputs += notices
endforeach

foreach manifest : package_manifests
  desktop_command += [
    '--entry',
    '/Manifests/' + fs.name(manifest),
    manifest,
  ]
  desktop_inputs += manifest
endforeach
foreach manifest : test_package_manifests
  test_desktop_command += [
    '--entry',
    '/Manifests/' + fs.name(manifest),
    manifest,
  ]
  test_desktop_inputs += manifest
endforeach

# The suite's fixtures under /Desktop/Test, which belong only to the test media. Sectors.txt
# exercises multi-block reads with self-identifying data.
test_desktop_command += ['--fixture', '/Test/Sectors.txt', '600']

# Files for the concurrent fill test in apps/testsuite, each spanning several blocks and a different
# number of chunks, so a fill given another file's leaf cannot read correctly by accident.
foreach index : range(8)
  test_desktop_command += [
    '--fixture',
    '/Test/Concurrent/@0@.txt'.format(index),
    '@0@'.format(330 + 130 * index),
  ]
endforeach

# Two links to that fixture, one relative and one absolute, since a walk handles them differently:
# a relative target continues from the link's directory, and an absolute one restarts from the
# walk's root.
test_desktop_command += [
  '--symlink',
  '/Test/Relative.txt',
  'Sectors.txt',
  '--symlink',
  '/Test/Absolute.txt',
  '/Desktop/Test/Sectors.txt',
]

#############################################################
# Boot medium
#
# A machine with UEFI firmware boots the EFI application below from an EFI system
# partition: a PC, which requires it, and an ARM machine with such firmware.
# QEMU's virt board can also be given the architecture's flat image with a
# devicetree directly, which is quicker. See kernel/boot.md.
#############################################################

# The boot loader, a PE32+ EFI application rather than ELF, built by explicit compiler and linker
# commands. See tools/link-efi.py for why.
efi_loader_name = {'x86_64': 'BOOTX64.EFI', 'aarch64': 'BOOTAA64.EFI'}[arch]
efi_loader = custom_target(
  efi_loader_name,
  output: efi_loader_name,
  input: files(
    'kernel/machine/efi/loader.cpp',
    'kernel/machine/efi/log.cpp',
    'kernel/machine/efi/medium.cpp',
    'kernel/machine/efi/splash.cpp',
    'kernel/machine/efi' / {'pc': 'pc.cpp', 'arm64': 'arm64.cpp'}[machine],
  ),
  depend_files: files(
    'artwork/boot/background.qoi',
    'artwork/boot/logo.qoi',
    'common-include/desktop/boot_source.h',
    'common-include/desktop/command_line.h',
    'common-include/desktop/devicetree.h',
    'common-include/desktop/firmware_variables.h',
    'common-include/desktop/framebuffer.h',
    'common-include/desktop/ram_disk.h',
    'kernel/machine/efi/devicetree.h',
    'kernel/machine/efi/efi.h',
    'kernel/machine/efi/loader.h',
    'kernel/machine/efi/medium.h',
    'kernel/machine/efi/random.h',
    'kernel/machine/efi/splash.h',
    'kernel/machine/efi/tftp.h',
    'kernel/machine/pc/include/machine/boot_info.h',
  ),
  command: [
    link_efi_tool,
    '--arch',
    arch,
    '--clang',
    meson.get_compiler('cpp').cmd_array()[-1],
    '--link',
    lld_link.full_path(),
    '--include',
    src_root / 'kernel' / 'machine' / 'pc' / 'include',
    '--include',
    src_root / 'common-include',
    '--embed',
    src_root / 'artwork',
    '--output',
    '@OUTPUT@',
    '@INPUT@',
  ],
  build_by_default: true,
)

# The boot disk, whose one partition is the EFI system partition. QEMU attaches this and the system
# and data volumes as separate disks.

boot_disk_command = [
  mkfatimage_tool,
  '--output',
  '@OUTPUT@',
  # The whole disk: 1 MB before the partition for the table, then the partition. The size keeps the
  # volume above the FAT32 minimum; below about 33 MB the same layout is a FAT16 volume, which a
  # strict reader rightly rejects. See tools/mkfatimage.py.
  '--size',
  '50331648',
  '--label',
  'BOOT',
  '--serial',
  boot_volume_serial,
  '--scheme',
  'gpt',
  '--esp',
]

# The writable data volume, marked as a user volume, which the namespace mounts at /User. Its label,
# User, makes the user name user (services/storage.md#the-user-name). Seed the user's .zshrc in its
# Home directory when creating the image and, in the test media, a file for write tests and the
# bundles below.
data_command = [
  mkdesktopfs_tool,
  '--output',
  '@OUTPUT@',
  '--label',
  'User',
  '--uuid',
  data_volume_uuid,
  '--user-volume',
  '--partition-offset',
  '1048576',
  '--entry',
  '/Home/.zshrc',
  zsh_default_zshrc,
]

# The test media place bundles built through the SDK: BundleFixture carrying its own
# libbundlefixture.so, BundleBare with no Libraries directory, which binds against the system's, and
# UiFixture, which links libui and Skia, PngFixture, which uses libpng and zlib, JpegFixture, which
# uses libjpeg and TurboJPEG, SettingsFixture, which carries a settings schema, CompressionFixture,
# which uses zstd and brotli, ImageFixture, which uses libwebp, libavif, dav1d and Skia's codecs over
# them, with two of libavif's test images beside it, OpusFixture, which uses opus, RustFixture,
# which cargo builds, with LibcTest, the libc crate's check, GoFixture, which desktop-go builds with
# cgo, and GoFixtureNoCgo, without, and XSysTest, the check of the SDK's golang.org/x/sys.
sdk_settings_schema = files('apps/testsuite/sdk/settings.schema.json')[0]
# Programs for Linux in a virtual machine, with no C library.
linux_program_command = [
  meson.get_compiler('c').cmd_array()[-1],
  '--target=' + arch + '-linux-gnu',
  '-std=gnu23',
  '-O2',
  '-ffreestanding',
  '-fno-stack-protector',
  '-nostdlib',
  '-static',
  '-fuse-ld=lld',
  '-Wl,--strip-all',
  first_party_warning_flags,
  '-MD',
  '-MF',
  '@DEPFILE@',
]
# One that uses the GPU. It speaks the AMD protocol, which drivers/testgpu serves.
linux_gpu_test = custom_target(
  'gputest',
  input: 'apps/testsuite/linux/gputest.c',
  output: 'gputest',
  depfile: 'gputest.d',
  command: linux_program_command + [
    '-Wno-gnu-variable-sized-type-not-at-end',
    '-I' + src_root / 'apps' / 'testsuite' / 'linux' / 'include',
    amdgpu_protocol_flags,
    '-o',
    '@OUTPUT@',
    '@INPUT@',
  ],
)
# And one with a window, in shared memory, which the suite and tools/drive/linux.json run.
linux_window_test = custom_target(
  'windowtest',
  input: 'apps/testsuite/linux/windowtest.c',
  output: 'windowtest',
  depfile: 'windowtest.d',
  command: linux_program_command + ['-o', '@OUTPUT@', '@INPUT@'],
)
# The media extension fixture's manifest, declaring what it reads and decodes.
media_fixture_manifest = files('apps/testsuite/sdk/media.json')[0]
avif_test_images = files(
  'external/libavif/tests/data/white_1x1.avif',
  'external/libavif/tests/data/colors-animated-8bpc.avif',
)
# Clips the previews play, from Chromium's test data (external/chromium/README.md), and one made for
# the suite (apps/testsuite/README.md#the-fine-blocks-clip).
media_test_clips = {
  'hevc-fine-blocks.mp4': files('apps/testsuite/media/hevc-fine-blocks.mp4')[0],
  'bear.mp4': files('external/chromium/media/test/data/bear.mp4')[0],
  'bear-av1-opus.mp4': files('external/chromium/media/test/data/bear-av1-opus.mp4')[0],
  'bear_rotate_90.mp4': files('external/chromium/media/test/data/bear_rotate_90.mp4')[0],
  'bear-audio-lc-aac.aac': files('external/chromium/media/test/data/bear-audio-lc-aac.aac')[0],
  'bear-640x360-a_frag.mp4': files('external/chromium/media/test/data/bear-640x360-a_frag.mp4')[0],
  'bear-320x240-v_frag-vp9.mp4': files(
    'external/chromium/media/test/data/bear-320x240-v_frag-vp9.mp4',
  )[0],
  'bear-320x240-v_frag-hevc.mp4': files(
    'external/chromium/media/test/data/bear-320x240-v_frag-hevc.mp4',
  )[0],
  'hevc-8bit.mp4': files(
    'external/chromium/media/test/data/quick-brown-fox-1280x720-hevc-rext-8bit-420-no-audio.mp4',
  )[0],
  'hevc-10bit.mp4': files(
    'external/chromium/media/test/data/quick-brown-fox-1280x720-hevc-rext-10bit-420-no-audio.mp4',
  )[0],
  'four-colors.mp4': files('external/chromium/media/test/data/four-colors.mp4')[0],
  'four-colors-hevc.mp4': files('external/chromium/media/test/data/four-colors-hevc.mp4')[0],
  'four-colors-av1.mp4': files('external/chromium/media/test/data/four-colors-av1.mp4')[0],
  'four-colors-vp9.webm': files('external/chromium/media/test/data/four-colors-vp9.webm')[0],
  'bear.webm': files('external/chromium/media/test/data/bear.webm')[0],
  'bear-av1.webm': files('external/chromium/media/test/data/bear-av1.webm')[0],
  'bear-opus.webm': files('external/chromium/media/test/data/bear-opus.webm')[0],
  'bear-vorbis.webm': files('external/chromium/media/test/data/bear-320x240-audio-only.webm')[0],
  'sfx-flac.mp4': files('external/chromium/media/test/data/sfx-flac.mp4')[0],
  'bear_pcm_s16be.mov': files('external/chromium/media/test/data/bear_pcm_s16be.mov')[0],
  'testsrc.mkv': files('external/chromium/media/test/data/testsrc-no-durations-h264.mkv')[0],
}
test_data_command = [
  '--fixture',
  '/Fixture.txt',
  '8',
  '--executable',
  '/Apps/BundleFixture/BundleFixture',
  sdk_fixtures[0],
  '--entry',
  '/Apps/BundleFixture/Libraries/libbundlefixture.so',
  sdk_fixtures[2],
  '--executable',
  '/Apps/BundleBare/BundleBare',
  sdk_fixtures[0],
  '--executable',
  '/Apps/UiFixture/UiFixture',
  sdk_fixtures[3],
  '--executable',
  '/Apps/PngFixture/PngFixture',
  sdk_fixtures[4],
  '--executable',
  '/Apps/JpegFixture/JpegFixture',
  sdk_fixtures[5],
  '--executable',
  '/Apps/SettingsFixture/SettingsFixture',
  sdk_fixtures[6],
  '--entry',
  '/Apps/SettingsFixture/Settings.schema.json',
  sdk_settings_schema,
  '--executable',
  '/Apps/CompressionFixture/CompressionFixture',
  sdk_fixtures[7],
  '--executable',
  '/Apps/ImageFixture/ImageFixture',
  sdk_fixtures[8],
  '--entry',
  '/Apps/ImageFixture/white_1x1.avif',
  avif_test_images[0],
  '--entry',
  '/Apps/ImageFixture/colors-animated-8bpc.avif',
  avif_test_images[1],
  '--executable',
  '/Apps/OpusFixture/OpusFixture',
  sdk_fixtures[9],
  '--executable',
  '/Apps/MediaFixture/MediaFixture',
  sdk_fixtures[10],
  '--entry',
  '/Apps/MediaFixture/Manifest.json',
  media_fixture_manifest,
  '--executable',
  '/Apps/RustFixture/RustFixture',
  rust_fixtures[0],
  '--executable',
  '/Apps/LibcTest/LibcTest',
  libc_test[0],
  '--executable',
  '/Apps/GoFixture/GoFixture',
  go_fixtures[0],
  '--executable',
  '/Apps/GoFixtureNoCgo/GoFixtureNoCgo',
  go_fixtures[1],
  '--executable',
  '/Apps/XSysTest/XSysTest',
  x_sys_test[0],
  '--entry',
  '/Fixtures/gputest',
  linux_gpu_test[0],
  '--entry',
  '/Fixtures/windowtest',
  linux_window_test[0],
]
foreach name, clip : media_test_clips
  test_data_command += ['--entry', '/Media/' + name, clip]
endforeach
test_data_inputs = [
  linux_gpu_test[0],
  linux_window_test[0],
  rust_fixtures[0],
  libc_test[0],
  go_fixtures[0],
  go_fixtures[1],
  x_sys_test[0],
  sdk_fixtures[0],
  sdk_fixtures[2],
  sdk_fixtures[3],
  sdk_fixtures[4],
  sdk_fixtures[5],
  sdk_fixtures[6],
  sdk_fixtures[7],
  sdk_fixtures[8],
  sdk_fixtures[9],
  sdk_fixtures[10],
  sdk_settings_schema,
  media_fixture_manifest,
] + avif_test_images + media_test_clips.values()

# The drive the suite plugs in over QMP, and a person by hand with tools/run.py --usb. The same for
# both modes.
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

mkramdisk_tool = find_program(meson.project_source_root() / 'tools' / 'mkramdisk.py')
netboot_tool = find_program(meson.project_source_root() / 'tools' / 'netboot.py')
if machine != 'pc'
  mkinitrd_tool = find_program(meson.project_source_root() / 'tools' / 'mkinitrd.py')
endif
stage_tool = find_program(meson.project_source_root() / 'tools' / 'stage.py')

# The machine QEMU runs, as files of arguments tools/run.py reads. Both modes use the same ones: each
# names its media relative to the directory QEMU runs in, which is the mode's under out/, where
# the system target below stages them.
#
# The boot medium differs most between the two machines, by necessity. The PC requires UEFI, so QEMU
# runs the same edk2 firmware as a real machine and boots the EFI system partition on Boot.disk. The
# virt board is given the architecture's flat image, which tools/mkarm64image.py wraps the kernel ELF
# in; QEMU's ELF loading path would pass neither the devicetree nor the ramdisk. It boots the same
# partition where it is given firmware (tools/run.py --firmware).
qemu_binary = 'qemu-system-' + arch

# The firmware: QEMU's own build of edk2, installed beside the emulator, or a Linux distribution's
# package of it, unless a build specifies a directory.
#
# Separate code and variables, as edk2 is packaged, so each mode can have its own variable store: the
# code is read-only and shared, and the copy the system target stages beside the mode's media
# receives the firmware's boot entries. A fresh store has none, which is why the loader is at the
# removable-media path the firmware falls back to.
uefi_directories = [get_option('uefi_firmware')]
if uefi_directories == ['']
  uefi_directories = [{'x86_64': '/usr/share/OVMF', 'aarch64': '/usr/share/AAVMF'}[arch]]
  qemu_for_firmware = find_program(qemu_binary, dirs: extra_bin_dirs, required: false)
  if qemu_for_firmware.found()
    uefi_directories = [
      fs.parent(fs.parent(qemu_for_firmware.full_path())) / 'share' / 'qemu',
    ] + uefi_directories
  endif
endif

uefi_code = ''
foreach directory : uefi_directories
  foreach code, variables : {
    'x86_64': {
      'edk2-x86_64-code.fd': 'edk2-i386-vars.fd',
      'OVMF_CODE_4M.fd': 'OVMF_VARS_4M.fd',
    },
    'aarch64': {
      'edk2-aarch64-code.fd': 'edk2-arm-vars.fd',
      'AAVMF_CODE.no-secboot.fd': 'AAVMF_VARS.fd',
      'AAVMF_CODE.fd': 'AAVMF_VARS.fd',
    },
  }[arch]
    if uefi_code == '' and fs.exists(directory / code) and fs.exists(directory / variables)
      uefi_code = directory / code
      uefi_variables_template = directory / variables
    endif
  endforeach
endforeach
if uefi_code == ''
  uefi_missing = 'The UEFI firmware this machine boots under was not found in ' + ' or '.join(uefi_directories) + '.\n' + 'Install it with:  ' + install_command + (
    build_machine.system() == 'darwin' ? 'qemu' : {'x86_64': 'ovmf', 'aarch64': 'qemu-efi-aarch64'}[arch]
  ) + '\n' + 'Or name the directory holding it with -Duefi_firmware=<path>.'
  if machine == 'pc'
    error(uefi_missing)
  endif
  message(uefi_missing)
endif

# The variable store is a copy rather than the installed file, since the firmware writes to it and a
# run may not write into a package manager's prefix.
qemu_firmware_args = uefi_code == '' ? [] : [
  '-drive',
  'if=pflash,unit=0,format=raw,readonly=on,file=' + uefi_code,
  '-drive',
  'if=pflash,unit=1,format=raw,file=Uefi-vars.fd',
]

if machine == 'pc'
  # The test media's store starts with one variable of a vendor the loader passes on, Intel's for
  # Wi-Fi, which the suite's evaluateAcpiObject reads back through the Acpi service.
  uefi_test_variables = custom_target(
    'Uefi-vars-test.fd',
    input: uefi_variables_template,
    output: 'Uefi-vars-test.fd',
    command: [
      find_program('tools/uefivars.py'),
      '@INPUT@',
      '@OUTPUT@',
      '--variable',
      'DesktopTestVariable',
      '92daaf2f-c02b-455b-b2ec-f5a3594f4aea',
      '00112233445566778899aabbccddeeff01',
    ],
  )

  # On a Linux PC the guest runs on the host's processor, under KVM, with everything that processor
  # has: its virtualization too, where the host lets guests use it, so that the suite can run a guest
  # (kernel/guests.md).
  qemu_accelerated = (
    get_option('qemu_hardware_acceleration')
    and build_machine.system() == 'linux'
    and build_machine.cpu_family() == 'x86_64'
    # Not test(1), whose rewrite in Rust, which Ubuntu has, overlooks a user's supplementary groups.
    and run_command(
    libc_python,
      '-c',
      'import os, sys; sys.exit(not os.access("/dev/kvm", os.R_OK | os.W_OK))',
      check: false,
      ).returncode() == 0
  )

  # Emulated elsewhere, as an EPYC, which supplies x86-64-v3 and SVM with nested paging, for the same
  # guest. It has SMEP and SMAP, as the PCs the kernel targets do
  # (kernel/memory/memory.md#user-memory). Disable what TCG lacks; enforce prevents silently running
  # without requested instructions.
  #
  # The two device sets differ in the local APIC's mode, so both of the kernel's paths are run: the
  # virtio set offers x2APIC, which the kernel then uses, as on the Intel laptop, whose firmware
  # starts it in x2APIC mode; the hardware set leaves x2APIC out, as the HP laptop's processor does,
  # and the kernel uses the xAPIC register window.
  #
  # q35 rather than QEMU's default i440FX: i440FX publishes no MCFG, so PCI configuration space is
  # reachable only through the CF8/CFC I/O ports, which a user-space bus driver cannot use. q35
  # memory-maps it, as modern machines do.
  #
  # The machine type differs between the two device sets: an 8042 is built into a PC, so the only
  # way to keep PS/2 devices out of the virtio set is to build the machine without the controller.
  # The entropy device goes with it; a PC has none, and the hardware set omitting it checks that
  # getentropy does not need one (see kernel/random.md).
  qemu_emulated_cpu = 'EPYC-v1,fxsr-opt=off,misalignsse=off,osvw=off,topoext=off,nrip-save=off,xsavec=off'
  qemu_cpu = qemu_accelerated ? 'host' : qemu_emulated_cpu
  qemu_q35 = qemu_accelerated ? 'q35,accel=kvm' : 'q35'
  qemu_virtio_machine_args = [
    '-M',
    qemu_q35 + ',i8042=off',
    '-device',
    'virtio-rng-pci',
    '-cpu',
    qemu_cpu + ',x2apic=on,enforce',
  ]
  qemu_hardware_machine_args = ['-M', qemu_q35, '-cpu', qemu_cpu + ',x2apic=off,enforce']
  # The virtio machine as it is emulated, whatever this build's machine can do: tools/release.py's
  # script chooses the accelerator where it runs.
  qemu_release_machine_args = [
    '-M',
    'q35,i8042=off',
    '-device',
    'virtio-rng-pci',
    '-cpu',
    qemu_emulated_cpu + ',x2apic=on,enforce',
  ]

  qemu_machine_args = qemu_firmware_args + [
    # All kernel output goes to QEMU's debug console at port 0xe9 (see
    # kernel/machine/pc/debugcon.cpp). The 16550 at 0x3f8 is kept rather than removed with -serial
    # none: nothing drives it, but ACPI describes it, and an unclaimed device in the table is worth
    # having.
    '-debugcon',
    'stdio',
    '-smp',
    '4',
    # Eight root ports rather than qemu-xhci's default four. The hotplug test uses port 1, the
    # keyboard and tablet 3 and 4, and a boot stick 5; real controllers have more than four
    # anyway. The driver scans as many as the controller reports.
    '-device',
    'qemu-xhci,id=xhci,msi=off,msix=on,p2=8,p3=8',
    # A second controller, as on the HP laptop, whose camera and fingerprint reader are behind
    # its own two-port USB 2, one-port USB 3 controller. The hotplug test puts its hub on port 2
    # (see tools/run.py), and bindEveryXhci checks that the driver took both.
    '-device',
    'qemu-xhci,id=xhci2,msi=off,msix=on,p2=2,p3=1',
  ]
  qemu_virtio_display_args = [
    '-vga',
    'none',
    '-device',
    'virtio-gpu-pci,xres=@0@,yres=@1@'.format(display_width, display_height),
  ]
  # OVMF initializes standard VGA through GOP. The OS only uses the inherited framebuffer, as it
  # does with a physical UEFI graphics adapter.
  qemu_hardware_display_args = [
    '-vga',
    'none',
    '-device',
    'VGA,vgamem_mb=32,xres=@0@,yres=@1@'.format(display_width, display_height),
  ]

  # The three images, on the virtio device set's bus.
  #
  # The boot disk holds the EFI system partition the firmware runs the loader from; bootindex
  # selects it over the other drives, none of which the firmware can start. The system install and
  # the writable volume are separate drives rather than partitions, so a build copies each only
  # once.
  #
  # The writable volume's drive passes the guest's discards on to the image (discard=unmap), so the
  # blocks the guest discards stop taking space in the host's file system.
  qemu_virtio_storage_args = [
    '-drive',
    'if=none,format=raw,id=boot0,file=Boot.disk',
    '-device',
    'virtio-blk-pci,drive=boot0,bootindex=0',
    '-drive',
    'if=none,format=raw,id=desktop0,file=Desktop.img',
    '-device',
    'virtio-blk-pci,drive=desktop0',
    '-drive',
    'if=none,format=raw,id=data0,discard=unmap,file=Data.img',
    '-device',
    'virtio-blk-pci,drive=data0',
  ]

  # The same three as a machine with real disks has: the boot and data disks on SATA, and the system
  # volume on NVMe, which is where a laptop keeps it. q35 includes an ICH9 AHCI controller at 00:1f.2
  # whose six ports are `ide.0` onward, so unlike the virt board below no AHCI controller is added;
  # the drives attach to the built-in one, and the firmware boots the first through its own AHCI
  # driver.
  qemu_hardware_storage_args = [
    '-drive',
    'if=none,format=raw,id=boot0,file=Boot.disk',
    '-device',
    'ide-hd,drive=boot0,bus=ide.0,bootindex=0',
    '-drive',
    'if=none,format=raw,id=desktop0,file=Desktop.img',
    '-device',
    'nvme,drive=desktop0,serial=desktop0',
    '-drive',
    'if=none,format=raw,id=data0,discard=unmap,file=Data.img',
    '-device',
    'ide-hd,drive=data0,bus=ide.2',
  ]

  # Everything on one USB stick, as a physical machine is given: firmware boots the EFI system
  # partition from it, and Xhci and UsbStorage then reach the same device for the volumes. Port 5,
  # since the hotplug test uses 1 and 2, and 3 and 4 carry the keyboard and tablet. A block node
  # rather than a -drive, for the reason tools/run.py's --usb path gives: a node persists whether or
  # not anything holds it.
  qemu_usb_storage_args = [
    '-blockdev',
    'driver=file,node-name=stickfile,filename=Desktop.usb',
    '-blockdev',
    'driver=raw,node-name=stick,file=stickfile',
    '-device',
    'usb-storage,id=stick,bus=xhci.0,port=5,drive=stick,bootindex=0',
  ]

  # A virtual machine's two disks (see System.disk and User.disk below): the system disk, which the
  # firmware boots, and the user disk. Both pass discards on, as the data volume's drive does.
  qemu_disk_storage_args = [
    '-drive',
    'if=none,format=raw,id=disk0,discard=unmap,file=System.disk',
    '-device',
    'virtio-blk-pci,drive=disk0,bootindex=0',
    '-drive',
    'if=none,format=raw,id=disk1,discard=unmap,file=User.disk',
    '-device',
    'virtio-blk-pci,drive=disk1',
  ]

  # The RAM disk boot disk alone: the volumes are in memory, so no other drive is attached.
  qemu_ram_disk_storage_args = [
    '-drive',
    'if=none,format=raw,id=boot0,file=RamDisk.disk',
    '-device',
    'virtio-blk-pci,drive=boot0,bootindex=0',
  ]

  # A network boot and no drives: the firmware fetches the loader from QEMU's own DHCP and TFTP
  # server, and the loader fetches the rest from there. QEMU serves a directory of its own, which
  # tools/run.py fills from Netboot with the run's command line, so a run never changes what
  # tools/netboot.py is serving to a physical PC from Netboot.
  qemu_network_storage_args = [
    '-netdev',
    'user,id=net0,tftp=Netboot-QEMU,bootfile=' + efi_loader_name,
    '-device',
    'virtio-net-pci,netdev=net0,bootindex=0',
  ]

  # A network on QEMU's user-mode stack, which answers at 10.0.2.2 and needs nothing from the host.
  # See services/network.md. The hardware set has an e1000e, which no driver takes: QEMU emulates no
  # part like the laptop's Realtek, and a function with no driver is what PciBus powers down (see
  # drivers/README.md).
  qemu_virtio_network_args = ['-netdev', 'user,id=net0', '-device', 'virtio-net-pci,netdev=net0']
  qemu_hardware_network_args = ['-nic', 'user,model=e1000e']

  # A tablet rather than a mouse, so the pointer reports position rather than movement. In a virtual
  # machine this keeps the host and guest cursors aligned without a pointer grab, and lets a test
  # drive the pointer over VNC, whose PointerEvent carries an absolute position, and check where it
  # ended up.
  qemu_virtio_input_args = [
    '-device',
    'virtio-keyboard-pci',
    '-device',
    'virtio-tablet-pci',
  ]
else
  # HVF on Apple silicon runs guest instructions directly. Use the host CPU and GICv2m because the
  # hardware vGIC does not provide ITS.
  qemu_accelerated = (
    get_option('qemu_hardware_acceleration')
    and build_machine.system() == 'darwin'
    and build_machine.cpu_family() == 'aarch64'
  )

  # gic-version is pinned, since the virt board's default has changed between QEMU releases, and the
  # kernel programs a GICv3 CPU interface through system registers. Those registers are also why v3
  # is preferred: ICC_PMR_EL1 is an 8-bit priority mask that the Irql abstraction maps onto
  # directly, and as system registers rather than MMIO they are usable before any memory is mapped.
  #
  # Four processors, which the kernel starts itself: the virt board keeps them powered off until a
  # PSCI CPU_ON, and the devicetree says where they are and how to start them.
  #
  # EL2, where the kernel's part that runs guests is (kernel/guests.md#aarch64). TCG always has it.
  # HVF has it from the M3 on, with macOS 15; elsewhere the kernel starts at EL1 and runs none.
  #
  # The same machine for both device sets. The virt board has no I/O space and no 8042 to differ
  # over; this pair exists so both architectures build their command lines the same way.
  qemu_el2 = not qemu_accelerated
  if qemu_accelerated
    chip = run_command('sysctl', '-n', 'machdep.cpu.brand_string', check: false).stdout().strip()
    macos = run_command('sw_vers', '-productVersion', check: false).stdout().strip()
    generation = chip.startswith('Apple M') ? chip.substring(7).split(' ')[0] : ''
    release = macos.split('.')[0]
    if (
      generation != ''
      and generation.strip('0123456789') == ''
      and release != ''
      and release.strip('0123456789') == ''
    )
      qemu_el2 = generation.to_int() >= 3 and release.to_int() >= 15
    endif
  endif
  qemu_virtio_machine_args = [
    '-M',
    (qemu_accelerated ? 'virt,gic-version=3,msi=gicv2m,accel=hvf' : 'virt,gic-version=3') + (
      qemu_el2 ? ',virtualization=on' : ''
    ),
  ]
  qemu_virtio_machine_args += ['-cpu', qemu_accelerated ? 'host' : 'cortex-a72']
  qemu_hardware_machine_args = qemu_virtio_machine_args
  # The machine for tools/release.py's script, which chooses the accelerator, the processor and EL2
  # where it runs.
  qemu_release_machine_args = ['-M', 'virt,gic-version=3,msi=gicv2m', '-cpu', 'max']

  qemu_machine_args = [
    '-smp',
    '4',
    # Modern virtio, which drivers/virtio implements. QEMU's virtio-mmio defaults to force-legacy,
    # and the legacy transport has a different register interface: one page-frame-number register
    # instead of three addresses, a guest page size to write, and a queue whose three rings must be
    # contiguous. There is no reason to support both on a machine we configure, and the transport
    # rejects versions it does not implement.
    '-global',
    'virtio-mmio.force-legacy=false',
    # A device on one of the 32 transports. Entropy, since it is the simplest virtio device: one
    # queue, no configuration space worth reading, and requests that are one buffer the device
    # fills.
    '-device',
    'virtio-rng-device',
    # Eight root ports, as on the PC; see there. The hardware set's mouse is on port 6.
    '-device',
    'qemu-xhci,id=xhci,msi=off,msix=on,p2=8,p3=8',
    # A second controller, as on the PC; see there.
    '-device',
    'qemu-xhci,id=xhci2,msi=off,msix=on,p2=2,p3=1',
    # The display: the PC's virtio-gpu-pci, on this board's transport. Terminal draws through the
    # Compositor, which presents through the display driver.
    '-device',
    'virtio-gpu-device,xres=@0@,yres=@1@'.format(display_width, display_height),
    # The PL011 is both this board's console and its debug port, so unlike the PC there is one
    # stream, and it is serial.
    '-serial',
    'stdio',
  ]

  qemu_virtio_display_args = []
  qemu_hardware_display_args = []

  # The kernel, and the boot archive as a ramdisk. QEMU records the archive's location in /chosen,
  # which the kernel reads (see devicetreeInitrd). With firmware, the EFI loader reads the same bytes
  # from the boot volume instead.
  qemu_archive_args = ['-kernel', 'Kernel.img', '-initrd', 'Boot.img']

  # The archive with the volumes behind it as RAM disks, and no drive.
  qemu_ram_disk_storage_args = ['-kernel', 'Kernel.img', '-initrd', 'RamDisk.img']

  # The three images, on this board's transport. bootindex is for the firmware, where there is any.
  # Without it the board reads nothing from the boot disk, which is attached anyway, since it is
  # mounted like any other volume once the system is up.
  qemu_virtio_drive_args = [
    '-drive',
    'if=none,format=raw,id=boot0,file=Boot.disk',
    '-device',
    'virtio-blk-device,drive=boot0,bootindex=0',
    '-drive',
    'if=none,format=raw,id=desktop0,file=Desktop.img',
    '-device',
    'virtio-blk-device,drive=desktop0',
    '-drive',
    'if=none,format=raw,id=data0,discard=unmap,file=Data.img',
    '-device',
    'virtio-blk-device,drive=data0',
  ]
  qemu_virtio_storage_args = qemu_archive_args + qemu_virtio_drive_args

  # A network boot, as on the PC; see there.
  qemu_network_storage_args = [
    '-netdev',
    'user,id=net0,tftp=Netboot-QEMU,bootfile=' + efi_loader_name,
    '-device',
    'virtio-net-device,netdev=net0,bootindex=0',
  ]

  # The board with firmware, which describes it with ACPI tables unless told not to. The kernel reads
  # a devicetree, as a Mac's firmware has.
  qemu_firmware_machine_args = qemu_firmware_args + ['-M', 'acpi=off']

  # The same three as the PC: boot and data on SATA, the system volume on NVMe. This board has no
  # storage controller, so unlike q35 an AHCI controller is added: the same ICH9 part, on this
  # machine's PCIe bus. Its MSI capability is what makes it usable here, since messages are the only
  # interrupts a PCI function on this board can raise; pin routing would need tables neither
  # firmware description provides. The NVMe controller signals with MSI-X for the same reason. It
  # sits behind a PCIe root port, which this board's firmware neither numbers nor opens, so booting
  # depends on PciBus numbering the bus behind a bridge and opening the bridge's window onto the
  # registers it assigns, as the laptop's Wi-Fi card does (see drivers/README.md).
  qemu_hardware_storage_args = qemu_archive_args + [
    '-device',
    'pcie-root-port,id=port0,chassis=1',
    '-device',
    'ich9-ahci,id=ahci',
    '-drive',
    'if=none,format=raw,id=boot0,file=Boot.disk',
    '-device',
    'ide-hd,drive=boot0,bus=ahci.0',
    '-drive',
    'if=none,format=raw,id=desktop0,file=Desktop.img',
    '-device',
    'nvme,drive=desktop0,serial=desktop0,bus=port0',
    '-drive',
    'if=none,format=raw,id=data0,discard=unmap,file=Data.img',
    '-device',
    'ide-hd,drive=data0,bus=ahci.2',
  ]

  # The two disks, as on the PC; QEMU still passes the kernel and archive.
  qemu_disk_storage_args = qemu_archive_args + [
    '-drive',
    'if=none,format=raw,id=disk0,discard=unmap,file=System.disk',
    '-device',
    'virtio-blk-device,drive=disk0',
    '-drive',
    'if=none,format=raw,id=disk1,discard=unmap,file=User.disk',
    '-device',
    'virtio-blk-device,drive=disk1',
  ]

  # The PC's two networks, the virtio one on this board's transport.
  qemu_virtio_network_args = ['-netdev', 'user,id=net0', '-device', 'virtio-net-device,netdev=net0']
  qemu_hardware_network_args = ['-nic', 'user,model=e1000e']

  # The same pair as the PC, on this board's transport, and absolute for the same reason.
  qemu_virtio_input_args = [
    '-device',
    'virtio-keyboard-device',
    '-device',
    'virtio-tablet-device',
  ]
endif

qemu = find_program(qemu_binary, dirs: extra_bin_dirs, required: false)

if qemu.found()
  # Enable a resizable Cocoa window on macOS. Place this before qemu_extra_args so callers,
  # including headless tools/run.py, can override the display.
  qemu_display_arguments = (
    build_machine.system() == 'darwin' ? ['-display', 'cocoa,zoom-to-fit=off'] : []
  )

  # Input for the hardware device set. Its storage is qemu_hardware_storage_args above, which puts
  # the same three images on SATA and NVMe.
  #
  # The PC also uses a firmware framebuffer display in this set. Everything not listed in the two
  # device sets is identical, so a run in this set tests only the drivers that differ. Devices are
  # added as their drivers arrive; the set does not claim to model a real machine.
  if machine == 'pc'
    # The PS/2 keyboard and mouse q35 already has: an i8042 is built into the machine, so this set
    # adds nothing and only omits the virtio pair. It matches a laptop's built-in keyboard and
    # touchpad, and is the one input path a PC has before any bus is enumerated.
    #
    # The mouse is relative where the virtio set's tablet is absolute, which this set also covers: a
    # device reporting movement rather than position. For that reason nothing drives it over VNC;
    # see the pointer tests in apps/testsuite.
    qemu_hardware_input_args = []
  else
    # The virt board has no I/O space and no 8042. A USB keyboard, tablet and mouse on its xHCI take
    # their place, which is what exercises drivers/usbhid and the HID class drivers, since QEMU's
    # virtio input devices are the board's only other input. The mouse covers relative motion, as
    # the PC's PS/2 mouse does. Ports 3, 4 and 6, since 1 and 2 are for storage devices plugged in
    # by the headless hotplug test and by hand (see tools/run.py), and 5 for a boot stick.
    qemu_hardware_input_args = [
      '-device',
      'usb-kbd,bus=xhci.0,port=3',
      '-device',
      'usb-tablet,bus=xhci.0,port=4',
      '-device',
      'usb-mouse,bus=xhci.0,port=6',
    ]
  endif

  qemu_tail_arguments = [
    '-m',
    get_option('qemu_memory'),
    '-no-reboot',
    '-no-shutdown',
  ] + qemu_display_arguments + get_option('qemu_extra_args')

  qemu_common_arguments = (
    qemu_virtio_machine_args + qemu_machine_args + qemu_virtio_display_args + qemu_virtio_storage_args + qemu_virtio_network_args + qemu_virtio_input_args + qemu_tail_arguments
  )
  qemu_hardware_arguments = (
    qemu_hardware_machine_args + qemu_machine_args + qemu_hardware_display_args + qemu_hardware_storage_args + qemu_hardware_network_args + qemu_hardware_input_args + qemu_tail_arguments
  )
  # Files rather than run targets, since a run_target can only be run: nothing can read its
  # arguments, so a script wanting this machine with one change (no window, a gdb stub) would have
  # to assemble it again. tools/run.py reads these instead and runs them from the mode's directory.
  qemu_commands = [
    custom_target(
      'qemu-command.txt',
      output: 'qemu-command.txt',
      command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + qemu_common_arguments,
      build_by_default: true,
    ),
    custom_target(
      'qemu-command-hardware.txt',
      output: 'qemu-command-hardware.txt',
      command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + qemu_hardware_arguments,
      build_by_default: true,
    ),
    # The virtio device set with the two disks a virtual machine is given. See tools/run.py's
    # --disk.
    custom_target(
      'qemu-command-disk.txt',
      output: 'qemu-command-disk.txt',
      command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + (
        qemu_virtio_machine_args + qemu_machine_args + qemu_virtio_display_args + qemu_disk_storage_args + qemu_virtio_network_args + qemu_virtio_input_args + qemu_tail_arguments
      ),
      build_by_default: true,
    ),
    # The virtio device set booting RAM disks instead of attaching the volumes. See tools/run.py's
    # --ram-disk.
    custom_target(
      'qemu-command-ramdisk.txt',
      output: 'qemu-command-ramdisk.txt',
      command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + (
        qemu_virtio_machine_args + qemu_machine_args + qemu_virtio_display_args + qemu_ram_disk_storage_args + qemu_virtio_network_args + qemu_virtio_input_args + qemu_tail_arguments
      ),
      build_by_default: true,
    ),
  ]

  # The two-disk machine as a release's scripts start it (tools/release.py), which is the same from
  # every build machine. Not staged with the media: nothing boots this build with it.
  custom_target(
    'qemu-command-release.txt',
    output: 'qemu-command-release.txt',
    command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + (
      qemu_release_machine_args + qemu_machine_args + qemu_virtio_display_args + qemu_disk_storage_args + qemu_virtio_network_args + qemu_virtio_input_args + qemu_tail_arguments
    ),
    build_by_default: true,
  )

  # The hardware device set with one USB stick instead of three drives.
  if machine == 'pc'
    qemu_commands += custom_target(
      'qemu-command-usb.txt',
      output: 'qemu-command-usb.txt',
      command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + (
        qemu_hardware_machine_args + qemu_machine_args + qemu_hardware_display_args + qemu_usb_storage_args + qemu_hardware_network_args + qemu_hardware_input_args + qemu_tail_arguments
      ),
      build_by_default: true,
    )
  elif uefi_code != ''
    # The virt board booting its disk through firmware. See tools/run.py's --firmware.
    qemu_commands += custom_target(
      'qemu-command-firmware.txt',
      output: 'qemu-command-firmware.txt',
      command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + (
        qemu_virtio_machine_args + qemu_firmware_machine_args + qemu_machine_args + qemu_virtio_display_args + qemu_virtio_drive_args + qemu_virtio_network_args + qemu_virtio_input_args + qemu_tail_arguments
      ),
      build_by_default: true,
    )
  endif

  # The virtio device set booting over the network. See tools/run.py's --network.
  if uefi_code != ''
    qemu_commands += custom_target(
      'qemu-command-network.txt',
      output: 'qemu-command-network.txt',
      command: [write_qemu_command_tool, '@OUTPUT@', qemu.full_path()] + (
        qemu_virtio_machine_args + (machine == 'pc' ? [] : qemu_firmware_machine_args) + qemu_machine_args + qemu_virtio_display_args + qemu_network_storage_args + qemu_virtio_input_args + qemu_tail_arguments
      ),
      build_by_default: true,
    )
  endif
else
  qemu_commands = []
  warning(qemu_binary + ' not found: tools/run.py cannot boot this build.')
endif

#############################################################
# Each mode's media
#
# Built here from the programs and libraries above, which both modes share, and
# staged in out/<arch>/<mode> by tools/stage.py, under the names tools/run.py and
# the QEMU arguments above use. Each mode's targets:
#
#   <mode>-system    the boot disk and the system and data volumes, which a plain
#                    `ninja` builds for both modes
#   <mode>-usb       Desktop.usb, the PC's single boot stick
#   <mode>-ramdisk   RamDisk.disk, the PC's boot disk carrying both volumes, or RamDisk.img, the ARM
#                    boards' ramdisk carrying them
#   <mode>-netboot   Netboot/, what a network boot serves
#
# The build names its own copies with the mode in front, since both modes'
# share this directory.
#############################################################

foreach mode : build_modes
  testing = mode == 'test'
  mode_out = out_root / mode

  mode_manifests = package_manifests + (testing ? test_package_manifests : [])

  # This mode's build of each program.
  mode_program_bins = {}
  foreach name, target : program_bin_map
    mode_program_bins += {name: target}
  endforeach
  if testing
    foreach name, target : test_program_bin_map
      mode_program_bins += {name: target}
    endforeach
  endif

  mode_program_command = []
  mode_program_inputs = []
  foreach path, name : desktop_programs + (testing ? test_desktop_programs : {})
    mode_program_command += ['--executable', path, mode_program_bins[name]]
    mode_program_inputs += mode_program_bins[name]
  endforeach

  mode_boot_command = []
  mode_boot_inputs = []
  foreach name : boot_service_programs
    mode_boot_command += ['--entry', '/Desktop/Services/' + name, mode_program_bins[name]]
    mode_boot_inputs += mode_program_bins[name]
  endforeach

  # Likewise for the libraries: where a library has a test build, the test media take it.
  mode_libraries = system_libraries + (testing ? test_library_builds : {})
  foreach name, file : mode_libraries
    mode_program_command += ['--entry', '/Libraries/' + name, file]
    mode_program_inputs += file
  endforeach
  foreach name, file : boot_libraries
    build_of_library = testing and test_library_builds.has_key(name) ? test_library_builds[name] : file
    mode_boot_command += ['--entry', '/Desktop/Libraries/' + name, build_of_library]
    mode_boot_inputs += build_of_library
  endforeach

  # Every manifest through the parser the Loader, Device Manager and Vfs read them with, as one
  # catalog per image, and the programs in /Desktop/Tools, which may not describe an application;
  # see services/loader/manifest_check.cpp. Both images depend on it.
  manifests_checked = custom_target(
    mode + '-manifests.checked',
    output: mode + '-manifests.checked',
    input: mode_manifests + boot_service_manifests + [types_registry],
    command: [manifest_check, '--stamp', '@OUTPUT@', '--types', types_registry, '--installed'] + mode_manifests + [
      '--boot',
    ] + boot_service_manifests + ['--tools'] + tool_programs + (testing ? test_tool_programs : []),
  )

  # The mode's settings schemas and trust store, and the test media's additions. The seal's digest
  # is a second output, which the boot archive carries so the namespace can tell this build's system
  # volume from another build's with the same UUID. See services/storage.md.
  mode_desktop_command = desktop_command + mode_program_command + [
    '--entry',
    '/Settings/System/Boot.schema.json',
    boot_configurations[mode],
    '--entry',
    '/Settings/System/Log.schema.json',
    log_schema,
    '--entry',
    '/Data/ssl/cert.pem',
    openssl_trust_stores[mode],
  ] + (testing ? test_desktop_command : []) + ['--seal-output', '@OUTPUT1@']
  mode_desktop_inputs = desktop_inputs + mode_program_inputs + [
    boot_configurations[mode],
    log_schema,
    openssl_trust_stores[mode],
  ] + (testing ? test_desktop_inputs : [])

  desktop_image_outputs = custom_target(
    mode + '-Desktop.img',
    output: [mode + '-Desktop.img', mode + '-Desktop.seal'],
    depend_files: mkdisk_source,
    depends: manifests_checked,
    input: mode_desktop_inputs,
    command: mode_desktop_command,
    build_by_default: true,
  )
  desktop_image = desktop_image_outputs[0]
  desktop_seal = desktop_image_outputs[1]

  boot_archive = custom_target(
    mode + '-Boot.img',
    output: mode + '-Boot.img',
    input: mode_boot_inputs + boot_service_manifests + [
      boot_configurations[mode],
      log_schema,
      desktop_seal,
    ],
    command: boot_archive_command + mode_boot_command + [
      '--entry',
      '/Desktop/Settings/System/Boot.schema.json',
      boot_configurations[mode],
      '--entry',
      '/Desktop/Settings/System/Log.schema.json',
      log_schema,
      '--entry',
      '/Desktop/System/System.seal',
      desktop_seal,
    ],
    build_by_default: true,
  )

  kernel_image = kernel_images[mode]

  # The kernel as the loader reads it: the PC's is the ELF image, and ARM's is wrapped in the boot
  # header the flat image protocol requires. See the script for why it is wrapped rather than built
  # in this format.
  boot_kernel = kernel_image
  if machine != 'pc'
    boot_kernel = custom_target(
      mode + '-Kernel.img',
      output: mode + '-Kernel.img',
      input: kernel_image,
      build_by_default: true,
      command: [
        mkarm64image_tool,
        '--kernel',
        '@INPUT@',
        '--output',
        '@OUTPUT@',
      ],
    )
  endif

  # What an EFI system partition holds to start this build. Firmware looks for the loader at the
  # removable-media path of a partition of that type, and the loader reads the other two files beside
  # itself. The command line is not included: tools/run.py writes /EFI/BOOT/CommandLine.txt into the
  # partition on every run, and the loader treats its absence as an empty command line.
  boot_files = [efi_loader, boot_kernel, boot_archive]
  boot_file_entries = [
    '--entry',
    '/EFI/BOOT/' + efi_loader_name,
    '@INPUT0@',
    '--entry',
    '/EFI/BOOT/Kernel',
    '@INPUT1@',
    '--entry',
    '/EFI/BOOT/Boot.img',
    '@INPUT2@',
  ]

  # Boot.disk rather than Boot.img, which is the boot archive inside it.
  boot_disk = custom_target(
    mode + '-Boot.disk',
    output: mode + '-Boot.disk',
    input: boot_files,
    command: boot_disk_command + boot_file_entries,
    depend_files: mkdisk_source,
    build_by_default: true,
  )

  data_image = custom_target(
    mode + '-Data.img',
    output: mode + '-Data.img',
    depend_files: mkdisk_source,
    input: [zsh_default_zshrc] + (testing ? test_data_inputs : []),
    command: data_command + (testing ? test_data_command : []),
    build_by_default: true,
  )

  # What every run of the mode uses, staged on every build so that a copy a run changed, or one
  # removed by hand, is put back. The virt board is given its kernel and boot archive directly. The
  # PC's firmware variable store starts as the firmware's empty one, plus the test media's fixture
  # variable. The machines' QEMU arguments go with the media, so that tools/run.py --no-build can
  # boot a copy of the mode's directory alone.
  system_products = {'Boot.disk': boot_disk, 'Desktop.img': desktop_image}
  if machine != 'pc'
    system_products += {'Kernel.img': boot_kernel, 'Boot.img': boot_archive}
  endif
  foreach command : qemu_commands
    system_products += {command.full_path().split('/')[-1]: command}
  endforeach
  system_volumes = {'Data.img': data_image, 'UsbTest.img': usb_test_image}
  system_inputs = []
  system_command = [
    stage_tool,
    '--directory',
    mode_out,
    '--state',
    meson.current_build_dir() / mode + '-system.json',
    '--stamp',
    '@OUTPUT@',
  ]
  foreach name, file : system_products
    system_command += ['--product', name + '=' + file.full_path()]
    system_inputs += file
  endforeach
  foreach name, file : system_volumes
    system_command += ['--volume', name + '=' + file.full_path()]
    system_inputs += file
  endforeach
  if machine == 'pc' and mode == 'test'
    system_command += ['--volume', 'Uefi-vars.fd=' + uefi_test_variables.full_path()]
    system_inputs += uefi_test_variables
  elif uefi_code != ''
    system_command += ['--volume', 'Uefi-vars.fd=' + uefi_variables_template]
  endif
  alias_target(
    mode + '-system',
    custom_target(
      mode + '-system.stamp',
      output: mode + '-system.stamp',
      input: system_inputs,
      command: system_command,
      build_always_stale: true,
      build_by_default: true,
    ),
    rpc_schemas_description,
  )

  # One disk with everything the machine needs: the EFI system partition it boots, and the two
  # volumes it mounts afterward. A physical PC is given one stick, and the drivers that reach it
  # after boot (Xhci and UsbStorage) are in the boot archive, so --usb-image exercises the path a
  # real machine takes. tools/deploy.py writes it to a stick. The data volume's partition takes
  # the rest of a larger stick at its first boot (services/storage.md#a-first-boot).
  usb_image = custom_target(
    mode + '-Desktop.usb',
    output: [mode + '-Desktop.usb', mode + '-Desktop.usb.map.json'],
    input: boot_files + [desktop_image, data_image],
    depend_files: mkimage_sources + mkdisk_source,
    command: [
      mkdiskimage_tool,
      '--output',
      '@OUTPUT0@',
      '--map',
      '@OUTPUT1@',
    ] + boot_file_entries + [
      '--volume',
      '@INPUT3@',
      '--volume',
      '@INPUT4@',
      '--first-boot',
    ],
    build_by_default: false,
  )

  # A virtual machine's system disk: the EFI system partition its firmware boots, as on the stick,
  # then the system volume's slot.
  system_disk = custom_target(
    mode + '-System.disk',
    output: [mode + '-System.disk', mode + '-System.disk.map.json'],
    input: boot_files + [desktop_image],
    depend_files: mkimage_sources + mkdisk_source,
    command: [
      mkdiskimage_tool,
      '--output',
      '@OUTPUT0@',
      '--map',
      '@OUTPUT1@',
    ] + boot_file_entries + [
      '--volume',
      '@INPUT3@',
    ],
    build_by_default: false,
  )

  alias_target(
    mode + '-usb',
    custom_target(
      mode + '-usb.stamp',
      output: mode + '-usb.stamp',
      input: usb_image,
      command: [
        stage_tool,
        '--directory',
        mode_out,
        '--state',
        meson.current_build_dir() / mode + '-usb.json',
        '--stamp',
        '@OUTPUT@',
        '--product',
        'Desktop.usb=@INPUT0@',
        '--product',
        'Desktop.usb.map.json=@INPUT1@',
      ],
      build_always_stale: true,
      build_by_default: false,
    ),
  )

  # The system and data volumes as RAM disks: each image with its trailing zeros removed, which
  # the EFI loader places in memory whole. See kernel/boot.md.
  ram_disk_files = []
  foreach name, image : {'Desktop': desktop_image, 'Data': data_image}
    ram_disk_files += custom_target(
      mode + '-' + name + '.ramdisk',
      output: mode + '-' + name + '.ramdisk',
      input: image,
      command: [mkramdisk_tool, '--output', '@OUTPUT@', '@INPUT@'],
      build_by_default: false,
    )
  endforeach

  # The boot partition a network boot came from, as a third RAM disk: the files the loader
  # fetched, so the running system can see them and tools install them. A master boot record
  # rather than Boot.disk's GPT, whose backup table at the end of the disk would keep the trailing
  # zeros from being trimmed. See kernel/boot.md.
  boot_partition_image = custom_target(
    mode + '-BootPartition.img',
    output: mode + '-BootPartition.img',
    input: boot_files,
    depend_files: mkdisk_source,
    command: [
      mkfatimage_tool,
      '--output',
      '@OUTPUT@',
      '--size',
      '50331648',
      '--label',
      'BOOT',
      '--serial',
      boot_volume_serial,
      '--esp',
    ] + boot_file_entries,
    build_by_default: false,
  )

  boot_partition_ram_disk = custom_target(
    mode + '-Boot.ramdisk',
    output: mode + '-Boot.ramdisk',
    input: boot_partition_image,
    command: [mkramdisk_tool, '--output', '@OUTPUT@', '@INPUT@'],
    build_by_default: false,
  )

  if machine == 'pc'
    # A boot disk carrying both volumes as RAM disks, and nothing else to mount them from, so a run
    # from it reaches its volumes through drivers/ramdisk alone. Large enough for both beside what
    # Boot.disk holds, with room for the system volume to grow and for the command line file
    # tools/run.py writes into the partition on every run. tools/run.py --ram-disk builds it.
    ram_disk_boot_disk = custom_target(
      mode + '-RamDisk.disk',
      output: mode + '-RamDisk.disk',
      input: boot_files + ram_disk_files,
      depend_files: mkdisk_source,
      command: [
        mkfatimage_tool,
        '--output',
        '@OUTPUT@',
        '--size',
        '536870912',
        '--label',
        'BOOT',
        '--serial',
        boot_volume_serial,
        '--scheme',
        'gpt',
        '--esp',
      ] + boot_file_entries + [
        '--entry',
        '/EFI/BOOT/RamDisk0.img',
        '@INPUT3@',
        '--entry',
        '/EFI/BOOT/RamDisk1.img',
        '@INPUT4@',
      ],
      build_by_default: false,
    )

    alias_target(
      mode + '-ramdisk',
      custom_target(
        mode + '-ramdisk.stamp',
        output: mode + '-ramdisk.stamp',
        input: ram_disk_boot_disk,
        command: [
          stage_tool,
          '--directory',
          mode_out,
          '--state',
          meson.current_build_dir() / mode + '-ramdisk.json',
          '--stamp',
          '@OUTPUT@',
          '--product',
          'RamDisk.disk=@INPUT@',
        ],
        build_always_stale: true,
        build_by_default: false,
      ),
    )
  else
    # The boot archive with the system and data volumes behind it, which the kernel keeps in memory as
    # disks. See kernel/boot.md#ram-disks.
    ram_disk_archive = custom_target(
      mode + '-RamDisk.img',
      output: mode + '-RamDisk.img',
      input: [boot_archive, desktop_image, data_image],
      command: [mkinitrd_tool, '--output', '@OUTPUT@', '@INPUT@'],
      build_by_default: false,
    )

    alias_target(
      mode + '-ramdisk',
      custom_target(
        mode + '-ramdisk.stamp',
        output: mode + '-ramdisk.stamp',
        input: ram_disk_archive,
        command: [
          stage_tool,
          '--directory',
          mode_out,
          '--state',
          meson.current_build_dir() / mode + '-ramdisk.json',
          '--stamp',
          '@OUTPUT@',
          '--product',
          'RamDisk.img=@INPUT@',
        ],
        build_always_stale: true,
        build_by_default: false,
      ),
    )
  endif

  # What a network boot serves: the loader, and everything it reads, by the leaf names it asks a
  # TFTP server for, and Install.txt, the manifest sysinstall --from reads. tools/netboot.py
  # serves the directory to a physical PC, tools/run.py --network to QEMU's own TFTP server, and
  # tools/publish.py over HTTP. Written straight into the mode's directory under out/, where a
  # server already serving it sees each file replaced whole; the stamp stands for the directory,
  # which a target cannot name as its output.
  alias_target(
    mode + '-netboot',
    custom_target(
      mode + '-Netboot.stamp',
      output: mode + '-Netboot.stamp',
      input: boot_files + ram_disk_files + [boot_partition_ram_disk, desktop_seal],
      command: [
        netboot_tool,
        'stage',
        '--directory',
        mode_out / 'Netboot',
        '--stamp',
        '@OUTPUT@',
        '--seal',
        '@INPUT6@',
        efi_loader_name + '=@INPUT0@',
        'Kernel=@INPUT1@',
        'Boot.img=@INPUT2@',
        'RamDisk0.img=@INPUT3@',
        'RamDisk1.img=@INPUT4@',
        'RamDisk2.img=@INPUT5@',
      ],
      build_always_stale: true,
      build_by_default: false,
    ),
  )

  # A virtual machine's user disk, beside its system disk: the data volume alone, on a GPT disk of
  # its own, whose partition takes the rest of a larger disk at its first boot
  # (services/storage.md#a-first-boot). Its serial, USER, gives it a GUID other than the system
  # disk's.
  user_disk = custom_target(
    mode + '-User.disk',
    output: [mode + '-User.disk', mode + '-User.disk.map.json'],
    input: data_image,
    depend_files: mkimage_sources + mkdisk_source,
    command: [
      mkdiskimage_tool,
      '--output',
      '@OUTPUT0@',
      '--map',
      '@OUTPUT1@',
      '--no-esp',
      '--disk-serial',
      '55534552',
      '--volume',
      '@INPUT@',
      '--first-boot',
    ],
    build_by_default: false,
  )

  # The two disks a virtual machine is given, which the release packages and tools/run.py --disk
  # boots. The system disk is staged as a product, so a change to the system replaces it, as a
  # release replaces a virtual machine's. The user disk is staged as a volume, since the machine
  # writes to it, so it is made again only when the build makes a new one, which only a change to
  # the data volume's own inputs does, and a new system keeps /User.
  alias_target(
    mode + '-disk',
    custom_target(
      mode + '-disk.stamp',
      output: mode + '-disk.stamp',
      input: [system_disk[0], user_disk[0]],
      command: [
        stage_tool,
        '--directory',
        mode_out,
        '--state',
        meson.current_build_dir() / mode + '-disk.json',
        '--stamp',
        '@OUTPUT@',
        '--product',
        'System.disk=@INPUT0@',
        '--volume',
        'User.disk=@INPUT1@',
      ],
      build_always_stale: true,
      build_by_default: false,
    ),
  )
endforeach
