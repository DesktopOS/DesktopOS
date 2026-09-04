## Comments
- Prefer clear, self-documenting code over comments.
- Keep comments as concise as possible.
- Don't explain why something changed from the way it used to be.
- Fix existing comments when you encounter any that are out of date or need improvement.

## Commits
- Commit changes to master once you're done.
- Write a description to accompany the commit.
- Prefer splitting larger work into phases that can be tested and committed separately.

## C++ Coding
- Except for anonymous namespaces, do not define new top level namespaces -- everything should be directly within the desktop namespace or a namespace under it.

## Testing
- `tools/run.py test x86_64 --headless` is how to validate a change: it builds the test build, boots it with no window, prints the debug console, and exits non-zero if a suite fails or the kernel panics. `aarch64` for the other architecture.
- Without `--headless` the same command opens a window and never exits, so only a person can run it.
- `tools/run.py production x86_64` builds and boots the product instead: no DBG, and the shell rather than the test suite.
- Test builds live in `build-<arch>`, production builds in `build-<arch>-production`. Inside either, `ninja run` boots the boot disk and the two volumes, and a plain ninja rebuilds all three.
- Only `logError`/`logInfo` and the kernel's own output reach the captured console. `debugf` goes to the logger, which boots at `info` and drops it.

## Measuring
- `tools/run.py test x86_64 --headless --trace=<categories>` builds with tracing on, boots, and prints where the time went; `--trace` on its own means every category. It writes `trace.json` beside `run.log`.
- `tools/trace-report.py <log>` reports on a console already captured. `--tree <span>` breaks one span into what it is made of, and `--mode compare --against <log>` diffs two runs. See `library/trace.md`.

## Writing style
- Mannered prose substitutes metaphor and flourish for direct statement. Instead of "a parameter worth varying," the mannered writer produces "a dial worth turning." Instead of "this point still matters," they write "this point earns its keep." The phrases exist to display the writer, not to convey the idea, and readers can tell. That is why mannered prose irritates: it makes the reader work harder so the writer can perform. It is also imprecise. Metaphors drag in connotations the writer did not choose and cannot control. The fix is to say what you mean. When a literal phrase is available, use it.

## Architecture
- Flag gaps or potential improvements in archtecture over the course of planning and executing. It's better to fix the architecture to cleanly support what we're trying to accomplish.
- Document interesting archtectural decisions and plans in markdown files that live in appropriate locations within the code base. Likewise, feel free to modify existing documentation if you find it to be out of date.
