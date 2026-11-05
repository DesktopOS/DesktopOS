/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <arpa/inet.h>
#include <base/commandline.h>
#include <base/log.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <string>
#include <sys/auxv.h>
#include <sys/socket.h>
#include <unistd.h>

// OpenSSL as programs use it: libcrypto's digests, ciphers and random numbers, and, when the run
// has a network, TLS with libssl to the HTTPS fixture tools/run.py serves from the host, verified
// against the trust store, which in test images holds the suite's CA. See ports/openssl/README.md.
namespace desktop::openssl_test {
namespace {
// QEMU's user-mode network delivers what the guest sends to this address to the host's loopback.
constexpr const char *kHost = "10.0.2.2";

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      char reason[256] = "";
      ERR_error_string_n(ERR_peek_last_error(), reason, sizeof(reason));
      base::logError("OpenSSL check failed: %s (%s).", message, reason);
      ++failures;
    }
    ERR_clear_error();
    return okay;
  }
};

std::string hex(const unsigned char *bytes, size_t length) {
  static const char kDigits[] = "0123456789abcdef";
  std::string text;
  for (size_t index = 0; index < length; ++index) {
    text += kDigits[bytes[index] >> 4];
    text += kDigits[bytes[index] & 15];
  }
  return text;
}

// Encrypts and decrypts with an AEAD cipher, and checks that a changed byte fails the tag.
bool sealAndOpen(const EVP_CIPHER *cipher) {
  unsigned char key[32], nonce[12], plain[100], sealed[100], opened[100], tag[16];
  if (RAND_bytes(key, sizeof(key)) != 1 || RAND_bytes(nonce, sizeof(nonce)) != 1) {
    return false;
  }
  for (size_t index = 0; index < sizeof(plain); ++index) {
    plain[index] = static_cast<unsigned char>(index);
  }

  auto run = [&](bool encrypt, const unsigned char *in, unsigned char *out) {
    auto *context = EVP_CIPHER_CTX_new();
    int length = 0;
    auto okay = context && EVP_CipherInit_ex2(context, cipher, key, nonce, encrypt, nullptr) == 1 &&
                (encrypt || EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_AEAD_SET_TAG, 16, tag) == 1) &&
                EVP_CipherUpdate(context, out, &length, in, sizeof(plain)) == 1 &&
                EVP_CipherFinal_ex(context, out + length, &length) == 1 &&
                (!encrypt || EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_AEAD_GET_TAG, 16, tag) == 1);
    EVP_CIPHER_CTX_free(context);
    return okay;
  };

  if (!run(true, plain, sealed) || !run(false, sealed, opened) ||
      memcmp(plain, opened, sizeof(plain))) {
    return false;
  }
  sealed[7] ^= 1;
  return !run(false, sealed, opened);
}

void crypto(Checks &checks) {
  checks.check(OpenSSL_version_num() == OPENSSL_VERSION_NUMBER,
               "the library is not the version the headers describe");
  checks.check(!strcmp(OpenSSL_version(OPENSSL_DIR), "OPENSSLDIR: \"/Desktop/Data/ssl\""),
               "OPENSSLDIR is not /Desktop/Data/ssl");

#ifdef __aarch64__
  // FP and ASIMD, which every aarch64 processor this system runs on has; OpenSSL chooses its
  // accelerated code from the rest of these bits.
  checks.check((getauxval(AT_HWCAP) & 3) == 3, "AT_HWCAP does not report FP and ASIMD");
#endif

  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int length = 0;
  checks.check(EVP_Digest("abc", 3, digest, &length, EVP_sha256(), nullptr) == 1 &&
                   hex(digest, length) ==
                       "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
               "SHA-256 of \"abc\"");
  checks.check(EVP_Digest("abc", 3, digest, &length, EVP_sha3_256(), nullptr) == 1 &&
                   hex(digest, length) ==
                       "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532",
               "SHA3-256 of \"abc\"");

  unsigned char first[32], second[32];
  checks.check(RAND_bytes(first, sizeof(first)) == 1 && RAND_bytes(second, sizeof(second)) == 1 &&
                   memcmp(first, second, sizeof(first)),
               "RAND_bytes");

  checks.check(sealAndOpen(EVP_aes_256_gcm()), "AES-256-GCM");
  checks.check(sealAndOpen(EVP_chacha20_poly1305()), "ChaCha20-Poly1305");
}

