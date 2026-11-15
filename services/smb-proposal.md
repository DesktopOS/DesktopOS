# Proposal: what SMB shares still lack

Status: proposal. Shares are mounted under `/Volumes`, read and written there under leases, and
connected again after a lost connection ([smb.md](smb.md)), over the
[SMB client](../library/smb.md), with logins the [key agent](keys.md#ntlm) keeps; Files connects
and disconnects them ([apps/files](../apps/files/README.md#shares)). This describes what remains:
shares connected again at login, and reads that report failure.

## Saved shares

Shares a person chooses to keep, in a settings domain, connected again once the network and the
user volume are there, and listed in Settings, where one is forgotten.

## Reads that fail

A share is connected again after a lost connection ([smb.md](smb.md#lost-connections)), but a read
the server never answers still ends the program reading, since `read()` copies from the file's
mapping ([files.md](files.md#formats-without-a-device)). A kernel copy for reads, as `pagesetWrite`
is for writes, would let `read()` report `EIO`, for every file system; whether it costs reads of
local files anything measurable is the question to answer first.

Durable handles would keep files open across a lost connection, so a file renamed or replaced
elsewhere meanwhile is not opened again as another.

## Phases

1. **Saved shares** connected at login.
2. **Reads that report `EIO`**, once measured, and durable handles.

Later, each its own proposal when needed: finding `.local` names and `_smb._tcp` servers
(the network service has no mDNS), WS-Discovery, forwarding byte-range locks to the server,
server-side copy, multichannel and DFS.
