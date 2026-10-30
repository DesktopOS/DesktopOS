# Policy

The Policy service keeps what a person has approved each application to do and the files they chose
for it, and asks them on the [trusted path](windows.md#the-trusted-path): the policy service of
[security.md](../security.md#policy-and-the-trusted-path). [policy.capnp](policy/policy.capnp) is
its interface, and [policy.cpp](policy/policy.cpp) the service. It identifies a caller by the
connection the Loader made, and its scopes decide what the caller may ask: `policy:open`, which only
the [Open service](open.md) declares, lets it ask what an application may have and keep, give again
and forget the files a person chose for one in a file dialog, as
[saved grants](open.md#saved-grants) describes; `policy:keys`, which only the
[key agent](keys.md) declares, lets it ask whether a confined program may use one of the person's
keys ([Keys](#keys)); `policy:manage`, which only Settings declares, lets it list and take back what
is kept, for [the Privacy page](#the-privacy-page). No bundle can reach it, so it is not attack
surface for one.

## The review sheet

An installed application, a bundle directly in `/User/Apps` (see
[installed bundles](../library/loader.md#installed-bundles)), has what its manifest declares only as
far as a person approved it. The first time the Open service opens one, by `Open.application` or by
a command line that names it, it asks `Policy.review` with the bundle's program path, and the
service shows the application's review sheet in the compositor's trusted window
([sheet.cpp](policy/sheet.cpp)):

- **What it asks.** Every `uses` entry but the baseline's, `jit`, and each folder of `files`, each a
  check box saying in a person's words what it allows, such as "Reach the internet", with the reason
  the manifest gives under it (`application.reasons`, see
  [declared use](../library/loader.md#declared-use)). A bundle with no manifest has its launcher's
  authority, which for an opened program is everything, so its sheet asks for exactly that, and
  declining it leaves the application unopened (`kAccessDenied`). `devices:gpu` carries a caution:
  see [GPU](../security.md#gpu).
- **Who it says is asking.** The bundle's name and its program's path, never a name its manifest
  gives itself.
- **Answering.** Everything starts checked. Open keeps the answers and opens it with what was left
  checked; Don't Open, Escape or the window closing records nothing and fails the opening with
  `kCanceled`. There is no default button, so Enter does not answer it; the compositor already
  keeps keys and clicks aimed elsewhere from reaching it.
- **Asking again.** A later opening asks nothing, until the manifest declares something not yet
  answered, such as a new service or a folder now written that was only read: then the sheet asks
  for only that, and keeps the earlier answers.

One sheet is shown at a time; reviews queue behind it. The system's own programs have what their
manifests in the sealed image declare, and show no sheet, and a bundle anywhere but `/User/Apps`
runs as a full-access terminal would run it, with nothing kept for it to approve.

## What an opening carries

`Policy.review` answers with an approval, the `uses` entries, `jit` and folders approved, which the
Open service passes as `Loader.launch`'s `approval`. The Loader narrows the declaration to it before
anything else (`approved` in [manifest.h](loader/manifest.h)), so the program's permissions, its
[opened view](../library/loader.md#opened-programs) and what it may launch all follow from what was
approved. A program that opens no windows runs in a Terminal, which the Loader starts under what was
approved rather than full access, so the Terminal's [profile launch](../library/loader.md#profile-launches)
of the program is bounded by it. A command-line name is resolved as the Loader resolves it, to `/User/Apps/<name>/<name>`
before a system program of that name, and the opening then starts the path reviewed.

## Where answers are kept

In `/User/State/Policy/Approvals.json`, which no file view lets be written (see
[file views](files.md#file-views)): each application's program path with the items approved and
declined. [approvals.h](policy/approvals.h) holds the rules, which the `policy approvals` host test
checks. The service reads the file for each review, so a change written by another program with the
whole namespace is followed; the test suite answers sheets this way in `useOpening`
([opening.cpp](../apps/testsuite/opening.cpp)), which checks that what was declined is refused
whether a bundle is opened by entry, bare name or path. The sheet itself needs a person, so it is
checked by hand.

## Keys

The key agent asks `Policy.useKey` before a confined program, one in a sandbox with a private `/tmp`
or an opened application, signs with one of the person's keys or is given one of their passwords,
and before anything signs with a key added to be confirmed at each use (`ssh-add -c`). It names the sandbox and the program as the
Loader named them to it, and the key by an identifier that survives a rename (`ssh:` and an SSH key's
fingerprint, or `password:` and the login's URL) and by its name.

- **The first time** a sandbox uses a key, the service shows the key sheet in the trusted window
  ([keysheet.cpp](policy/keysheet.cpp)): who asks, an opened application by its name or a sandbox
  by its profile's, which key, and which program asked, with Don't Allow and Allow and no default
  button. For a password it says that the program is given the password and can send it anywhere it
  reaches, and its button is Give. The answer is kept for that sandbox and key, and later uses are answered at once.
- **Every use** of a key to be confirmed shows the sheet, with Allow Once, and keeps nothing; a kept
  Don't Allow still refuses it without asking.
- **Escape** and the sheet closing refuse the one use and keep nothing, so the next use asks again.
  When no sheet can be shown, such as with no display, the use is refused.

Only one sheet of either kind is shown at a time; a use waiting behind another is answered by what
that one kept, if it was the same. The answers are in `/User/State/Policy/Keys.json`, beside the
approvals, which no file view lets be written, and are read for every use, so the test suite answers
the sheet by writing them, as `useKeyAgent` does ([testsuite.cpp](../apps/testsuite/testsuite.cpp)).
[keyanswers.h](policy/keyanswers.h) holds the rules, which the `policy key answers` host test
checks. The sheet itself needs a person; it was checked by hand on aarch64 on 2026-10-30, with
`tools/drive.py` on a production build: a sandbox's first use showed it, Allow let the signature go
ahead, a second use asked nothing, and the Privacy page listed the answer.

## The Privacy page

The Settings window's [Privacy page](../apps/settings/README.md#privacy) shows what `Policy.list`
answers: each application the service keeps anything for, by name, with what it was approved and
declined, each in the review sheet's words, and the files given to it; and each answer about a key,
by the sandbox or application it was given for. Four calls change it, and each only takes away, so
none needs the trusted path:

- `revoke` declines an item that was approved. A sheet does not ask about it again; Ask Again does.
- `forgetFile` forgets a file given, so its token gives nothing again.
- `forgetAnswers` forgets every answer an application was given, so its review sheet asks again the
  next time it is opened.
- `forgetKey` forgets the answer about one key for one sandbox, so its next use asks again.

What is taken away applies from the application's next start, since a running program keeps the
permissions and view it started with. The test suite checks the calls in `useOpening`.

## Limitations

- **Full access can still write the answers.** The files are protected from file views, not from a
  program that sees the whole namespace, such as one run from a full-access terminal, which already
  has more than any approval gives.
- **Sandboxes are named by their private `/tmp`.** An opened application's is `app-` and its name,
  and the key sheet calls a sandbox by that name an application, so a profile named that way would
  be shown as one.
- **Programs started in a Terminal.** An opened program that opens no windows runs in a Terminal,
  which starts it as a command line, so the approval bounds what it uses and whether it compiles
  code, but it sees what the Terminal's profile sees rather than its opened view.
