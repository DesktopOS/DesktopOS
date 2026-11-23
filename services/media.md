# The Media service

`Media` ([media.cpp](media/media.cpp)) starts [media extensions](../library/media/extensions.md) for
Previewer. It serves `MediaExtensions` ([media.capnp](media/media.capnp)) as `media`, which no bundle
may declare ([what a bundle may use](../library/loader.md#what-a-bundle-may-use)); Files, the Viewer,
the Open service and the test suite declare it so that they can give it to the Previewer they start,
as an optional entry of its restriction
([previews](../library/ui/files.md#decoding-pictures-and-reading-text)).

- **`reader(type)` and `decoder(codec)`** answer the extension that reads a container of a type
  `media::identify` names, or decodes a codec by its manifest name: its program's path, and the
  channel its process serves the [protocol](../library/media/extensions.md#the-protocol) on. The
  extension is the first, in order of path, of those the
  [application catalog](../user-include/applications/catalog.h) lists that claim it and that
  `system.media`'s `disabled` does not name. The catalog is read again at each ask, so a bundle
  copied into `/User/Apps` is used at the next. No extension is an empty path.
- **One process for each connection and extension.** The first ask a connection makes that an
  extension answers starts its program, restricted to nothing: no service, not even the log, no file,
  and at most 1 GiB of memory, with the channel its one handle. Later asks of the same connection
  that the same extension answers give its path and no channel, since the connection has it already.
- **Ending.** When a connection closes, as Previewer's does when it ends, the service ends every
  extension it started for it.

The service logs, as warnings, an extension it could not start and settings it could not read; an
extension, which has no log, says nothing.

## Settings

`system.media` ([settings.json](media/settings.json)) has one key, `disabled`: the programs, by path,
of the extensions not to use. A change applies to the next ask; an extension already serving a
Previewer goes on until that Previewer ends.
