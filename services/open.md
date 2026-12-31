# Opening programs

The Open service opens programs as themselves, for the desktop and for any program that declares
`open`: an application by name, the application that opens a file or a URL, or what text a person
selected names. It is the broker
[security.md](../security.md#opening) describes: what it starts has what its own declaration gives
it, not the authority of whoever asked, and is given a typed intent rather than an argument vector.
[open.capnp](open/open.capnp) is its interface, and [open.cpp](open/open.cpp) the service.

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
own, unless it is given an intent, which a Terminal could not pass on, or for a caller in a remote
session on [a second terminal there](ssh.md#a-second-terminal). An application declaring a
[single instance](#single-instances) that is already running is given the opening there instead. A
[Linux tool](vms.md#linux-tools) has no program of its own to start, so `linux` is started for it, in
a Terminal.

Every program the service starts, by any of its calls, may come forward: the service asks the
compositor to let its first window take the focus (`Compositor.allowActivation`), naming the caller
and then each program that launched it, one of which the compositor must find a person using. So the
launcher, Files and [`open`](#the-open-command) in a Terminal bring what they open to the front, while a
program in the background opening itself or another gets a window that waits behind
([activation](windows.md#activation)). A caller that goes on being used while the application is
open, as [`tui`](../apps/tui/README.md#opening-applications) is, passes `behind` to
`Open.application`: the window then stays behind, in the workspace
[lent to the caller](windows.md#windows-used-off-screen) if there is one.

An installed bundle, opened this way or by a command line that names it, first goes through the
[Policy service](policy.md#the-review-sheet), which shows its review sheet the first time, if it
declares anything a person is asked about, and answers with what the person approved; the opening
carries that to the Loader. Declining the sheet
fails the call with `kCanceled`. For a caller in a [remote
session](../library/loader.md#remote-sessions) it fails with `kRemote` instead of showing one, and what
opens is in the session too.

`Open.restore` opens an application to come back to one of its windows that is asleep, with what the
application itself kept for the window ([restore.md](restore.md)). Only the Shell may call it
(`open:restore`), and it names only the application and the window's id.

`Open.command` runs a command line as a person typing it would: the first argument names the
program, as a bare name or an absolute path, and the rest are passed without expansion. Arguments
are a way to drive a program, so only a caller given `open:command` may: the Shell, for the
launcher's Run row, and the test suite. A bundle cannot declare `open:command`. Both answer with
the program's process, which can wait for it and read its exit code, except where an opening was
given to a running instance: then `delivered` is set and there is no process.

`Open.tunnel` starts an installed [tunnel provider](network.md#providers), as the network service asks for
each one a person has turned on: as the application it is, after the same review, with the arguments its
manifest's `tunnel` section gives, and in the [background](../library/loader.md#background-programs). It fails
with `kAccessDenied` when the person did not approve `network:tunnel`. Only a caller given `open:tunnel`
may ask, which only the network service declares and no bundle may, and it is answered with a process it
can also ask to stop and end. The service keeps each provider's process, and ends one still running
before it starts it again.

`Open.linux` starts `linux --serve` for a Linux guest, which runs the [host's commands that its
applications ask for](vms.md#desktop-commands-of-applications), as itself and in the background. Only a
caller given `open:linux` may ask, which only VmManager declares, and it chooses nothing but the guest.

`Open.remoteCommand` runs a command line as `Open.command` does, in a remote session and on a terminal
it is given, for [`run`](ssh.md#run) in a login over SSH. Only a caller given `open:remote` may ask,
which only the SSH server declares and no bundle may. Its process can also be told of Ctrl-C.

## Intents

An intent is what an opened program is given to act on: a URL, files, each with where in it to
start, and the kind of document they are, each optional. The Open service gives one to the program
as a startup handle, `base::kIntentStartupHandle`, a channel whose first message is an `Opening`
holding it, and the program takes it with `open::takeIntent`
([intent.h](../user-include/open/intent.h)); `libopen.so` holds both, and the interface's code. One
carries at most `Intent::kMaximumUrl` bytes of URL and `Intent::kMaximumFiles` files.

An intent's files are added to what the opened program sees, so a caller can give a program only
files it sees itself: the Loader checks each against the caller's view, and refuses the launch with
`kAccessDenied` otherwise.

The Settings application takes `settings:<domain>` and shows that domain, which is how the
launcher's Settings menu opens it, and [Activity](../apps/activity/README.md) takes `activity:<page>`
and shows that page.

`useOpening` in [opening.cpp](../apps/testsuite/opening.cpp) runs AccessProbe as a command line and
installs it as bundles with launch entries and with `opens`, to check what opened programs see,
intents, files' types and the applications chosen for them, single instances, plumbing, URLs opened
by their scheme, widening a running program's view, recent documents, chosen folders, and the
refusals, the powerbox's and the sniffer's included.
Choosing a file and pressing Super+Shift+O need a person, so the dialogs and the key are checked by
hand.

## Single instances

An application runs once at a time when its manifest's `application` section says
`"instances": "single"`; `"multiple"`, the default, starts a process for every opening. The Open
service keeps the roster of running instances, by application
[identity](../security.md#identity): a system program by its name, an installed bundle by its
program's path, so a copy of a bundle anywhere else is another application, and a bundle named like
a system program, which is not installed, decides nothing for it. Claiming an instance takes the Open service, so an
application declaring a single one declares `open` too: the build refuses a system manifest that
does not, and the [application catalog](../apps/shell/launcher.md#application-catalog) treats a
bundle that does not as running as many times as it is opened, noting why
(`loader::checkInstances` in [manifest.h](loader/manifest.h)).

- **Opening a running instance starts nothing.** `Open.application`, `files`, `url` and `plumb`
  give it the opening instead and answer `delivered` with no process. Its files are first added to
  what it sees, as a launch's are: each as the caller sees it, with `Loader.widen`'s `grantor` and,
  for a plumb on a program's behalf, its `asker`, which the Loader checks as it checks a launch's;
  the files beside them it declares it reads with them are given as for a launch
  ([related files](#related-files)), and the files join its
  [recent documents](#recent-documents). A running bundle is not reviewed again.
- **Starting one registers it.** An opening of an application with no instance running starts it
  with an openings channel as `kIntentStartupHandle`, whose first message holds the opening's
  intent, and the service keeps the other end. Openings are serialized while one starts, so an
  opening made meanwhile finds the new instance rather than starting a second.
- **A copy started some other way claims the instance.** A command line, from the launcher's Run
  row (`Open.command` never gives one to a running instance, since only the program knows what its
  arguments mean), a shell or any other launcher, starts a process, which calls `Open.claim` as it
  starts. With no instance running, it becomes the instance and is given the openings channel; with
  one running, its own opening, which may carry its own arguments, is given to that instance, files
  as the claimant sees them, and the claimant ends. A program whose application does not declare a
  single instance is refused with `kInvalid`, and one claiming an instance it holds already, through
  openings it reads itself, with `kExists`, which leaves them where they are. Whether it declares
  one is read from its own manifest as it is then, or for a system program from the system's
  (`Catalog::readSingle`), not from every installed bundle's, since every program that opens a
  window claims.
- **Opening a window claims it.** A program joins its application's instance, once, as it opens its
  first ordinary window (`window::Window::open`, not the panel, an overlay, a dialog or a popup),
  as Haiku's `BApplication` registers every application, so a program on the window library has
  only to declare a single instance. A copy started while the instance runs hands it an empty
  opening there and ends, before any window shows; the instance brings its newest ordinary window
  forward at each later opening, unless the program handles openings itself.
- **Each later opening is a message.** An `Opening` ([open.capnp](open/open.capnp)) holds the intent
  and the arguments the program would have been started with: its own launch entry's, as the
  launcher chose it, or its own claimant's, never anything a caller passes. An empty one is the
  application opened again with nothing to act on, Haiku's silent relaunch, which most answer by
  bringing their window forward. Before it writes each opening, the service lets the instance do
  that once ([activation](windows.md#activation)), which a program cannot do unasked, when the
  program that asked for the opening is one a person is using.
- **The roster forgets an instance that has gone.** It is dropped when its openings channel is
  found closed, as when it ends, or closes the channel as it starts to stop, and the next opening
  starts another. One that crashed is asked of the [crash reporter](crashreporter.md#on-the-desktop),
  which ends it if it is held for a debugger, and is forgotten too. An instance that leaves its openings unread until the channel fills makes later
  openings fail with `kBusy`.
- **An instance outlives the service.** If the Open service starts again, each instance finds its
  channel closed and claims again with `rejoin`, which delivers nothing and fails with `kBusy` if
  another has claimed the application meanwhile.

The program's side is [instance.h](../user-include/open/instance.h), whose state is the process's,
so it joins once however many parts of it ask:

- `join` takes the startup channel, whose first opening `takeIntent` still gives, or claims with
  what the program was asked to do, and says whether that was delivered, so that the program ends.
  A program joins itself before its first window to hand over more than an empty opening, as
  Settings hands over the domain it was asked for, or to end before doing more work.
- `follow` hands each later opening to the program's handler on its executor, claiming again after
  the service restarts; the window library's is the default, which a program's replaces.
- `standAlone` keeps a process out, as a smoke test's window must be, and `leave` closes the
  openings as the program starts to stop.
- `Instance` wraps `join` and `follow` for a program that keeps its instance as an object, and
  `claimInstance` claims from any thread for one, such as the Chromium port, that reads its
  openings itself.

The model is Haiku's: an application declares single launch in its resources, `BRoster::Launch`
hands a running one the files or arguments, or `B_SILENT_RELAUNCH` with neither, and a copy started
directly finds the instance as its `BApplication` registers and sends it its argv before exiting.
Haiku's exclusive launch, one instance per signature wherever the program is, has no counterpart:
identity already decides what is one application.

## Kept entries

An application can keep launch entries for itself, beside those its manifest declares, as a browser
keeps one for each web application installed in it: `Open.keepEntry` takes an id of the
application's own, a name, the arguments it is opened with, keywords and an icon. The
[launcher](../apps/shell/launcher.md#application-entries) lists each with the rest, and choosing one
opens the application with the entry's arguments as one of its manifest's entries does
(`Open.application` names it by its id in `kept`): through its review sheet, and as an opening of
its running instance if it declares a single one. Keeping an entry again by its id replaces it,
`Open.forgetEntry` forgets it, and `Open.entries` lists them. A person
[hides](../apps/shell/launcher.md#hidden-applications) one from the launcher rather than removing
it, which the application keeping it again does not undo. Flatpak's
DynamicLauncher portal, which Chromium uses for web applications there, is the model: the system
writes the entry, and the entry can only start the application that asked for it.

- **An entry opens only its application.** Its arguments are ones the application gave itself, over
  its own connection, so they are among its own launch entries' that [opening](../security.md#opening)
  allows, and an entry gives nothing the application did not have. It is something the launcher
  shows, not a principal: a web application opened from its entry is the browser, with the
  browser's approvals, data directory, secret, recent documents and chosen folders.
- **Who keeps them.** Only an application opened as itself or started by the Loader, given
  `open:entries` ([what a bundle may use](../library/loader.md#what-a-bundle-may-use)), as
  Provider.connect's `kept` says; a program another starts is that program's to drive, so the
  arguments it gives could be anyone's. Nothing asks: an application keeps an entry when a person
  asks it to, as by installing a web application, and an entry starts nothing that was not there.
- **Where they are kept.** The [Policy service](policy.md#kept-entries) keeps them, in a file no
  other program writes, so neither another application nor a full-access program can make an entry
  whose arguments drive an application with what is kept for it.
- **Linux** has no program and no manifest, and keeps an entry for each
  [application in it](vms/bridge.md#applications). Opening one has VmManager open it
  (`VmManager.open`, which the service is given `vms:open` for), with its files and its URL, rather
  than starting a program. Linux is in the catalog while its component is installed.
- **Names.** An entry is not kept under the name of a program of the system's or of one of its
  entries (`kExists`), and the catalog leaves out one that comes to have such a name, so a name the
  system uses means one thing in the launcher. Other names may repeat: two browsers may each keep a
  Mail.
- **Icons.** An icon is pictures, at most `open::kMaximumEntryPictures` (4), each square, a
  different size and at most `open::kMaximumEntryPicture` (64) pixels a side, premultiplied BGRA
  ([intent.h](../user-include/open/intent.h)): the service writes them into an icon set of one
  [picture icon](../icons/README.md#pictures), which the Policy service checks and keeps, so no
  service decodes an image file.
- **What they open.** An entry can open files and URLs, as a web application declares the files
  and the schemes it handles: `types`, `extensions` and `schemes`, as a manifest's `opens` names
  them ([handlers](#handlers)). The service keeps the types of the registry that the types and
  extensions name and the schemes written as a manifest's are, in lower case, and leaves out the
  rest, which nothing could match; more types and extensions together than a manifest may declare
  types, or more schemes than it may declare, is `kInvalid`. An entry that opens anything is a handler
  of its own, named by its identity, the application's, `//` and the id
  (`applications::entryIdentity`), which the person's choices name it by. Opening files or a URL
  with it opens the application with the entry's arguments and the intent: for Chromium,
  `--app-id` and the file or URL, which the web application then opens.
  An entry comes after every application that declares what it opens
  ([choosing an application](#choosing-an-application)), so keeping one never changes what opens a
  file or URL unless nothing declares it, until a person chooses the entry in the Files window's
  Open With dialog or on the Settings window's Default Apps page.
- **Windows.** A tiled window the application opens for one of its entries (`Window::open`'s
  `entry`, Compositor.createWindow's) is that entry's, with its name and icon, and goes back where
  that entry's windows were ([where windows go back to](windows.md#where-windows-go-back-to)).
- **From a program.** [entries.h](../user-include/open/entries.h) keeps, forgets and lists them
  without throwing, from any thread, as the Chromium port does for web applications.
- **Bounds.** The name, arguments and keywords are bounded as a manifest's launch entry's are, the
  id is at most 128 bytes without control characters, and an application keeps at most 64
  (`loader::KeptEntry` in [manifest.h](loader/manifest.h)), past which `kOutOfBounds`.

`useOpening` keeps, replaces, opens and forgets an entry, and checks the refusals, and opens a file
and a URL with entries that open them; the `policy entries` and `application catalog` host tests
check the rules of keeping and listing them, and `file types` how they rank.

## File types

A file's type is a media type from the system's registry, [types.json](../library/applications/types.json),
which the build checks with the parser the system reads it with and installs as
`/Desktop/Data/Types.json`. The registry is on the sealed system volume, so nothing installed later
adds a type or changes how one is recognized. Each type has a description, the broader types it
conforms to, the extensions that name it, and marks: conditions on its first 4 KB, each bytes or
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

## Handlers

An application declares what it opens in its manifest's `application` section, beside its
[launch entries](../apps/shell/launcher.md#application-entries):

```json
"application": {
  "launch": [{ "name": "Terminal", "icon": "terminal" }],
  "opens": { "types": ["text/plain"] }
}
```

`types` are media types, each a type of the registry or a family such as `image/*`, and the
application opens files of those types and of every type that conforms to one, with the files
beside them `related` names ([related files](#related-files)): the Terminal, which
declares text, opens HTML and C++ source too. `schemes` names URL schemes, in lower case and without
the colon, which [plumbing](#plumbing) opens URLs by: Settings declares `settings`. The [application catalog](../apps/shell/launcher.md#application-catalog) lists every
installed program that declares either as a handler (`Catalog::handlers`), a bundle's replacing a
system program's of its name as its entries do, and one may declare `opens` without launch entries.
An entry an application keeps for itself may open types and schemes too
([kept entries](#kept-entries)), and is listed as a handler of its own.
`parseApplication` checks the names; the build refuses a system manifest naming a type the registry
lacks, and a bundle's such type is never matched. Files opens folders, `inode/directory`, and the
[Editor](../apps/editor/README.md) text, before the Terminal, which declares both too and runs its
shell in the folder or an editor on the text ([opening files](terminal.md#opening-files)). The
[Viewer](../apps/viewer/README.md) opens pictures, PDFs, fonts and the recordings and films the
system plays, each declared by its own type, so that it comes before Chromium, which declares many
of them.

### Choosing an application

`Open.handlers` answers with the types of up to `Intent::kMaximumFiles` files, the type they all
conform to and its description, and the installed applications that open every one, in the order
`Open.files` would choose them. `Open.files` opens the files with the first, or with the one its
`application` names, and gives it an intent of the files and their type. Each application is named
by its identity, as [security.md](../security.md#identity) defines it: a system program by its
name and a bundle by its program's path. Both refuse with `kAccessDenied` a file the caller does
not see and with `kNotFound` one that is not there, and `Open.files` with `kNotFound` files nothing
installed opens. The person's choices are the `system.opening` settings domain
([opening.json](open/opening.json), read by [settings/opening.h](../user-include/settings/opening.h)):
`types` maps a media type to an application's identity, as the Files window's Open With dialog
and the Settings window's [Default Apps](../apps/settings/README.md#default-apps) page write it.
[applications/ranking.h](../user-include/applications/ranking.h) holds the order, which the
service and that page share and the `file types` host test checks.

The order walks the lineage of the type the files share, nearest first. At each type, an
application the person chose for it comes first, if it is installed and opens the files; otherwise,
if some application declares that type itself, the one that does comes first; otherwise the walk
goes on to the next type. So a choice for text covers HTML, unless HTML has a choice of its own or
an application that declares HTML. The rest follow by the nearest type of the lineage each declares,
the system's programs before bundles where two declare the same, then by name, so a bundle a
person installs does not take text from the Terminal until they choose it. Entries applications
keep come after all of these, in the same order among themselves, and are first only where a
person chooses one or no application opens the files, however broadly. A choice naming an
application that is not installed, or that does not open the type, is passed over.

The opening is an [opened launch](#opening-an-application) of the application with no launch
entry, and an installed bundle goes through its review sheet first, as when the launcher opens it.
Each file is given to read, or to write where the caller says, which the Loader checks against what
the caller sees; Files gives a file to write when it may write it. With `tab`, the window it opens is a
tab beside the caller's ([Activation](windows.md#activation)).

### The sniffer

The service never reads a file's contents itself, nor runs a pattern over text a caller sent. For
each request it starts Sniffer ([sniffer.cpp](open/sniffer.cpp)), a helper without a manifest,
through a [restricted launch](../library/loader.md#restricted-launch) that keeps only `vfs` and whose
view is the files asked about, to read, or nothing for text, with at most 64 MB of memory: it cannot
open the log, start a program or see any other file. The
service passes it the registry's text and the paths on a startup channel, and it answers there with
a type for each, read from the file's first 4 KB as `Types::identify` does; a folder is a folder,
and a device or anything else that is not a plain file is data, unread. The launch names the caller
as its `grantor`, and the Loader refuses it with `kAccessDenied` unless that view is within what the
caller sees, so the helper cannot be used to learn anything about a file the caller could not read.

For text, the helper is given the plumbing rules' patterns and answers with the first that matches
and what its groups matched. The answer is checked as any message is: one type of the registry, or
none for a file that is not there, for each file, and a pattern it was given, with groups no longer
than the text. A helper that has not answered within five seconds is ended. One that fails
or answers with anything else leaves the files known by their extensions alone, as an unmarked
file's would be, since a file that crashes it gains nothing a name could not. One helper serves one
request, so what a file does to it reaches no other file.

## Plumbing

Plumbing routes text the way handlers route files. Super+Shift+O sends what is selected in the focused
window to `Open.plumb`: in a text field of a window the [window host](../library/ui/README.md#window-host)
draws, the selection, or all of the field when nothing in it is selected, but never a secret
field's; in the Terminal, [its selection](terminal.md#opening-files). The program must declare
`open`.

The rules are data, the `rules` map of `system.plumbing` ([plumbing.json](open/plumbing.json)),
which the Settings window lists as Open Selection, each a
pattern, an ECMAScript regular expression that must match all of the text, and what it makes of the
text: a URL, or a file with a line and column, each written as a template in which `$1` to `$9`
stand for what the pattern's groups matched, `$0` for all of it and `$$` for a dollar sign. The
first rule, in the order the settings' layers give them, the system's first, whose pattern matches
decides. The system's are:

| Rule | Matches | Makes |
|---|---|---|
| `path-line` | `path:line` or `path:line:column`, as compilers report errors | the file, at that line and column |
| `issue` | `owner/repository#number` | the URL of that GitHub issue |
| `url` | a scheme, a colon and what follows | that URL |
| `path` | a word holding a slash or a dot | that file |
| `absolute-path` | anything starting with a slash, spaces included | that file |

A person adds rules in their own layer, replaces one of the system's by naming theirs the same, and
removes one with `null`; an issue number alone, `#123`, needs a rule naming a person's own
repository. A rule starts no command: what it makes is opened as any URL or file is, by the
application chosen for it, so a rule decides what is opened, never what runs.

The text, trimmed of the space around it, is at most `kMaximumPlumb` (1 KB) without control
characters, else `kInvalid`. The [sniffer](#the-sniffer) matches it, seeing no file.

- **A URL** goes to the application the person chose for its scheme in `system.opening.schemes`,
  if it declares the scheme, or else to one that declares it, the system's before bundles, then by
  name, and then the [kept entries](#kept-entries) that open it. The application is given an
  intent of the URL. `Open.url` opens a URL a program already
  has the same way, with no rule between, as a browser opens a link it does not show itself, and
  `Open.urlHandlers` names the applications it would choose among, in that order, as
  `Open.handlers` does for files, so the browser can say which one a link would open. Both refuse
  a URL with no scheme, longer than `Intent::kMaximumUrl` or holding a control character with
  `kInvalid`.
- **A file**, when relative, is in the caller's `folder`, and without one is not found. Its type is
  found by the sniffer as any file's is, and it is opened as `Open.files` opens one, with the line
  and column in its intent. It is given to write, and to read only where whoever's file it is may
  only read it, which the Loader decides: a refusal to write is tried again to read.

Whose files they are is the caller's, or with `program` a program the caller launched: the Terminal
names its shell, which may see files the Terminal does not. The Loader checks both that the program
sees the file and, by the launches' `asker`, that the caller launched it (see
[loader.capnp](loader/loader.capnp)), so a caller can name only its own programs. `Open.plumb`
answers with the process, the application, and the URL or file opened; `kNotFound` when no rule
matches, the file is not there or nothing installed opens it.

## The open command

`open <file or URL>...` ([open.cpp](../apps/open/open.cpp)) opens files, folders and URLs from a shell as
Files opens them: with the application the person chose for the type or scheme, or the one the system
would. An application may change a file where the command could. Files given together open together in
one application that [opens them all](#handlers), and otherwise each on its own. An argument is a file
where one of that name exists, and otherwise a URL if it begins with a scheme. The command does not
wait for what it opens.

## The powerbox

`Open.choose` shows an open or save dialog for a program and gives the program the file chosen,
which is the consent: the program sees nothing of the folders browsed. Programs reach it through
`ui::files::SystemFileDialog` ([files.md](../library/ui/files.md#dialogs)).

- **Where it is drawn.** The program makes a dialog of one of its windows with `Window.dialog`
  (`window::Window::makeDialog`), or with none a floating window (`makeWindow`), and passes its
  channel to `choose`. The service takes the dialog
  over (`Compositor.adopt`, [dialogs drawn by another
  program](windows.md#dialogs-drawn-by-another-program)), which closes any other channel the program
  kept to it and anything it opened through it, so the program can neither draw over the dialog nor
  read what is typed there; a dialog it cannot take over, it refuses to draw. It then draws a
  `FileDialog` in it with the UI library ([chooser.cpp](open/chooser.cpp)), listing folders as the
  service sees them, the whole namespace. The compositor keeps the program's window modal to it, as
  for any dialog of the program's, and charges it to the program. Its window host does not offer
  the dialog's controls to [automation](../library/automation/README.md#the-trusted-path), so only
  a person chooses in it.
- **What is given.** Once the person chooses, the service asks the Loader to widen the program's
  view (`Loader.widen`, see [opened programs](../library/loader.md#opened-programs)): the file, to
  read for Open and to write for Save, where a file that does not yet exist may be made. Only then
  does `choose` answer with the path, which the program opens as any other. A program that sees
  the whole namespace is given nothing more. The file goes on the application's
  [recent documents](#recent-documents).
- **Protected files.** A file saved is given as **chosen**, so it may be written even where it is
  one of the home directory's dot entries, which a confined view otherwise shows only to read, such
  as `~/.zshrc` (see [file views](files.md#file-views)). Before a Save chooses one, the dialog says
  what reads it, the program that reads it as it starts where the system knows one
  (`kStartupFiles` in [view.h](../user-include/filesystem/view.h)), and asks the person to agree,
  whether or not it exists. It refuses a Save
  into the system's own policy, the settings, `/User/Apps` and `/User/State/Policy`, which no
  grant reaches, and says so in its status line.
- **Boot files.** A file on a [boot partition](files.md#boot-partitions) is given to save only
  once the person allows it on the trusted path: after a Save chooses one, the
  [Policy service's boot file sheet](policy.md#boot-files) asks whether the application may change
  it. Allow gives it as chosen, which a boot partition lets that program write, for this run only
  and on no recent documents; Don't Allow, Escape or no sheet fail the call with `kAccessDenied`.
  Since a file given widens nothing for a program that sees the whole namespace, its dialog
  refuses a Save there, and every Choose Folder dialog refuses a folder on one to change, each
  saying so in its status line. The service reads which mounts are boot partitions from the mount
  table before it shows a Save or a Choose Folder, and again once a Save chooses, since
  one may have been mounted meanwhile, and gives nothing when it cannot.
- **Previews.** Space in the dialog's table opens a
  [preview](../library/ui/files.md#previews) of the selection in a modeless dialog of the file
  dialog, which the service draws too. The service decodes no picture and reads no text itself:
  each file is read in Previewer, started restricted to reading that one file, as Sniffer reads
  files for their types.
  Escape closes the preview before it cancels the dialog.
- **Managing files.** A person can cut, copy, paste, delete and drag files in the dialog as in the
  Files application ([files.md](../library/ui/files.md#cut-copy-paste-and-delete)), which the
  service does as it sees them, so the program learns nothing of the folders. Having taken the
  dialog over, the service is what the compositor holds its clipboard use, drags and drops to be:
  what is cut or copied there is the service's copy, which the program can read only once a window
  of its own has the focus, as it can anyone's, and which gives it nothing; files dropped on the
  dialog are given to the service, which sees them already, not to the program, so dropping a file
  there to move it does not give it to the program; and rows dragged out of it are given where they
  are dropped as the service sees them, as rows dragged from the Files application are.
  Closing the dialog cancels a paste or delete under way
  ([progress and errors](../library/ui/files.md#progress-and-errors)), and the service waits for it
  to end without holding up anything else it serves.
- **Size.** Every file dialog opens at the size a person last gave one by its frame, whichever
  program showed it, and with its columns as wide as they were last dragged. The service keeps both
  in `/User/State/Opener/FileDialog.json` (`Remembered` in [chooser.h](open/chooser.h)), read as the
  first dialog opens and written as one that changed them closes.
- **Ending.** Cancel, Escape and the dialog's close button fail the call with `kCanceled`. A program
  that closes its connection while the dialog is shown, as `SystemFileDialog::cancel` does, closes
  the dialog.

The program is given a path rather than a channel to the file because the C library's descriptors
are paths walked from the root (see [descriptors](files.md#libc-descriptors-and-concurrency)), so a
widened view works for every program, ported ones included, where a handed channel would need each
to be written for it. Views hide and never rename, so the path means the same thing in the program
as in the dialog.

### Recent documents

A file a person chooses in a file dialog, drops on an application's window
([dropped files](#dropped-files)), or opens with one, as any opening with an intent's files does,
is the application's until it ends, and goes on its list of **recent documents**, which the
[Policy service](policy.md#recent-documents) keeps. `Open.recent` answers the caller's list, most
recently given first, and gives it every file and folder on it again, as each was given, by the time
it answers, so a program's Open Recent menu, or reopening what it had open, needs nothing the
program keeps itself. Being on the list is what gives a file again: `Open.forgetRecent` takes one
off, or all with no path, and so does the Settings window's
[Privacy page](../apps/settings/README.md#privacy), which shows the list as one line, each document
on request. Nothing is given again without the program asking, and a file given again is never
chosen, so one of the home directory's dot entries is given only to read.

The list is kept only for applications, as the Loader tells the service with each connection
(Provider.connect's `kept`): the system's programs but its tools and the program of a bundle
[installed](../library/loader.md#installed-bundles) in `/User/Apps`, which nothing confined can
change, each as the Loader starts it or opened as itself. A program anywhere else is named by its
path, and whatever can write that path decides what runs under the name, and one another program
started is that program's to drive, so either is given what it chose and nothing is kept for it. A protected startup
file saved is kept for no program: the person agreed to it for this run, and a later run asks
again.

## Chosen folders

`Open.choose` with the Folder mode shows a Choose Folder dialog
([dialogs](../library/ui/files.md#dialogs)), whose note says that the program will see everything in
the folder chosen, including what is added to it later, every time it starts, until the person
revokes it in Settings > Privacy. The program is given the folder whole, to read, or with `write` to
change as well, and the [Policy service](policy.md#chosen-folders) keeps it for the program, if it
is an application: from then on every opening of the application asks the service
for its folders and passes them to the Loader (`Loader.launch`'s `kept`), which adds them to its
[opened view](../library/loader.md#opened-programs) as an intent's files are, with no grantor, since
no program passes them on. They are not chosen, so the home directory's dot entries inside one
stay out of sight unless a grant names them, and read only if one does.

The dialog refuses a folder that holds `/User/State`, where every application's data is, as `/`
and `/User` do, or that is within it, and `/Volumes`, which would give the program every disk
attached from then on, though any one volume there may be chosen. It says so in its status line.
`view::withheld` in [view.h](../user-include/filesystem/view.h) is the rule, and a
[bundle's manifest](../library/loader.md#application-bundles) is held to it too. The
system's own policy within a folder chosen stays read only as it is in every view.

A mounted [snapshot](storage.md#mounting-a-snapshot) of the user volume holds what `/User` held, so
the dialog refuses the same of each: the snapshot, and the `State` in it and anything within that.
It refuses the snapshot's `Home` as well, since a view keeps the dot entries out of `/User/Home`
alone; a folder in it may be chosen (`view::withheldIn`). The service knows the snapshots by the
mount table, which it reads before it shows the dialog and again once a folder is chosen, when a
refusal fails the call with `kAccessDenied`, as it does for a folder to change on a boot partition.
Only the dialog applies this: what is mounted is not known where a manifest is checked, so a
manifest can name a snapshot's path, which the person is asked about as any folder it names.

The Privacy page's Add Folder chooses a folder for an application rather than for itself: Settings
names the application in `choose`'s `application`, which needs `open:folders`, which only Settings
declares and no bundle may. The dialog is drawn in a dialog of Settings' window as any is, and the
folder is kept for the application named, which sees it from its next start; Settings sees nothing.
The application may be Linux, which has no manifest and which the Policy service keeps the folder for
[with its other answers](policy.md#linux). A folder chosen for Linux is checked and kept with its
links followed, as VmManager names the folder a command runs in, so `/Home/Maps` is kept as
`/User/Home/Maps`. `choose` fails with `kInvalid` for a name that is neither Linux nor an installed
application, and the page says that the folder could not be added.
So a ported program that never shows the system's dialog can be given a folder, and that still
happens only in a file dialog, where choosing is the consent.

`useOpening` checks that an installed bundle sees a folder kept for it, that the Privacy page lists
it, and that it does not see it once revoked, by writing what a choice keeps; choosing needs a
person, so the dialog was checked by hand on aarch64 with `tools/drive.py`: choosing on 2026-11-16,
refusing `/User`, `/Volumes` and a snapshot of the user volume, its `State` and its `Home` on
2026-12-08, and choosing for Linux, to read and to change, on 2026-12-15. The host test
([manifest_test.cpp](loader/manifest_test.cpp)) checks which folders the rules name.

## Related files

An application can declare the extensions of files it reads with the ones it opens, in its
manifest's `opens`: `"related": ["srt", "ass", "vtt"]` for a video player, at most 16, each in lower
case without the dot. Whenever the service gives it files, by opening it with them, a drop, a file
dialog or `Open.recent`, it gives too, to read, the files beside each whose names are its stem, a
dot, anything, and one of those extensions, ignoring case: `movie.srt` and `movie.en.srt` beside
`movie.mkv`, at most 16 for each file and 64 in all. The service lists the folder for their names
and reads nothing in them. Files another program passes on, an intent's caller or a drag's source,
are given only where that program sees them whole (`Loader.launch`'s `related`, `Loader.widen`'s
`optional`), and left out otherwise rather than refusing what was asked; those of a file chosen in a
dialog or given again by `Open.recent`, which no program passes on, are given as the file was.
Nothing is created, and the related files are not kept among the
[recent documents](#recent-documents) themselves, but given again with what is.

`useOpening` checks that an application declaring `srt` opened with a file is given the `.srt` file
beside it and not a `.txt` file.

## Dropped files

A drag can carry files and folders the dragging program sees
([drag and drop](windows.md#drag-and-drop)). When one is dropped on a window of another program, the
compositor asks `Open.give` to give them to that program, naming the dragging program as the
grantor, and only then lets the window read what was dropped. The drop is the consent, as choosing
in a file dialog is. The service asks the Loader to widen the program's view with the grantor named
(`Loader.widen`'s `grantor`, see [opened programs](../library/loader.md#opened-programs)), and the
Loader gives each file only if the grantor sees all of it, and only as it sees it: what the grantor
may only read is given to read whatever the drag asked, and what it does not see within a folder
stays unseen. A file it does not see refuses the whole request with `kAccessDenied`. The program,
and what it launched that sees what it sees, has them until it ends. Nothing is kept for a later
run but the [recent documents](#recent-documents) the files join, and they are not chosen, so one
of the home directory's dot entries stays read only. Only a caller given `open:give` may ask, which
only the compositor declares and no bundle may.

Before a window offers files cut, copied or dragged in a file manager's format, the compositor asks
`Open.sees` whether the program drawing it may: whether it sees each whole, and for a cut, or a drag
that may move them, may change them, which the service asks the Loader (`Loader.sees`). Only a caller
given `open:give` may ask. See [files cut and copied](windows.md#files-cut-and-copied).

A Terminal [passes what is dropped on it to its shell](terminal.md#dropping-files), whose sandbox
may see less than the Terminal does. Pasting files gives nothing: the clipboard is read by whichever
window has focus, whenever it likes.

`useOpening` in [opening.cpp](../apps/testsuite/opening.cpp) checks `give` as the compositor calls
it, with AccessProbe as both programs; dropping needs a person, so the drag itself is checked by
hand.

## Limitations

- **Types are the system's.** A bundle names types the registry has, and cannot add one, so a
  format the registry lacks is data to every application.
- **One application per request.** `Open.files` opens files of different types together only with
  an application that opens them all.
- **A helper per request.** Each type lookup starts a process, so nothing finds the type of every
  file a folder lists by its contents. The type Files shows for each goes by the name alone
  ([browsing](../library/ui/files.md#browsing)).
- **Taking part is the program's.** A program on the window library joins as its first window
  opens; one that opens none, or draws without the library, joins only if it asks, and one started
  where it may not reach the Open service, as under a sandbox profile without `open`, runs on its
  own, so an opening later starts a second. A program sharing state between copies guards it
  itself, as the Chromium port locks its profile.
- **An opening can arrive as an instance ends.** One given just after the instance last read its
  channel and before it ended or closed it is lost, as on Haiku. An instance closes its channel as
  it starts to stop, which narrows that to the moment between its last read and the close.
- **A restarted service can start a second instance.** An opening made after the Open service
  starts again and before a running instance has claimed it again starts another.
- **Web URLs need a browser bundle.** No system program declares `http` or `https`, so without a
  browser installed, such as the Chromium port, which declares both, the `issue` rule's URLs and any
  web address plumbed open nothing.
- **Plumbing says little.** Text that opens nothing is noted in the log, and Files' status line says
  so for its own fields; a Terminal shows nothing.
- **Plumbing takes a selection.** Nothing finds the word under the pointer or the caret, as Plan 9's
  plumber does, so the Terminal needs text selected first, unless the pointer is over a
  [link](terminal.md#links) a program marked.
- **Identity is a path.** An installed bundle is identified by where it is, so moving or
  reinstalling it elsewhere leaves its grants behind. A chosen folder is kept by its path too, so a
  folder on a removable volume is seen on whatever volume is later mounted under that name. A program that is not opened, such as a
  script's interpreter, keeps its grants under the interpreter's name.
- **Programs launched with a view of their own** before a file is chosen or dropped, such as a
  browser's restricted renderers, do not see it; what sees what the program sees does, and so does
  what any of them launches from then on.
- **Saving through a temporary file.** A program given one file cannot write a temporary file beside
  it and rename it over the chosen one. On desktopfs it writes a draft and exchanges it with the
  file instead ([safe saves](files.md#safe-saves)); on any other volume it writes the file itself,
  in place.
- **The powerbox can be imitated.** A program can draw something that looks like the file dialog in
  a window of its own. That gains it nothing it could not already reach, but the dialog is drawn in
  the program's window rather than on the [trusted path](windows.md#the-trusted-path), so a person
  cannot tell them apart.
