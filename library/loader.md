# Loading programs and shared libraries

The kernel starts the statically linked Loader from the boot archive. The Loader
then constructs other processes, resolves their libraries and starts their first
thread. The kernel bootstrap loader does not perform user-space dynamic linking.

The boot archive supplies services needed to mount the system volume. After the
installed catalog is available, the system's programs are resolved through the
namespace under three directories, with shared libraries in `/Desktop/Libraries`:

- `/Desktop/Apps`, the applications, which a person opens and the
  [application catalog](../apps/shell/launcher.md#application-catalog) lists, with the
  Shell;
- `/Desktop/Tools`, the command-line programs and the helpers the system starts, such as
  the toybox commands, zsh, Python, curl, Previewer and Sniffer, which `PATH` names first and
  `/bin` and `/usr/bin` lead to ([POSIX names](../services/files.md#posix-names)); and
- `/Desktop/Services`, the services and drivers.

A program in `/Desktop/Tools` has its manifest's declaration, as the others do, but is no
application of its own: whoever starts it, nothing is kept for it, and
[opened](#opened-programs) it runs as a full-access terminal runs it. The build refuses
one whose manifest describes an application, since the catalog lists only
`/Desktop/Apps` (`--tools` in [manifest_check.cpp](../services/loader/manifest_check.cpp)).
An absolute path names a program anywhere in the namespace. Archive and namespace
sources both provide pagesets and file windows to the same image-placement code.

## Declared use

A program opens only the services its manifest says it uses, plus a baseline every
program has, and only as far as its launcher's authority reaches (see
[Bounded launches](#bounded-launches)). The Loader checks each `ServiceRegistry.open` against the session the
registry channel belongs to, and refuses anything else with `kAccessDenied`, logging a
warning that names the program and the service, so a missing grant shows in the
log rather than only as a failed call.

**The baseline** is what the base libraries reach on any program's behalf:
`logger`, `vfs` (files), `loader` (starting programs, `dlopen`) and `time` (the system's
[time zone](../services/time.md), for local time). It is `kBaseline` in
[manifest.h](../services/loader/manifest.h). Everything else, sockets included, is
declared.

**`uses`** in a manifest is a list of strings, each one of:

- `name`: may open the service `name`.
- `name:scope`: may open `name`, and its provider is told `scope` with the
  connection (`Provider.connect` in
  [service_registry.capnp](../services/loader/service_registry.capnp)). Several
  entries can give one service several scopes, and a scope may be given for a
  baseline service. What a scope means is the provider's business, as is a *facet*,
  which the opener may name to choose which of a service's protocols the connection speaks
  (`ServiceRegistry.open`), and which carries no authority. A scope can name
  part of another after a slash, as `keys:ssh/github` is part of `keys:ssh`: an entry
  holding the wider scope covers the narrower one, so a launch bounded by one and
  declaring the other has the narrower (`holdsScope` in
  [manifest.h](../services/loader/manifest.h)). The provider is told the scopes as
  written and applies the same rule.
- `prefix.*`: may open every service whose name starts with `prefix.`, with no
  scopes. The Device Manager has `driver.*` and Vfs `filesystem.*`, because each
  opens the services of manifests it reads itself; the parser requires a driver's
  first service to be named `driver.<name>` and a file system's
  `filesystem.<name>` so those grants reach them.

The parser refuses a repeated entry, an empty name or scope, a scope with an empty part
between slashes, a `*` anywhere but a whole last component, a wildcard with a scope, and a
bare baseline name.

**Which declaration applies** is decided when the program starts and kept for its
life. Its launcher's authority bounds it, and a [restricted launch](#restricted-launch)
can narrow it further:

| Started from | Declaration |
|---|---|
| The boot archive, `/Desktop/Apps/<name>`, `/Desktop/Tools/<name>` or `/Desktop/Services/<name>` | The catalog declaration whose `program` is `<name>`, or none |
| A symbolic link in `/Desktop/Apps`, `/Desktop/Tools` or `/Desktop/Services` | The catalog declaration of the program its target names beside it, or none for a target with a slash |
| A bundle, `<dir>/<name>/<name>` anywhere else | Its `Manifest.json`, or none; see [Application bundles](#application-bundles) |
| Further inside a bundle, such as `<dir>/<name>/libexec/<helper>` | The same bundle's `Manifest.json`, or none |
| Any other path | None |

A program with no declaration has its launcher's authority. So a program copied to
`/tmp/curl` does not borrow the installed `curl`'s grants: it has what whatever started
it has. A link's own name declares nothing either, so the toybox commands, links to `toybox`
named like `logger` and `time`, do not take the Logger's or the Time service's declaration; the
Loader reads the link's target from the walk to it (`followed` in
[vfs.h](../user-include/base/vfs.h)).
Program, bundle and directory names here match ignoring case, as the file
system's do ([name.h](../user-include/filesystem/name.h)), so `settings` and
`Settings` start the same program under the same declaration, and an installed
program's session takes the declared spelling.
An application's manifest declares `program`, `uses`, `jit` if it compiles code (see
[Executable memory](#executable-memory)), `files` for what it sees when
[opened](#opened-programs) and, to be listed in the
launcher, `application`, and is
installed in `/Desktop/Manifests` beside the services', in a file named after its `program` as
names match, ignoring case, which the build checks; `services` is what
makes a manifest a service's, and the keys only a service can use (`system`,
`devices`, `class`, `presents`, `bus`, `dma`, `filesystems`, `start`, `priority`, `essential`)
require it; `essential` is described in [When a service ends](#when-a-service-ends).
`priority` is the level the Loader sets the service's process to, with its own
System handle, before its first thread starts; see
[Priority](../kernel/scheduling.md#who-runs-above-normal). A launch asking for a lower
level (`Loader.launch`'s `priority`) lowers it. A program that
is both has one manifest for both. Programs that start whatever they are asked to, such
as zsh, Python and the toybox commands, have none, so that they pass on their launcher's
authority.

`application` describes the program to people and the desktop: its launcher entries
([launcher.md](../apps/shell/launcher.md#application-entries)), and in `reasons`, why it needs
what it declares, keyed by a `uses` entry or a folder of `files`, which its
[review sheet](../services/policy.md#the-review-sheet) shows for what it asks about. The Loader, Device Manager
and Vfs accept the key without reading inside it, so nothing in it can fail a launch or the
installed catalog; `parseApplication` in [manifest.h](../services/loader/manifest.h) is its
parser, for the [application catalog](../user-include/applications/catalog.h).

The build runs every manifest it installs through the same parser
([manifest_check.cpp](../services/loader/manifest_check.cpp)) before it writes either image. The
volume's manifests and the boot archive's must each form a catalog, and every boot manifest must
be installed, so a mistake that would make the Loader refuse the installed catalog fails the build
instead.

The Loader's own opens are not checked, and carry the scopes they need: its open of
`devices` to rescan after mounting the system volume carries `rescan`.

**Scopes defined so far:**

| Service | Scope | Allows |
|---|---|---|
| `devices` | none | `list`, `describe`, `watch` |
| `devices` | a device class, such as `block` | `open` of a device of that class |
| `devices` | `gpu` | drawing on a GPU, but not presenting on the screen; see [GPU devices](../drivers/gpu.md#gpu-devices) |
| `devices` | `display` | setting modes, blanking and brightness, and presenting through the display's GPU |
| `devices` | `rescan` | `rescan` |
| `devices` | `suspend` | `prepareToStop` and `suspend` |
| `network` | none | reaching this machine within the program's sandbox, and reading the configuration; see [Reach](../services/network.md#reach) |
| `network` | `local` | reaching the local network, and being reached from it |
| `network` | `internet`, or `internet/<host>` | reaching the internet, and looking names up, or only one [host](../services/network.md#hosts) |
| `network` | `tunnel` | providing a [tunnel](../services/network.md#tunnels), which carries other programs' traffic |
| `logger` | `levels` | `Logger.setLevel` and `clearLevel`; see [services/output.md](../services/output.md#changing-levels-while-running) |
| `logger` | `read` | `Logger.read`, the kernel's log |
| `loader` | `end` | `Loader.endPrograms` |
| `loader` | `signal` | `Loader.signal`, asking any program but an essential one for attention or ending it; see [Ending a chosen program](#ending-a-chosen-program) |
| `loader` | `delegate` | launching under its launcher's authority rather than its own; see [Bounded launches](#bounded-launches) |
| `loader` | `profile` | asking a launch to be bounded by the authority it was started with; see [Profile launches](#profile-launches) |
| `loader` | `remote` | starting programs in a remote session; see [Remote sessions](#remote-sessions) |
| `loader` | `open` | opening programs as themselves and widening a running program's file view; see [Opened programs](#opened-programs) |
| `windows` | `desktop` | the panel, overlays, `closeAll`, `setBrightness` and changing workspaces; see [window.capnp](../services/compositor/window.capnp) |
| `windows` | `trusted` | the trusted window; see [The trusted path](../services/windows.md#the-trusted-path) |
| `windows` | `automate` | listing the windows and reaching their controls; see [automation](automation/README.md) |
| `windows` | `insert` | typing text into the current window; see [Inserted text](../services/windows.md#inserted-text) |
| `open` | `command` | running command lines through the Open service; see [services/open.md](../services/open.md) |
| `open` | `tunnel` | starting installed [tunnel providers](../services/network.md#providers), which only the network service declares |
| `policy` | `open` | asking what an installed application may have, which may show its review sheet, and keeping the files chosen for one in a file dialog; see [services/policy.md](../services/policy.md) |
| `policy` | `keys` | asking whether a confined program may use one of the person's keys, which may show the key sheet; see [services/policy.md](../services/policy.md#keys) |
| `policy` | `manage` | listing what applications were approved and given, and taking it back, as the Settings window's Privacy page does |
| `keys` | `ssh`, or `ssh/<name>` | signing with every SSH key the key agent keeps, or the one named; see [services/keys.md](../services/keys.md#scopes) |
| `keys` | `password`, or `password/<host>` | being given the passwords the key agent keeps, or those for one host |
| `keys` | `manage` | changing what the key agent keeps |
| `keys` | `wireless` | the Wi-Fi networks' keys, which only the wireless service declares |
| `keys` | `bluetooth` | the Bluetooth bonds, which only the bluetooth service declares |
| `vfs` | `keys` | seeing the key agent's store, which only the key agent declares; see [file views](../services/files.md#file-views) |
| `vfs` | `policy` | writing what the Policy service keeps, which only it and the test suite declare |

The device scopes are enforced by the Device Manager, which holds each caller's
scopes beside its connection; see
[device.capnp](../services/devicemanager/device.capnp). A device that presents
several classes has a name in each, and opening one needs that name's class, not
the driver's. A driver may not declare or present a class named `rescan` or
`suspend`.

### Bounded launches

Every launch, through `Loader.launch`, `base::spawn` or `posix_spawn`, is bounded: the
program has what its declaration and its launcher's **authority** both allow, as
`narrow` and `intersect` in [manifest.h](../services/loader/manifest.h) compute it.

- **Authority** is what a program may open and whether it may make executable memory,
  and so what bounds what it launches in turn. A program's authority is its own
  permissions, so a program without `network:internet` cannot start `curl` with it.
- **No ceiling** bounds the Loader's own starts, the initial program and services, drivers
  included, started on demand or at boot, nor [opened](#opened-programs) programs: each has its
  whole declaration. Every launch a program asks for has its launcher's authority as a ceiling.
- **Full access** is the person's authority: that of a program without a declaration that the
  Loader starts or opens, as a Terminal's shell is, and so of what that shell starts. It is the
  uses `kFullAccess` in [manifest.h](../services/loader/manifest.h) lists, which are what a
  person's programs do on a system without sandboxes, and executable memory: the services they
  use, `network:internet` and `network:local`, the person's keys and passwords (`keys:ssh`,
  `keys:password`, `keys:ntlm`, `keys:manage`), `keys:secret` and `keys:own` for its own secrets and
  keys, `logger:read` and `logger:levels`, `devices:gpu`, `devices:hid`, `camera`, `microphone` and
  `microphone.control`, `sockets:dev` for connecting to
  [applications' sockets](../services/local-sockets.md#application-sockets), `windows:bar` for an
  [item on the bar](bar/README.md#items-of-applications), `windows:interrupt` for
  [interrupting a person](../services/status.md#who-may-interrupt), `policy:propose` for [asking a
  person to change settings](../services/policy.md#proposed-settings), `loader:signal` for ending
  other programs, `lock` for locking
  the session and setting the password, which that asks for on the trusted path, and
  `loader:delegate` and `loader:profile`, which pass on only what was had. It is not the system's:
  a program it starts has what of its declaration that list names, so a command line cannot start
  a system program with the partition layer (`volumes`, with `volumes:partition` to change a disk's
  [partitions](../services/storage.md#partitioning-a-disk) and `volumes:boot` the firmware's
  [boot entries](../services/storage.md#boot-entries)), the boot partitions
  ([`vfs:boot`](../services/files.md#boot-partitions)), file systems, drivers, the trusted path, policy,
  opening programs as themselves, presenting on the display or driving other windows. A service or
  scope added later is the system's until it is added there. A program that needs one, such as
  [`sysinstall`](../kernel/boot.md#installing-to-a-disk), is run from the launcher's Run row, which
  opens it as itself, and the Loader's refusal says so.
- **A service's program** runs only as the service, which the Loader starts: a launch of one in
  `/Desktop/Services` is refused with `kAccessDenied`, since it would otherwise run with the
  service's declaration and a launcher holding its process.
- **A program without a declaration** has its launcher's authority, whatever that is: zsh
  started from a terminal with full access has full access, and a program built under `~/bin`
  can open a socket when its launcher could.
- **`loader:delegate`** has a program pass on its launcher's authority rather than its
  own, for a program that starts what it is asked to but needs a manifest of its own, as
  `lldb-server` and `logview --watch` do, so the programs it starts are not limited to its own uses. The scope
  is a system grant, so a bundle cannot declare it, and a launcher without it narrows it
  away, with the delegation, from what it starts. Terminal instead asks for each launch of
  its program to be a [profile launch](#profile-launches), and the desktop's launcher
  [opens](#opened-programs) programs through the Open service.

A use a program's declaration names but its launcher's authority left out is refused and
logged like an undeclared one, naming the launcher. `useDeclaredUse` in
[declared.cpp](../apps/testsuite/declared.cpp) starts AccessProbe's copies from the suite
and from AccessProbe to check these rules; the host test
([manifest_test.cpp](../services/loader/manifest_test.cpp)) checks the computation.

### Profile launches

A program given `loader:profile` may ask a launch to be bounded by the authority it was itself
started with rather than its own: `profile` in `Loader.launch`. Terminal declares it, and launches
the program it runs this way under its [sandbox profile](#sandbox-profiles), so a Terminal opened
from the desktop runs its shell with full access, or with what a profile gives within that, while
the Terminal itself has only what it uses. An opened Terminal had no ceiling, so full access bounds
its profile launches, and a program its settings name has no more than a command line would give
it; the Terminal the Loader starts for a program [opened](#opened-programs) from a command line is
started under that program's declaration instead, as approved for an installed bundle, so the
program has what its opening gives it. A profile launch from a program without the scope, such
as a Terminal started by a program that lacks it and so could not pass it on, is bounded by the
launcher's own authority, as any launch is.

An [application of its own](#opened-programs) that starts itself again by a profile launch, with no
restriction and not to be debugged, starts another: what is kept for the application is given to the
new one too. The desktop's Terminal starts another with New Terminal Here this way.

### Sandbox profiles

A sandbox profile is a named [restriction](#restricted-launch): services, `jit`, a
[file view](../services/files.md#file-views) and a [private /tmp](../services/files.md#private-tmp).
Profiles are the `profiles` map of the `system.sandbox` settings domain
([profiles.json](../apps/sandbox/profiles.json), read by
[settings/sandbox.h](../user-include/settings/sandbox.h)), and `Full access`, which restricts
nothing, is defined even when the settings cannot be read. A profile's `uses` are written as a
manifest's, and the baseline is added; one with `temporary` sees a private `/tmp` named after the
profile.

- **Terminal** runs its program under its `profile` setting, or `--profile <name>`, through a
  [profile launch](#profile-launches).
- **`sandbox <profile> [--] <command> [arguments...]`** runs a command under a profile and exits with
  its status. It is an ordinary launch, so the profile only narrows what `sandbox` has, and a
  program can use it to confine itself. With no arguments it lists the profiles.
- **`linux --desktop <profile>`** runs the commands that programs in Linux ask for under it, narrowed
  to what [their virtual machine](../services/vms.md#desktop-commands-in-linux) was given.

The system ships three besides `Full access`:

| Profile | Gives |
|---|---|
| `Agent` | `~/Projects` to change, the internet, and keys and passwords, asked about at their first use |
| `Inspect` | The settings to read, and to [propose changes to](../services/policy.md#proposed-settings), the computer's programs, memory, disks and devices, and its battery |
| `Diagnose` | What `Inspect` gives, and the system log |

A profile never gives more than wherever it is started from has, so a sandboxed program cannot widen
itself by editing the profiles; and since the settings are among the paths no file view may write,
it cannot widen the next sandbox either. A sandboxed program sees the profiles it can read: one
whose view leaves out `/User/Settings` sees only the system's defaults. `useSandboxProfiles` in
[views.cpp](../apps/testsuite/views.cpp) runs AccessProbe under a profile it writes to the settings.

### Opened programs

A program the Open service ([services/open.md](../services/open.md)) starts is **opened**: it runs
as itself, with what its own declaration gives it, rather than bounded by whoever asked. This is how
the desktop starts programs. `open` in `Loader.launch` asks for it, and only a caller given
`loader:open`, the Open service, may; from any other caller it fails with `kAccessDenied`.

- **Authority.** An opened program is bounded by its declaration alone, as the Loader's own starts
  are, and the authority it was started under is full access. So a program without a declaration
  has full access, and Terminal's [profile launches](#profile-launches) of its shell are bounded
  by full access, or by what its profile gives.
- **Applications.** Only the system's programs and [installed bundles](#installed-bundles) are
  opened as applications, with the file view below. Any other bundle, such as one a build just
  wrote, runs as a full-access terminal would run it: its declaration bounds what it uses, it sees
  the whole namespace and the shared `/tmp`, and the Loader makes it no data directory.
- **Environment.** It starts with the initial program's environment, `initialEnvironment` in
  `system.boot`, whatever the request carries. Its working directory, `PWD` there, may be outside
  what it sees, so a relative path fails until it changes directory; it is not moved, since what it
  launches inherits it, and a Terminal's shell should start where a person expects.
- **Files.** An application with a declaration sees, instead of the whole namespace: `/Desktop`,
  `/etc`, `/User/Settings` and `/User/Fonts` to read, `/dev` to write, its **data directory**
  `/User/State/<program>` to write (see [program state](settings.md#program-state)), which the Loader
  makes before it starts, its bundle's directory to read, and a private `/tmp` of its own,
  `app-<program>`. Its manifest's `files` adds to that, as an object naming each path it sees and
  whether it may `"read"` or `"write"` there, a declared path replacing a grant above of the same
  path: Doom declares `{"/Home/Doom": "write"}`. `"files": "all"` gives it the whole namespace
  instead, as the Files and Settings applications declare; only a system manifest may. `openedView`
  in [manifest.h](../services/loader/manifest.h) computes the view.
- **Approval.** An installed bundle is opened with what a person approved of its declaration on its
  [review sheet](../services/policy.md#the-review-sheet), the launch's `approval`: before anything
  else is computed, the `uses` entries a sheet asks about are narrowed to those approved, and its
  folders to those approved, read only where only reading was (`approved` in
  [manifest.h](../services/loader/manifest.h)). One that opens no windows runs in a
  Terminal started under what was approved, which bounds the Terminal's profile launch of it.
- **Given files.** The launch's `grants`, the files of an [intent](../services/open.md#intents),
  are added to that view, each replacing a grant of the same path. Each must be within what the
  session `grantor`, the program that asked for the opening, sees; otherwise the launch fails with
  `kAccessDenied`. Its `kept`, the folders a person chose for the application
  ([chosen folders](../services/open.md#chosen-folders)), are added the same way, with no grantor,
  and its `related`, files beside the intent's that the program reads with them
  ([related files](../services/open.md#related-files)), to read where the grantor sees them and
  left out otherwise.
- **Widening.** `Loader.widen` adds files to a running program's view, as the Open service does
  once a person has chosen a file for it or dropped one on its window. They reach the program, the
  running programs it launched, directly or through others, that see what it sees, having been given
  no view of their own by an opening, a restricted launch naming its files or a profile launch, and
  what any of them launches from then on. The Loader tells Vfs (`Vfs.extend`, which only the
  Loader's own connections may call), which applies the grants to every connection each program
  holds, so the next walk from its root sees them. A program that sees the whole namespace is left
  as it is. A widening may name a `grantor`, the running program whose files they are, as a drag's
  source is: each must then be wholly within what the grantor sees, and is given only as it sees it,
  read only where it may only read and hidden where it hides (`view::seenBy` in
  [view.h](../user-include/filesystem/view.h)). It may name an `asker` too, which the grantor must
  be or must have launched, as a launch's `asker` is checked, so the Open service can give a
  running [single instance](../services/open.md#single-instances) the file a Terminal's shell sees.
  Files widened `chosen`, as a person chose them in a
  file dialog just now, may be written even where they are the home directory's dot entries
  ([file views](../services/files.md#file-views)); a [restricted launch](#restricted-launch) that
  names the files it sees has none of them chosen.
- **Background.** An opened program can be a [background program](#background-programs), such as a
  [tunnel provider](../services/network.md#providers).
- **Seeing.** `Loader.sees` answers whether a running program sees the whole of each of some files,
  and may change those it marks to write (`view::within`), as the Open service asks for the
  compositor before a window offers files cut, copied or dragged
  ([files cut and copied](../services/windows.md#files-cut-and-copied)). A file in `/tmp` is refused
  for a program with a private `/tmp`, which another program would not find there. It needs
  `loader:open`, as widening does.

A spawned program's view is its launcher's, whatever its manifest's `files` says: `files` applies
only when the program is opened. `Loader.launch` answers with the program's `session`, as its
services know it, which `widen` takes. `useOpening` in [opening.cpp](../apps/testsuite/opening.cpp)
checks opened programs and widening, and the host test checks `openedView`.

### Remote sessions

A program started for someone who logged in over the network belongs to a **remote session**, which
`remote` in `Loader.launch` names by a number of the server's choosing. Only a caller given
`loader:remote`, the [SSH server](../services/ssh.md), or `loader:open`, the Open service, may name one; from any other it
fails with `kAccessDenied`. Everything the program starts belongs to the session too, whatever it
asks for, and the Open service passes on its caller's, so what it [opens](#opened-programs) does as
well. A service that is running already, or that the Loader starts to answer the program, does not.

- **Cameras and microphones.** It has none, whatever it declares and whatever its profile gives:
  `camera`, `microphone` and `microphone.control` are refused with `kAccessDenied`
  (`withheldRemotely` in [manifest.h](../services/loader/manifest.h)). They are for whoever is at
  the computer.
- **Asking the person.** Each service is told the caller's session as it connects (`remote` in
  `Provider.connect`), and one that would ask the person on the
  [trusted path](../services/windows.md#the-trusted-path) fails with `kRemote` at once instead,
  showing nothing: nobody at the computer knows what is asked or why. An answer already kept
  stands, so an application reviewed at the computer opens. What refuses this way is listed in
  [policy.md](../services/policy.md#remote-sessions).
- **A Terminal's window.** A launch with `terminal`, of a program that would run in one, fails with
  `kRemote`, and the Open service then gives the program
  [a terminal in the session](../services/ssh.md#a-second-terminal).

Its windows open behind what is on the screen, as those of any program a person is not using do
([input](../services/windows.md#input)). `useRemoteSessions` in
[remote.cpp](../apps/testsuite/remote.cpp) checks what is withheld, what is passed on and what is
refused.

### Sharing files

A program can give a program it launched files it sees, as a Terminal gives its shell the files
dropped on its window ([dropping files](../services/terminal.md#dropping-files)). `Loader.share`
names the program by the session its launch answered with, and the files and folders by path, at
most `loader::kMaximumShared` (64). Each must be wholly within what the caller sees, and is given
as it sees it, read only where it may only read, and widened as [widening](#opened-programs) widens:
to the program, to what it launched that sees what it sees, and to what any of them launches from
then on. No scope is needed, since nothing shared reaches past what the caller sees, and the caller
chose what the program started with. A program the caller did not launch is refused with
`kAccessDenied`. `useOpening` in [opening.cpp](../apps/testsuite/opening.cpp) checks sharing, and
the host test checks `view::seenBy`.

### Restricted launch

A launcher can start a program with less than its declaration, as a browser starts
a renderer that must not reach the files or the network its own manifest allows.
`Loader.launch` takes a `restriction` ([loader.capnp](../services/loader/loader.capnp)):
`uses` entries written as a manifest writes them, `jit`, and optionally a file view,
`files`, the subtrees of the namespace it sees (see
[File views](../services/files.md#file-views)). The program then has exactly those,
from its first instruction, and has to: a program that discarded authority after
starting would have run with it first. Unlike a manifest, a restriction names the
baseline services it keeps, so one without `vfs` or `loader` leaves the program
without files or without starting programs and `dlopen`. One with no view keeps its
launcher's.

Every entry must be within the program's declaration: a service it may open, a scope
it is given for that service, or a wildcard within one of its own; a view must be
within what the launcher sees; `jit` needs the
manifest's `jit`. A launcher given `loader:open` may also name a `grantor`, the program
it reads files for, and the view must then be within what that program sees too, or the
launch fails with `kAccessDenied`: the Open service starts its
[sniffer](../services/open.md#the-sniffer) this way. Its `asker`, here and for an opened
launch's grants, is the program that asked the launcher, which the grantor must be or must
have launched, as a Terminal names its shell when it [plumbs](../services/open.md#plumbing)
what the shell printed. A restriction asking for more fails the launch with `kAccessDenied`,
logging which entry, rather than running the program with something else. Entries in `optional`
are written and checked as `uses` are, but one beyond what the program's declaration and its
launcher both allow is left out instead of failing the launch: a launcher that a person approved
less of on its [review sheet](../services/policy.md#the-review-sheet) cannot tell what it was
left with, so a browser names the network scopes its network process would use this way. One that
is malformed (an empty name or scope, a misplaced `*`, a repeated entry or grant, a
grant whose path is not absolute or holds `.` or `..`) fails with `kInvalid`.

One with `bounds` is a bound rather than what the program is to have: the program has what of its
`uses`, `jit` and view the declaration and the launcher both allow, a scope or folder narrowed to the
part of it all three hold, and the launch does not fail for the rest. A [sandbox
profile](#sandbox-profiles) is applied this way, since one profile is for programs that each declare
something else.

A restriction may also set a ceiling on the program's memory, `memory`, in bytes, which the
Loader makes the process's page limit before it starts
([per-process limits](../kernel/memory/memory.md#per-process-limits)), so a program made to need
more is ended at its next page fault rather than taking memory from everything else. The
launcher's own ceiling bounds it: the program has the lower of the two, and so does whatever it
launches, with or without a restriction of its own. Previewer and the Open service's sniffer are
started with one, since each parses files a person did not make.

Since every launch is bounded, a restriction must also stay within the launcher's
authority, and a restricted program bounds whatever it launches in turn, transitively.
So a restricted renderer that keeps `loader` cannot start a copy of itself, or of
anything else, with more than it has. A restricted launch, or any launch from a
restricted program, cannot ask for a Terminal (`kInvalid`), since the Terminal would
run under the same bounds.

`covers`, `intersect` and `narrow` in [manifest.h](../services/loader/manifest.h)
implement these rules, and the host test
([manifest_test.cpp](../services/loader/manifest_test.cpp)) checks them.
`useRestrictedLaunch` in [launch.cpp](../apps/testsuite/launch.cpp) checks them from
AccessProbe at run time. `base::spawn` takes a `SpawnRestriction`
([spawn.h](../user-include/base/spawn.h)); `posix_spawn` has no way to ask for one.

### Background programs

A launch's `background` is for a program the system runs with no window and no Terminal, such as
a [tunnel provider](../services/network.md#providers) the Open service starts or the
[VmWorker](../services/vms.md#the-worker) VmManager starts for a virtual machine.
Nothing closes a window of its as the machine stops, and a service that launched it is still
running then, so `Loader.endPrograms` asks it to terminate itself. Once that has been called, a
background launch fails with `kNotReady`, so nothing starts such a program again then.

### Linux

A launch's `linux` has the program act for a Linux guest: its services know it by the name given,
`applications::kLinux`, an [isolated guest's](../services/vms.md#isolated-guests)
(`isLinux` in [identity.h](../user-include/applications/identity.h)) or the program of an installed
bundle, as a [Linux tool's](../services/vms.md#linux-tools) is, an application of its own, and not by
its own name. VmWorker is started this way, so the
[windows of Linux's programs](../services/vms/bridge.md) are windows of one application named
Linux, which keeps its own launch entries, or of the isolated guest or the bundle. Only a caller
given `loader:linux`, VmManager, may ask; from any other it fails with `kAccessDenied`. Another name
is `kInvalid`.

A program that keeps its own name can also act on a guest's behalf. `Loader.actFor`, under the same
scope, says so of a running program, and of whatever it and those launch from then on, but not of a
program [opened](#opened-programs) for them. Their services are told the guest's name beside their own
(`guest` in [Provider.connect](../services/loader/service_registry.capnp)), so that a sheet can say whose
doing something is. The `linux` that runs the host's
[commands](../services/vms.md#desktop-commands-in-linux) for a guest is one.

### Limitations

- **Full access passes through command lines and Terminal.** Whatever can drive the
  launcher's Run row or a Terminal starts programs with full access, or with the Terminal's
  profile, and a program opened without a declaration, or from a bundle that is not
  [installed](#installed-bundles), has full access within its declaration. So a bundle a
  sandboxed program wrote, such as a build in a folder it may write, runs with full access
  when a person runs it from the launcher, as it would from a terminal.
- **Files are covered only by a view.** A program without one sees the whole
  namespace, as its launcher does, and the system's programs and services all do.
  A program with one still holds whatever channels it was given at launch, such as
  the descriptors `posix_spawn` passes, and a service it reaches opens files as the
  service sees the namespace.
- **Services are trusted with what they open.** A service can pass on a channel it
  opened, so its declaration bounds what its callers can reach through it too.
- **Providers are told little of a restriction.** A service sees a restricted program
  as the same application as an unrestricted one of the same program, with the
  scopes its restriction kept and the sandbox its private `/tmp` names, which the network
  service keeps loopback within.

## When a service ends

A service starts when something first opens one of its names, or once drivers have been
offered their devices for one whose manifest says `"start": "boot"`. When its process ends,
the reaper in [loader.cpp](../services/loader/loader.cpp) decides what that means
(`serviceEnded`):

| How it ended | What follows |
|---|---|
| The Loader ended it, through `Loader.endPrograms` | Nothing. The next open starts it again. |
| Its manifest says `"essential": true` | The machine restarts. |
| Exit code zero | Nothing. The next open starts it again. |
| A program asked for it, through [`Loader.signal`](#ending-a-chosen-program) | Not a failure. A boot service is started again at once; any other is started again by its next open. |
| Anything else: a nonzero code, an exception nothing handled, the out-of-memory sweep | A failure. A boot service is started again after a delay; any other is started again by its next open. |

**Essential services are the ones the machine cannot run on without**: DesktopFs, Volumes and
Vfs, since every installed program's code is paged in through them and every process keeps
the namespace connection it first reached; the Device Manager, which holds every device binding;
the Compositor; and on a PC the Acpi service, whose firmware device other services open once by
name. The out-of-memory sweep never ends one: the Loader marks each with
`processSetEssential` before its first thread, and the sweep passes over marked processes (see
[memory.md](../kernel/memory/memory.md)). When one ends anyway, the Loader logs which and how,
stops starting it, and asks Power to restart the machine, whose ordered sequence ends the
apps, flushes the volumes and prepares the devices first (see
[power.md](../services/power.md#the-sequence)). If Power cannot be reached or reports
failure, or the machine is still running 30 seconds later, the Loader restarts it with
`systemPower`, flushing nothing. If a stop was already under way, it is left to finish, so a
machine shutting down still powers off. Nothing else is started again once a restart has
begun.

**The Loader itself is essential**, and the kernel restarts the machine when it ends, since
nothing supervises it (see `processSetEssential` in
[process.h](../common-include/base/system/process.h)).

**A failing service is given up on.** Five failures within a minute
([failures.h](../services/loader/failures.h)) and the Loader stops starting it until the
machine restarts: opens of its names fail with kUnexpected, and the log says so at error
level. A boot service waits a second before its first restart, doubling for each failure since
in the window, so one that fails as it starts is given up on in about fifteen seconds rather
than restarted in a tight loop.

**Clients open a service again.** A program keeping one connection to a service for its life
checks `connectionLost` ([registry.h](../user-include/base/registry.h)) before using it and
opens the service again if its far end has closed, which starts it again; an open that fails
is not retried. The base libraries do this for the Logger (a line it cannot take goes to the
kernel's debug port), the network service, Stats and Power, and so do the Shell's bar items
and Power menu, the Compositor's volume and microphone keys and the Stats service's network counters. A
connection that calls may still be waiting on is shared with those calls, so replacing it does
not destroy a client a call will resume into (see `Client` in
[client.h](../user-include/base/rpc/client.h)).

**Starts are one at a time for each program.** Callers that open a service together while it
is not running share the instance the first of them starts. An open that reaches an instance
just as it ends, before the reaper has noticed, waits for the reaper and is tried once more,
against whatever the end decided.

### Limitations

- **What a service held for its clients is lost.** A service started again is a new process,
  and every connection to the old one is closed with whatever it carried: sockets, audio streams,
  files open on a volume a file system served, a bar item's open menu.
- **A driver started again gets its devices under new names.** The Device Manager offers
  them again ([When a driver ends](../drivers/README.md#when-a-driver-ends)), and a service
  that opened a device by name rather than following its class keeps the closed connection.
  Losing the system volume's disk or the display restarts the machine instead.
- **An essential service that fails as the machine starts restarts it over and over.** Nothing
  counts restarts across boots.

## Ending a chosen program

The Loader holds every program's process handle, and gives one only to the program's launcher, so
a process ID read from a listing, as `ps`, `top` and Activity read them from the
[Stats service](../services/stats.md#process-and-cpu-accounting), leads to no handle.
`Loader.signal` ([loader.capnp](../services/loader/loader.capnp)) acts on one by its ID instead,
for a caller given `loader:signal`: it posts attention events to the program
([attention](../kernel/attention.md)), so a request to terminate ends one that does not catch it,
or ends it outright with the exit code `SIGKILL` gives. The C library's `kill` asks it for a
process that is neither the caller nor a child the caller started
([spawn.h](../user-include/base/spawn.h)'s `signalProgram`), and Activity's End and Force End do
the same ([apps/activity/README.md](../apps/activity/README.md)).

- **Who may ask.** Full access carries `loader:signal`, so a shell in a Terminal, the programs it
  runs and Activity may; a restricted launch, a sandbox profile that leaves it out and a bundle,
  which cannot declare it, may not, and are left with the children they started. An ID naming no
  running program is `kNotFound`, which `kill` reports as `ESRCH`, whoever asks, since the process
  list names every process to any program. A program's `kill` of a child it has already collected
  arrives here, as the C library no longer counts the ID as a child's, and fails as it would on
  Linux rather than being refused and logged. A process that has ended counts as gone before the
  Loader's reaper records it.
- **What may be named.** Any running program the Loader started, apps, command-line programs,
  services and drivers alike, other than an essential one, whose end would restart the machine
  (see [When a service ends](#when-a-service-ends)): the Loader refuses those with
  `kAccessDenied`, which `kill` reports as `EPERM`. The kernel's process and the Loader's are not
  programs it started, and `kill` reports `EPERM` for them too.
- **What follows.** A service or driver ended this way is started again as one that failed is,
  but at once and without counting toward giving up on it. The launcher of a program ended
  outright sees it ended by `SIGKILL`, as a shell reports it. The Loader logs who asked to end or
  stop which program.
- **No stopping.** `SIGSTOP`, `SIGCONT` and their relatives reach only a child, which its
  starter suspends; there is nothing here to suspend another program by.

## Executable memory

Only the Loader places code. A process holds its own address space,
`kCurrentAddressSpace`, without `AddressSpaceRights::kExecute`, so no reservation it
makes, the C library's heap included, can hold executable memory: `mmap` and `mprotect`
asking for `PROT_EXEC` fail with `EACCES`, and so does `mprotect` of its own image, whatever its
rights (see [protecting the image](#protecting-the-image)). `processWriteMemory` will not write a page
mapped executable, the process's own or another's, and a process it creates with
`processCreate` is no more able to execute what it is given. The Loader, which the
kernel starts with the right, places programs' code and `dlopen`'s objects through its
own handles to their address spaces. The rules are with `AddressSpaceRights` in
[handle.h](../common-include/base/system/handle.h) and `processSetAddressSpaceRights` in
[process.h](../common-include/base/system/process.h).

A program that compiles code, such as the Quake 3 port's bytecode compiler, declares
`"jit": true` in its manifest, the system's or a bundle's. The Loader grants its process
every address-space right with `processSetAddressSpaceRights` before its first thread
starts, and from then on it makes executable memory as it would on Linux, writable and
executable at once or written and then protected. Like any use, `jit` is bounded by the
launcher's authority, and a program without a manifest has it when its launcher does. TestSuite declares it as well, since
some of its tests run code they wrote. A right is only ever passed on by a process that
holds it, so a program with `jit` can give it to processes it builds itself; a program it
starts through the Loader runs under its own declaration bounded by its launcher's
authority (see [Bounded launches](#bounded-launches)), or a
[restriction](#restricted-launch)'s.

The declared-use test checks every route from AccessProbe, which has no `jit`, and from a
bundle copy of it that declares it: `AccessProbe execute` in
[accessprobe.cpp](../apps/accessprobe/accessprobe.cpp) lists them.

### Protecting the image

A program can change the protection of its own image with `mprotect`, as V8 does to make its flags
read-only once it has parsed them. The reservations the Loader placed its objects in are the
Loader's, so it gives the process a second handle to each, with only `kRead` and `kWrite`, on the
image channel (`kAuxImage` in [module.h](../user-include/base/module.h)): the program's and its
libraries' before the first thread starts, and each object an open places before `dlopen` returns
(`giveImage` in [loader.cpp](../services/loader/loader.cpp)). The C library takes them as it needs
them and drops their `kTransfer`: an `mprotect` of memory outside its heap goes to the reservation
holding the whole range (`protectImage` in [memory.h](../user-include/base/memory.h)).

What that allows is bounded twice, by those rights and by the protection each segment was placed
with:

- **Writable segments** can be made read-only or inaccessible and writable again, their
  `PT_GNU_RELRO` part included, as on Linux.
- **Read-only data and code** can be made less accessible, but never writable: `EACCES`. Code made
  inaccessible or read-only does not become executable again.
- **Nothing becomes executable.** `PROT_EXEC` is `EACCES`, even for a program with `jit` and for
  code that already is: what runs from the image is what the Loader placed. A program that compiles
  code makes its own memory for it.
- A range neither the heap, one of these reservations nor a reservation the program
  [lent the library](README.md#the-c-library) holds whole is `ENOMEM`, as is one with a hole.

Only the objects' reservations are given. The first thread's stack, the module table and the
arguments of TLS descriptors are not, and `munmap` and `mmap` with `MAP_FIXED` still reach only the
heap. A process the Loader did not start, the Loader included, has no image channel. `image
protection` in [imageprotection.cpp](../apps/testsuite/imageprotection.cpp) checks the program's
data and an opened object's, from the suite, which has `jit`.

### Code files

A file's pages are its cache, so the Loader maps a program's and its libraries' read-only segments
straight from the files, and a write to a file would change every process running it. So nothing
can write a program or library while something runs it, as Linux's `ETXTBSY` has it: the Loader
makes each of those mappings an image mapping (`kVmarImage`), and the kernel never lets a pageset be
shown by one and mapped writable at once ([memory.md](../kernel/memory/memory.md#images)). Its
writable segments are relocated copies the Loader makes, and holds as images too, so nothing can
write those either while a process shows them.

- **While a program runs**, opening it or a library it uses for writing fails with `ETXTBSY`, the
  C library mapping a writable descriptor's file writable when it opens it, and so does shortening
  it, which a file system answers with `kBusy`. Reading, running it again and removing it work:
  a process keeps a removed file (see [removing open files](../services/files.md#removing-open-files)),
  so an update that writes a new file and renames it into place is safe for what is running.
- **While something has a program or library open for writing**, or maps it writable, starting
  it fails: `Loader.launch` answers `kBusy`, which `posix_spawn` reports as `ETXTBSY`, and the
  Loader logs the path. A `dlopen` of such a library fails.
- **Once the program ends**, its file can be written again. The Loader lets go of a process's
  memory a moment after it ends, so a writer that opens the file at once may still meet
  `ETXTBSY`.

This holds on every volume and on `/tmp`, since it depends on mappings rather than on a file
system. `useCodeFiles` in [codefiles.cpp](../apps/testsuite/codefiles.cpp) checks it on both.

A program also needs its owner's read and execute bits
([permissions](../services/files.md#permissions)): without them, starting it fails, with
`Loader.launch` answering `kAccessDenied`, which `posix_spawn` reports as `EACCES`, and the Loader
logs the path. A library needs only the read bit.

### Limitations

- **Code from files.** The right governs memory, not files. A program can write an ELF
  file, give it its execute bit and start it, or `dlopen` it by path, and the Loader maps
  its code; what it can not do is change code that is already running (see
  [code files](#code-files)).
- **Bundles are not authenticated.** As with `uses`, any program that can write a bundle
  can start a program with `jit`.
- **Reservations keep their rights.** Taking `kExecute` away with
  `processSetAddressSpaceRights` does not take it from reservations already made, the
  heap's among them.

## Handles at launch

A launcher can give the program it starts handles of its own beyond the standard streams: a channel
it will talk to the child over, shared memory, an event. `Loader.launch` takes them as `handles`,
of any kind, each under the 32-bit identifier at the same index of `handleIds`
([loader.capnp](../services/loader/loader.capnp)). This is how Fuchsia's
`LaunchOptions::handles_to_transfer` works, and what Chromium's multi-process launch needs.

The Loader moves them into the new process's table when it creates it, with the rights they
arrived with, so a launcher that wants a child to have less duplicates them with fewer rights first.
The child takes each with `takeStartupHandle(id)` in
[base/process.h](../user-include/base/process.h), which returns it once and an invalid handle
afterward; `startupHandleIds` lists the identifiers not yet taken. The table is on the initial
stack, pointed to by the `kAuxStartupHandles` auxiliary vector entry. A handle nobody takes stays
open until the process ends.

The Loader refuses with `kInvalid`, starting nothing, a list longer than `kMaxStartupHandles` (32),
a list and identifiers of different lengths, an absent handle, and an identifier given twice. The
handles close with the refused request. Identifiers from `kSystemStartupHandles` up belong to the
system libraries: `base::spawn` refuses them from its callers. A program given handles is never
started in a Terminal, whatever `terminal` says.

`base::spawn` ([spawn.h](../user-include/base/spawn.h)) passes `SpawnHandle`s through, so a
native launcher can give handles and still wait for its child as POSIX callers do. It also gives
the descriptors `posix_spawn` places above standard error, and any file, device or local socket
given as a standard stream, together, as one startup handle of
the system's (`kDescriptorsStartupHandle`): a channel holding them in messages framed as a local
socket passes them, with the number each goes to (`writeSpawned` in
[localsockets.h](base-cpp/localsockets.h)). The child's descriptor table takes and places them
when it is first used.
`useLaunchHandles` in [launch.cpp](../apps/testsuite/launch.cpp) gives AccessProbe a channel and
an event and checks the refusals.

## Interpreter lines

A file that starts with `#!` is started by the program its first line names, as POSIX systems
start a script, whoever launches it: a shell, `posix_spawn`, the launcher. The line must end
within its first 256 bytes and name an absolute path; whatever follows the path on the line,
blanks trimmed from both ends, is one argument. The interpreter is started with the arguments
the interpreter's path, that argument if there is one, the file's path as the Loader found it,
and then the arguments after the launch's own first. So `/Home/bin/tidy -n`, a file starting
`#!/bin/sh`, runs `/bin/sh /Home/bin/tidy -n`. The file needs its owner's execute bit, as an
image does ([permissions](../services/files.md#permissions)).

What the interpreter may do is decided as for any program the caller launches: by its own
declaration and the caller's authority. The file declares nothing, so a script cannot borrow the
declaration of the program it is named like. The interpreter itself must be an image, and a
service must be one too. A line naming a relative path, or none, or one too long, fails the launch
as a file that is not a program does. A file without a `#!` line is not run by any shell: name the
shell, as `sh file` does.

A program named under `/bin` or `/usr/bin`, which are links to `/Desktop/Tools`
([POSIX names](../services/files.md#posix-names)), is started as the one there, so `#!/bin/sh`
and `#!/usr/bin/env python3` start the installed `sh` and `env` with their declarations.
[interpreter.h](../services/loader/interpreter.h) reads the line and maps the two directories.

## Application bundles

A program outside `/Desktop` is in a **bundle**: a directory holding the program and,
optionally, a `Libraries` directory of its own and a `Manifest.json`. Bundles do not
use each other's libraries. A bundle is the unit that is installed, moved and deleted,
and is identified by its program being named after its directory. Bundles are
relocatable, so the same directory runs as `/User/Apps/Doom/Doom` or
`/Volumes/<stick>/Doom/Doom`.

```
/User/Apps/Doom/                the bundle
/User/Apps/Doom/Doom            its program, named after the bundle
/User/Apps/Doom/Libraries/      its private libraries, optional
/User/Apps/Doom/Manifest.json   what it uses and its launcher entries, optional
/User/Apps/Doom/Icons.icons     its entries' icons, optional; see sdk.md#bundle-icons
/User/Apps/Doom/Settings.schema.json  its settings, optional; see sdk.md#bundle-settings
```

- **Bare names.** An application name resolves to `/Desktop/Apps/<name>` if that is
  there, then to `/Desktop/Tools/<name>`, then to `/User/Apps/<name>/<name>` on the
  [user volume](../services/storage.md#the-system-and-user-volumes), so a name means the
  system's program wherever it has one, and a bundle named like a system program is
  reached only by its path. A candidate that is missing moves on to the next; one that
  is there but cannot start fails the launch. A bundle in `/User/Apps` is reached by its
  name whether or not it is [installed](#installed-bundles), and runs as it would by its
  path. Services resolve only from `/Desktop/Services`.
- **Other programs.** A program further inside a bundle, such as a helper in a
  subdirectory, belongs to the nearest directory at most four levels above it that
  holds a program named after itself, and has that bundle's manifest and
  `Libraries`, as Git's helpers in `libexec/git-core` do. A program in no bundle uses
  a `Libraries` directory beside itself and has no declaration.
- **Library scope.** A bundle's program resolves each `DT_NEEDED`, and each later
  `dlopen` by soname, in the bundle's `Libraries` first and then `/Desktop/Libraries`.
  A soname in both binds to the bundle's copy for every object in the process,
  system libraries included, and the Loader logs it at info level. A missing
  `Libraries` directory is an empty one. A program under `/Desktop` never sees a
  bundle's libraries.
- **No caching.** `/Desktop/Libraries` is walked and mapped once, since the sealed
  volume cannot change. A bundle's `Libraries` is walked and mapped at each launch,
  so a replaced library is used by the next launch.
- **Manifest.** `Manifest.json` declares what the bundle's program uses (see
  [Declared use](#declared-use)): `{"program": "Doom", "uses": ["windows", "audio"]}`.
  `program` must be the bundle's name, and nothing but `program`, `uses`, `jit`, `files`,
  `application`, `media`, which makes the bundle a [media extension](media/extensions.md), `tunnel`,
  which makes it a [tunnel provider](../services/network.md#providers), and `linux`, which makes it a
  [Linux tool](../services/vms.md#linux-tools), may appear. `uses` may name
  only what [a bundle may use](#what-a-bundle-may-use), and `files` may not be `"all"`, nor name a folder that a
  [Choose Folder dialog](../services/open.md#chosen-folders) refuses: one holding applications'
  data, `/User/State`, or within it, or `/Volumes`. The manifest is not authenticated, so it limits honest programs rather
  than confining hostile ones; what makes it a boundary is that the system-only
  services stay out of reach. A manifest that does not parse or breaks these rules
  fails the launch, with the reason in the log, rather than running the program with
  grants it did not expect. Without a manifest the program has its launcher's
  authority.
- **Identity.** A program launched from outside `/Desktop/Apps`, `/Desktop/Tools` and
  `/Desktop/Services` is identified by its full path (see
  [where windows go back to](../services/windows.md#where-windows-go-back-to)). `/User/Apps/Doom/Doom` is stable, but a
  mount point name under `/Volumes` depends on discovery order, so the same bundle on
  a stick can arrive with a different identity, and workspace placement memory with
  it. What is kept for an application, its data directory, its
  [recent documents](../services/open.md#recent-documents), the folders chosen for it and its
  [secrets](../services/keys.md#secrets), belongs only to applications, the system's programs but
  its tools and [installed bundles](#installed-bundles), and only as the Loader starts them or
  opened as themselves: a program another starts is that program's to drive, so nothing kept is
  given to it. The Loader tells each service it connects a program to whether the program is one
  (`kept` in [Provider.connect](../services/loader/service_registry.capnp)).
- **Launching from zsh.** zsh searches `PATH`, `/Desktop/Tools` and then `/Desktop/Apps`,
  itself and skips directories, so a bundle is launched from a shell by its absolute path. The desktop panel's launcher
  goes through the Loader and resolves a bare name.

Bundles are built outside this tree with the SDK ([sdk.md](sdk.md)).

### What a bundle may use

A bundle's `uses` may name only these, `bundleUse` in [manifest.cpp](../services/loader/manifest.cpp)
being the list. Anything else, such as `windows:desktop`, `logger:read`, `power`, a device but the
GPU and HID devices, a wildcard or a service added to the system later, only the system's manifests
grant. An
[installed](#installed-bundles) application has some as declared, and the rest only once a person
approves them on its [review sheet](../services/policy.md#the-review-sheet):

| Entry | Installed and opened |
|---|---|
| `windows`, `audio` | Given: its own windows and its sound |
| `windows:bar` | Given: an [item on the bar](bar/README.md#items-of-applications), which shows the application's name and can be hidden |
| `network` | Given: this machine, with the other end in its own sandbox, and the network's configuration ([reach](../services/network.md#reach)) |
| `stats` | Given: what the computer is doing, its programs, memory, devices and free space |
| `open` | Given: the file dialogs, where choosing a file is the consent, and opening other applications, which have only what they were approved |
| `open:entries` | Given: launch entries it keeps for itself, which open only it ([kept entries](../services/open.md#kept-entries)) |
| `keys`, `keys:ssh`, `keys:password` and the scopes below them | Given: the [key sheet](../services/policy.md#keys) asks the first time it uses each key or password |
| `keys:secret` and the scopes below it | Given: its own [secrets](../services/keys.md#secrets), which no other application is given |
| `keys:own` | Given: its own [keys](../services/keys.md#application-keys), which the key agent uses for no other application |
| `power.hold` | Given: keeping the machine awake, or the screen while it shows a window, which the [lists of holders](../services/power.md#holding-the-machine-awake) name it for |
| `devices:gpu` | Given: a `gpu` device, which cannot set modes, blank the screen or present on it, and whose driver limits each program ([client isolation](../drivers/gpu.md#client-isolation)) |
| `bluetooth.passkeys` | Given: the advertisements of phones offering passkeys, which only the program that showed the phone a QR code can read, and nothing else Bluetooth carries ([passkeys from a phone](../drivers/bluetooth.md#passkeys-from-a-phone)) |
| `sockets:dev/<its own name>` | Given: a [socket in `/dev`](../services/local-sockets.md#application-sockets) that the person's other programs reach it through; naming another application's is refused |
| `network:internet`, `network:internet/<host>`, `network:local` | Asked: the internet, one [host](../services/network.md#hosts) of it, or the local network |
| `network:tunnel` | Asked: providing a [tunnel](../services/network.md#tunnels), as a VPN client does, which sees everything routed to it |
| `wireless` | Asked: seeing and changing the Wi-Fi networks |
| `devices:hid` | Asked: HID devices, such as game controllers and security keys, whose keyboards', pointers' and digitizers' input and output are withheld ([HID devices for programs](../drivers/i2c.md#programs)) |
| `windows:interrupt` | Asked: showing a [toast](../services/status.md#who-may-interrupt) over whatever the person is doing and over the lock screen, which Settings can turn off |
| `camera` | Asked: the cameras' pictures, through the [camera service](../drivers/camera.md#the-camera-service), while the bar names it |
| `microphone` | Asked: sound from the microphones, through the [microphone service](../services/microphones.md#who-may-record), while the bar names it; muting them and setting their level is `microphone.control`, which no installed application has |
| `vms.docker` | Asked: [Docker's engine](../services/vms.md#docker) in Linux, whose containers reach what Linux may, and which asks the person before Linux is given a folder a container binds |
| `vms.guests` | Asked: [virtual machines](../services/vms.md#other-monitors) it runs itself, which reach only what it does |

`jit` is given as declared too: a hostile program has no need of it, since it runs native code
already, and declaring it bounds an exploited one. Why a sheet asks about these and not the rest is
in [friction](../security.md#friction).

### Installed bundles

A bundle is **installed** when it is

- directly in `/User/Apps`, such as `/User/Apps/Doom`, named by a path without `.` or `..`
  (`installedBundle` in [manifest.h](../services/loader/manifest.h));
- with a `Manifest.json`, so what it may do is declared and its
  [review sheet](../services/policy.md#the-review-sheet) can ask about it; and
- named like no program in `/Desktop/Apps`, `/Desktop/Tools` or `/Desktop/Services`, ignoring
  case as names match
  (`kSystemPrograms` in [identity.h](../user-include/applications/identity.h)), so that no bundle
  takes a system program's name, data directory, private `/tmp`, key answers or settings.

An installed bundle is an application of its own: the application catalog lists it, the launcher
opens it, and [opened](#opened-programs) it has a file view, a data directory under `/User/State`
and the files the powerbox gave it. The Loader decides this as it starts the program
(`installedApplication` in [loader.cpp](../services/loader/loader.cpp)), and the catalog and the
Open service apply the same rule. `/User/Apps` is read-only in every
[file view](../services/files.md#file-views), so only a program with the whole namespace, such as a
full-access terminal, installs, changes or removes a bundle, and nothing confined can change what an
installed application runs. Since a full-access program can, and nothing signs a bundle yet, each
opening asks the Policy service first, which asks the person before opening a bundle changed since
it was last opened ([changed applications](../services/policy.md#changed-applications)).

Any other bundle, one elsewhere or one in `/User/Apps` without a manifest or named like a system
program, is a set of files whoever can write them controls. It runs as any bundle does, with its
own libraries and its manifest as a ceiling, but nothing kept for an application is given to it:
opened, it runs as a full-access terminal would run it, and the catalog leaves it out, noting why
when its name is a system program's. A bundle is installed by copying it, with its manifest, into
`/User/Apps`.

### Limitations

A bundle's program and libraries are mapped, not copied, so they share the limits of
any mapped file on a writable volume (see
[files.md](../services/files.md#removal-and-limitations)):

- **Writing files under a running program.** A bundle's program and libraries cannot be
  written while a process runs them ([code files](#code-files)). Its other files can, and
  a program reads whatever they hold when it reads them.
- **Removing the medium.** Removing a volume discards its cached pages and detaches
  its files' pagesets, so a program running from it faults the next time it needs a
  page it does not hold: at once if it is running, or when it next wakes if it is
  idle. Its windows stay until then. This is accepted rather than handled, since
  media holding running programs is not expected to be pulled. Ending such a program
  at removal would make no difference to what is lost; if a tidier ending is ever
  wanted, the cheap route is for the kernel to signal a pager-backed pageset when it
  is detached and for the Loader to watch the pagesets of each session's images from
  outside `/Desktop`, which costs nothing until a volume goes.

### Duplicate libraries (proposal)

Bundling trades sharing for isolation. Two optimizations could recover some of it, and
neither is needed yet:

- **On disk**, desktopfs could share identical blocks between files. That saves space
  only: the page cache belongs to an inode, so two identical files still occupy memory
  twice.
- **In memory**, the Loader could map one copy for every bundle carrying an identical
  library. That needs a trusted content identity. The ELF build ID is cheap but
  unauthenticated: one bundle could ship a library carrying another's build ID, load
  first, and have the other run its code, which matters once bundles are sandboxed. A
  per-file digest computed by the file system when the file is written would be safe;
  desktopfs computes SHA-256 only for whole-volume seals today.

What is duplicated is little: read-only pages of position-independent libraries are the
shareable part, and relocated data is private to each process either way. Measure
before building either.

## Image placement and relocation

[image.cpp](../services/loader/image.cpp) validates ELF images and places loadable
segments. Read-only segments share source pages. Writable segments are copy-on-write: a
static image's over the file's pages, and a dynamic object's over its file's reference copy,
the writable segments relocated once at the file's base and shared by every process that
places the file there, with pages the process binds differently its own from the start (see
[shared relocated copies](address-randomization.md#shared-relocated-copies)). An
object placed away from its file's base has private copies instead. In a process launched
for a debugger, read-only segments are copy-on-write too, objects opened later included, so a
debugger can write breakpoints into code (see
[memory](../kernel/exceptions.md#memory-and-regions)). They show the same pages until one is
written. The Loader builds a System V entry stack with
arguments, environment and auxiliary entries, including bootstrap handles and
`AT_HWCAP`/`AT_HWCAP2`, which the kernel gave the Loader in Linux's encoding so
`getauxval` answers as ports expect; on aarch64 they are the only way a program
learns its processor's extensions, since the ID registers trap at EL0.
`AT_EXECFN` is the path the program was found at, such as `/User/Apps/Doom/Doom`
or `/Desktop/Apps/Settings`, whatever name it was asked for by; it is how a
bundle finds what was installed beside its program, and libbase keeps it as
`base::programPath()`.

### The initial stack

The initial stack is at least 1 MB. An executable's `PT_GNU_STACK.p_memsz`
can request a larger size, rounded up to a page, through the linker's
`-z stack-size=<bytes>` option. Requests above 64 MB and duplicate stack
headers are invalid images. Shared libraries' stack requests do not contribute.
The stack is mapped read/write; `PT_GNU_STACK` flags do not enable execution.
The Loader owns its backing pages and releases its temporary mapping after
building the entry stack. The stack never grows, and the Loader adds no guard
page below it.

The auxiliary vector gives its lowest address and size as `kAuxStack` and
`kAuxStackSize` ([process.h](../common-include/base/system/process.h)); the
kernel writes the same two for the first process, whose stack is its own eight
pages. libbase keeps them as `base::initialStack()`, and `pthread_getattr_np`
reports them for the first thread. Later threads use the
[pthread stack implementation](base/mlibc/thread.cpp), where
`pthread_getattr_np` reports the usable stack above the guard page and the guard
size apart.

[dynamic.cpp](../services/loader/dynamic.cpp) reads `PT_DYNAMIC`, resolves the
`DT_NEEDED` graph and applies relocations before the process starts.

Programs are position-independent executables: `ET_DYN`, told apart from a library by
`DF_1_PIE`. The Loader places the program as it does a library, and relocates it the same
way; nothing may need or open it. Each program and library file goes at a base the Loader
keeps for that file and uses in every process that loads it: a random page in a window of
the address space's upper half that is itself placed at random
([address randomization](address-randomization.md)). An object whose base a process
has already reserved, which only a reservation the program made itself or the same file
opened as a second object can do, is placed wherever the kernel finds room and relocated for
that process alone. What a process reserves without naming an address, its stacks and heap
among them, the kernel places from a random point of each process's own. An
`ET_EXEC` program still loads at its link address. The only one built is the Loader
itself, which the kernel places, since the C library's static startup assumes a load
bias of zero. Relocations
are patched through writable staging mappings in the Loader. Binding is eager;
there is no `PT_INTERP` interpreter in the child. `PT_GNU_RELRO` ranges are protected
read-only after relocation and before the first thread starts. Every image is linked with
`-z now`, by [link-and-split.py](../tools/link-and-split.py) for the tree and the SDK and by
the desktopos clang driver for ports that call it themselves
([the target](../toolchain/README.md#the-target)), so the PLT's slots in `.got.plt` are inside
that range rather than writable for the program's life. link-and-split.py also links with
`-z pack-relative-relocs`, so the tree's and the SDK's images carry their relative
relocations as `DT_RELR`, a word for each run of them rather than a 24-byte `Elf64_Rela`
apiece; the driver does not add it, so a port that calls clang itself passes it, as
Chromium's does. The Loader reads both forms.

Architecture-specific relocation constants and TLS layout are in
`services/loader/arch/<arch>/machine.h`. Supported classes include relative (in
`DT_RELA` and packed in `DT_RELR`), absolute, global-data, jump-slot, copy, TLS
module/offset, thread-pointer offset and TLS descriptor relocations. Do not infer the supported set from a particular
binary's relocation counts.

A copy relocation, which an `ET_EXEC` program addressing a library's data directly
carries, reserves executable storage for data defined by a library. References
throughout the graph bind to that storage; the initializer is found outside the
executable. This matters for shared globals, vtables and RTTI. A PIE reaches library
data through its global offset table instead, so every reference binds to the
library's own definition.
Preserve default type visibility across objects so exception matching can use the
same type information. See [README.md](README.md) for library visibility rules.

## Runtime support inside the process

[library/base/mlibc/dynamic.cpp](base/mlibc/dynamic.cpp) supplies the mlibc loader
hooks needed after entry: the entry stack, TLS, program-header iteration and runtime
initialization. It is linked into dynamic executables rather than `libbase.so`.
The static Loader instead uses mlibc's static startup path.

`libbase.so` intentionally leaves these hooks unresolved. Other shared-library links
use `--no-undefined`, except Python's extension modules, which bind to the interpreter
that opens them -- see [ports/python/README.md](../ports/python/README.md). Consult the
runtime source for the exact exported symbols; counts and symbol sizes depend on the
build and upstream libraries.

Constructors run in dependency order before the executable's entry function.
Dependencies must be declared if one object's initialization needs another's state.
The base C++ library has constructors that install its file and log clients.
Object-local `__dso_handle` values associate registered destructors with their object.

`__dlapi_iterate_phdr` exposes loaded program headers to libunwind, allowing it to
find `PT_GNU_EH_FRAME` across shared objects. Tests exercise exceptions through
mlibc and Cap'n Proto and compare type information across object boundaries.

### Files that cannot be read

The Loader reads programs, libraries and manifests through mappings of the files, for every program
at once, so a file a disk cannot read, or that a share's server no longer supplies, must not end it
as [it ends a program](../services/files.md#reads-that-fail). The Loader handles `SIGBUS`
([reading.cpp](../services/loader/reading.cpp)): when a page of a file it reads cannot be had, it
puts zeroes in place of its whole mapping of that file and goes on, so it waits once for each such
file. Before anything made from what it read is used, it asks whether a file was lost that way.
If one was, the launch or open fails with `kUnexpected`, which `posix_spawn` reports as `EIO` and
`dlopen` as a failure, the Loader logs which program it was for, and maps the file again for the
next attempt. The [reference copies and graphs](address-randomization.md#shared-relocated-copies)
later launches share are only kept from files that were read whole.

What a file holds is not trusted either. The ELF headers, segment bounds, table addresses and
counts are copied out of it and checked against its size once
([dynamic.h](../services/loader/dynamic.h)), and a relocation's symbol, a symbol's name and a hash
chain are each checked as they are followed, so a damaged or crafted file fails its own launch.

Code is not read by the Loader but by the program, a page at a time as it runs, so a program with a
damaged page of code starts, and ends with `SIGBUS` if it reaches that page.

`useFormatting` starts programs, and opens a library, each with one page spoiled on the disk, and
`useDamagedImages` in [badimages.cpp](../apps/testsuite/badimages.cpp) opens libraries whose tables
lead outside the file.

## Loading objects after start-up

`dlopen`, `dlsym`, `dladdr`, `dlclose` and `dlerror` are supported. Work that needs
authority over another process is done by the Loader; everything else stays in the
process.

[library/base-cpp/objects.cpp](base-cpp/objects.cpp) keeps the process's record of its
loaded objects, seeded from the module table and extended by each open. Symbol lookup,
`dladdr` and `dl_iterate_phdr` read that record and the objects' dynamic sections, so
they send no messages. The `__dlapi_` hooks in
[library/base/mlibc/dynamic.cpp](base/mlibc/dynamic.cpp) forward to it.

`Loader.openObject` places and binds a named object and its `DT_NEEDED` closure in the
address space of the process that opened the connection. A Loader connection belongs to
one session, so a caller cannot name another process. The Loader keeps each process's
object graph and its library directory mapping for the life of the process, since later
objects are bound against those symbol tables. Library directories are mapped once and
shared between processes, since `/Desktop` is read-only and sealed; this also skips the
directory walk on later launches from the same install. On 2026-09-09,
`tools/run.py test aarch64 --headless` reported a median launch of 87.1 ms without this
sharing and 76.9 ms with it, over the suite's ten-run benchmark under QEMU TCG.

The Loader cannot call into the target process, so `openObject`'s reply lists each new
object's `DT_INIT_ARRAY`, and the process runs them, dependencies first, before `dlopen`
returns.

A name containing a slash is a path rather than a soname. The Loader walks the
namespace to it and maps that file instead of looking in the library directory, keeping
the mapping for the life of the process. The object's dependencies are still sonames
resolved from the library directory. This lets programs that locate their own objects,
such as CPython's importer, open them.

Objects are identified by the name they were requested under; files are not compared.
Opening the same soname, or the same path, again answers with the object already placed.
The same file opened once by soname and once by path becomes two objects, placed twice
with separate data, the second away from the file's base. Refer to each file consistently
to avoid this.

`RTLD_GLOBAL` and `RTLD_LOCAL` are honored: a locally opened object is visible through
its own handle and its dependencies, but not through `RTLD_DEFAULT`. An object binds
against the global scope and then its own dependencies, including any an earlier local
open already placed, whether it is opened locally or globally: libva, opened locally,
opens its driver globally. Opening
it again with `RTLD_GLOBAL` promotes it. `RTLD_NOLOAD` succeeds only for an object that
is already loaded. `RTLD_LAZY` and `RTLD_NOW` are accepted and ignored, since binding is
eager. `dlvsym` always fails, since no object here is versioned.

### Limitations

A relocation requiring a fixed thread-pointer offset for a TLS module loaded after
startup is refused with `kNoCall`. Initial-exec TLS in a later object can refer to a
startup module, whose offset is fixed. General-dynamic and descriptor accesses support
later modules; see [thread-local storage](#thread-local-storage).

`dlclose` releases a reference but unloads nothing; the object stays mapped and its
handle stays usable for the life of the process. Unloading would require running the
object's `DT_FINI_ARRAY` and the `__cxa_atexit` registrations against its
`__dso_handle`, and ensuring nothing outside it still points into it, including frame
descriptions cached by the unwinder. Closing a handle more times than it was opened
fails.

No instruction-cache maintenance is done when placing executable pages, on either
architecture, whether before a process starts or while it runs. A stale line would be
most likely in a running process. None has been observed under QEMU or HVF.

## Locating a fault

The Loader labels each object's reservation, at start-up and on `dlopen` alike, with
the object's name (its soname, or the name it was requested by) and its load bias, through
`vmarLabel` in [vmar.h](../common-include/base/system/vmar.h). Memory that holds data is
labeled too, with its own start as the base:

- `stack`: the first thread's stack, which the Loader builds.
- `thread-stacks`: every later thread's stack, including its guard pages, allocated from a
  reservation of their own by [memory.cpp](base/memory.cpp) rather than from the heap.
- `heap`: the reservation the C library allocates from, `mmap` included.
- `guarded-heap`: the reservation [sampled allocations](guarded-allocation.md) come from. A fault
  in it is what they are for, and the crash reporter says what happened.

When a process takes a page fault or another exception that ends it, the kernel logs a
report, in production builds as in test builds. An exception a handler resumes is not
reported; one nothing handles is also logged by the [crash reporter](../services/crashreporter.md#the-log),
with every thread's frames named by object, offset and function. See
[exceptions](../kernel/exceptions.md). The kernel looks up the reservation holding the
program counter and appends where it is to the report. A page fault's report does the
same for the fault address:

```
Page fault in process 12 (vkpresent) at (nullptr) outside any reservation (rip 0x100012e33d4 in libvulkan_radeon.so+0xcca3d4, not present read user)
Page fault in process 30 (Compositor) at 0x11000200ff8 in thread-stacks+0x200ff8 (rip 0x10001a000 in Compositor+0xa000, protection write user)
```

For an object, the offset is the program counter minus the load bias, so it is the
address to read the object's debug file at, for a program as much as for a library. A fault address in `stack` or `thread-stacks` that is a protection fault
is usually a stack overflow into a guard page; a program counter in any of the three is
executing data. A reservation nothing labeled is given as its range
(`in reservation <start>-<limit>`), and an address in no reservation as
`outside any reservation`: a null or wild pointer, or for a program counter, a jump to a
bad address. The Loader itself is placed by the kernel rather than into a reservation,
so its own faults say the latter.

[tools/faults.py](../tools/faults.py) reads a captured log and resolves each fault to a
function and source line, looking for `<object>.dbg` anywhere under the build directory
beside the log. It skips the faults the test suite causes on purpose unless given `--all`,
and `--self-test` checks its patterns against a sample of each report form:

```sh
tools/faults.py out/x86_64/test/run.log
```

The suite's `faults in labelled memory` test starts two children that fault: one calls a
function in the [test plugin](../apps/testsuite/plugin.cpp) that faults, and one overflows
a thread's stack into its guard page. Every headless run therefore leaves a report in an
opened object and one in `thread-stacks` for `faults.py --all` to show. The `no execution
from read/write memory` test that follows leaves more, each a fetch from `heap`: its
children write a return instruction into memory allocated read/write in different ways
(`malloc` blocks large and small, from a second thread, `desktop::base::allocate` pages
untouched, first touched by a write or a read, and made read-only) and call it. Each logs the
address it is about to call, which is how `faults.py` knows those faults were meant.

## Thread-local storage

The Loader assigns every nonempty `PT_TLS` segment a module index and supplies its
initialization image, zero-filled extent, alignment and first-byte congruence. A template
need not start at an aligned address; its symbol offsets rely on that congruence. Startup modules also receive
fixed thread-pointer offsets: the executable's local-exec block is placed first.
x86-64 uses variant II, below the thread pointer; AArch64 uses variant I, above it.
The architecture's TCB header defines the relationship to mlibc's control block.

[library/base/mlibc/tls.cpp](base/mlibc/tls.cpp) owns thread storage. Startup and
`pthread_create` allocate a TCB with initialized startup blocks. Each thread owns a
separately allocated dynamic thread vector. An object loaded through `dlopen` receives
a new module index; the process publishes immutable template metadata before running
any constructor in that load. Existing and newly created threads allocate that module's
block on first access, copying the template and leaving the remainder zero. Vector
growth preserves block addresses and existing values. Template publication uses
release/acquire synchronization; resolution touches only the calling thread's vector
and requires neither the object registry lock nor the heap allocator.

`__dlapi_get_tls` resolves module-and-offset accesses through this runtime. TLS
`dlsym` returns storage for the calling thread. `dl_iterate_phdr` reports the module ID
and the calling thread's existing block, or null if it has not been allocated; iteration
does not allocate TLS. `TLSDESC` relocations against startup modules use the static
resolver. Later modules use a dynamic resolver with a read-only module-and-offset
argument mapped by the Loader. Assembly resolvers under `library/base/arch/` preserve
the descriptor ABI across runtime calls, including SIMD registers.

TLS allocation uses zeroed anonymous kernel pages directly, avoiding recursion through
allocator TLS or `errno`. A failure during first access or template publication ends
the process with a debug-console message, since the TLS access ABI has no error return.
TCB allocation failure is returned to startup or mlibc's thread creation path.

After mlibc runs C++ thread-local and pthread-key destructors and tears down the
allocator, thread exit releases dynamically allocated blocks and the thread vector.
Startup blocks remain with the TCB, which mlibc retains for `pthread_join`. Module
metadata and images remain valid for the process lifetime; `dlclose` unloads nothing.

The runtime-loading fixtures exercise initialized and zero-filled TLS, alignment beyond
one page, constructor access, C++ destructors, threads created before and after an open,
TLS symbol lookup, cross-library references, stable addresses during vector growth and
fixed-offset rejection. On x86-64 the dependent fixture requests TLS descriptors while
the main fixture uses the default module-and-offset model; AArch64 emits descriptors.
