@0xb2756ba1fa4a47be;

using Rpc = import "/base/rpc/desktop.capnp";

# The kind of entry a directory name holds.
#
# An enum rather than flags, since the kinds are mutually exclusive and flags would allow a
# meaningless fourth state. A format without symlinks never reports one; see Directory.createLink.
enum Kind {
  file @0;
  directory @1;
  symlink @2;

  # A name that opens as a Stream (services/terminal/terminal.capnp) rather than a File: what POSIX
  # calls a character device, such as /dev/null. See services/files.md#devices.
  stream @3;

  # Where an AF_UNIX socket listens: a name made by Directory.bind, which Directory.connect reaches
  # and nothing opens. See services/local-sockets.md#names.
  socket @4;
}

# The SOCK_ type of a local socket, which a connection must share with its listener.
enum SocketType {
  stream @0;
  datagram @1;
  sequenced @2;
}

# One directory entry. Not a handle: listing and opening are separate so listing a thousand files
# does not create a thousand channels.
struct DirectoryEntry {
  name @0 :Text;
  size @1 :UInt64;
  kind @2 :Kind;

  # Permission bits, as POSIX's st_mode has them below its type: the owner's, the group's and
  # everyone's read, write and execute, and setuid, setgid and sticky (07777). Every file belongs to
  # the one user, and only the owner's bits are checked; see services/files.md#permissions. A format
  # that stores none reports what it allows.
  mode @6 :UInt16;

  # Modification time in Unix seconds, or zero when unknown.
  # FAT local timestamps are interpreted as UTC because the format stores no zone.
  modified @3 :UInt64;

  # Whether writing is impossible: the owner may not write it, the format refuses to, or the mount
  # or the channel listing it allows no writes. Combined because access(W_OK) asks one question,
  # whether a write would succeed, which `mode` alone does not answer on a read-only volume.
  readOnly @4 :Bool;

  # Object identity reported as st_ino. Must be nonzero and unique within the volume.
  # Path traversal also carries a mount device number to distinguish volumes.
  inode @5 :UInt64;

  # Bytes of the volume the entry's data takes, which st_blocks reports: less than `size` for a
  # file with holes. See services/files.md#allocated-size.
  allocated @7 :UInt64;
}

# Sources are mounted, and what a mount produces is a directory.
interface FileSystem {
  # Mount a volume source or the literal "archive". kNotFound means the source is absent;
  # kBadFormat means it is unreadable by this format. The label is a display name, while
  # identifier is stable and format-qualified. format is a diagnostic name, not a probe key.
  #
  # readOnly requests restricted access; device and format restrictions also apply.
  # Repeated mounts reuse the same volume state and return another root connection.
  # Access cannot be widened by a later request.
  #
  # `payer` is the process the root is for, by a handle carrying kCharge, which Vfs passes on from
  # that caller's connection (Provider.connect in services/loader/service_registry.capnp): a format
  # holding files in memory, as TmpFs does, charges each file made through the root, or a directory
  # opened from it, to that process (pagesetCharge). Formats whose files are on a volume ignore it,
  # since those pages are the file cache, which no process pays for. Absent for Vfs's own mounts.
  mount @0 (source :Text, readOnly :Bool, payer :UInt32 $Rpc.handle(process)) ->
      (root :UInt32 $Rpc.handle(channel) $Rpc.speaks("Directory"), label :Text, identifier :Text,
       readOnly :Bool, format :Text);

  # Creates a named snapshot, written back first. kNoCall means unsupported, kExists a duplicate
  # name, kInvalid an invalid name, kNotFound an unknown source, kNoMemory a volume without the room
  # a snapshot needs, kBusy one converting to another key or waiting to revert, and kAccessDenied
  # one read-only or locked. Later writes retain blocks reachable by the snapshot until forget
  # reclaims them. See services/storage.md#snapshots.
  snapshot @2 (source :Text, name :Text) -> ();

  # The snapshots of `source`, oldest first. Empty for formats without snapshots. For a replica
  # (receive), `replicaOf` is the identifier of the volume whose stream it last received, and
  # `receiving` says it is part way through receiving one; empty and false for any other volume.
  snapshots @3 (source :Text) -> (snapshots :List(Snapshot), replicaOf :Text, receiving :Bool);

  # Drops a snapshot and reclaims whatever no live root still uses.
  #
  # Where a snapshot's cost is paid: desktopfs walks the blocks the volume stopped using while it
  # was held, so this costs in proportion to what changed since. kNotFound if the volume has no
  # snapshot by that name, and kBusy for one mounted (openSnapshot) or that the volume waits to
  # revert to.
  forget @4 (source :Text, name :Text) -> ();

  # Mounts the snapshot `name` of `source` as a source of its own, read-only, which mount, probe,
  # space and unmount then take; its label is the volume's. kNotFound if the volume has no snapshot
  # by that name, kExists if it is mounted already, and kNoCall for a format without snapshots.
  # Unmounting it lets it be forgotten. See services/storage.md#mounting-a-snapshot.
  openSnapshot @15 (source :Text, name :Text) -> (snapshot :Text);

