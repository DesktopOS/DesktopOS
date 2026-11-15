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

## Files on a share

SmbFs serves a connected share through the volume library with a
[ShareFormat](smbfs/format.h), writable as far as the server lets the session write it (the
share's maximal access):

- **Names** are UTF-16 on the wire and UTF-8 here, matched ignoring case as the servers match
  them.
- **Inodes** are the server's file identifiers, which listings give (`FileIdFullDirectoryInformation`);
  where a server gives none, one is made up for the mount's life. SMB opens files by path, so the
  format keeps the directory and name of everything it has listed.
- **Modes**: SMB keeps none, only a read-only attribute, so modes are FAT's: 0755, or 0555 for a
  file with that attribute. Times are the last write time, to the second.
- **Reading** a file takes one READ per fill, and **writing back** WRITEs of up to a megabyte,
  through a handle the format keeps open: up to 32 are, the least recently used closed first, and
  one whose file a later listing describes with another length or time is closed, since the name
  may now be another file.
- **Lengths and times** set by writing are owed to the server rather than sent at each `write()`:
  a file growing is lengthened, and a time it was given set, at the next commit, which the volume's
  five-second writeback timer makes, or at `fsync`, after what was written into it has been, so a
  file written a few bytes at a time costs no round trip a write. Shortening is sent at once, before
  anything is written past the new end. A commit and `fsync` also FLUSH what was written.
- **Renaming, moving and replacing** are one `SET_INFO` with `FileRenameInformation`. A file a
  rename replaces goes on for whoever has it open until it is closed, as the server keeps it.
- **Removing an open file**: SMB keeps a name until its last handle closes, so the file is renamed
  to a hidden name in its directory (`.smbfs-removed-…`, which listings leave out) and deleted once
  nothing here has it. A file nothing has open is renamed and deleted at once. A connection lost
  meanwhile leaves the hidden file on the share.
- **`chmod`** sets and clears a file's read-only attribute from the owner's write bit, as on FAT; a
  directory's attribute is left alone.
- **A full share or quota** is reported when the file is written back, by `fsync` or `close`,
  rather than by `write()`, as NFS and Linux's SMB client report it, since nothing is reserved on
  the server ahead.
- **Free space** is `FileFsFullSizeInformation`'s, for `df` and `statvfs`.
- **Changes made elsewhere** are seen as a [format without a
  device](files.md#formats-without-a-device) sees them: a directory used a second or more after it
  was listed is listed again, and an open file whose length or time changed is read afresh. A
  directory something watches is kept open with a CHANGE_NOTIFY waiting on it, which the server
  answers when a name in it is added, removed or renamed or a file's length, time or attributes
  change; the directory is then listed again and its watchers told, so Files sees another machine's
  change as it happens. A waiting notification costs the connection nothing while nothing changes.

## Lost connections

A request that fails because the connection, the session or the share's connection on it has gone,
as when the network drops, the machine sleeps or the server restarts, is made again once the share
is connected afresh: a new connection, logged on through the key agent again, with the files the
format kept open opened again by path. A request the server may already have carried out, such as a
rename whose answer was lost, is not made again; opening, reading, writing, listing and setting a
length or time are. Requests wait while it tries, for up to 20 seconds, waiting longer between
tries; a server that answers and refuses the login or the share is not asked again. After that,
requests fail at once for 10 seconds before the next one tries again, so a server that has gone
holds up a program, or `sync()` and shutting down, for a bounded time. What writeback could not
write is kept and written later, and a read that fails ends the program reading, as in
[formats without a device](files.md#formats-without-a-device).

## Disconnecting

`Shares.disconnect`, which `smb disconnect` asks, writes the share back, has the namespace withdraw
the mount, as a removed disk's volume is withdrawn, closes what the format kept open, disconnects
the share and logs off. Files open on it fail with `kCanceled`. `sync()` and shutting down write a
share back as any volume (`Vfs.flush`); a server that does not answer holds that up until its
requests time out, after a minute. If SmbFs ends, the namespace withdraws what it mounted.
Nothing is connected again after SmbFs ends or the machine restarts.

## Limitations

- A program reading a page the server did not supply ends; see
  [formats without a device](files.md#formats-without-a-device).
- No durable handles: a file is opened again by path after a lost connection, so one renamed or
  replaced elsewhere meanwhile is opened as what has its name now, and a removed file something
  still has is reopened by its hidden name, or not at all if a rename replaced it.
- No leases: a file read through what has it open, without its directory being used or watched, is
  not checked against the server.
- Byte-range locks are this machine's alone, as on any volume.

## Tests

The suite's `useSmbMount` ([testsuite.cpp](../apps/testsuite/testsuite.cpp)) runs against
`tools/run.py`'s Samba fixture: `smb connect` mounts its plain share, connecting again answers the
same place, `smb mounts` lists it, its files and directories read through the namespace, a 3 MB
file among them, and `statvfs` reports its space. Writing is checked through `smb get` and
`smb ls`, which connect afresh and so see the server rather than the cache: a new file, an append
synced and a shortening, a 2 MB file written 4 KB at a time, renaming over a file and into a new
directory, a directory refusing removal while it holds a file, a file removed while open read
through what had it and gone from the server once closed, `chmod` setting the read-only attribute
and a time set reaching the server. After that:

- a file the fixture changes on the build machine's side (`/smb/change`) reads changed once its
  directory's listing is a second old;
- a file is written and read back after the fixture's server restarts (`/smb/restart`), which loses
  every connection to it;
- a watcher of the share's directory hears of a file another client adds (`/smb/add`, through
  Samba's own client);
- and `smb disconnect` withdraws the mount.

The client's own tests are in [library/smb.md](../library/smb.md#tests).
