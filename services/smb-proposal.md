# Proposal: what SMB shares still lack

Status: proposal. Shares are mounted under `/Volumes`, read and written there under leases, and
connected again after a lost connection ([smb.md](smb.md)), over the
[SMB client](../library/smb.md), with logins the [key agent](keys.md#ntlm) keeps; Files connects
and disconnects them ([apps/files](../apps/files/README.md#shares)), and saved ones are connected
again at startup. This describes what remains: durable handles.

## Durable handles

Durable handles would keep files open across a [lost connection](smb.md#lost-connections), so a
file renamed or replaced elsewhere meanwhile is not opened again as another.

## Later

Each its own proposal when needed: finding `.local` names and `_smb._tcp` servers
(the network service has no mDNS), WS-Discovery, forwarding byte-range locks to the server,
server-side copy, multichannel and DFS.
