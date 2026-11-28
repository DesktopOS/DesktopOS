# Random number generator

The kernel keeps one generator, in [random.cpp](kernel/random.cpp). User space reads it
through `randomRead` in [random.h](../common-include/base/system/random.h), which is what
`getentropy` calls. Both the kernel's loader and the user-space Loader fill `AT_RANDOM` from it,
and the kernel's stack protector takes its canary from it during boot
([hardening.md](../hardening.md#stack-canaries-in-the-kernel)).

## Construction

The state is a 256-bit ChaCha20 key behind a spinlock.

- **Reading** uses fast key erasure. Block zero under the current key replaces the key before
  any output leaves the lock. The rest of the request is keystream from the old key, generated on
  the reader's stack. Someone who later learns the key cannot recover earlier output.
- **Adding** XORs up to 32 bytes into the key and replaces the key with the block function of the
  result, under a nonce that output never uses. An add cannot make the key more predictable to
  someone who does not already know it.

A DBG boot runs `randomSelfTest`, which checks the block function against RFC 8439 section 2.3.2.

## Seeding

Each add carries a count of bits the caller vouches for. The generator counts as seeded once 256
credited bits have arrived. `randomRead` waits for that until its deadline, and fails at once given one already passed.
The kernel's own reads do not wait.

| Source | Where | Credit |
| --- | --- | --- |
| Monotonic and wall clocks | `initializeRandom` | none |
| RDSEED, falling back to RDRAND | `processorRandom` on x86-64, at `initializeRandom` | 64 bits per value |
| RNDR | `processorRandom` on aarch64, at `initializeRandom` | 64 bits per value |
| UEFI `EFI_RNG_PROTOCOL` | PC loader, consumed after `initializeRandom` | 256 bits on a successful 32-byte seed |
| `/chosen/rng-seed` | qemuarm64 `addDevicetreeSeed`, then zeroed in the blob | all of it |
| A driver holding `seed-random` | `randomAdd` system call; VirtioEntropy adds 64 bytes per device it binds, and the TPM driver 32 of TPM2_GetRandom ([drivers/tpm.md](../drivers/tpm.md)) | all of it |

x86-64 refuses processor values of all zeroes or all ones even when the carry flag reports
success. AMD Zen 2 RDRAND before a firmware fix returned all ones, and Zen 5 RDSEED returned
zero (AMD-SB-7055).

What each target has at boot:

- **QEMU PC** (`Haswell-v2`): RDRAND.
- **QEMU virt** (`cortex-a72`): no RNDR. QEMU writes `/chosen/rng-seed`.
- **Physical PCs**: processor instructions detected with CPUID, plus optional UEFI RNG support.
- **Raspberry Pi 4**: no RNDR. The firmware writes `/chosen/rng-seed`.

Processor support does not guarantee a successful boot seed. A PC also asks the
firmware's [EFI RNG protocol](https://github.com/tianocore/edk2/blob/master/MdePkg/Include/Guid/Rng.h)
for raw entropy, falling back to its default algorithm only when raw is unsupported.
Failed requests and all-zero or all-one output are discarded. These checks detect
stuck output, not arbitrary firmware RNG defects. The firmware is trusted to supply
random bytes on success; its default algorithm may use the same processor source.

The loader records status and byte count in `BootLog.txt`, never seed bytes. The
kernel erases the loader's copy after copying the handoff and its own copy after
mixing the seed. DBG logs report firmware status and whether the generator is seeded.

## Limitations

- Nothing adds new input on a schedule. After boot, input arrives only when a driver binds.
- Interrupt timing is not collected.
- Firmware RNG support is optional. A PC with neither usable processor randomness
  nor a firmware seed still needs a driver source before blocking reads can finish.
- A process started before the generator is seeded, on a machine where only a driver can seed
  it, receives zeroes for `AT_RANDOM`. The user-space Loader does not wait, because it starts that
  driver.
