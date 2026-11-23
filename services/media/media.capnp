@0xa559c13889beb3ef;

using Rpc = import "/base/rpc/desktop.capnp";

# What the Media service gives Previewer: media extensions (library/media/extensions.md), each a
# process the service starts for the connection asking, restricted to nothing but the channel it
# serves, and ends when that connection closes. See services/media.md.
interface MediaExtensions {
  # The installed extension, not turned off, that reads containers of `type`, one of
  # <media/streams.h>'s kContainerTypes: its program's path, and the channel its process serves
  # media_extension.capnp's MediaExtension on. The channel is absent when this connection was given
  # that extension's already, which serves this too, and `program` empty when no extension reads it.
  reader @0 (type :Text) -> (program :Text, extension :UInt32 $Rpc.handle(channel));

  # As reader, for the extension that decodes `codec`, named as a manifest names it.
  decoder @1 (codec :Text) -> (program :Text, extension :UInt32 $Rpc.handle(channel));
}
