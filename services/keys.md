# The key agent

The KeyAgent service keeps the person's SSH keys and signs with them for programs, so that no
program holds a key itself: a program asks for a signature and gets one, and a confined program can
be given the use of one key without being able to read it or any other. OpenSSH and Git reach it
through the ssh-agent protocol on `/dev/ssh-agent`, unchanged; the `keys` command and other system
programs through the `Keys` interface, [keys.capnp](keys/keys.capnp). It keeps passwords too, for
Git's and curl's logins, which it gives only to the programs their scopes name
([Passwords](#passwords)), and secrets that applications encrypt what they keep with, each given only
to its own application ([Secrets](#secrets)). It makes key pairs for applications too, which it uses
for them and never gives ([Application keys](#application-keys)). For SMB it computes the logon
itself, so the password stays with it ([NTLM](#ntlm)).

[keys.cpp](keys/keys.cpp) is the service, [agent.cpp](keys/agent.cpp) the protocol,
[keeper.cpp](keys/keeper.cpp) the keys it holds, [sshkey.cpp](keys/sshkey.cpp) the SSH keys' wire
format and signing, and [applicationkey.cpp](keys/applicationkey.cpp) the applications' keys, both
through OpenSSL.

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
| `keys:password` | Being given the password for any login, and keeping one for a login none is kept for |
| `keys:password/<host>` | The same, for logins to `<host>`, its name without the port |
| `keys:ntlm` | Logging on to an SMB server with any login's password, which the agent uses and never gives ([NTLM](#ntlm)) |
| `keys:ntlm/<host>` | The same, for logins to `<host>` |
| `keys:manage` | Adding, making, removing and renaming keys, keeping, replacing and forgetting passwords, forgetting applications' secrets and keys, and listing them all |
| `keys:wireless` | Having, keeping and forgetting the Wi-Fi networks' keys, which only the wireless service declares |
| `keys:bluetooth` | Having, keeping and forgetting the Bluetooth bonds, which only the bluetooth service declares |
| `keys:secret` | Being given the program's own secrets, which the agent makes for it |
| `keys:secret/<name>` | The same, for the one named `<name>` |
| `keys:own` | Having key pairs of the program's own made, and using, listing and removing them |

A scope holds the scopes below it, so `keys:ssh` holds `keys:ssh/github`. That is what lets a
program's manifest set a ceiling without knowing the person's keys: ssh, scp and sftp declare
`keys:ssh`, so ssh started under a [sandbox profile](../library/loader.md#sandbox-profiles) naming
`keys:ssh/github` has that one key, and ssh started from a full-access terminal has them all.

- **Full access** carries `keys:ssh`, `keys:password`, `keys:ntlm`, `keys:manage`,
  `keys:secret` and `keys:own` (`kFullAccess` in [manifest.h](loader/manifest.h)), as any program run by
  the person can use and change what `ssh-agent` or a keychain holds on another system, but not
  `keys:wireless` or `keys:bluetooth`.
- **Installed bundles** may declare `keys:ssh`, `keys:password` and `keys:secret` and the scopes
  below them, and `keys:own`, which their [review sheet](policy.md#the-review-sheet) does not ask
  about, since the key sheet asks at each SSH key's and password's first use and the rest is the
  application's own, but not `keys:manage` or any other scope.
  Git declares `keys:ssh` and `keys:password`, so the ssh and the helper it starts have them.
- **Confined programs**, those in a sandbox with a private `/tmp` and opened applications, sign with
  a key or are given a password only once the person has allowed their sandbox to: the first use
  waits while the [Policy service](policy.md#keys) asks on the trusted path, and the answer is kept,
  listed on the Privacy page and forgotten from there. A key added with `ssh-add -c` asks at every
  use, whoever uses it. A program sharing the shared `/tmp` is not confined, since it can already
  reach the person's own programs' sockets there, and is not asked.
- **The default `Agent` profile** ([profiles.json](../apps/sandbox/profiles.json)) has `keys:ssh` and
  `keys:password`, and sees `/User/Apps` to read, so a coding agent can run the person's Git and ask
  to push with any key or password; the person chooses at its first push.

What a program is refused looks the same whether the key exists or not: a key no scope names is
missing from its list, and a signature with it fails like one with a key never held.

A program in a [remote session](../library/loader.md#remote-sessions) uses what it may without
asking, and is refused where a sheet would be shown ([policy.md](policy.md#remote-sessions)).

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
constraints and its private parts in the form the protocol adds them, in base64, each password
with its login, each Wi-Fi network's key, each Bluetooth bond, each secret with its
application and name, and both halves of each application's key with its application. The path is missing
from every [file view](files.md#file-views), however a view grants `/User`, and from the whole
namespace too for every program but the agent, the only one declaring `vfs:keys`, in `/User` and in
every mounted snapshot of it, so neither a
confined program nor one a person runs from a full-access terminal reads it, and no other program
needs to. A full-access program uses the keys through the agent as any other does, signing with
them and given passwords, but never has the private parts; it cannot reach the store another way
either, since full access opens no file system, partition or disk directly
([bounded launches](../library/loader.md#bounded-launches)). The agent reads the store when it
starts and writes it whenever what it keeps changes; it is the only writer, and a store changed
while it runs is not read again until it restarts. A store that is not there is looked for again at
each use until one is written, since the agent can start, for the wireless service at boot, before
the user volume holding it is mounted.

Once a password is set, the store is encrypted, whether or not the user volume is
([encryption-proposal.md](encryption-proposal.md#the-key-store)). The agent asks the
[Lock service](lock.md#the-key-store) for the key to encrypt it under (`Lock.storeKey`, which only
it may ask, under `lock:keys`), from its first connection on, and is answered once the person has
typed the password, at boot or at the lock screen, or set a first one; asked before the Lock service
has started, it waits for it, and with no user volume it gives up after a minute. From then on the
store is written as an object of one member, `sealed`: the store's own random key wrapped under the
Lock service's, and the store's JSON under its own, each AES-256-GCM with a nonce of its own, so a
change of password changes nothing in it ([keeper.cpp](keys/keeper.cpp)). A store in the clear is
written encrypted as soon as the key arrives. A store read encrypted before then holds nothing, and
every call, the ssh-agent protocol's included, waits until it is opened, so the wireless service at
boot waits for the person's password rather than finding no keys; nothing writes it meanwhile. One
that does not open under the key given, as after the person's record was made again, is moved
aside to `Keys.json.unread`, and the agent starts with none.

## Passwords

A password is kept for a login as Git's credential helper protocol describes one: a protocol, a
host with its port if the URL names one, a path, usually empty, and a user name. Asked for one, the
agent answers with the first login kept with the same protocol and host, ignoring case, the same
path or none, preferring the same, and the same user name if one was given (`findPassword` in
[store.cpp](keys/store.cpp)). Unlike a key, a password is given to the program, which has to send
it, so the scope and the person's answer are all that stand between a password and a confined
program that wants it; the key sheet says so.

- **Git** starts `git credential-desktop`, which its bundle's system configuration names
  (`credential.helper = desktop`), and which is
  [git-credential-desktop](../apps/keys/credential.cpp): `get` answers the login kept, `store`
  keeps what a person typed at Git's prompt, and `erase` forgets one Git found wrong. Its manifest
  gives it `keys:password` alone, and Git's bundle cannot be given `keys:manage`, so `store` keeps
  only a login none is kept for and `erase` is refused; a password that changed is replaced with
  `keys keep-password`.
- **curl** asks the same helper when `--netrc` (`-n`) finds no login in the netrc file, or there is
  none: libcurl's lookup is wrapped for that ([ports/curl](../ports/curl/README.md#logins)). A file
  named with `--netrc-file` is the only place asked.
- **Keeping one by hand**: `keys keep-password https://user@host` reads it from standard input,
  without echo on a terminal, and `keys logins` lists what is kept, without the passwords.
- **For the session alone**: a password kept with `Keys.keepPassword`'s `session` is held in the
  agent's memory until it ends, never written to the store, and answers for its login before one
  the store keeps; keeping one in the store forgets the session's, and forgetting a login forgets
  both. `keys logins` marks it `(this session)`. SmbFs keeps what a person typed this way unless
  they ask for it to be remembered ([smb.md](smb.md#logging-on)).

A login's fields cannot hold a line break, which Git's protocol could not carry, and a scope names a
host without its port, since a scope cannot hold a colon: `keys:password/example.com` covers
`example.com:8443`.

## NTLM

An SMB server asks the client to prove it knows a password by answering a challenge with NTLMv2
([MS-NLMP](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-nlmp/) 3.3.2).
`Keys.ntlm` computes that answer with the password kept for the login, as signing does for a key, so
the program logging on never has the password: it sends the server's challenge and target
information and is given the user name and domain to name, the two responses, and the session key,
which its signing and encryption keys derive from and which is good for that session alone. SMB
logins are kept as any other, with protocol `smb`, the host with its port if not 445, no path and
the user name, `DOMAIN\USER` for a user of a domain, which is how [library/smb](../library/smb.md)
and the `smb` command name them:

```sh
keys keep-password smb://andrew@nas.local
```

A caller with `keys:password` for the host may have the answer as well as the password, so either
scope allows it. A confined caller's first use of a login asks the person, as for a password.
`keys:ntlm` itself, or `keys:ntlm/<host>`, also allows keeping an SMB login's password and
replacing one kept, for the session or in the store: whoever holds it can log on with the login
already but never read it, and SmbFs keeps what a person typed once the server accepted it. No
bundle may declare the scope. The
response is dated with the challenge's timestamp where it has one, and its LMv2 half is then left
empty, as [MS-NLMP] 3.1.5.1.2 has a client do. The user name is uppercased in ASCII only, so a name
with other letters in another case fails where Windows would match it.

## Secrets

An application can have the agent keep a secret for it, to encrypt what it keeps with: 32 random
bytes, a key for AES-256, that the agent makes the first time the application asks for one by a name
(`Keys.secret`), from `getentropy`, and gives it from then on. Chromium keeps its saved passwords
and cookies encrypted with one, and Tailscale its state. The secret is kept for the application as
the Loader names it to the agent, so a program asks only for its own, by name alone, and another
application asking for the same name is given a different one. That is why nothing asks the person,
as the key sheet does for a key: no program can name another's secret.

- **Who keeps one.** Only an application, as the Loader tells the agent with the connection
  (Provider.connect's `kept`): one of the system's programs but a tool, which the Loader names by
  its catalog name, or the program of a bundle installed in `/User/Apps`, named by its path
  ([installed bundles](../library/loader.md#installed-bundles)), as the Loader starts it or opened
  as itself. Any other program is refused (`kAccessDenied`): one elsewhere is whatever was last
  written at its path, and one another program started is that program's to drive, with the
  arguments, environment and debugger it chose, so a terminal cannot start Chromium to be handed
  its secret.
- **Wherever it is opened.** A secret goes with the application, not the sandbox, so Chromium has
  the same one however it is opened. What bounds it is the scope: an application whose manifest
  names `keys:secret/<name>` has only that one.
- **Kept before it is given.** A new secret is given only once the store holds it. If the store
  cannot be written, the request fails (`kUnexpected`) and nothing is kept, since what the
  application encrypted with a secret the agent then lost could never be read again.
- **Forgetting.** `keys secrets` lists every secret, by its application and name, without the
  secret, and `keys forget-secret APPLICATION NAME` forgets one, both with `keys:manage`. What its
  application encrypted with it cannot then be read, and the next time it asks it is given a new one.
  Removing a bundle does not forget its secrets.

A secret is given to the program, unlike a key, since an application encrypts with it in its own
processes; it protects what the application keeps from a program that can read the files but cannot
ask the agent as the application. It is in the store as the keys are, so it protects nothing from a
program that can read the store ([Limitations](#limitations)).

## Application keys

An application can have the agent make it a key pair and use it for the application, so the private
half is never in the application's memory or files: `Keys.makeApplicationKey` answers the public
half, which names the key from then on. Tailscale has its machine key and its Tailnet Lock key here.

| Type | What the agent does with it |
|---|---|
| Ed25519 | `Keys.sign` signs the bytes it is given (RFC 8032) |
| X25519 | `Keys.agree` answers what the key and another party's public key agree on (RFC 7748), which the application derives its keys from |

Who has one is as for a [secret](#secrets): only an application with an identity of its own, as the
Loader starts it or opened as itself. Any other program is refused (`kAccessDenied`), and a key is
found only for the application it was made for, so nothing asks the person. Keys, signatures and
shared secrets are the raw bytes the RFCs give them.

What this protects is the key, not its use. A program that takes over the application can sign and
agree as it for as long as it runs there, but cannot take the key away to use elsewhere or later.

- **Kept before it is given**, as a secret is: a key that could not be written to the store is not
  made.
- **Found by its public half.** An application notes that in what it keeps. One that stops between
  making a key and noting it has a key it does not know of, so `Keys.applicationKeys` lists an
  application's own, and `Keys.removeApplicationKey` forgets one. The label given with a key only
  says in the list what it is for. An application has at most 64 (`kMostApplicationKeys`).
- **Forgetting.** `keys application-keys` lists every application's, and `keys
  forget-application-key APPLICATION KEY` forgets one by its public half, both with `keys:manage`.
  Nothing can use a forgotten key again. Removing a bundle does not forget its keys.

The keys are in the store, which the agent reads into its own memory: they are not in the TPM or
other hardware, and nothing may tell another party that they are.

## Wi-Fi keys

The agent keeps each Wi-Fi network's pairwise master key, by the network's name, for the
[wireless service](../drivers/wireless.md#secrets), the one program whose manifest declares
`keys:wireless`: it takes them all with `Keys.wirelessKeys` and keeps or forgets one as it joins or
forgets a network. No bundle may declare the scope, and full access does not carry it, so a program
the person runs reaches a network's key only by being started with a restriction naming it, as
anything a full-access program starts can be. A network's name is bytes, kept in hexadecimal like
the key.

## Bluetooth bonds

The agent keeps each Bluetooth bond for the
[bluetooth service](../drivers/bluetooth.md#mechanism-in-the-driver-policy-in-a-bluetooth-service),
the one program whose manifest declares `keys:bluetooth`: it takes them all with
`Keys.bluetoothBonds`, and keeps or forgets one as a controller bonds with a device or the person
forgets it. A bond is kept by its controller's address and its peer's identity address, and holds
what the service gives: the driver's `BluetoothBond`, as one Cap'n Proto message, with the peer's
long-term keys and identity resolving key. The agent keeps it unread, in hexadecimal. As with
`keys:wireless`, no bundle may declare the scope and full access does not carry it.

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
without it. A message is at most 256 KB, OpenSSH's limit, and a connection sending more, or a
length of zero, is closed.

## The keys command

```sh
keys                               # the keys this program may use: name, size, type, fingerprint
keys generate github               # a new Ed25519 key, made in the agent; prints its public half
keys generate work rsa 4096        # or ecdsa, ecdsa-p384, ecdsa-p521, rsa [bits]
keys public github                 # the authorized_keys line for a server
keys rename github personal
keys remove personal
keys keep-password https://andrew@github.com   # then the token, on standard input
keys logins
keys forget-password https://andrew@github.com
keys secrets                       # application, name and when it was made, never the secret
keys forget-secret /User/Apps/Chromium/Chromium safe-storage
keys application-keys              # application, label, type, when it was made and the public half
keys forget-application-key /User/Apps/tailscale/tailscale <public half>
```

A key made with `generate` never exists outside the agent. `ssh-add` adds one from a file, which then
need not be kept: the agent holds it from then on. [apps/keys/keys.cpp](../apps/keys/keys.cpp) is the
command; its manifest gives it `keys:ssh` and `keys:manage`, so it can keep passwords only where
it was started with full access.

## Limitations

- **In the clear without a password.** With no password set the store is hidden, not encrypted,
  so the disk read from another system, or the user volume mounted elsewhere, gives it away.
  Hidden, it is still within reach of what the system trusts: a service attaching sources to the
  namespace and the Loader see the whole namespace. Encrypted, its key is in the Lock service's
  memory and the agent's while the session runs.
- **Lifetimes end late.** A key given a lifetime is forgotten the next time the agent is asked
  anything after it ends, not at that moment, and is never used after it.
- **Forwarded requests are the local ssh's.** With agent forwarding (`ssh -A`), requests from a
  remote host reach the agent as the local ssh's, with its scopes.

## Tests

The suite's `useKeyAgent` ([testsuite.cpp](../apps/testsuite/testsuite.cpp)) finds `/dev/ssh-agent`
a socket; makes keys of each type through the `Keys` interface and has `ssh-add -T` check a signature
from each against its public half; adds a key from a file with `ssh-add`, renames and removes it;
and starts AccessProbe under restrictions to check that a scope naming one key reaches only it, that
a program without `keys` cannot connect, and that a sandboxed one signs as the answers it writes for
the Policy service say, which the service's list then shows and forgets. It keeps a password,
has `git-credential-desktop get` answer with it, gives it to a scope naming its host and not to one
naming another, and to a sandbox allowed it, and logs in to the HTTP fixture's `/login` with
`curl --netrc`. Git's helper, from a full-access terminal and from the `Agent` sandbox after Allow
on the sheet, was checked by hand with `git credential fill` on aarch64 on 2026-10-30. AccessProbe,
given every other `keys` scope, is refused the Wi-Fi keys. The suite has the agent make secrets for
itself, and checks that asking again gives the same one, that AccessProbe's of the same name is
another, that a scope naming one secret reaches only it and that a forgotten one is made anew. It has
the agent make keys for itself, verifies a signature and agrees on a secret with libcrypto on the
other side, and checks that a key does only what its type does, that AccessProbe finds no key of the
suite's, that a bundle without `keys:own` and a program another started are refused, and that a
removed key is gone. And `useWirelessService` checks that a
key written into `system.wireless` is moved to the agent and joins its network. `useSsh` logs in to the
host's sshd with the client key held by the agent, and `useSmb` logs the `smb` command on to the
build machine's Samba with `Keys.ntlm` and a kept login, and with a wrong one and none.
`useSmbVectors` checks the NTLMv2 hashing the agent uses against [MS-NLMP]'s example. The `key store` host test checks names and the
store's records, secrets and applications' keys among them.
