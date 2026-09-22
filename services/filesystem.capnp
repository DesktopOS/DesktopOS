@0xb2756ba1fa4a47be;

using Rpc = import "/base/rpc/desktop.capnp";

# What a name in a directory holds.
#
# Three kinds rather than a pair of flags, because they exclude one another and a pair would have a
# fourth state nothing means. A format that cannot hold a symlink simply never says this.
enum Kind {
  file @0;
  directory @1;
  symlink @2;
}

# What a directory says about one of the things in it. Not a handle: naming what is there and
# reaching it are separate steps, because listing a directory of a thousand files should not mint a
# thousand channels.
struct DirectoryEntry {
  name @0 :Text;
  size @1 :UInt64;
  kind @2 :Kind;

  # Executable attribute, or false when the format does not record it.
  # This interface does not provide POSIX per-user permission bits.
  executable @6 :Bool;

  # Modification time in Unix seconds, or zero when unknown.
  # FAT local timestamps are interpreted as UTC because the format stores no zone.
  modified @3 :UInt64;

  # Whether this may not be written, which is the format's own read-only mark **or** a mount that
  # allows nothing to be written. The two are folded together because that is the question a caller
  # has: access(W_OK) and the write bits of stat() both want to know whether writing would work,
  # and answering about the file alone would say yes about a file on a volume that refuses.
  readOnly @4 :Bool;

  # Object identity reported as st_ino. Must be nonzero and unique within the volume.
  # Path traversal also carries a mount device number to distinguish volumes.
  inode @5 :UInt64;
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
  mount @0 (source :Text, readOnly :Bool) ->
      (root :UInt32 $Rpc.handle(channel), label :Text, identifier :Text, readOnly :Bool,
       format :Text);

  # Creates a named snapshot. kNoCall means unsupported, kExists a duplicate name,
  # kInvalid an invalid name, and kNotFound an unknown source. Later writes retain
  # blocks reachable by the snapshot until forget reclaims them.
  snapshot @2 (source :Text, name :Text) -> ();

  # What `source` has been kept as, oldest first. Empty for a format that keeps nothing.
  snapshots @3 (source :Text) -> (names :List(Text));

  # Drops one, and takes back whatever no live root is still using.
  #
  # The expensive half, and deliberately: what is still needed is what any root can reach, so this
  # walks all of them. kNotFound is a name the volume does not hold.
  forget @4 (source :Text, name :Text) -> ();

  # Probes a source and reports its format and volume identity. VFS asks registered
  # filesystem services and mounts through the first match. Successful probing retains
  # volume state for a subsequent mount.
  probe @1 (source :Text) -> (recognised :Bool, label :Text, identifier :Text, format :Text);

  # Reports capacity in format blocks. kNotFound means an unknown source; kNoCall
  # means the format cannot report capacity. freeBlocks includes neither COW metadata
  # costs nor blocks retained by snapshots, so it is not a writable-byte guarantee.
  # Computed on request because some formats must scan allocation tables.
  space @6 (source :Text) ->
      (blockSize :UInt64, totalBlocks :UInt64, freeBlocks :UInt64, files :UInt64);

  # Surprise-removes a nonessential source. Cached pages are revoked rather than written back and
  # existing handles fail with kCanceled. kNotFound means this format never mounted the source.
  unmount @5 (source :Text) -> ();

  # Puts everything this volume has been written through onto its device, and does not answer until
  # the device says it is there.
  #
  # The clean stop, which `unmount` is not: that one revokes dirty pages rather than writing them,
  # because a device that has already gone cannot take them. This is for a device that is still
  # here.
  #
  # What it reaches is the path the five-second writeback timer and a snapshot already take: every
  # open file's dirty pages, then the format's commit, then one barrier for the volume rather than
  # one per file. kNotFound is a source this format never mounted; a read-only mount succeeds with
  # nothing to do, and kUnexpected is a write that did not land.
  flush @7 (source :Text) -> ();
}

# Directory operations resolve one component relative to the supplied channel.
# Overall namespace access depends on which roots and services the caller can reach;
# see services/files.md.
interface Directory {
  # kNotFound is a name this directory does not hold, and kInvalid a name that holds a directory.
  # `device` is zero when opening the file stays on the current mount. A namespace directory sets
  # it when `name` crosses into another mount, and the client-side path walker carries the last
  # nonzero value through the rest of the walk.
  open @0 (name :Text) -> (file :UInt32 $Rpc.handle(channel), device :UInt64);

  # And the same for the directories, which are a different call because they answer with a
  # different interface and a channel speaks one.
  # `device` has the same inherited-mount meaning as it does on open().
  openDirectory @1 (name :Text) -> (directory :UInt32 $Rpc.handle(channel), device :UInt64);

