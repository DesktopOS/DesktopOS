@0xcb910a29e26ec349;

using Rpc = import "/base/rpc/desktop.capnp";

# What the Loader will do for a program that holds a channel to it.
#
# A process is created holding one channel end, and this is what is spoken over it. So the answer to
# "what may this program do" is "whatever this interface offers", and a program that was given no
# channel can do none of it.
interface Loader {
  # Builds a process out of an image in the boot archive and starts it, answering with a handle to
  # it. The name is one component resolved within /Desktop/Apps rather than an archive path, so
  # callers do not depend on how the boot filesystem is laid out.
  #
  # The handle carries every right, which is what the caller needs in order to wait for the process
  # and to read the code it ended with. A caller that wants to hand it on with less duplicates it.
  #
  # kNotFound is an archive with no such app, and kBadFormat a file that is not an image this
  # can load.
  launch @0 (name :Text) -> (process :UInt32 $Rpc.handle(process));
}