  # Has the next mount of `source` return it to its newest snapshot, `name`, before serving anything,
  # recorded on the volume before this answers; with an empty name, takes back a revert asked for
  # before. Everything written since the snapshot, and until the volume is next mounted, is lost.
  # kNotFound if there is no such snapshot, or no revert to take back, kInvalid for a snapshot that
  # is not the newest, and kAccessDenied for a volume read-only or locked. See
  # services/storage.md#reverting.
  revert @16 (source :Text, name :Text) -> ();

  # A stream of the snapshot `name` of `source`, which the caller reads until it ends, as an empty
  # read says: everything the snapshot holds, or with `from`, an older snapshot, what changed since
  # that one. Neither can be forgotten until the channel closes. A read fails if the volume could
  # not be read, which leaves the stream unfinished. kNotFound for a snapshot the volume has not,
  # kInvalid for a `from` no older than `name`, and kNoCall for a format that does not send. See
  # services/storage.md#sending-and-receiving.
  send @17 (source :Text, name :Text, from :Text) ->
      (stream :UInt32 $Rpc.handle(channel) $Rpc.speaks("Stream"));

  # Receives the stream read from `stream` into `source`, which makes it a replica, read-only from
  # then on, and answers once it ends in the snapshot it was sent from, `snapshot`. Files and
  # directories served from the volume before answer kCanceled once the stream is taken. Refused,
  # with nothing changed: kInvalid for what is not a stream, kExists for a volume that holds
  # something or the snapshot already, kNotFound for one without the snapshot the stream starts
  # from, kBusy for one converting, reverting or receiving another stream, and kAccessDenied for a
  # volume locked or on a device that cannot be written. Part way: kBadFormat for a stream that did
  # not end whole, kNoMemory for a volume too full, and kUnexpected for one that could not be
  # written; the same stream received again goes on from where it stopped. See
  # services/storage.md#sending-and-receiving.
  receive @18 (source :Text, stream :UInt32 $Rpc.handle(channel) $Rpc.speaks("Stream")) ->
      (snapshot :Text);

  # Probes a source and reports its format and volume identity. VFS asks registered
  # filesystem services and mounts through the first match. Successful probing retains
  # volume state for a subsequent mount.
  #
  # seal is the hexadecimal digest a sealed volume claims to have been built with, empty if it is
  # not sealed. Probing reads only what identifies a volume and does not check the claim; the first
  # mount does, and fails with kBadFormat if the volume does not match it.
  #
  # locked says the volume is encrypted and has not been given its key: it is not mounted until
  # unlock gives it one. See services/encryption-proposal.md#unlocking-at-boot.
  #
  # userVolume says the volume was made to hold a person's files, and the volume itself would write
  # it, which makes it one the namespace may choose as the user volume without user= naming it. See
  # services/storage.md#the-system-and-user-volumes.
  probe @1 (source :Text) -> (recognised :Bool, label :Text, identifier :Text, format :Text,
                              seal :Text, locked :Bool, userVolume :Bool);

  # Reports capacity in format blocks. kNotFound means an unknown source; kNoCall
  # means the format cannot report capacity. freeBlocks includes neither COW metadata
  # costs nor blocks retained by snapshots, so it is not a writable-byte guarantee.
  # Computed on request because some formats must scan allocation tables. discardedBlocks counts
  # the free blocks the device has been told it need not keep since mount; see services/storage.md.
  space @6 (source :Text) ->
      (blockSize :UInt64, totalBlocks :UInt64, freeBlocks :UInt64, files :UInt64,
       discardedBlocks :UInt64);

  # Surprise-removes a nonessential source. Cached pages are revoked rather than written back and
  # existing handles fail with kCanceled. kNotFound means this format never mounted the source.
  unmount @5 (source :Text) -> ();

  # Writes everything written through this volume to its device, replying once the device confirms
  # it.
  #
  # The clean stop, unlike `unmount`, which discards dirty pages since its device is already gone.
  # This is for a device that is still present.
  #
  # It uses the same path as the five-second writeback timer and snapshots: every open file's dirty
  # pages, then the format's commit, then one barrier for the volume rather than one per file.
  # kNotFound if this format never mounted the source; a read-only mount succeeds with nothing to
  # do; kUnexpected if a write failed.
  flush @7 (source :Text) -> ();

  # Gives a locked volume the key of one of its key generations; once it has the one its newest
  # checkpoint is under, it can be mounted, and `locked` is false. Those of other generations a
  # volume is partly under come first. kAccessDenied if the key does not open it, kNotFound for an
  # unknown source, and kNoCall for a volume that is not locked.
  unlock @8 (source :Text, generation :UInt16, key :Data) -> (locked :Bool);

