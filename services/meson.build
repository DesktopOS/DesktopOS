#############################################################
#   Desktop Services
#
#   A service is a program a manifest declared rather than a program somebody
#   launched: what it provides is named in JSON the Loader reads out of the boot
#   archive, and the Loader starts it when a caller opens one of those names.
#
#   Declarations only. The Programs section of the top-level meson.build
#   compiles and links what is named here.
#############################################################

program_sources += {
  # A list of sources, rather than one: the Loader keeps the ELF work in files of
  # its own, so that the phase that adds dynamic linking has something to extend
  # rather than something to cut out of main.
  'Loader': files(
    'loader/loader.cpp',
    'loader/image.cpp',
    'loader/dynamic.cpp',
    'loader/manifest.cpp',
    'loader/json.cpp',
  ) + boot_archive_source,
  'TestService': files('testservice/testservice.cpp'),
}

# Paths from the source root, because the schema's directory is also the
# --src-prefix the capnp targets are given and those are built at the top level.
capnp_schemas += {
  'loader': 'services/loader/loader.capnp',
  'service_registry': 'services/loader/service_registry.capnp',
  'testservice': 'services/testservice/testservice.capnp',
}

program_schemas += {
  'Loader': ['loader', 'service_registry'],
  'TestService': ['testservice', 'service_registry'],
}

# Boost is here because the Loader reads the service manifests with boost::json
# and nothing else does; putting it on every program's command line would cost
# the rest a large include tree they never reach into.
#
# The arch directory is the Loader's own: it says what an image for this machine
# looks like and which relocation types mean what. It is a directory on the
# include path rather than a relative include, so that adding an architecture
# adds a directory and changes nothing else.
program_extra_flags += {
  'Loader': boost_include + [
    '-I' + meson.current_source_dir() / 'loader' / 'arch' / host_machine.cpu_family(),
  ],
}

# Everything but the Loader. The Loader is what the kernel starts and what binds
# every other image, so it is the one program that cannot be bound itself.
dynamic_programs += ['TestService']
service_programs += ['Loader', 'TestService']

# The manifests, which declare what each service program provides. They are read
# by the Loader out of the boot archive rather than compiled into anything, which
# is the point: what services exist is data.
service_manifests += files('testservice/testservice.json')
