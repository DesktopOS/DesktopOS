# Settings and configuration

The settings library keeps configuration semantics separate from its file formats. Public callers
use [`Value`](../user-include/settings/value.h), [`Schema`](../user-include/settings/schema.h),
[`Store`](../user-include/settings/store.h) and
[`Registry`](../user-include/settings/registry.h); [JSON](../user-include/settings/json.h) is the
one serialization of that model, for schemas and settings files alike.

## Value model

The model contains ordered objects, arrays, strings, signed integers, floating-point numbers and
booleans. A missing object member means unset, automatic, inherited or use the next-precedence
layer, so a reader never sees null: it appears only in a settings file, where it removes a map
entry (see [Persistence and precedence](#persistence-and-precedence)), and `parseJson` refuses it.
A schema can describe a date-time as a string with a JSON Schema `format` annotation.

`Schema` accepts the JSON Schema shape used by settings files. The validator implements
types, properties, required members, additional properties, array items, enum and const values,
numeric and collection limits, defaults, `readOnly` (see
[Read-only domains](#read-only-domains)), and two `format`s: `"color"`, a string written `#RRGGBB`,
and `"hostname"`, a host name of one label: at most 63 letters, digits and hyphens, neither first
nor last a hyphen. JSON Schema's `hostname` also allows several labels separated by dots, which
this refuses. Any other `format` is an annotation only. Presentation annotations such as `x-ui-control` are
retained in the schema document for GUI and tooling consumers; `apps/settings/README.md` lists the
`x-ui-` annotations the Settings window reads.

## Domains

Settings are divided into domains. **A domain is a schema and the files that override it.** Its
name is the dotted prefix every key in it carries, and is also its location within each tree:

| | |
|---|---|
| schema | `/Desktop/Settings/System/Display.schema.json` |
| system overrides | `/Desktop/Settings/System/Display.json`, normally absent |
| user layer | `/User/Settings/System/Display.json` |
| keys | `system.display.scale` |

**The schema is the system layer.** It sits in the system tree beside the values that would
override it, and the defaults it declares are what the system ships, so a values file beside it is
only for an install that wants to differ from them. A values file with no `.schema.json` next to it
declares no domain and is not read.

The mapping between a name and a path capitalizes the first letter of each dotted component, and is
reversible: `domain::pathFor("system.display")` is `System/Display` and `domain::nameFor` is its
inverse. A component that is not alphanumeric, or that begins with a digit, is not a domain name.

Names begin with `system` for settings the system owns and `apps.<app>` for settings that belong to
one application. A domain's files hold only the keys below its name: `System/Display.json` says
`{"scale": 2.0}`, not `{"system": {"display": {"scale": 2.0}}}`, because the name is already the
path the file was found at.

A schema lives in the source tree beside whatever owns the settings it describes --
`services/compositor/display.json` -- and the `settings_schemas` map in `meson.build` gives it its
installed path. `/Desktop` is sealed, so the system tree is read only on a running system; the user
tree is the writable one.

`Registry` walks `/Desktop/Settings` and the bundles in `/User/Apps`, loads a `Store` per domain,
and resolves fully-qualified keys to the longest declared domain that prefixes them. It is what the
Settings window, the CLI and automation use; the window asks for the system's domains only (see
[Application domains](#application-domains)). A program that wants one domain does not need it and
opens that domain's `Store` directly with `domain::open`.

A domain whose schema will not parse is left out of the registry and reported. A domain whose
settings files are absent or invalid is kept at its schema defaults and also reported, so the GUI
and CLI can still describe and repair it. A member of a file that the schema has no setting for, as
one saved by a version of the system that had another setting, is reported and ignored
(`Store::ignored`), and the rest of the file is read. Saving the domain leaves it out.

## Application domains

An application's domain is `apps.<program>`, its name the program's with the first letter lowered.
Where its schema is depends on where the program is installed; its user file is always in the
program's data directory, `Settings.json` beside its [state](#program-state):

| | system application | bundle |
|---|---|---|
| program | `/Desktop/Apps/Terminal` | `/User/Apps/Doom/Doom` |
| schema | `/Desktop/Settings/Apps/Terminal.schema.json` | `/User/Apps/Doom/Settings.schema.json` |
| user layer | `/User/State/Terminal/Settings.json` | `/User/State/Doom/Settings.json` |

The data directory is what a program [opened](loader.md#opened-programs) from the desktop may write
and no other opened program sees, while every file view keeps `/User/Settings` read only
([files.md](../services/files.md#file-views)). So an opened application saves its own settings and
cannot change the system's or another application's, and nothing needs to ask a service for it. A
program spawned under a [sandbox profile](loader.md#sandbox-profiles) sees the directory only when
the profile does.

A bundle carries its schema beside its program, so it brings its settings with it wherever it is
installed. No two applications share a domain, since a bundle named like a system program is not
installed ([loader.md](loader.md#installed-bundles)) and `/User/Apps` holds one bundle of a name.
A bundle's schema may be at most 64 KB, since a bundle is not trusted and the Settings command
reads its schema as the program does.

A program opens its own domain with `domain::openApplication`, which finds it from where the
Loader says the program is ([`base::programPath`](../user-include/base/process.h)), so a bundle run
from a stick under `/Volumes` reads the schema it carries rather than whatever `/User/Apps` holds.
Another program opens it by name with `domain::open`, which looks in `/User/Apps` first and then the
system tree, in the Loader's order.

**The Settings window shows only the system's domains.** An application shows its own settings in a
window of its own, which can be the same generated form over its one domain
([application settings windows](../apps/settings/README.md#application-settings-windows)). The `Settings` command reaches every domain, application and bundle domains
included, so a script or a test can read and change them.

## Settings files

A settings file is a JSON object. Unlike a schema, it may also hold `//` and `/* */` comments and
trailing commas, so a person editing one can say why a value is there:

```
// The panel is a 14-inch 1080p screen.
{
  "scale": 1.5,
}
```

A file holding only white space sets nothing, as an absent one does. A parse error names the file,
line and column.

## Read-only domains

`system.boot` and `system.log` are read by services that run before any volume is mounted: the
Loader reads `system.boot` for the first program, the VFS for the identity of a disk image's data
volume ([storage.md](../services/storage.md#a-first-boot)), and the Logger reads `system.log` for
its thresholds. They cannot reach `/Desktop/Settings` or `/User`,
so the build puts both schemas in the boot archive at the same paths as on the system volume, and
[`settings/archived.h`](../user-include/settings/archived.h) reads each schema's top-level
defaults with Boost.JSON. None of the three uses this library: the Loader is statically linked, and
`libsettings.so` is not in the boot archive.

`services/logger/log.schema.json` is installed as it is. `meson.build` fills in the defaults of
the boot schema from `services/loader/boot.json.in`: the data volume's identity, the initial program
and environment, and the `trace_categories` option.

Because those readers see only the defaults, both schemas carry `"readOnly": true`. A `readOnly`
node applies to everything below it. `Store` refuses any layer -- system file, user file or runtime
override -- that sets a read-only key, so `set` and `reset` fail with "is read only", and a file
that sets one is reported and the domain kept at its defaults. The GUI shows read-only keys as
labels and `Settings describe` prints `Read only`. `archived::defaults` refuses a schema that is not
marked read only, so a domain that files could override is not read without them.

The boot command line's `log=` and `trace=` still override these values for one boot; see
[commandline.md](commandline.md).

## Proposable settings

`"x-proposable": true` on a domain's root lets a program that may not write settings propose changes to the
domain's, which a person accepts or declines ([proposed
settings](../services/policy.md#proposed-settings)). `"x-proposable": false` on a node withholds it and
everything below it. The display, mouse, touchpad, appearance and volume schemas opt in. Withheld from them are
the resolution and the color profile, which a person may be unable to see to undo, and the wallpaper's
image, which names a file. A domain that gives access to anything, or names a program to run, does not
opt in. A bundle's schema is not read for it.

## Persistence and precedence

`Store` resolves layers in this order:

```
schema defaults -> system file -> user file -> runtime overrides
```

The schema's defaults are the bottom layer -- every `default` it declares, with each named
property's defaults below its parent's -- and each layer above is applied to the one below as a
[JSON merge patch](https://www.rfc-editor.org/rfc/rfc7396):

- **Objects merge member by member.** An absent member falls through to the layer below, so a file
  that sets one member of an object leaves the others as they were. This holds for maps -- objects
  whose members the schema does not name, described by `additionalProperties` -- as much as for
  named properties, so a user file that adds a profile keeps the profiles the schema ships, and one
  that changes a shipped profile's font keeps its size.
- **Anything else replaces what was below it**, arrays included. A list a person sets, such as
  `system.time.servers`, is the whole list.
- **`null` removes a map entry** from the layers below. It may stand only where the schema names no
  property; a named setting is put back with `reset`, and a null inside an array is refused, since
  an array is replaced whole. `Store::remove` and `Settings remove` write one. `reset` erases it, so
  the entry comes back. A null never reaches a reader.

A map entry or array element exists only once a layer adds it, so after the layers are applied
each one takes the defaults its `additionalProperties` or `items` schema declares. A failed parse or
validation leaves the active value tree and its notifications unchanged. `setMany` validates the
complete candidate before changing anything, so a multi-field update is atomic in memory.

So a schema should make a collection a person adds to -- profiles, key bindings, color schemes --
an object keyed by name, not an array: a key is what lets a layer change or remove one entry and
keep the rest. An array is for a value that is a list.

Saving writes the whole user layer back as JSON, two-space indented with one member to a line, in
the order the file and later `set` calls gave the members. A `reset` that leaves an object empty
removes the object too. **Comments do not survive a save**: a file a person annotated keeps its
values but loses its comments the first time `Settings set`, the Settings window or a program
changes it. The system file is on the sealed `/Desktop` and is never rewritten. Writes create the directories the user tree needs, go to a same-directory
temporary file, flush and sync that file, then rename it over the user file. The rename replaces the
file in one request, so a reader never finds it missing; see
[files.md](../services/files.md#watching-directories).

Observers subscribe to a path prefix. A subscription to `display` receives changes to `display` and
below it, and one to `display.*` only those below; callbacks receive the changed path and optional
before/after values. A change inside an array is reported per element, as `servers[0]`, and reaches
a subscriber to the array. A store belongs to one thread, normally the one running the program's
executor. `save` waits for the disk on that thread. `saving` gives a function that writes the values as
they were when it was asked for and touches nothing of the store's, for a
[worker](executor.md#workers) to run.

## Key paths

A key path names a value by the members leading to it, separated by dots:
`system.display.scale`. A member name that a bare component cannot spell -- one holding a dot, a
double quote, a bracket, a backslash or white space, or an empty one -- is written in double quotes,
inside which `\"` and `\\` stand for a quote and a backslash, as jq writes them. In a domain
`apps.example` whose profiles and key bindings are maps keyed by name:

```
Settings get 'apps.example.profiles."my.host".font'
Settings remove 'apps.example.keys."Ctrl+."'
```

Map keys such as hardware addresses need no quotes:
`system.network.interfaces.52:54:00:12:34:56.enabled`. Any component may be quoted, but the paths
the library reports -- in change notifications, diagnostics and `Settings list` -- quote only what
has to be. A program building a path from a name uses
[`path::join`](../user-include/settings/path.h) rather than concatenating, so a name with a dot in
it stays one component.

## Following changes

A setting can change while a program that read it is running: another program saves it, or someone
edits the file. [`Watcher`](../user-include/settings/watcher.h) follows one domain's user file and
reloads the store when it changes, and the store's subscribers are called for each value that
differs. A program that reads a domain once at startup opens it with `domain::open`, subscribes to
the keys it acts on, and keeps a `Watcher` for as long as it wants to hear about them:

```cpp
auto display = domain::open({}, "system.display", error);
display->subscribe("scale", [](std::string_view, const Value *, const Value *after) { ... });
Watcher watcher(executor, *display, {}, "system.display");
```

Only the user file is followed. The schema and the system file are on the sealed `/Desktop`, so on a
running system `/User/Settings` is the only place a domain's values change. The file is followed from
before it exists, through a `/User/Settings` that has no directory for the domain yet and a `/User`
whose volume has not attached or was removed. A file appearing overrides the system values, a file removed falls
back to them, and a file replaced or rewritten is read again.

The watcher is a [`vfs::PathWatch`](../services/files.md#following-a-path) with a settle delay of
100 ms, so a file truncated and then written by a shell is read once, after the write. A reload also
happens whenever the watcher begins following the file's directory, including when it starts; it
calls no subscribers unless a value changed. A reload that fails because the file does not parse or
does not match the schema leaves the store as it was and is passed to the watcher's `failed`
callback.

A write reaches the watcher when the writer closes or syncs the file, or within about five seconds if
it writes through a mapping and does neither; see
[files.md](../services/files.md#watching-directories). The watcher uses libbase-cpp, so it is not
part of the host build of this library.

## CLI and GUI

The `Settings` application exposes the same schemas and stores through:

```
Settings get <key>
Settings set <key> <value>
Settings propose <key>=<value> ...
Settings reset <key>
Settings remove <key>
Settings describe <key>
Settings list
```

A key is fully qualified, so `Settings get system.display.scale` names its domain and its path
within it, and `Settings list` prints every key every installed schema declares. `set`, `reset`
and `remove` write the owning domain's user file. `propose` [asks the
person](../services/policy.md#proposed-settings) instead, for a program that may not write it.

The installed domains are the `settings_schemas` map in [meson.build](../meson.build), each
schema beside what owns it; `Settings list` prints their keys. The layering, the CLI and the
generated window are general; what is installed is only what the system actually has.

The executable is installed as `/Desktop/Apps/Settings`; it runs the GUI with no command and the CLI with a
command. `apps/testsuite/testsuite.cpp` exercises the CLI against the installed tree.

The GUI is generated from the schemas rather than written out: a schema property is all it takes to
put a control in the window. [apps/settings/README.md](../apps/settings/README.md) says which schema
shape produces which control, and which `x-ui-` annotations it reads.

## Program state

What a program remembers for itself -- the launcher's history, how the workspaces were arranged --
is state, not a setting: no person chooses it, so no schema describes it, the Settings window does
not show it, and nothing merges it with a system layer. Each program keeps it in a directory of its
own, named for the program:

```
/User/State/Shell/Launcher.json
/User/State/Compositor/Workspaces.json
```

[`settings/state.h`](../user-include/settings/state.h) names a program's file and reads and writes
it as JSON, replacing the file in one request the way a settings file is saved and making the
directory on the first write. A program on the user volume that wants a setting rather than state
declares a domain for it; see [Domains](#domains). A program the desktop opens sees its own
directory here and no other program's; see [opened programs](loader.md#opened-programs). The
directory also holds its application domain's user file, `Settings.json`, so a program does not
name a state file `Settings`.

### Drafts

What a window would lose if its program ended, the work a person has not saved, is a draft, kept as
they work rather than at the end: a program has no last chance to save when it crashes, and a few
seconds when the computer stops. [`ui::Draft`](../user-include/ui/draft.h) keeps one for a window. It
asks the program what there is to keep three seconds after the first change not yet written, or
however long the program chose, later for a long document, and at once where the program asks, as it does when the
[computer is stopping](../services/power.md). A program that says there is nothing to keep, as once a
person has saved, has the draft removed.

[`settings/drafts.h`](../user-include/settings/drafts.h) has the files, in `Drafts` in the program's
state directory, `/User/State/Editor/Drafts`. Each draft has a name of its own, which its window
holds for as long as it is open, by a lock that goes with the process however that ends. So another
window can tell a draft left behind from one in use, and takes it over by its name. A draft is a line
of JSON, whatever the program needs to know to open the work again, and then the work as it is, and
is replaced in one request, so a stop part way leaves the last one whole.

A program keeps nothing secret in a draft: what is typed in a password field is left out.

## Other JSON

Manifests are JSON too, under `/Desktop/Manifests` and as a bundle's `Manifest.json`, but are read
by the Loader's parser ([services/loader/manifest.cpp](../services/loader/manifest.cpp)) rather
than through this library.
