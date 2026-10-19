# Opening programs

The Open service opens programs as themselves, for the desktop and for any program that declares
`open`. It is the broker [security.md](../security.md#opening) describes: what it starts has what
its own declaration gives it, not the authority of whoever asked, and is given a typed intent rather
than an argument vector. [open.capnp](open/open.capnp) is its interface, and
[open.cpp](open/open.cpp) the service.

The service identifies its caller by the connection the Loader made (`Provider.connect`'s session,
application and scopes), never by anything in a message. It holds `loader:open`, which only it
declares, and starts every program through an [opened launch](../library/loader.md#opened-programs).

## Opening an application

`Open.application` opens an installed application: `path` is an entry's path in the
[application catalog](../user-include/applications/catalog.h), the program under `/Desktop/Apps` or
a bundle's, and `entry` names one of that program's [launch entries](../apps/shell/launcher.md#application-entries),
whose arguments it starts with, or is empty for none. A path the catalog does not list, or an entry
the program does not have, is `kNotFound`, so a caller can start only what is installed, with only
the arguments its own manifest gives it. A program that opens no windows runs in a Terminal of its
own, unless it is given an intent, which a Terminal could not pass on.

`Open.command` runs a command line as a person typing it would: the first argument names the
program, as a bare name or an absolute path, and the rest are passed without expansion. Arguments
are a way to drive a program, so only a caller given `open:command` may: the Shell, for the
launcher's Run row, and the test suite. A bundle cannot declare a scope of `open`. Both answer with
the program's process, which can wait for it and read its exit code.

## Intents

An intent is what an opened program is given to act on: a URL, files, and the kind of document
they are, each optional. The Open service gives one to the program as a startup handle,
`base::kIntentStartupHandle`, a channel holding one message, and the program takes it with
`open::takeIntent` ([intent.h](../user-include/open/intent.h)); `libopen.so` holds both, and the
interface's code. One carries at most `Intent::kMaximumUrl` bytes of URL and
`Intent::kMaximumFiles` files.

An intent's files are added to what the opened program sees, so a caller can give a program only
files it sees itself: the Loader checks each against the caller's view, and refuses the launch with
`kAccessDenied` otherwise.

The Settings application takes `settings:<domain>` and shows that domain, which is how the
launcher's Settings menu opens it.

`useOpening` in [opening.cpp](../apps/testsuite/opening.cpp) runs AccessProbe as a command line and
installs it as a bundle with launch entries, to check what opened programs see, intents, and the
refusals.

## Limitations

- **Nothing opens files yet.** There are no file associations, so nothing chooses a program for a
  file, and the Files application cannot open one.
- **Identity is a path.** A bundle is identified by where it is, and its data directory by its
  program's name, so two bundles with one name share a data directory. Identity by signing key is
  phase 4 of [security.md](../security.md#phases).
