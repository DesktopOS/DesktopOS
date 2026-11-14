# Proposal: writing to SMB shares, and connecting them from Files

Status: proposal. Shares are mounted read-only under `/Volumes` ([smb.md](smb.md)), over the
[SMB client](../library/smb.md), with logins the [key agent](keys.md#ntlm) keeps. This describes
what remains: writing, surviving a lost connection, hearing of changes from the server, and
connecting from Files.

## Writing

A share becomes writable through the volume library's ordinary write path: grants, writeback and
`File.allocate`. A format without a device moves the bytes itself
([files.md](files.md#formats-without-a-device)), so writeback asks it to store what it collected
(`Format::store`, alongside `fetch`) rather than writing to blocks.

| | On a share |
|---|---|
| Creating | CREATE with the new name; a name Windows forbids is `kBadFormat` |
| Writing back | WRITE through a handle kept open for writing |
| Length | `SET_INFO` with `FileEndOfFileInformation` |
| Rename, move, replace | One `SET_INFO` with `FileRenameInformation` |
| Removing an open file | A rename to a hidden name and delete-on-close, since SMB keeps a name until its last handle closes |
| Times | `SET_INFO` with `FileBasicInformation` |
| `chmod` | The owner's write bit sets and clears the read-only attribute, as on FAT |
| `fsync` | Writeback, then `FLUSH` |

A full share or quota is reported when the file is written back, by `fsync` or `close`, rather
than by `write()`, as NFS and Linux's SMB client report it: asking the server at each `write()`
would cost a round trip each. `Vfs.flush`, which shutting down asks, waits for a share for a
bounded time only.

## Connection lifetime

A lost connection, from the network going or the machine sleeping, would be reconnected by
SmbFs: a new session, logged on through the agent again, with each open file reopened, through a
durable handle where the server granted one and by name otherwise, and requests in flight sent
again. Pages wait meanwhile; after a bounded time reads fail, and writeback keeps its pages to try
again. Disconnecting withdraws the mount, and pages not yet written are lost, as when a disk is
pulled.

A read that fails now ends the program reading, since `read()` copies from the file's mapping
([files.md](files.md#formats-without-a-device)). A kernel copy for reads, as `pagesetWrite` is
for writes, would let `read()` report `EIO`, for every file system; whether it costs reads of local
files anything measurable is the question to answer first.

## Leases and notifications

With leases the server says when cached pages and listings stop being valid, so a listing need not
expire after a second, and an open file read without its directory being used again is still
current. A lease break that ends write caching is acknowledged once the file is written back.
Change notifications (CHANGE_NOTIFY) would answer `Directory.watch` with changes made elsewhere.

## Files and saved shares

- **Connect to Server** in Files: an address, a choice among the server's shares
  (`Shares.list`), and a login dialog with Remember, whose password goes to the key agent, kept or
  for the session alone. Files and Settings would declare `smb`, as the `smb` command does.
- **Disconnect** on a share's volume, and an icon telling a share from a disk.
- **Saved shares** in a settings domain, connected again once the network and the user volume are
  there.

## Phases

1. **Writing**: `Format::store`, creating, writing back, truncating, renaming, removing, times,
   the read-only attribute, `fsync`, and bounded flushes.
2. **Reconnection**, and a decision on reads that report `EIO`.
3. **Leases and notifications**, in place of expiry.
4. **Files**: Connect to Server, choosing a share, a login dialog with Remember, Disconnect, and
   saved shares connected at login.

Later, each its own proposal when needed: finding `.local` names and `_smb._tcp` servers
(the network service has no mDNS), WS-Discovery, forwarding byte-range locks to the server,
server-side copy, multichannel and DFS.
