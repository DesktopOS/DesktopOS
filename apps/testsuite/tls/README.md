# Test TLS fixture

These files are a test fixture, not secrets. `server-key.pem` is published on purpose, so a
scanner that flags it as a leaked private key has found the fixture.

| File | What it is |
|---|---|
| [ca.pem](ca.pem) | The DesktopOS Test CA's certificate. Its private key is not in the repository. |
| [server.pem](server.pem) | The certificate the CA signed for `10.0.2.2` and `localhost` |
| [server-key.pem](server-key.pem) | That certificate's private key |

[tools/run.py](../../../tools/run.py) serves the suite's HTTPS fixture with `server.pem` and
`server-key.pem` on this machine's loopback, which the guest reaches at `10.0.2.2`. Test images
add `ca.pem` to the trust store so that the suite's OpenSSL and curl checks can verify that
server; production images do not trust it (see [ports/openssl](../../../ports/openssl/README.md)).
Because the key is public, anyone could serve that certificate, so a test image's trust in the CA
is only as safe as the network it runs on.
