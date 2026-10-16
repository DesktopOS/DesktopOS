# OpenSSL port

DesktopOS builds [OpenSSL 3.5.9](https://github.com/openssl/openssl/releases/tag/openssl-3.5.9),
the 3.5 long-term support release, from the unmodified submodule in `external/openssl`, into
`/Desktop/Libraries/libcrypto.so`, `/Desktop/Libraries/libssl.so` and the `/Desktop/Apps/openssl`
command, in test and production images on both architectures.

```sh
openssl version -a
openssl dgst -sha256 /Desktop/Data/ssl/cert.pem
openssl s_client -connect example.com:443 -brief </dev/null
```

## Configuration

`OPENSSLDIR` is `/Desktop/Data/ssl`. It holds:

- `cert.pem`, the default trust store: [cacert.pem](cacert.pem), Mozilla's root certificates as
  curl distributes them ([caextract](https://curl.se/docs/caextract.html); the file's header
  gives the date of Mozilla's data). Test images append the suite's
  [test CA](../../apps/testsuite/tls/ca.pem), which signs the certificate of the HTTPS fixture
  `tools/run.py` serves; production images do not trust it. There is no `certs/` directory of
  hashed links, and nothing adds a root at run time. Mozilla's data is under the MPL 2.0, which
  [cacert.pem.license](cacert.pem.license) says, installed as `/Desktop/Licenses/ca-certificates`.
- `openssl.cnf`, upstream's [apps/openssl.cnf](../../external/openssl/apps/openssl.cnf).

To update the trust store, replace `cacert.pem` with the current file from curl and check it
against the `cacert.pem.sha256` published beside it.

The configuration is upstream's `linux-aarch64` or `linux-x86_64` target with these changes,
listed in [openssl-port.py](../../tools/openssl-port.py):

| Option | Why |
|---|---|
| `no-module`, `no-engine`, `no-dso` | The default and legacy providers are built into libcrypto; nothing is loaded at run time. |
| `no-async` | Async jobs use `makecontext`/`swapcontext`, which mlibc leaves unimplemented. |
| `no-secure-memory` | The secure heap needs `mlock`, which has no sysdep here. |
| `no-afalgeng`, `no-devcryptoeng`, `no-ktls` | Linux kernel interfaces. |
| `no-quic` | Nothing uses it yet. |
| `--with-rand-seed=getrandom` | Seeding calls `getentropy`, which the C library answers from the [kernel generator](../../kernel/random.md). OpenSSL does not fall back to reading `/dev/urandom`. |

On aarch64, `crypto/armcap.c` is compiled with `OSSL_IMPLEMENT_GETAUXVAL`, so OpenSSL reads the
instruction set extensions from `AT_HWCAP` and `AT_HWCAP2`, which the kernel derives from the ID
registers and the Loader passes to every process (see
[processorCapabilities](../../kernel/include/kernel/processor.h)). Without it, OpenSSL executes
each candidate instruction under a `SIGILL` handler, and nothing delivers `SIGILL`. `AT_HWCAP_CPUID`
is never reported, so OpenSSL does not read `MIDR_EL1` either. On x86-64 it uses `CPUID` itself.

## Build integration

OpenSSL's build is Perl: `Configure` writes a Makefile with a rule per object.
[openssl-port.py](../../tools/openssl-port.py) runs `Configure` for the target, out of tree in
`ports/openssl/configured` under the build directory, when Meson configures, and again only when
the release, the options or the tool change. It has `make` generate the headers, the perlasm
assembly, a few C files and the version scripts, then reads each library's objects and the
include directories and definitions each object's rule names. [meson.build](meson.build) compiles
them with the target's compiler and flags, one archive per distinct set of flags, and
[library/openssl](../../library/openssl/meson.build) links the libraries with OpenSSL's own
version scripts, so each exports exactly what upstream's shared build does. The build machine
needs `perl` and `make`, which macOS includes.

[curl](../curl/README.md) and Python's `_ssl` and `_hashlib` modules link the libraries.
The [SDK](../../library/sdk.md) exports the public headers as `<openssl/...>` and the
`libcrypto`, `libssl` and `openssl` pkg-config packages.

## Validation

```sh
tools/run.py test aarch64 --headless
```

`useOpenSsl` in [apps/testsuite/openssl.cpp](../../apps/testsuite/openssl.cpp) checks the
version and `OPENSSLDIR`, SHA-256 and SHA3-256 known answers, `RAND_bytes`, AES-256-GCM and
ChaCha20-Poly1305 round trips with a tampered tag rejected, and on aarch64 that `AT_HWCAP`
reports FP and ASIMD. With a network attached it fetches from the HTTPS fixture over TLS,
verified through the default trust store, including a megabyte; a certificate for another name
and a context without the trust store must both fail verification. `useOpenSslProgram` runs
`openssl version`, `dgst` and `list`. Upstream's own test suite is not run.

## License

Apache License 2.0, installed as `/Desktop/Licenses/openssl` from
[LICENSE.txt](../../external/openssl/LICENSE.txt).
