@0xcb910a29e26ec349;

using Rpc = import "/base/rpc/desktop.capnp";

# What the Loader will do for a program that holds a channel to it.
#
# A process is created holding one channel end, and this is what is spoken over it. So the answer to
# "what may this program do" is "whatever this interface offers", and a program that was given no
# channel can do none of it.
interface Loader {
  # Launches an app and returns its process handle. Bare names resolve under /Desktop/Apps;
  # absolute paths use VFS. Bootstrap launches use the archive until the catalog is active.
  # Returns kNotFound for absent apps and kBadFormat for unsupported images.
  # The returned handle permits observation and control; duplicate with fewer rights to delegate.
  # Optional Stream channels supply stdin/stdout/stderr; absent streams use the default console.
  # Channels are transferred, so duplicate first if the caller needs to retain a handle.
  launch @0 (name          :Text,
             standardOut   :UInt32 $Rpc.handle(channel),
             standardError :UInt32 $Rpc.handle(channel),
             standardIn    :UInt32 $Rpc.handle(channel),
             arguments     :List(Text),
             environment   :List(Text))
         -> (process :UInt32 $Rpc.handle(process));
}
