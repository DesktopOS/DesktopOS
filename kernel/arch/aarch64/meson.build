#############################################################
#   aarch64 architecture support
#
#   Everything here is specific to the instruction set: the exception level
#   descent and the vector table, the page table format, the interrupt
#   protection level, and the context switch. Nothing that is specific to a
#   particular board or its firmware belongs here -- that goes under
#   kernel/machine/. See README.md.
#############################################################

kernel_cpp_sources += files(
  'aic.cpp',
  'asmoffsets.cpp',
  'boot_tables.cpp',
  'context.cpp',
  'exception.cpp',
  'gic.cpp',
  'guest.cpp',
  'hyp.cpp',
  'idle.cpp',
  'init.cpp',
  'interrupt_controller.cpp',
  'its.cpp',
  'paging.cpp',
  'performance.cpp',
  'port_messages.cpp',
  'processor.cpp',
  'syscall.cpp',
  'time.cpp',
  'v2m.cpp',
)

# Nothing is listed here: every assembly file in this directory reads the
# generated offsets and is assembled from the copy produced below.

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

  foreach name : ['hyp', 'kernel', 'start', 'vectors']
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
