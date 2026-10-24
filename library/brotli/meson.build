# libbrotlicommon.so, libbrotlidec.so and libbrotlienc.so from the archives ports/brotli compiled, the
# decoder and the encoder each linking the common library, as upstream's are.
brotli_shared_libraries = {}
foreach name, archive : {
  'brotlicommon': brotli_common_library,
  'brotlidec': brotli_decoder_library,
  'brotlienc': brotli_encoder_library,
}
  inputs = [archive]
  if name != 'brotlicommon'
    inputs += brotli_shared_libraries['brotlicommon'][0]
  endif
  inputs += [base_shared_library[0], compiler_rt_library]
  linked = []
  foreach index : range(1, inputs.length())
    linked += '@INPUT' + index.to_string() + '@'
  endforeach
  brotli_shared_libraries += {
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
  user_libraries += {'lib' + name: brotli_shared_libraries[name][0]}
  user_library_schemas += {'lib' + name: []}
endforeach
user_library_requires += {'libbrotlidec': ['libbrotlicommon'], 'libbrotlienc': ['libbrotlicommon']}
