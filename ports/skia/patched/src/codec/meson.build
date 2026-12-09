# Upstream's files in src/codec built from patched copies, each patch here named for the file it
# changes. Only the target library has the decoders, so these are its codec sources rather than the
# general ones. See ports/skia/README.md, Patches.
skia_patched_codec_sources = []
foreach name : ['SkCrabbyAvifCodec.cpp']
  skia_patched_codec_sources += custom_target(
    'skia-patched-' + name,
    input: [skia_root / 'src' / 'codec' / name, files(name + '.patch')],
    output: name,
    command: [skia_patch_program, '-s', '-o', '@OUTPUT@', '@INPUT0@', '@INPUT1@'],
  )
endforeach
