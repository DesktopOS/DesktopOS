# OpenSSH port

DesktopOS builds the client half of [OpenSSH 10.6p1](https://www.openssh.com/portable.html)
from the unmodified submodule in `external/openssh`: `/Desktop/Apps/ssh`, `scp`, `sftp`,
`ssh-add`, `ssh-keygen` and `ssh-keyscan`, in test and production images on both architectures.

```sh
keys generate github              # or ssh-keygen -t ed25519, then ssh-add
ssh user@example.com
scp notes.txt user@example.com:
sftp user@example.com
```

Keys, `known_hosts` and `config` are under `/Home/.ssh`, the home directory of the C library's
[one user](../../library/README.md#the-c-library). The system-wide configuration directory is
`/Desktop/Data/ssh`, which holds nothing, so only the user's `config` and the command line
configure ssh. ssh's default remote user is the local user's name, `user`, so name the remote
account (`user@host` or `-l`).

## What works

- **Sessions.** An interactive login gets a terminal on the far side: ssh puts the Terminal in raw
  mode, passes its `TERM` and size, and Ctrl-C reaches the remote program. A command given on the
  command line runs without one.
- **Host keys.** Unknown hosts are confirmed at the terminal (`/dev/tty`) and recorded, or
  learned under `StrictHostKeyChecking=accept-new`; a changed key is refused.
- **Keys.** `ssh-keygen` makes and reads keys, and ssh authenticates with them, from files or
  through the [key agent](../../services/keys.md), which holds them so that ssh never does. Ed25519
  and ECDSA keys and public-key authentication are what the suite tests; passwords and other prompts are
  read from the terminal as the host key confirmation is, and are not tested.
- **Copying.** `scp` (which uses the SFTP protocol, its default) and `sftp`, including `sftp -b`
  batches.

## What does not

The system has no `fork` or asynchronous signals, so everything built on them is missing or
fails when used. It has [pseudoterminals](../../services/terminal.md#pseudoterminals), though
nothing here uses one yet. It has [local sockets](../../services/local-sockets.md),
so `ssh` can forward Unix-domain sockets named under `/tmp`, which has not been tried.

- **No server.** `sshd`, `sftp-server` and `ssh-keysign` are not built; `sshd` forks for privilege
  separation and for each session, and starts a session's shell with `forkpty`.
- **No `ssh-agent`.** The system's [key agent](../../services/keys.md) takes its place, on
  `/dev/ssh-agent`, which the desktop's `SSH_AUTH_SOCK` names; `ssh-add` adds keys to it.
  Agent forwarding (`ssh -A`) has not been tried.
- **Anything that forks**: `ProxyCommand` and `ProxyJump`, `LocalCommand`, `ssh -f`, and the
  askpass helper.
- **No connection sharing** (`ControlMaster`): a client sharing a connection passes its
  standard input, output and error to the master with `SCM_RIGHTS`, and the C library passes
  only local sockets and handle descriptors. `ControlPersist` forks as well.
- **No security keys or PKCS#11** (`-sk` key types, smart cards): both load providers with
  `dlopen` and reach devices through middleware the system lacks.
- **No SSHFP records** (`VerifyHostKeyDNS`): the network service's
  [resolver](../../services/network.md#name-resolution) answers address lookups only, so
  [getrrsetbyname.c](getrrsetbyname.c) reports none.
- **Window changes** reach the far side only when ssh happens to be reading the terminal as the
  Terminal reports one, since `SIGWINCH` is delivered only during terminal reads (see
  [terminal.md](../../services/terminal.md)). Not tested.
- **No file permissions.** Files carry no owner or mode, so OpenSSH's refusal of a private key or
  `config` that others could read is removed (below): there are no others.

## Configuration

[config.h](config.h) takes the place of what upstream's configure would write. It began as
configure's output against the [SDK](../../library/sdk.md) and lost what the system does not
back, since configure only links when cross-compiling and a declared function can still be a
missing sysdep. Its paths put programs in `/Desktop/Apps` and the shell, for remote commands
started locally, at zsh.

[include/](include) holds the headers configure would write where the system lacks one
(`<sys/queue.h>`, `<sys/tree.h>` and `<glob.h>` point at upstream's own replacements; the rest
are empty), plus `<netinet/in_systm.h>`, which mlibc lacks and `includes.h` names
unconditionally.

## Build integration

[openssh-port.py](../../tools/openssh-port.py) reads each program's sources, libssh's and
openbsd-compat's from upstream's `Makefile.in` files when Meson configures, and writes four
upstream files with changes:

- `scp.c` and `sftp.c` start ssh with `posix_spawnp` on two pipes rather than by forking, since
  the C library starts children through the Loader
  ([posix_spawn](../../library/README.md#the-c-library)).
- `authfile.c` and `readconf.c` skip the file mode checks on private keys and on the user's
  `config`, which upstream skips on Cygwin when the file system has no permission semantics.

Each replacement checks that the text it replaces is there exactly once, so an upstream change
fails the build rather than quietly dropping a change. [meson.build](meson.build) compiles
libssh and openbsd-compat as upstream's two archives, and each program's own objects, with the
port's include directory ahead of the C library's (OpenSSH shadows `<glob.h>`). Programs link the
archives as archives (`program_link_archives` in the top-level `meson.build`), as upstream's do,
since several programs define functions libssh also has and expect theirs to win. Each links
`libcrypto.so` and `libz.so`. `xcrypt.c` is left out: it is sshd's password hashing, over a
`crypt` the C library lacks.

## Validation

```sh
tools/run.py test aarch64 --headless
```

`useSsh` in [testsuite.cpp](../../apps/testsuite/testsuite.cpp) runs `ssh -V`, makes Ed25519 and
ECDSA keys with `ssh-keygen` and reads one back (`-l`, `-y`). With a network, it connects to the
host: `tools/run.py` (`start_ssh_server`) makes a host key and a client key for the run, serves
both from its HTTP fixture for the guest to fetch, and starts the host's own `sshd` in inetd mode
for each connection, as the host user, with only that client key authorized. The suite runs a
command, learns the host key under `accept-new` and connects again under strict checking, is
refused by a known-hosts file naming another key, copies 300 KB to the host and back with
`scp` and with `sftp -b`, and logs in once more with the client key added to the key agent by
`ssh-add` rather than named. `useKeyAgent` checks `ssh-add` against the agent. A host without `sshd`
skips the connection checks.

The fixture's key is restricted to commands and SFTP, so the suite cannot test a terminal session.
An interactive login to the same fixture without the restriction was checked by hand on aarch64
on 2026-10-05: the host key prompt, the default key in `/Home/.ssh`, the remote terminal's type
and size, and Ctrl-C. Upstream's regression suite is not run.

## License

OpenSSH's license, installed as `/Desktop/Licenses/openssh` from
[LICENCE](../../external/openssh/LICENCE).
