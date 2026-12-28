# Locking the session

The session locks on Super+L, from the launcher's Power menu, with `lock`, after
`system.lock.idle` minutes without input, and around sleep. A locked session shows nothing of
itself until the person's password is typed, or, with none set, until Enter is pressed. At boot,
before the session starts, the lock screen is also where an [encrypted](storage.md#encryption) user
volume is unlocked and where the person [chooses](#unlocking-at-boot) between several. On a machine with a TPM the password is sealed to it ([The TPM](#the-tpm)). The plan
this is the second, third and sixth phases of, and what follows them, is
[encryption-proposal.md](encryption-proposal.md#the-lock-screen).

## The compositor's half

The compositor keeps the session locked ([windows.md](windows.md#the-locked-session)): every
window but the lock screen's is hidden from every output, which shows its wallpaper, the pointer
and keyboard reach nothing else, and its shortcuts do nothing. It stays locked until it is asked to
unlock, whether or not a lock screen is open, so a Lock service that ends leaves the session
covered. Super+L locks it without asking anyone. `Compositor.lock`, `unlock` and `locked`, and the
`lock` window role, need `windows:lock`, which only LockScreen and the suite declare.

## The Lock service

[service.cpp](lock/service.cpp) is the program LockScreen, which provides the `lock` service and
starts at boot ([lockscreen.json](lock/lockscreen.json)). From its first connection, the Loader's
at boot, and not before, since opening anything earlier deadlocks with the Loader, it follows
`Compositor.locked`, and
whenever the session locks it opens the lock screen. A wrong password waits a second before the
next is taken, twice as long after each one more, up to 30 s. The right one, or Enter without a
password, unlocks the session.

### The lock screen

The lock screen is one window over the wallpaper, drawn as the launcher is, in the [HUD
look](../library/ui/style.md#hud-surfaces) with the launcher's rows, in the system's appearance
until `/User` is there. From the top:

- **At boot, the volumes** the session can start with, when the boot [waits for
  one](#unlocking-at-boot): a row each, the label over what tells it from another with the same
  label. That is what its disk calls itself, or the kind of disk where it has no name, then the size
  of its partition, and whether it is encrypted and on the system's disk. Six show at once, and the
  list scrolls past that.
- **The password field** and Unlock, the default button; or with no password to type, the button
  alone, which says Start at boot. A line below says what went wrong.
- **Use the Recovery Key**, which has the field take that instead, where there is a password.
- **Restart and Shut Down**, icon buttons, which ask Power ([power.md](power.md#requesting-a-stop))
  at once, without confirming.

Up and Down choose a volume, Enter answers for the one chosen, and Escape does nothing. The display
goes dark and the machine sleeps sooner while the session is locked, after
`system.power.idleWhileLocked` minutes without input ([windows.md](windows.md#display-blanking),
[power.md](power.md#sleeping-when-idle)).

A [toast](status.md#the-toast) shows over the lock screen, at the top right, naming the program and
what kind of thing it is, with Dismiss. The keyboard stays with the lock screen.

The [trusted](windows.md#the-trusted-path) windows that set a password or convert a volume are the
application look's, as Policy's sheets are.

### Its calls

[lock.capnp](lock/lock.capnp):

- **`lock`** locks the session now. `lock` with no command asks it, and so does the launcher's
  Lock item. Full access holds the `lock` service, so a shell can lock the screen.
- **`setPassword`** sets or changes the password on the [trusted
  path](windows.md#the-trusted-path): the trusted window asks for the current password, if there
  is one, then the new one twice. A first password also makes a recovery key, which the window
  shows once until Done. `lock password` asks it. A program that may open the service may ask, but
  only the person can answer, and only with the current password. A [remote
  session](../library/loader.md#remote-sessions) may not ask, here or of `convert`.
- **`storeKey`** is KeyAgent's (`lock:keys`): the key its store is encrypted under, as
  [The key store](#the-key-store) describes.
- **`convert`** encrypts, decrypts or gives the user volume a new key, on the trusted path, as
  [Encrypting the user volume](#encrypting-the-user-volume) describes. The Settings window's
  [Encryption page](../apps/settings/README.md#encryption) asks it.
- **`sleeping`** and **`woke`** are Power's (`lock:power`), described under [Sleeping](#sleeping).

### The person's record

The password is the password slot of the user volume's [key area](storage.md#the-key-area), read
and written through `Vfs.keyArea` and `Vfs.setKeyArea` (`vfs:unlock`), whether or not the volume is
encrypted. A first password makes the record: a random 256-bit key, the person's key, wrapped
under the password and under a new recovery key ([slots.cpp](lock/slots.cpp)), the password's slot
sealed to the machine's TPM where it has one. Changing the password writes a new password slot over
the same key and keeps the rest. Checking a password runs Argon2id at 256 MB on LockScreen's one
thread, so its windows do not draw for the fraction of a second that takes. Without a user volume (`user=none`), there is no record, and so no password:
`setPassword` fails with `kNotFound` and the lock screen takes Enter.

### Unlocking at boot

The boot waits for the person when the user volume is encrypted, and when [more than one volume
could be it](storage.md#the-system-and-user-volumes). `/User` and `/Home` are absent until then.
`Vfs.userVolumes` ([vfs.capnp](vfs/vfs.capnp)) answers whether it waits and lists the volumes it can
go on with, and answers again as they come and go:

- **The Loader** holds the initial program while it waits, so the session starts with the person's
  settings rather than the system's, and logs once that it does.
- **LockScreen** asks when it starts, at boot, and if the boot waits, locks the session, which has no
  windows yet; opening the compositor starts it. The lock screen then lists the volumes, with one
  selected: the one `user=` names, or else the first on the system's disk, or else the first.

Choosing a volume in the clear with no password, by clicking its row or with Enter, starts the
session with it. Any other asks for its password, or its recovery key: a locked one, and one in the
clear whose record has a password, for the [key store](#the-key-store). What is typed is tried
against the selected volume's own key area, which is that person's record, through the TPM where its
password is sealed to one. Then `Vfs.chooseUser` makes the volume the user volume, and a locked one's
keys go to `Vfs.unlock`, oldest generation first. The VFS moves it to `/User`, the
session is unlocked, and the Loader starts the initial program. Until it does, another can be
chosen, so a wrong password for one leaves the rest to choose from. A wrong password or recovery key
waits as at the lock screen, whichever volume it was for.

A volume attached while the lock screen waits joins the list, and one removed leaves it. With none
left, the boot waits for one to be attached. A volume that was unlocked but cannot be written leaves
the others to choose from, or with no other, the session starts without `/User`.

A single user volume in the clear, marked or named by `user=`, starts the session without any of
this. When its record has a password the session locks at boot as well, also for the key store, and
the Loader starts it behind the cover. Without a user volume, `user=none`, nothing is asked.

The keyboard layout is the system's, US English: the record does not yet name the person's, which
the lock screen would need to use theirs. `system.power.idleWhileLocked` is the system's as well,
since the person's is on the volume.

### The TPM

On a machine with a TPM ([drivers/tpm.md](../drivers/tpm.md)), the password slot is sealed to it,
so a copy of the disk gives nothing to guess against, even to someone who knows the password, and
the password can be guessed only on that machine, at the TPM's pace. The slot keeps what the TPM
sealed, a random 256-bit secret, under an auth value derived from the password as Argon2id stretched
it, and wraps the person's key under HKDF-SHA256 of the stretched password salted with that secret
([slots.cpp](lock/slots.cpp)). Opening it takes Argon2id, then the TPM unsealing the secret for the
auth value, then the slot.

- **The TPM's side** ([tpm.cpp](lock/tpm.cpp)). Each seal or unseal makes the storage root key
  afresh from the owner hierarchy, an ECC P-256 key from the TCG's template, so nothing is kept in
  the TPM; the slot keeps the key's name, and unsealing refuses a TPM whose key has another. The
  secret is a keyed-hash data object fixed to the TPM, which takes its auth value through an HMAC
  session salted by ECDH with that key, its parameters encrypted with AES-128-CFB both ways, so
  neither the auth value nor the secret crosses a discrete TPM's bus in the clear. The object is not
  `noDA`, so each wrong password counts toward the TPM's dictionary-attack lockout. Lock opens the
  TPM for each seal or unseal, and the driver flushes what it left once it closes.
- **When the password is sealed.** A password set, changed, or chosen to encrypt with is sealed to
  the TPM the machine has. A slot of the password alone, which `mkdesktopfs --encrypt` writes and a
  machine without a TPM keeps, is sealed the first time the password opens it on a machine with one.
  The TPM has to unseal the secret again before the slot is written. Without a TPM, or with one that
  does not seal, such as one whose owner hierarchy has a password, the slot stays the password's
  alone, and the log says why.
- **The lock screen**, once a password has opened the record since LockScreen started, compares what
  is typed with a check kept from it, HKDF-SHA256 of the stretched password, in constant time,
  needing neither the TPM nor the disk, so mistyping it there counts toward nothing. At boot, and
  after LockScreen restarts, the TPM is asked, and its driver waited for up to ten seconds.
- **What it says.** A wrong password, with three or fewer left before the TPM's lockout, says how
  many are left; the lockout says how many minutes until the TPM takes another, from its interval.
  A TPM that is not there, one whose storage root key is another (cleared, replaced, or another
  machine's), and one whose owner hierarchy has a password each leave the recovery key.
- **After the recovery key**, which opens the record without the TPM, the trusted window asks for a
  password to use from then on, twice, as for a first password, and seals it to the TPM the machine
  has; canceling keeps the slot there was. So a TPM cleared or replaced, or a password forgotten,
  costs the recovery key once.

The lockout is the TPM's: how many wrong passwords it takes, and how long it takes to forget one,
are set through its lockout hierarchy, and Lock leaves them as they are. swtpm takes three.

The `lock` command and the host tools cannot reach the TPM, so they refuse a sealed slot and take
the recovery key ([storage.md](storage.md#the-key-area)); `lock status` says which volumes' passwords
are sealed.

### The key store

Once a password or the recovery key typed at the lock screen, at boot or after, has opened the
person's record, or a first password has made it, LockScreen keeps the person's key in memory for as
long as it runs, and answers `storeKey` with the key derived from it for KeyAgent's store
(HKDF-SHA256, `storeKey` in [slots.cpp](lock/slots.cpp)); until then the call waits, however long.
So with a password set the session locks at boot even with the user volume in the clear: the
Loader starts the session behind the cover, and the password typed then opens the key store. A
LockScreen that restarts has lost the key, and locks the session first, so the next password typed
gives it again. [keys.md](keys.md#the-store) describes what KeyAgent does with it.

### Encrypting the user volume

`Lock.convert` [converts](storage.md#converting) the user volume in place: encrypts it, decrypts it,
or gives it a new key. The trusted window asks for the password, or to encrypt with none set yet,
for a new one twice, as `setPassword` does for a first password, and then shows the recovery key
once. With the person's key it adds a volume slot for a new generation to the record, writes the
record, and asks `Vfs.convert`; decrypting adds nothing. It answers once the conversion has
started, which goes on in the background.

LockScreen then asks `Vfs.encryption` every ten seconds until the conversion has finished, and drops
from the record the slots of generations the volume is no longer under. It does the same once the
user volume is unlocked at boot, which goes on with a conversion a stop interrupted, so a stop part
way leaves no key behind. A decrypted volume keeps the slot of the key it had, as
[storage.md](storage.md#the-key-area) explains.

### Locking when idle

Every 15 seconds LockScreen asks `Compositor.idle`, and locks the session once there has been no
input for `system.lock.idle` minutes ([settings.json](lock/settings.json)): 240 by default, apart
from the display's blanking and the machine's sleeping, and 0 to lock only when asked. It also
notes when the last input came by the wall clock, which sleeping does not stop.

### Sleeping

Power asks LockScreen to cover the session before it flushes the volumes and suspends the devices
(`sleeping`), which locks the session without opening the lock screen, and tells it when the
machine has woken, or failed to sleep (`woke`). It then uncovers the session at once, unless the
session was locked before the machine slept or the last input was `system.lock.idle` minutes or
more ago by the wall clock, sleep included; then it opens the lock screen. A display that was dark
when the machine slept shows nothing until it lights again, by which time the compositor has drawn
the cover; one that was lit may show its last frame of the session until the first after waking.

## Testing

`useKeySlots` in [lock.cpp](../apps/testsuite/lock.cpp) checks the record: made under a password,
opened by it and by the recovery key and by nothing else, kept whole when the password changes,
and a changed slot refused; and a slot sealed to a TPM, refused by the plain functions, opened in
steps with the TPM's secret and not another's, and made the password's alone again. With
`tools/run.py --tpm`, `useTpm` ([tpm.cpp](../apps/testsuite/tpm.cpp)) goes on to seal and unseal
through the TPM ([drivers/tpm.md](../drivers/tpm.md#under-qemu)), a password slot included. `useLockedSession` opens a lock window while the session is unlocked,
which stays hidden, locks the session, sees the suite's other window hidden and the lock window
focused, refuses a second lock window, and unlocks it, which gives the other window back its
focus. LockScreen then finds the lock window taken and shows none of its own. `useUserVolumes` checks
that a running session waits for no user volume and that `Vfs.chooseUser` refuses then; which volumes
the boot asks about is tested on the build machine ([uservolume_test.cpp](vfs/uservolume_test.cpp)).

The `locked` [golden image](../tools/drive/README.md) is the lock screen with no password set,
from Super+L, and pressing Enter brings back the session the `launcher` image shows. The `unlock`
image is the lock screen at boot, from `tools/drive.py run aarch64 --fresh --encrypt "correct
horse" tools/drive/encrypted.json`, which encrypts the data volume, types the password and sees the
desktop the `desktop` image shows. The suite cannot reach the lock screen, which is the point of
it, and a test run boots with its data volume in the clear.

Choosing between volumes was tried on 2026-12-06 with `tools/drive.py` on an aarch64 production
machine, whose `--volume` attaches a volume's image as another drive: the build's data volume beside
one in the clear and one encrypted, made with `tools/mkdesktopfs.py --user-volume
--partition-offset 1048576`. Clicking the one in the clear started the session with it; the
encrypted one, reached with the arrow keys, refused a wrong password, took the right one, and on
another boot its recovery key, after which a new password was asked for. `user=` naming the one in
the clear started the session with no lock screen, and naming the encrypted one selected it with the
others listed. A USB drive attached and removed while the lock screen waited joined the list and
left it, and the display went dark after a minute without input. Nothing here has run on a laptop.

Converting the user volume from the Encryption page was tried on 2026-11-24 with `tools/drive.py`
on an aarch64 production machine started `--fresh`: Encrypt set a password and showed the recovery
key, the next boot asked for that password, New Key gave the volume a new key and dropped the first
key's slot, and Decrypt left a volume the boot after did not ask for. The volume is small, so each
finished within a second, and the page's progress was not seen.

The [key store](#the-key-store) was tried the same way the same day, on a volume in the clear: a key
made with `keys generate` and no password set, `lock password` setting one, after which KeyAgent
wrote the store encrypted, as `tools/mkdesktopfs.py --read` showed on the image; the next boot
locked the session, and after the password `keys` listed the key. The suite boots with no password,
so its store stays in the clear.

The TPM was tried on 2026-11-27 with `tools/drive.py --tpm` on an aarch64 production machine, from a
data volume encrypted by `tools/mkdesktopfs.py`: the password opened it and sealed the slot to the
TPM, which `mkdesktopfs.py --check` then refused for the password; the next boot took a wrong
password ("Wrong password. 2 more and the TPM locks out.") and then the right one through the TPM; Super+L
and a wrong password at the lock screen said only that it was wrong. Booted without a TPM, the
password was refused for want of one, the recovery key opened the volume, and the password set
again then was sealed to the TPM at the next boot that had one.