  # What the volume's key area holds, and replacing it, as the Lock service reads and writes the
  # wrapped keys and what unlocking needs; see services/encryption-proposal.md#the-key-area. The
  # area is in the clear, and the same whether or not the volume is locked. kNoCall for a format
  # with none.
  keyArea @9 (source :Text) -> (area :Data);
  setKeyArea @10 (source :Text, area :Data) -> ();

  # Goes over the whole volume now, reading every block its checkpoint and snapshots reach and
  # checking it, and writing a damaged copy of a mirrored block again from a good one; answers once
  # done, which takes as long as reading the volume. `checked` counts the blocks read, `repaired` the
  # copies written again, `damaged` the blocks no copy of which matched, `single` the blocks of
  # metadata with one copy, and `damage` says what each damaged block held. kNoCall for a format
  # that does not scrub, kNotFound for an unknown source. See services/storage.md#scrubbing.
  scrub @11 (source :Text) -> (checked :UInt64, repaired :UInt64, damaged :UInt64,
                               single :UInt64, damage :List(Text));

  # Repairs the volume on `volume`, a channel to a partition the caller claimed from the partition
  # layer, which nothing has mounted: goes over it as scrub does, from the newest checkpoint whose
  # trees read whole (`generation`, and `fellBack` if that is not the newest), frees blocks marked
  # used that nothing reaches and marks those reached that were marked free, corrects the object
  # map, and puts back every object no directory names, named by its number, in its recorded parent
  # or in "Lost files" at the volume's root. With `holes`, file data no copy of which matched becomes
  # holes. Closes the channel when done, which returns the partition. kBadFormat for a volume this
  # format does not read, or one locked, which has to be unlocked first; kNoCall for a format that
  # does not repair. See services/storage.md#repairing.
  repair @12 (volume :UInt32 $Rpc.handle(channel), holes :Bool) ->
      (checked :UInt64, repaired :UInt64, damaged :UInt64, single :UInt64, damage :List(Text),
       generation :UInt64, fellBack :Bool, freed :UInt64, claimed :UInt64, numbers :UInt64,
       reattached :UInt64, holes :UInt64);

  # Starts converting the volume to key generation `generation`, given its key, or with generation
  # zero and no key, to the clear: everything written from now on is under it, and what the volume
  # holds is rewritten under it in the background, as the encryption call reports. The key area
  # must hold the new key first, or a stop part way would leave the volume under a key nothing
  # holds. Answers once it has started. kBusy if a conversion is under way, kExists if the volume
  # is under that generation already, kInvalid for a volume locked, read-only or holding a
  # snapshot, or a key this processor cannot use, and kNoCall for a format that does not encrypt.
  # See services/storage.md#converting.
  convert @13 (source :Text, generation :UInt16, key :Data) -> ();

  # How the volume is encrypted: the key generation it writes under, zero for the clear, and while
  # it converts, the one it converts from, the objects gone over and how many it has, the blocks
  # rewritten since it was mounted, and why the conversion has stopped, if it has, such as for want
  # of free space. A locked volume answers only its checkpoint's generation. kNoCall for a format
  # that does not encrypt.
  encryption @14 (source :Text) ->
      (key :UInt16, converting :Bool, from :UInt16, done :UInt64, total :UInt64,
       rewritten :UInt64, stopped :Text);

  # Gives the volume a new random identity, written to it, and answers it: what the namespace does
  # to a first boot's data volume before mounting it, since every copy of a disk image shares the
  # identity the build gave it. See services/storage.md#a-first-boot. kNotFound for an unknown
  # source, and kNoCall for a format with no identity it can change or a volume it would not write.
  renewIdentity @19 (source :Text) -> (identifier :Text);

  # Marks the volume as one made to hold a person's files, which probe then reports as userVolume,
  # or no longer one, in the volume itself: what Vfs.setUserVolume asks for. See
  # services/storage.md#marking-a-user-volume. kNotFound for an unknown source, and kNoCall for a
  # format with no such mark or a volume it would not write, which a locked volume is until it is
  # unlocked.
  setUserVolume @20 (source :Text, userVolume :Bool) -> ();

  # Gives the volume another label, written to it, and answers it as the format keeps it, as FAT
  # keeps its letters in upper case: what Vfs.setLabel asks for. Empty for none. kNotFound for an
  # unknown source, kInvalid for a label the format cannot hold, kNoMemory for a volume with no room
  # for one, and kNoCall for a format whose labels cannot change or a volume it would not write,
  # which a locked volume is until it is unlocked.
  setLabel @21 (source :Text, label :Text) -> (label :Text);

  # What programs are writing on the volume now, as paths from its root without a leading slash: each
  # file a channel still open has changed, or a program has stored into through a mapping it still has, and
  # each name being made, moved or removed. A file with no name, such as a draft, is an empty text.
  # What Vfs.eject asks before it ejects. kNotFound for a source this has not mounted, and kNoCall for a
  # service with no volumes to eject.
  writing @22 (source :Text) -> (paths :List(Text));

