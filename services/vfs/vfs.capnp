@0xf4b6cd44e88b40fd;

using Rpc = import "/base/rpc/desktop.capnp";

# Namespace root, including /Volumes, /Desktop, /User, /tmp, /dev and /etc. Callers walk Directory
# channels one component at a time through the VFS client library. Mounted filesystems serve their
# subtrees directly. See services/files.md.
interface Vfs {
  # The device is the identity of the namespace's own synthetic directories. A walk begins with it
  # and replaces it whenever Directory.openDirectory says it crossed a mount.
  root @0 () -> (root :UInt32 $Rpc.handle(channel) $Rpc.speaks("Directory"), device :UInt64);

  # Every mount the namespace has made, in order.
  #
  # The mount table is private to this service; this is the only way to read it, and what `mount`
  # and `df` use.
  #
  # Reading it grants nothing beyond root(). Mount points are names here, not directories a caller
  # must reach, so this reveals where the tree came from without handing out any of it, the same
  # distinction the note above draws for resolve(path).
  #
  # Cheap and needs no disk reads. Free space is a separate call for that reason, since some formats
  # must scan to answer it.
  mounts @1 () -> (mounts :List(Mount));

  # Free space on the volume mounted at `target`, in the format's own blocks.
  #
  # Here rather than on the file system, since the caller has a path and only this service knows
  # which source it is mounted from. kNotFound if nothing is mounted at `target`; kNoCall if the
  # format cannot report it.
  #
  # Free blocks are not writable bytes; see FileSystem.space and services/storage.md.
  space @2 (target :Text) ->
      (blockSize :UInt64, totalBlocks :UInt64, freeBlocks :UInt64, files :UInt64,
       discardedBlocks :UInt64);

  # Writes every mounted volume to its device, and reports how many failed.
  #
  # Here rather than on each file system, for the same reason as `space`: only this service has the
  # mount table, so only it can ask every format in turn.
  #
  # Each mount is asked, and a failure is counted while the rest are still asked, since one
  # unwritable volume is no reason to leave the others dirty. The counts report what happened rather
  # than an error, so a caller that must shut down anyway learns what it is shutting down with.
  # kNotFound if the namespace has not been assembled.
  #
  # Part of a clean shutdown; see services/power.md.
  flush @3 () -> (flushed :UInt32, failed :UInt32);

  # Adds to the file view of every connection the Loader's session `session` holds, as the Loader
  # does when a running program is given a file (Loader.widen). Each grant is written as a view's
  # scope is, "read:<path>", "write:<path>", or "chosen:<path>" for a file a person chose for the
  # program to save, and replaces a grant of the same path; a connection that sees the whole
  # namespace is left as it is. Only the Loader's own connections may ask: kAccessDenied on any
  # other. See services/files.md#file-views.
  extend @4 (session :UInt64, grants :List(Text)) -> ();

  # Mounts a source a file system service serves of its own accord, rather than one on a partition
  # the namespace finds: a share another machine serves, which SmbFs connected. It is mounted under
  # /Volumes, named after the label the service's FileSystem.probe gives, and when a mounted volume
  # has that label too, qualified by `qualifier`, as "Media (nas.local)"; see
  # services/storage.md#mount-point-names. Answers the mount's path.
  #
  # Only a caller given `vfs:attach` may ask; kAccessDenied for any other. kExists if the source is
  # mounted, kBadFormat if the service does not recognize it, and kNotFound if the service cannot be
  # reached. What a service attached is withdrawn, as a removed disk's volume is, if the service
  # ends. See services/files.md#attached-sources.
  attach @5 (service :Text, source :Text, qualifier :Text) -> (target :Text);

  # Withdraws a source attach mounted, as a removed disk's volume is withdrawn: files open on it
  # fail with kCanceled, and the service is asked to unmount it. kAccessDenied as for attach, and
  # for a source attach did not mount; kNotFound if it is not mounted.
  detach @6 (source :Text) -> ();

  # Gives the locked volume mounted at `target`, such as /Volumes/Backup, the key of one of its key
  # generations, and reads and replaces its key area, as FileSystem.unlock, keyArea and setKeyArea
  # do. Only a caller given `vfs:unlock` may ask, which only the Lock service and the `lock`
  # command declare; kAccessDenied for any other. kNotFound if nothing is mounted there.
  unlock @7 (target :Text, generation :UInt16, key :Data) -> ();
  keyArea @8 (target :Text) -> (area :Data);
  setKeyArea @9 (target :Text, area :Data) -> ();

