/*
 * Whether a signature is one a public key's holder made, for SshServer, which asks nothing else of
 * OpenSSH. See ../README.md#the-server.
 */
/* OpenSSH's headers need those before them. */
/* clang-format off */
#include "includes.h"

#include <sys/types.h>

#include "ssherr.h"
#include "sshkey.h"
#include "sk-api.h"

#include "verify.h"
/* clang-format on */

/* For a private key on a smart card, which sshkey.c lets go of here. There are none. */
void pkcs11_key_free(struct sshkey *key) {}

int ssh_signature_verifies(const unsigned char *key, size_t key_length,
                           const unsigned char *signature, size_t signature_length,
                           const unsigned char *data, size_t data_length, const char *algorithm) {
  struct sshkey *parsed = NULL;
  struct sshkey_sig_details *details = NULL;
  int verified = 0;

  if (sshkey_from_blob(key, key_length, &parsed) == 0 && !sshkey_is_cert(parsed) &&
      sshkey_verify(parsed, signature, signature_length, data, data_length, algorithm, 0,
                    &details) == 0)
    /* A security key says whether its holder touched it, as signing with one should need. */
    verified = !sshkey_is_sk(parsed) ||
               (details != NULL && (details->sk_flags & SSH_SK_USER_PRESENCE_REQD) != 0);
  sshkey_sig_details_free(details);
  sshkey_free(parsed);
  return verified;
}