  # Writes the volume back and lets go of it, with no change let in between: what is open on it
  # answers kCanceled from then on, as after unmount, and everything written before is on the
  # device. kUnexpected if something could not be written, which leaves the volume mounted and
  # writable as before. kNotFound and kNoCall as for writing.
  eject @23 (source :Text) -> ();
}

# One snapshot of a volume, as FileSystem.snapshots lists it.
struct Snapshot {
  name @0 :Text;

  # When it was taken, in Unix seconds, and the generation of the volume it keeps.
  time @1 :UInt64;
  generation @2 :UInt64;

  # The blocks, of FileSystem.space's size, that only it holds, which forgetting it would free.
  heldBlocks @3 :UInt64;

  # Whether it is mounted (FileSystem.openSnapshot), and whether the volume returns to it when next
  # mounted (FileSystem.revert).
  mounted @4 :Bool;
  reverting @5 :Bool;

  # Its identity across volumes, sixteen bytes, which a stream sent from it names, and whether it
  # was received (FileSystem.receive), which keeps the identity of the snapshot sent.
  uuid @6 :Data;
  received @7 :Bool;
}

# Directory operations resolve one component relative to the supplied channel.
# Overall namespace access depends on which roots and services the caller can reach;
# see services/files.md.
interface Directory {
  # kNotFound if the name is absent, and kInvalid if it is a directory. `device` is zero when the
  # file is on the current mount. A namespace directory sets it when `name` crosses into another
  # mount, and the client-side path walker carries the last nonzero value through the rest of the
  # walk.
  #
  # A name of kind `stream` opens as a Stream rather than a File, and `stream` says which the
  # channel speaks. A Stream cannot describe itself, so its entry's `modified` and `inode` come with
  # it; for a file they are zero, and File.map reports them.
  #
  # A name of kind `socket` succeeds with no channel and `socket` set, with its `modified`, `inode`
  # and `mode`, so a walk can describe it. Nothing opens one; Directory.connect reaches it.
  #
  # The File channel may write only if the owner may write the file now, as well as the mount and
  # this channel: changing the file's mode later does not change what an open channel may do, as
  # POSIX has it for an open descriptor.
  open @0 (name :Text)
      -> (file :UInt32 $Rpc.handle(channel) $Rpc.speaks("File"), device :UInt64, stream :Bool,
          modified :UInt64, inode :UInt64, socket :Bool, mode :UInt16);

  # The same for directories, which need a separate call since they are served by a different
  # interface and each channel speaks one. `device` has the same meaning as for open().
  openDirectory @1 (name :Text)
      -> (directory :UInt32 $Rpc.handle(channel) $Rpc.speaks("Directory"), device :UInt64);

  # Returns a symlink's target and attributes without mapping file data.
  # kInvalid means the entry is not a link; kNotFound means it is absent.
  readLink @7 (name :Text) -> (
    target :Text,

    # The entry's attributes, for a walk that stops at the link rather than following it. The same
    # fields as File.info and Directory.info; the size is the target's byte length.
    modified :UInt64,
    readOnly :Bool,
    inode :UInt64
  );

  # Returns entries in batches, since a directory may not fit in a message. `cursor` starts at zero
  # and is then the previous reply's `next`; `more` says whether another call would return anything.
  list @2 (cursor :UInt32) -> (entries :List(DirectoryEntry), next :UInt32, more :Bool);

  # `changes` is the count watch() has reached, which is the `seen` to pass to learn about changes
  # after this call. Zero for a directory that does not count changes. `readOnly` says whether a
  # name can be created, removed or renamed here, and `mode` is the directory's own, as in
  # DirectoryEntry.
  info @3 () -> (modified :UInt64, readOnly :Bool, inode :UInt64, changes :UInt64, mode :UInt16);

  # Creates a file or directory with permission bits `mode`, which the caller has already masked
  # with its umask; a format that cannot store them all keeps what it can (services/files.md).
  # Returns a File channel only for a file, which may write whatever `mode` says, as POSIX's
  # open(O_CREAT) gives a writable descriptor to a file it makes read-only; use openDirectory after
  # directory creation. kExists means a duplicate name, kAccessDenied read-only access or a server
  # that refuses, kIllegalSequence a name that is not UTF-8 (library/text.md), kBadFormat a name the
  # format cannot store, and kNoMemory no room for it.
  create @4 (name :Text, directory :Bool, mode :UInt16)
      -> (file :UInt32 $Rpc.handle(channel) $Rpc.speaks("File"));

  # Makes `name` a symbolic link to `target`. The target is stored as given and not resolved, so it
  # need not exist, and a relative one is relative to this directory. Errors as for create, and
  # kOutOfBounds for an empty target or one longer than kMaximumLinkLength
  # (user-include/filesystem/name.h), kIllegalSequence for one that is not UTF-8 and kNoCall from a
  # file system with no links.
  createLink @10 (name :Text, target :Text) -> ();

