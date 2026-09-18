# Settings

Run `Settings` from the DesktopOS shell. The application previews a desktop name,
notification and motion checkboxes, and a scrolling quick-access list. Its
[declaration](model.h) uses the [native controls](../../library/ui/README.md).

Preferences are loaded from the installed settings domains and saved under
`/Home/Settings`. The desktop name and the two checkboxes belong to
`system.desktop`; the quick access list belongs to `apps.settings`. Apply
validates each domain's complete update against its JSON Schema before atomically
replacing that domain's user file. It disables itself for an empty name or a
pending update and completes a half-second timer-backed preview update. Restore
defaults resets the preview. Closing during an update cancels it and drains
outstanding window work.

The settings data model, schema validator, TOML adapter, domain layout and
layered store are documented in
[library/settings.md](../../library/settings.md). The command-line interface uses
the same domains, with fully-qualified keys: `Settings get system.display.scale`,
and likewise `Settings set`, `Settings reset`, `Settings describe` and
`Settings list`.

Use Tab/Shift+Tab to move focus, Space to toggle a checkbox, and Enter or Space to
activate a button. The name field accepts printable ASCII and supports arrow keys,
Home/End, Backspace and Delete. Wheel or Up/Down/Page Up/Page Down scroll the list;
Tab also brings focused controls into view. The whole form scrolls in a short
window. The scroll indicator does not support dragging yet.

`Settings --smoke` presents one frame and closes with a preview update queued. The
target integration suite separately checks shutdown while an update is awaiting
its timer and a frame is awaiting presentation.