  # Scrubs the volume mounted at `target`, as FileSystem.scrub does, answering once the whole volume
  # has been gone over. Here for the reason `space` is, and asked of the same mounts: one the caller
  # can see. kNotFound if nothing it can see is mounted there; kNoCall if the format does not scrub.
  scrub @10 (target :Text) -> (checked :UInt64, repaired :UInt64, damaged :UInt64,
                               single :UInt64, damage :List(Text));

  # Starts converting the volume mounted at `target` to another key generation, or to the clear, as
  # FileSystem.convert does, answering once it has started. Only a caller given `vfs:unlock` may
  # ask, as for unlock; kAccessDenied for any other, and kNotFound if nothing is mounted there.
  convert @11 (target :Text, generation :UInt16, key :Data) -> ();

  # How the volume mounted at `target` is encrypted, and how far a conversion has got, as
  # FileSystem.encryption answers. Of the mounts the caller can see, as space; kNotFound if nothing
  # it can see is mounted there, and kNoCall if the format does not encrypt.
  encryption @12 (target :Text) ->
      (key :UInt16, converting :Bool, from :UInt16, done :UInt64, total :UInt64,
       rewritten :UInt64, stopped :Text);

  # The snapshots of the volume mounted at `target`, oldest first, as FileSystem.snapshots lists
  # them, with what a replica copies and whether it is part way through receiving, and the size of
  # the blocks their counts are in. Of the mounts the caller can see, as space; kNotFound if nothing
  # it can see is mounted there. Empty for a format without snapshots. See
  # services/storage.md#snapshots.
  snapshots @13 (target :Text) ->
      (snapshots :List(VolumeSnapshot), blockSize :UInt64, replicaOf :Text, receiving :Bool);

  # Takes and forgets snapshots of the volume mounted at `target`, as FileSystem.snapshot and forget
  # do. Forgetting a snapshot that is mounted unmounts it first, which open files on it see as a
  # removed volume. Only a caller given `vfs:snapshot` may ask, as for the rest below; kAccessDenied
  # for any other, and kNotFound if nothing is mounted there.
  snapshot @14 (target :Text, name :Text) -> ();
  forget @15 (target :Text, name :Text) -> ();

  # Mounts the snapshot `name` of the volume mounted at `target` under /Volumes, read-only, named
  # "<label> (<name>)" or numbered after it, and answers where. kExists if it is mounted already.
  # unmountSnapshot withdraws it again, given where it is mounted; kNotFound for any other target.
  # See services/storage.md#mounting-a-snapshot.
  mountSnapshot @16 (target :Text, name :Text) -> (mounted :Text);
  unmountSnapshot @17 (target :Text) -> ();

  # Has the volume mounted at `target` return to its newest snapshot, `name`, as FileSystem.revert
  # does, or with an empty name takes that back. A volume the system can let go of is withdrawn and
  # mounted again at once, reverted, which open files on it see as a removed volume; the user
  # volume waits for the next start, which `restart` says. See services/storage.md#reverting.
  revert @18 (target :Text, name :Text) -> (restart :Bool);

  # A stream of the snapshot `name` of the volume mounted at `target`, since `from` if not empty, as
  # FileSystem.send makes it. Only a caller given `vfs:snapshot` may ask, since a stream holds
  # every file of the volume; kAccessDenied for any other.
  send @19 (target :Text, name :Text, from :Text) ->
      (stream :UInt32 $Rpc.handle(channel) $Rpc.speaks("Stream"));

  # Receives the stream read from `stream` into the volume mounted at `target`, as FileSystem.receive
  # does, which makes it a replica, and answers the snapshot it ends in. The volume is withdrawn and
  # mounted again once the stream is taken, whether or not it ends whole, which open files on it see
  # as a removed volume. Only a caller given `vfs:snapshot` may ask; kAccessDenied for any other, and
  # for the system and user volumes. See services/storage.md#sending-and-receiving.
  receive @20 (target :Text, stream :UInt32 $Rpc.handle(channel) $Rpc.speaks("Stream")) ->
      (snapshot :Text);

