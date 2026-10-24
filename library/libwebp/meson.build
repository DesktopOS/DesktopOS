# libsharpyuv.so, libwebp.so, libwebpdemux.so and libwebpmux.so from the archives ports/libwebp
# compiled, each linking the ones it uses as upstream's do. Upstream marks the API WEBP_EXTERN, which
# keeps default visibility; everything else is hidden.
libwebp_shared_libraries = {}
foreach name, parts : {
  'sharpyuv': [libwebp_sharpyuv_library, []],
  'webp': [libwebp_library, ['sharpyuv']],
  'webpdemux': [libwebp_demux_library, ['webp']],
  'webpmux': [libwebp_mux_library, ['webp']],
}
  inputs = [parts[0]]
  foreach used : parts[1]
    inputs += libwebp_shared_libraries[used][0]
  endforeach
  inputs += [base_shared_library[0], compiler_rt_library]
  linked = []
  foreach index : range(1, inputs.length())
    linked += '@INPUT' + index.to_string() + '@'
  endforeach
  libwebp_shared_libraries += {
    name: custom_target(
      'lib' + name + '.so',
      output: ['lib' + name + '.so', 'lib' + name + '.so.dbg'],
      input: inputs,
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
        'lib' + name + '.so',
        '--no-undefined',
        '--whole-archive',
        '@INPUT0@',
        '--no-whole-archive',
      ] + linked + [
        '-z',
        'max-page-size=0x1000',
        '--eh-frame-hdr',
      ],
    ),
  }
  user_libraries += {'lib' + name: libwebp_shared_libraries[name][0]}
  user_library_schemas += {'lib' + name: []}
endforeach
user_library_requires += {'libwebpdemux': ['libwebp'], 'libwebpmux': ['libwebp']}
