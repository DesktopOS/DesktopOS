# Settings

Run `Settings` from the DesktopOS shell.

**The window is generated from the installed schemas.** [The form](form.h) walks
every domain in `/Desktop/Settings` and builds one control per leaf key using the
[native controls](../../library/ui/README.md). The schema chooses the control:

| Schema | Control |
|---|---|
| anything under `"readOnly": true` | a label showing the value |
| `"type": "boolean"` | checkbox |
| a property with `enum` | a button per choice, the current one disabled |
| `"type": "object"` | a heading, and the properties below it |
| a fixed-length array | a bounded scroll of one control per element |
| anything else | a text field |

A field's caption is the schema's `title` followed by whatever `minimum`,
`maximum` and `x-ui-unit` it declares, so a range is visible before it is
enforced. Adding a setting to this window is adding a property to a schema;
nothing in `form.h` names one.

The only setting the window can change so far is `system.display.scale`; the
`system.boot` and `system.log` domains are read only and are shown as labels.
The table above is what the generator supports; the shapes no installed schema
uses yet are covered by [the host test](controls_test.cpp) against fixtures of
its own.

Domains are ordered with `system` first, then the rest, each alphabetically.
Values are loaded from the installed domains and saved under `/Home/Settings`.
Apply validates each domain's complete update against its JSON Schema before
atomically replacing that domain's user file, one domain at a time. It disables
itself for an empty field or a pending update and completes a half-second
timer-backed preview update. Restore defaults puts every control back to what its
schema declares, without writing. Closing during an update cancels it and drains
outstanding window work.

The settings data model, schema validator, TOML adapter, domain layout and
layered store are documented in
[library/settings.md](../../library/settings.md). The command-line interface uses
the same domains, with fully-qualified keys: `Settings get system.display.scale`,
and likewise `Settings set`, `Settings reset`, `Settings describe` and
`Settings list`.

Use Tab/Shift+Tab to move focus, Space to toggle a checkbox, and Enter or Space to
activate a button. Text fields accept printable ASCII and support arrow keys,
Home/End, Backspace and Delete. Wheel or Up/Down/Page Up/Page Down scroll the list;
Tab also brings focused controls into view. The whole form scrolls in a short
window. The scroll indicator does not support dragging yet.

`Settings --smoke` presents one frame and closes with a preview update queued. The
target integration suite separately checks shutdown while an update is awaiting
its timer and a frame is awaiting presentation.
