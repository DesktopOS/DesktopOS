# OpenSSH port

DesktopOS builds [OpenSSH 10.6p2](https://www.openssh.com/portable.html) from the unmodified
submodule in `external/openssh`: `/Desktop/Tools/ssh`, `scp`, `sftp`, `ssh-add`, `ssh-keygen` and
`ssh-keyscan`, in test and production images on both architectures, and for the system's
[SSH server](../../services/ssh.md), the two programs that speak SSH and `sftp-server`.

```sh
keys generate github              # or ssh-keygen -t ed25519, then ssh-add
ssh user@example.com
scp notes.txt user@example.com:
sftp user@example.com
```

Keys, `known_hosts` and `config` are under `/Home/.ssh`, the home directory of the C library's
[one user](../../library/README.md#the-c-library). The system-wide configuration directory is
`/Desktop/Data/ssh`, which holds nothing, so only the user's `config` and the command line
configure ssh. ssh's default remote user is the local [user name](../../services/storage.md#the-user-name),
the user volume's label, so name the remote account (`user@host` or `-l`) only where it differs.

## What works

- **Sessions.** An interactive login gets a terminal on the far side: ssh puts the Terminal in raw
  mode, passes its `TERM` and size, and Ctrl-C reaches the remote program. A command given on the
  command line runs without one.
- **Host keys.** Unknown hosts are confirmed at the terminal (`/dev/tty`) and recorded, or
  learned under `StrictHostKeyChecking=accept-new`; a changed key is refused.
- **Keys.** `ssh-keygen` makes and reads keys, and ssh authenticates with them, from files or
  through the [key agent](../../services/keys.md), which holds them so that ssh never does. Passwords and
  other prompts are read from the terminal, as the host key confirmation is.
- **Copying.** `scp` (which uses the SFTP protocol, its default) and `sftp`, including `sftp -b`
  batches.

## What does not

The system has no `fork` or asynchronous signals, so everything built on them is missing or
fails when used. It has [local sockets](../../services/local-sockets.md),
so `ssh` can forward Unix-domain sockets named under `/tmp`.

- **No `sshd`**, whose listener and monitor fork, and no `ssh-keysign`. SshServer takes their place
  ([The server](#the-server)).
- **No `ssh-agent`.** The system's [key agent](../../services/keys.md) takes its place, on
  `/dev/ssh-agent`, which the desktop's `SSH_AUTH_SOCK` names; `ssh-add` adds keys to it.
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
  [terminal.md](../../services/terminal.md)).

## The server

SshLogin and SshSession are what upstream's `sshd-auth` and `sshd-session` are after its monitor has
forked: SshLogin takes a client through the key exchange and logging in, and SshSession has the
connection from then on. [services/ssh.md](../../services/ssh.md#the-programs) says what each may
do. Each has a `main` of its own in [server/](server) and links upstream's server sources but
those of `sshd` and the monitor.

- **The monitor's part.** [server.c](server/server.c) defines the `mm_` functions upstream's code
  asks the monitor with. They ask SshServer over a socket: to sign with this computer's key, whether
  a key may log in, and whether a signature is the client's. SshServer checks a signature with
  [verify.c](server/verify.c), which it links with libssh.
- **Handing over.** SshLogin sends the connection's state with `ssh_packet_get_state`, as upstream's
  does when it re-executes itself, and SshSession takes it up with `ssh_packet_set_state`.
- **Configuration.** It is text in `server.c`, in the language of `sshd_config`: public keys alone,
  ports forwarded, and nothing else: no agent, X11 or tunnel devices. No file is read. Diffie-Hellman
  groups of the server's choosing are off, since they come from a file of them.
- **Starting programs.** `openssh-port.py` rewrites the end of `session.c`. A command or shell
  starts with `posix_spawn`, on pipes or on a terminal of [its
  own](../../services/terminal.md#pseudoterminals) that it owns from the start. Its environment
  begins with SshSession's, and `PATH` has the applications' folders. There is no mail spool, login
  record, `~/.ssh/rc` or `~/.ssh/environment`.
- **Terminal output** has a carriage return put before each line feed, by a filter on the channel.
- **Terminals of others' programs.** [terminals.c](server/terminals.c) has SshServer start programs
  on [a second terminal](../../services/ssh.md#a-second-terminal), which
  [second.cpp](server/second.cpp) holds, and on a session's own for
  [`run`](../../services/ssh.md#run). `openssh-port.py` has `serverloop.c` wait for SshServer and those
  terminals beside the connection, and give what the client sends a channel to `terminals.c` before
  upstream's `channel_input_data` has it. While a second terminal is open the channel is without the
  descriptor it reads the shell's from.
- **Input.** The same call tells SshServer that a session is in use.

## Configuration

[config.h](config.h) takes the place of what upstream's configure would write. It began as
configure's output against the [SDK](../../library/sdk.md) and lost what the system does not
back, since configure only links when cross-compiling and a declared function can still be a
missing sysdep. Its paths put programs in `/Desktop/Tools` and the shell, for remote commands
started locally, at zsh.

[include/](include) holds the headers configure would write where the system lacks one
(`<sys/queue.h>`, `<sys/tree.h>` and `<glob.h>` point at upstream's own replacements; the rest
are empty), plus `<netinet/in_systm.h>`, which mlibc lacks and `includes.h` names
unconditionally.

## Build integration

[openssh-port.py](../../tools/openssh-port.py) reads each program's sources, libssh's and
openbsd-compat's from upstream's `Makefile.in` files when Meson configures, and writes four
upstream files with changes: `scp.c` and `sftp.c` start ssh with `posix_spawnp` on two pipes
rather than by forking, since the C library starts children through the Loader
([posix_spawn](../../library/README.md#the-c-library)), and `session.c` starts what a client asks
for the same way; `serverloop.c` is the server's too ([The server](#the-server)).

Each replacement checks that the text it replaces is there exactly once, so an upstream change
fails the build rather than quietly dropping a change. [meson.build](meson.build) compiles
libssh and openbsd-compat as upstream's two archives, and each program's own objects, with the
port's include directory ahead of the C library's (OpenSSH shadows `<glob.h>`). Programs link the
archives as archives (`program_link_archives` in the top-level `meson.build`), as upstream's do,
since several programs define functions libssh also has and expect theirs to win. Each links
`libcrypto.so` and `libz.so`. `xcrypt.c` and `auth-passwd.c` are left out: they are sshd's
passwords, over a `crypt` the C library lacks.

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
skips the connection checks. `useSshServer` tests the [server](../../services/ssh.md#testing).

The fixture's key is restricted to commands and SFTP, so the suite cannot test a terminal session.
Upstream's regression suite is not run.

## License

OpenSSH's license, installed as `/Desktop/Licenses/openssh` from
[LICENCE](../../external/openssh/LICENCE).
