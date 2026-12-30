# SMB client

[user-include/smb](../user-include/smb) and [library/smb](smb) are a client for SMB 3.1.1, written
from Microsoft's specifications ([MS-SMB2], [MS-NLMP], [MS-SRVS]) as coroutines on one
[executor](executor.md). It is compiled into each program that speaks SMB rather than shared, and
knows nothing about pages or the namespace. SmbFs mounts shares through it
([services/smb.md](../services/smb.md)), and the `smb` command uses it directly.

It speaks to servers that speak SMB 3.1.1: Samba 4.3 and later, which Synology's DSM 7 is built
on, and Windows 10, 11 and Server 2016 and later.

[MS-SMB2]: https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-smb2/
[MS-NLMP]: https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-nlmp/
[MS-SRVS]: https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-srvs/

| | |
|---|---|
| [client.h](../user-include/smb/client.h) | Connections, sessions, shares and the commands |
| [crypto.h](../user-include/smb/crypto.h) | NTLMv2's hashing, key derivation, signing and encryption, through OpenSSL |
| [ntlm.h](../user-include/smb/ntlm.h) | The NTLM messages |
| [srvsvc.h](../user-include/smb/srvsvc.h) | The DCE/RPC that lists a server's shares |
| [url.h](../user-include/smb/url.h) | `smb://` URLs |
| [wire.h](../user-include/smb/wire.h), [status.h](../user-include/smb/status.h) | Encoding, the SMB2 header and NTSTATUS codes |

## Why a client of our own

The libraries considered were libsmb2 (C, LGPL-2.1-or-later), Samba's libsmbclient (GPL-3, with
GnuTLS, talloc, tevent, tdb, ldb and Kerberos behind it), smb-rs (Rust, MIT, built on tokio and
the `sspi` crate) and go-smb2 (Go, BSD-2). What they do well is the part the specifications define
exactly and give examples for: encoding, negotiation, NTLMv2, key derivation, signing and
encryption, for which OpenSSL, already in the system, has every primitive. What a file system
served through the pager needs is how requests live: many page fills in flight within the server's
credits, requests that wait indefinitely, reconnection that reopens handles, a login that waits on
the key agent part way through the handshake, and name lookup that does not block. libsmb2 runs
those through a state machine it owns, in which a lost connection ends the context, the NTLM step
is synchronous and `getaddrinfo` blocks; smb-rs runs them on tokio, behind a language boundary
nothing in the core system crosses; go-smb2 is in Go, which builds programs for the SDK and the ports
but not for the system's own build ([Go](../toolchain/README.md#go)).

## Connecting

`Connection::open` looks the host up through the network service's resolver, so the executor never
waits on a name, and tries each address it is given in turn with a nonblocking socket. It then
negotiates, offering SMB 3.1.1 alone:

- **Pre-authentication integrity** with SHA-512 and a random salt. Every NEGOTIATE and SESSION_SETUP
  message is hashed, and the keys derive from the hash, so a change to the negotiation made on the
  way makes the server's signature on the final session setup response fail to check.
- **Signing** with AES-128-GMAC, else AES-128-CMAC, which is what a server that names no algorithm
  uses. Signing is required, from both sides.
- **Encryption** with AES-128-GCM, AES-256-GCM, AES-128-CCM or AES-256-CCM, in that order of
  preference; the server chooses. A server that chooses none can still be used where nothing asks
  for encryption.

A server that answers with any other dialect is refused with `kDialectRefused`. Connecting and
negotiating together get 15 seconds.

## Logging on

A session logs on with NTLM's messages sent bare in SESSION_SETUP rather than wrapped in SPNEGO,
which Samba and Windows both accept. The client asks for NTLMv2's extended session security without
key exchange and sends no MIC: SMB 3.1.1's pre-authentication hash already covers every message
of the exchange. It adds a target name of `cifs/<host>` to the challenge's target information, as
Windows clients do. An `Authenticator` answers the challenge ([agent.h](../user-include/smb/agent.h)):
`AgentLogin` asks the key agent's `Keys.ntlm` ([services/keys.md](../services/keys.md#ntlm)), so the
password is never the client's, and `PasswordLogin` answers with a password it was given, as SmbFs
checks one a person typed. The agent and `PasswordLogin` compute the answer alike, with
`smb::answer` ([crypto.h](../user-include/smb/crypto.h)). A session the server logs on as a guest or anonymously, which cannot sign, is refused with
`kLogonFailure`.

## What is protected