  # Removes a name. kNotFound if absent, kNotReady for a nonempty directory, kAccessDenied as for
  # create, and kBusy for one another machine has open and does not share.
  # A file stays readable and writable for whoever still has it (a File channel, a handle
  # to its pages, or a mapping) and its storage is freed once nothing does, as POSIX
  # unlink requires. See services/files.md.
  remove @5 (name :Text) -> ();

  # Gives `name` in this directory the name `to` in `into`, or in this directory when `into` is
  # absent. `into` is a Directory channel the caller holds on the same mount, sent so that a move
  # stays capability-relative: the service recognizes it as one it serves (ChannelInfo.peerId) and
  # answers kBadFile for any other channel, including one to another mount, which the C library
  # reports as EXDEV. kNoCall if this file system cannot move a name between directories.
  #
  # kIllegalSequence if `to` is not UTF-8, as for create. Without `replace`, kExists if the
  # destination exists; other errors as for create and remove. With `replace`, an existing destination of the same kind is replaced, as POSIX
  # rename() does: kInvalid if the kinds differ, and kNotReady for a non-empty destination
  # directory. kInvalid too for moving a directory into itself or one below it. The replacement is
  # one request, so no other request to this service and no watcher sees the destination missing.
  # Whether it is also one step on disk depends on the format; see services/files.md.
  rename @6 (name :Text, to :Text, replace :Bool,
             into :UInt32 $Rpc.handle(channel) $Rpc.speaks("Directory"))
      -> ();

  # Sets a name's modification time. A parent operation, since formats such as FAT store the
  # timestamp in the parent. The value is whole seconds since the epoch; access times are not part
  # of the file system contract. The owner may date what it may not write, so only the mount, this
  # channel and a server the files are on can refuse, with kAccessDenied.
  setModified @8 (name :Text, modified :UInt64) -> ();

  # Sets a name's permission bits, as chmod does, and returns what the format kept: one that stores
  # fewer bits keeps what it can (services/files.md#permissions). A parent operation, as
  # setModified is, and refused the same way. kNotFound if the name is absent, kInvalid for a
  # symbolic link, whose mode is fixed, and kNoCall from a file system whose modes are fixed.
  setMode @17 (name :Text, mode :UInt16) -> (mode :UInt16);

  # Changes to this directory's names after `seen`, waiting until there is at least one.
  #
  # `count` is the number of changes so far and is the `seen` to pass next; Directory.info reports
  # it too, so a caller can read the directory after learning the count and watch from there without
  # a gap. `changes` lists them in order, with repeated changes to one name merged. The directory
  # keeps only the most recent, so `complete` is false when some changes after `seen` are no longer
  # listed, and the caller must rescan.
  #
  # A change concerns a name, not its contents: a caller notified about one looks up the name again.
  # Only names directly in this directory are reported; see services/files.md for when a file write
  # is reported.
  #
  # kNotFound if the directory itself was removed, kCanceled if its volume went away, and kNoCall
  # for a directory that cannot change, such as one in the boot archive.
  watch @9 (seen :UInt64) -> (count :UInt64, changes :List(Change), complete :Bool);

  # Local sockets meet here: a listening socket's name is a `socket` entry, and the file system
  # holding it hands each connection to the listener. See services/local-sockets.md#names.
  #
  # bind makes the name, which nothing listens on yet. Errors as for create, and kNoCall for a file
  # system that cannot hold sockets. In /dev it makes nothing: a name appears there once its
  # application listens on it (services/local-sockets.md#application-sockets).
  bind @11 (name :Text) -> ();

  # Starts listening on a name bind made: each connection is sent down `listener` as a message with
  # no bytes and one handle, the connection's channel. Listening lasts until the far end of
  # `listener` closes, whatever becomes of the name. kNotFound if the name is absent, kInvalid if it
  # is not a socket, and kExists if something already listens on it.
  #
  # /dev answers with the `service` and `facet` the caller is to open itself, as connect does, so the
  # service knows who listens: the channel it is given is the one connections are sent down, each
  # message holding the connecting program's name, and `listener` is dropped. kNoCall there for a
  # type other than a stream.
  listen @12 (name :Text, listener :UInt32 $Rpc.handle(channel), type :SocketType)
      -> (service :Text, facet :Text);

  # Connects to the socket listening on a name by sending it `connection`, one end of a channel the
  # caller keeps the other end of. kNotFound if the name is absent, kInvalid if it is not a socket,
  # kPeerClosed if nothing listens on it, kBadFormat if what listens is of another type, and
  # kNotReady if its queue of connections not yet accepted is full.
  #
  # A name in /dev, such as ssh-agent, is answered with the `service` and `facet` the caller is to
  # open itself (ServiceRegistry.open), so the service knows who connected; `connection` is then
  # dropped. Both are empty for a name anywhere else. See
  # services/local-sockets.md#service-sockets.
  connect @13 (name :Text, connection :UInt32 $Rpc.handle(channel), type :SocketType)
      -> (service :Text, facet :Text);

