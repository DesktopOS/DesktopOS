# Proposal: SMB shares

Status: proposal. Nothing speaks SMB yet. This describes how shares on other machines, such as a
Synology's or a Windows PC's, would be mounted under `/Volumes` beside local volumes, with their
logins kept by the [key agent](keys.md).

## Scope

- **Servers**: those speaking SMB 3.1.1: Samba 4.3 and later, which Synology's DSM 7 is built on,
  and Windows 10, 11 and Server 2016 and later. Older dialects are not offered. 3.1.1's
  pre-authentication integrity protects the negotiation from downgrade; 3.0 and 3.0.2 would need
  `FSCTL_VALIDATE_NEGOTIATE_INFO` instead, and nothing found so far needs them.
- **Logins**: NTLMv2 against the server's own accounts or a domain's. No Kerberos, since nothing
  in the system speaks it, so a server that refuses NTLM cannot be reached. No guest or anonymous
  sessions, which cannot sign, and which Windows 11 refuses by default.
- **Security**: every request signed, with AES-128-GMAC where the server offers it and
  AES-128-CMAC otherwise. Encryption whenever the server or the share asks for it, with
  AES-128-GCM, AES-256-GCM, AES-128-CCM or AES-256-CCM, and on every share for which the person
  asks for it.

## Why our own client

The libraries considered were libsmb2 (C, LGPL-2.1-or-later), Samba's libsmbclient (GPL-3, with
GnuTLS, talloc, tevent, tdb, ldb and Kerberos behind it), smb-rs (Rust, MIT, built on tokio and
the `sspi` crate) and go-smb2 (Go, BSD-2). What they do well is the part the specifications
([MS-SMB2], [MS-NLMP]) define exactly and give test vectors for: encoding, negotiation, NTLMv2,
key derivation, signing and encryption. OpenSSL, already in the system, provides every primitive
those need.

What a file system served through the pager needs is how requests live: many page fills in
flight at once within the server's credits, change notifications that wait indefinitely, lease
breaks acknowledged only after writeback, reconnection that reopens handles and replays what was
in flight, a login that waits on the key agent part way through the handshake, and name lookup
that does not block. libsmb2 runs all of these through a state machine it owns, in which a lost
connection ends the context, the NTLM step is synchronous and `getaddrinfo` blocks. smb-rs runs
them on tokio, which does not run here, behind a language boundary nothing in the core system
crosses. go-smb2 needs a port of Go's runtime. So the client is written here, in C++ on the
service's executor, from the specifications, with smb-rs (MIT) as a reference.

[MS-SMB2]: https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-smb2/
[MS-NLMP]: https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-nlmp/

## Shape

```text
Files, smb command ──Shares.connect──▶ SmbFs ◀──watch── VFS ──▶ /Volumes/<share>
                                         │
                       library/smb ──────┼──── Keys.ntlm ──▶ KeyAgent
                                         │
                        library/filesystem (pager, writeback, channels)
```

- **library/smb**: the protocol client. A connection per server and user, sessions, tree
  connects, and every command the file system uses, as coroutines on a `base::Executor`, over a
  socket it waits on through its readiness event. It knows nothing about pages or the namespace,
  so the `smb` command uses it too.
- **SmbFs** (`services/smbfs`): a file system service whose format is `smb`, serving shares
  through the same `library/filesystem` volume code as desktopfs and FAT, so mapping, write
  grants, writeback, local byte-range locks, removal of open files and file views work as they
  do there. It also serves `Shares`: connect, disconnect, list a server's shares, and watch which
  shares are connected.
- **VFS**: watches `SmbFs`'s connected shares as it watches the partition registry, so a share
  arrives at `/Volumes/<share>` and leaves as a removed disk does, and the VFS remains the one
  writer of the mount table. Two shares of one name are qualified by server, as in `Media (nas)`.
- **Key agent**: keeps SMB logins in its password store, with protocol `smb`, and computes
  NTLMv2 for `SmbFs` (`Keys.ntlm`, under a scope only `SmbFs` declares), so no saved password
  leaves it. It returns the AUTHENTICATE message, with key exchange and a MIC, and the session
  key, which is good for that session alone.

