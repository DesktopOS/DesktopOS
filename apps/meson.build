#############################################################
#   Desktop Applications
#
#   An application is a program somebody started by name. Nothing declares it
#   and nothing routes callers to it: it runs, and when it is finished it ends.
#
#   Declarations only. The Programs section of the top-level meson.build
#   compiles and links what is named here.
#############################################################

program_sources += {
  'Test': files('test/test.cpp') + boot_archive_source + device_table_source + base_files_source + base_log_source,
  'Hello': files('hello/hello.cpp'),
}

# Both sides of an interface name it: the test service answers testservice, the
# Loader answers loader and service_registry, the Device Manager answers device,
# and Test calls all of them.
program_schemas += {
  'Test': [
    'testservice',
    'loader',
    'service_registry',
    'device',
    'entropy',
    'block',
    'volume',
    'filesystem',
    'vfs',
    'logger',
    'display',
  ],
}

dynamic_programs += ['Test', 'Hello']
app_programs += ['Test', 'Hello']
