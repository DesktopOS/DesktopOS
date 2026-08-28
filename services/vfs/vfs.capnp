@0xf4b6cd44e88b40fd;

using Rpc = import "/base/rpc/desktop.capnp";

# The namespace: one tree, assembled at boot, with each readable volume under /Volumes and the
# system's own files at /Desktop.
#
# One method, because a directory is a directory: what this answers with speaks the Directory
# interface in services/filesystem/filesystem.capnp, and everything below a mount point is served by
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
}
