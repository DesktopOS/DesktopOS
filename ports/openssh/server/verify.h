/*
 * Checking a client's signature with OpenSSH's own code (verify.c). Plain C, for SshServer.
 */
#ifndef DESKTOP_OPENSSH_VERIFY_H
#define DESKTOP_OPENSSH_VERIFY_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Whether `signature` of `data`, made with `algorithm`, is by the holder of `key`, both as SSH
 * sends them. Never for a certificate, nor for a security key that was not touched.
 */
int ssh_signature_verifies(const unsigned char *key, size_t key_length,
                           const unsigned char *signature, size_t signature_length,
                           const unsigned char *data, size_t data_length, const char *algorithm);

#ifdef __cplusplus
}
#endif

#endif