  # A second channel to this directory through which nothing can be changed: create, createLink,
  # remove, rename (from it or into it), setModified, bind and listen answer kAccessDenied, and
  # every directory and file opened through it is restricted the same way, a file's pages mapping
  # only for reading. Reading, watching and connecting to sockets work as they do here. A mount's
  # read-only setting covers its whole volume for every caller, so this is how one caller is given
  # a part of a volume to read. kNoCall from a file system that cannot restrict a channel. See
  # services/files.md#file-views.
  restrict @14 () -> (directory :UInt32 $Rpc.handle(channel) $Rpc.speaks("Directory"));

  # Makes this directory's names durable, as fsync on a directory asks: a name created, removed or
  # renamed in it is on the device once this replies, at once if no name has changed since the
  # volume's last commit. The files the names lead to are not written back: each is flushed
  # through itself. kNotFound from a directory nothing stores, such as the namespace's own.
  flush @15 () -> ();

  # Opens `names` as directories, each in the one before, starting here, as openDirectory would one
  # at a time, and returns the last one opened: one call and one channel for a path's directories
  # rather than one of each per component. Stops at the first name that is not a directory this file
  # system reaches on its own, such as one that is absent, a link, a file, or a mount point, and says
  # how many it opened: none leaves no channel, and the caller takes that name with the calls above,
  # which say why. Never fails for a name; kNotFound from a directory that does not walk, which the
  # caller then walks a component at a time. `device` is as for openDirectory. See
  # services/files.md#walking-a-path.
  walk @16 (names :List(Text))
      -> (consumed :UInt32, directory :UInt32 $Rpc.handle(channel) $Rpc.speaks("Directory"),
          device :UInt64);
}

# One change to one name in a directory, as Directory.watch reports it.
struct Change {
  name @0 :Text;
  kind @1 :ChangeKind;
}

enum ChangeKind {
  # The name appeared: created, or renamed to.
  added @0;

  # The name disappeared: removed, or renamed from.
  removed @1;

  # The name still exists but refers to something different: its contents were written, its length
  # or modification time was set, or a rename replaced it.
  changed @2;
}

# File metadata and shared pageset access. Readers map the pageset and fault data
# in through the pager; there is no separate read RPC. See services/files.md.
interface File {
  # `readOnly` says whether this channel can write the file, `mode` what the file's mode is now, and
  # `allocated` what DirectoryEntry's does.
  info @0 () -> (size :UInt64, modified :UInt64, readOnly :Bool, inode :UInt64, mode :UInt16,
                 allocated :UInt64);

  # Returns the shared cached pageset and the file's byte window within it. offset can be
  # nonzero for archive files; padding after size in the final page is zero.
  # Metadata accompanies the mapping to avoid another query during open/stat.
  # `state` is a read-only page where the file system publishes the file's length, modification
  # time and allocated size as they change (FileState in user-include/filesystem/state.h), so a
  # description reads them without asking; absent for a file whose length cannot change, and from a
  # file system that does not publish, where a description asks with info.
  # The handle permits writing only when the mount and file do. Supplied pages initially
  # map read-only; first writes request backing from the pager before becoming writable.
  map @1 () -> (pages :UInt32 $Rpc.handle(pageset), offset :UInt64, size :UInt64,
                modified :UInt64, readOnly :Bool, inode :UInt64, mode :UInt16,
                state :UInt32 $Rpc.handle(pageset), allocated :UInt64);

  # Writes the file's dirty pages back now. With `durable`, as fsync asks, also makes the file
  # durable: its contents, length and time are on the device once this replies, which costs no
  # commit for a file the volume's last commit already holds. Without it, as closing asks, the
  # format's commit waits for the writeback timer. See services/files.md#writes-and-durability.
  flush @2 (durable :Bool = true) -> ();

  # Sets and returns file length. kAccessDenied means read-only or a server that refuses; kNoMemory
  # means no space; kInvalid means longer than the format can store; kBusy means it would shorten a
  # program or library something runs, whose pages cannot go (library/loader.md#code-files). After
  # growth, remap to reach pages beyond the existing mapping's bounds.
  setSize @3 (size :UInt64) -> (size :UInt64);

