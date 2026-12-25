# Viewer

`Viewer` shows pictures, animations, films, recordings, fonts and documents in a window, one at a
time: whatever a [preview](../../library/ui/files.md#previews) shows, through the same
`PreviewPane` ([preview_pane.h](../../user-include/ui/files/preview_pane.h)) and the same helper,
Previewer, started for each file restricted to reading only that file. It is opened from the
launcher, run as `Viewer [--at file] [file or folder...]`, where `--at` names the file among them to
show first, or opened with files; the line an opening names is a document's page. It declares each type it
shows ([viewer.json](viewer.json), and `kShown` in [playlist.h](playlist.h)): pictures (`image/*`),
the fonts and PDFs Previewer draws, and the recordings and films in the containers the
[media engine](../../library/media/README.md) reads and in those it identifies for
[media extensions](../../library/media/extensions.md) to read, each by its own type; with no
extension installed that reads one, such a file shows its format and that it cannot be played. The
[Open service](../../services/open.md#choosing-an-application) chooses the system's program before
a bundle declaring the same type, so the Viewer opens them before Chromium, which declares many of
them too. It declares folders (`inode/directory`) as well, which Files, first by name, still opens
unless a person chooses the Viewer in Open With. Each opening starts a window of its own, which after
a restart [comes back](../../services/restore.md) with what it was opened with, showing the same file
and page.

It reads nothing it was not given. An opened program sees the files it was opened with and
nothing else ([the powerbox](../../services/open.md#the-powerbox)), and the Viewer declares no
folders, so a folder it shows is one a person opened with it. It never reads a file's contents
itself: Previewer decodes each file as it is shown, or as it is decoded ahead of being shown, and
until then the Viewer knows a file by its name and what listing its folder said.

## Playlists

The window goes through what it was opened with in order: each file as it is, whatever it holds,
and in place of each folder what is in it and in the folders within it, depth first: the folder's
files sorted by name as Files sorts them, then each folder within it, in the same order, the same
way, down to 32 folders deep. Hidden files and folders are left out, as is a folder reached again
through a link. A file in a folder goes on the playlist when the type its name gives
(`Types::byExtension`) is one the Viewer declares, or is any file at all where the registry of
types could not be read.

No file is opened to make the playlist, since a folder may hold many, or be on a network share where
each file read is slow: the Viewer lists each folder once and takes each file's size and time from
the listing. A file whose name says it is a picture or a film but which holds something else is on
the playlist all the same, and shows as a preview shows a file it cannot decode, as a card saying
so, when it is reached. Each folder's files go on the playlist as it is listed, so the first is
shown while the rest are still being looked through. The order is
[playlist.cpp](playlist.cpp)'s, which the `viewer playlist` host test checks:

- **Shuffle** goes through the files in a random order, starting with the one shown, and
  **Repeat** goes on from the last to the first, and back from the first to the last; a shuffled
  playlist that repeats is shuffled again each time round, not starting with the file just shown.
  A file found while a shuffled playlist is being gone through goes at a random place among the
  files not yet shown, so a slide show started before a folder has been looked through takes in
  what is found later.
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

The pane fills the window and shows the file as a preview shows it, with its status line and a
document's page buttons. It is given the window's size, so a picture, a page or a specimen is
decoded for the room there is and drawn again as the window changes (`PreviewPane::give`). A film
is decoded for the screen instead, since it is drawn larger or smaller as the window changes rather
than decoded again, which would start it over.

Over the foot of the file, above its status line, lies the HUD, a panel in the
[HUD look](../../library/ui/style.md#hud-surfaces), translucent enough for the picture to show
through it. Its first row is the file's name, and where it
is in the playlist (`3 of 12`) when there is more than one. Its second holds the controls, each a
symbol with its name as its tooltip:

- **Previous** and **Next**, while there is more than one file, enabled where there is a file
  there.
- For a recording or film, its **Play** or **Pause** between them, and its slider and the time
  played after them: the pane's own controls (`PreviewPane::controls`), which the Viewer lays here
  rather than on the pane (`Options::controls`). A film that could not be shown playing says so in
  their place, and a recording with no sound output to play on has none. At their end, how loud it
  plays: a speaker muting and unmuting it, and a slider from 0 to 100 percent of the way up the
  same decibel scale as the system's volume, which every Viewer window plays at and the `volume`
  and `muted` settings keep ([recordings](../../library/ui/files.md#recordings)).
- The **Playlist**, and the **Slide Show**, **Shuffle** and **Repeat** while there is more than
  one file, each a [latched](../../library/ui/style.md) button pressed while on.
- **Full Screen**, or **Leave Full Screen** in full screen.

The HUD hides, with the cursor, three seconds after the pointer last moved over the window, unless
the pointer is over it, and shows again as the pointer moves, for three seconds as another file is
shown, and as playback skips, plays or pauses, or the volume changes, saying what changed. It stays
over a recording, whose card it hides nothing of, and over a recording or film that is paused or has
ended.

The playlist, while it is on, is a list along the window's left side of every file on the
playlist, in the order they were given and found rather than the order they are shown in, which
grows as folders are listed. The file shown is selected in it, and selecting another, with the
pointer or the keys, shows that one. A name too long for the list shows whole over its row as the
pointer reaches it (a table's [tip in place](../../library/ui/README.md#tooltips)). Between the list
and the file is a [splitter](../../library/ui/README.md#splitters), which a person drags to make the
list wider or narrower, from 120 units to all but 160 of the window's width; the width they leave
it at is the `playlistWidth` setting, so it lasts. The file is decoded for the room the list
leaves.

Full screen hides the status line, leaving the file, the HUD and the playlist if it is on; Escape
leaves it as well. With nothing opened the window says what to open, with **Open…** and
**Open Folder…** buttons that run the commands of those names, and with nothing that can be shown
among what was, it says so.

## Commands

The window's [commands](../../library/ui/commands.md), which its menu lists and its keys run, in
this order:

| Command | Id | Keys | |
|---|---|---|---|
| Open… | `open` | Super+O | Show a file chosen in the system's dialog instead |
| Open Folder… | `open-folder` | Super+Shift+O | Show what is in a folder chosen in the system's dialog instead |
| Go › Previous, Next | `previous`, `next` | Left, Right | The file before or after the one shown |
| Go › First, Last | `first`, `last` | Home, End | |
| Go › Previous Page, Next Page | `previous-page`, `next-page` | Page Up, Page Down | Of a document |
| Playback › Play or Pause | `play` | Space | The recording or film shown |
| Playback › Back, Forward by a short skip | `skip-back`, `skip-forward` | `,` `.` | Through the recording or film shown, as far as `shortSkip` says, no further than its start or end; titled with the distance, as Back 15 Seconds |
| Playback › Back, Forward by a long skip | `long-skip-back`, `long-skip-forward` | `;` `'` | As far as `longSkip` says |
| Playback › Shuffle | `shuffle` | Control+H | Checked while on |
| Playback › Repeat | `repeat` | Control+T | Checked while on |
| Volume › Volume Up, Volume Down | `volume-up`, `volume-down` | Up, Down | A step of 10 on the volume's scale, 5 dB; Volume Up unmutes |
| Volume › Mute | `mute` | M | Checked while muted |
| Playlist | `playlist` | Control+L | Checked while the playlist shows |
| Slide Show | `slideshow` | F5 | Checked while it runs |
| Full Screen | `fullscreen` | F11 | Checked while full screen; Escape also leaves it |
| Settings | `settings` | Super+, | |
| Close | `close` | Super+W | |

The keys reach the commands only where the control with the focus does not take them, as a
slider takes Left and Right, the playlist Up and Down (so the volume keys reach the commands once
something else has the focus), and the playlist a character when a file's
name begins with it ([keys](../../library/ui/commands.md#keys)).

### The media keys

A keyboard's [media keys](../../services/windows.md#media-keys) control the window while it shows a
recording or film: play/pause does as Play or Pause does, next and previous as Next and Previous
do, and stop pauses it at its start. They keep doing so while another window has the focus, unless
that one has something to play or another program started playing since. A window showing anything
else leaves them alone.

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
| `playlist` | off | Show the playlist along the window's left side |
| `playlistWidth` | 240 | How wide the playlist is, 120 to 2000 units, as dragging its splitter leaves it |
| `volume` | 100 | How loud recordings and films play, 0 to 100 percent of the way up the system volume's decibel scale |
| `muted` | off | Play them without sound, keeping `volume` |
| `shortSkip` | 15 | Seconds a short skip goes, 1 to 3600 |
| `longSkip` | 60 | Seconds a long skip goes, 1 to 3600 |
| `shortcuts` | none | Keys for the [commands](#commands) in place of their own, by id; see [rebinding](../../library/ui/commands.md#rebinding) |

`Viewer --smoke` and `Viewer --settings --smoke` present a frame and exit; the target window tests
run them.

## Limitations

- A file in a folder is known by its name, so one with no extension, or one its type registry
  does not know, is left out of the playlist even when it holds a picture.
- Files dropped on the window are not shown.
- Video decoded on the GPU is shown from where it was decoded only where the compositor composes
  on the GPU; elsewhere it is read back and copied to the surface embedded beneath the picture, as
  in a preview ([films](../../library/ui/files.md#films)).
