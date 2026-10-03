# Proposal: the user volume

Status: proposed; nothing here is implemented. The current home volume is described in
[storage.md](storage.md#the-system-and-home-volumes).

DesktopOS has one user. Everything that belongs to that person, and not to the sealed
system, lives on one writable volume: their files, their settings, and software they
add, such as applications, fonts and later services and drivers. This proposal names
that volume the **user volume**, mounts it as `/User` beside `/Desktop`, and settles how
what it holds combines with the system's.

## Current behavior

The VFS links `/Home` to the `Home` directory on the volume that `home=` or the build's
`homeVolume` names, creates that directory at assembly if absent, and withdraws the link
when the volume goes. User settings are under `/Home/Settings`, and the compositor keeps
workspaces in `/Home/Settings/Workspaces.json`. Fonts are opened by file name from
`/Desktop/Fonts`. Nothing else is read from the home volume.

## Naming

| Today | Proposed |
|---|---|
| the home volume | the user volume |
| `home=` | `user=` |
| `homeVolume` in `system.boot` | `userVolume` |
| `/Home` → `/Volumes/<name>/Home` | `/User` → `/Volumes/<name>`, and `/Home` → `/User/Home` |
| `/Home/Settings` | `/User/Settings` |

The volume's root is `/User`. `/Home` remains a link because `$HOME` is `/Home` and Unix
software expects a home directory. Both links are established and withdrawn together.
`/User` names the volume's role, not the machine: a user volume on a stick carries the
same person between machines. The build's own scratch volume keeps its `Data` label and
`Data.img` file name, which name the image rather than its role. `deploy.py`'s `home`
subcommand and the sticks it wrote move to `user=`.

## Layout

The user volume mirrors the parts of `/Desktop` that a person can add to or change:

```
/User
  Home/                 the person's own files and Unix dotfiles; /Home links here
  Settings/             the user settings layer
  Apps/<Bundle>/        application bundles (see library/sdk-proposal.md)
  Fonts/                font files, usable by every process
  Services/<Bundle>/    later: services and drivers, each carrying its package manifest
  Firmware/             later: firmware for system or user drivers
```

The VFS creates only `Home/`. Every consumer treats a missing directory as empty, and
whatever installs into one creates it. Categories that can be added later need no VFS
change.

`/User/Home` holds only what the person or their programs put there. Settings and
installed software sit beside it, not inside it, so tools that walk a home directory
do not walk the software in it.

## Combining with the system

Each consumer searches the roots `/User` and `/Desktop` explicitly, through a small
library helper that returns them in order, and knows which root a file came from. The
VFS does not union directories: a union would need rules for shadowing, deletion and
watching, and would hide whether a file came from the sealed volume.

**The user volume wins.** This is a system for a person who administers it, so what
they add overrides what ships:

| Category | Resolution |
|---|---|
| Settings values | `/User/Settings` overrides `/Desktop/Settings`, as `/Home/Settings` does today |
| Settings schemas | A schema under `/User/Settings` declares a new domain. A system domain's schema cannot be replaced: the system's code is compiled against its keys and types |
| Applications | A bare name resolves under `/User/Apps` first, then `/Desktop/Apps` |
| Libraries | No shared user libraries. A bundle's own `Libraries/` comes before `/Desktop/Libraries` for that bundle's process only |
| Fonts | A file name in `/User/Fonts` hides the same name in `/Desktop/Fonts` |
| Services and drivers | Later: a user service of a system service's name replaces it, and a user driver is offered a device before a system driver of equal specificity |
| Firmware | Later: `/User/Firmware/<driver>` before `/Desktop/Firmware/<driver>` |

### Where an override cannot reach

- **Anything needed to mount the user volume.** The boot archive and its services, the
  Loader, Volumes, the VFS, DesktopFs and the storage drivers start before `/User`
  exists, and cannot come from it.
- **Anything already started or opened.** Overrides apply to what starts or opens after
  the user volume attaches. A running service is not replaced. The Device Manager has
  no unbind or rebind (see [drivers/README.md](../drivers/README.md)), so a user driver
  can only take a device no system driver has bound; offering it devices first means
  deferring binding of the devices it claims until the user volume has been read. A font
  already open stays open until its user reopens it.
- **Removal.** Withdrawing the user volume ends what was started from it. Nothing starts
  the system copy in its place.

### Only the selected volume

Only the user volume is a layer. Bundles on any other volume, such as a flash drive, run
by absolute path, but the volume's fonts, settings and services are never read. Plugging
in a stick cannot change the system.

### Recovery

`user=none` boots the system with no user volume and so with no overrides. Because user
overrides win, it is the way back from a broken override of `Shell`, a system font, or
later a driver, and must keep working.

## Security

Overrides are trusted completely. Anything that can write to the user volume can change
what system applications run, which fonts every process parses, and later which code
drives the hardware. That is intended for now; sandboxing, application identity and
signing are later work and should revisit this table rather than add exceptions to it.

## Order of work

1. **Rename and relink.** `user=`, `userVolume`, `/User`, `/Home` → `/User/Home`, and
   `deploy.py`. Settings move to `/User/Settings`, with the registry, watcher, Settings
   application and compositor following.
2. **The roots helper and fonts.** The helper that lists `/User` and `/Desktop`, and the
   font catalog using it, including noticing `/User/Fonts` arriving and leaving.
3. **Applications.** Bundles and bare-name resolution, in
   [the SDK proposal](../library/sdk-proposal.md).
4. **Services, drivers and firmware**, when a third-party driver needs them: user
   package manifests in the Loader's catalog and the Device Manager, deferred binding,
   and ending services on removal.
