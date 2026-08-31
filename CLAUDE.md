## Comments
- Prefer clear, self-documenting code over comments.
- Keep comments as concise as possible.
- Don't explain why something changed from the way it used to be.

## Commits
- Commit changes to master once you're done.

## C++ Coding
- Except for anonymous namespaces, do not define new top level namespaces -- everything should be directly within the desktop namespace or a namespace under it.

## Testing
- `tools/run.py test x86_64 --headless` is how to validate a change: it builds the test build, boots it with no window, prints the debug console, and exits non-zero if a suite fails or the kernel panics. `aarch64` for the other architecture.
- Without `--headless` the same command opens a window and never exits, so only a person can run it.
- `tools/run.py production x86_64` builds and boots the product instead: no DBG, and the shell rather than the test suite.
- Test builds live in `build-<arch>`, production builds in `build-<arch>-production`. Inside either, `ninja run` boots the boot disk and the two volumes, and a plain ninja rebuilds all three.
- Only `logError`/`logInfo` and the kernel's own output reach the captured console. `debugf` goes to the logger, which boots at `info` and drops it.