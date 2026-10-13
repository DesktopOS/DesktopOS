# Launcher (proposal)

This is a proposal being implemented in [phases](#phases), each marked there when it has landed. It
replaces the bar's launch field and power menu
with a launcher in the [Shell](README.md) process, opened by Super+Space or an icon at the left of
the bar.

## Behavior

The launcher shows a list of menus, starting with **Apps** and **Power**. Choosing one, with the
arrow keys and Enter or by clicking, replaces the list with that menu's contents. **Apps** lists
the applications installed on the system volume and the user volume, in alphabetical order.
**Power** lists Sleep, Shut Down and Restart, which call the
[Power service](../../services/power.md) as the bar's power menu does now.

Typing filters at any time and from any level: the text field always has the keyboard, and the
list shows every match in the whole tree, each with the path it lives under ("Power › Shut Down").
Menus match as well, so "pow" offers **Power ›**. Enter chooses the selected row, which is the top
match until the arrow keys move the selection.

| Key | Effect |
|---|---|
| Up, Down | Move the selection; focus stays in the field |
| Enter | Choose the selected row; on a menu, open it |
| Right with an empty field | Open the selected menu |
| Backspace with an empty field | Go up a level |
| Escape | Clear the field; if it is empty, go up a level; at the top, close |
| Super+Space | Close |

Choosing an action closes the launcher. Launch and power failures appear in the bar's status
line, since they can arrive after the launcher has closed.

### Matching and order

Matching ignores case. A row's score is its best tier, best first:

1. The text is the row's whole name.
2. The text is a prefix of the name.
3. The text is a prefix of a word in the name.
4. The text is a prefix of one of the row's keywords, so "reboot" finds Restart.
5. The text's characters appear in order in the name ("sttg" finds Settings).

Within a tier, rows are ordered by usage history, then applications before other rows, then
alphabetically. History is kept per row identity (below) as a count and last-used time, which
counts half as much for each 30 days since, and records choices made in the launcher only, commands
run with **Run** included. It is kept in `/User/Settings/Launcher.json`, at most 256 rows, and
nothing is written there until the file has been read. Browsing a menu without typing uses the menu's own
order, so history never reorders a menu.

### Destructive actions

An action can be marked destructive: Shut Down and Restart are; Sleep is not. Chosen by browsing
into Power, a destructive action runs at once. Reached through a search, the first Enter replaces
the row with a confirmation ("Shut Down? Press Enter again") and only a second Enter runs it, so
typing "s" and pressing Enter can never stop the machine on its own.

### Running a command

With text in the field, the last row is **Run "text"**. It splits the text into words, honoring
double quotes and backslashes, with no other expansion, and launches the first word through the
Loader with the rest as arguments, as the bar's field does today with `terminal` set, so a
command-line program gets a Terminal window of its own. The row moves to the top when the first
word names an installed program exactly and no row is in the first tier, so `vi` followed by Enter
runs vi even if a fuzzy match exists. This is how programs without launcher entries stay one
keystroke away. A command run this way joins usage history under its text, and is offered as a row
of its own when later text matches it.

## Menu model

The launcher's contents are a tree of menus and actions built by providers in the Shell, each
written in C++:

- **Apps** from the [application catalog](#application-catalog).
- **Power**, static, with destructive marks.

A provider fills a menu when it opens and may update it while it is shown, so later menus whose
contents come from services (workspaces, open windows, Wi-Fi networks, Settings pages) fit the same
shape. Each provider says whether its rows take part in search from other levels, so typing never
starts something expensive such as a Wi-Fi scan.

A row's identity, used for history, is its provider and a key the provider chooses: for an
application, the program's identity as [workspaces.md](../../services/workspaces.md) defines it
plus the entry's arguments.

The model, [launcher.h](launcher.h) (tree navigation, matching, ordering, confirmation and key
handling), is pure policy, like the compositor's
[shortcuts.h](../../services/compositor/shortcuts.h), and is tested on the build machine
(`shell launcher`). [launcher_view.h](launcher_view.h) draws the rows: a picture, the name, where a
search result lives, and an arrow on a menu. Rows never take keyboard focus from the search field;
a click chooses one, the wheel scrolls the list, and at most ten are shown, scrolled to keep the
selected one in view.

## Application entries

A program appears in the launcher only if its manifest declares launcher entries. They go in an
`application` section of the same JSON file that declares what the program uses, so a package has
one manifest: a system program's in `/Desktop/Manifests/Packages`, a bundle's `Manifest.json` (see
[loader.md](../../library/loader.md#application-bundles)).

```json
{
  "program": "Settings",
  "uses": ["windows", "settings"],
  "application": {
    "launch": [
      { "name": "Settings", "keywords": ["preferences", "control panel"], "icon": "settings" },
      { "name": "Display Settings", "arguments": ["display"], "keywords": ["resolution", "scale"] }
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
Loader's `terminal` launch, so it needs nothing more than an entry. Programs without a manifest,
such as zsh and the toybox commands, have no entries; giving one an entry means giving it a
manifest. Entries a person defines, such as a command with fixed arguments, cannot go in a package's
manifest, which the sealed system volume holds for system programs; they belong to a later
provider with a file of its own on the user volume.

### Who reads the section

`application` holds what describes a program to people and to the desktop, and later file
associations for a file manager will join it. The Loader, Device Manager and Vfs know the key, so a
manifest with it parses, but never read inside it:

- A mistake in it cannot fail a launch, or the Loader's installed catalog and so the boot, as a
  system manifest that fails to parse does ([loader.cpp](../../services/loader/loader.cpp),
  `readInstalledCatalog`).
- The most privileged user-space process parses no more untrusted text than it does now.
- Fields added to the section later do not change boot-critical code.

Unknown top-level keys are still rejected by every reader, so a misspelled `uses` is still found.

The section's parser is a second entry point in
[manifest.cpp](../../services/loader/manifest.cpp), beside `parseManifest`, so the format keeps one
definition; the [application catalog](#application-catalog) compiles both, as the Device Manager
and Vfs compile `parseManifest` now. It is strict: an unknown key, a wrong type or an empty name is
an error, and the catalog leaves that manifest's entries out and logs why. Because the section is
untrusted input from the user volume, the parser bounds the number of entries and keywords and the
lengths of names and arguments.

A bundle's manifest may hold `application` as well as `program` and `uses`. A bundle whose
`application` section is invalid still runs, from **Run** or a shell, but is not listed; one whose
`uses` is invalid fails to launch, as now.

### Checking manifests at build time

No manifest is checked before boot today, so a mistake in a system manifest's `uses` is found when
the Loader refuses the installed catalog. A host tool built from the same parser checks every
manifest in `package_manifests` and `boot_service_manifests`, both parts, and fails the build on
an error.

## Application catalog

`libapplications.so` ([catalog.h](../../user-include/applications/catalog.h)), used by the Shell
for now, reads `/Desktop/Manifests/Packages` once (the system volume is sealed) and each
`/User/Apps/<name>/Manifest.json`, and its `Watcher` follows `/User/Apps` and each bundle's manifest.
A bundle whose name matches a system program replaces that program's entries, as bare-name
resolution does, even when it declares none. An entry carries the absolute path of its program, so
what is listed is what runs. A bundle whose manifest does not parse, or that the Loader would refuse,
is left out and logged. Bundles under `/Volumes` are not listed.

It becomes a service if a file manager or the compositor needs the same view kept consistent
between processes.

## Icons

An entry's `icon` names an icon in the system's Apps [icon set](../../icons/README.md)
(`/Desktop/Icons/Apps.icons`) for a program under `/Desktop`, and in the bundle's own
`Icons.icons` for a bundle, which the SDK builds with the same compiler. Until those exist, every
application's row draws the generic application glyph from the Controls set. The same icon can later replace the generic caption icon
on window frames.

## The launcher's window

The launcher has a look of its own: dark, translucent, with no frame or title bar. The volume and
brightness notifications below use the same surface and colors.

### HUD surfaces in the compositor

A **HUD surface** is a new kind of overlay that only the panel's client may create:

- It has no frame, and casts the overlay shadow.
- The compositor places it from a size and a position kind: upper-center for the launcher, with its
  top edge fixed so the list grows and shrinks downward; top-right, just under the bar, for
  notifications, or at the top-right of the screen while a fullscreen window hides the bar.
- It is drawn above fullscreen windows, and belongs to no workspace.
- **Interactive** HUD surfaces take keyboard focus when they open, whether or not the panel has it,
  and on closing give it back to the window that had it, unless focus moved somewhere else in the
  meantime. A window the launcher starts takes focus when it is created, as any new window does.
- **Passive** HUD surfaces are outside the seat, like [tooltips](../../services/windows.md#anchored-popups):
  input and focus pass through them.

Anchored popups need their owner focused and hand focus back to the owner, and independent overlays
hand focus to the newest window and are hidden under fullscreen, which is why neither is reused.

### Translucency

A buffer acquired as premultiplied `argb8888` is blended over what is beneath it on both backends
([Translucent windows](../../services/windows.md#translucent-windows)). Blending a HUD-sized surface
is cheap on the CPU too, so no backend draws it opaque. Blurring what is behind is not done; it
would be a GPU-only effect, and its cost is unmeasured.

### Colors

`colors.hud` in `system.appearance` ([appearance.json](../../library/ui/appearance.json)): the
background, its opacity as a percentage (colors are `#RRGGBB`), search field, text, secondary text,
selection and rules. See [style.md](../../library/ui/style.md#hud-surfaces).

### Shortcuts reaching the Shell

The compositor keeps every Super binding. Super+Space becomes a command the compositor delivers as
an event on the panel's input queue, and the Shell opens or closes the launcher. Floating a window
moves to **Super+F**. During [keyboard capture](../../services/windows.md#keyboard-capture),
Super+Space reaches the captured window, as other shortcuts do.

The same event carries brightness and volume key presses, which the compositor already handles.
The Shell shows a passive HUD notification with the new level, which it learns from the
`Compositor.brightness` and `Audio.masterVolume` watches it already keeps, and hides it 1.5 seconds
after the last key. Changes made with the bar's sliders or in Settings show no notification.

## The bar

The power icon and its menu, and the launch field and Launch button, are removed. A launcher icon
takes the field's place at the left, after the workspace button. The status line stays.

## Testing

- The model, matching and ordering, and parsing the manifest's `application` section: host tests.
- The catalog's shadowing and bad bundles: the suite's bundle fixtures.
- Super+Space reaching the panel, HUD focus return and passive input: the window tests.
- `Shell --smoke-launcher` paints the launcher with a query, as `--smoke` paints the power menu.

## Phases

1. The build-time manifest check. Done.
2. Done: the manifest's `application` section, skipped by the system services; entries for Settings,
   Terminal, `top` and `python`; the catalog library.
3. Done: Super+F floats; Super+Space, brightness and volume events to the panel
   ([Panel events](../../services/windows.md#panel-events)); [HUD
   surfaces](../../services/windows.md#hud-surfaces) with their focus and fullscreen rules.
4. Done: translucent window buffers, and the HUD colors.
5. Done: the launcher in the Shell; the bar's power menu and launch field went.
6. Done: volume and brightness notifications ([README](README.md#notifications)).
7. Application icons: the Apps set, bundle icons through the SDK, and frame caption icons.
