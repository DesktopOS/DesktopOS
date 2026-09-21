@0xf4b6cd44e88b40fd;

using Rpc = import "/base/rpc/desktop.capnp";

# Namespace root, including /Volumes and /Desktop. Callers walk Directory channels
# one component at a time through the VFS client library. Mounted filesystems serve
# their subtrees directly. See services/files.md for authority limitations.
interface Vfs {
  # The device is the identity of the namespace's own synthetic directories. A walk begins with it
  # and replaces it whenever Directory.openDirectory says it crossed a mount.
  root @0 () -> (root :UInt32 $Rpc.handle(channel), device :UInt64);

  # Every mount this namespace has made, in the order it made them.
  #
  # The one place the mount table is. It is a private list in this service and nothing else has ever
  # seen it, which is why `mount` and `df` could not be written.
  #
  # Reading it grants nothing root() does not. A mount point is a name here rather than a directory
  # somebody has to be able to reach, so this says where the tree was assembled from without handing
  # out any part of it -- which is the same distinction the note above draws about resolve(path).
  #
  # Cheap, and free of anything that has to be read off a disk. How much room a volume has is a
  # separate question for that reason: answering it costs a scan on some formats, and a mount table
  # should not.
  mounts @1 () -> (mounts :List(Mount));

  # How much room the volume mounted at `target` has, in the format's own blocks.
  #
  # Here rather than asked of the file system directly, because the caller has a path and only this
  # service knows which source a path is a mount of. kNotFound is a target nothing is mounted at and
  # kNoCall a format that cannot say.
  #
  # **Free blocks is not bytes a caller can write** -- see the note on FileSystem.space and
  # services/storage.md.
  space @2 (target :Text) ->
      (blockSize :UInt64, totalBlocks :UInt64, freeBlocks :UInt64, files :UInt64);

  # Puts every mounted volume onto its device, and says how many would not go.
  #
  # Here rather than asked of each file system for the reason `space` is here: the mount table is
  # this service's and nothing else has ever seen it, so nothing else can ask every format in turn.
  #
  # Each mount is asked, and one that fails is counted while the rest are still asked -- a volume
  # that cannot be written is not a reason to leave the others dirty. The two counts are what
  # happened rather than an error, so a caller that must stop the machine anyway learns what it is
  # stopping on. kNotFound is a namespace that has not been assembled yet.
  #
  # What a clean stop is made of; see services/power.md.
  flush @3 () -> (flushed :UInt32, failed :UInt32);
}

# One mount, as the namespace made it.
struct Mount {
  # Where in the tree it is, as an absolute path: "/Desktop", "/Volumes/Work". A link such as /Home
  # is not a mount and is not here -- it is a second name for a place, not a second mount of it.
  target @0 :Text;

  # What was mounted, as the partition layer names it in services/volumes/volume.capnp, or the
  # literal "archive".
  source @1 :Text;

  # What the format calls itself, and the service name that answered for it. The first is what a
  # person is shown; the second is what something meaning to ask that format again would open.
  format @2 :Text;
  service @3 :Text;

  # The identity a path walk carries, which is the st_dev half of the pair stat() reports.
  device @4 :UInt64;

  # Whether nothing may change it. The namespace's decision rather than the volume's: /Desktop is
  # the install this machine is running out of, and a system that can overwrite the binary it is
  # executing is one bad program away from not booting.
  readOnly @5 :Bool;

  # What the volume calls itself, which is what the mount point was named after -- not always the
  # same, because a second volume with the same label gets a numbered name and keeps its label.
  label @6 :Text;

  # The stable identity the boot configuration names volumes by. Not a display name, and it does not
  # change when the label does.
  identifier @7 :Text;
}
