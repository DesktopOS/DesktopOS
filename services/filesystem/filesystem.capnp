@0xb2756ba1fa4a47be;

using Rpc = import "/base/rpc/desktop.capnp";

# What a directory says about one of the things in it. Not a handle: naming what is there and
# reaching it are separate steps, because listing a directory of a thousand files should not mint a
# thousand channels.
struct DirectoryEntry {
  name @0 :Text;
  size @1 :UInt64;
  directory @2 :Bool;

  # Seconds since the epoch, and zero for a format that records no times -- the boot archive is
  # one. Zero means unknown rather than 1970, and a caller that prints a date should say so.
  #
  # FAT keeps local time with no zone recorded anywhere on the volume, so what comes back is that
  # time read as UTC. Inventing a zone to shift it by would be wrong in a way that looks right.
  modified @3 :UInt64;

  # Whether the format says this may not be written. Nothing enforces it yet -- nothing can write
  # at all -- but it is what a listing reports and what stat() turns into a mode.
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
  # Mounting the same source twice hands back a second channel to the same root rather than reading
  # it again -- which is what lets the namespace answer a second opening of a mount point without
  # having to give away the handle it holds.
  mount @0 (source :Text) ->
      (root :UInt32 $Rpc.handle(channel), label :Text, identifier :Text);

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
  probe @1 (source :Text) -> (recognised :Bool, label :Text, identifier :Text);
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
  info @0 () -> (size :UInt64, modified :UInt64, readOnly :Bool, inode :UInt64);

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
  map @1 () -> (pages :UInt32 $Rpc.handle(pageset), offset :UInt64, size :UInt64,
                modified :UInt64, readOnly :Bool, inode :UInt64);
}
