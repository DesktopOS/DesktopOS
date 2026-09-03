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

  # Whether this is a program. The Loader has a use for it and nothing else does yet; a format that
  # does not record it says false, which is what FAT and the boot archive both do.
  #
  # There is no read or write bit beside it, and that is deliberate rather than unfinished. This is
  # a single-user system whose isolation is a process being handed a different root -- see the note
  # in services/vfs/vfs.cpp -- so a bit saying whether a different user may read a file would
  # describe a question nothing here asks.
  executable @6 :Bool;

  # Seconds since the epoch, and zero for a format that records no times -- the boot archive is
  # one. Zero means unknown rather than 1970, and a caller that prints a date should say so.
  #
  # FAT keeps local time with no zone recorded anywhere on the volume, so what comes back is that
  # time read as UTC. Inventing a zone to shift it by would be wrong in a way that looks right.
  modified @3 :UInt64;

  # Whether this may not be written, which is the format's own read-only mark **or** a mount that
  # allows nothing to be written. The two are folded together because that is the question a caller
  # has: access(W_OK) and the write bits of stat() both want to know whether writing would work,
  # and answering about the file alone would say yes about a file on a volume that refuses.
  readOnly @4 :Bool;

  # What the format calls this, and what stat() reports as st_ino: the number that says two names
  # are the same thing. FAT uses the first cluster, and a format with inode numbers would use
  # those.
  #
  # **It has to be nonzero and it has to differ between different things.** A program that asks
  # whether two paths name one file compares st_ino, and zero everywhere means every file is every
  # other file -- which is not a cosmetic gap: zsh decides its own working directory by comparing
  # stat(".") against stat($HOME), and with zero inodes it concluded it was in $HOME wherever it
  # actually was.
  #
  # Unique within a volume rather than globally. The namespace gives each mount a device number,
  # and a path walk carries that alongside this number so stat() can distinguish equal inode
  # numbers on different volumes.
  inode @5 :UInt64;
}

# Sources are mounted, and what a mount produces is a directory.
interface FileSystem {
  # `source` is either a volume, named as the partition layer names it in
  # services/volumes/volume.capnp, or the literal "archive" for the blob the system booted from.
  # kNotFound is a source nothing answers to and kBadFormat one this cannot read.
  #
  # `label` is what the volume calls itself, which is what the namespace names its mount point
  # after. Empty for a volume that carries no label; what to call that one is a policy this has no
  # business having, so it says what it found and nothing more.
  # `identifier` is the format-qualified stable identity used to select a particular volume; it is
  # not a display name and does not change when the label does.
  #
  # `readOnly` is the caller's decision and not the volume's: the namespace mounts the system
  # install read-only because it is the system's own files, not because the disk objects. A mount
  # asked for read-write of a device that says otherwise is read-only anyway, the device having the
  # last word -- which is what the answer reports.
  #
  # Mounting the same source twice hands back a second channel to the same root rather than reading
  # it again -- which is what lets the namespace answer a second opening of a mount point without
  # having to give away the handle it holds. A second mount asking for different access keeps what
  # the first one established, for the same reason: it is the same volume.
  # `format` is what the format calls itself -- "FAT32", "desktopfs", "archive". It is a display
  # name and not a match key: nothing chooses a format by it, and probe below explains why there is
  # nothing to choose by. It is here because the alternative is printing the service name, which is
  # a second name for the same thing and the wrong one to show a person.
  mount @0 (source :Text, readOnly :Bool) ->
      (root :UInt32 $Rpc.handle(channel), label :Text, identifier :Text, readOnly :Bool,
       format :Text);

  # Keeps `source` as it is now, under a name.
  #
  # kNoCall is a format that cannot -- one that overwrites has nothing to keep, because the state
  # being named is the state its next write destroys. kExists is a name the volume already holds and
  # kInvalid one it cannot hold. kNotFound is a source nothing answers to.
  #
  # It costs nothing and takes no time: a format that never overwrites already has every block of
  # the current state on the disk, so this is a name and a root written beside the ones already
  # there. What it costs is that the space a later write would have given back cannot be, until the
  # snapshot is forgotten -- see forget below, and services/storage.md.
  snapshot @2 (source :Text, name :Text) -> ();

