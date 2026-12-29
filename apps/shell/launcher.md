# Launcher

The launcher is how a person starts programs and stops the machine. It runs in the
[Shell](README.md) process and opens with Super+Space or the launcher's icon at the left of the bar,
as a dark, translucent [HUD surface](../../services/windows.md#hud-surfaces) centered below the bar.
The same surface and colors show the [bar items' notifications](README.md#notifications).

## Behavior

The launcher shows a list of menus, the current window's, **Apps**, **Clipboard**, **Workspaces**,
**Settings** and **Power**, and one action, **Emoji**:

- **The current window's commands**, a menu named for its application, as its launcher entry names
  it, holding the commands the window gives, with their keys and state; see
  [below](#the-current-windows-commands). Absent without a current window, or for one that gives
  none.
- **Apps** lists the applications installed on the system volume and the user volume, in
  alphabetical order, but for those a person [hid](#hidden-applications).
- **Clipboard** lists what was copied; see [below](#the-clipboard-menu). Super+Shift+V opens the
  launcher at it.
- **Emoji** opens the [emoji picker](emoji.md), as Super+Ctrl+Space does.
- **Workspaces** lists the compositor's workspaces in order, the shown one chosen and the first
  nine with their Super+number keys, and choosing one shows it. After them are what the bar's
  [workspace menu](README.md#workspaces) does to the shown workspace: New Workspace, Rename Workspace…, which
  opens the bar's rename dialog, Delete Workspace, disabled while it is the only one, and Reset
  Arrangement. The menu is absent until the compositor answers.
- **Settings** lists the system's [settings domains](../settings/README.md) by their schemas'
  titles and the Settings window's own pages, such as [Privacy](../settings/README.md#privacy) and
  [VPN](../settings/README.md#vpn), in alphabetical order, and choosing one opens a Settings window
  showing it, with the
  [intent](../../services/open.md#intents) `settings:system.display`, or shows it in the Settings
  window already open, which comes forward. Both programs take the pages from
  [pages.h](../../user-include/settings/pages.h), and a page that stands in for a domain, as Display
  does for `system.display`, is listed once, as that domain. The domains are read once, when the
  Shell starts, since their schemas are on the sealed system volume. The Settings application stays in **Apps** as
  well, opening on the first domain.
- **Power** lists Lock, which calls the [Lock service](../../services/lock.md), and Sleep, Shut
  Down and Restart, which call the [Power service](../../services/power.md).

Delete Workspace, Reset Arrangement, Shut Down and Restart are
[destructive](../../library/ui/launcher.md#destructive-actions), so reached through a search they
ask for a second Enter. Browsing, searching, the keys and the order of matches are
every launcher's, described in [library/ui/launcher.md](../../library/ui/launcher.md); Super+Space
also closes this one.

Choosing an action or clicking elsewhere closes the launcher. Focus then goes back to the window
that had it when the launcher opened; a program the launcher starts takes focus when its window
opens. Launch and power failures appear on the bar at the start of its spacer, since they can arrive
after the launcher has closed.

History is kept in `/User/State/Shell/Launcher.json`, and counts commands run with **Run** too.

### Opening programs

The launcher starts nothing itself. It asks the [Open service](../../services/open.md) to open an
application's entry (`Open.application`, by the entry's path and name), or to run a **Run** row's
command line (`Open.command`, which the Shell's `open:command` allows), and the program runs as
itself: with what its own manifest gives it and what an
[opened program](../../library/loader.md#opened-programs) sees, never with the Shell's authority.
A program the Open service starts that opens no windows gets a Terminal window of its own.

### Hidden applications

Shift+Delete on an application's row hides it: it leaves **Apps** and the launcher's search, and the
bar says that the [Launcher page](../settings/README.md#launcher) of Settings shows it again. What
is hidden is the `system.launcher.hidden` setting ([launcher.json](launcher.json)), which the Shell
follows, and names each entry by its identity (`applications::Entry::identity`): its program's, a
name under `/Desktop` or a path in a bundle, with the entry's arguments after it, or for an entry an
application [keeps for itself](../../services/open.md#kept-entries), that program, `//` and the
entry's id.

The choice is a person's and not part of the entry, so an application that keeps its entry again, as
Linux does for each of [its applications](../../services/vms/bridge.md#applications) whenever it
starts, does not bring it back. It outlasts the application too: one installed again is still
hidden, and the Launcher page lists it. Hiding is only from the launcher and the list of
[Text UI](../tui/README.md#opening-applications). A hidden application still opens files and URLs,
stays on Quick Launch, and gives its windows their name and icon.

### Running a command

With text in the field, the last row is **Run "text"**. It splits the text into words, honoring
double quotes and backslashes, with no other expansion, and runs them as a command line through the
Open service, so a command-line program gets a Terminal window of its own. The row moves to the top when the first word names an installed program, one in
`/Desktop/Apps` or `/Desktop/Tools` or a bundle in `/User/Apps`, and no row matches as a whole name, so `vi notes.txt`
followed by Enter runs vi even when a looser match exists. This is how programs without launcher
entries stay one keystroke away. A command run this way joins usage history under its text, and is
offered as a row of its own when later text matches it.

### The current window's commands

The [current window](../../services/windows.md#the-current-window), the one that had focus when the
launcher opened, tells the compositor its [commands](../../library/ui/commands.md), and the Shell
reads them each time the launcher opens (`Compositor.currentCommands`), so they arrive a moment after
it does. Its menu is first, with the application's icon, the selection staying where it was when
the menu arrives. Its commands are searched with everything else, so typing "prompt" over a
Terminal finds Previous Prompt and Next Prompt, which say they are in the Terminal. They are in the
submenus and groups the window's own menu has ([commands.md](../../library/ui/commands.md#menus)). A
disabled one is shown grayed and choosing it does nothing; one that turns something on shows its
box or radio button, filled while on; a destructive one asks for a second Enter when search found
it.

Choosing one asks the window to run it (`Compositor.runCommand`), as its keys would. A window that
has closed or stopped being current since is not asked. History remembers a window's commands by
its application and the command's id, wherever its windows are.

### The Clipboard menu

The Clipboard menu is the compositor's [clipboard history](../../services/windows.md#clipboard-history):
the pinned entries, then the rest, newest first, then **Clear History**, which forgets every entry
but the pinned ones and the one the clipboard holds, and which is destructive. A row names a text by
its start, a file list by its first file and how many others, an image by its format and size, and a
secret only as one, with the icon of the program that copied it, and beside it that program and how
long ago, or that it is pinned. The entry the clipboard holds is checked.

Choosing an entry makes it what the clipboard holds and pastes it into the window the launcher
opened over, as Super+V there would (`Compositor.useClipboardEntry`), so Super+Shift+V, Down, Enter
pastes the copy before last. Ctrl+Shift+P pins the selected entry, or unpins it, and Shift+Delete
forgets it, the launcher staying open; a secret and a copy that joins no history cannot be pinned, and pinning
past the pinned entries' bounds says so on the bar. Pinned entries are kept on the user volume until
they are unpinned, so they are there after a restart. Clipboard settings turn the history off.

The menu is kept out of search from the other levels (`Item::searched`), so searching for an
application never shows what was copied to someone watching the screen; typing inside it filters
its entries alone, in its own order. Its rows count toward no usage history. The Shell asks for the
history each time the launcher opens and follows it while it is open, holding none of it once it
closes; it needs `windows:clipboard`, which the Shell's manifest alone declares.

## Menu model

The Shell builds the launcher's tree of menus and actions in C++: the current window's menu from
its commands, **Apps** from the
[application catalog](#application-catalog), **Clipboard** from the compositor's history while the launcher is open, **Workspaces** from the
compositor's list, which the Shell follows for the bar, **Settings** from the system's domains, and
**Power**. The tree is
rebuilt when the catalog, the workspaces or the current window's commands change, with the menus
open kept open. A row's identity, which history uses, is its menu and a key within it: for an
application, the program's identity as
[windows.md](../../services/windows.md#where-windows-go-back-to) defines it (its name under
`/Desktop`, its path in a bundle) plus the entry's arguments; for a window's command, that identity
of its application and the command's id; for a workspace, its stable identifier; for a settings
domain, its name.

A menu can keep its children out of search from other levels (`Item::searched`), so a menu whose
contents are expensive to find, such as Wi-Fi networks would be, or not for others to see, as the
Clipboard menu's are, is found by its own name without being searched into. The Clipboard menu is
the one so far.

The Shell shows the tree in a [launcher panel](../../library/ui/launcher.md#code), which it
declares with `ui::hud` ([declared popups](../../library/ui/README.md#declared-popups)) and grows
and shrinks with the list, and gives application rows their icons, the current window's menu its
application's, the Apps menu the launcher's picture, Emoji the emoji picture, the Workspaces menu the workspaces picture, the Settings menu and its rows the Settings
application's icon, the Clipboard menu the clipboard picture and each copy the icon of the program
that copied it, and Power's rows the power picture. The shown workspace's row is checked.

## Application entries

A program appears in the launcher only if its manifest declares launcher entries. They go in an
`application` section of the same JSON file that declares what the program uses, so a package has
one manifest: a system program's in `/Desktop/Manifests`, a bundle's `Manifest.json` (see
[loader.md](../../library/loader.md#application-bundles)). For example, a bundle with two entries:

```json
{
  "program": "Notes",
  "uses": ["windows"],
  "application": {
    "launch": [
      { "name": "Notes", "keywords": ["text", "writing"], "icon": "notes" },
      { "name": "New Note", "arguments": ["--new"] }
    ]
  }
}
```

Each entry of `launch` has:

- `name`: required, the row's text.
- `arguments`: optional, passed after the program's name, without expansion.
- `keywords`: optional, matched at tier 4.
- `icon`: optional, an icon name; see [Icons](#icons).

The section may also give a `name`: what the desktop calls the program in place of its first entry's
name, or its program's when it has no entries, as Tailscale's daemon, which has none, calls itself
`Tailscale`. The Open service's choices, Settings' VPN page and the
[bar](../../library/bar/README.md#items-of-applications) show it (`Catalog::nameOf`). The
[review sheet](../../services/policy.md#the-review-sheet) and the Privacy page still name a bundle
by its directory, so where permissions are given no program goes by a name it gave itself.

An entry always launches its manifest's own program, so one package cannot list another under its
name. An application can keep entries for itself as well, while it runs, as a browser keeps one for
each web application installed in it ([kept entries](../../services/open.md#kept-entries)); the
launcher lists them with the rest, and each opens only the application that kept it, with the
arguments it gave. A program that does not use `windows`, such as `top`, opens in a Terminal through the
Loader's `terminal` launch, so it needs nothing more than an entry. Settings, Terminal and
Files have entries. Programs without a manifest, such as zsh, Python and the toybox commands, have none;
giving one an entry means giving it a manifest. Entries a person defines, such as a command with
fixed arguments, cannot go in a package's manifest, which the sealed system volume holds for system
programs; they would need a file of their own on the user volume, which nothing reads yet.

### Who reads the section

`application` holds what describes a program to people and to the desktop: its name, its launch entries, the
reasons its [review sheet](../../services/policy.md#the-review-sheet) gives for what it asks, the files and URLs
it [opens](../../services/open.md#handlers), and whether it runs as a
[single instance](../../services/open.md#single-instances) (`"instances": "single"`), which a
launcher entry chosen while it runs reaches rather than starting another. The Loader, Device Manager and Vfs know the key, so a manifest with
it parses, but never read inside it:

- A mistake in it cannot fail a launch, or the Loader's installed catalog and so the boot, as a
  system manifest that fails to parse does ([loader.cpp](../../services/loader/loader.cpp),
  `readInstalledCatalog`).
- The most privileged user-space process parses none of this untrusted text.
- Fields added to the section do not change boot-critical code.

Unknown top-level keys are still rejected by every reader, so a misspelled `uses` is still found.

The section's parser, `parseApplication`, is beside `parseManifest` in
[manifest.cpp](../../services/loader/manifest.cpp), so the format has one definition; the
[application catalog](#application-catalog) compiles both, as the Device Manager and Vfs compile
`parseManifest`. It is strict: an unknown key, a wrong type, an empty or repeated name or a control
character is an error, and the catalog leaves that manifest's entries out and logs why. Because the
section is untrusted input from the user volume, the parser bounds the number of entries, arguments
and keywords and their lengths (`LaunchEntry` in [manifest.h](../../services/loader/manifest.h)).

A bundle's manifest may hold `application` as well as `program` and `uses`. A bundle whose
`application` section is invalid still runs, from **Run** or a shell, but is not listed; one whose
`uses` is invalid fails to launch.

The build checks both parts of every manifest it installs; see
[loader.md](../../library/loader.md#declared-use).

## Application catalog

`libapplications.so` ([catalog.h](../../user-include/applications/catalog.h)), used by the Shell,
the compositor, the Open service and the other programs that name applications, reads `/Desktop/Manifests` once (the system volume is sealed) and each
`/User/Apps/<name>/Manifest.json`. Its `Watcher` follows the names in `/User/Apps` and, in each
directory there, the manifest and the program, whether or not the directory was a bundle when last
read, so a bundle replaced in steps, as rsync replaces each file, is listed again after the last.
Only [installed](../../library/loader.md#installed-bundles) bundles are listed: one without a
manifest is left out, and one named like a system program or service is left out and logged, since
a bare name starts the system's program and the system's entries stay. It reads the entries
applications keep for themselves, from the Policy service's `Entries.json`
([kept entries](../../services/policy.md#kept-entries)), listing those of an installed bundle it
lists or of a system program, and leaving out and logging one named like a program of the system's
or one of its entries; its `Watcher` follows that file too. The `Watcher` reads the catalog once as it
is made and from then on on a [worker](../../library/executor.md#workers), so an installation under way
does not hold up the program that follows it. An entry carries the
absolute path of its program, so what is listed is what runs. A bundle whose manifest does not parse, or that the Loader would refuse,
is left out and logged. Bundles under `/Volumes` are not listed. The catalog is tested on the build
machine (`application catalog`), and its `Watcher` in the suite (`followsApplications`).

Each process reads the catalog itself. It would become a service if a file manager needed a view
kept consistent between processes.

## Icons

An entry's `icon` names an icon in the system's Apps [icon set](../../icons/README.md)
(`/Desktop/Icons/Apps.icons`) for a program under `/Desktop`, and in the bundle's own
`Icons.icons` for a bundle, which the SDK's `mkicons.py` builds
([sdk.md](../../library/sdk.md#bundle-icons)). The catalog says where each is (`Catalog::iconOf`).
A kept entry's icon is a set of one picture icon that the Policy service keeps beside the entries.
The launcher draws an application's row with its icon, 16 units square, and with the Controls set's
generic application picture when it names none, or its set does not open or does not hold it. The
compositor draws the same icon in the caption of each of the program's windows and in its tab in a
stack, finding the program's entries by the name the Loader gave the window
(`Catalog::forProgram`, which takes no entry the program keeps for itself), and the Window set's
generic program icon otherwise
([windows.md](../../services/windows.md#input)). Both follow the catalog, so a
bundle's icons change with it. The system's own icons are drawn as authored, in the classic colors.

## The launcher's window

The compositor's [HUD surfaces](../../services/windows.md#hud-surfaces) exist for the launcher and
the notifications: only the panel opens them, the compositor places them, they are drawn above
fullscreen windows, and an interactive one gives focus back to the window that had it when it
closes. Anchored popups need their owner focused and hand focus back to the owner, and independent
overlays hand focus to the newest window and are hidden under fullscreen, which is why neither is
used.

Their buffers are [translucent](../../services/windows.md#translucent-windows), premultiplied
`argb8888` blended over what is beneath on both backends: blending a HUD-sized surface is cheap on
the CPU too. What is behind is not blurred; that would be a GPU-only effect.
Their colors are the chosen scheme's `hud` in `system.appearance`
([style.md](../../library/ui/style.md#hud-surfaces)), which `ui::hudColors` turns into a palette.

Super+Space, the Copilot key or a keyboard's launcher key reaches the Shell as a
[panel event](../../services/windows.md#panel-events), and floating a window is Super+.

## Testing

- On the build machine: the model's matching, ordering, confirmation, keys, history and Run row
  (`launcher model`); parsing the `application` section (`service manifests`); the catalog's
  reserved names, refusals, lookups and entries' identities (`application catalog`); hiding and
  showing an application (`settings`); HUD placement (the seat test); blending a
  translucent window (the scene test); the Super+Space binding (the shortcuts test); and the bar's
  launcher icon (`declarative controls`).
- In the suite: `followsApplications` follows a directory of bundles as one is added, loses its
  program and gets it back, has its manifest renamed over and is removed; `useHud` opens HUD
  surfaces from a panel and checks who may, placement, resizing, focus taken and given back,
  passive focus and closing with the panel; `useShell` runs `Shell --smoke`, which paints the
  launcher with "s" typed in it.
- The `launcher` golden image ([tools/drive/README.md](../../tools/drive/README.md)) presses
  Super+Space on the running desktop and types a search.
- By hand, under QEMU with the screen photographed: browsing, the confirmation, launching an entry
  and a command, history, the notifications and the icons.

## Limitations

- The suite cannot press keys, so Super+Space reaching the panel is tested there only as far as the
  compositor's binding, and end to end only by the `launcher` golden image.
- Entries a person defines, menus from services, and bundles on removable volumes are not listed.
