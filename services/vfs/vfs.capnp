@0xf4b6cd44e88b40fd;

using Rpc = import "/base/rpc/desktop.capnp";

# The namespace: one tree, assembled at boot, with each readable volume under /Volumes and the
# system's own files at /Desktop.
#
# One method, because a directory is a directory: what this answers with speaks the Directory
# interface in services/filesystem.capnp, and everything below a mount point is served by
# whoever mounted it rather than proxied through here.
#
# **There is deliberately no resolve(path).** A path is walked one component at a time from a
# Directory handle, by the caller -- see services/vfs/client.h, which is that walk written once.
# Putting absolute path resolution here instead would make this ambient authority: every program that
# could open this service by name would reach the whole tree, and containment would then have to be
# something this service knows about, which means something the Loader has to tell it. Left as it is,
# a container is a process handed a different root and nothing here changes at all.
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
