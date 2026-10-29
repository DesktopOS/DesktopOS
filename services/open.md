# Opening programs

The Open service opens programs as themselves, for the desktop and for any program that declares
`open`. It is the broker [security.md](../security.md#opening) describes: what it starts has what
its own declaration gives it, not the authority of whoever asked, and is given a typed intent rather
than an argument vector. [open.capnp](open/open.capnp) is its interface, and
[open.cpp](open/open.cpp) the service.

The service identifies its caller by the connection the Loader made (`Provider.connect`'s session,
application and scopes), never by anything in a message. It holds `loader:open`, which only it
declares, and starts every program through an [opened launch](../library/loader.md#opened-programs).

## Opening an application

`Open.application` opens an installed application: `path` is an entry's path in the
[application catalog](../user-include/applications/catalog.h), the program under `/Desktop/Apps` or
a bundle's, and `entry` names one of that program's [launch entries](../apps/shell/launcher.md#application-entries),
whose arguments it starts with, or is empty for none. A path the catalog does not list, or an entry
the program does not have, is `kNotFound`, so a caller can start only what is installed, with only
the arguments its own manifest gives it. A program that opens no windows runs in a Terminal of its
own, unless it is given an intent, which a Terminal could not pass on.

An installed bundle, opened this way or by a command line that names it, first goes through the
[Policy service](policy.md#the-review-sheet), which shows its review sheet the first time and
answers with what the person approved; the opening carries that to the Loader. Declining the sheet
fails the call with `kCanceled`.

`Open.command` runs a command line as a person typing it would: the first argument names the
program, as a bare name or an absolute path, and the rest are passed without expansion. Arguments
are a way to drive a program, so only a caller given `open:command` may: the Shell, for the
launcher's Run row, and the test suite. A bundle cannot declare a scope of `open`. Both answer with
the program's process, which can wait for it and read its exit code.

## Intents

An intent is what an opened program is given to act on: a URL, files, and the kind of document
they are, each optional. The Open service gives one to the program as a startup handle,
`base::kIntentStartupHandle`, a channel holding one message, and the program takes it with
`open::takeIntent` ([intent.h](../user-include/open/intent.h)); `libopen.so` holds both, and the
interface's code. One carries at most `Intent::kMaximumUrl` bytes of URL and
`Intent::kMaximumFiles` files.

An intent's files are added to what the opened program sees, so a caller can give a program only
files it sees itself: the Loader checks each against the caller's view, and refuses the launch with
`kAccessDenied` otherwise.

The Settings application takes `settings:<domain>` and shows that domain, which is how the
launcher's Settings menu opens it.

`useOpening` in [opening.cpp](../apps/testsuite/opening.cpp) runs AccessProbe as a command line and
installs it as a bundle with launch entries, to check what opened programs see, intents, widening a
running program's view, and the refusals, the powerbox's included. Choosing a file needs a person,
so the dialog itself is checked by hand.

## File types

A file's type is a media type from the system's registry, [types.json](../library/applications/types.json),
which the build checks with the parser the system reads it with and installs as
`/Desktop/Data/Types.json`. The registry is on the sealed system volume, so nothing installed later
adds a type or changes how one is recognized. Each type has a description, the broader types it
conforms to, the extensions that name it, and marks: conditions on its first 4 KiB, each bytes or
ASCII text at an offset, every condition of one mark holding. HTML conforms to text and text to
data, `application/octet-stream`; a family such as `image/*` is a type of its own that its members
conform to. A folder is `inode/directory`, which conforms to nothing. `Types` in
[types.h](../user-include/applications/types.h) reads the registry.

A file's contents decide its type first, and its name only refines it (`Types::identify`):

- Contents carrying a type's mark are that type, the narrower of two whose marks both match where
  one conforms to the other.
- Unmarked contents are text if they are UTF-8 with no control characters but tabs, line and page
  breaks and Escape, and data otherwise.
- The extension, from the name's last dot, makes that more specific where it names a type that
  conforms to it: text named `.cpp` is C++ source and XML named `.svg` an SVG picture, but a PNG
  named `.txt` is still a PNG, and so is binary data named `.txt` data. Unmarked contents that are
  not text take their extension's type unless it is a text format.
- An empty file is the type of its extension, or text.

Each type's lineage, itself and what it conforms to, runs nearest first, each type after every one
there that conforms to it, so an SVG picture's runs through pictures, XML and text before data. The
`file types` host test checks the registry and these rules.

## The powerbox

`Open.choose` shows an open or save dialog for a program and gives the program the file chosen,
which is the consent: the program sees nothing of the folders browsed. Programs reach it through
`ui::files::SystemFileDialog` ([files.md](../library/ui/files.md#dialogs)).

- **Where it is drawn.** The program makes a dialog of one of its windows with `Window.dialog`
  (`window::Window::makeDialog`) and passes its channel to `choose`. The service draws a
  `FileDialog` in it with the UI library ([chooser.cpp](open/chooser.cpp)), listing folders as the
  service sees them, the whole namespace. The compositor keeps the program's window modal to it, as
  for any dialog of the program's, and charges it to the program.
- **What is given.** Once the person chooses, the service asks the Loader to widen the program's
  view (`Loader.widen`, see [opened programs](../library/loader.md#opened-programs)): the file, to
  read for Open and to write for Save, where a file that does not yet exist may be made. Only then
  does `choose` answer with the path, which the program opens as any other. A program that sees
  the whole namespace is given nothing more.
- **Ending.** Cancel, Escape and the dialog's close button fail the call with `kCanceled`. A program
  that closes its connection while the dialog is shown, as `SystemFileDialog::cancel` does, closes
  the dialog.

The program is given a path rather than a channel to the file because the C library's descriptors
are paths walked from the root (see [descriptors](files.md#libc-descriptors-and-concurrency)), so a
widened view works for every program, ported ones included, where a handed channel would need each
to be written for it. Views hide and never rename, so the path means the same thing in the program
as in the dialog.

### Saved grants

Each file given is kept, with the program it was given to and a token, by the
[Policy service](policy.md), which keeps what a person allowed each application, in
`/User/State/Policy/Grants.json`, which no file view lets be written (see
[file views](files.md#file-views)). `choose` answers with the token, and the program keeps it, as in
a list of recent files. In a later run, `Open.redeem` with the token gives the program the file
again, and `Open.forget` forgets it, as a person can on the Settings window's
[Privacy page](../apps/settings/README.md#privacy). A token is honored only for the program it was
given to, as the Loader names it to its services, and gives nothing to any other. A file given again
keeps its first token, and becomes writable if it is given to write. A program keeps at most
`Grants::kPerApplication` (256) grants, past which the one given longest ago goes.
[grants.h](policy/grants.h) holds the rules, which the `policy grants` host test checks.

Grants are kept only for applications: the system's programs and what is inside a bundle
[installed](../library/loader.md#installed-bundles) in `/User/Apps`, which nothing confined can
change. A program anywhere else is named by its path, and whatever can write that path decides what
runs under the name, so it is given the file it chose and an empty token, and redeems nothing.

## Limitations

- **Nothing opens files yet.** There are no file associations, so nothing chooses a program for a
  file, and the Files application cannot open one.
- **Identity is a path.** An installed bundle is identified by where it is, so moving or
  reinstalling it elsewhere leaves its grants behind. A program that is not opened, such as a
  script's interpreter, keeps its grants under the interpreter's name.
- **Programs launched before a file is chosen** do not see it; what the program launches from then
  on does.
- **Saving through a temporary file.** A program given one file cannot write a temporary file beside
  it and rename it over the chosen one; it must write the file itself.
- **The powerbox can be imitated.** A program can draw something that looks like the file dialog in
  a window of its own. That gains it nothing it could not already reach, but the dialog is drawn in
  the program's window rather than on the [trusted path](windows.md#the-trusted-path), so a person
  cannot tell them apart.