  # Returns a symlink's target and attributes without mapping file data.
  # kInvalid means the entry is not a link; kNotFound means it is absent.
  readLink @7 (name :Text) -> (
    target :Text,

    # The entry's attributes, for a walk that stops on the link instead of following it. They are
    # the same fields File.info and Directory.info report; the target's byte length is the size.
    modified :UInt64,
    readOnly :Bool,
    inode :UInt64
  );

  # A batch at a time, because a directory is larger than a message. `cursor` is zero to begin and
  # afterwards whatever the last answer's `next` was; `more` says whether asking again is worth it.
  list @2 (cursor :UInt32) -> (entries :List(DirectoryEntry), next :UInt32, more :Bool);

  # Reports directory metadata without listing its parent. Modification time is zero
  # when unknown, including roots without a recorded parent entry.
  #
  # `changes` is the count watch() has reached, which is the `seen` a caller passes to hear about
  # what changes after this call. Zero from a directory that does not count changes.
  info @3 () -> (modified :UInt64, readOnly :Bool, inode :UInt64, changes :UInt64);

  # Creates a file or directory. Returns a File channel only for a file; use
  # openDirectory after directory creation. kExists means a duplicate name,
  # kAccess read-only access, and kBadFormat a name the format cannot store.
  create @4 (name :Text, directory :Bool) -> (file :UInt32 $Rpc.handle(channel));

  # Removes a name. Returns kNotFound if absent or kNotReady for a nonempty directory.
  # Open cache entries become stale and lose pending write grants, but existing mappings
  # are not revoked. Storage is released immediately; POSIX unlink-while-open lifetime
  # is unsupported.
  remove @5 (name :Text) -> ();

  # Renames within this directory. kNotFound means the source is absent. Cross-directory
  # moves are unsupported.
  #
  # Without `replace`, kExists means the destination exists. With it, an existing destination of
  # the same kind is removed first, as POSIX rename() does: kInvalid means the two are not the same
  # kind, and kNotReady a destination directory that is not empty. The removal and the rename are
  # one request, so no other request to this service and no watcher sees the destination missing.
  # They are not one transaction on disk; see services/files.md.
  rename @6 (name :Text, to :Text, replace :Bool) -> ();

  # Changes the recorded modification time of one name. Like changing a file's length, this is a
  # parent operation because the parent is where formats such as FAT keep the timestamp. The value
  # is whole seconds since the epoch; access times are not part of the filesystem contract.
  setModified @8 (name :Text, modified :UInt64) -> ();

  # The changes to this directory's names after the first `seen`, waiting until there is one.
  #
  # `count` is how many there have been, and is the `seen` to ask with next; Directory.info reports
  # it too, so that a caller can read the directory after learning the count and then watch from it
  # without missing anything in between. `changes` lists them in order, with repeats of one change
  # to one name merged. The directory keeps only the most recent, so `complete` is false when some
  # of what happened after `seen` is no longer listed, and a caller then has to look at everything.
  #
  # A change is to a name, not to what the name holds: a caller told about one looks at the name
  # again. Only names directly in this directory are reported; see services/files.md for when a
  # write to a file is reported.
  #
  # kNotFound means the directory itself was removed, kCanceled that its volume went away, and
  # kNoCall a directory that cannot change, such as one in the boot archive.
  watch @9 (seen :UInt64) -> (count :UInt64, changes :List(Change), complete :Bool);
}

# One change to one name in a directory, as Directory.watch reports it.
struct Change {
  name @0 :Text;
  kind @1 :ChangeKind;
}

enum ChangeKind {
  # The name was not there and now is: made, or renamed to.
  added @0;

  # The name was there and now is not: removed, or renamed from.
  removed @1;

  # The name is still there and what it holds is different: its contents were written, its length
  # or modification time was set, or a rename put something else in its place.
  changed @2;
}

# File metadata and shared pageset access. Readers map the pageset and fault data
# in through the pager; there is no separate read RPC. See services/files.md.
interface File {
  info @0 () -> (size :UInt64, modified :UInt64, readOnly :Bool, inode :UInt64,
                 executable :Bool);

  # Returns the shared cached pageset and the file's byte window within it. offset can be
  # nonzero for archive files; padding after size in the final page is zero.
  # Metadata accompanies the mapping to avoid another query during open/stat.
  # The handle permits writing only when the mount and file do. Supplied pages initially
  # map read-only; first writes request backing from the pager before becoming writable.
  map @1 () -> (pages :UInt32 $Rpc.handle(pageset), offset :UInt64, size :UInt64,
                modified :UInt64, readOnly :Bool, inode :UInt64, executable :Bool);

  # Writes dirty mapped pages back now. A background timer also schedules writeback.
  # See services/files.md for durability limits.
  flush @2 () -> ();

  # Sets and returns file length. kAccess means read-only; kNoMemory means no space.
  # After growth, remap to reach pages beyond the existing mapping's bounds.
  setSize @3 (size :UInt64) -> (size :UInt64);
}