  # Marks the volume mounted at `target`, /User or under /Volumes, as a user volume, which the namespace may
  # choose as the user volume at boot without user= naming it, or no longer one, as
  # FileSystem.setUserVolume does; `userVolume` in the mount table says which it is. Nothing changes
  # until the next boot: /User stays as it is. Only a caller given `vfs:boot` may ask, since what
  # the next boot mounts at /User is the boot configuration's to say, as user= is; kAccessDenied for
  # any other. kNotFound if no volume is mounted there, and kNoCall for a volume whose format has no
  # such mark or that it would not write: sealed, a snapshot, a replica, locked or read-only. See
  # services/storage.md#marking-a-user-volume.
  setUserVolume @21 (target :Text, userVolume :Bool) -> ();

  # Whether the boot waits for a person to choose or unlock the user volume, and the volumes they
  # may make it, answered at once when `seen` is not the current generation, and otherwise when
  # either changes. `volumes` is every volume marked as a user volume and any user= names, as they
  # come and go, while the choice is open, which it is until one is at /User; and after that, a
  # locked user volume alone, such as one attached since. The Loader holds the initial program while
  # `waiting`, and the lock screen shows them. Only the Loader and a caller given `vfs:unlock` may
  # ask; kAccessDenied for any other. See services/storage.md#the-system-and-user-volumes.
  userVolumes @22 (seen :UInt32) ->
      (generation :UInt32, waiting :Bool, volumes :List(UserVolume));

  # Makes the volume mounted at `target`, one userVolumes lists, the user volume for this boot,
  # answering once it has moved to /User, or for a locked one, at once, the volume moving when unlock
  # gives it its key; until then another may be chosen. kNotFound for a volume that is not listed,
  # kNotReady if nothing waits for a choice, and kUnexpected if the volume could not be written,
  # which leaves the choice open. Only a caller given `vfs:unlock` may ask, as for unlock.
  chooseUser @23 (target :Text) -> ();

  # Gives the volume mounted at `target`, /User or under /Volumes, another label, or none if it is empty, as
  # FileSystem.setLabel does, and answers it as the volume keeps it. The mount table has it at once.
  # The mount point keeps its name, through which files may be open, until the volume is next
  # mounted. Only a caller that sees the whole namespace may ask, and of a boot partition only one
  # given `vfs:boot`; kAccessDenied for any other. kNotFound if no volume is mounted there, kInvalid
  # for a label its format cannot hold, kNoMemory if it has no room for one, and kNoCall for a
  # volume whose label cannot change or that it would not write: sealed, a snapshot, a replica,
  # locked or read-only. See services/storage.md#changing-a-label.
  setLabel @24 (target :Text, label :Text) -> (label :Text);

  # The system volumes that are not the running one: another build's, such as the one kept to fall
  # back to, or another copy of this one. They have no place in the tree, so `mounts` does not list
  # them, and an install tells what each slot holds by these. Only a caller that sees the whole
  # namespace may ask; kAccessDenied for any other. See
  # services/storage.md#the-system-and-user-volumes.
  spareSystems @25 () -> (systems :List(SpareSystem));

  # Reads the whole of the spare system volume `source` and checks it against the seal it claims, as
  # a boot from it would, letting go of it again. kBadFormat if it does not match, and kNotFound for
  # a source spareSystems does not list. Asked as spareSystems is.
  verifySystem @26 (source :Text) -> ();

  # The label of the volume this boot uses as the user volume, which the user name is made of,
  # answered at once when `seen` is not the current generation, and otherwise once it changes: when
  # a volume first goes to /User, and when that volume is given another label. `chosen` is false
  # until one has gone there. One removed since keeps its label here, since /User waits for it to
  # return. Any caller may ask, since every program reads the user name. See
  # services/storage.md#the-user-name.
  userLabel @27 (seen :UInt32) -> (generation :UInt32, chosen :Bool, label :Text);

  # Writes back every volume on the disk that holds the one mounted at `target`, and withdraws them,
  # after which the disk can be removed. They are not mounted again until the disk returns. What is
  # open on them answers kCanceled from then on, as when a disk is pulled, so without `force`, a disk
  # programs are writing to is left as it is and `writing` is the paths of what they write, an empty
  # text for a file with no name; it is empty once the disk was ejected.
  #
  # kBusy for the disk that holds the running system or the user volume, and kUnexpected if something
  # could not be written, which leaves mounted every volume not already written whole. kNotFound if
  # no volume of a disk is mounted there. Only a caller that sees the whole namespace may ask;
  # kAccessDenied for any other. See services/storage.md#ejecting-a-disk.
  eject @28 (target :Text, force :Bool) -> (writing :List(Text));
}

