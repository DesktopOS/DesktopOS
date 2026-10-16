# Proposal: services, drivers and firmware on the user volume

Status: proposal. Nothing reads `/User/Services` or `/User/Firmware`. The user
volume's settings, applications and fonts, and the rules every category on it
follows (the user volume wins, only the selected volume is a layer, `user=none`
recovers, overrides are trusted), are in
[storage.md](storage.md#what-the-user-volume-adds). This extends them to code that
drives the machine.

## Layout

```
/User
  Services/<Bundle>/    services and drivers, each carrying its package manifest
  Firmware/             firmware for system or user drivers
```

As for the other categories, the VFS does not create these, and a missing directory
is empty.

## Resolution

| Category | Resolution |
|---|---|
| Services and drivers | A user service of a system service's name replaces it, and a user driver is offered a device before a system driver of equal specificity |
| Firmware | `/User/Firmware/<driver>` before `/Desktop/Firmware/<driver>` |

## Where an override cannot reach

- **Anything needed to mount the user volume**, as for every category.
- **Anything already started.** A running service is not replaced. The Device Manager
  has no unbind or rebind (see [drivers/README.md](../drivers/README.md)), so a user
  driver can only take a device no system driver has bound; offering it devices first
  means deferring binding of the devices it claims until the user volume has been
  read.
- **Removal.** Withdrawing the user volume ends the services and drivers started from
  it. Nothing starts the system copy in its place.

`user=none` is the way back from a broken driver override as from any other.
Anything that can write to the user volume would choose which code drives the
hardware, which the trust rule in storage.md accepts for now.

## Work

When a third-party driver needs it: user package manifests in the Loader's catalog
and the Device Manager, deferred binding, and ending services on removal.
