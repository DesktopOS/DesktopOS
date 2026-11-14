# SMB shares

SmbFs connects shares other machines serve over SMB 3.1.1, such as a Synology's or a Windows
PC's, and mounts each under `/Volumes` beside local volumes. It speaks through the
[SMB client](../library/smb.md), logs on with the logins the [key agent](keys.md#ntlm) keeps, and
serves each share's files through `library/filesystem` as a
[format without a device](files.md#formats-without-a-device). What remains to be built is in
[smb-proposal.md](smb-proposal.md).

```sh
keys keep-password smb://andrew@nas.local     # once; the password on standard input
smb connect smb://andrew@nas.local/Media      # prints /Volumes/Media
ls /Volumes/Media
smb mounts                                    # what is connected, and where
smb disconnect /Volumes/Media
```

## Connecting

Programs reach SmbFs as the `smb` service, which speaks `Shares`
([smbfs.capnp](smbfs/smbfs.capnp)). `Shares.connect` takes an `smb://` URL naming a share
([url.h](../user-include/smb/url.h)), connects to its server, logs on with the login the key agent
keeps for its host and user, and connects the share. It then has the namespace mount it
([attached sources](files.md#attached-sources)), and answers where: `/Volumes/<share>`, or
`/Volumes/<share> (<host>)` when a mounted volume has the share's name already. The source the
namespace lists, which `mount` and `smb mounts` print, is `smb://USER@HOST[:PORT]/SHARE`; connecting
one already connected answers where it is. With `encrypt`, everything sent to the share is
encrypted whether or not the server asks.

Whatever the server or the network decides is answered as an NTSTATUS in the reply rather than as a
failed call, so the `smb` command can say why in a person's terms: a login the agent does not keep,
a password the server refuses, a share it does not have. `Shares.list` answers the shares a server
lists that hold files, as `smb shares` prints, and `Shares.connected` what is connected.

Opening `smb` is declared use ([loader.md](../library/loader.md#declared-use)): the `smb` command
declares it, a program run with full access may open it as any service, and no bundle may declare
it, so a confined program cannot mount a share with the person's login. Logging on takes
`keys:ntlm`, which SmbFs declares, and mounting takes `vfs:attach`, which only it declares.

## Reading a share

SmbFs serves a connected share through the volume library with a
[ShareFormat](smbfs/format.h):

- **Names** are UTF-16 on the wire and UTF-8 here, matched ignoring case as the servers match
  them.
- **Inodes** are the server's file identifiers, which listings give (`FileIdFullDirectoryInformation`);
  where a server gives none, one is made up for the mount's life. SMB opens files by path, so the
  format keeps the directory and name of everything it has listed.
- **Modes**: SMB keeps none, only a read-only attribute, so modes are FAT's: 0755, or 0555 for a
  file with that attribute. Times are the last write time, to the second.
- **Reading** a file takes one READ per fill, through a handle the format keeps open: up to 32 are,
  the least recently used closed first, and one whose file a later listing describes with another
  length or time is closed, since the name may now be another file.
- **Free space** is `FileFsFullSizeInformation`'s, for `df` and `statvfs`.
- **Changes made elsewhere** are seen as a [format without a
  device](files.md#formats-without-a-device) sees them: a directory used a second or more after it
  was listed is listed again, and an open file whose length or time changed is read afresh.

The mount is read-only: creating, writing, renaming and removing are refused with `EROFS`.

## Disconnecting

`Shares.disconnect`, which `smb disconnect` asks, has the namespace withdraw the mount, as a removed
disk's volume is withdrawn, closes what the format kept open, disconnects the share and logs off.
Files open on it fail with `kCanceled`. If SmbFs ends, the namespace withdraws what it mounted.
Nothing is connected again on its own: not after SmbFs ends, the machine restarts or the
connection is lost.

## Limitations

- Read-only.
- No reconnection: a lost connection fails reads until the share is disconnected and connected
  again, and a program reading a page the server did not supply ends; see
  [formats without a device](files.md#formats-without-a-device).
- No leases or change notifications: a change made elsewhere is seen only when its directory is
  used, and `Directory.watch` reports only changes made here.
- Byte-range locks are this machine's alone, as on any volume.

## Tests

The suite's `useSmbMount` ([testsuite.cpp](../apps/testsuite/testsuite.cpp)) runs against
`tools/run.py`'s Samba fixture: `smb connect` mounts its plain share, connecting again answers the
same place, `smb mounts` lists it, its files and directories read through the namespace, a 3 MB
file among them, `statvfs` reports its space, creating a file is refused, a file the fixture changes
on the build machine's side (`/smb/change`) reads changed once its directory's listing is a second
old, and `smb disconnect` withdraws it. The client's own tests are in
[library/smb.md](../library/smb.md#tests).
