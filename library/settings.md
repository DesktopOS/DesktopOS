# Settings and configuration

The settings library keeps configuration semantics separate from its file formats. Public callers
use [`Value`](../user-include/settings/value.h), [`Schema`](../user-include/settings/schema.h) and
[`Store`](../user-include/settings/store.h); TOML and JSON are adapters around that model.

## Value model

The model contains ordered objects, arrays, strings, signed integers, floating-point numbers and
booleans. It has no null value. A missing object member means unset, automatic, inherited or use
the next-precedence layer. TOML dates and times are rejected; a schema can describe a date-time as
a string with a JSON Schema `format` annotation.

`Schema` accepts the JSON Schema shape used by settings files. The validator currently implements
types, properties, required members, additional properties, array items, enum and const values,
numeric and collection limits, and defaults. Presentation annotations such as `x-ui-control` are
retained in the schema document for GUI and tooling consumers.

## Persistence and precedence

`Store` resolves layers in this order:

```
system TOML -> user TOML -> runtime overrides
```

An absent member falls through to the next layer. Schema defaults are applied after merging. A
failed parse or validation leaves the active value tree and its notifications unchanged. `setMany`
validates the complete candidate before changing anything, so a multi-field update is atomic in
memory.

The user layer is kept as toml11's `ordered_value`. Saving updates the selected values while
retaining ordering and comments that toml11 associates with the document; it does not promise
byte-for-byte formatting. Writes go to a same-directory temporary file, flush and sync that file,
then rename it over the user file. `reload()` is the synchronization hook for a file watcher or a
service event loop to use after external edits.

Observers subscribe to a dotted path prefix. A subscription to `display.*` receives changes below
`display`; callbacks receive the changed path and optional before/after values. The store is
intended to be owned by one service/event-loop thread; synchronization between processes belongs
to the service or IPC layer that embeds it. The current integration supplies that service core and
the CLI/GUI clients; it does not invent a background file watcher where the filesystem has no event
API yet.

## CLI and GUI

The `Settings` application exposes the same schema and store through:

```
Settings get <key>
Settings set <key> <value>
Settings reset <key>
Settings describe <key>
Settings list
```

The executable is installed as `/Apps/Settings`; it runs the GUI with no command and the CLI with a
command. The schema is installed at `/Desktop/Configuration/Settings.schema.json`, and the service paths used by
the current integration are `/Desktop/Configuration/Settings.toml` and `/Home/Settings.toml`.

The GUI uses schema-backed persistence for its desktop preferences. Other settings can be exposed
without changing the storage API by adding schema properties and controls that map to those paths.

## Machine-oriented JSON

Service manifests and other machine-owned metadata remain JSON. Their parsers do not use TOML, and
the common settings value model deliberately remains available for JSON-oriented schema consumers
without making TOML part of a manifest's interface.
