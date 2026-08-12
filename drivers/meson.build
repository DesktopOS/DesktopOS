#############################################################
#   Desktop Drivers
#
#   Ported from drivers/Makefile, which synthesised one link rule per driver
#   with $(eval $(foreach target,...,$(make_target))) and selected which drivers
#   to build with a hardcoded find expression:
#       find . -type d -name Console -or -name Pci -or -name Vga
#
#   Console and Acpi are no longer among them: both are compiled into the
#   kernel, at kernel/machine/pc/console.cpp and kernel/machine/pc/acpi.cpp.
#
#   Drivers are ELF shared objects linked against the empty libKernel.so stub;
#   the running kernel (linked -E, exporting all dynamic symbols) resolves them
#   at load time.
#
#   The 14 dormant drivers (Ide, Fat, Keyboard, Floppy, Cdfs, AtapiDisk,
#   VMWareGraphics, DiskDrive, DiskPartition, Cache, ConsoleLog, Null,
#   ParallelPort, Test) are still not built -- they have not compiled in years.
#   Adding one back is now a single entry in simple_drivers below.
#############################################################

drivers_src = meson.current_source_dir()

# Makefile: $(CPP)/$(CC) $(kernel_include) -I../common-include/acpi -fPIC -c
#
# The ACPICA include path is no longer here: nothing in this directory speaks
# ACPI any more. It comes from acpica_include (external/meson.build), on the
# kernel targets alone.
#
# Drivers get NO $(kernel_flags), unlike the kernel. This asymmetry looks
# suspicious but was investigated and is correct:
#
#   -DKERNEL                     dead. There is not a single #ifdef KERNEL in
#                                kernel-include/, common-include/ or drivers/.
#   -D_LIBCPP_BUILDING_LIBRARY   libc++'s *internal build* switch. Drivers are
#   -DLIBCXX_BUILDING_LIBCXXABI  consumers of libc++ (<string>, <cstdint>), not
#                                builders of it; not defining these is the
#                                supported configuration. Every branch they
#                                guard in __config is additionally inert here
#                                (ELF target, so not _LIBCPP_ABI_MICROSOFT and
#                                not __APPLE__ availability; _LIBCPP_DEBUG off).
#   -mcmodel=large               unnecessary for -fPIC shared objects: external
#                                references go through 64-bit GOT entries and
#                                intra-driver ones are RIP-relative.
#
# Measured: adding all three -D flags produces byte-identical drivers. Adding
# -mcmodel=large inflates a driver of 248,312 bytes to 332,408 (34%) and buys
# nothing. So the flags below are deliberate, not an oversight.
# -fPIC comes from the pic: kwarg on each static_library below (b_staticpic is
# off globally because the kernel must not be built PIC).
# See kernel_file_prefix: keeps __FILE__ matching the old in-tree build.
driver_file_prefix = ['-fmacro-prefix-map=../drivers/=']

driver_c_args = c_flags + kernel_include + driver_file_prefix
driver_cpp_args = c_flags + cxx_flags + kernel_include + driver_file_prefix

# Each of these is a single translation unit named after its directory.
simple_drivers = {
  'Pci': 'Pci/Pci.cpp',
  'Vga': 'Vga/Vga.cpp',
}

driver_libs = {}

foreach name, source : simple_drivers
  driver_libs += {
    name: static_library(
      'driver_' + name,
      files(source),
      c_args: driver_c_args,
      cpp_args: driver_cpp_args,
      sources: libc_generated_headers,
      pic: true,
    ),
  }
endforeach

#############################################################
# Link each driver as a shared object
#
# Makefile:
#   ld -L../kernel-lib -lKernel --hash-style=gnu -z max-page-size=0x1000 \
#      --eh-frame-hdr -shared crtiS.o crtbeginS.o <objects> crtendS.o -o <Drv>
#############################################################

driver_targets = []
driver_bins = []

# Keyed by driver name, so the boot archive can be assembled in a chosen load
# order rather than in whatever order this loop happens to run in.
driver_bin_map = {}

foreach name, lib : driver_libs
  target = custom_target(
    name,
    output: [name, name + '.dbg'],
    input: lib,
    depends: [libkernel_stub] + crt_shared_objects,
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
      'driver',
      '--',
      '-L',
      kernel_build,
      '-lKernel',
      '--hash-style=gnu',
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
      '-shared',
      crt_shared_objects[0],
      crt_shared_objects[1],
      '--whole-archive',
      '@INPUT@',
      '--no-whole-archive',
      crt_shared_objects[2],
    ],
  )
  driver_targets += target
  driver_bins += target[0]
  driver_bin_map += {name: target[0]}
endforeach
