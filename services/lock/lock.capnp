@0x808e4ba5f0362778;

using Rpc = import "/base/rpc/desktop.capnp";

# What Lock.convert does to the user volume.
enum VolumeConversion {
  encrypt @0;
  decrypt @1;
  rekey @2;
}

# The Lock service: the lock screen, and the person's password, which it keeps in the user volume's
# key area. A program reaches it as the `lock` service; `lock:power` is Power's, for the calls around
# sleeping. See services/lock.md.
interface Lock {
  # Locks the session now, as Super+L does. The lock screen asks for the password, or with none set,
  # for Enter.
  lock @0 () -> ();

  # Sets the person's password, or changes it, on the trusted path: the trusted window asks for the
  # current one, if there is one, and the new one twice, and for a first password shows the
  # recovery key once. The new password is sealed to the machine's TPM where it has one. Answers
  # once the person has. kCanceled if they cancel, kBusy if the trusted window is in use, and
  # kNotFound without a user volume to keep it on. kRemote from a remote session, whose person is
  # elsewhere. See services/lock.md#the-tpm.
  setPassword @1 () -> ();

  # Power's, before the machine sleeps: covers the session, answering once it is, so nothing of it
  # shows on waking. kAccessDenied without `lock:power`.
  sleeping @2 () -> ();

  # Power's, once the machine has woken: uncovers the session, unless it was locked before it
  # slept or no input came for system.lock.idle minutes of wall-clock time, sleep included, when
  # the lock screen asks for the password. kAccessDenied without `lock:power`.
  woke @3 () -> ();

  # Encrypts the user volume in place, decrypts it, or gives it a new key, on the trusted path: the
  # trusted window asks for the person's password, or to encrypt with none set yet, for a new one
  # twice, and then shows the recovery key once. The conversion goes on in the background, as
  # Vfs.encryption reports, and once it has finished, the key it left goes from the key area.
  # Answers once it has started. kCanceled if the person cancels, kBusy if the trusted window is in
  # use or the volume is converting already, kExists if it is already as asked, and kNotFound
  # without a user volume. kRemote from a remote session. See
  # services/lock.md#encrypting-the-user-volume.
  convert @4 (conversion :VolumeConversion) -> ();

  # KeyAgent's (`lock:keys`): the key its store is encrypted under, derived from the person's key,
  # answered once the person has typed the password since LockScreen started, at boot or at the lock
  # screen, or set a first one. It waits until then, however long. kNotFound without a user volume.
  # kAccessDenied without `lock:keys`. See services/keys.md#the-store.
  storeKey @5 () -> (key :Data);
}
