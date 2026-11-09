# The application catalog: every launch entry of the installed programs, read from their manifests'
# `application` sections (apps/shell/launcher.md#application-entries), and the registry of file types
# (services/open.md#file-types). The manifest parser is the Loader's, compiled again here as the
# Device Manager and Vfs compile it, so the format has one definition. The watcher follows files
# through libbase-cpp, so it is the one source the host test build leaves out.

applications_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + boost_include + [
  '-I' + src_root / 'services' / 'loader',
  '-fmacro-prefix-map=../library/=',
]

applications_shared_libraries = {}
foreach build, options : library_builds
  applications_library = static_library(
    options['prefix'] + 'applications',
    files(
      'catalog.cpp',
      'types.cpp',
      'watcher.cpp',
      '../../services/loader/manifest.cpp',
      '../../services/loader/json.cpp',
    ),
    sources: system_call_generated_headers,
    cpp_args: applications_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  applications_shared_library = custom_target(
    options['prefix'] + 'libapplications.so',
    output: [options['prefix'] + 'libapplications.so', options['prefix'] + 'libapplications.so.dbg'],
    input: [
      applications_library,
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
      'libapplications.so',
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
  applications_shared_libraries += {build: applications_shared_library}
endforeach
applications_shared_library = applications_shared_libraries['production']
user_libraries += {'applications': applications_shared_library[0]}
test_user_libraries += {'applications': applications_shared_libraries['test'][0]}
user_library_schemas += {'applications': []}

applications_test = executable(
  'applications-test',
  files(
    'catalog_test.cpp',
    'catalog.cpp',
    '../../services/loader/manifest.cpp',
    '../../services/loader/json.cpp',
  ),
  native: true,
  sources: system_call_generated_headers,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + generated_include,
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.project_source_root() / 'services' / 'loader',
  ] + boost_include + first_party_warning_flags,
)
test('application catalog', applications_test)

# The registry of file types the build installs, checked here with the parser the system reads it
# with, and by manifest-check with the manifests that name its types.
types_registry = files('types.json')[0]

types_test = executable(
  'types-test',
  files('types_test.cpp', 'types.cpp', '../../services/loader/json.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
    '-DTYPES_REGISTRY="' + meson.project_source_root() / 'library/applications/types.json' + '"',
  ] + boost_include + first_party_warning_flags,
)
test('file types', types_test)
