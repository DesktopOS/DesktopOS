# SMB shares

SmbFs connects shares other machines serve over SMB 3.1.1, such as a Synology's or a Windows
PC's, and mounts each under `/Volumes` beside local volumes. It speaks through the
[SMB client](../library/smb.md), logs on with the logins the [key agent](keys.md#ntlm) keeps, and
serves each share's files through `library/filesystem` as a
[format without a device](files.md#formats-without-a-device). Files connects and disconnects
shares with Connect to Server ([apps/files](../apps/files/README.md#shares)), and the `smb` command
from a shell. What remains to be built is in [smb-proposal.md](smb-proposal.md).

```sh
smb logon --remember smb://andrew@nas.local   # once; the password on standard input
smb servers                                   # what the local network has
smb connect --save smb://andrew@nas.local/Media   # prints /Volumes/Media; connected at startup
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

The shares of one server connected as one user share a connection and a session, each with a tree
connection of its own, as Windows and macOS clients share theirs; a server may drop a connection
when another from the same machine logs on. `Shares.list` lists through that session, and
`Shares.logOn` checks a password with a session of its own on that connection, when it is good.

Whatever the server or the network decides is answered as an NTSTATUS in the reply rather than as a
failed call, so the `smb` command can say why in a person's terms: a login the agent does not keep,
a password the server refuses, a share it does not have. `Shares.list` answers the shares a server
lists that hold files, as `smb shares` prints, and `Shares.connected` what is connected.

Opening `smb` is declared use ([loader.md](../library/loader.md#declared-use)): Files and the `smb`
command declare it, a program run with full access may open it as any service, and no bundle may declare
it, so a confined program cannot mount a share with the person's login. Logging on takes
`keys:ntlm`, which SmbFs declares, and mounting takes `vfs:attach`, which no bundle may declare.

## Finding servers

`Shares.servers` answers the servers that announce `_smb._tcp` on the local network, as a Synology,
a Mac and Samba with Avahi do, each by the name it gives itself and the address to connect to, such as
`nas.local`, and waits for a change. SmbFs has the network service look for them
([local names](network.md#local-names)) from a caller's first call until its connection closes.
Connect to Server lists them, and `smb servers` prints what it finds in two seconds. A Windows PC
announces itself another way and is not listed; its name or address is typed.

## Logging on

`Shares.logOn` takes an `smb://USER@HOST[:PORT]` URL and a password a person typed. SmbFs logs on
with that password itself, on the connection the server's shares use or else on one of its own
(`PasswordLogin` in
[agent.h](../user-include/smb/agent.h)), and only once the server accepts it has the key agent keep
it for the login: for the session alone, or, with `remember`, in the agent's store, replacing one
kept there ([keys.md](keys.md#passwords)). A password the server refuses is answered with
STATUS_LOGON_FAILURE and kept nowhere. `connect` and `list` then log on through the agent as
before; SmbFs holds the password only while it checks it. `keys:ntlm` is what lets it keep and
replace an SMB login ([keys.md](keys.md#ntlm)). `smb logon [--remember] URL` asks it, reading the
password from standard input, without echo on a terminal.

## Saved shares

The `system.shares` settings ([settings.json](smbfs/settings.json)) list the shares connected again
each time the machine starts, each by its URL, which `Shares.connect` adds with `save`, as
Connect to Server's **Connect at startup** and `smb connect --save` ask. Settings lists them under
Shares, where one is removed; removing one leaves it connected until it is disconnected, and
disconnecting one leaves it saved.

SmbFs starts at boot for them (`"start": "boot"` in [smbfs.json](smbfs/smbfs.json)) and follows the
settings, which are on the user volume, as the key agent's logins are, so the list is known only
once the logins can be read. Each saved share not connected is then tried: a few times at first,
two seconds apart and twice as long each time after, as the network comes up; then, while its
server cannot be reached, each time the network's configuration changes
(`Network.configuration`), as when Wi-Fi joins, and every 15 minutes besides, for a server that was
off. A server that answers and refuses, as for a password the agent does not keep or a share it
does not have, is logged and not tried again until the saved shares change or the machine starts
again. Changing the saved shares tries those not connected at once.

## Files on a share

SmbFs serves a connected share through the volume library with a
[ShareFormat](smbfs/format.h), writable as far as the server lets the session write it (the
share's maximal access):

- **Names** are UTF-16 on the wire and UTF-8 here, matched ignoring case as the servers match
  them. Characters SMB refuses in a name, such as `:` and `?`, are kept as macOS and Linux keep
  them on a share ([names](../library/smb.md#names)).
- **Inodes** are the server's file identifiers, which listings give (`FileIdFullDirectoryInformation`);
  where a server gives none, one is made up for the mount's life. SMB opens files by path, so the
  format keeps the directory and name of everything it has listed, and forgets what a later listing
  no longer shows. A file another machine replaces, as an editor saves one, is another file by the
  same name.
- **Modes**: SMB keeps none, only a read-only attribute, so modes are FAT's: 0755, or 0555 for a
  file with that attribute. Times are the last write time, to the second.
- **Reading** a file takes one READ per fill, and **writing back** WRITEs of up to 256 KB, eight of
  them on their way at once so that a link with some delay is kept busy
  (`Format::storesAtOnce`), through a handle the format keeps open: up to 32 are, the least recently
  used closed first, and one whose file a later listing describes with another length or time is
  closed, since the name may now be another file.
- **Lengths and times** set by writing are owed to the server rather than sent at each `write()`:
  a file growing is lengthened, and a time it was given set, at the next commit, which the volume's
  five-second writeback timer makes, or at `fsync`, after what was written into it has been, so a
  file written a few bytes at a time costs no round trip a write. Shortening is sent at once, before
  anything is written past the new end. A commit and `fsync` also FLUSH what was written, and a
  commit does so for eight files at once.
- **Copying** a file within the share, or to another share of the same server connected as the same
  user, is done by the server (`FSCTL_SRV_COPYCHUNK_WRITE`), up to 16 MB a request, which is what
  `cp` and Files ask for ([files.md](files.md#copying-within-a-file-system)). A server that cannot
  has the file read and written back.
- **Renaming, moving and replacing** are one `SET_INFO` with `FileRenameInformation`. A file a
  rename replaces goes on for whoever has it open until it is closed, as the server keeps it.
- **Removing an open file**: SMB keeps a name until its last handle closes, so the file is renamed
  to a hidden name in its directory (`.smbfs-removed-…`, which listings leave out) and deleted once
  nothing here has it, or once the share is disconnected. A file nothing has open is renamed and
  deleted at once. One the server could not be reached to delete is deleted at a later commit.
- **Removing a directory** that holds nothing but such hidden files works, as they are not listed:
  one still open here moves to the directory above, and any other, as a machine that stopped leaves
  behind, is deleted.
- **`chmod`** sets and clears a file's read-only attribute from the owner's write bit, as on FAT; a
  directory's attribute is left alone. A read-only file can be removed, as
  [elsewhere](files.md#permissions): the attribute is cleared first, since a server refuses to
  delete a file that has it.
- **What the server refuses** is told as what it is, in the answer the volume library passes on
  (`reasonOf` in [format.cpp](smbfs/format.cpp)): a change or a listing the login may not make is
  `EACCES`, a file another machine has open and does not share `EBUSY`, a name the server cannot
  hold `EINVAL`. A file is opened on the server when it is first read or written rather than by
  `open()`, so one the login may not read fails then, with `EIO`.
- **A full share or quota** is reported when the file is written back, by `fsync` or `close`,
  rather than by `write()`, as NFS and Linux's SMB client report it, since nothing is reserved on
  the server ahead. The server is asked for its free space only before a file grows by 64 MB or more
  in one step, as when its length is set, which is refused if it cannot fit.
- **Free space** is `FileFsFullSizeInformation`'s, for `df` and `statvfs`.
- **Changes made elsewhere** are seen as a [format without a
  device](files.md#formats-without-a-device) sees them: a directory used a second or more after it
  was listed is listed again, or 30 seconds while a lease holds its listing (below), and an open
  file whose length or time changed is read afresh. A directory something watches is kept open
  with a CHANGE_NOTIFY waiting on it, which the server answers when a name in it is added, removed
  or renamed or a file's length, time or attributes change; the directory is then listed again and
  its watchers told, so Files sees another machine's change as it happens. A waiting notification
  costs the connection nothing while nothing changes, and the handle is closed once nothing
  watches the directory. A listing the server answered from before a change this machine made
  there, as one a notification sets off can be, leaves that change as made: the name stays where
  it was put, or gone, and a length, time or mode set from here stays as set.

## Leases

Where the server grants them, the format asks for a lease with every open: to cache reads, writes
and handles of a file, and the listing and handles of a directory. Each file and directory has a key
of its own for the mount's life, and every open of it names that key, with its directory's as the
parent's, so the format's own opens and changes break none of its leases. Samba grants leases on
files, and on directories from 4.22 on (`smb3 directory leases`); a server that grants none is used
as without them. What the leases are for:

- **Writes kept here.** Another client opening a file this machine holds writes to breaks the
  lease's write caching, and one about to rename, replace or remove it breaks the handle caching.
  Before either break is answered the volume writes the file back, and the format sends the length
  and time it owes and FLUSHes, so the other client reads what was written here rather than what
  the five-second writeback last sent, and nothing is owed to a name that may next be another
  file's.
- **Reads.** Another client changing a file breaks the read caching, and the volume drops the
  file's pages, so a program holding the file open reads it afresh rather than what it read
  before, and lists its directory again when next used, for its length. While the lease lets this
  machine cache a file's reads, and no break of it is being done, the volume reads up to 8 MB
  ahead of a program reading the file in order, in reads of 1 MB
  ([reading ahead](files.md#reading-ahead)); without the lease, it reads only what is asked for.
- **Listings.** A directory whose listing a lease covers has its handle kept open, so the lease
  lasts; up to 16 are. Its listing then serves for 30 seconds rather than one, since the server
  breaks the lease when another client changes the directory.

A break is answered by closing what the format keeps open under the lease, which ends it, and then
by acknowledging it where the server asks for that, since an open or a listing under way when the
break came holds the lease too. The server has other clients wait until it is answered, for 35
seconds with Samba. The next use opens the file or directory again and asks for the lease afresh. A
file opened afresh whose length or time is not what the volume last knew, as after a lease ended
unbroken with its handle or the connection was lost, is read afresh too.

## Lost connections

A request that fails because the connection, the session or the share's connection on it has gone,
as when the network drops, the machine sleeps or the server restarts, is made again once the share
is connected afresh: the first of the server's shares to find the session lost makes a new
connection, logged on through the key agent again, and the others connect through it, each opening
the files it kept open again by path. A share whose tree connection alone was lost connects it
again on the session it has. A request the server may already have carried out, such as a
rename whose answer was lost, is not made again; opening, reading, writing, listing and setting a
length or time are. Requests wait while it tries, for up to 20 seconds, waiting longer between
tries; a server that answers and refuses the login or the share is not asked again. After that,
requests fail at once for 10 seconds before the next one tries again, so a server that has gone
holds up a program, or `sync()` and shutting down, for a bounded time. What writeback could not
write is kept and written later, and a read fails with `EIO`, though one through a program's own
mapping of the file ends the program ([reads that fail](files.md#reads-that-fail)).

A connection lost within 10 seconds of being made is made again only after a pause: half a second
the first time, twice as long each time in a row, and at most 16 seconds. A server that accepts
connections and then loses them is so not connected to over and over, with every request waiting
on each. The log says which request found the connection lost and what it answered, with a
warning when such a run of losses begins and a line each time a share is connected again.

## Disconnecting

`Shares.disconnect`, which `smb disconnect` asks, writes the share back, has the namespace withdraw
the mount, as a removed disk's volume is withdrawn, closes what the format kept open and
disconnects the share, then logs off and closes the connection unless another share of the server
uses it. Files open on it fail with `kCanceled`. `sync()` and shutting down write a
share back as any volume (`Vfs.flush`); a server that does not answer holds that up until its
requests time out, after a minute. If SmbFs ends, the namespace withdraws what it mounted. Only
the [saved shares](#saved-shares) are connected again after SmbFs ends or the machine restarts.

## Limitations

- No durable handles: a file is opened again by path after a lost connection, so one renamed or
  replaced elsewhere meanwhile is opened as what has its name now, and a removed file something
  still has is reopened by its hidden name, or not at all if a rename replaced it.
- Leases cover what changes through the server. A change made on the server's own disk, by its
  own programs, breaks none, as Samba sees none: it is seen once a listing expires, after 30
  seconds for one a lease holds, and a file held open and read without its directory being used or
  watched is not checked for it.
- Byte-range locks are this machine's alone, as on any volume.
- What a program wrote to a file is lost if another machine removes or replaces the file before it
  is written back and no lease says so. The log names the file, and `fsync` fails.

## Tests

The suite's `useSmb` finds the fixture's server with `smb servers`, as another machine on the guest's
link announces it ([testing local names](network.md#testing-local-names)), and lists its shares by the
name found.

The suite's `useSmbMount` ([testsuite.cpp](../apps/testsuite/testsuite.cpp)) runs against
`tools/run.py`'s Samba fixture: `Shares.logOn` refuses a wrong password and keeps nothing, and
keeps the right one for the session; `smb connect` mounts its plain share, connecting again answers
the same place, `smb mounts` lists it, its files and directories read through the namespace, a 3 MB
file among them, and `statvfs` reports its space. The fixture's secret share, connected beside it,
reads through the same connection to the server (`/smb/connections`), and disconnecting it leaves
the plain share connected. Writing is checked through `smb get` and
`smb ls`, which connect afresh and so see the server rather than the cache: a new file, an append
synced and a shortening, a 2 MB file written 4 KB at a time, renaming over a file and into a new
directory, renaming a directory with one listed inside it, a directory refusing removal while it
holds a file, a file removed while open read
through what had it and gone from the server once closed, a read-only file removed, a directory
removed that holds only a file removed while open and one the fixture left as a machine that
stopped would (`/smb/leave`), `chmod` setting the read-only attribute
and a time set reaching the server and staying set here, and changes and a listing the server does
not allow failing with `EACCES`. The share's directory is watched from the
renames on, as Files watches the folder it shows, so the listings its notifications set off run
beside these changes. After that:

- a file written and held open, neither synced nor closed, reads as written through `smb get`, whose
  open breaks the lease that let the writes wait here;
- a file the fixture changes through Samba's own client (`/smb/change`) reads afresh through a
  descriptor that held it open, as the lease on it breaks, and with its new length once looked up
  again;
- a file the fixture replaces with another, as an editor saves one (`/smb/replace`), reads as what
  replaced it, and has its length and contents once renamed;
- a file is copied by the server (`copy_file_range`) within the share, to the fixture's other share,
  and into the middle of a file, with its offsets moved and a range over itself refused, and by
  `cp`;
- an 8 MB file written as the fixture's server restarts (`/smb/restart`), which loses every
  connection to it, reaches the server whole, and a file is written and read back after;
- a watcher of the share's directory hears of a file another client adds (`/smb/add`, through
  Samba's own client);
- logging on again with `remember` keeps the password in the agent's store;
- the share, connected with `smb connect --save`, is in `system.shares`, and once `smb disconnect`
  withdraws it, changing the saved shares connects it again.

The client's own tests are in [library/smb.md](../library/smb.md#tests).