Connecting needs a scope that full access carries and Files and Settings declare, and that
bundles cannot, so a confined program cannot mount a share with the person's saved login. What a
share holds is then reached through `/Volumes` like any volume, within each program's file view.

## Files on a share

| | On a share |
|---|---|
| Inode | The server's file identifier; one made up for the mount's life where a server reports zero |
| Names | UTF-16 on the wire, UTF-8 here, matched ignoring case as the servers do; a name Windows forbids is `kBadFormat` |
| Modes | No POSIX modes: 0755, or 0555 for a file with the read-only attribute, which `chmod` sets and clears from the owner's write bit, as FAT does |
| Times | Last write time, to the second |
| Rename, move, replace | One `SET_INFO` with `FileRenameInformation` |
| Removing an open file | A rename to a hidden name and delete-on-close, since SMB keeps a name until its last handle closes |
| `fsync` | Writeback, then `FLUSH` |
| Space | `FileFsFullSizeInformation` |
| Byte-range locks | Local to this machine at first |
| Symbolic links | Followed by the server; none reported |

A full share or quota is reported when the file is written back, by `fsync` or `close`, rather
than by `write()`, as NFS and Linux's SMB client report it: asking the server at each `write()`
would cost a round trip each.

### Other writers

`library/filesystem` assumes it is the only writer of its volume: it lists a directory once and
keeps it, and keeps an open file's pages until the volume goes. A share changes under it. Until
leases, a directory's listing expires after a second, and opening a file compares the length and
time the server's `CREATE` reports with the cached ones, discarding the cached pages
(`pagerDiscardPages`) if they differ. With leases, the server says when cached pages or listings
stop being valid, and change notifications answer `Directory.watch`.

### What the volume library needs

- A format that moves bytes itself: a read for filling pages, in place of `Format::extent` and
  a block read, and a write for writeback.
- Staging buffers from its own memory, since there is no block driver to lend them.
- Expiring listings and revalidation at open, for a format that says it has other writers.
- Failures that pass: a page that could not be read from a server unreachable for a moment must
  be asked for again, not fail for good.

## Connection lifetime

A lost connection, whether from the network going or the machine sleeping, is reconnected by
`SmbFs`: a new session, logged in through the agent again, with each open file reopened, through
a durable handle where the server granted one and by name otherwise, and requests in flight sent
again. Pages wait meanwhile; after a bounded time reads fail with `EIO` and writeback keeps its
pages to try again. Disconnecting withdraws the mount, and pages not yet written are lost, as
when a disk is pulled. `Vfs.flush`, which shutting down asks, waits for a share for a bounded
time only.

## Testing

`tools/run.py` starts Samba's `smbd` on the build machine, if it is installed, with a share that
allows signing alone and one that demands encryption, a user and a password, and names them to
the suite; without it the suite skips these tests, as it does SSH's without `sshd`. Host tests
check NTLMv2, key derivation, signing and encryption against the specifications' test vectors.
A Synology and Windows are checked by hand.

## Phases

1. **The protocol core.** `library/smb` with negotiation, NTLMv2 through the key agent
   (`Keys.ntlm`), sessions, signing, encryption, tree connects, directories and reading; share
   listing over `srvsvc`; an `smb` command (`smb shares`, `smb ls`, `smb get`); the Samba fixture.
2. **The volume library** learns formats that move bytes, revalidation and passing failures, with
   the whole suite as the check that desktopfs and FAT are unchanged.
3. **Read-only shares**: `SmbFs`, `Shares`, the VFS watching it, `smb connect` and `smb
   disconnect`.
4. **Writing**: creating, writing back, truncating, renaming, removing, times, the read-only
   attribute, `fsync`, reconnection and bounded flushes.
5. **Leases and notifications**, in place of expiry.
6. **Files**: Connect to Server, choosing a share, a login dialog with Remember, Disconnect, and
   saved shares reconnected at login.

Later, each its own proposal when needed: finding `.local` names and `_smb._tcp` servers
(the network service has no mDNS), WS-Discovery, forwarding byte-range locks to the server,
server-side copy, multichannel and DFS.