  # Prepares bytes [offset, offset + length) for a store through the mapping: grows the file to
  # reach them, allocates their space, and with `store` supplies the whole pages past the old end as
  # zeroes and grants writes to their cached pages. Returns where the range starts and the length,
  # which may be more than its end but never less. kAccessDenied means read-only; kNoMemory means no
  # space, and leaves the length as it was. This is how write() reports a full volume before
  # storing; a store the pager refuses faults instead.
  #
  # With `append`, `offset` is ignored and the range starts at the file's length as the file system
  # takes the request, which is O_APPEND: appends from any number of descriptions at once are given
  # ranges that do not overlap, in the order they are taken.
  #
  # With `store`, the caller stores into the range next, as write() does. Growth is then held back
  # from every description, through the published length, info and map, until the range is
  # confirmed, so no reader is shown the new length before the bytes inside it are there. `held`
  # says it was, and the caller then reports it stored once it has stored: by storing `generation`
  # in the word at the start of `reports`, a page of this channel's own that comes with its first
  # range held and that the caller keeps, maps for writing and goes on storing in, and sending
  # `reported`, or else by calling `stored`. Neither the word nor `reported` waits for an answer, so
  # a write that grows a file waits for this call alone.
  #
  # The file system looks at the word when `reported` arrives, and whenever it shows the length:
  # answering info and map, taking a range to allocate, writing the file back (as flush and the
  # writeback timer do), and when the channel closes. Until it has looked a description may be
  # shown less than is stored, which the published length's `pending` says (FileState in
  # user-include/filesystem/state.h): one wanting more than it is shown asks with info. See
  # services/files.md#libc-descriptors-and-concurrency.
  #
  # Without `store`, as posix_fallocate, the zeroes are what the range holds, so the length is shown
  # and the directory's watchers are told now. See services/files.md#watching-directories.
  #
  # A long store is made in parts, so that what is stored and not yet on the volume stays bounded:
  # `rest` is how many bytes at the range's end the caller may not store yet, though they are
  # allocated and the file reaches them. Having stored what comes before, it asks for them with
  # `more`, `store` and the `past` this answered, which is where the file ended before, and is
  # answered `rest` again. It reports the range stored once, whole. `more` answers kOutOfBounds if
  # the file was shortened meanwhile. A store waits here while the volume holds too much, and
  # kUnexpected means what it holds cannot be written. See services/files.md#holding-writers-back.
  allocate @4 (offset :UInt64, length :UInt64, append :Bool, store :Bool, more :Bool,
               past :UInt64)
      -> (size :UInt64, offset :UInt64, held :Bool, generation :UInt64,
          reports :UInt32 $Rpc.handle(pageset), rest :UInt64, past :UInt64);

  # Confirms that a range `allocate` held for this channel is stored, for a caller without the page
  # `allocate` reports in. The length is shown as far as every range held before it on the file is
  # confirmed, and the directory's watchers are told when that shows more. A range this channel
  # does not hold is ignored. Closing the channel confirms what it still holds, stored or not, so a
  # writer that ends mid-write leaves what it stored.
  stored @6 (offset :UInt64, length :UInt64) -> ();

  # Says this channel has reported a range `allocate` held stored in the page `reports` gave, so the
  # file system looks at once: the length is published and the directory's watchers are told as
  # for `stored`, while the caller goes on without waiting. A description that asks before this
  # arrives is shown the range then, since answering looks too.
  reported @13 () -> () $Rpc.oneWay;

  # Returns a new FileLocks channel on this file. The locks set through it are its own, and closing
  # it releases them, so whoever holds it owns them: the C library keeps one per file in each
  # process. `process` is reported with them to whoever finds one in the way (F_GETLK's l_pid); the
  # file system takes it as given. See services/files.md#byte-range-locks.
  openLocks @5 (process :UInt64) -> (locks :UInt32 $Rpc.handle(channel) $Rpc.speaks("FileLocks"));

  # Returns a new File channel on the same file, which allows what this one does. It is a channel of
  # its own: it holds none of the ranges `allocate` held for this one, and closing either leaves
  # the other open. This is how a file descriptor is passed to another process, which then speaks
  # to the file system itself (services/local-sockets.md#what-can-be-passed).
  clone @7 () -> (file :UInt32 $Rpc.handle(channel) $Rpc.speaks("File"));

  # A hint that bytes [offset, offset + length) of the file are about to be read through a mapping
  # where a program's calls lead rather than in order, as the Loader sends for a large program's
  # code: the file system may read them into the file's pages in the background, a few buffers at a
  # time, while faults go on being answered. A file system may ignore it, and the file systems built
  # on library/filesystem do it once per file while it is mounted. See services/files.md#reading-ahead.
  prefetch @8 (offset :UInt64, length :UInt64) -> () $Rpc.oneWay;

  # A number the file system changes whenever the file's bytes on the volume change, which no
  # program can set as it can a modification time: two answers alike for one file, of one inode and
  # one length, mean its bytes did not change between them. Stores made before the call count, since it first writes
  # the file back, as flush() does, and has the format publish it, which costs a commit for a file
  # changed since the last one; a store made while it runs may be counted by the next answer
  # instead. Zero from a format that keeps no such number: only desktopfs keeps one, the generation
  # of the commit that last changed the file (services/storage.md#file-versions). The Policy service
  # stamps an installed bundle with it (services/policy.md#changed-applications).
  version @9 () -> (version :UInt64);

  # Makes an empty file on the same volume as this one that no directory names, a draft, which the
  # channel answered may read and write, and which goes away once nothing has it, as Linux's
  # O_TMPFILE files do: where a program writes what is to replace this file's contents before
  # `exchange` swaps them. kAccessDenied if this channel may not write, and kNoCall from a file
  # system without drafts. See services/files.md#safe-saves.
  draft @10 () -> (file :UInt32 $Rpc.handle(channel) $Rpc.speaks("File"));