int connectTo(uint16_t port) {
  auto descriptor = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  inet_pton(AF_INET, kHost, &address.sin_addr);
  if (descriptor >= 0 &&
      connect(descriptor, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
    close(descriptor);
    return -1;
  }
  return descriptor;
}

// Connects to the fixture with `context` and checks its certificate against `host`, or against
// the fixture's address when `host` is null. On success, fetches `path` and returns the body.
bool fetch(SSL_CTX *context, uint16_t port, const char *host, const char *path, long &verified,
           std::string &body) {
  auto descriptor = connectTo(port);
  if (descriptor < 0) {
    verified = -1;
    return false;
  }

  auto *ssl = SSL_new(context);
  auto named = host ? SSL_set1_dnsname(ssl, host) == 1
                    : X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), kHost) == 1;
  auto okay = named && SSL_set_fd(ssl, descriptor) == 1 && SSL_connect(ssl) == 1;
  verified = SSL_get_verify_result(ssl);
  if (okay) {
    auto request = std::string("GET ") + path + " HTTP/1.1\r\nHost: " + kHost +
                   "\r\nConnection: close\r\n\r\n";
    okay = SSL_write(ssl, request.data(), static_cast<int>(request.size())) ==
           static_cast<int>(request.size());
    std::string response;
    char buffer[16384];
    int read;
    while (okay && (read = SSL_read(ssl, buffer, sizeof(buffer))) > 0) {
      response.append(buffer, static_cast<size_t>(read));
    }
    auto start = response.find("\r\n\r\n");
    okay = okay && response.starts_with("HTTP/1.1 200") && start != std::string::npos;
    if (okay) {
      body = response.substr(start + 4);
    }
    SSL_shutdown(ssl);
  }
  SSL_free(ssl);
  close(descriptor);
  return okay;
}

void secure(Checks &checks, uint16_t port) {
  auto *trusting = SSL_CTX_new(TLS_client_method());
  auto *empty = SSL_CTX_new(TLS_client_method());
  if (!checks.check(trusting && empty, "SSL_CTX_new")) {
    SSL_CTX_free(trusting);
    SSL_CTX_free(empty);
    return;
  }
  SSL_CTX_set_verify(trusting, SSL_VERIFY_PEER, nullptr);
  SSL_CTX_set_verify(empty, SSL_VERIFY_PEER, nullptr);
  checks.check(SSL_CTX_set_default_verify_paths(trusting) == 1, "the trust store did not load");

  long verified = 0;
  std::string body;
  checks.check(fetch(trusting, port, nullptr, "/hello", verified, body) && verified == X509_V_OK &&
                   body == "hello from the fixture\n",
               "fetching /hello over TLS");

  // A megabyte, which takes many records, against the pattern the fixture sends.
  auto fetched = fetch(trusting, port, nullptr, "/bytes/1048576", verified, body);
  auto matches = fetched && body.size() == 1048576;
  for (size_t index = 0; matches && index < body.size(); ++index) {
    matches = static_cast<unsigned char>(body[index]) == (index & 0xff);
  }
  checks.check(matches, "fetching a megabyte over TLS");

  checks.check(!fetch(trusting, port, "wrong.test", "/hello", verified, body) &&
                   verified == X509_V_ERR_HOSTNAME_MISMATCH,
               "a certificate for another name was accepted");
  checks.check(!fetch(empty, port, nullptr, "/hello", verified, body) &&
                   verified == X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY,
               "a certificate from an untrusted CA was accepted");

  SSL_CTX_free(trusting);
  SSL_CTX_free(empty);
}
} // namespace
} // namespace desktop::openssl_test

int useOpenSsl() {
  using namespace desktop::openssl_test;
  Checks checks;
  crypto(checks);

  // Only runs with a network attached, which is when tools/run.py starts the server and names its
  // port.
  auto port = desktop::base::commandLineOption("nethttps");
  if (port && !port->empty()) {
    secure(checks, static_cast<uint16_t>(strtoul(port->c_str(), nullptr, 10)));
  } else if (desktop::base::commandLineOption("nettest") == "required") {
    checks.check(false, "the run attached a network but named no HTTPS server");
  }
  return checks.failures;
}
