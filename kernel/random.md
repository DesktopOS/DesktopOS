# Random number generator

The kernel keeps one generator, in [random.cpp](kernel/random.cpp). User space reads it
through `randomRead` in [random.h](../common-include/base/system/random.h), which is what
`getentropy` calls. Both the kernel's loader and the user-space Loader fill `AT_RANDOM` from it.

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
credited bits have arrived. `randomRead` waits for that, or fails at once when asked not to wait.
The kernel's own reads do not wait.

| Source | Where | Credit |
| --- | --- | --- |
| Monotonic and wall clocks | `initializeRandom` | none |
| RDSEED, falling back to RDRAND | `processorRandom` on x86-64, at `initializeRandom` | 64 bits per value |
| RNDR | `processorRandom` on aarch64, at `initializeRandom` | 64 bits per value |
| `/chosen/rng-seed` | qemuarm64 `addDevicetreeSeed`, then zeroed in the blob | all of it |
| A driver holding `seed-random` | `randomAdd` system call; VirtioEntropy adds 64 bytes per device it binds | all of it |

x86-64 refuses processor values of all zeroes or all ones even when the carry flag reports
success. AMD Zen 2 RDRAND before a firmware fix returned all ones, and Zen 5 RDSEED returned
zero (AMD-SB-7055).

What each target has at boot:

- **QEMU PC** (`Haswell-v2`): RDRAND.
- **QEMU virt** (`cortex-a72`): no RNDR. QEMU writes `/chosen/rng-seed`.
- **AMD and Intel PCs from the last decade**: RDSEED and RDRAND.
- **Raspberry Pi 4**: no RNDR. The firmware writes `/chosen/rng-seed`.

## Limitations

- Nothing adds new input on a schedule. After boot, input arrives only when a driver binds.
- Interrupt timing is not collected.
- The EFI loader does not ask the firmware's `EFI_RNG_PROTOCOL` for a seed, so a PC processor
  without RDRAND has no source until a driver adds one.
- A process started before the generator is seeded, on a machine where only a driver can seed
  it, receives zeroes for `AT_RANDOM`. The user-space Loader does not wait, because it starts that
  driver.
