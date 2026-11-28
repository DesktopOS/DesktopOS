# Volume encryption (proposal)

This is a proposal, of which the [first six phases](#phases) are built: encrypted volumes and
converting them in place ([storage.md](storage.md#encryption)), the lock screen, an encrypted user
volume unlocked at boot and converted from Settings ([lock.md](lock.md)), the key store under its
own key ([keys.md](keys.md#the-store)), and the password sealed to the TPM
([lock.md](lock.md#the-tpm)). It plans encrypting the user volume and others under the person's
password, with the machine's TPM where it has one, and the lock screen that takes the password. It builds on
[storage.md](storage.md) for desktopfs and the system and user volumes, [keys.md](keys.md) for the
key store, and [security.md](../security.md) for the trusted path. What it needs on the volume is
part of [desktopfs version 3](desktopfs-format-proposal.md).

## In brief

- **Whole volumes, every block.** Desktopfs encrypts everything it writes, file contents and every
  structure of its own, under one key per volume, with AES-256-XTS. Only the superblock and a small
  key area are in the clear.
- **In the format, not beneath it.** The encryption is desktopfs's own rather than a layer under the
  file system, because copy-on-write then makes encrypting, decrypting and changing the key of a
  volume in use ordinary rewrites, each made durable by a commit like any other.
- **One password.** The lock screen's password unlocks the user volume at boot, on an unlock screen
  on the [trusted path](../security.md#policy-and-the-trusted-path), before the session starts. The
  same password unlocks the screen afterward.
- **The machine as well, where there is a TPM.** The volume then needs both the password and that
  machine's TPM, and the TPM limits how fast the password can be guessed. A recovery key opens the
  volume without either.
- **Optional and reversible.** Encryption is turned on and off in place, in the background, while
  the machine is used. A Settings page and a command set it up, password and recovery key included.
- **The key store gets a key of its own** from the same unlock, so it is encrypted whenever a
  password is set, whether or not the volume is.
- **The cost** is one pass of AES over each block read from or written to an encrypted volume, in
  DesktopFs's process, with no extra I/O.

## What it protects

[security.md](../security.md#threat-model) leaves physical access beyond a lock screen out of scope.
Encryption brings two cases in:

- **A machine or disk taken while off.** Its user volume cannot be read, whether by booting another
  system on the machine, such as the Linux beside DesktopOS on the laptop, or with the disk in
  another machine. With a TPM, the disk alone cannot be read even by someone who knows the
  password, and the password cannot be guessed anywhere but on that machine.
- **Changes made to a volume while off.** Someone who writes to an encrypted volume can spoil
  blocks, which the format's checksums then refuse, but cannot choose what it holds
  ([Integrity](#integrity)). That matters more here than on most systems, since what the user volume
  holds overrides system programs and fonts ([storage.md](storage.md#what-the-user-volume-adds)).

Still out of scope:

- **A machine taken running or asleep.** Its keys are in memory, as on Windows, macOS and Linux by
  default; the lock screen and the [IOMMU](../kernel/iommu.md) are what stand in the way.
- **Tampering with the machine and giving it back.** The boot files and the system volume are
  neither encrypted nor authenticated, so a changed boot chain could ask for the password itself.
  That needs a verified boot chain, not encryption ([Later](#later)).
- **Putting back an earlier copy** of a whole volume.
- **A compromised running system.** The kernel, DesktopFs, Lock and KeyAgent hold keys.
- **What a solid-state disk kept.** Encrypting a volume in place leaves what it held in the clear in
  flash the drive has not yet erased, which neither discarding nor overwriting reaches.

## Volume or file encryption

There are three places to encrypt:

| | Per file | A layer beneath the format | The format, every block |
|---|---|---|---|
| Examples | Linux's fscrypt, Android, APFS's per-file keys | BitLocker, LUKS on dm-crypt | ZFS, bcachefs, APFS's metadata |
| Hidden | Contents and names, but not sizes, times, modes or the tree | Everything | Everything the format does not leave in the clear |
| Keys | One per file or directory | One per volume | One per volume |
| Formats | One | Any | One |
| Encrypting a volume in use | File by file | A re-encryption pass beneath the format that journals what it rewrites | The rewrites the format already makes |
| Authentication | None | None, unless dm-integrity is added, at a large cost | Possible, in the format's pointers |

Per-file keys earn their cost where some files must be readable before anyone unlocks the machine,
or where several people share it: Android's alarms and calls before the first unlock, and each
user's directory. DesktopOS has one person, and nothing needs the user volume before that person
unlocks it. Per-file keys would leave sizes, times and the directory tree in the clear, and would
take keys through every file operation. So encrypt the volume, not the files.

Of the two whole-volume designs, the layer beneath the format is the conventional one, and it would
encrypt any format, FAT included. It is not proposed because of what turning encryption on and off
costs it. A layer beneath the format cannot tell a used block from a free one or move anything, so
it rewrites every block where it lies, and a block half rewritten when the power fails is lost
unless it was journaled first, as LUKS2 does. It also needs room for its header that the format
does not use, which an existing volume does not have. Desktopfs never overwrites a block a
checkpoint names: a change goes to a new block that a commit then publishes. So encrypting in
desktopfs makes turning encryption on, off or to a new key a rewrite of what the volume holds,
published commit by commit and safe at any instant by the rules every other write follows. The
pointers that already carry checksums can carry which key a block is under, and later a MAC. What
is given up is FAT, whose purpose is to be read by other systems, which an encrypted FAT volume
would not be.

## What other systems do

**Windows.** BitLocker is a filter driver beneath NTFS that encrypts the whole volume, with
XTS-AES-128 by default since Windows 10 1511 and XTS-AES-256 as an option. A volume master key
wraps the volume's key, and *protectors* each wrap the master key: the TPM alone, the TPM with a PIN
or a USB key, a 48-digit recovery password, a password for data volumes, and *auto-unlock*, which
keeps a data volume's key on the system volume. The usual protector is the TPM alone, so the machine
boots without asking anything and the Windows password guards only the running system. Public
demonstrations have read the key off a discrete TPM's bus in under a minute, which a PIN prevents.
Windows 11 encrypts the system volume by itself on most PCs once the person signs in with a
Microsoft account, which keeps the recovery password. Encryption is turned on and off in place, in
the background, over the whole volume or only the space in use. Firmware updates *suspend*
BitLocker, leaving the key in the clear on the disk until the next boot. Separately, DPAPI encrypts
each person's secrets under a key derived from their password. Nothing is authenticated. BitLocker
once deferred to drives' own encryption, and stopped by default in 2019 after flaws in it were
published.

**macOS.** FileVault is APFS's own encryption, covering file contents and the file system's
metadata. On Apple silicon and T2 Macs the internal disk is always encrypted, by an AES engine in
the path to storage whose keys the Secure Enclave keeps from the main processor. With FileVault
off, the volume's key is protected by the hardware alone, so turning FileVault on only wraps it
under the person's password as well, at once, without rewriting anything. Older Macs encrypt in
place in the background. One password unlocks the disk at startup and logs the person in, and the
Secure Enclave slows repeated guesses. A recovery key of 24 characters, or the person's iCloud
account, opens it otherwise, and `fdesetup authrestart` restarts for an update without asking
again. The system volume is not secret but *signed*: a hash tree over it is checked against
Apple's signature as it is read.

**Linux.** dm-crypt encrypts a block device beneath any file system, usually under a LUKS2 header
whose key slots each wrap the volume key under a passphrase run through Argon2id, with AES-256-XTS
by default. Most distributions ask for that passphrase at boot, apart from the login password.
`systemd-cryptenroll` adds TPM2 slots, with or without a PIN and bound to measurements of the boot
chain, and recovery keys; binding to a boot chain that updates needs its measurements either signed
or predicted (`systemd-pcrlock`). `cryptsetup reencrypt` turns encryption on, off or to a new key in
place, journaling what it rewrites. Discards are refused unless asked for, since they show which
blocks are free. `cryptsetup luksSuspend` forgets a key and holds I/O until the key is given again.
Adiantum stands in for AES on processors without AES instructions. fscrypt encrypts per directory
on ext4 and f2fs, and is what Android uses. ZFS and bcachefs encrypt in the file system, with each
block's MAC in the pointer to it.

| | Windows | macOS | Linux | Proposed |
|---|---|---|---|---|
| Where | Beneath the file system | In the file system | Beneath it (dm-crypt), or per directory (fscrypt) | In desktopfs |
| Cipher | AES-XTS, 128-bit by default | AES-XTS, in hardware | AES-256-XTS | AES-256-XTS |
| The login password in the key | Not by default | Yes | A separate passphrase by default | Yes |
| Hardware | TPM | Secure Enclave | TPM, if enrolled | TPM, where present |
| Guesses limited by | TPM, with a PIN | Secure Enclave | TPM, with a PIN | TPM |
| Recovery | 48-digit password | 24 characters, or iCloud | A passphrase or recovery key | A recovery key |
| On and off | In place, in the background | Instant on Apple silicon, else in place | In place | In place, in the background |
| Authenticated | No | The system volume is signed | Optionally, at a cost | Checksums now, a MAC later |

This proposal takes from macOS one password for the disk and the screen, and the keyboard layout
known before unlock; from Windows protectors around a volume key, the recovery password and
auto-unlock for other volumes; and from Linux Argon2id key slots and TPM slots that need a PIN. It
leaves the TPM alone as the default, a boot passphrase apart from the login, binding to
measurements of a boot chain that updates most days, and drives' own encryption.

## Design

### What is encrypted

Every block desktopfs writes to an encrypted volume: file data, directory records, link targets,
the object table, the free map, the snapshot table, dead lists, the intent log, and the
checkpoints, apart from the little a mount needs to choose one ([Pointers and
checkpoints](#pointers-and-checkpoints)). Two things stay in the clear:

- **The superblock**, with the format version, size, label and identity, which the namespace needs
  to name the volume before it is unlocked ([Mount point names](storage.md#mount-point-names)).
- **The key area**, with the wrapped keys and what unlocking needs ([The key area](#the-key-area)).

A sealed volume is never encrypted.

### The cipher

AES-256-XTS (IEEE 1619, NIST SP 800-38E), with each 4096-byte block as the unit and its block
number in the volume as the tweak. XTS keeps a block its size, so nothing beside the block records
how it was encrypted beyond its pointer's key generation, and it runs at the speed of the
processor's AES instructions. Its weaknesses are known, and shared with BitLocker, FileVault and
LUKS: a block number written twice with the same contents gives the same ciphertext, so someone
who copies the disk at two times learns which blocks changed and, within a block written again,
which 16-byte pieces; and it authenticates nothing. Copy-on-write means a block number holding
published data is written again only once it has been freed and reused.

AES-256 rather than AES-128 costs about a fifth of the cipher's speed
([Performance](#performance)) for a wider margin; the laptop's measurements can revisit that.

A processor without AES instructions refuses to encrypt: AES in software is slow, and in tables it
leaks through the cache. The Raspberry Pi 4's Cortex-A72 is one. Adiantum is the answer there if it
matters.

The cipher is a small module in the filesystem library over each architecture's AES instructions
(AES-NI, and the ARMv8 Cryptography Extension), checked on the build machine against the IEEE 1619
and NIST CAVP vectors and against OpenSSL's AES-XTS. DesktopFs is in the boot archive
([kernel/boot.md](../kernel/boot.md)), and OpenSSL's libcrypto, 7.2 MB on aarch64, would join it
for one mode. The rest, key derivation, wrapping and the TPM's protocol, is in the Lock service,
which uses OpenSSL as other system services do.

### Where it runs

In DesktopFs's process, as blocks pass between the page cache and the block driver. A fill already
reads into a buffer the driver lends, then moves those pages into the file's pageset
(`pagerSupplyPages`), so it decrypts the buffer in place in between. Writeback already copies dirty
pages into such a buffer (`pagerCollectPages`), so it encrypts the buffer in place before the
transfer, keeping a plaintext copy of what it collected for a write it has to try again. The
format tells a fill which key generation each run is under, as it already tells it where the run
is (`Format::extent`). [Where it is encrypted](storage.md#where-it-is-encrypted) has the details.

A volume's key is in that process alone while the volume is mounted, is never on a disk unwrapped,
and is kept out of crash reports.

Two other places were weighed. The block drivers already copy every transfer, but the keys would
then sit in every storage driver, each parsing what a device sends it. A process between the
format and the driver would add a round trip to every transfer, which `Block.openWindow` exists to
remove ([storage.md](storage.md#block-cache-and-removable-media)).

### Keys

```
password ──Argon2id──► P
                       │  with a TPM, an auth value derived from P lets the TPM unseal T
                       ▼
           password key W = HKDF(P, T), or HKDF(P) without a TPM
recovery key ─HKDF──► R

W or R unwraps the person's key U (256 random bits)
U ──HKDF("volume", salt)──────► unwraps a volume's key V (512 random bits, for AES-256-XTS)
U ──HKDF("key store")──────────► the key store's key, given to KeyAgent
```

- **The person's key, U,** is what the password protects. Changing the password rewraps U alone:
  no volume and no key store changes. The recovery key wraps another copy of U, so it recovers the
  key store along with the user volume.
- **A volume's key, V,** is random, made when the volume is encrypted, and wrapped under a key
  derived from U and a salt kept beside it, rather than the volume's identity, which a stick's
  data volume is given anew ([tools/deploy.py](../tools/deploy.py)). So every volume the person encrypts unlocks when they
  do, as BitLocker's auto-unlock does, with nothing more kept anywhere. A volume that will be used
  on another machine can have a password slot and a recovery key of its own, which wrap V directly.
- **Wrapping** is AES-256-GCM with a random nonce: slots are written rarely, and one that was
  changed fails to unwrap rather than giving a wrong key.
- **Argon2id** (RFC 9106) is tuned to take about a second on the machine that sets the password,
  with up to 1 GiB of memory and four lanes; LUKS2 aims at two seconds within the same limits. The
  parameters go in the slot. On 2026-11-23, Homebrew's OpenSSL 4.1.0 on the Apple M4 Mac mini took
  0.34 s with 256 MiB and 1.44 s with 1 GiB, three passes and four lanes, on the one thread its
  command line runs (`openssl kdf -keylen 32 -kdfopt pass:… -kdfopt hexsalt:… -kdfopt
  memcost:262144 -kdfopt iter:3 -kdfopt lanes:4 ARGON2ID`, and `memcost:1048576`). Lock runs the
  lanes on threads.
- **The recovery key** is 128 random bits, written in groups to type, shown once when encryption is
  turned on.
- **Changing the password does not change V.** Someone who copied the key area earlier and learns
  the old password can still unwrap it. Changing V means rewriting the volume, which
  [Turning encryption on and off](#turning-encryption-on-and-off) also does, and that, not a new
  password, is the remedy for a password or recovery key that leaked.

### The TPM

With a TPM, the password slot holds an object the TPM sealed under its storage root key, which Lock
makes afresh from the owner hierarchy at each use with the standard template, so nothing is kept in
the TPM. The object's auth value is derived from P, and unsealing it gives T. So:

- **The disk alone is useless.** T never leaves the machine's TPM, and W needs it, so a copy of the
  disk gives nothing to guess against, even to someone who knows the password.
- **Guessing is slow.** Each wrong auth value counts against the TPM's dictionary-attack lockout,
  so the password is guessed at the TPM's pace on one machine, not on an attacker's hardware.
- **The bus gives nothing useful away.** The laptop's TPM is a discrete chip: its ACPI tables,
  captured under Linux on 2026-09-27, describe a TPM 2.0 (`MSFT0101`) on the FIFO interface at
  `0xFED40000` (start method 6). A discrete TPM's bus can be watched, as the attacks on BitLocker's
  TPM-only mode did. Lock's sessions are salted with the storage root key and encrypt their
  parameters, so neither the auth value nor T crosses the bus in the clear, and T is only half of W
  in any case.

The policy binds to no measurements at first. Binding to measurements of the boot chain (PCRs)
would keep a changed boot chain from unsealing T, but the laptop boots an unsigned loader with
Secure Boot off, the system updates itself most days, and [falling
back](../kernel/boot.md#falling-back) boots the other slot's files. Each build's measurements
would have to be predicted or signed, and the person would need the recovery key whenever that went
wrong. With Secure Boot off, PCR 7 measures nothing of ours either. Once the boot chain is verified
with the person's own Secure Boot keys, PCR 7 means "a boot chain we signed", which is how Windows
and systemd use it, and the slot can be sealed to it ([Later](#later)).

A TPM that is cleared or replaced leaves T unrecoverable: the volume opens with the recovery key,
and Lock then seals a new slot to whatever TPM it finds. A machine with a TPM keeps no slot of the
password alone, since that would let a copy of the disk be guessed against after all. Without a
TPM, the password is all that stands between a copied disk and a guess at whatever pace Argon2id
allows, and setting it up says so.

[drivers/tpm](../drivers/tpm.md) binds `MSFT0101`, speaks the FIFO interface, for the laptop, and
is to speak CRB later, for firmware TPMs and QEMU's `tpm-crb`; it passes whole commands for one
connection at a time, and adds the TPM's random numbers to the kernel's generator as a
`seed-random` holder ([kernel/random.md](../kernel/random.md)). Lock builds the handful of TPM 2.0
commands it needs ([lock.md](lock.md#the-tpm)). Under QEMU, swtpm, from Homebrew, sits behind
`tpm-tis` on the PC and `tpm-tis-device` on virt, started by `tools/run.py --tpm`.

### The key area

Every version 3 volume reserves a key area in each of its [root
areas](desktopfs-format-proposal.md#roots-at-both-ends), one at the start and one at the end. Each
copy has a generation and a checksum, as the checkpoints have. A change writes the start's copy,
flushes, then writes the end's, so a change of password is never half written and a bad sector
loses neither. A mount takes the newest copy that checks. [The key area](storage.md#the-key-area)
describes the copies and the slots as built: a password slot and a recovery slot, each wrapping a
key of the volume's own in place of U, and a volume slot wrapping V under it. It is to hold:

- For each key generation the volume is under, or being converted to, its V wrapped under the key
  derived from U, and under any password and recovery key of the volume's own.
- On the user volume, the person's record: U under the password slot and under the recovery key,
  the Argon2id parameters, and the keyboard layout the unlock screen uses, which Lock keeps current
  as the person changes theirs.

The user volume keeps the person's record whether or not it is encrypted, since the lock screen and
the key store use it either way.

Whoever holds a disk can write its key area, so Lock reads it as it would anything a device sends:
sizes and Argon2id parameters are checked against bounds, so a crafted one cannot exhaust memory.
Removing a slot writes both copies without it, and discards the blocks they were in, which does not
reach flash the device has not yet erased.

### Pointers and checkpoints

Each [pointer](desktopfs-format-proposal.md#pointers) carries the generation of the volume key its
block was written under, zero for the clear. A checkpoint keeps in the clear only its generation and
the key generation of the rest, so a mount can choose the newest before it decrypts. Mount, and
replaying the [intent log](storage.md#the-intent-log), decrypt a block before checking it against
its pointer's checksum, as every read does.

These fields are part of desktopfs version 3, whose [one
reformat](desktopfs-format-proposal.md#the-reformat) covers them, so encryption itself changes no
format.

### Unlocking at boot

1. As today, until DesktopFs probes the user volume and finds it encrypted. The probe answers its
   identity and label, and the namespace keeps it as a locked volume, with `/User` and `/Home`
   absent.
2. The Lock service, on the system volume and started at boot, reads the key area through the
   namespace and shows the unlock screen in the compositor's trusted window: the volume's label, a
   password field typed with the keyboard layout the key area names, and "Use the recovery key".
3. Lock derives U from the password and V from U, and gives V to the namespace, which gives it to
   DesktopFs, which mounts the volume. `/User` and `/Home` appear.
4. The Loader starts the initial program, which it holds while the user volume is locked, so the
   session starts with the person's settings and overrides rather than the system's.
5. KeyAgent, which already copes with starting before the user volume is there, asks Lock for the
   key store's key. Other encrypted volumes already attached unlock.

Only Lock may give a locked volume its key or change its key area (`vfs:unlock`, which no bundle may
declare). `user=none` still boots without a user volume, as
[storage.md](storage.md#what-the-user-volume-adds) requires, and the unlock screen offers no way past
it but the recovery key. Wrong passwords meet the TPM's lockout where there is a TPM, and Lock waits
longer after each one in any case, which slows only guesses typed at the screen; after several, the
screen suggests the recovery key.

Until the volume is unlocked, nothing on it is there: the person's settings, so the unlock screen
uses the system's, the keyboard layout aside; the Wi-Fi keys; and the Bluetooth bonds. So the
unlock screen at boot takes a built-in or USB keyboard, and a Bluetooth keyboard works from then on,
the lock screen included. The bonds stay on the encrypted volume. macOS keeps keyboards' bonds
outside FileVault so that they work at its unlock screen, which gives a bond's key to anyone with
the disk.

### The lock screen

Lock also locks the running session: on Super+L, from the shell's power menu, with `lock`, and once
there has been no input for `system.lock.idle` minutes, 240 by default; zero locks only when asked.
That setting is apart from the display's blanking and the machine's sleeping, so the display can go
dark after 10 minutes and the session lock only after four hours, and lighting the display before
then shows the session. Lock asks `Compositor.idle`, as [Power](power.md#sleeping-when-idle) does,
and counts by the wall clock, so time asleep counts too, which the compositor's monotonic idle time
leaves out.

- **The compositor keeps the session locked.** Locked is a state of the compositor's: every output
  is covered, no client's window is shown or captured, and input reaches only the trusted window
  Lock draws. If Lock ends while the screen is locked, everything stays covered until a new Lock
  unlocks it. A Lock that starts while a session runs locks the screen first, since it has to be
  given the password again to have U.
- **Unlocking the screen** runs Argon2id over what was typed and compares the result, in constant
  time, with what unlocking at boot gave, which Lock keeps: no TPM, and no disk.
- **Without a password**, the lock screen covers the session until a key is pressed. Encryption
  requires a password.
- **Setting or changing the password** takes the current one, on the trusted path, as Policy's
  answers do. Otherwise any full-access program could change it and lock the person out.

Lock holds U while the session runs: to give KeyAgent its key again if KeyAgent restarts, to unlock
volumes attached later, and to wrap U again when the password changes. That is reason to keep it
small. It answers the compositor, the namespace, the TPM driver, KeyAgent, Power and the `lock`
command, and nothing else.

### Sleeping

Power has Lock cover the screen before the devices suspend, so nothing of the session shows on
waking until Lock decides. On waking, Lock asks for the password if the last input was
`system.lock.idle` minutes ago or more, and otherwise uncovers the session at once. The keys stay in
memory while it sleeps, as they do by default on Windows, macOS and Linux. Forgetting them, as
`cryptsetup luksSuspend` does, would protect a sleeping machine whose memory is read, but every read
of the user volume would then wait until the person unlocks, and nothing on the way to drawing the
unlock screen after waking (the compositor, Lock, and whatever they read of saved state) could ever
wait for it. That is left for [later](#later). If the laptop's AMD Memory Guard is on, which is not
established ([kernel/boot.md](../kernel/boot.md#the-kept-log)), memory taken out of the machine
reads as noise anyway.

### Turning encryption on and off

A Settings page, and a `lock` command for those who prefer one, set encryption up for a volume:

1. A password, set then on the trusted path if there is none.
2. The recovery key, shown once, to be written down or saved to another volume.
3. The TPM, which is used wherever there is one; setting up says which.
4. The volume's conversion, which starts in the background.

Conversion rewrites every block the live volume names under another key generation, through the
format's own copy-on-write, and commits as it goes. New writes go under the new key from the
moment it starts, so the rewrite only catches up with what is already there. Each checkpoint
records how far it has gone, so a restart resumes rather than starting over, and a power cut loses
at most what the last commit had not published. It waits for the volume to be
[quiet](storage.md#discarding-free-blocks), as the discard pass does, so the machine stays usable.
When no pointer names a block under the old key, the old key leaves the key area; after turning
encryption on, every free block is discarded, or overwritten on a device that does not discard.

The same pass turns encryption off, to key generation zero, once the password has been typed, and
changes V after a leak.

- **Snapshots** hold blocks under the key they were written with, so conversion asks to forget
  them first.
- **Compressed chunks** are rewritten as they are stored, without decompressing them
  ([compression](desktopfs-format-proposal.md#compression)).
- **Shared blocks** stay shared: the pass rewrites each once and remembers where it went
  ([clones](desktopfs-format-proposal.md#clones)).
- **The volume's own structures** are rewritten as a commit rewrites anything it changes.
- **Never writing in the clear is better than converting.** A volume formatted encrypted, by
  `mkdesktopfs --encrypt`, leaves nothing in flash to recover. The laptop's user volume is formatted
  for [desktopfs version 3](desktopfs-format-proposal.md#the-reformat) once this proposal's first
  three phases are in, so it is encrypted from the start.

| Command | Does | Asks for |
|---|---|---|
| `lock` | Locks the screen | |
| `lock status` | Each volume's state, a conversion's progress, and whether a TPM is used | |
| `lock password` | Sets or changes the password | The current one, on the trusted path |
| `lock encrypt VOLUME` | Turns encryption on | A password, on the trusted path; shows the recovery key |
| `lock decrypt VOLUME` | Turns it off | The password, on the trusted path |
| `lock rekey VOLUME` | Rewrites the volume under a new key | The password, on the trusted path |
| `lock recovery-key VOLUME` | Replaces the recovery key | The password, on the trusted path |
| `lock unlock VOLUME` | Unlocks a volume the person's key does not open | Its password, on the trusted path or standard input |

As with everything on the trusted path, a person at the machine confirms it; an SSH session can ask
but not approve.

### Other volumes

- **Any desktopfs volume** can be encrypted the same way, on an internal disk or a stick: formatted
  encrypted with `mkdesktopfs --encrypt`, or converted in place. It unlocks with the person's
  unlock, through its slot under U, and can have a password and a recovery key of its own for use
  on another machine.
- **A locked volume attached later** is unlocked by Lock if the person's key opens it, and otherwise
  Lock asks on the trusted path, or leaves it for `lock unlock`.
- **Not encrypted:**
  - The system volume. What it holds is the published build, which is no secret. What it lacks is
    authenticity: version 3 checks every read against its seal
    ([sealed volumes](desktopfs-format-proposal.md#sealed-volumes)), but nothing signs the seal,
    which is verified boot's to do, as Apple signs macOS's system volume.
  - The EFI system partition, which the firmware reads.
  - FAT volumes, kept for other systems to read.
  - `/tmp`, which is memory. There is no swap file and no hibernation; either would have to be
    encrypted.
- **A gap:** one DesktopFs process serves every desktopfs volume, so a crafted volume on a stick
  reaches the process holding the user volume's key. That process serves the user volume's
  contents anyway, so the key adds only lasting access from outside, but serving removable volumes
  from a process of their own would close it, and is worth doing apart from encryption.

### The key store

Does the [key store](keys.md#the-store) need encryption of its own? On an encrypted user volume,
not for the threats above. At rest it is under the volume's key, and while the system runs it is
hidden from every program but KeyAgent, full access included, which encryption would not improve on,
since KeyAgent must hold the keys to use them.

It is proposed anyway, because it costs one key derivation and covers what volume encryption does
not:

- **A user volume left unencrypted.** Encryption is optional, and the laptop's user partition can be
  read by the Linux beside it, which today gives away every SSH key, password, Wi-Fi key and
  application secret, and with Chromium's secret its saved passwords and cookies.
- **Copies**, such as a backup of the volume's files or a host tool reading the image, which carry
  the file but not the volume's encryption.

KeyAgent would keep the store under a random key of its own, wrapped under the key Lock derives from
U, so a change of password changes nothing in the store. With no password set there is no U, and
the store stays as it is, hidden and in the clear. Encrypted, the store could even be shown to
backup programs, since what they copied would be ciphertext.

Keeping keys only while the screen is unlocked, as an iOS protection class would, is not proposed:
programs use keys while the screen is locked, Git fetching on a timer and the wireless service
joining a network on waking among them.

### Integrity

XTS authenticates nothing: changing a block's ciphertext changes its plaintext to something no one
can predict, rather than failing. Desktopfs checks every block a pointer names against a 128-bit
XXH3 of its plaintext ([pointers](desktopfs-format-proposal.md#pointers)), up the tree to a
checkpoint that has a checksum of its own. Someone changing an encrypted volume cannot know what
plaintext the change gives, so it passes the check with odds of about one in 2^128 a block. That is
a practical bar, not a cryptographic one, since XXH3 is not a MAC. It does not catch an earlier copy
of the whole volume put back, whose blocks and checksums all agree. [Later](#later) makes it
cryptographic.

## Performance

Encryption adds one pass of AES-XTS over each block read from or written to an encrypted volume. It
adds no request and makes none smaller, since XTS keeps blocks their size and the key generation is
in pointers already read. Unlocking costs Argon2id once, about a second, and the lock screen the
same.

The cipher on one core of the Mac mini, for 4096-byte blocks, with
`openssl speed -evp <cipher> -bytes 4096 -seconds 2` from Homebrew's OpenSSL 4.1.0 on 2026-11-23:

| Cipher | Rate |
|---|---:|
| AES-128-XTS | 17.8 GB/s |
| AES-256-XTS | 13.9 GB/s |
| AES-256-GCM | 8.7 GB/s |
| ChaCha20-Poly1305 | 2.4 GB/s |

That is the host, not a guest, though a guest under Hypervisor.framework runs the same instructions.
The laptop's Ryzen 5 PRO 3500U has AES-NI but not the wider VAES, and is unmeasured; the first phase
measures it.

DesktopFs serves every volume on one executor thread, so the cipher's time adds to that thread's
work, which a Chromium launch already keeps busy. If measurements show reads waiting for the
thread, the cipher moves to a thread per processor.

Discards are still sent for an encrypted volume. They tell the device, and anyone who later reads
it, which blocks are free, which is why LUKS refuses them by default. Desktopfs needs them more than
most formats, since it never overwrites a published block in place
([storage.md](storage.md#discarding-free-blocks)).

What to measure, encrypted against not, from a freshly made volume each time:

- `measure=crypto`, which is new: the cipher's rate on the machine, by size.
- `measure=writes`, `measure=fsync` and `measure=manyfiles`
  ([storage.md](storage.md#write-throughput)).
- A cold Chromium launch on the laptop.
- Converting a volume: its rate, and how foreground reads fare meanwhile.

## Phases

Each can be tested and committed by itself.

These follow the second phase of [desktopfs version 3](desktopfs-format-proposal.md#phases), which
lays out the key area and the pointers' key generations.

1. **Encrypted volumes.** Built, as [storage.md](storage.md#encryption) describes: the cipher and
   its vectors, encryption in DesktopFs as blocks pass to and from the driver, `mkdesktopfs
   --encrypt`, `lock unlock` in place of a first Lock, `tools/mkdesktopfs.py --encrypt`, `--check`,
   `--read` and `--update` for encrypted images over the build machine's libcrypto,
   `measure=crypto`, and the suite's test of `Format.disk` encrypted.
2. **The lock screen and the password.** Built, as [lock.md](lock.md) describes: the compositor's
   locked state, the Lock service's lock window, the person's record in the user volume's key area,
   locking on Super+L, from the launcher and when idle, covering before sleeping, `lock` and
   `lock password`, and the `locked` golden image.
3. **The encrypted user volume at boot.** Built, as [lock.md](lock.md#unlocking-at-boot)
   describes: locked volumes in the namespace, the unlock screen, the Loader holding the initial
   program, and `tools/drive.py --encrypt`, which boots a machine with an encrypted user volume and
   types the password. Not built: the keyboard layout in the record, so the unlock screen types
   with the system's.
4. **Conversion.** Built, as [storage.md](storage.md#converting) and
   [lock.md](lock.md#encrypting-the-user-volume) describe: on, off and a new key, in place, in the
   background and resumable, refused while a snapshot is held, free space discarded when it
   finishes, `lock encrypt`, `decrypt`, `rekey` and `status`, the Lock service converting the user
   volume on the trusted path, the Settings window's Encryption page, and the suite's
   `convertsEncryption`, which converts a volume each way while writing to it and withdraws it part
   way. Not built: overwriting free space on a device that does not discard, and
   `lock recovery-key`.
5. **The key store** under its own key. Built, as [keys.md](keys.md#the-store) and
   [lock.md](lock.md#the-key-store) describe: LockScreen keeps the person's key once a password
   opens the record and gives KeyAgent a key derived from it, the store under a random key wrapped
   under that one, and the session locked at boot whenever a password is set, the user volume in
   the clear included.
6. **The TPM.** Built, as [drivers/tpm.md](../drivers/tpm.md) and [lock.md](lock.md#the-tpm)
   describe: the driver for the FIFO interface, Lock's sealed password slot, a slot of the password
   alone sealed the first time the password opens it on a machine with a TPM, the lock screen
   comparing with a check kept in memory rather than asking the TPM, a password chosen again after
   the recovery key, `tools/run.py --tpm` and `tools/drive.py --tpm`, and the suite's `useTpm`. Not
   built: the CRB interface, the Settings page saying whether a TPM is used, and setting the TPM's
   lockout, which is left as its owner set it. The laptop has not run it.
7. **Other volumes**: slots under U, asking when one is attached, and `lock unlock`.

## Later

- **Authentication.** A 128-bit MAC under a key from V in each pointer's check field, in place of
  XXH3, which version 3 leaves room for, so the pointers form a hash tree only the key can make, as
  ZFS and bcachefs have. That catches every change but an earlier copy put back.
- **An earlier copy put back** could be caught with a TPM monotonic counter that the newest
  checkpoint's generation is checked against, at the cost of a TPM write per mount or more.
- **A verified boot chain.** The person's own Secure Boot keys signing the loader, and the loader
  checking the kernel, the archive and the system volume's seal, after which the TPM slot is sealed
  to PCR 7. That, not encryption, is what stops a changed boot chain from asking for the password,
  and it belongs in a proposal of its own.
- **Proof that the unlock screen is genuine:** a phrase the TPM unseals only for the expected boot
  chain, shown beside the password field.
- **A restart without the password**, once, for an update, as `fdesetup authrestart` does: U sealed
  to the TPM for one boot.
- **Forgetting the keys while asleep**, once nothing on the way to drawing the unlock screen can
  wait for the user volume.
- **Instant on and off with a TPM**, as macOS has on Apple silicon: a volume always encrypted, whose
  V is wrapped under a key in a TPM NV index while the person wants no encryption, and which
  turning encryption on deletes. A TPM can delete an index for good, which an SSD cannot promise
  for a block; without a TPM this is not safe.
- **Adiantum** for processors without AES instructions.

## Considered and set aside

- **Per-file keys** and **a layer beneath the format**: see
  [Volume or file encryption](#volume-or-file-encryption).
- **Drives' own encryption (Opal)**: firmware no one here can inspect, with published flaws, and
  set aside by Windows for that reason.
- **The TPM alone**, Windows's usual protector: the password is to be part of the key, and a
  discrete TPM's bus gives the key away.
- **Encrypting the system volume**: nothing in it is secret.
- **AES-GCM or ChaCha20-Poly1305.** Each needs a nonce that never repeats under one key, which a
  pointer has no room to store. Nothing already in it can serve: desktopfs writes a granted page
  into the same block more than once before it settles
  ([storage.md](storage.md#transactions-and-free-space)), and a block's birth is stamped by the
  commit that publishes it, after the block is written. XTS with a MAC in the check field reaches
  the same place without nonces.
