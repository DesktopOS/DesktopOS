# Policy

The Policy service keeps what a person has approved each application to do, the files it was given
and the folders chosen for it, and asks them on the [trusted path](windows.md#the-trusted-path): the policy service of
[security.md](../security.md#policy-and-the-trusted-path). [policy.capnp](policy/policy.capnp) is
its interface, and [policy.cpp](policy/policy.cpp) the service. It identifies a caller by the
connection the Loader made, and its scopes decide what the caller may ask: `policy:open`, which only
the [Open service](open.md) declares, lets it ask what an application may have, keep, read and
forget its [recent documents](#recent-documents), keep and read the folders chosen for one
([chosen folders](#chosen-folders)), keep, read and forget the entries it keeps for itself
([kept entries](#kept-entries)), read what one had open in a [window](#windows), and ask whether an
application may change a file on a boot
partition ([boot files](#boot-files)); `policy:windows`, which only the compositor declares, lets it
keep and forget that; `policy:keys`, which only the
[key agent](keys.md) declares, lets it ask whether a confined program may use one of the person's
keys ([Keys](#keys)); `policy:bluetooth`, which only the bluetooth service declares, lets it show a
pairing's passkey ([Bluetooth pairing](#bluetooth-pairing)); `policy:vms`, which only the
[VmManager](vms.md) declares, lets it ask whether Linux may use a folder and the network,
read what it may ([Linux](#linux)), and ask what a [Linux tool](vms.md#linux-tools) may have; `policy:manage`, which only Settings declares, lets it list and
take back what is kept, for [the Privacy page](#the-privacy-page), and say who may log in from
another computer ([Remote Login](#remote-login)); `policy:propose`, which programs
with [full access](../library/loader.md#declared-use) and the `Inspect` and `Diagnose` [sandbox
profiles](../library/loader.md#sandbox-profiles) have, lets it ask the person to change settings
([proposed settings](#proposed-settings)); and `policy:ssh`, which only the [SSH server](ssh.md) declares, lets
it ask whether a key may log in and say who has. No bundle can reach it, so it is not attack surface for
one.

## The review sheet

An installed application, a bundle directly in `/User/Apps` (see
[installed bundles](../library/loader.md#installed-bundles)), has some of what its manifest declares
only as far as a person approved it: the internet, the local network, carrying traffic as a VPN
does, Wi-Fi, input devices and its folders. The rest, such as its windows, its sound, the GPU, file dialogs and `jit`, it has as declared, and
the key sheet asks about each key at its first use; [what a bundle may use](../library/loader.md#what-a-bundle-may-use)
says which is which and why. The first time the Open service opens one that declares anything a
person is asked about, by `Open.application`, by `Open.tunnel` or by a command line that names it,
it asks `Policy.review` with the bundle's program path, and the service shows the application's review
sheet in the compositor's trusted window ([sheet.cpp](policy/sheet.cpp)):

- **Who it says is asking.** "Open Doom?", by the bundle's name, with its program's path under it,
  never a name its manifest gives itself.
- **What it asks.** "It asks to:", then each `uses` entry asked about, each folder of `files`, and for
  a [Linux tool](vms.md#linux-tools) with a `desktop` profile, the host's commands it runs under it, each a check box saying in a person's words what it lets the application do, such as "Connect to
  the internet". Under it the sheet says what else there is to know, such as that what can reach the
  internet can send what it reads; then, attributed to the application ("Doom says: ..."),
  the reason its manifest gives (`application.reasons`, see
  [declared use](../library/loader.md#declared-use)). Below them it says that what is unchecked the
  application does without, and that the Privacy page takes back what is allowed.
- **No manifest, no sheet.** A bundle without one is not
  [installed](../library/loader.md#installed-bundles), so the Open service never asks for its
  review, and the service refuses one asked for with `kNotFound`.
- **Answering.** Everything starts checked. Open keeps the answers and opens it with what was left
  checked; Don't Open, Escape or the window closing records nothing and fails the opening with
  `kCanceled`. There is no default button, so Enter does not answer it; the compositor already
  keeps keys and clicks aimed elsewhere from reaching it, and no program can answer it through
  [automation](../library/automation/README.md#the-trusted-path).
- **Asking again.** A later opening asks nothing, until the manifest declares something asked about
  and not yet answered, such as the local network or a folder now written that was only read: then
  the sheet says the application has changed and asks for only that, and keeps the earlier answers.

One sheet is shown at a time; reviews queue behind it. The system's own programs have what their
manifests in the sealed image declare, and show no sheet, and a bundle anywhere but `/User/Apps`
runs as a full-access terminal would run it, with nothing kept for it to approve.

## What an opening carries

`Policy.review` answers with an approval, the `uses` entries and folders approved, which the Open
service passes as `Loader.launch`'s `approval`. The Loader narrows what the declaration asks about
to it before anything else, and leaves the rest (`approved` in [manifest.h](loader/manifest.h)), so
the program's permissions, its [opened view](../library/loader.md#opened-programs) and what it may
launch all follow from what was approved. When the program opens a service it was not allowed, the
Loader's warning says it was not allowed on its review sheet. A program that opens no windows runs
in a Terminal, which the Loader starts under what was approved rather than full access, so the
Terminal's [profile launch](../library/loader.md#profile-launches) of the program is bounded by it.
A command-line name is resolved as the Loader resolves it, to `/User/Apps/<name>/<name>` before a
system program of that name, and the opening then starts the path reviewed.

## Where answers are kept

In `/User/State/Policy/Approvals.json`, which no program but the service writes, whatever its
view, a full-access terminal's included, since only the service and the test suite declare
`vfs:policy` (see [file views](files.md#file-views)): each application's program path with the items approved and
declined. Reading it leaves out an answer about anything no longer asked about.
[approvals.h](policy/approvals.h) holds the rules, which the `policy approvals` host test checks.
The service reads the file for each review, so a change written by another program with the whole
namespace is followed; the test suite answers sheets this way in `useOpening`
([opening.cpp](../apps/testsuite/opening.cpp)), which checks that what was declined is refused
whether a bundle is opened by entry, bare name or path, and that what is not asked about is given
whatever was declined. The sheet itself needs a person, so it is checked by hand.

## Changed applications

Nothing signs a bundle in `/User/Apps` yet, and a program with the whole namespace, such as one run
from a full-access terminal, may write there, so a bundle's name does not say that its program is
the one a person opened before. Yet what is kept for the name goes to whatever opens under it: its
answers, data directory, recent documents, chosen folders and the secrets the
[key agent](keys.md) keeps for it. So the service stamps a bundle each time the Open service has it
review one, and asks before opening one changed since it was last opened:

- **The stamp** ([stamp.h](policy/stamp.h)) is a SHA-256 over every name in the bundle, taken in
  order and directories walked into: its path within the bundle, kind and mode, a file's inode,
  length and version, and a link's text. A file's version is `File.version`
  ([file versions](storage.md#file-versions)), which desktopfs changes with the file's bytes and
  no program can set, so a file written over with its time set back, its length the same, stamps
  differently. Where a file system keeps no version, the modification time stands in.
- **Comparing.** `review` stamps the bundle before deciding anything and compares the stamp with the
  one kept beside its answers in `Approvals.json`. A bundle without one kept, one never opened or
  whose answers were written without it or forgotten, is stamped without asking. One that cannot
  be stamped, as when a walk of it fails, is asked about as a changed one is.
- **The sheet.** A bundle that stamps differently shows the review sheet saying that it has changed
  since it was last opened and that nothing says who changed it: open it only if the person
  installed the change, or trusts the program that did, since it is given everything kept for the
  name. It asks, too, about what its manifest now declares that was not answered. Open keeps the
  answers and the new stamp; Don't Open keeps nothing, so the next opening asks again. The bundle is
  stamped again once the sheet is answered, and one changed while the sheet was shown is asked about
  again, as that is not what the person agreed to open.

Stamping costs an open and a `File.version` call for each file in the bundle, a list for each
directory, and a commit for a file changed since the last one. It runs on the service's thread, so
other calls wait for it. The Privacy page does not list a stamp, which is kept of the bundle rather
than for the application; forgetting an application's answers forgets it. `useOpening` checks that
an opening stamps a bundle, that opening it again unchanged keeps the stamp, and that a file written
over with its time set back stamps differently; `useFileVersions` checks the versions themselves.
The sheet needs a person, so it is checked by hand.

## Recent documents

Each file or folder given to an application by a file dialog, a drop or an opening
([recent documents](open.md#recent-documents)) is put on its list by `keepRecent`, for an
application only: one already there goes to the top, writable if either giving said so, and an
application keeps at most `Recents::kPerApplication` (32), past which the one given longest ago
goes. `recent` answers an application's list, most recent first. Both it and `list` forget a
document of the user volume that is no longer there. The service does not look for one anywhere
else, as it answers the programs other volumes' files can come from:
[Linux's files](vms.md#linux-files-on-the-host) start Linux, which waits for this service. The list
is in `/User/State/Policy/Recent.json`, which only the service writes, and is read for every use, so
the test suite gives a document by writing it. [recents.h](policy/recents.h) holds the rules, which
the `policy recent documents` host test checks.

## Chosen folders

A folder a person chose for an application in a Choose Folder dialog
([chosen folders](open.md#chosen-folders)) is kept by `keepFolder`, with whether it may be changed,
for an application only, as files are; the same folder chosen again is kept once, writable if
either choice said so, and an application keeps at most `Folders::kPerApplication` (64). The Open
service reads an application's with `folders` each time it opens it. They are in
`/User/State/Policy/Folders.json`, which only the service writes, and are read for every
use, so the test suite chooses one by writing it. One chosen for Linux is kept among
[its answers](#linux) instead. [folders.h](policy/folders.h) holds the rules, which the
`policy folders` host test checks.

## Kept entries

The launch entries an application keeps for itself ([kept entries](open.md#kept-entries)) are kept
by `keepEntry`, as the Open service asks, for an application only, in
`/User/State/Policy/Entries.json`, which only the service writes. Each is checked as a manifest's
launch entry is, with an id, and what it opens as a manifest's `opens` is, without `related`
(`loader::checkKeptEntry` in [manifest.h](loader/manifest.h)); one of
the same id replaces the application's, and an application keeps at most
`Entries::kPerApplication` (64). An entry's icon set is checked with the reader that draws it and
kept in `/User/State/Policy/Entries`, named by the first 16 bytes of its SHA-256, so entries with
the same picture share a set and no application can choose a name that replaces another's icon; a
set no entry names is removed. `entries` answers an application's, and `forgetEntry` forgets one,
for the Open service. The [application catalog](../apps/shell/launcher.md#application-catalog)
reads the file and the sets themselves, and follows the file. [entries.h](policy/entries.h) holds
the rules, which the `policy entries` host test checks.

## Windows

How an application comes back to each of its windows after a restart
([restore records](restore.md#restore-records)) is kept by `keepWindow`, as the compositor passes it on,
under the application and the window's id, in `/User/State/Policy/Windows.json`, which only the
service writes. An application keeps at most `Restores::kPerApplication` (64), past which the one
kept longest ago goes. `forgetWindow` forgets one, as its window closes, and `retainWindows` all but
those named, as the compositor starts. `window` answers one, for the Open service.
[restores.h](policy/restores.h) holds the rules, which the `policy restores` host test checks.

## Keys

The key agent asks `Policy.useKey` before a confined program, one in a sandbox with a private `/tmp`
or an opened application, signs with one of the person's keys or is given one of their passwords,
and before anything signs with a key added to be confirmed at each use (`ssh-add -c`). It names the sandbox and the program as the
Loader named them to it, and the key by an identifier that survives a rename (`ssh:` and an SSH key's
fingerprint, or `password:` and the login's URL) and by its name.

- **The first time** a sandbox uses a key, the service shows the key sheet in the trusted window
  ([keysheet.cpp](policy/keysheet.cpp)): who asks, an opened application by its name or a sandbox
  by its profile's, which key, that the program never sees the key but can use it until it is taken
  back on the Privacy page, and which program asked, with Don't Allow and Allow and no default
  button. An opened application's review sheet does not ask about keys first. For a password it says that the program is given the password and can send it anywhere it
  reaches, and its button is Give. The answer is kept for that sandbox and key, and later uses are answered at once.
- **Every use** of a key to be confirmed shows the sheet, with Allow Once, and keeps nothing; a kept
  Don't Allow still refuses it without asking.
- **Escape** and the sheet closing refuse the one use and keep nothing, so the next use asks again.
  When no sheet can be shown, such as with no display, the use is refused.

Only one sheet of any kind is shown at a time; a use waiting behind another is answered by what
that one kept, if it was the same. The answers are in `/User/State/Policy/Keys.json`, beside the
approvals, which only the service writes, and are read for every use, so the test suite answers
the sheet by writing them, as `useKeyAgent` does ([testsuite.cpp](../apps/testsuite/testsuite.cpp)).
[keyanswers.h](policy/keyanswers.h) holds the rules, which the `policy key answers` host test
checks. The sheet itself needs a person; it was checked by hand on aarch64 on 2026-10-30, with
`tools/drive.py` on a production build: a sandbox's first use showed it, Allow let the signature go
ahead, a second use asked nothing, and the Privacy page listed the answer.

## Remote sessions

A program in a [remote session](../library/loader.md#remote-sessions) is shown no sheet, since its
person is not at the computer. The Policy service answers from what is kept, and where that does not
answer it fails with `kRemote` and keeps nothing: for a review, a key's use, a folder or the network
for Linux, and proposed settings. The Open service, the key agent and VmManager say whether the
program they ask for is in one, as the Loader told them. Setting a password and encrypting the user
volume ([lock.md](lock.md#its-calls)) and pairing a Bluetooth device
([bluetooth.md](../drivers/bluetooth.md#pairing)) are refused the same way. A command says "Answer
this at the computer."

## Boot files

The Open service asks `Policy.bootFile` once a person chooses, in an application's save dialog, a
file on a [boot partition](files.md#boot-partitions), which decides what the machine starts. The
boot file sheet ([allowsheet.cpp](policy/allowsheet.cpp)) names the application, the file and the
volume, says that what is there runs before any of the system's protections, so a change can stop
the computer starting or take it over, and that the application can change the file until it quits,
with Don't Allow and Allow and no default button. Escape and the sheet closing are Don't Allow.
Nothing is kept: the next choosing asks again, and the file goes on no
[recent documents](#recent-documents). When no sheet can be shown, `bootFile` fails with `kNoCall`
and the Open service gives nothing. It waits its turn behind any other sheet.

This is the trusted path standing where an elevation prompt stands on other systems; see
[boot partitions](../security.md#boot-partitions). The suite cannot answer it, since nothing
synthesizes input, so `useBootFileGrants` checks what the service gives once it is answered.

## Linux

VmManager asks `Policy.shareFolder` before a command runs in a folder its guest does not see
([shared folders](vms.md#shared-folders)), and, while the guest does not run, whether it may reach
the internet and the local network ([the network](vms.md#the-network)). It asks the same before
a connection to Docker starts Linux, and for each folder a Docker container or volume binds
([Docker](vms.md#docker)). A folder an approved
one holds is shared, and one declined is not, without asking. Otherwise the folder sheet
([allowsheet.cpp](policy/allowsheet.cpp)) asks whether Linux may use the folder, by its name and
path, and says that programs in Linux can read and change everything in it. Beneath, it asks about
the network where nothing kept answers it, a check box each for the internet and the local network,
both checked. With the folder answered and the network not, the network sheet asks about it alone.
Each has Don't Allow and Allow and no default button.

For an [isolated guest](vms.md#isolated-guests), the sheets name the guest. Where it was given
hosts, they ask about each [host](network.md#hosts) that nothing kept answers, a check box each, in
place of the internet and the local network, and a guest asked about a host before is not asked
about those.

A [Linux tool](vms.md#linux-tools) has its network and its declared folders from its review sheet,
which VmManager asks for before each command. The folder sheet, naming the bundle, asks about the
folder a command runs in alone.

VmManager asks `Policy.useControllers` the first time a guest has a window open while a [game
controller](vms.md#game-controllers) is connected. The controllers sheet asks whether the guest may
use game controllers, and says that its programs can read what is pressed on them and change their
settings. Don't Allow declines the use. Escape and the sheet closing keep nothing, and the guest is
asked about again once it has next started.

VmManager asks `Policy.useDesktop` each time a program of one of the guest's applications runs one of [the
host's commands](vms.md#desktop-commands-of-applications). Where nothing kept answers it, the desktop sheet
asks whether the guest may see the person's settings and what the computer is doing, and says that it can
ask them to change settings. Escape and the sheet closing refuse that command alone.

The answers are kept as answers to the Linux component, named `/User/Apps/Linux/Linux` as an
installed bundle's program would be, to the isolated guest, `/User/Apps/Linux/Isolated/NAME`, or to
the tool's program, in [where answers are kept](#where-answers-are-kept): a folder item to change,
the uses `network:internet` and `network:local`, and the uses `devices:hid:controllers` and
`vms:inspect`, which no manifest can declare. Allow approves the folder and
each use checked, and declines each unchecked. Don't Allow declines the folder and keeps nothing of
the network, which the next sheet asks about again; on the network sheet it declines both. Escape and
the sheet closing keep nothing, so the next command asks again. When no sheet can be shown,
`shareFolder` fails with `kNoCall` and nothing is shared. It waits its turn behind any other sheet.
`guestAccess` gives what is approved, which VmManager gives a guest as it starts, and `forgetGuest`
forgets an isolated guest's answers as it is deleted.

The Privacy page lists Linux, and each isolated guest by its name, with its answers. Revoking one
takes it away from the guest's next start, and Ask Again forgets every answer, so the next command
asks again. A folder chosen for Linux there, or for a Linux tool
([chosen folders](open.md#chosen-folders)), is kept by `keepFolder` as an approved folder item
(`Approvals::approveFolder`), to read or to change, in place of an earlier answer about that folder;
one already approved to change stays so. A command run in a folder Linux may only read does not ask
to change it. The suite cannot answer the sheet or choose a folder, so `linux` writes the answers
and checks what VmManager does with them.

## Proposed settings

`Settings propose <key>=<value> ...` asks the person to change settings, for a program that may not
write them, such as a [desktop command](vms.md#desktop-commands-in-linux) of a coding agent in Linux. It
calls `Policy.propose` and waits, and exits with 0 once they are changed, 1 if the person declined, and 2
if nothing was asked or they could not be written, with the reason. The settings sheet
([allowsheet.cpp](policy/allowsheet.cpp)) says who is asking and what each setting is and would become,
with Don't Allow and Change and no default button:

> **claude wants to change 2 settings**
>
> Mouse > Pointer speed: 1x to 0.7x
>
> Mouse > Natural scrolling: off to on

- **What may be proposed** is what a schema opts in with
  [`x-proposable`](../library/settings.md#proposable-settings), in one of the system's domains, at most 10
  at once. Settings that give access or name a program or a file are never opted in. Each has to be a single value, of a setting
  or of a map's entry that is there already: a new entry's name would be the program's words on the
  sheet. Text is at most 80 bytes with nothing in it that hides or reorders the rest. One that breaks
  these rules, or a value the schema refuses, refuses the whole proposal, and nothing is asked. A
  setting that has the value already is left out, and with none left the answer is that they are changed
  ([proposals.cpp](policy/proposals.cpp)).
- **What the sheet says** is the system's: the titles, choices and units are the schemas', and who is
  asking is the Linux guest the program acts for, as [the Loader](../library/loader.md#linux) says, or its
  sandbox. The program gives no reason and no name.
- **When it shows.** The sheet waits until the person is at the window the program runs in, which
  [says so](status.md#what-the-desktop-asks) meanwhile, "Change 2 settings?", and then for any other sheet. It
  shows at once for a program that has no window.
- **Once each.** While one of an asker's proposals waits, another is `kBusy`. The program ending
  withdraws its proposal, and closes the sheet.
- **Change** writes them all, each domain's file at once, over what the files then hold. The service writes them; the program's own
  file view still has `/User/Settings` read only. Nothing is kept: the next proposal asks again.

The settings and the answer are logged. `policy proposed settings` tests which settings may be proposed, and what is
said and written, on the build machine.

## Bluetooth pairing

The bluetooth service asks `Policy.pairDevice` when a pairing the person asked for, from the bar or
`bt pair`, waits for them ([drivers/bluetooth.md](../drivers/bluetooth.md#pairing)). The pairing
sheet ([pairingsheet.cpp](policy/pairingsheet.cpp)) shows the device by the name it advertises and
a six-digit passkey in two groups of three:

- **To type on the device**, as a keyboard pairs: the passkey, "then press Return", and Cancel. It
  stays until the bluetooth service calls `endPairing` on the same connection, once the device took
  the passkey or the pairing failed, and `pairDevice` then answers true. Cancel answers false, and
  the service ends the pairing.
- **To compare** with the number the device shows: Cancel and Pair, with no default button, as on
  the other sheets, so Return typed on the keyboard being paired answers nothing.

Escape and the window closing are Cancel. Nothing is kept. The sheet waits its turn behind a review
or key sheet, and one ended before its turn is never shown. When none can be shown, `pairDevice`
fails with `kNoCall` and the service refuses the pairing. The passkey is in no other window and no
log, and the call is marked secret, so message tracing leaves it out; a program that could read it
could relay it to a device of its own within range, and one that could answer a comparison could
accept an impostor. The suite's `useBluetooth` pairs through it, reading the passkey from the
driver as the service does.

## Remote Login

Whether other computers may log in to this one with SSH, from where, and the keys that may, are kept
here rather than in the settings, which a program with full access can write. The Settings window's
[Remote Login page](../apps/settings/README.md#remote-login) shows and changes them.
`Policy.remoteLogin` answers what is kept, and answers again as it changes.

What lets in more than before is agreed to on a sheet ([allowsheet.cpp](policy/allowsheet.cpp)),
and what lets in less asks nothing:

| Call | Asks | Does not ask |
|---|---|---|
| `enableRemoteLogin` | turning it on | turning it off |
| `limitRemoteLogin` | allowing the local network while it is on | allowing VPNs only |
| `keepRemoteKey` | a key that could not log in, `run` where it was not allowed, and another profile | a new name, taking `run` away, and any profile in place of `Full access` |
| `addRemoteComputer` | the key another computer offers | |
| `removeRemoteKey` | | removing a key |

A sheet about a key gives its name, type and fingerprint and says what it will be allowed. Don't
Allow, Escape and the sheet closing change nothing and fail the call with `kCanceled`.

- **Keys** are Ed25519, ECDSA, RSA of 2048 bits or more, and the two kinds security keys make
  ([publickey.h](ssh/publickey.h)). Each has a name, the [sandbox
  profile](../library/loader.md#sandbox-profiles) what it runs is under, whether it may
  start programs as themselves, when it was added, and when and from where it last logged in. A line
  of an `authorized_keys` file with options is refused, since what a key may do is kept here.
- **A key the [key agent](keys.md) holds** cannot be added, and cannot log in if the agent is given
  it later: every program here that may use the agent could log in with it and have all the key is
  allowed. `keepRemoteKey` and `admitRemoteKey` ask the agent, and refuse when it does not answer.
- **`admitRemoteKey`** is the [SSH server's](ssh.md) question about a key a client offers. The key is
  compared as bytes with those kept, so nothing reads what a stranger sent except while
  [a computer is being added](#adding-a-computer).
- **The server** starts with the machine and ends at once while Remote Login is off. The service
  opens `ssh` when it is turned on, which starts the server again.

The record is `/User/State/Policy/RemoteLogin.json`, read for each use as the approvals are, so the
test suite writes it in place of the sheets, as `useRemoteLogin` does
([remote.cpp](../apps/testsuite/remote.cpp)). [remotelogin.h](policy/remotelogin.h) holds the rules,
which the `policy remote login` host test checks.

### Adding a computer

**Add a Computer** on the Remote Login page adds a key without copying it. `addRemoteComputer` waits
two minutes for a client to offer a key that is not kept, and the person runs `ssh` on the other
computer meanwhile:

1. `admitRemoteKey` answers `adding` for the key, if it is of a kind above, and the SSH server has
   the client prove that it holds it.
2. The server calls `offerRemoteKey`, and a sheet shows the key's fingerprint, the address it came
   from, and this computer's fingerprint to compare with the one `ssh` shows there.
3. When the person agrees, the key is kept with the name, profile and `run` the page gave, and the
   client is logged in. Without a name it is named by the address.

The first key offered is the only one asked about, and what the person answers ends the wait. If
its client goes first, the sheet closes and the rest of the two minutes is for another. Until then
anyone who may connect can offer a key and have a sheet shown, which is why the sheet says where the
key came from and the wait is short. The wait also ends when Settings closes its connection, as
Cancel does.

### Who is logged in

The SSH server calls `remoteSession` for each login on a connection of its own, and the session is
listed until the connection closes. The call answers when the session is to end: when
`endRemoteSession` names it, its key is removed, or Remote Login is turned off. `RemoteLogin` in
`Policy.remoteLogin` lists the sessions, with the fingerprint of the key the server gave
`serveRemoteLogin`.

While anyone is logged in, the service publishes the
[bar item](../library/bar/README.md) `bar.remotelogin` ([remoteitem.h](policy/remoteitem.h)). Its
menu has each session's key by name, the address it came from and End.

## The Privacy page

The Settings window's [Privacy page](../apps/settings/README.md#privacy) shows what `Policy.list`
answers: each application the service keeps anything for but [entries](#kept-entries), by name, with
what it was approved and declined, each in the review sheet's words, its recent documents and the
folders chosen for it; and each answer about a key, by the sandbox or application it was given for.
What an application has without being asked is not kept, so it is not listed. Five calls change it,
and each only takes away, so none needs the trusted path:

- `revoke` declines an item that was approved. A sheet does not ask about it again; Ask Again does.
- `forgetRecent` forgets one of an application's recent documents, or all of them, so they are not
  given again.
- `forgetAnswers` forgets every answer an application was given, so its review sheet asks again the
  next time it is opened.
- `forgetKey` forgets the answer about one key for one sandbox, so its next use asks again.
- `forgetFolder` forgets a folder chosen for an application, so it does not see it again.

A folder is added only in a Choose Folder dialog, which the page shows through the Open service
([chosen folders](open.md#chosen-folders)), never by a call here.

What is taken away applies from the application's next start, since a running program keeps the
permissions and view it started with. The test suite checks the calls in `useOpening`.

## Limitations

- **A stamp says a bundle changed between openings, nothing more.** A program that may write
  `/User/Apps` can still change a bundle after it is stamped: in the moment before the Loader
  starts it, or while it runs, in a library it loads later, a script its interpreter reads or a
  data file. No program or library can be written while something runs it
  ([code files](../library/loader.md#code-files)), but the rest can. Only bundles signed where they
  are built, with what is loaded checked against the signature, would close this; that is
  [proposed](../security.md#phases).
- **A stamp trusts what it is not told.** A bundle on a file system with no versions is stamped by
  modification times, which a program may set back; `/User` is always desktopfs. A bundle whose
  answers are forgotten, or never stamped, is stamped at its next opening without asking.
- **Sandboxes are named by their private `/tmp`.** An opened application's is `app-` and its name,
  and the key sheet calls a sandbox by that name an application, so a profile named that way would
  be shown as one.
- **Programs started in a Terminal.** An opened program that opens no windows runs in a Terminal,
  which starts it as a command line, so the approval bounds what it uses and whether it compiles
  code, but it sees what the Terminal's profile sees rather than its opened view.