# A system volume that is not the running one, as Vfs.spareSystems lists it, with what the mount
# table says of a mounted volume.
struct SpareSystem {
  source @0 :Text;
  format @1 :Text;
  label @2 :Text;
  identifier @3 :Text;
  seal @4 :Text;
}

# A volume a person may make the user volume, as Vfs.userVolumes lists it, with what tells it from
# the others.
struct UserVolume {
  # Where it is mounted, and its label, as in the mount table.
  target @0 :Text;
  label @1 :Text;

  # What kind of device it is on, as a mount point's name says it: "SSD", "SATA", "USB", "Virtual" or
  # "RAM disk", empty for a kind it cannot say; what that device calls itself, empty for one with no
  # name; and how large the volume's partition is, in bytes.
  medium @2 :Text;
  model @3 :Text;
  size @4 :UInt64;

  # Whether it is encrypted and waits for its key.
  locked @5 :Bool;

  # Whether it came with the system: on the disk the system was read from, or on a RAM disk as the
  # system is.
  booted @6 :Bool;

  # Whether it is the one to start at: the one user= names or the person last chose, or else one that
  # came with the system.
  suggested @7 :Bool;
}

# One snapshot, as Vfs.snapshots lists it; see Snapshot in services/filesystem.capnp, whose name
# a program reading both schemas would see twice.
struct VolumeSnapshot {
  name @0 :Text;
  time @1 :UInt64;
  generation @2 :UInt64;
  heldBlocks @3 :UInt64;
  mounted @4 :Bool;
  reverting @5 :Bool;
  uuid @6 :Data;
  received @7 :Bool;
}

# One mount, as the namespace made it.
struct Mount {
  # The absolute path of the mount: "/Desktop", "/User", "/Volumes/Work". A link such as /Home is
  # not a mount and is not listed; it is a second name for a place, not a second mount.
  target @0 :Text;

  # The mounted source, as the partition layer names it in services/volumes/volume.capnp, or, for a
  # mount with no volume, the name its service gives it: "tmpfs" for /tmp, "dev" for /dev and "etc"
  # for /etc.
  source @1 :Text;

  # The format's name, shown to users, and the name of the service that serves it, for reopening.
  format @2 :Text;
  service @3 :Text;

  # The device identity a path walk carries: the st_dev half of stat()'s identity.
  device @4 :UInt64;

  # Whether it is read-only to the caller. The namespace decides this, not the volume: /Desktop is
  # the running install, and a system that can overwrite the binaries it is executing is one bad
  # program away from not booting; and a boot partition (`boot`) is read only to a caller not given
  # vfs:boot.
  readOnly @5 :Bool;

  # The volume's label, which the mount point was named after. The two can differ, since a second
  # volume with the same label gets a numbered name but keeps its label.
  label @6 :Text;

  # The stable identity the boot configuration uses for volumes. Not a display name; it does not
  # change when the label does.
  identifier @7 :Text;

  # The digest a sealed volume claims, in hexadecimal, as the probe reported it; empty if the volume
  # is not sealed. Only the system volume at /Desktop is, with the seal the boot archive names. See
  # services/storage.md.
  seal @8 :Text;

  # Whether the volume is encrypted and waits for its key, which Vfs.unlock gives it. A locked
  # volume's mount point opens nothing until then, failing with kAccessDenied.
  locked @9 :Bool;

  # Whether it is the user volume: the one at /User, or, if it is encrypted, the one under /Volumes
  # that moves there once it is unlocked. See services/storage.md#the-system-and-user-volumes.
  user @10 :Bool;

  # For a snapshot mounted as a volume (Vfs.mountSnapshot), its name, and the target of the volume
  # it is a snapshot of; empty for any other mount.
  snapshot @11 :Text;
  snapshotOf @12 :Text;

  # Whether it is on an EFI system partition, which holds what the machine starts: such a mount is
  # read only to a caller not given vfs:boot, and `readOnly` says so. See
  # services/files.md#boot-partitions.
  boot @13 :Bool;

  # Whether the volume is marked as one made to hold a person's files, which the namespace may
  # choose as the user volume at boot without user= naming it: one of the candidates
  # services/storage.md#the-system-and-user-volumes describes, as its format reported it, or as
  # Vfs.setUserVolume has marked it since.
  userVolume @14 :Bool;

  # Whether it is on a removable disk, a USB one, that Vfs.eject would take: one holding neither the
  # running system nor the user volume.
  ejectable @15 :Bool;
}
