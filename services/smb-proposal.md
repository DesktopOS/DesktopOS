# Proposal: SMB shares that survive a lost connection, and connecting them from Files

Status: proposal. Shares are mounted under `/Volumes` and read and written there
([smb.md](smb.md)), over the [SMB client](../library/smb.md), with logins the
[key agent](keys.md#ntlm) keeps. This describes what remains: surviving a lost connection,
hearing of changes from the server, and connecting from Files.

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

1. **Reconnection**, and a decision on reads that report `EIO`.
2. **Leases and notifications**, in place of expiry.
3. **Files**: Connect to Server, choosing a share, a login dialog with Remember, Disconnect, and
   saved shares connected at login.

Later, each its own proposal when needed: finding `.local` names and `_smb._tcp` servers
(the network service has no mDNS), WS-Discovery, forwarding byte-range locks to the server,
server-side copy, multichannel and DFS.
