# The settings library owns the JSON adapter and the schema-driven store. Boost.JSON remains an
# implementation detail: callers depend on Value, Schema and Store rather than on the parser's
# types. The watcher follows files through libbase-cpp, and application.cpp reads what libbase
# recorded at startup, so those are the sources the host test build leaves out.

settings_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + boost_include

settings_shared_libraries = {}
foreach build, options : library_builds
  settings_library = static_library(
    options['prefix'] + 'settings',
    files(
      'value.cpp',
      'path.cpp',
      'files.cpp',
      'settings.cpp',
      'json.cpp',
      'registry.cpp',
      'state.cpp',
      'drafts.cpp',
      'watcher.cpp',
      'application.cpp',
    ),
    sources: system_call_generated_headers,
    cpp_args: settings_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  settings_shared_library = custom_target(
    options['prefix'] + 'libsettings.so',
    output: [options['prefix'] + 'libsettings.so', options['prefix'] + 'libsettings.so.dbg'],
    input: [
      settings_library,
      base_cpp_shared_libraries[build][0],
      cxx_shared_library[0],
      base_shared_libraries[build][0],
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
      'libsettings.so',
      '--no-undefined',
      '--whole-archive',
      '@INPUT0@',
      '--no-whole-archive',
      '@INPUT1@',
      '@INPUT2@',
      '@INPUT3@',
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
    ],
  )
  settings_shared_libraries += {build: settings_shared_library}
endforeach
settings_shared_library = settings_shared_libraries['production']
user_libraries += {'settings': settings_shared_library[0]}
test_user_libraries += {'settings': settings_shared_libraries['test'][0]}
user_library_schemas += {'settings': []}

settings_test = executable(
  'settings-test',
  files(
    'settings_test.cpp',
    'value.cpp',
    'path.cpp',
    'files.cpp',
    'settings.cpp',
    'json.cpp',
    'registry.cpp',
    'state.cpp',
    'drafts.cpp',
  ),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
  ] + boost_include + first_party_warning_flags,
)
# The installed schemas that live in the source tree, checked here so a broken one fails before an
# image is built rather than when the Registry loads it on a running system.
test(
  'settings configuration',
  settings_test,
  args: files(
    '../../apps/editor/settings.json',
    '../../apps/files/settings.json',
    '../../apps/shell/launcher.json',
    '../../apps/viewer/settings.json',
    '../../services/audio/volume.json',
    '../../services/bluetooth/settings.json',
    '../../services/compositor/clipboard.json',
    '../../services/compositor/display.json',
    '../../services/compositor/mouse.json',
    '../../services/compositor/touchpad.json',
    '../../services/compositor/windows.json',
    '../../services/network/settings.json',
    '../../services/power/settings.json',
    '../../services/terminal/settings.json',
    '../../services/time/settings.json',
    '../../services/wireless/settings.json',
    '../ui/appearance.json',
  ),
)
