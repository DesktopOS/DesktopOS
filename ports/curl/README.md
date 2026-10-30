# curl port

DesktopOS builds [curl 8.22.0](https://github.com/curl/curl/releases/tag/curl-8_22_0) from the
unmodified submodule in `external/curl`, into `/Desktop/Libraries/libcurl.so` and the
`/Desktop/Apps/curl` command, in test and production images on both architectures. One change is
made to libcurl, for [logins](#logins).

```sh
curl -sS https://example.com/
curl -LO https://example.com/file.tar.gz
curl --version
```

`curl --version` reports `8.22.0-DEV`: a git checkout carries the suffix, which upstream's
release script removes from tarballs.

## Configuration

[curl_config.h](curl_config.h) takes the place of what upstream's configure or CMake would
write. It enables only what the system backs, since a function mlibc declares can still be a
missing sysdep that aborts:

- **TLS** is the system's [OpenSSL](../openssl/README.md), verifying against
  `/Desktop/Data/ssl/cert.pem`, the same trust store OpenSSL itself uses.
- **Compression** is the system [zlib](../zlib/README.md), [brotli](../brotli/README.md) and
  [zstd](../zstd/README.md) (`--compressed`, `Content-Encoding` of `gzip`, `deflate`, `br` and
  `zstd`).
- **Name resolution** is the threaded resolver: `getaddrinfo` on a thread per lookup, which asks
  the network service's [resolver](../../services/network.md#name-resolution), so a lookup can
  time out.
- **Wakeups** use a nonblocking pipe ([files](../../services/files.md)), which curl prefers
  to `socketpair`; there is no `eventfd`.
- **Unix-domain sockets** are the system's [local sockets](../../services/local-sockets.md), so
  `--unix-socket` reaches a server listening on a name under `/tmp`. `--abstract-unix-socket`
  fails, since abstract names are refused.
- **Protocols** are HTTP and HTTPS (HTTP/1.1, with WebSockets), FILE, FTP and FTPS, and the other
  plain-socket ones (DICT, GOPHER, IMAP, POP3, SMTP, TELNET, TFTP). LDAP, RTSP, MQTT, SMB and
  IPFS are configured out, as are Kerberos and SPNEGO, which need libraries the system lacks.
  There is no HTTP/2 (nghttp2), HTTP/3, IDN or public suffix list.
- **The manual** is not built in; `curl --manual` says so. `curl --help` works.

The library exports only what upstream marks `CURL_EXTERN`. The tool compiles the `curlx`
helpers itself, as upstream's build does, since the library hides them.

## Logins

`--netrc` (`-n`) takes a login from the netrc file, and then, for a host the file has no login for
or when there is no file, from the [key agent](../../services/keys.md#passwords), which keeps the
logins Git's credential helper keeps:

```sh
keys keep-password https://andrew@api.example.com      # the token, on standard input
curl -n https://api.example.com/user
```

libcurl starts `/Desktop/Apps/git-credential-desktop get`, writes it the URL's protocol and host,
with the port where it is not the scheme's own, and the user name if the URL gives one, and takes
the user name and password it answers ([netrc-agent.c](netrc-agent.c)). A file named with
`--netrc-file` is the only place asked. curl's manifest declares `keys:password`, so the helper has
it too, as far as whatever started curl reaches; from a sandbox the person is asked first.
Upstream's lookup, `Curl_netrc_scan` in `lib/netrc.c`, is compiled from a copy under another name,
and `netrc-agent.c` defines `Curl_netrc_scan` around it.

## Build integration

[curl-port.py](../../tools/curl-port.py) reads the library's and the tool's source lists from
upstream's `lib/Makefile.inc` and `src/Makefile.inc` when Meson configures, and writes the two
files the tool's build generates when the manual and an embedded CA bundle are off, and the copy of
`lib/netrc.c` with its lookup renamed, which it leaves out of the library's list. The rename checks
that the definition it replaces is there exactly once, so an upstream change fails the build rather
than quietly dropping the key agent.
[meson.build](meson.build) compiles libcurl as one archive with hidden visibility and the tool
as a program, and [library/curl](../../library/curl/meson.build) links `libcurl.so` against
`libssl.so`, `libcrypto.so` and `libz.so`. The [SDK](../../library/sdk.md) exports
`<curl/...>` and the `libcurl` pkg-config package.

## Validation

```sh
tools/run.py test aarch64 --headless
```

`useCurl` in [testsuite.cpp](../../apps/testsuite/testsuite.cpp) checks `curl --version` and a
fetch with `--unix-socket` from a server Python runs in `/tmp`, then,
with a network attached, fetches from the HTTP and HTTPS fixtures `tools/run.py` serves on the
host (`FixtureHandler`): a page over both, a redirect, a compressed body, a POST, a 404, four
megabytes to a file, and a certificate for another name refused with exit status 60. The HTTPS
fixture's certificate comes from the suite's test CA, which only test images trust. `useKeyAgent`
logs in to the fixture's `/login` with `--netrc` and a login kept in the key agent. Upstream's
test suite is not run.

## License

The curl license, installed as `/Desktop/Licenses/curl` from
[COPYING](../../external/curl/COPYING).
