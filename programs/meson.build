#############################################################
#   Desktop Programs
#
#   User mode programs. Unlike kernel/, this has no Makefile ancestor: the
#   programs/ directory in the tree is 32-bit code that predates
#   the current system call interface by well over a decade and is not built.
#   Only the entries listed below are.
#
#   A program is an image the Loader builds a process from, and every one but
#   the Loader itself names libbase.so and libbase-cpp.so and is bound before it
#   runs. It gets none of kernel_include: it does not see kernel headers, libc++,
#   or llvm-libc -- the kernel's C library is a different one and they share
#   nothing -- because from the kernel's side of the trap a program is just an
#   image with an entry point.
#############################################################

# -ftype-visibility=default undoes -fvisibility=hidden for vtables and RTTI
# alone, and is the same decision library/capnp/meson.build makes about
# upstream's headers, seen from the other side. A class an upstream header
# declares without an export annotation -- kj::Exception is the one that matters
# -- has vague linkage, so hidden visibility leaves a program holding a private
# copy of its type_info while libbase-cpp.so holds another. A catch clause
# compares type_info by address, so catch (const kj::Exception &) then matches
# nothing. Functions stay hidden: this is about identity, not surface.
#
# -Xclang because clang exposes this to the front end only. The alternative was
# dropping user_visibility_flags here entirely, which answers the same question
# by making every symbol a program has preemptible.
program_flags = user_program_flags + user_visibility_flags + user_include + [
  '-Xclang',
  '-ftype-visibility=default',
  '-fmacro-prefix-map=../programs/=',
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
# Keyed by schema rather than by program, and named by programs below, because an
# interface has two sides: loader.capnp is the Loader's to answer and Test's to
# call, and generating it once per program that mentioned it would be two targets
# writing the same header.
capnp_schemas = {
  'smoke': 'test/smoke.capnp',
  'loader': 'loader/loader.capnp',
  'service_registry': 'loader/service_registry.capnp',
}

# Where an interface schema reaches /base/rpc/desktop.capnp, which declares the handle annotation.
capnp_import_path = src_root / 'user-include'

capnp_generated = {}
capnp_rpc_generated = {}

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
        '--import-path=' + capnp_import_path,
        '--src-prefix=' + meson.current_source_dir() / fs.parent(schema),
        '@INPUT@',
      ],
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
        '--import-path',
        capnp_import_path,
        '--schema-header',
        fs.name(schema) + '.h',
        '@INPUT@',
      ],
    ),
  }
endforeach

# The link address. It has to be page aligned, comfortably above zero so that a
# null dereference still faults, and inside the lower half.
#
# Given as the image base rather than as the address of .text, so that it is the
# whole image the address describes. Naming .text alone leaves the ELF headers
# and the read-only segment in front of it at the linker's own default base,
# which is a lower address than this one and not one anything here chose.
program_load_address = '0x400000'

# A list of sources each, rather than one: Loader keeps the ELF work in a file
# of its own, so that the phase that adds dynamic linking has something to
# extend rather than something to cut out of main.
programs = {
  'Loader': [
    'loader/loader.cpp',
    'loader/image.cpp',
    'loader/dynamic.cpp',
    'loader/manifest.cpp',
    'loader/json.cpp',
  ],
  'Test': ['test/test.cpp'],
  'Hello': ['hello/hello.cpp'],
  'Smoker': ['smoker/smoker.cpp'],
}

# The manifests, which declare what each service program provides. They are read
# by the Loader out of the boot archive rather than compiled into anything, which
# is the point: what services exist is data.
service_manifests = files('smoker/smoker.json')

# Which schemas each program compiles, by the keys in capnp_schemas. Both sides of
# an interface name it: the Loader answers loader and directory, and Test calls
# both.
program_schemas = {
  'Loader': ['loader', 'service_registry'],
  'Test': ['smoke', 'loader', 'service_registry'],
  'Smoker': ['smoke', 'service_registry'],
}