  # What `source` has been kept as, oldest first. Empty for a format that keeps nothing.
  snapshots @3 (source :Text) -> (names :List(Text));

  # Drops one, and takes back whatever no live root is still using.
  #
  # The expensive half, and deliberately: what is still needed is what any root can reach, so this
  # walks all of them. kNotFound is a name the volume does not hold.
  forget @4 (source :Text, name :Text) -> ();

  # Whether this can read `source`, and what the volume calls itself if it can.
  #
  # How a volume is matched to a format. Every program whose manifest declares a `filesystems` key
  # is asked, and the first that recognises the volume is the one that mounts it. There is no table
  # anywhere saying which format a volume holds, because a volume already says so in its first
  # block -- and a name in a manifest that had to agree with what somebody wrote on a disk would be
  # a second place for that answer to be wrong.
  #
  # Probing is mounting, so a source recognised here is one the mount above then answers out of what
  # it read. A source nothing recognises costs one read of its first block per format.
  probe @1 (source :Text) -> (recognised :Bool, label :Text, identifier :Text, format :Text);

  # How much room `source` has, in the format's own blocks.
  #
  # kNotFound is a source nothing answers to and kNoCall a format that cannot say -- which is a real
  # answer rather than a failure, an archive already in memory having no free space and no way to
  # have any.
  #
  # **What `freeBlocks` is not is how much a caller can write.** A copy-on-write format spends
  # blocks for the data, for every pointer node above it and for the object table, so one byte
  # written to an existing file costs more than one block; and a block a snapshot still points at
  # stays spent after the file that used it is gone. See services/storage.md.
  #
  # Asked rather than reported by mount, because on some formats it costs a scan of the whole
  # allocation table -- and a mount should not pay for a question only df asks.
  space @6 (source :Text) ->
      (blockSize :UInt64, totalBlocks :UInt64, freeBlocks :UInt64, files :UInt64);

  # Surprise-removes a nonessential source. Cached pages are revoked rather than written back and
  # existing handles fail with kCanceled. kNotFound means this format never mounted the source.
  unmount @5 (source :Text) -> ();
}

# A directory, and the whole of what a caller holding one may reach.
#
# Resolution is one component per call rather than a path, which is not a limitation being worked
# around. A Directory handle is the capability: there is no ambient root for a path to start from
# and nothing for a ".." in one to escape to, so what a program can open is exactly what it was
# given a directory of. This is the reasoning Loader.launch gives for taking one name resolved
# within /Desktop/Apps rather than an archive path.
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

  # What a symbolic link names, which is the whole of what one is: a name and the text it stands
  # for. kInvalid is a name that is not a link, and kNotFound one the directory does not hold.
  #
  # A method rather than a field of the listing, because a target is as long as a path and a listing
  # is a batch of sixty-four entries -- and rather than reading the link as a file, because a caller
  # walking a path wants the text and not a pageset it would have to map to see one line of it.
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

  # What a directory says about itself, which is what File.info says about a file.
  #
  # It has to be asked rather than read out of a listing: what a directory knows about itself is in
  # the entry its *parent* holds, and a caller walking to one has openDirectory'd each component
  # rather than listed it. Without this every directory reports the epoch, which is what `ls -l`
  # shows in every column of a directory of directories.
  #
  # A root has no parent and so no entry, and answers zero -- the same "unknown" a format that
  # records no times answers with. There is no size: a directory's length is not a thing the
  # formats agree on, and DirectoryEntry already says zero for one.
  info @3 () -> (modified :UInt64, readOnly :Bool, inode :UInt64);

  # Makes a name, and hands back what open() would have. kExists is a name that is already here,
  # kAccess a directory that may not be written to, and kBadFormat a name this format cannot hold.
  #
  # A file rather than a channel for a directory: creating a directory answers with no handle at
  # all, because what a caller does next is openDirectory it, and a call that returned either
  # interface would be a call whose result a caller cannot type.
  create @4 (name :Text, directory :Bool) -> (file :UInt32 $Rpc.handle(channel));

  # Takes one out. kNotFound is a name this directory does not hold and kNotReady a directory that
  # still holds something -- which is refused rather than emptied, because what is in it is
  # somebody else's to take out.
  #
  # **What it does not do is invalidate what is already open.** A file whose name has gone keeps its
  # pages for as long as anything holds them, and the blocks behind it have been given back -- so
  # writing through such a mapping writes over whatever took those blocks next. POSIX says a removed
  # file stays readable until the last descriptor closes, and making that true here needs the cache
  # to hold a file open past its name, which is what the phase that collects them will add.
  remove @5 (name :Text) -> ();

  # Gives one of the things here a different name.
  #
  # Within one directory, which is what a directory-as-capability makes natural: a move that crosses
  # directories is two directories' business and neither of them is in a position to speak for the
  # other. kInvalid says so, and reaches a caller as EXDEV -- the answer a move between file systems
  # already gives, and one every caller handles by copying and removing.
  #
  # kExists is a name already here and kNotFound one that is not.
  rename @6 (name :Text, to :Text) -> ();

  # Changes the recorded modification time of one name. Like changing a file's length, this is a
  # parent operation because the parent is where formats such as FAT keep the timestamp. The value
  # is whole seconds since the epoch; access times are not part of the filesystem contract.
  setModified @8 (name :Text, modified :UInt64) -> ();
}

