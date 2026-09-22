## Comments
- Prefer clear, self-documenting code over comments.
- Keep comments as concise as possible.
- Don't explain why something changed from the way it used to be.
- Fix existing comments when you encounter any that are out of date or need improvement.
- Explain non-obvious contracts, ownership, locking, units, or failure behavior. Omit narration of what the code already says.
- Keep a comment attached to the declaration or operation it describes when moving or inserting code.

## Documentation
- Use plain, direct language. Avoid metaphors, rhetorical questions, repeated justifications, and emphatic claims that a design is obvious or inevitable.
- Describe current behavior. Verify API names, error codes, ordering, and limitations against the implementation before documenting them.
- Keep one authoritative explanation per topic and link to it. Prefer source links over duplicated implementation inventories and counts that change as code grows.
- Update affected comments and markdown with the implementation. Check for claims that a feature is absent, unfinished, or planned when adding it.
- Label proposals as proposals. Replace completed phase plans and checklists with the resulting contracts and any still-relevant decisions or limitations; git records the history.
- Qualify guarantees and performance claims. Distinguish tested behavior from assumptions; give measurements a command, configuration, and date.

## Commits
- Commit changes to master once you're done.
- Write a description to accompany the commit.
- Prefer splitting larger work into phases that can be tested and committed separately.

## C++ Coding
- Except for anonymous namespaces, do not define new top level namespaces -- everything should be directly within the desktop namespace or a namespace under it.

## Testing
- When debugging something that only reproduces on real hardware, flashing and booting is the slow step: minimize round trips by batching every useful change and piece of instrumentation into each build, and skip extensive QEMU testing in between. Don't commit temporary debug code or logging. Once the issue is resolved, commit the fix and anything with lasting debugging value, and discard the rest.
- `tools/run.py test aarch64 --headless` is how to validate a change: it builds the test build, boots it with no window, prints the debug console, and exits non-zero if a suite fails or the kernel panics. `x86_64` for the other architecture.
- Without `--headless` the same command opens a window and never exits, so only a person can run it.
- `tools/run.py production aarch64` builds and boots the product instead: no DBG, and the shell rather than the test suite.
- A headless test run ends by stopping the machine through the Power service, and passes only if it does. `--power restart` ends the same suite with a restart instead; a change to the Power service (`services/power.md`) has to pass both. `--power none` ends with the suite starting a shell.
- `--hardware` boots the same build with emulated real devices in place of the virtio ones: SATA disks behind AHCI, PS/2 input on x86_64 or USB input on aarch64, and a UEFI framebuffer on x86_64. Both device sets have to pass.
- Test builds live in `build-<arch>`, production builds in `build-<arch>-production`. Inside either, a plain `ninja` rebuilds the boot disk and volume images, and `ninja run` boots them.
- The logger boots at `info`, so `logDebug` output is dropped unless the run passes `--command-line log=debug` (or a per-tag override; see `library/commandline.md`). The kernel's own output always reaches the captured console.

## Measuring
- `tools/run.py test aarch64 --headless --trace=<categories>` builds with tracing on, boots, and prints where the time went; `--trace` on its own means every category. It writes `trace.json` beside `run.log`.
- `tools/trace-report.py <log>` reports on a console already captured. `--tree <span>` breaks one span into what it is made of, and `--mode compare --against <log>` diffs two runs. See `library/trace.md`.

## Architecture
- DesktopOS owns its native UI framework and uses Skia for general drawing. See `library/ui.md` for the selected boundaries and remaining framework work.
- GPU rendering is an eventual goal. Keep scene drawing independent of CPU mappings and presentation transport. Preserve explicit resource ownership and completion boundaries; do not make CPU pixel access a requirement of future renderer APIs.
- Flag gaps or potential improvements in architecture over the course of planning and executing. It's better to fix the architecture to cleanly support what we're trying to accomplish.
- Document interesting architectural decisions and plans in markdown files that live in appropriate locations within the code base. Likewise, feel free to modify existing documentation if you find it to be out of date.
