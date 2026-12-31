# The controls, and the adapter from a window's input to them (input.cpp) with the popups it hosts
# (popup.cpp) and the window host built on both (host.cpp), which use libwindow.so. Key and button
# enums are all the adapter takes from the keyboard and pointer schemas, so it needs their headers
# and none of their code. Folder listing (listing.cpp) calls the filesystem schema, whose code
# libbase-cpp.so carries, and previews (preview.cpp) start Previewer through the Loader.
ui_shared_libraries = {}
foreach build, options : library_builds
  ui_library = static_library(
    options['prefix'] + 'ui',
    files(
      'appearance.cpp',
      'appearance_settings.cpp',
      'automation.cpp',
      'buttons.cpp',
      'color.cpp',
      'combo.cpp',
      'commands.cpp',
      'context.cpp',
      'columns.cpp',
      'control.cpp',
      'controls.cpp',
      'draft.cpp',
      'editor/control.cpp',
      'editor/document.cpp',
      'editor/emacs.cpp',
      'editor/session.cpp',
      'editor/standard.cpp',
      'editor/vi.cpp',
      'examine.cpp',
      'faces.cpp',
      'files.cpp',
      'fonts.cpp',
      'graph.cpp',
      'host.cpp',
      'image.cpp',
      'info_window.cpp',
      'input.cpp',
      'launcher.cpp',
      'layout.cpp',
      'listing.cpp',
      'menu.cpp',
      'notice.cpp',
      'operations.cpp',
      'organizer.cpp',
      'paint.cpp',
      'pictures.cpp',
      'popup.cpp',
      'preview.cpp',
      'preview_pane.cpp',
      'preview_window.cpp',
      'renaming.cpp',
      'search.cpp',
      'slider.cpp',
      'splitter.cpp',
      'table.cpp',
      'tabs.cpp',
      'text.cpp',
      'trash.cpp',
      'walk.cpp',
    ),
    sources: icon_headers + system_call_generated_headers + [
      capnp_generated['keyboard'][0],
      capnp_generated['pointer'][0],
      capnp_generated['filesystem'][0],
      capnp_rpc_generated['filesystem'],
      capnp_generated['open'][0],
      capnp_rpc_generated['open'],
      capnp_generated['description'][0],
      capnp_generated['automation'][0],
      capnp_rpc_generated['automation'],
      capnp_generated['loader'][0],
      capnp_rpc_generated['loader'],
      capnp_generated['preview'][0],
      capnp_rpc_generated['preview'],
      capnp_generated['vfs'][0],
      capnp_rpc_generated['vfs'],
    ],
    cpp_args: user_flags + user_visibility_flags + user_type_visibility_flags + user_include + user_cxx_flags + capnp_include + capnp_defines + skia_public_flags + icon_include_flags + openssl_include + first_party_warning_flags + options['flags'],
    pic: true,
  )
  ui_shared_library = custom_target(
    options['prefix'] + 'libui.so',
    output: [options['prefix'] + 'libui.so', options['prefix'] + 'libui.so.dbg'],
    input: [
      ui_library,
      window_shared_libraries[build][0],
      description_shared_libraries[build][0],
      automation_shared_libraries[build][0],
      open_shared_libraries[build][0],
      applications_shared_libraries[build][0],
      settings_shared_libraries[build][0],
      locale_shared_libraries[build][0],
      drawing_shared_libraries[build][0],
      skia_shared_library[0],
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
      'libui.so',
      '--no-undefined',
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
      '@INPUT10@',
      '@INPUT11@',
      '@INPUT12@',
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
    ],
  )
  ui_shared_libraries += {build: ui_shared_library}
endforeach
ui_shared_library = ui_shared_libraries['production']
user_libraries += {'ui': ui_shared_library[0]}
test_user_libraries += {'ui': ui_shared_libraries['test'][0]}
user_library_schemas += {'ui': []}
user_library_requires += {
  'ui': ['window', 'description', 'automation', 'open', 'settings', 'locale', 'drawing', 'skia'],
}

# A launcher's model, which decides what it shows and how it answers keys, apart from drawing. It
# runs on the build machine, like the compositor's shortcuts.
launcher_test = executable(
  'launcher-test',
  files('launcher_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('launcher model', launcher_test)

# A window's commands: reading and writing chords, matching key presses, running and rebinding.
commands_test = executable(
  'commands-test',
  files('commands_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.project_source_root() / 'common-include',
  ] + first_party_warning_flags,
)
test('commands', commands_test)

# The editor's document: its gap buffer, line starts and history against a plain string.
document_test = executable(
  'document-test',
  files('editor/document.cpp', 'editor/document_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.project_source_root() / 'common-include',
  ] + first_party_warning_flags,
)
test('editor document', document_test)

# Finding text in files read a piece at a time, for the file browser's search.
textsearch_test = executable(
  'textsearch-test',
  files('textsearch_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.project_source_root() / 'common-include',
  ] + first_party_warning_flags,
)
test('text search', textsearch_test)