  # Swaps what this file and `other` hold, their bytes, length and modification time, in one step,
  # each keeping its name, inode, mode and creation time, so a program can replace a file it was
  # given with a draft it wrote. Both are written back first, and their cached pages read afresh
  # after. `other` is a File channel the caller holds on the same mount, recognized as Directory.rename
  # recognizes `into`: kBadFile for any other channel, which the C library reports as EXDEV, kInvalid
  # for this file itself or one that is not a regular file, kAccessDenied if either channel may not
  # write, and kNoCall from a file system that cannot. See services/files.md#safe-saves.
  exchange @11 (other :UInt32 $Rpc.handle(channel) $Rpc.speaks("File")) -> ();

  # Makes this file hold what `from` holds, its bytes and length, sharing the blocks they are stored
  # in rather than copying them: a clone, which takes little space and no time in proportion to the
  # file, and of which a later write to either file takes blocks of its own. What this file held
  # goes, and its modification time is now. `from` is a File channel on the same mount, recognized
  # as for exchange: kBadFile for any other channel, which the C library reports as EXDEV, kInvalid
  # for this file itself or one the file system cannot clone, such as a file nothing names or a
  # compressed one, kAccessDenied if this channel may not write or `from` may not read, and kNoCall
  # from a file system that cannot. The caller copies instead. See services/files.md#clones.
  cloneFrom @12 (from :UInt32 $Rpc.handle(channel) $Rpc.speaks("File")) -> ();

  # Frees the space bytes [offset, offset + length) of the file take, which then read as zeroes,
  # and leaves its length as it is: a hole, as fallocate's FALLOC_FL_PUNCH_HOLE makes on Linux.
  # Both are whole pages, and what lies past the file's last page is ignored. The range's cached
  # pages are dropped, written back or not, so a store made through a mapping while this runs may
  # land or be lost. The modification time is now. kInvalid for a range that is not whole pages,
  # or a file the file system cannot make holes in, such as a compressed one; kAccessDenied if
  # this channel may not write; kBusy for a program or library something runs
  # (library/loader.md#code-files); and kNoCall from a file system that stores no holes, as FAT
  # does. See services/files.md#holes.
  punchHole @14 (offset :UInt64, length :UInt64) -> ();

  # Copies up to `length` bytes of `from`, from `fromOffset`, into this file at `offset`, lengthening
  # it as needed, where whatever stores the two can copy between them without the bytes coming here,
  # as the server of a share can. `copied` says how many, which may be fewer, since a file system
  # does no more at once than takes a moment: a caller asks again for the rest, and is answered
  # zero at the end of `from`. Both files are written back first, and what is cached of the range
  # is read afresh after. `from` is a File channel on the same mount, or on another the same file
  # system says it copies from, recognized as for exchange: kBadFile for any other channel, which
  # the C library reports as EXDEV; kInvalid for a range that overlaps itself, a file nothing names
  # or a compressed one; kAccessDenied if this channel may not write or `from` may not read; and
  # kNoCall from a file system that cannot. The caller copies the bytes instead. See
  # services/files.md#copying-within-a-file-system.
  copyRange @15 (from :UInt32 $Rpc.handle(channel) $Rpc.speaks("File"), fromOffset :UInt64,
                 offset :UInt64, length :UInt64) -> (copied :UInt64);
}

enum LockKind {
  none @0;
  shared @1;
  exclusive @2;
}

# Byte-range locks on one file, as POSIX record locks have them, held by the channel they were set
# through. A range is [start, start + length), and a length of zero reaches past every offset, so
# it need not be inside the file. A shared lock conflicts with another channel's exclusive lock on
# an overlapping range, and an exclusive one with any other channel's; a channel never conflicts
# with itself. Locks are advisory: reading and writing the file ignore them.
interface FileLocks {
  # Makes this channel hold the range as `kind`, or nothing there for `none`, whatever it held there
  # before, splitting and joining its locks as needed. `granted` is false, and nothing changed, when
  # another channel's lock is in the way and `wait` is false; with `wait`, the reply waits until
  # none is, however long that takes, since no deadlock is detected. kOutOfBounds if the range's end
  # does not fit in 64 bits; kNoMemory if this channel would hold more than
  # RangeLocks::kOwnerLimit ranges (user-include/filesystem/locks.h).
  set @0 (start :UInt64, length :UInt64, kind :LockKind, wait :Bool) -> (granted :Bool);

  # Whether setting the range as `kind` would find another channel's lock in the way, and if so the
  # first such lock: its range, kind and the process its holder gave openLocks.
  test @1 (start :UInt64, length :UInt64, kind :LockKind) -> (conflict :Bool, start :UInt64,
                                                              length :UInt64, kind :LockKind,
                                                              process :UInt64);
}
