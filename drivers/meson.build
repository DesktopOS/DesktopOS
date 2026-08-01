#############################################################
#   Desktop Drivers
#
#   Ported from drivers/Makefile, which synthesised one link rule per driver
#   with $(eval $(foreach target,...,$(make_target))) and selected which drivers
#   to build with a hardcoded find expression:
#       find . -type d -name Console -or -name Pci -or -name Vga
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
# -mcmodel=large inflates Acpi by 34% (248,312 -> 332,408 bytes) and buys
# nothing. So the flags below are deliberate, not an oversight.
# -fPIC comes from the pic: kwarg on each static_library below (b_staticpic is
# off globally because the kernel must not be built PIC).
# See kernel_file_prefix: keeps __FILE__ matching the old in-tree build.
driver_file_prefix = ['-fmacro-prefix-map=../drivers/=']

driver_c_args = c_flags + kernel_include + driver_file_prefix + [
  '-I' + src_root / 'common-include' / 'acpi',
]
driver_cpp_args = c_flags + cxx_flags + kernel_include + driver_file_prefix + [
  '-I' + src_root / 'common-include' / 'acpi',
]

# Each of these is a single translation unit named after its directory.
simple_drivers = {
  'Console': 'Console/Console.cpp',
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

# ACPICA plus the Desktop glue layer: 162 translation units.
#
# Listed inline rather than via subdir('Acpi'): a subdir() would make Meson
# create a build/drivers/Acpi *directory*, which collides with the 'Acpi'
# driver binary this directory produces.
#
# To regenerate after adding files:
#   cd drivers && find Acpi \( -name '*.c' -o -name '*.cpp' \) | sort
acpi_sources = files(
  'Acpi/Acpi.cpp',
  'Acpi/AcpiOs.cpp',
  'Acpi/Device.cpp',
  'Acpi/Power.cpp',
  'Acpi/Table.cpp',
  'Acpi/components/dispatcher/dsargs.c',
  'Acpi/components/dispatcher/dscontrol.c',
  'Acpi/components/dispatcher/dsdebug.c',
  'Acpi/components/dispatcher/dsfield.c',
  'Acpi/components/dispatcher/dsinit.c',
  'Acpi/components/dispatcher/dsmethod.c',
  'Acpi/components/dispatcher/dsmthdat.c',
  'Acpi/components/dispatcher/dsobject.c',
  'Acpi/components/dispatcher/dsopcode.c',
  'Acpi/components/dispatcher/dsutils.c',
  'Acpi/components/dispatcher/dswexec.c',
  'Acpi/components/dispatcher/dswload.c',
  'Acpi/components/dispatcher/dswload2.c',
  'Acpi/components/dispatcher/dswscope.c',
  'Acpi/components/dispatcher/dswstate.c',
  'Acpi/components/events/evevent.c',
  'Acpi/components/events/evglock.c',
  'Acpi/components/events/evgpe.c',
  'Acpi/components/events/evgpeblk.c',
  'Acpi/components/events/evgpeinit.c',
  'Acpi/components/events/evgpeutil.c',
  'Acpi/components/events/evhandler.c',
  'Acpi/components/events/evmisc.c',
  'Acpi/components/events/evregion.c',
  'Acpi/components/events/evrgnini.c',
  'Acpi/components/events/evsci.c',
  'Acpi/components/events/evxface.c',
  'Acpi/components/events/evxfevnt.c',
  'Acpi/components/events/evxfgpe.c',
  'Acpi/components/events/evxfregn.c',
  'Acpi/components/executer/exconcat.c',
  'Acpi/components/executer/exconfig.c',
  'Acpi/components/executer/exconvrt.c',
  'Acpi/components/executer/excreate.c',
  'Acpi/components/executer/exdebug.c',
  'Acpi/components/executer/exdump.c',
  'Acpi/components/executer/exfield.c',
  'Acpi/components/executer/exfldio.c',
  'Acpi/components/executer/exmisc.c',
  'Acpi/components/executer/exmutex.c',
  'Acpi/components/executer/exnames.c',
  'Acpi/components/executer/exoparg1.c',
  'Acpi/components/executer/exoparg2.c',
  'Acpi/components/executer/exoparg3.c',
  'Acpi/components/executer/exoparg6.c',
  'Acpi/components/executer/exprep.c',
  'Acpi/components/executer/exregion.c',
  'Acpi/components/executer/exresnte.c',
  'Acpi/components/executer/exresolv.c',
  'Acpi/components/executer/exresop.c',
  'Acpi/components/executer/exstore.c',
  'Acpi/components/executer/exstoren.c',
  'Acpi/components/executer/exstorob.c',
  'Acpi/components/executer/exsystem.c',
  'Acpi/components/executer/extrace.c',
  'Acpi/components/executer/exutils.c',
  'Acpi/components/hardware/hwacpi.c',
  'Acpi/components/hardware/hwesleep.c',
  'Acpi/components/hardware/hwgpe.c',
  'Acpi/components/hardware/hwpci.c',
  'Acpi/components/hardware/hwregs.c',
  'Acpi/components/hardware/hwsleep.c',
  'Acpi/components/hardware/hwtimer.c',
  'Acpi/components/hardware/hwvalid.c',
  'Acpi/components/hardware/hwxface.c',
  'Acpi/components/hardware/hwxfsleep.c',
  'Acpi/components/namespace/nsaccess.c',
  'Acpi/components/namespace/nsalloc.c',
  'Acpi/components/namespace/nsarguments.c',
  'Acpi/components/namespace/nsconvert.c',
  'Acpi/components/namespace/nsdump.c',
  'Acpi/components/namespace/nsdumpdv.c',
  'Acpi/components/namespace/nseval.c',
  'Acpi/components/namespace/nsinit.c',
  'Acpi/components/namespace/nsload.c',
  'Acpi/components/namespace/nsnames.c',
  'Acpi/components/namespace/nsobject.c',
  'Acpi/components/namespace/nsparse.c',
  'Acpi/components/namespace/nspredef.c',
  'Acpi/components/namespace/nsprepkg.c',
  'Acpi/components/namespace/nsrepair.c',
  'Acpi/components/namespace/nsrepair2.c',
  'Acpi/components/namespace/nssearch.c',
  'Acpi/components/namespace/nsutils.c',
  'Acpi/components/namespace/nswalk.c',
  'Acpi/components/namespace/nsxfeval.c',
  'Acpi/components/namespace/nsxfname.c',
  'Acpi/components/namespace/nsxfobj.c',
  'Acpi/components/parser/psargs.c',
  'Acpi/components/parser/psloop.c',
  'Acpi/components/parser/psobject.c',
  'Acpi/components/parser/psopcode.c',
  'Acpi/components/parser/psopinfo.c',
  'Acpi/components/parser/psparse.c',
  'Acpi/components/parser/psscope.c',
  'Acpi/components/parser/pstree.c',
  'Acpi/components/parser/psutils.c',
  'Acpi/components/parser/pswalk.c',
  'Acpi/components/parser/psxface.c',
  'Acpi/components/resources/rsaddr.c',
  'Acpi/components/resources/rscalc.c',
  'Acpi/components/resources/rscreate.c',
  'Acpi/components/resources/rsdumpinfo.c',
  'Acpi/components/resources/rsinfo.c',
  'Acpi/components/resources/rsio.c',
  'Acpi/components/resources/rsirq.c',
  'Acpi/components/resources/rslist.c',
  'Acpi/components/resources/rsmemory.c',
  'Acpi/components/resources/rsmisc.c',
  'Acpi/components/resources/rsserial.c',
  'Acpi/components/resources/rsutils.c',
  'Acpi/components/resources/rsxface.c',
  'Acpi/components/tables/tbdata.c',
  'Acpi/components/tables/tbfadt.c',
  'Acpi/components/tables/tbfind.c',
  'Acpi/components/tables/tbinstal.c',
  'Acpi/components/tables/tbprint.c',
  'Acpi/components/tables/tbutils.c',
  'Acpi/components/tables/tbxface.c',
  'Acpi/components/tables/tbxfload.c',
  'Acpi/components/tables/tbxfroot.c',
  'Acpi/components/utilities/utaddress.c',
  'Acpi/components/utilities/utalloc.c',
  'Acpi/components/utilities/utascii.c',
  'Acpi/components/utilities/utbuffer.c',
  'Acpi/components/utilities/utcache.c',
  'Acpi/components/utilities/utclib.c',
  'Acpi/components/utilities/utcopy.c',
  'Acpi/components/utilities/utdebug.c',
  'Acpi/components/utilities/utdecode.c',
  'Acpi/components/utilities/utdelete.c',
  'Acpi/components/utilities/uterror.c',
  'Acpi/components/utilities/uteval.c',
  'Acpi/components/utilities/utexcep.c',
  'Acpi/components/utilities/utglobal.c',
  'Acpi/components/utilities/uthex.c',
  'Acpi/components/utilities/utids.c',
  'Acpi/components/utilities/utinit.c',
  'Acpi/components/utilities/utlock.c',
  'Acpi/components/utilities/utmath.c',
  'Acpi/components/utilities/utmisc.c',
  'Acpi/components/utilities/utmutex.c',
  'Acpi/components/utilities/utnonansi.c',
  'Acpi/components/utilities/utobject.c',
  'Acpi/components/utilities/utosi.c',
  'Acpi/components/utilities/utownerid.c',
  'Acpi/components/utilities/utpredef.c',
  'Acpi/components/utilities/utprint.c',
  'Acpi/components/utilities/utresrc.c',
  'Acpi/components/utilities/utstate.c',
  'Acpi/components/utilities/utstring.c',
  'Acpi/components/utilities/uttrack.c',
  'Acpi/components/utilities/utuuid.c',
  'Acpi/components/utilities/utxface.c',
  'Acpi/components/utilities/utxferror.c',
  'Acpi/components/utilities/utxfinit.c',
  'Acpi/components/utilities/utxfmutex.c',
)

driver_libs += {
  'Acpi': static_library(
    'driver_Acpi',
    acpi_sources,
    c_args: driver_c_args,
    cpp_args: driver_cpp_args,
    sources: libc_generated_headers,
    pic: true,
  ),
}

#############################################################
# Link each driver as a shared object
#
# Makefile:
#   ld -L../kernel-lib -lKernel --hash-style=gnu -z max-page-size=0x1000 \
#      --eh-frame-hdr -shared crtiS.o crtbeginS.o <objects> crtendS.o -o <Drv>
#############################################################

driver_targets = []
driver_bins = []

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
endforeach
