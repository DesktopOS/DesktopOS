#############################################################
#   Desktop Drivers
#
#   A driver is a service whose manifest also names the devices it drives. It
#   is packed, started and reached exactly as any other service is -- what
#   makes it a driver is the `devices` key the Device Manager reads, and not
#   anything about how it is built or where it lives.
#
#   Declarations only. The Programs section of the top-level meson.build
#   compiles and links what is named here, and the Boot archive section packs
#   it into /Desktop/Services beside the rest.
#############################################################

program_sources += {'NullDriver': files('nulldriver/nulldriver.cpp')}

program_schemas += {'NullDriver': ['device', 'service_registry']}

dynamic_programs += ['NullDriver']
service_programs += ['NullDriver']

service_manifests += files('nulldriver/nulldriver.json')
