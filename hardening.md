# Exploit mitigations

What the system does to make a memory safety bug harder to turn into control of a program or of
the kernel. [security.md](security.md) is the authority model these sit under: they limit what a
bug gives an attacker, not what a program is allowed to do.

Described elsewhere:

- [Address randomization](library/address-randomization.md) of programs, libraries and process
  memory, and full RELRO.
- [Kernel layout randomization](kernel/layout.md): where the kernel's image, direct map, pool and
  page table self map are, chosen at each boot.
- [Guarded allocation](library/guarded-allocation.md): a sample of every dynamically linked
  program's allocations placed where an overflow or a use after free faults.
- [Executable memory](library/loader.md#executable-memory): writable memory becomes executable only
  for a program whose manifest declares `jit`.
- Undefined behavior checks that trap, in the kernel and programs of test builds only
  (`trap_sanitizer_flags` in [meson.build](meson.build)).

## The kernel and user memory

The kernel faults on running code from, reading or writing any page user mode can reach.

| | Execution | Data access |
|---|---|---|
| x86_64 | SMEP (`CR4.SMEP`) | SMAP (`CR4.SMAP`) |
| aarch64 | Privileged execute-never on every user page ([arch/pte.h](kernel/arch/aarch64/include/arch/pte.h)) | Privileged Access Never (`PSTATE.PAN`) |

Nothing the kernel does on purpose depends on lifting either: it copies to and from a process
through the direct map ([kernel/memory/memory.md](kernel/memory/memory.md#user-memory)), and
`cacheWriteback` and `cacheInvalidate`, the only operations by a process's own addresses, are
empty on x86_64 and use `DC` instructions, which PAN does not restrict, on aarch64. So there is no
`stac`/`clac` or PAN toggle around an access, and a kernel bug that follows a user pointer faults
and panics.

Each is enabled per processor when the processor reports it, so a machine without one runs
without it: SMEP and SMAP from CPUID leaf 7 in
[arch/x86_64/init.cpp](kernel/arch/x86_64/init.cpp), PAN from `ID_AA64MMFR1_EL1` in
[arch/aarch64/init.cpp](kernel/arch/aarch64/init.cpp). The boot log says which are on. x86-64-v3
includes Haswell, which has SMEP but not SMAP; QEMU's PC adds SMAP to its Haswell model. The
aarch64 board has PAN with HVF and not under TCG, whose `cortex-a72` predates it.

Two places keep the protection from being lifted behind the kernel's back:

- **`RFLAGS.AC`.** SMAP does not apply while the flag is set, and ring three may set it. The
  system call entry clears it through `IA32_FMASK`, and every interrupt and exception stub clears
  it with `clac` when it arrives from ring three ([kernel.S](kernel/arch/x86_64/kernel.S)).
- **`PSTATE.PAN` on exception return.** `SCTLR_EL1.SPAN` is clear, so every exception taken to EL1
  sets PAN, and returning restores the interrupted code's value. A new kernel thread is entered by
  an exception return it never took, so its first SPSR carries PAN
  ([context.cpp](kernel/arch/aarch64/context.cpp)).

`checkCacheMaintenance` in [usermemory.cpp](apps/testsuite/usermemory.cpp) runs the cache
operations over a program's buffer, which on a processor with PAN shows they are not refused.

## Stack canaries in the kernel

The kernel, with its libc++, libc++abi, libunwind and llvm-libc, is compiled with
`-fstack-protector-strong` (`kernel_flags` in [meson.build](meson.build)): every function with a
local array or a local whose address is taken stores a canary between its locals and its saved
registers, and checks it before returning. A changed canary calls `__stack_chk_fail`, which panics
([interop.cpp](kernel/kernel/interop.cpp)).

The canary is the global `__stack_chk_guard`. Neither target triple gives the compiler a slot in
per-processor or per-thread state for it. It starts as a fixed placeholder and is replaced from the
[random generator](kernel/random.md) by `seedStackGuard`, which each machine's `startup` calls once
the generator has every seed boot provides, before the first thread exists. Only `startup`, which
never returns, is on the stack then; a function entered before the change and returning after it
would fail its check.

## Stack canaries in programs

Programs and libraries are compiled with `-fstack-protector-strong` (`user_flags` in
[meson.build](meson.build)), and the [SDK](library/sdk.md) passes it on to ports, Mesa included.
The canary is `__stack_chk_guard`, a global the C library exports, rather than a word of the thread
control block: the target triples give the compiler no thread-pointer slot for it, and a global
leaves thread startup free to run before its control block is installed.

Each process gets its own value from the sixteen bytes `AT_RANDOM` points to, which the kernel and
the Loader fill from the [random generator](kernel/random.md) when they build its entry stack. A
dynamically linked program copies them in as the first thing `__mlibc_entry` does
([dynamic.cpp](library/base/mlibc/dynamic.cpp)); in the Loader, the one static program, mlibc's own
startup does ([entry.cpp](library/base/mlibc/entry.cpp)). Whatever is on the stack while the value
changes is left unprotected, since it would fail its check on returning: both `__mlibc_entry`s and
mlibc's rtld group.

A changed canary calls mlibc's `__stack_chk_fail`, which logs and traps, so the process ends as a
crash the [crash reporter](services/crashreporter.md) records. "stack protector" in the
[system tests](apps/testsuite/README.md) overruns a local array in a child and checks it ends that
way.

Ports built before the SDK had the flag keep running without canaries until they are rebuilt.

## Bounds-checked containers

libc++ runs in its fast hardening mode in the kernel and in programs (the `__config_site`s in
[external/meson.build](external/meson.build) and
[external/libcxx-user/meson.build](external/libcxx-user/meson.build)): element access on
`std::vector`, `std::array`, `std::span`, `std::string_view` and the like, and a range a function
is given, are checked before use. A failed check stops with a message naming it and its file and
line: the kernel panics, through its own `__libcpp_verbose_abort`, and a program aborts. The mode
is part of `__config_site`, so code built with the [SDK](library/sdk.md) has it too.
