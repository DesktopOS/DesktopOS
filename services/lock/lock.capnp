@0x808e4ba5f0362778;

using Rpc = import "/base/rpc/desktop.capnp";

# The Lock service: the lock screen, and the person's password, which it keeps in the user volume's
# key area. A program reaches it as the `lock` service; `lock:power` is Power's, for the calls around
# sleeping. See services/lock.md.
interface Lock {
  # Locks the session now, as Super+L does. The lock screen asks for the password, or with none set,
  # for Enter.
  lock @0 () -> ();

  # Sets the person's password, or changes it, on the trusted path: the trusted window asks for the
  # current one, if there is one, and the new one twice, and for a first password shows the
  # recovery key once. Answers once the person has. kCanceled if they cancel, kBusy if the trusted
  # window is in use, and kNotFound without a user volume to keep it on.
  setPassword @1 () -> ();

  # Power's, before the machine sleeps: covers the session, answering once it is, so nothing of it
  # shows on waking. kAccessDenied without `lock:power`.
  sleeping @2 () -> ();

  # Power's, once the machine has woken: uncovers the session, unless it was locked before it
  # slept or no input came for system.lock.idle minutes of wall-clock time, sleep included, when
  # the lock screen asks for the password. kAccessDenied without `lock:power`.
  woke @3 () -> ();
}