# A file, which is its pages.
#
# **There is deliberately no read.** A file is a pageset, so reading one is mapping it and touching
# memory: no system call, no message and no copy once a page has arrived. A read method would be a
# copy that does not have to happen, a message that does not have to be sent, and -- worse -- a file
# system service having to read its own file's bytes, which means either faulting on a pageset it is
# itself the pager for or keeping a second path to those bytes that does not go through the cache.
# See services/files.md.
#
# A terminal, a pipe and a socket are not files and are not mappable. When they exist they get an
# interface of their own and a Directory hands out either.
interface File {
  info @0 () -> (size :UInt64, modified :UInt64, readOnly :Bool, inode :UInt64,
                 executable :Bool);

  # The file's pages, and the window of them that is the file.
  #
  # Every caller that opens the same file is handed a window onto the same pageset, which is what
  # makes the cache one copy of a file rather than one per reader. The handle carries read and
  # execute and nothing else: the pages are the cache, and one writable mapping of them would be a
  # writable mapping for everybody.
  #
  # `offset` is where in the pageset the file begins, which is not always zero: the boot archive
  # already holds its files page-aligned in one pageset and hands out windows onto it. Bytes between
  # `size` and the end of the last page read as zero.
  # `modified` and `readOnly` are what info() says, and are here as well so that opening a file
  # does not cost a second message to ask. This is the same reasoning that already has `size` in
  # both: map() is "give me it, and tell me what it is", and a caller that has mapped a file has
  # everything stat() reports without asking again.
  # The handle carries write as well when the mount allows it and the file is not itself read-only,
  # which is what makes writing through the mapping possible at all: a page arrives read-only even
  # in a writable window, and the first write to one asks this service where the bytes will go before
  # it is allowed. A caller that only means to read asks for a read-only mapping and the extra right
  # costs it nothing.
  map @1 () -> (pages :UInt32 $Rpc.handle(pageset), offset :UInt64, size :UInt64,
                modified :UInt64, readOnly :Bool, inode :UInt64, executable :Bool);

  # Writes back everything written through the mapping that has not reached the volume yet.
  #
  # Which the caller has to ask for, because nothing else knows when it matters: the pages are the
  # cache and the kernel will not push them out on its own -- see services/files.md. A file is also
  # flushed on a timer, so this is "now" rather than "at all".
  flush @2 () -> ();

  # Sets the file's length, finding room for it or giving room back, and answers with what it is
  # afterwards. kAccess is a file that may not be written to and kNoMemory a volume with no room.
  #
  # Growing a file grows its pages, so a caller that had mapped it has to map it again to reach the
  # new ones: a mapping keeps the window it was given.
  setSize @3 (size :UInt64) -> (size :UInt64);
}
