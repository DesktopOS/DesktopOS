#############################################################
#   x86-64 architecture support
#
#   Everything here is specific to the instruction set: the mode transitions
#   and descriptor tables, the interrupt and exception plumbing, the page table
#   format, and the context switch. Nothing that is specific to a particular
#   board or its firmware belongs here -- that goes under kernel/machine/.
#############################################################

kernel_cpp_sources += files(
  'apic.cpp',
  'boot_tables.cpp',
  'context.cpp',
  'descriptor.cpp',
  'energy.cpp',
  'exception.cpp',
  'guest.cpp',
  'idle.cpp',
  'init.cpp',
  'interrupt.cpp',
  'machine_check.cpp',
  'package.cpp',
  'paging.cpp',
  'performance.cpp',
  'processor.cpp',
  'pte.cpp',
  'sleep.cpp',
  'svm.cpp',
  'syscall.cpp',
  'time.cpp',
  'vmx.cpp',
)

# boot.S is where the EFI loader enters, already in long mode; see kernel/boot.md.
# kernel.S, startup.S, svm.S and vmx.S are not here: they read the generated offsets and are
# assembled from the copies produced below.
kernel_asm_sources += files(
  'boot.S',
  'debug.S',
  'port.S',
  'sleep.S',
)

# Generate structure offsets from compiled asmoffsets.cpp markers. The depfile
# tracks layout headers. Substitute offsets into assembly so layout changes
# create normal rebuild dependencies, not only order-only header edges. Once per
# build mode, since DBG adds fields to structures the assembly reaches into
# (kernel/include/kernel/process.h).

kernel_offset_asm_sources = {}
foreach mode : build_modes
  generated = []
  asmoffsets = custom_target(
    mode + '-asmoffsets.h',
    output: mode + '-asmoffsets.h',
    input: 'asmoffsets.cpp',
    depfile: mode + '-asmoffsets.d',
    # The depfile keeps the offsets in step with the structures, but it exists
    # only once this has run, so on a clean build Ninja is free to start it before
    # hdrgen and the other generators have written the headers it includes. That
    # is a race rather than a failure: it fails when a header is half-written, and
    # succeeds on the rerun that follows. The libraries in kernel/meson.build take
    # the same three edges for the same reason.
    depends: [libc_generated_headers, system_call_generated_headers],
    command: [
      asmoffsets_tool,
      '--output',
      '@OUTPUT@',
      '--',
      meson.get_compiler('cpp').cmd_array()[-1],
      c_flags,
      kernel_mode_flags[mode],
      cxx_flags,
      '-no-integrated-as',
      # This step reads the assembly it is about to throw away, and -flto makes
      # -S emit LLVM IR instead, which carries no "-> symbol $value" markers.
      # -fwhole-program-vtables has to come off with it: clang rejects it outright
      # without -flto.
      '-fno-lto',
      '-fno-whole-program-vtables',
      kernel_local_include,
      kernel_include,
      '-MD',
      '-MF',
      '@DEPFILE@',
      '-MT',
      '@OUTPUT@',
      '-S',
      '@INPUT@',
      '-o',
      '-',
    ],
  )

  foreach name : ['kernel', 'startup', 'svm', 'vmx']
    generated += custom_target(
      mode + '-' + name + '.gen.S',
      output: mode + '-' + name + '.gen.S',
      # The offsets are an ordinary input, so Ninja rebuilds this when they
      # change and the assembly that comes out of it changes with them.
      input: [name + '.S', asmoffsets],
      command: [
        inline_offsets_tool,
        '--input',
        '@INPUT0@',
        '--offsets',
        '@INPUT1@',
        '--output',
        '@OUTPUT@',
      ],
    )
  endforeach
  kernel_offset_asm_sources += {mode: generated}
endforeach