- Every request is signed, except one that is encrypted, which the encryption authenticates.
- A request is encrypted when the session or the share says the server requires it, or when the
  caller asked for the share to be encrypted (`Session::connect`'s `encrypt`). Each nonce is a count
  that never repeats under one key, after a salt chosen when the connection is made.
- The answer to an encrypted request must arrive encrypted. On a session whose keys are known,
  every other response must be signed, except STATUS_PENDING's interim responses, which servers
  never sign, and the two endings servers send unsigned: `USER_SESSION_DELETED` and
  `NETWORK_SESSION_EXPIRED`. A response that fails these checks, or does not decrypt, ends the
  connection with `kInvalidSignature`.

## Requests

Requests go out one at a time under a lock, each charged one credit per 64 KB of the larger of
what it sends and what may come back, and each waits while the server has granted too few. The
client asks for credits until it holds 256. Replies are matched to requests by message identifier,
by a coroutine that reads the socket for as long as it is open, and a response chained after
another in one frame is taken apart. A request the server says it is working on (STATUS_PENDING)
waits as long as the server takes; any other unanswered after 60 seconds ends the connection with
`kIoTimeout`. The watch that enforces that runs only while such a request is outstanding, so an
idle connection costs no wakeups. `close()`, a lost socket or a failed check fails every request in
flight and every one after with the reason.

`Tree` offers CREATE, CLOSE, READ, WRITE, FLUSH, QUERY_DIRECTORY (`FileIdFullDirectoryInformation`,
so each entry carries the server's file identifier), CHANGE_NOTIFY, the attributes from
`FileNetworkOpenInformation`, the file identifier from `FileInternalInformation`, free space from
`FileFsFullSizeInformation`, setting a length, times and attributes, a rename and a deletion with
SET_INFO, and FSCTLs. A READ answers at most the server's largest read, and a WRITE takes at most
its largest write. `Session::shares` binds srvsvc on IPC$'s pipe of that name and calls
NetrShareEnum at level 1, reading the answer's fragments from the pipe until the last.

## Names

Paths here have `/` between names, which are backslashes on the wire. SMB refuses some characters
in a name or gives them a meaning of its own, as it does a backslash and the colon that names a
stream of a file, and this system's names may hold all but `/`. Those characters travel, and are
stored by the server, as the private-use ones macOS's client and Linux's store in their place, so
each sees the names the others gave (`toWirePath` in [wire.h](../user-include/smb/wire.h)):

| In a name here | On the server |
|---|---|
| `"` `*` `:` `<` `>` `?` `\` `\|` | U+F020 to U+F027 |
| A space that ends it | U+F028 |
| A period that ends it | U+F029 |
| U+0001 to U+001F | U+F001 to U+F01F |

A name a server's own programs gave such a character is listed as the server chooses, as Samba lists
it by a short name it makes up.

## Leases

Negotiation offers leasing and directory leasing, and `Connection::leasing()` and
`directoryLeasing()` say whether the server offered them back. An `Open` may ask for a lease
(`LeaseRequest`), sent as a version 2 lease context: the caller's key, the caching it wants, and the
key of its lease on the name's directory, which a change made through the open then does not break.
`Opened::lease` is what the server granted, none where it granted no lease. A lease break arrives
unasked and unsigned, since it belongs to no session; `Connection::onLeaseBreak`'s handler is given
each, from the coroutine reading the socket, and `Tree::acknowledge` answers one the server waits
on. Oplocks, the older form, are never asked for. A forged break could have SmbFs drop pages or
close handles it keeps, which costs it round trips and nothing more.

## The smb command

```sh
smb shares smb://andrew@nas.local             # the shares that hold files
smb ls smb://andrew@nas.local/Media/Films     # a directory
smb get smb://andrew@nas.local/Media/a.mkv a.mkv
smb info --encrypt smb://andrew@nas.local/Media   # what was negotiated, encrypting the share
```

[apps/smb/smb.cpp](../apps/smb/smb.cpp) logs on with the login the key agent keeps for the host and
user, and says so when there is none. `smb logon [--remember] smb://andrew@nas.local` reads a
password from standard input and has SmbFs log on with it and, once the server accepts it, the
agent keep it, for the session or, remembered, in its store
([services/smb.md](../services/smb.md#logging-on)); `keys keep-password` keeps one unchecked. A
user of a domain is written `DOMAIN;andrew` in the URL. Its manifest gives it `keys:ntlm`,
`network:local` and `network:internet`, which looking a name up needs, and `smb`, the service
through which `smb connect`, `smb disconnect`, `smb mounts` and `smb logon` ask SmbFs
([services/smb.md](../services/smb.md)).

## Limitations

- No compound requests, oplocks, durable handles, DFS referrals, multichannel, compression or SMB
  over QUIC. A lost connection is not connected again here; SmbFs connects afresh
  ([services/smb.md](../services/smb.md#lost-connections)).
- No Kerberos, since nothing in the system speaks it, so a server that refuses NTLM cannot be
  reached.
- A READ's data is copied out of the received message rather than into the caller's pages.
- A frame is read whole before it is decrypted, so one session's large reads use as much memory
  as they are long.

## Tests

`smb-test` checks the encoding on the build machine: the header, UTF-16, names, the NTLM messages
against [MS-NLMP] 4.2.4's example, URLs and the share listing's PDUs. The suite's `useSmbVectors`
checks NTLMv2 against the same example, and the pre-authentication hash, keys, CMAC signatures and
the encryption of both ciphers' examples against Microsoft's Open Specifications blog
([testsuite/smbvectors.h](../apps/testsuite/smbvectors.h)); GMAC has no published example. `useSmb`
runs the `smb` command against Samba, which `tools/run.py` starts when it is installed (Homebrew's
`samba`, or Ubuntu's `samba` and `smbclient`), with a share that signs and one that demands
encryption, and skips without it: the shares, directories, a file read in four pieces, AES-128-GCM
negotiated and signing with GMAC (CMAC from Samba 4.25.3, which no longer offers GMAC), encryption
asked for and demanded, and the messages for a wrong password, a login not kept, and a missing share
and file.
