# Settings and configuration

The settings library keeps configuration semantics separate from its file formats. Public callers
use [`Value`](../user-include/settings/value.h), [`Schema`](../user-include/settings/schema.h),
[`Store`](../user-include/settings/store.h) and
[`Registry`](../user-include/settings/registry.h); TOML and JSON are adapters around that model.

## Value model

The model contains ordered objects, arrays, strings, signed integers, floating-point numbers and
booleans. It has no null value. A missing object member means unset, automatic, inherited or use
the next-precedence layer. TOML dates and times are rejected; a schema can describe a date-time as
a string with a JSON Schema `format` annotation.

`Schema` accepts the JSON Schema shape used by settings files. The validator currently implements
types, properties, required members, additional properties, array items, enum and const values,
numeric and collection limits, and defaults. Presentation annotations such as `x-ui-control` are
retained in the schema document for GUI and tooling consumers; `apps/settings/README.md` lists the
`x-ui-` annotations the Settings window reads.

## Domains

Settings are divided into domains. **A domain is a schema and the files that override it.** Its
name is the dotted prefix every key in it carries, and is also its location within each tree:

| | |
|---|---|
| schema | `/Desktop/Settings/System/Display.json` |
| system overrides | `/Desktop/Settings/System/Display.toml`, normally absent |
| user layer | `/Home/Settings/System/Display.toml` |
| keys | `system.display.scale` |

**The schema is the system layer.** It sits in the system tree beside the values that would
override it, and the defaults it declares are what the system ships, so a TOML beside it is only for
an install that wants to differ from them. A `.toml` with no `.json` next to it declares no domain
and is not read.

The mapping between a name and a path capitalizes the first letter of each dotted component, and is
reversible: `domain::pathFor("system.display")` is `System/Display` and `domain::nameFor` is its
inverse. A component that is not alphanumeric, or that begins with a digit, is not a domain name.

Names begin with `system` for settings the system owns and `apps.<app>` for settings that belong to
one application. A domain's files hold only the keys below its name: `System/Display.toml` says
`scale = 2.0`, not `[system.display]`, because the name is already the path the file was found at.

A schema lives in the source tree beside whatever owns the settings it describes --
`services/compositor/display.json` -- and the `settings_schemas` map in `meson.build` gives it its
installed path. `/Desktop` is sealed, so the system tree is read only on a running system; the user
tree is the writable one.

`Registry` walks `/Desktop/Settings`, loads a `Store` per domain, and resolves fully-qualified keys
to the longest declared domain that prefixes them. It is what the GUI, the CLI and automation use. A
program that wants one domain does not need it and opens that domain's `Store` directly with
`domain::open`.

A domain whose schema will not parse is left out of the registry and reported. A domain whose
settings files are absent or invalid is kept at its schema defaults and also reported, so the GUI
and CLI can still describe and repair it.

## Persistence and precedence

`Store` resolves layers in this order:

```
schema defaults -> system TOML -> user TOML -> runtime overrides
```

An absent member falls through to the next layer. Schema defaults are applied after merging, so a
setting the system ships no file for still has the value its schema declares. A failed parse or
validation leaves the active value tree and its notifications unchanged. `setMany` validates the
complete candidate before changing anything, so a multi-field update is atomic in memory.

The user layer is kept as toml11's `ordered_value`. Saving updates the selected values while
retaining ordering and comments that toml11 associates with the document; it does not promise
byte-for-byte formatting. Writes create the directories the user tree needs, go to a same-directory
temporary file, flush and sync that file, then rename it over the user file. `reload()` is the
synchronization hook for a file watcher or a service event loop to use after external edits.

Observers subscribe to a dotted path prefix. A subscription to `display.*` receives changes below
`display`; callbacks receive the changed path and optional before/after values. The store is
intended to be owned by one service/event-loop thread; synchronization between processes belongs
to the service or IPC layer that embeds it. The current integration supplies that service core and
the CLI/GUI clients; it does not invent a background file watcher where the filesystem has no event
API yet.

## CLI and GUI

The `Settings` application exposes the same schemas and stores through:

```
Settings get <key>
Settings set <key> <value>
Settings reset <key>
Settings describe <key>
Settings list
```

A key is fully qualified, so `Settings get system.display.scale` names its domain and its path
within it, and `Settings list` prints every key every installed schema declares. `set` and `reset`
write the owning domain's user file.

The system currently declares one setting, `system.display.scale`. The layering, the CLI and the
generated window are general; what is installed is only what the system actually has.

The executable is installed as `/Apps/Settings`; it runs the GUI with no command and the CLI with a
command. `apps/testsuite/testsuite.cpp` exercises the CLI against the installed tree.

The GUI is generated from the schemas rather than written out: a schema property is all it takes to
put a control in the window. [apps/settings/README.md](../apps/settings/README.md) says which schema
shape produces which control, and which `x-ui-` annotations it reads.

## Machine-oriented JSON

Service manifests and other machine-owned metadata remain JSON, under `/Desktop/Configuration` and
`/Desktop/Manifests`. Their parsers do not use TOML, and the common settings value model
deliberately remains available for JSON-oriented schema consumers without making TOML part of a
manifest's interface.
