# The in-tree consumer of the SDK: a project built the way one outside this tree is, with nothing
# from the tree's meson.build but the SDK's cross file. The top-level meson.build builds it through
# tools/build-with-sdk.py and installs what it makes, so a test build cannot pass with an SDK that
# cannot build a program. See library/sdk.md.
project(
  'sdk-fixtures',
  'c',
  'cpp',
  default_options: ['buildtype=plain', 'warning_level=2', 'werror=true'],
)

# One soname, libbundlefixture.so, built twice, in two directories since a project cannot name two
# targets the same: the system's copy answers 1 and the bundle's 42. See bundle.cpp.
subdir('system')
subdir('bundled')

executable('BundleFixture', 'bundle.cpp', link_with: bundle_fixture_system)

# Native libraries through pkg-config, as a port written against them finds them.
executable(
  'UiFixture',
  'ui.cpp',
  dependencies: [dependency('ui'), dependency('skia')],
)

# A bundle with a settings domain of its own; its schema is installed beside it.
executable(
  'SettingsFixture',
  'settings.cpp',
  dependencies: [dependency('settings')],
)

executable(
  'PngFixture',
  'png.c',
  dependencies: [dependency('libpng', version: '>=1.6'), dependency('zlib', version: '>=1.3')],
)

executable(
  'JpegFixture',
  'jpeg.c',
  dependencies: [dependency('libjpeg', version: '>=3.2'), dependency('libturbojpeg', version: '>=3.2')],
)

executable(
  'CompressionFixture',
  'compression.c',
  dependencies: [
    dependency('libzstd', version: '>=1.5'),
    dependency('libbrotlienc', version: '>=1.1'),
    dependency('libbrotlidec', version: '>=1.1'),
  ],
)

executable(
  'ImageFixture',
  'image.cpp',
  dependencies: [
    dependency('libwebp', version: '>=1.6'),
    dependency('libwebpdemux', version: '>=1.6'),
    dependency('libwebpmux', version: '>=1.6'),
    dependency('libavif', version: '>=1.4'),
    dependency('dav1d', version: '>=1.5'),
    dependency('skia'),
  ],
)

executable(
  'OpusFixture',
  'opus.c',
  dependencies: [dependency('opus', version: '>=1.6')],
)

# A media extension, as a port's is: it links libmediaextension through pkg-config.
executable(
  'MediaFixture',
  'media.cpp',
  dependencies: [dependency('mediaextension')],
)
