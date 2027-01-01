# Security model (proposal)

This is a proposal. None of it is built except [Spawning](#spawning), [Opening](#opening),
[Identity](#identity), [file views](#file-views), [boot partitions](#boot-partitions),
[network reach](#network), [keys](#keys),
[the review sheet](#the-review-sheet), [the powerbox](#the-powerbox),
[terminal profiles](#terminal-profiles), [the trusted path](#policy-and-the-trusted-path) and
[services acting for clients](#services-acting-for-clients) where marked, and where it says
**Today**.
The pieces it builds on are described in [README.md](README.md#security) and their present limits
in [loader.md](library/loader.md#limitations).

## Threat model

- **In scope.** A hostile application the user installed, and a benign one that is buggy or has
  been exploited, such as a renderer handed a malicious page. Command-line programs are in scope
  when they run in a [sandboxed terminal](#terminal-profiles), so that a coding agent can be
  confined.
- **Trusted.** The kernel, drivers and everything else in the sealed system image. What is not
  trusted is their input: every service and driver an untrusted program can reach is attack
  surface, and keeping that set small matters more than anything else here (see
  [Services acting for clients](#services-acting-for-clients)).
- **DMA.** A device an AMD-Vi or VT-d unit translates is in scope: it reaches only memory allocated
  for it and raises only interrupts created for it, so a driver or device firmware an attacker takes
  over through its input gains the driver's authority and no more. Out of scope are devices no
  IOMMU translates, as on a machine booted with `iommu=0` or the GPU of one booted with
  `iommugpu=0`, peers in one isolation group, what firmware does before the kernel starts, and
  devices handing their own drivers malformed data, until each driver is reviewed for that.
  [kernel/iommu.md](kernel/iommu.md) lists the
  [limits](kernel/iommu.md#what-a-translation-does-not-cover).
- **Out of scope.** Physical access beyond the [lock screen](services/lock.md), side channels, and
  denial of service by an approved program. [Volume encryption](services/storage.md#encryption)
  protects an encrypted volume's files on a machine taken while off; what it does not is in
  [encryption-proposal.md](services/encryption-proposal.md#what-it-protects).
- **One user.** The system has one user and always will. There are no user IDs and no
  administrator account: the principal is the application, and the only authority above
  applications is the [policy service](#policy-and-the-trusted-path).

## Friction

The system is for power users. Where a guarantee would cost the user's time again and again, as UAC
and SELinux do, the guarantee gives way:

- **Nothing prompts while it runs**, with one exception. The user consents once, on a
  [review sheet](#the-review-sheet), when an application is first opened from the desktop, and
  by acting through the [powerbox](#the-powerbox), where the action is the consent. A use a program
  did not declare is refused and logged, not prompted for. The exception is a confined program's
  first use of one of the person's [keys](#keys), which asks.
- **Only what a person can judge is asked.** A sheet asks about what reaches past the application:
  the internet, the local network, Wi-Fi, [input devices](#input-devices) and folders of the
  person's files. What stays within it, such as its windows, its sound and its contexts on the
  [GPU](#gpu), what asks at the moment of use, such as file dialogs and keys, and what a person
  could not weigh, such as `jit`, an application has as its manifest declares, which still bounds
  an exploited one.
- **The command line has no hoops.** A program compiled or downloaded and run from a full-access
  terminal has the terminal's authority, with no review and no flag to clear.
- **A refusal names its gap.** "Doom has no `internet` grant", not a bare `EACCES`.

## The rule

> A program has the authority of wherever it was started, narrowed by its manifest. An application
> opened from the desktop has what the user approved for it.

Authority is everything a process can reach: the [service facets](#service-facets) it may open, its
[file view](#file-views), its [network reach](#network), the [GPU](#gpu) and
[executable memory](library/loader.md#executable-memory). The guarantee comes from capabilities,
not from the Loader seeing every process: `processCreate` lets any process build a child, and the
child holds only what its creator gave it. The Loader is where policy is applied.

### Spawning

Starting a program through `Loader.launch`, `base::spawn` or `posix_spawn` spawns it, and the child
has

    the launcher's authority ∩ the child's ceiling

where the ceiling is the child's manifest if it has one and is unlimited if it does not. This is
built; [Bounded launches](library/loader.md#bounded-launches) is the authoritative description.

- **A program without a manifest inherits.** Since a child never exceeds its launcher this
  escalates nothing, and a program built under `~/bin` can open a socket when its launcher could.
- **A manifest is a ceiling a program sets itself.** `curl` declares only `network:internet` and
  `network:local`, so an exploited `curl` reaches nothing else, whoever started it. Programs that
  start whatever they are asked to, such as zsh and toybox, have no manifest, so that they pass
  their launcher's authority on.
- **Every launch is bounded**, so a program without `network:internet` cannot start `curl` with
  it.
- **Full access is the person's authority, not the system's.** A terminal's shell, and anything
  without a manifest that the desktop opens, has what a person's programs have on any other
  system: the services they use, the network, the person's keys, the log and the GPU. What it
  starts has only that much of its manifest, so a command line cannot start a system program with
  the system's privileges, such as the partition layer, policy or the trusted path, and drive it
  with arguments, a debugger or its environment, as no Unix user can borrow a setuid program's by
  tracing it. Such a program is opened, from the launcher's Run row, and a service's program runs
  only as the service. **Built**; `kFullAccess` in [manifest.h](services/loader/manifest.h) lists
  the person's uses.
- **The desktop [opens](#opening) programs** rather than spawning them, so nothing it starts has the
  Shell's authority. A Terminal runs its shell under a [profile](#terminal-profiles).
- **An application's own data is the user's data.** A mail client's data directory holds the
  user's mail. A spawned application sees its data directory only where it falls within its
  launcher's authority, as it sees anything else, so a sandboxed shell cannot run `Mail --export`
  to read mail out. **Built** for data directories, recent documents, chosen folders and secrets,
  which only an [application](#identity) has, and only opened as itself or started by the Loader:
  a program another starts is that program's to drive, with the arguments, environment and
  debugger it chooses, so it is given nothing kept for the application, as a setuid program is
  given no privilege under a tracer. Approved grants follow with the review sheet. A full-access
  program can still write an application's data directory, and so change what the application
  reads as it starts, such as a browser's preferences and extensions.

### Opening

The desktop's launcher, Files, "open with", opening a URL and starting a sandboxed terminal open a
program through a broker instead. The program runs as itself, with what policy grants its
[identity](#identity), and receives a **typed intent**: a URL, file or directory capabilities, a
document type. It never receives an argument vector, since arguments to a program with more
authority than its caller are a way to drive it. A sandboxed context may open only with intents.

So one application has different authority from the desktop and from a full-access terminal. That
follows the rule, but it has to be visible: an application's information panel says what it runs
with and why.

**Built**, except the information panel: the [Open service](services/open.md) is the broker, and
[Opened programs](library/loader.md#opened-programs) describes what an opened program has. An
installed bundle's grants are what its manifest declares and the person approved on its
[review sheet](#the-review-sheet); a system program's are its manifest's. Intents carry a URL, files and a document type, and the Open service chooses the application for
files by their [type](services/open.md#handlers), reading them only in a restricted helper.
[Plumbing](services/open.md#plumbing) routes selected text the same way, by rules that are data:
a rule makes a URL or a file, which is opened as any is, and never names a command.
Command lines, the launcher's Run row, still pass arguments, and only the desktop may run them.
An application can keep launch entries for itself, as a browser keeps one for each web application
installed in it, and each opens only that application with arguments it gave itself, so a web
application is a face of the browser rather than a principal of its own
([kept entries](services/open.md#kept-entries)).
An application running as a [single instance](services/open.md#single-instances) is given later
openings rather than started again: their files are added to what it sees as a launch's grants
would be, and the arguments it receives are only its own launch entries' or those of a copy of
itself.

## Identity

Grants belong to an identity, and only an **application** has one: a program in the system image,
or a bundle [installed](library/loader.md#installed-bundles) in `/User/Apps`, which takes a manifest
and a name no system program has. **Built.** A name means one program everywhere: a bare name
starts the system's program where there is one, and a bundle named like one is not installed, so no
bundle takes a system program's identity, data directory, sandbox or settings. The Loader decides
which programs are applications and tells each service with the connection (`kept` in
[Provider.connect](services/loader/service_registry.capnp)), so nothing a program says makes it
one.

| Program | Identity |
|---|---|
| In the system image | Its catalog name |
| An installed bundle | Its path, `/User/Apps/<name>/<name>`, so an update in place keeps its grants |
| A script | Its bundle; never the interpreter, so Python, shell and WINE programs are told apart (proposed) |

Since whatever can write a bundle can change what its identity runs, `/User/Apps` is read-only in
every [file view](#file-views), and only full-access contexts, the terminal among them, install,
update and remove bundles. **Built.** A bundle anywhere else, such as an SDK build, belongs to
whatever can write it, so nothing is kept for it: [opened](#opening), it runs as a full-access
terminal would run it, with its manifest as a ceiling, the whole namespace, no data directory and no
saved powerbox grants. That leaves running a sandbox's output to [quarantine](#quarantine).

No program or library can be written while something runs it
([code files](library/loader.md#code-files)), so a writer cannot change code already running.
**Built.** Nothing signs a bundle yet, so the Policy service stamps an installed bundle each time it
is opened, by every file's version, which no program can set, and asks the person before opening
one changed since it was last opened with everything kept for its name
([changed applications](services/policy.md#changed-applications)). That tells a person a bundle
changed between openings; it does not stop a full-access program from changing a file a running
application reads later. **Proposed:** bundles signed on the machine that builds them, identified by
key and name, so that an update signed by the same key keeps its identity without a sheet, and what
the Loader maps is checked against the signature. How the keys are kept and trusted is open.
Installing stays copying a bundle into `/User/Apps` from a full-access context, as macOS installs by
dragging into `/Applications`; an installer service that alone writes there was weighed and set
aside as friction a person would meet at every update.

## What authority is made of

### Service facets

`uses` entries and their scopes ([declared use](library/loader.md#declared-use)) carry over
unchanged. A privileged operation goes on its own interface, a facet, which a scope selects; method
lists in configuration are not a goal, since they would tie policy to schemas that change
constantly.

### File views

A process sees a filtered root: subtrees of the one namespace, each read-only or read-write, at
their real paths. Anything outside its view is missing. Views hide; they never rename, so a path
means the same thing in every process and in every log. The exceptions are an application's private
data directory and a private `/tmp` per sandbox, since a shared `/tmp` is a channel between
sandboxes and is where programs name `AF_UNIX` sockets. An installed application may also have one
[socket in `/dev`](services/local-sockets.md#application-sockets), which only what was given it
reaches, and which tells the application who connected.

Vfs already hands each client a directory capability and leaves walking to it
([files.md](services/files.md#namespace-and-mounting)), so a filtered root is a different root
capability per session. This is built, private `/tmp` included:
[File views](services/files.md#file-views) describes it, and a restricted launch gives one.

An application opened from the desktop sees its data directory and its powerbox grants. One that
needs a whole library, such as a music player, a photo manager, an IDE or a backup tool, declares a
folder (`Music`, or all of `Home`), which appears on its review sheet, or has a person choose one in
a Choose Folder dialog, which it then sees every time it starts. **Built**: an opened program
also sees the system volume and settings to read, and a manifest declares folders in `files`.

### Boot partitions

What the machine starts is on its EFI system partitions: the loader, the kernel, the boot archive
that names the sealed system volume, and the command line. A program that can write one replaces
everything above, the key agent and the policy service included, at the next boot. So every EFI
system partition is read only to every program but those given `vfs:boot`, the person's own
full-access programs included, which no bundle may declare and full access does not cover.
`sysinstall` declares it, and runs with it only when the desktop opens it, from the launcher's Run
row. Any other file there, such as another loader's configuration, a person edits in an
application, which may write it once the person has chosen it in a save dialog and allowed it on
the [trusted path](#policy-and-the-trusted-path), which asks every time and keeps nothing.
**Built**: [boot partitions](services/files.md#boot-partitions) describes it and what it does
not cover.

The other systems keep the partition from the person's ordinary programs too, behind an
administrator: Linux distributions mount it at `/boot/efi` owned by root, often with `umask=0077`
so that only root reads it either; Windows gives it no drive letter, and mounting it with
`mountvol /S` needs an elevated prompt; macOS does not mount it, and an Apple silicon Mac does not
start from it at all, but from a boot policy changed only in its recovery system. Secure Boot,
where it is on, then refuses a loader that is not signed. There is no administrator here, so the
scope is the system's, used by a program a person opens, and the
[trusted path](#policy-and-the-trusted-path) stands where an elevation prompt would.

### Network

Internet access is a grant the user approves. Reaching the local network is a separate one, a
`network:local` scope checked by the network service, through which every socket call already goes.
**Built**: [Reach](services/network.md#reach) describes it, and an installed bundle's
`network:internet` and `network:local` are on its [review sheet](#the-review-sheet). So is
`network:tunnel`, which lets a VPN client carry other programs' traffic
([tunnels](services/network.md#tunnels)).

- **Addresses, not names.** The check applies at `connect`, `sendto` and each datagram, to the
  address, so DNS rebinding a public name to `192.168.1.1` gains nothing.
- **What is local:** RFC 1918 ranges, link-local (`169.254.0.0/16`, `fe80::/10`), unique local
  (`fc00::/7`), shared address space (`100.64.0.0/10`), multicast and so mDNS, every on-link prefix
  of every interface, since a printer often has a global IPv6 address, and what a tunnel carries by a
  [specific route](services/network.md#reach).
- **Loopback is narrower still.** It reaches other programs' servers and the system's, so it is
  open only within one sandbox: the programs that share a private `/tmp`, or the shared one.
- **Listening is local exposure.** Binding a port at any address but loopback, and listening
  anywhere but loopback, need `network:local`.
- **Names are questions to the internet.** A lookup carries its name to whoever answers for it,
  so only `network:internet` asks DNS servers about any name. `network:local` asks about the names
  in a [tunnel's domains](services/network.md#names-in-tunnels), and asks the machines on the local
  network about [names ending in `.local`](services/network.md#local-names).

Approving internet access lets an application send out anything it can read, which is why
[file views](#file-views) start empty.

### GPU

`devices:gpu`, the one device scope a bundle has as declared, is given with nothing on
the [review sheet](#the-review-sheet): what it reaches is bounded by the driver, which a person
could not judge. A client submitting command buffers is only as contained as the driver's
per-client GPU address spaces; an IOMMU translating the GPU bounds what an escaped client reaches
to the GPU's own memory, other clients' included. A Mac's GPU has no IOMMU, so the
[driver's tables](drivers/applegpu/README.md#memory) are all that bounds it there. A review of the AMD and
VirtioGpu drivers
([client isolation](drivers/gpu.md#client-isolation)) found no way for one client to reach
another's memory. **Built** in the AMD driver: a hung shader ends with its own context's waves
killed; any other hang resets the GPU, which loses every context with work in flight and blanks
the screen, and the program blamed for more than three resets in a minute is not served the GPU
again until the machine restarts; and each program's contexts are limited, with VMIDs kept for
the compositor. So a hostile application can cost others their work in flight a few times before
it loses the GPU, which is the denial of service the [threat model](#threat-model) leaves out.
VirtioGpu's contexts are as isolated as the host's virglrenderer keeps them.

### Cameras

`camera` gives a program the cameras' pictures, and the review sheet asks about it. While a program
uses one, and for a few seconds after, the bar shows a camera whose tooltip names the program, which
only the person's own setting for the bar's items leaves off, beside whatever light the camera has
of its own. Only the camera
service opens the devices, and it copies pictures to the programs using a camera at that moment, so
one that has stopped, or whose access was taken back and that was restarted, sees no more
([the camera service](drivers/camera.md#the-camera-service)). Programs a person runs from a Terminal
are not asked about, as with everything else they reach.

### Microphones

`microphone` gives a program sound, and the review sheet asks about it as it does about cameras: only
the microphone service opens the devices, it copies sound to the programs recording at that moment,
and the bar names them while they do and for a few seconds after. A person can mute the microphones
for every program at once from the bar, and no installed application may unmute them, since that is a
name of its own ([who may record](services/microphones.md#who-may-record)). Playing sound, which
`audio` gives without asking, does not include recording: a driver serves the two as separate
devices.

### Input devices

`devices:hid` opens HID devices beside the drivers bound to them, as WebHID in Chromium and tools
for game controllers, security keys and keyboards' own settings need. The review sheet asks about it.
Whatever is approved, the input and output reports of keyboards, pointers, digitizers and system
controls are withheld from every program, which may still read and write their feature reports, so
what a person types and where they point reaches only the system's drivers
([HID devices for programs](drivers/i2c.md#programs)). A vendor's collection is not withheld, and
some devices take new firmware through one, so a program approved for input devices could rewrite a
keyboard to type what it likes.

### Keys

The person's keys are held by a key agent, which uses them for programs, so a program is given the
use of a key, never the key. A key a program can read is a key an exploit can send away; one it can
only ask to sign with stops working for it when its access ends. SSH keys come first, through the
ssh-agent protocol on `/dev/ssh-agent`, so OpenSSH and Git work unchanged; passwords for Git's and
curl's credential helpers; the Wi-Fi networks' keys, which only the wireless service may have; and
the Bluetooth bonds, which only the bluetooth service may have.

- **Scopes.** A key's use is a scope of `keys`: `keys:ssh` for every SSH key, `keys:ssh/<name>` for
  one. Full access has every key, as the user's programs do on any other system. A sandbox profile
  names what a coding agent may push with, and an installed bundle declares what it uses, which its
  review sheet does not ask about, since first use does. Changing what is kept, `keys:manage`, is
  full access's and the system's.
- **First use asks.** The first time a confined program, one in a sandbox or an opened application,
  uses a key, the policy service asks on the [trusted path](#policy-and-the-trusted-path) whether
  that sandbox or application may: Allow or Don't Allow, kept for next time and listed on the
  [Privacy page](#revocation), where forgetting the answer makes it ask again. A key added to be
  confirmed (`ssh-add -c`) asks at every use, whoever uses it. Full access is not asked: it is the
  person's own authority, as on any other system, though it can no more write the answers kept
  than a confined program can.
- **Application secrets.** An application can have the agent make and keep a secret for it, which
  only that application is given, to encrypt what it keeps: `keys:secret`. Nothing asks, since no
  other program can name it, and only the system's programs and installed bundles, which have an
  [identity](#identity) of their own, keep one. Under `keys:own` the agent also makes
  [key pairs](services/keys.md#application-keys) for such a program, and signs or agrees with them
  for it alone, never giving it the private half.
- **The store** is missing from every [file view](#file-views) and from the whole namespace for
  every program but the agent, full access included, which uses keys only through the agent.
  **Built.**

**Built**: the [key agent](services/keys.md) with its scopes and store, for SSH keys, Git's and
curl's passwords, Wi-Fi keys and applications' secrets and keys, and asking, by the
[Policy service](services/policy.md#keys), whose answers the Privacy page lists. A password, unlike
a key, is given to the program, which has to send it, and so is a secret, which the application
encrypts with itself.

## Consent

### The review sheet

The first time an application is opened from the desktop, one sheet lists what its manifest
declares that a person is asked about, internet and local network among them, each with what
it lets the application do, its reason from the manifest and able to be switched off, under one
button. Nothing is asked again. An update that declares more shows a sheet of only what is new. The
system image's applications have their grants in the system manifests and show no sheet, and nor
does an application that declares nothing a person is asked about.

**Built**: the [Policy service](services/policy.md#the-review-sheet) shows it on the trusted path
when the Open service opens an installed bundle, by entry or by command line, and keeps the answers;
[what a bundle may use](library/loader.md#what-a-bundle-may-use) says what is asked. A bundle with
no manifest is not installed, so it has no sheet: it runs only by path or name, as a command line
runs it.

### The powerbox

Open and save dialogs, drag and drop, "open with" and URL opening run in trusted processes and add
what is chosen to what the application sees. Picking the file is the consent. A person picking a
file needs no later review; what keeps reaching past the application, the network, folders and keys,
does. So a file given lasts while the program runs, and goes on the application's list of
**recent documents**, which it can ask to be given again in a later run, until the person forgets
it; a folder chosen lasts until it is revoked.

**Built** for open and save dialogs: the [Open service](services/open.md#the-powerbox) draws them in
a dialog of the application's window, which it takes over so the application can neither draw over
it nor read what is typed there and nothing copied or dropped there is the application's, and
widens its file view, rather than handing it a `File` capability, since the C library's descriptors
are paths. **Built** for "open with" too: Files opens
the application a person chose with the file, which the Loader adds to what it sees
([handlers](services/open.md#choosing-an-application)). **Built** for drag and drop: a drop hands the files a drag carries to the program whose window it lands on, as
the dragging program sees them, until it ends ([dropped files](services/open.md#dropped-files)),
and a Terminal passes them on to the sandbox its shell runs in
([dropping files](services/terminal.md#dropping-files)). Pasting files gives nothing, since any
window with focus can read the clipboard whenever it likes, which is no one's choice. Nor can a
program offer, on the clipboard or in a drag, files it does not see, or to move files it may not
change, so a person pasting or dropping its files in a file manager does nothing the program could
not have done itself ([files cut and copied](services/windows.md#files-cut-and-copied)).

**Built** for folders: a folder a person chooses in a dialog's Choose Folder mode is the
application's every time it starts, as a folder its manifest declares and its review sheet approved
is, until it is revoked on the Privacy page, which lists chosen folders and can add one through the
same dialog for a program that never shows it ([chosen folders](services/open.md#chosen-folders)).
The dialog says the application will see everything in the folder, what is added later included,
and refuses one that holds applications' data.

**Built** for related files: an application that declares the extensions of files it reads beside
the ones it opens, as a video player its subtitles, is given those beside each file it is given, to
read ([related files](services/open.md#related-files)).

**Built** for recent documents: a file or folder given by a dialog, a drop or an opening goes on
the application's list, which the Policy service keeps, 32 for each application, and `Open.recent`
answers and gives again, so an Open Recent menu needs nothing of the application's own; being on
the list is what gives a file again, and forgetting it, by the application or on the Privacy page,
which shows the list as one line, takes that away ([recent documents](services/open.md#recent-documents)).

### Revocation

Settings has a Privacy page listing every application's approved grants, recent documents and
chosen folders, each of which can be taken away. A revocation applies from the application's next start; ending
capabilities already open needs revocable Vfs channels, and can follow.

**Built**: the [Privacy page](apps/settings/README.md#privacy) lists what the
[Policy service](services/policy.md#the-privacy-page) keeps, and revokes an approval or a chosen
folder, forgets recent documents, or forgets an application's answers so that its review sheet asks
again. It
only takes away, so it needs no trusted path; anything given is given on a review sheet or in a
file dialog, its own Add Folder included, which shows the Open service's Choose Folder dialog.

## Terminal profiles

A sandbox profile is a named authority: file subtrees with their rights, service facets, network
reach, whether processes inside it may [open](#opening) programs as themselves, and whether its
output is [quarantined](#quarantine). A terminal runs its shell under one, and everything started
from that shell is bounded by it. **Built**, as [Sandbox profiles](library/loader.md#sandbox-profiles)
describes: profiles with services, a file view and a private `/tmp`, kept in the settings; Terminal
running its shell under one; and `sandbox`. A profile's network reach is its `uses`: the default
`Agent` profile has `network:internet` and not the local network, and `keys:ssh` and
`keys:password`, and sees the installed bundles, so a coding agent can run Git and ask to push. Opening and quarantine follow
their own phases.

- **The default profile is full access**, and the user can choose a different default. **Built.**
- **Confining an agent is one step:** Terminal's New Window With Profile, or
  `sandbox <profile> -- <command>`, which a program can also use to confine itself. **Today**
  `Terminal --profile <name>` and `sandbox` are built and the menu item is not.
- **An agent in Linux** has the host's commands under a profile that `linux --desktop` names, or under
  `Inspect` where the person allowed that to a Linux tool or to Linux's applications. **Built**: such a
  command reaches nothing its virtual machine was not given
  ([desktop commands in Linux](services/vms.md#desktop-commands-in-linux)).
- **A profile cannot widen itself.** Profiles are edited in Settings and saved through the
  [policy service](#policy-and-the-trusted-path). **Today** a profile never gives more than
  wherever it is started from has, and the settings are read-only in every file view, but any
  full-access program can still edit them.
- **Some files are never writable by a profile that does not own them:** shell startup files,
  directories on `PATH`, `~/.ssh`, and bundle directories. **Built**: the namespace keeps the
  settings and `/User/Apps` read-only in every file view, and the home directory's dot entries,
  startup files and `~/.ssh` among them, missing from one unless a grant names them, and then only
  to read ([file views](services/files.md#file-views)); `PATH` names only the sealed system's
  directories. A bundle elsewhere is not protected, and is given nothing kept for an application
  ([Identity](#identity)). A person can still give one application a dot file to save, by
  choosing it in a save dialog that says what reads it, for that run only
  ([the powerbox](services/open.md#the-powerbox)); no grant reaches the settings or `/User/Apps`.
- **SSH sessions** run under a profile like any other terminal, without the cameras and microphones
  and with nothing asked at the screen. **Built**: the
  [SSH server](services/ssh.md) starts each as a
  [remote session](library/loader.md#remote-sessions) under the profile kept for its key.

## Policy and the trusted path

Policy (approved grants, saved powerbox grants, profiles) is written only by a policy service, which
accepts a change only through the trusted path: a surface the compositor owns, which no client can
draw over, capture, or send synthesized input to, with a short delay before it accepts a click. An
SSH session cannot approve anything. This is what replaces an administrator password; the lock
screen is the one place the user authenticates.

**Built** for approved grants: the [Policy service](services/policy.md) keeps them, in a file no
other program writes, a full-access one included (`vfs:policy`,
[file views](services/files.md#file-views)), and shows the review sheet in the compositor's
[trusted window](services/windows.md#the-trusted-path), which only a holder of `windows:trusted` may
make and no bundle may declare. It is drawn above everything over a shade across the screen, every
other window is modal to it, and input reaches it only after half a second, and only keys and
buttons pressed while it was there. It keeps saved powerbox grants too, which the Open service asks
it to keep and give again. Profiles are still settings, and a full-access program can still write
any of them.

## Quarantine

A sandbox's write grant is trust in its output: a coding agent that writes `.git/hooks/pre-commit`,
rewrites `./configure` or plants a binary a build later runs has that code run by the next
full-access `git commit` or `make`. Quarantine bounds what such a file runs with by who wrote it.
Running a file on purpose is the user's decision, but the Loader cannot tell a purposeful start from
one a build tool made, so the policy follows the writer.

- **Labels.** Desktopfs records in each inode the principal, a profile or an application identity,
  that last created or modified it. Only the file system sets it, and it is written only when the
  writer differs from the label already there. Renames and hard links keep it. A copy made by a
  full-access process has no label, so `make install` from the user's terminal launders an agent's
  binary; tracking where data came from through every read would cost more than it saves.
- **Enforcement per writer.** Each profile and application has an `enforce output` switch: on for
  sandboxed profiles, off for approved applications. A browser's download is not bounded when it is
  run, since the browser fetched it at the user's request.
- **At start.** A program whose label is enforced runs with launcher ∩ ceiling ∩ the writer's
  authority, and the Loader logs one line naming the label. It runs rather than failing. A labeled
  library is refused, not bounded, by a process with more authority than its writer, since the
  process has already used its handles.
- **Clearing.** A Vfs facet that only unbounded contexts hold clears a label: `trust <file>` in a
  full-access terminal, or Trust in Files.
- **Provenance.** Labels are kept whether or not they are enforced, so Files can show "written by
  agent" and list everything a sandbox touched.

What it covers:

| Route | Covered |
|---|---|
| A native binary started directly | Yes |
| A `#!` script started directly, such as a git hook or `./configure` | Only once the Loader starts `#!` scripts itself, which it does not do today |
| `sh script.sh`, `python setup.py` | No: the Loader sees only the interpreter |
| A `Makefile`, `package.json` scripts, `build.rs` | No: they are data to a trusted program |
| A volume that cannot hold labels, such as FAT | Left out of views whose output is enforced |
| Pushing to a remote and pulling back | No |

What remains is answered by building inside the same sandbox, which should be as easy as building
outside it.

## Services acting for clients

A service that acts for its clients is where an untrusted program can borrow authority. Each one
takes the client's identity and authority from its connection, which the Loader names, never from a
message, and checks against it. Known cases:

- **Key agent.** **Built**: it signs for the connection's program, as far as the scopes the Loader
  gave that connection reach, and identifies the sandbox it runs in from the connection too
  ([keys.md](services/keys.md#scopes)).
- **Logger.** **Built**: lines are written under the connection's program, whatever tag they ask
  for; changing levels needs `logger:levels`, reading the kernel's log `logger:read`, and only the
  Loader may have the log kept ([output.md](services/output.md#logs)).
- **Settings.** Domains are files ([settings.md](library/settings.md#domains)). **Built**: an
  application's user layer is in its data directory, which an opened application writes as
  itself, and every file view keeps `/User/Settings`, the system's domains, read only. A
  full-access program can still write any of them.
- **Compositor.** Capture, synthesized input and the clipboard decide whether one application can
  read another's windows or drive it. The [trusted path](#policy-and-the-trusted-path) depends on
  them. **Built** for what exists: the clipboard is the program's with focus, which a new window
  takes only for a program a person is using ([input](services/windows.md#input)), and its history
  needs `windows:clipboard`, which only the Shell declares
  ([clipboard history](services/windows.md#clipboard-history)); and the panel,
  overlays, closing every window, brightness and workspaces need `windows:desktop`
  ([windows.md](services/windows.md#clipboard)); arranging the displays needs that or
  `windows:displays`, which Settings declares and no bundle may. Reading what the screen shows needs
  `windows:screenshots`, which only the Shell declares and no bundle may, full access does not
  cover, and the trusted window is never in ([screenshots](services/windows.md#screenshots)); the
  Shell takes one only for a person's keys. A saved one is a file like any other in the home
  folder. An installed application may put an item on the bar with `windows:bar`, given as declared,
  which the Shell draws with the application's own picture and name and lets show no dialog, so it
  cannot pass for the system's or ask for a password there
  ([items of applications](library/bar/README.md#items-of-applications)). Showing a toast over other
  programs needs `windows:interrupt`, which the review sheet asks about: it names the program, never
  takes the keyboard, and shows nothing of what it says over the lock screen
  ([the toast](services/status.md#the-toast)). The only synthesized input is
  [inserted text](services/windows.md#inserted-text), one line without control characters, typed into
  the window a person was using. It needs `windows:insert`, which only the Shell declares and no
  bundle may, full access does not cover, and it never reaches the trusted window or the lock screen.
  [Automation](library/automation/README.md), which reads and drives another window's controls in
  its own process rather than through the compositor's input, is one, `windows:automate`, which no
  bundle may declare, and it never reaches the trusted window or the powerbox's dialogs.
- **Loader, Files and Terminal**, which start and open programs for their callers.
- **System applications that read untrusted content** run as sandboxed applications. Files can
  reach all of the user's files, so its thumbnails and previews run in
  [restricted](library/loader.md#restricted-launch) helpers. **Built** for file types: the Open
  service reads files' contents only in [Sniffer](services/open.md#the-sniffer), which sees only
  the files it is asked about and only if the caller does. **Built** for previews: Files and the
  file dialogs decode pictures only in [Previewer](library/ui/files.md#previews), which sees only
  the file it decodes, and may open the GPU, and load its VA-API driver through the Loader, only
  for a file named as a film. Files has no thumbnails.

Every interface a bundle can reach also needs Cap'n Proto traversal limits, checks on the kind and
rights of carried handles, and fuzzing, which [`fuzzServices`](fuzzing.md#service-interfaces) does
in every whole run. Shared memory another process can change while one reads it
holds no layout the reader takes from it: window buffers hold only pixels, and a pipe's or
pseudoterminal's rings have fixed places and sizes, with every copy bounded by the ring whatever
the indices in the pages say ([pipes](services/files.md#pipes)). A pseudoterminal's line being
edited is copied out of its pages before its length is checked. The network service keeps a
socket's layout and its own ring indices to itself and bounds the client's
([network.md](services/network.md#sockets)).

## Phases

[Spawning](#spawning), [opening](#opening) through a broker with typed intents,
[file views](#file-views) with a private `/tmp`, [boot partitions](#boot-partitions) only the
system writes, [network reach](#network) with `network:internet`
and `network:local`, the [review sheet](#the-review-sheet) on the
[trusted path](#policy-and-the-trusted-path), the [powerbox](#the-powerbox) with drops, chosen
folders and recent documents,
[revocation](#revocation) on the Privacy page, [terminal profiles](#terminal-profiles) with
`sandbox`, a [key agent](#keys) for keys and passwords that asks on first use, identity from the connection
in the [logger, settings and compositor](#services-acting-for-clients), [identity](#identity) for
applications only, with a sheet before opening an installed bundle changed since it was last opened,
the AMD driver's reset and per-client [GPU](#gpu) limits, and code files no one can write while
they run are built. Each remaining phase can be tested and committed by itself:

1. Quarantine labels and provenance; then enforcement, with the Loader starting `#!` scripts.
2. Bundles signed where they are built and identified by signing key, with what the Loader maps
   checked against the signature ([identity](#identity)).

## Open questions

- **The local network is on the review sheet only when declared.** iOS asks at first use instead.
  The design does not, by its rule against prompts while running.
