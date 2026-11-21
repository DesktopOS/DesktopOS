# Viewer

`Viewer` shows pictures, animations, films, recordings, fonts and documents in a window, one at a
time: whatever a [preview](../../library/ui/files.md#previews) shows, through the same
`PreviewPane` ([preview_pane.h](../../user-include/ui/files/preview_pane.h)) and the same helper,
Previewer, started for each file restricted to reading only that file. It is opened from the
launcher, run as `Viewer [file or folder...]`, or opened with files. It declares each type it
shows ([viewer.json](viewer.json), and `kShown` in [playlist.h](playlist.h)): pictures (`image/*`),
the fonts and PDFs Previewer draws, and the recordings and films in the containers the
[media engine](../../library/media/README.md) reads, each by its own type. The
[Open service](../../services/open.md#choosing-an-application) chooses the system's program before
a bundle declaring the same type, so the Viewer opens them before Chromium, which declares many of
them too. It declares folders (`inode/directory`) as well, which Files, first by name, still opens
unless a person chooses the Viewer in Open With. Each opening starts a window of its own.

It reads nothing it was not given. An opened program sees the files it was opened with and
nothing else ([the powerbox](../../services/open.md#the-powerbox)), and the Viewer declares no
folders, so a folder it shows is one a person opened with it. It never reads a file's contents
itself: the Open service's [sniffer](../../services/open.md#the-sniffer) gives each file's type,
and Previewer decodes it.

## Playlists

The window goes through what it was opened with in order: each file as it is, whatever it holds,
and in place of each folder the files directly in it of the types it declares, sorted by name as Files sorts them, leaving out hidden files and the folders within it. A folder's types
are asked of the Open service sixteen files at a time (`Open.handlers`), and the first file is shown
as soon as its batch is known, while the rest are still being looked at; a file the sniffer cannot
answer for, as one removed meanwhile, is known by its name. The order is
[playlist.cpp](playlist.cpp)'s, which the `viewer playlist` host test checks:

- **Shuffle** goes through the files in a random order, starting with the one shown, and
  **Repeat** goes on from the last to the first, and back from the first to the last; a shuffled
  playlist that repeats is shuffled again each time round, not starting with the file just shown.
  Both are settings, so they last.
- **A recording or film** plays as it is shown, as in a preview, and the window goes on to the
  next file at its end.
- **The slide show** goes on from anything else after the interval, five seconds unless the
  settings say otherwise, and waits for a recording or film to end; it ends at the end of a
  playlist that does not repeat.

While a file is shown, the next is decoded in a helper of its own, so moving on shows it at once:
the helper decodes its first picture, page or frame and waits, playing nothing, until it is shown
(`ui::files::decodeAhead` and `present` in [preview.h](../../user-include/ui/files/preview.h)).
The window keeps two helpers, the one showing the file and the one decoding the next, and moving
on makes the second the first. A file decoded for another size than the window now has, or a
file moved to out of order, is decoded when it is shown.

## The window

A toolbar along the top holds the previous and next buttons, the slide show's, Shuffle and Repeat,
where the file shown is in the playlist (`3 of 12`), and Full Screen. Below it the pane shows the
file as a preview shows it, with its status line and its controls: a recording's button and
slider, a film's the same over its picture, which hide while it plays with the pointer still
([films](../../library/ui/files.md#films)), and a document's page buttons. It is given the window's size, so a picture, a page or a
specimen is decoded for the room there is and drawn again as the window changes
(`PreviewPane::give`). A film is decoded for the screen instead, since it is drawn larger or
smaller as the window changes rather than decoded again, which would start it over.

Full screen hides the toolbar and the status line, leaving the file and, for a recording or film,
its controls, a film's over it and hiding with the cursor as it plays; Escape leaves it. With nothing opened the window says what to open, and with nothing
that can be shown among what was, it says so.

## Commands

The window's [commands](../../library/ui/commands.md), which its menu lists and its keys run:

| Command | Id | Keys | |
|---|---|---|---|
| Previous, Next | `previous`, `next` | Left, Right | The file before or after the one shown |
| First, Last | `first`, `last` | Home, End | |
| Play or Pause | `play` | Space | The recording or film shown |
| Previous Page, Next Page | `previous-page`, `next-page` | Page Up, Page Down | Of a document |
| Slide Show | `slideshow` | F5 | Checked while it runs |
| Shuffle | `shuffle` | Control+H | Checked while on |
| Repeat | `repeat` | Control+T | Checked while on |
| Full Screen | `fullscreen` | F11 | Checked while full screen; Escape also leaves it |
| Open… | `open` | Control+O | Show a file chosen in the system's dialog instead |
| Close | `close` | Control+W | |
| Settings | `settings` | Super+, | |

The keys reach the commands only where the control with the focus does not take them, as a
slider takes Left and Right.

## Settings

Settings runs `Viewer --settings`, a form over the application's domain `apps.viewer`
([settings.json](settings.json)) in a window of its own, as
[application settings windows](../settings/README.md#application-settings-windows) are; a change
reaches every Viewer window at once.

| Setting | Default | |
|---|---|---|
| `interval` | 5 | Seconds the slide show shows a picture or page, 1 to 3600 |
| `shuffle` | off | Go through the files in a random order |
| `repeat` | off | Go on from the last to the first |
| `shortcuts` | none | Keys for the [commands](#commands) in place of their own, by id; see [rebinding](../../library/ui/commands.md#rebinding) |

`Viewer --smoke` and `Viewer --settings --smoke` present a frame and exit; the target window tests
run them.

## Limitations

- A folder's playlist holds what is directly in it, not what is in the folders within it.
- Files dropped on the window are not shown.
- Video decoded on the GPU is shown from where it was decoded only where the compositor composes
  on the GPU; elsewhere it is read back and copied to the surface embedded beneath the picture, as
  in a preview ([films](../../library/ui/files.md#films)).
