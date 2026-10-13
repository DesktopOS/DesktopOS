# Launcher

The launcher is how a person starts programs and stops the machine. It runs in the
[Shell](README.md) process and opens with Super+Space or the launcher's icon at the left of the bar,
as a dark, translucent [HUD surface](../../services/windows.md#hud-surfaces) centered below the bar.
The same surface and colors show the [volume and brightness notifications](README.md#notifications).

## Behavior

The launcher shows a list of menus, **Apps** and **Power**. Choosing one, with the arrow keys and
Enter or by clicking, replaces the list with that menu's contents. **Apps** lists the applications
installed on the system volume and the user volume, in alphabetical order. **Power** lists Sleep,
Shut Down and Restart, which call the [Power service](../../services/power.md).

Typing filters at any time and from any level: the search field always has the keyboard, and the
list shows every match in the whole tree, each with the menu it lives in ("Power"). Menus match as
well, so "pow" offers **Power ›**. Enter chooses the selected row, which is the top match until the
arrow keys move the selection.

| Key | Effect |
|---|---|
| Up, Down | Move the selection, wrapping; focus stays in the field |
| Enter | Choose the selected row; on a menu, open it |
| Right with an empty field | Open the selected menu |
| Backspace with an empty field | Go up a level |
| Escape | Clear the field; if it is empty, go up a level; at the top, close |
| Super+Space | Close |

Choosing an action closes the launcher, as does a click anywhere else, which takes its focus. Focus
then goes back to the window that had it when the launcher opened; a program the launcher starts
takes focus when its window opens. Launch and power failures appear on the bar after the
launcher's icon, since they can arrive after the launcher has closed.

### Matching and order

Matching ignores case. A row's score is its best tier, best first:

1. The text is the row's whole name.
2. The text is a prefix of the name.
3. The text is a prefix of a later word in the name.
4. The text is a prefix of one of the row's keywords or of a later word in one, so "reboot" finds
   Restart.
5. The text's characters appear in order in the name ("sttg" finds Settings).

Within a tier, rows are ordered by usage history, then applications before other rows, then
alphabetically. History is kept per row identity (below) as a count and last-used time, which
counts half as much for each 30 days since, and records choices made in the launcher only, commands
run with **Run** included. It is kept in `/User/State/Shell/Launcher.json`, at most 256 rows, and
nothing is written there until the file has been read. Browsing a menu without typing uses the
menu's own order, so history never reorders a menu.

### Destructive actions

Shut Down and Restart are destructive; Sleep is not. Chosen by browsing into Power, a destructive
action runs at once. Reached through a search, the first Enter turns the row into a confirmation
("Shut Down?", "Press Enter again") and only a second Enter runs it, so typing "s" and pressing
Enter can never stop the machine on its own. Moving the selection or typing forgets the
confirmation.

### Running a command

With text in the field, the last row is **Run "text"**. It splits the text into words, honoring
double quotes and backslashes, with no other expansion, and launches the first word through the
Loader with the rest as arguments and `terminal` set, so a command-line program gets a Terminal
window of its own. The row moves to the top when the first word names an installed program, one in
`/Desktop/Apps` or a bundle in `/User/Apps`, and no row matches as a whole name, so `vi notes.txt`
followed by Enter runs vi even when a looser match exists. This is how programs without launcher
entries stay one keystroke away. A command run this way joins usage history under its text, and is
offered as a row of its own when later text matches it.

## Menu model

The Shell builds the launcher's tree of menus and actions in C++: **Apps** from the
[application catalog](#application-catalog), rebuilt when the catalog changes with the menus open
kept open, and **Power**. A row's identity, which history uses, is its menu and a key within it: for
an application, the program's identity as [workspaces.md](../../services/workspaces.md) defines it
(its name under `/Desktop`, its path in a bundle) plus the entry's arguments.

A menu can keep its children out of search from other levels (`Item::searched`), so a later menu
whose contents are expensive to find, such as Wi-Fi networks, is found by its own name without
being searched into. Every menu so far is searched.

The model, [launcher.h](launcher.h) (tree navigation, matching, ordering, confirmation and key
handling), is pure policy, like the compositor's
[shortcuts.h](../../services/compositor/shortcuts.h), and is tested on the build machine
(`shell launcher`). [launcher_view.h](launcher_view.h) draws the rows: an icon, the name, the menu a
search result lives in, and an arrow on a menu. Rows never take keyboard focus from the search
field; a click chooses one, the wheel scrolls the list, and at most ten are shown, scrolled to keep
the selected one in view. The Shell declares the launcher with `ui::hud`
([declared popups](../../library/ui/README.md#declared-popups)), whose `intercept` gives it the keys
above before the field sees them, and grows and shrinks it with the list.

## Application entries

A program appears in the launcher only if its manifest declares launcher entries. They go in an
`application` section of the same JSON file that declares what the program uses, so a package has
one manifest: a system program's in `/Desktop/Manifests/Packages`, a bundle's `Manifest.json` (see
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

An entry always launches its manifest's own program, so one package cannot list another under its
name. A program that does not use `windows`, such as `top`, opens in a Terminal through the
Loader's `terminal` launch, so it needs nothing more than an entry. Settings, Terminal, Python and
`top` have entries. Programs without a manifest, such as zsh and the toybox commands, have none;
giving one an entry means giving it a manifest. Entries a person defines, such as a command with
fixed arguments, cannot go in a package's manifest, which the sealed system volume holds for system
programs; they would need a file of their own on the user volume, which nothing reads yet.

### Who reads the section

`application` holds what describes a program to people and to the desktop; file associations for a
file manager would go there too. The Loader, Device Manager and Vfs know the key, so a manifest with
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

`libapplications.so` ([catalog.h](../../user-include/applications/catalog.h)), used by the Shell and
the compositor, reads `/Desktop/Manifests/Packages` once (the system volume is sealed) and each
`/User/Apps/<name>/Manifest.json`, and its `Watcher` follows `/User/Apps` and each bundle's manifest.
A bundle whose name matches a system program replaces that program's entries, as bare-name
resolution does, even when it declares none. An entry carries the absolute path of its program, so
what is listed is what runs. A bundle whose manifest does not parse, or that the Loader would refuse,
is left out and logged. Bundles under `/Volumes` are not listed. The catalog is tested on the build
machine (`application catalog`).

Each process reads the catalog itself. It would become a service if a file manager needed a view
kept consistent between processes.

## Icons

An entry's `icon` names an icon in the system's Apps [icon set](../../icons/README.md)
(`/Desktop/Icons/Apps.icons`) for a program under `/Desktop`, and in the bundle's own
`Icons.icons` for a bundle, which the SDK's `mkicons.py` builds
([sdk.md](../../library/sdk.md#bundle-icons)). The catalog says where each is (`Catalog::iconOf`).
The launcher draws an application's row with its icon, 16 units square, and with the Controls set's
generic application picture when it names none, or its set does not open or does not hold it. The
compositor draws the same icon in the caption of each of the program's windows and in its tab in a
stack, finding the program's entries by the name the Loader gave the window
(`Catalog::forProgram`), and the Window set's generic program icon otherwise
([windows.md](../../services/windows.md#input-and-current-limits)). Both follow the catalog, so a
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
the CPU too. What is behind is not blurred; that would be a GPU-only effect, and its cost is
unmeasured. Their colors are `colors.hud` in `system.appearance`
([style.md](../../library/ui/style.md#hud-surfaces)), which `ui::hudColors` turns into a palette.

Super+Space and the brightness and volume keys reach the Shell as
[panel events](../../services/windows.md#panel-events), and floating a window is Super+F.

## Testing

- On the build machine: the model's matching, ordering, confirmation, keys and history
  (`shell launcher`); parsing the `application` section (`service manifests`); the catalog's
  shadowing, refusals and lookups (`application catalog`); HUD placement (the seat test); blending a
  translucent window (the scene test); the Super+Space binding (the shortcuts test); and the bar's
  launcher icon (`declarative controls`).
- In the suite: `useHud` opens HUD surfaces from a panel and checks who may, placement, resizing,
  focus taken and given back, passive focus and closing with the panel; `useShell` runs
  `Shell --smoke`, which paints the launcher with "s" typed in it.
- By hand, under QEMU with the screen photographed: Super+Space, browsing and searching, the
  confirmation, launching an entry and a command, history, the notifications and the icons.

## Limitations

- Super+Space reaching the panel is tested only as far as the compositor's binding; the suite cannot
  press keys.
- A row's selection is not reported to accessibility (`Semantics` has no selected state).
- Entries a person defines, menus from services, and bundles on removable volumes are not listed.
