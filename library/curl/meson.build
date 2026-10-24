# libcurl.so from the archive ports/curl compiled. Upstream marks its API CURL_EXTERN, which keeps
# default visibility; everything else is hidden.
curl_shared_library = custom_target(
  'libcurl.so',
  output: ['libcurl.so', 'libcurl.so.dbg'],
  input: [
    curl_library,
    openssl_ssl_library[0],
    openssl_crypto_library[0],
    zlib_shared_library[0],
    zstd_shared_library[0],
    brotli_shared_libraries['brotlidec'][0],
    brotli_shared_libraries['brotlicommon'][0],
    base_shared_library[0],
    compiler_rt_library,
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
    'libcurl.so',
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
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)

user_libraries += {'libcurl': curl_shared_library[0]}
user_library_schemas += {'libcurl': []}
user_library_requires += {'libcurl': ['libssl', 'libcrypto', 'zlib', 'libzstd', 'libbrotlidec']}
