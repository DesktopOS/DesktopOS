# The controls, and the adapter from a window's input to them (input.cpp) with the popups it hosts
# (popup.cpp) and the window host built on both (host.cpp), which use libwindow.so. Key and button
# enums are all the adapter takes from the keyboard and pointer schemas, so it needs their headers
# and none of their code. Folder listing (listing.cpp) calls the filesystem schema, whose code
# libbase-cpp.so carries.
ui_library = static_library(
  'ui',
  files(
    'appearance.cpp',
    'appearance_settings.cpp',
    'buttons.cpp',
    'color.cpp',
    'combo.cpp',
    'context.cpp',
    'control.cpp',
    'controls.cpp',
    'editor/control.cpp',
    'editor/document.cpp',
    'editor/emacs.cpp',
    'editor/session.cpp',
    'editor/standard.cpp',
    'editor/vi.cpp',
    'faces.cpp',
    'files.cpp',
    'fonts.cpp',
    'host.cpp',
    'input.cpp',
    'launcher.cpp',
    'layout.cpp',
    'listing.cpp',
    'menu.cpp',
    'operations.cpp',
    'paint.cpp',
    'pictures.cpp',
    'popup.cpp',
    'slider.cpp',
    'table.cpp',
    'text.cpp',
  ),
  sources: icon_headers + system_call_generated_headers + [
    capnp_generated['keyboard'][0],
    capnp_generated['pointer'][0],
    capnp_generated['filesystem'][0],
    capnp_rpc_generated['filesystem'],
    capnp_generated['open'][0],
    capnp_rpc_generated['open'],
  ],
  cpp_args: user_flags + user_visibility_flags + user_type_visibility_flags + user_include + user_cxx_flags + capnp_include + capnp_defines + skia_public_flags + icon_include_flags + first_party_warning_flags,
  pic: true,
)
ui_shared_library = custom_target(
  'libui.so',
  output: ['libui.so', 'libui.so.dbg'],
  input: [
    ui_library,
    window_shared_library[0],
    open_shared_library[0],
    settings_shared_library[0],
    locale_shared_library[0],
    drawing_shared_library[0],
    skia_shared_library[0],
    base_cpp_shared_library[0],
    cxx_shared_library[0],
    base_shared_library[0],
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
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)
user_libraries += {'ui': ui_shared_library[0]}
user_library_schemas += {'ui': []}
user_library_requires += {'ui': ['window', 'open', 'settings', 'locale', 'drawing', 'skia']}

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
