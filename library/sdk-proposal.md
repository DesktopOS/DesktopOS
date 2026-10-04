# Proposal: building third-party software outside the tree

Status: mostly implemented. Application bundles, which ports are installed as, are
described in [loader.md](loader.md#application-bundles), the SDK that builds them in
[sdk.md](sdk.md), and the ports repository that consumes it in [sdk.md](sdk.md#ports).
Ending sessions on media removal, below, is proposed and not implemented.

Software that is not part of the OS, starting with Doom, is built outside this
repository against the SDK and installed as a bundle on the user volume. Third-party
ports live in a separate repository. Everything in this repository, including `ports/`,
remains part of the OS.

There is no compatibility promise in either direction. The SDK is whatever the OS build
it came from exports; a change to the OS that breaks a port is fixed in the port.

## Bundles

A bundle is the unit that is installed, moved and deleted, and the natural home for a
manifest once application identity and sandboxing are designed. Until then, naming the
program after its directory stands in for one. Bundles are relocatable, so the same
directory runs as `/User/Apps/Doom/Doom` or `/Volumes/<stick>/Doom/Doom`.

zsh searches `PATH` itself and skips directories, so bundles are launched from zsh by
absolute path. A per-bundle `PATH` entry or a generated view of main executables can
follow if that proves inconvenient.

### Limitations to keep in mind

- **Replacing files under a running program.** Overwriting or deleting a bundle's
  program or library while a process maps it changes or removes that process's pages
  (see [loader.md](loader.md#application-bundles)). Until desktopfs supports open-file
  lifetime, updating a bundle means quitting what runs from it first. This is the gap
  to close before any installer or updater exists.
- **Removing the medium.** Removal detaches pager-backed mappings, so a program run
  from a stick faults when the stick goes. The Loader should end sessions whose images
  came from a withdrawn volume, so that the failure is a clean exit rather than an
  arbitrary fault. Which component notices the withdrawal is left to the
  implementation.
- **Identity.** An application outside `/Desktop/Apps` is identified by its path.
  `/User/Apps/Doom/Doom` is stable, but a mount point name under `/Volumes` depends on
  discovery order, so the same bundle on a stick can arrive with a different identity,
  and workspace placement memory with it. Manifests, application identity and
  sandboxing are deliberately deferred.

### Duplicate libraries

Bundling trades sharing for isolation. Two later optimizations could recover some of it,
and neither is needed yet:

- **On disk**, desktopfs could share identical blocks between files. That saves space
  only: the page cache belongs to an inode, so two identical files still occupy memory
  twice.
- **In memory**, the Loader could map one copy for every bundle carrying an identical
  library. That needs a trusted content identity. The ELF build ID is cheap but
  unauthenticated: one bundle could ship a library carrying another's build ID, load
  first, and have the other run its code, which matters once bundles are sandboxed. A
  per-file digest computed by the filesystem when the file is written would be safe;
  desktopfs computes SHA-256 only for whole-volume seals today.

What is duplicated is little: read-only pages of position-independent libraries are the
shareable part, and relocated data is private to each process either way. Measure
before building either.

## Remaining work

**Ending sessions on media removal**, described under the limitations above.

Open-file lifetime in desktopfs, deduplication, application manifests and identity are
outside this proposal.
