# The SMB 3.1.1 client: user-include/smb, compiled into each program that speaks it rather than
# shared, since only a few do. See services/smb-proposal.md.
#
# smb_ntlm_sources are what the key agent needs to answer a challenge: the NTLM messages and the
# hashing. smb_sources are the whole client, which also needs the network and keys schemas and
# libcrypto.
smb_ntlm_sources = files('crypto.cpp', 'ntlm.cpp', 'wire.cpp')
smb_sources = smb_ntlm_sources + files(
  'agent.cpp',
  'client.cpp',
  'srvsvc.cpp',
  'status.cpp',
  'url.cpp',
)

# The encoding, without OpenSSL or the executor, on the build machine.
smb_test = executable(
  'smb-test',
  files('smb_test.cpp', 'ntlm.cpp', 'srvsvc.cpp', 'url.cpp', 'wire.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('SMB encoding', smb_test)
