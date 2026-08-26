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
  'Test': files('test/test.cpp') + console_input_source + boot_archive_source + device_table_source + base_files_source + base_log_source,
  # The descriptor table and the log client, for the reason Test has them: an app's
  # output is a program's answer and belongs on the console, and a program with no
  # descriptor table has no console to reach. Without them Hello's three lines are
  # the last thing left printing into the log.
  'Hello': files('hello/hello.cpp') + base_files_source + base_log_source,
  # A deterministic stdin fixture: Test starts it with input and output streams of its own, so this
  # exercises libc's read path without waiting for somebody at the keyboard.
  'Echo': files('echo/echo.cpp') + base_files_source + base_log_source,
}

# Both sides of an interface name it: the test service answers testservice, the
# Loader answers loader and service_registry, the Device Manager answers device,
# and Test calls all of them.
program_schemas += {
  'Hello': ['service_registry', 'vfs', 'filesystem', 'console', 'logger'],
  'Echo': ['service_registry', 'vfs', 'filesystem', 'console', 'logger'],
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
    'console',
    'keyboard',
  ],
}

dynamic_programs += ['Test', 'Hello', 'Echo']
app_programs += ['Test', 'Hello', 'Echo']
