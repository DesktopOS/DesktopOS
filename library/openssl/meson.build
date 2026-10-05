# libcrypto.so and libssl.so from the archives ports/openssl compiled. Each exports what OpenSSL's
# own shared build would, through the version script its configuration generated from upstream's
# ordinals; everything else in the archives is local. The scripts are written when Meson
# configures, so a change to them reconfigures rather than being tracked here.
openssl_link_command = [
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
  '--no-undefined',
  '-z',
  'max-page-size=0x1000',
  '--eh-frame-hdr',
]

# Positionally, since how many archives each library has depends on the configuration.
openssl_crypto_inputs = openssl_archives['libcrypto'] + [base_shared_library[0]]
openssl_crypto_arguments = [
  '-soname',
  'libcrypto.so',
  '--version-script=' + openssl_crypto_version_script,
  '--whole-archive',
]
foreach index : range(openssl_archives['libcrypto'].length())
  openssl_crypto_arguments += '@INPUT' + index.to_string() + '@'
endforeach
openssl_crypto_arguments += ['--no-whole-archive', '@INPUT' + openssl_archives['libcrypto'].length().to_string() + '@']

openssl_crypto_library = custom_target(
  'libcrypto.so',
  output: ['libcrypto.so', 'libcrypto.so.dbg'],
  input: openssl_crypto_inputs,
  build_by_default: true,
  command: openssl_link_command + openssl_crypto_arguments,
)

openssl_ssl_count = openssl_archives['libssl'].length()
openssl_ssl_inputs = openssl_archives['libssl'] + [openssl_crypto_library[0], base_shared_library[0]]
openssl_ssl_arguments = ['-soname', 'libssl.so', '--version-script=' + openssl_ssl_version_script, '--whole-archive']
foreach index : range(openssl_ssl_count)
  openssl_ssl_arguments += '@INPUT' + index.to_string() + '@'
endforeach
openssl_ssl_arguments += [
  '--no-whole-archive',
  '@INPUT' + openssl_ssl_count.to_string() + '@',
  '@INPUT' + (openssl_ssl_count + 1).to_string() + '@',
]

openssl_ssl_library = custom_target(
  'libssl.so',
  output: ['libssl.so', 'libssl.so.dbg'],
  input: openssl_ssl_inputs,
  build_by_default: true,
  command: openssl_link_command + openssl_ssl_arguments,
)

user_libraries += {'libcrypto': openssl_crypto_library[0], 'libssl': openssl_ssl_library[0]}
user_library_schemas += {'libcrypto': [], 'libssl': []}
user_library_requires += {'libssl': ['libcrypto']}
