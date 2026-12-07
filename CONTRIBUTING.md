# Contributing

DesktopOS is a personal project. Pull requests are welcome, but I am not actively looking for
contributors, and I review them as time allows. Nothing is promised about when, or whether, a
change is merged: the system's direction is my own, and it changes quickly.

## Before you start

For anything beyond a small fix, open an issue first and describe what you want to do. The
design moves fast and nothing is kept compatible, so an idea is easier to settle before the code
than after it, and the part you want to change may be about to be replaced.

## Making a change

[AGENTS.md](AGENTS.md) holds the conventions for working in the tree, for people and coding agents
alike: documentation, commits, submodules, testing and C++ style. In short:

- Run `tools/setup-hooks.sh` once, so each commit is formatted and each push is checked for
  private keys and access tokens.
- Keep each change to one purpose, and explain in its commit message what it does and why.
- Update the Markdown beside the code you change, so it still describes what the code does.
- Run the test suite on both architectures, and say in the pull request that you did:

  ```bash
  tools/run.py test x86_64 --headless
  ```

  ```bash
  tools/run.py test aarch64 --headless
  ```

- Say what you could not test, such as a driver for hardware QEMU does not emulate.

Changes written with AI coding tools are welcome; much of the system was. You are responsible for
what you submit all the same: read it, understand it and test it.

## Reporting a bug

Say which release you ran and its seal, which the About page in Settings shows (`uname -r` gives
the release too), or for a build of your own, the commit and the mode (`test` or `production`).
Say whether it ran in UTM, in QEMU or on what hardware, and what you did. Attach the console log
if there is one: a release's `run.sh` prints it in the terminal, and a headless run of a build
writes it to `out/<arch>/<mode>/run.log`.

DesktopOS makes no security guarantees (see [security.md](security.md)), so a security problem can
be reported as an ordinary issue.

## License

By contributing, you agree that your contribution is released under the project's
[MIT License](LICENSE), and you confirm you have the right to release it that way. Code from
another project keeps its own license and notices; bring it in as a submodule under `external/`
where you can, and see [licenses.md](licenses.md) for what the system image must carry.
