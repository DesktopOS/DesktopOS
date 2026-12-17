# The TPM

[tpm.cpp](tpm/tpm.cpp) drives a TPM 2.0 on the FIFO interface of the TCG's PC Client Platform TPM
Profile (PTP), which is what the laptop's discrete TPM speaks: its ACPI tables describe `MSFT0101`
at `0xFED40000` with start method 6. It binds `acpi:MSFT0101` and the device tree's
`tcg,tpm-tis-mmio`, and publishes the `tpm` class ([tpm.capnp](tpm.capnp)). The commands are its
callers' to build. The Lock service uses it to seal the person's password to the machine
([services/lock.md](../services/lock.md#the-tpm)), through its half of the protocol,
[tpm.cpp](../services/lock/tpm.cpp): salted, parameter-encrypted HMAC sessions with an ECC storage
root key made afresh each time, which seal and unseal a secret under an auth value.

## The interface

The driver uses locality 0 alone, claiming it for each command and giving it back after, and polls
the status register rather than taking an interrupt, which neither QEMU board describes. A command
goes as the PTP orders it: commandReady, the bytes in bursts of the size the TPM offers, with Expect
checked before and after the last, tpmGo, then the response once dataAvail is set, and commandReady
again. The timeouts are the PTP's, with stsValid's raised to 750 ms as Linux allows, and two minutes
for a command, for which the specification sets no bound.

A TPM whose `TPM_INTERFACE_ID` says it speaks the Command Response Buffer interface is declined, as
is one that answers TPM2_Startup with a TPM 1.2's tag. Firmware TPMs, AMD's included, and QEMU's
`tpm-crb` are CRB.

## What the driver does itself

- **At bind**, TPM2_Startup(CLEAR), which a TPM the firmware already started answers with
  TPM_RC_INITIALIZE; then it flushes any transient object or session a driver before it left, and
  adds 32 bytes of TPM2_GetRandom to the kernel's generator ([kernel/random.md](../kernel/random.md)).
- **Before the machine stops**, TPM2_Shutdown(CLEAR) (`DeviceProvider.prepareToStop`). A TPM that
  loses power without one counts it as a failed authorization if a counted one was used since it
  started, so a stop without it could bring the lockout nearer.
- **Before it sleeps**, TPM2_Shutdown(STATE), which the firmware's TPM2_Startup(STATE) resumes from;
  commands wait until it wakes. On waking, TPM2_Startup(CLEAR), for firmware that started nothing.
- **For a command the TPM answers with TPM_RC_RETRY or TPM_RC_TESTING**, the same bytes again for up
  to ten seconds; the TPM did nothing with them, so a session's nonces still hold.

## Callers

`Tpm.submit` carries one whole command, up to 4096 bytes, and gives back the whole response,
whatever its code. The TPM is one connection's at a time: a connection's first command waits until
no other connection holds it, and it holds it until it closes, when the driver flushes the transient
objects and loaded sessions it left. So a caller that ends part way through, or a crash, leaves
nothing filling the TPM's few slots, and no caller sees another's handles. Lock opens a connection
for each seal or unseal and closes it after.

Opening the device takes `devices:tpm`, which only LockScreen and the suite declare; no bundle may.
A connection can do anything the TPM's own authorizations allow, which with the owner hierarchy's
password empty, as it usually is, includes making keys and counting wrong passwords against the
lockout, so the class is not for programs.

## Under QEMU

`tools/run.py --tpm` and `tools/drive.py --tpm` attach swtpm, from Homebrew or
Ubuntu's `swtpm` and `swtpm-tools`, behind `tpm-tis` on the PC, which QEMU's ACPI tables describe as `MSFT0101`, and `tpm-tis-device` on the virt board. The virt
board puts that on its platform bus, a `simple-bus` whose `ranges` move it to `0x0c000000`, which
the kernel's device tree walk translates ([devicetree.cpp](../kernel/machine/qemuarm64/devicetree.cpp)).
Its physical presence interface is turned off, since Hypervisor.framework refuses to map that page
of RAM, being smaller than its own 16 KB pages.

A test run's TPM starts empty, so its dictionary-attack counter starts at zero, and the suite's
`useTpm` ([tpm.cpp](../apps/testsuite/tpm.cpp)) then requires the driver: random numbers, a
malformed command refused, and a second connection waiting while the first holds the TPM and finding
what the first loaded gone once it closes. It goes on to Lock's half of sealing
([tpm.cpp](../services/lock/tpm.cpp)): a secret sealed under an auth value unseals with it, whatever
zeros end it, and not with another, which the lockout counts, and a sealed object naming another
storage root key, or changed, is refused. A production run keeps the TPM's state in
`out/<arch>/production/tpm` beside `Data.img`, whose key area holds what Lock sealed to it, and
`--fresh` empties both.

## Not built

- The CRB interface, for firmware TPMs and QEMU's `tpm-crb`.
- The TPM's interrupt.
- Encrypting the random numbers the driver gives the kernel: they cross a discrete TPM's bus in the
  clear, so someone watching it learns them. The laptop has RDSEED as well
  ([kernel/random.md](../kernel/random.md#seeding)).
- On the laptop, nothing has run yet.