# Include paths only one program needs. Boost is here because the Loader reads
# the service manifests with boost::json and nothing else does; putting it on
# every program's command line would cost Test and Hello a large include tree
# they never reach into.
program_extra_flags = {
  'Loader': boost_include,
}

# Programs linked against the shared objects rather than the static archives.
#
# A dynamic program carries none of the C library: it names libbase.so and the
# loader binds it before the program runs. What it does carry is
# base_dynamic_library, which is the part of start-up that can only happen inside
# the process -- the thread control block, the constructors and dl_iterate_phdr.
# There is no PT_INTERP, because there is no interpreter: the loader relocates
# from outside, so nothing in here has to.
#
# Everything but the Loader. The Loader is what the kernel starts and what binds
# every other image, so it is the one program that cannot be one of these.
dynamic_programs = ['Hello', 'Test', 'Smoker']

program_bin_map = {}
program_bins = []

foreach name, sources : programs
  schema_sources = []
  schema_headers = []
  foreach schema : program_schemas.get(name, [])
    schema_sources += capnp_generated[schema][1]
    schema_headers += [capnp_generated[schema][0], capnp_rpc_generated[schema]]
  endforeach

  lib = static_library(
    'program_' + name,
    files(sources) + schema_sources,
    # The interface headers end with the generated calls.h, so it has to be
    # written before a program that makes a call compiles. The schema's header
    # is here for the same reason.
    sources: system_call_generated_headers + schema_headers,
    c_args: program_flags,
    cpp_args: program_flags + user_cxx_flags + capnp_include + capnp_defines + program_extra_flags.get(name, []),
    pic: false,
  )

  # ld defaults its entry point to the symbol _start, which the start-up archive
  # defines. --undefined is what makes it pull that member out of the archive:
  # nothing in the program itself refers to _start, and leaving the extraction
  # to the entry symbol alone is how an image comes to enter at zero.
  #
  # The program's own archive is taken whole, having no undefined symbol for the
  # linker to find it by. The libraries' are not, so a program carries only the
  # parts of them that it reaches.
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
  if dynamic_programs.contains(name)
    # The archives first and the shared objects after, which is the same
    # dependency order the static link uses: an archive only answers the
    # undefined symbols outstanding when the linker reaches it.
    #
    # base-rpc, capnp and kj are not named. They are inside libbase-cpp.so, and
    # a program that reaches the encoding reaches it there.
    link_inputs = [
      lib,
      base_dynamic_library,
      base_cpp_shared_library[0],
      cxx_shared_library[0],
      base_shared_library[0],
      compiler_rt_library,
    ]
    link_arguments = [
      '--whole-archive',
      '@INPUT0@',
      '--no-whole-archive',
      '@INPUT1@',
      '@INPUT2@',
      '@INPUT3@',
      '@INPUT4@',
      '@INPUT5@',
    ]
  else
    # The Loader's, and only the Loader's. It is the reason base-rpc, capnp and
    # kj are still built as archives at all.
    link_inputs = [
      lib,
      base_startup_library,
      mlibc_rtld_library,
      base_rpc_library,
      base_cpp_library,
      capnp_library,
      kj_library,
      cxx_library,
      base_library,
      compiler_rt_library,
    ]
    link_arguments = [
      '--whole-archive',
      '@INPUT0@',
      '--no-whole-archive',
      '@INPUT1@',
      '@INPUT2@',
      '@INPUT3@',
      '@INPUT4@',
      '@INPUT5@',
      '@INPUT6@',
      '@INPUT7@',
      '@INPUT8@',
      '@INPUT9@',
    ]
  endif

  # A static program is one image and its class hierarchy ends at this link, so
  # the optimiser may devirtualise across the whole of it. A dynamic one shares
  # its classes with the objects it is linked against and no such claim is true.
  # The Loader is the only program the first sentence is about.
  visibility_arguments = []
  if not dynamic_programs.contains(name)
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
