# The key agent

The KeyAgent service keeps the person's SSH keys and signs with them for programs, so that no
program holds a key itself: a program asks for a signature and gets one, and a confined program can
be given the use of one key without being able to read it or any other. OpenSSH and Git reach it
through the ssh-agent protocol on `/dev/ssh-agent`, unchanged; the `keys` command and other system
programs through the `Keys` interface, [keys.capnp](keys/keys.capnp).

[keys.cpp](keys/keys.cpp) is the service, [agent.cpp](keys/agent.cpp) the protocol,
[keeper.cpp](keys/keeper.cpp) the keys it holds and [sshkey.cpp](keys/sshkey.cpp) their wire format
and signing, through OpenSSL.

## Scopes

A program opens the `keys` service, and the scopes it was given there
([declared use](../library/loader.md#declared-use)) decide what it may do. The service identifies it
by the connection the Loader made, with the program's name and sandbox, never by anything in a
message.

| Scope | Allows |
|---|---|
| none | Opening the service, which signs with nothing and lists nothing |
| `keys:ssh` | Signing with every SSH key, and listing them |
| `keys:ssh/<name>` | Signing with the key named `<name>`, and listing it |
| `keys:manage` | Adding, making, removing and renaming keys, and listing every key |

A scope holds the scopes below it, so `keys:ssh` holds `keys:ssh/github`. That is what lets a
program's manifest set a ceiling without knowing the person's keys: ssh, scp and sftp declare
`keys:ssh`, so ssh started under a [sandbox profile](../library/loader.md#sandbox-profiles) naming
`keys:ssh/github` has that one key, and ssh started from a full-access terminal has them all.

- **Full access** carries `keys:ssh` and `keys:manage` (`kFullAccessScopes` in
  [manifest.h](loader/manifest.h)), as any program run by the person can use and change what
  `ssh-agent` holds on another system.
- **Installed bundles** may declare `keys:ssh` or `keys:ssh/<name>`, which their
  [review sheet](policy.md#the-review-sheet) lists, but not `keys:manage` or any other scope.
- **Confined programs**, those in a sandbox with a private `/tmp` and opened applications, sign with
  a key only once the person has allowed their sandbox to: the first use waits while the
  [Policy service](policy.md#keys) asks on the trusted path, and the answer is kept, listed on the
  Privacy page and forgotten from there. A key added with `ssh-add -c` asks at every use, whoever
  uses it. A program sharing the shared `/tmp` is not confined, since it can already reach the
  person's own programs' sockets there, and is not asked.
- **The default `Agent` profile** ([profiles.json](../apps/sandbox/profiles.json)) has `keys:ssh`, so
  a coding agent can ask to push with any key, and the person chooses at its first push.

What a program is refused looks the same whether the key exists or not: a key no scope names is
missing from its list, and a signature with it fails like one with a key never held.

## Names

A key's name is how scopes and the `keys` command name it, and what the protocol gives as its
comment: 1 to 64 letters, digits and `.`, `_`, `-`, `+` and `@`, not starting with `.` or `-`, so
that it can be written in a scope and on a command line. Names are compared ignoring case.
A key added through the protocol, as `ssh-add` adds one, is named from its comment: the comment
itself if it is a name, or else its last path component with anything a name may not hold replaced,
and `key` if nothing is left, with `-2`, `-3` and so on added to a name in use. `keys rename` names it
otherwise; a scope naming the old name then names nothing. [store.cpp](keys/store.cpp) holds the
rules.

## The store

The keys are kept in `/User/State/KeyAgent/Keys.json`: each key's name, when it was added, its
constraints and its private parts in the form the protocol adds them, in base64. The path is missing
from every [file view](files.md#file-views), however a view grants `/User`, so no sandboxed program
or opened application can read it, and no other program needs to. The agent reads the store when it
starts and writes it whenever a key is added, removed or renamed; it is the only writer, and a store
changed while it runs is not read again until it restarts.

## The ssh-agent protocol

`/dev/ssh-agent` is a [service socket](local-sockets.md#service-sockets): connecting to it opens the
`keys` service with the facet `ssh-agent`, as the connecting program, so the agent knows who is
asking, and the connection speaks the protocol of
[draft-ietf-sshm-ssh-agent](https://datatracker.ietf.org/doc/draft-ietf-sshm-ssh-agent/). The
desktop's environment sets `SSH_AUTH_SOCK=/dev/ssh-agent`, so ssh, ssh-add and anything else that
looks there find it. A program that cannot see `/dev`, or was not given `keys`, cannot connect
(`EACCES`).

| Message | Answer |
|---|---|
| Request identities | The keys the caller may sign with, each with its name as its comment |
| Sign | A signature with the key whose public blob is named: Ed25519, ECDSA on P-256, P-384 or P-521, or RSA with SHA-512, SHA-256 or SHA-1 as the request's flags ask |
| Add identity, constrained or not | With `keys:manage`, the key kept, or a key already held given the new constraints: a lifetime (`ssh-add -t`) and confirmation (`ssh-add -c`) |
| Remove identity, remove all | With `keys:manage`, the key, or every key, forgotten |
| The `query` extension | The extensions answered, which is only itself |

Everything else fails: locking, smart cards and PKCS#11, certificates, security keys (`sk-` types),
DSA, OpenSSH's destination constraints (`ssh-add -h`), and its `session-bind@openssh.com`, which
only they use. A key that asks for a constraint the agent does not keep is refused rather than held
without it. A message is at most 256 KiB, OpenSSH's limit, and a connection sending more, or a
length of zero, is closed.

## The keys command

```sh
keys                               # the keys this program may use: name, size, type, fingerprint
keys generate github               # a new Ed25519 key, made in the agent; prints its public half
keys generate work rsa 4096        # or ecdsa, ecdsa-p384, ecdsa-p521, rsa [bits]
keys public github                 # the authorized_keys line for a server
keys rename github personal
keys remove personal
```

A key made with `generate` never exists outside the agent. `ssh-add` adds one from a file, which then
need not be kept: the agent holds it from then on. [apps/keys/keys.cpp](../apps/keys/keys.cpp) is the
command; its manifest gives it `keys:ssh` and `keys:manage`.

## Limitations

- **Not encrypted.** The store is hidden from file views, not encrypted, so a program that sees the
  whole namespace, such as one run from a full-access terminal, can read it, as it could read keys
  in `~/.ssh`. Such a program can already start others with any scope, so hiding the store from it
  would protect nothing; encrypting it under a passphrase asked at the lock screen would.
- **Lifetimes end late.** A key given a lifetime is forgotten the next time the agent is asked
  anything after it ends, not at that moment, and is never used after it.
- **Agent forwarding** (`ssh -A`) has not been tried. Requests forwarded from a remote host would
  reach the agent as the local ssh's, with its scopes.

## Tests

The suite's `useKeyAgent` ([testsuite.cpp](../apps/testsuite/testsuite.cpp)) finds `/dev/ssh-agent`
a socket; makes keys of each type through the `Keys` interface and has `ssh-add -T` check a signature
from each against its public half; adds a key from a file with `ssh-add`, renames and removes it;
and starts AccessProbe under restrictions to check that a scope naming one key reaches only it, that
a program without `keys` cannot connect, and that a sandboxed one signs as the answers it writes for
the Policy service say, which the service's list then shows and forgets. `useSsh` logs in to the
host's sshd with the client key held by the agent. The `key store` host test checks names and the
store's records.
