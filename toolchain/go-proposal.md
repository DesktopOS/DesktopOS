# Go: the work that remains (proposal)

This is a proposal for what is not built yet. What is built, the toolchain's port to
`GOOS=desktopos` with cgo, `golang.org/x/sys`, `desktop-go` and the suite's `GoFixture` and
`XSysTest`, is described in [README.md#go](README.md#go) and [the SDK](../library/sdk.md#go), and
the ports repository's Go ports, fzf first, in its README.

## Decisions

- **The `go` command on DesktopOS** ([later](#later)) is deferred.
- **Go stays out of the OS tree's own build** until something there needs it.

## The standard library's tests

At each Go release rather than in the suite: a `tools/go-test.py` builds each standard
package's tests with `go test -c`, stages them with their `testdata` on the test image, boots
once and runs them, reporting each package's result. [README.md](README.md#go) then records the
result with the command, configuration and date, and the failures that remain.

## Name lookups through the system's resolver

Go's own resolver reads `/etc/resolv.conf` and asks the network service's DNS servers itself.
The C library's `getaddrinfo` asks the network service's resolver, which knows more of the
system's configuration. A program built with cgo calls it only when `net` would choose it on Linux
([README.md#go](README.md#the-standard-library)). Preferring it on DesktopOS, and calling it through
trampolines in programs without cgo, as Go on macOS does (`net/cgo_unix_syscall.go`), would make it
the default.

## Diagnostics

- **CPU profiling.** `ITIMER_PROF` is `ENOSYS` here, so `runtime/pprof` gets no samples. A
  profiler thread could suspend each running M at the sampling rate and record its registers, with
  the calls preemption already uses, as Go's Windows profiler does.
- **Crash reports and lldb.** The [crash reporter](../services/crashreporter.md) names a Go
  program's frames only by offset, since Go programs have no `.dbg` beside them and carry no unwind
  tables the reporter reads.

## Later

The `go` command on DesktopOS. It needs a linker on the system, or the internal linking below;
`go build` spawning the compiler and linker with command lines under the 32 KiB
`sysconf(_SC_ARG_MAX)`; and `x/sys` support in the toolchain's own vendored copy.

## Gaps and risks

- **A C linker for every Go program.** The startup hooks are in a bitcode archive, so even a
  program with no C needs clang and lld to link. If the SDK also exported the startup objects as
  native ELF, Go's internal linker could link them as host objects, which pure-Go builds, and a
  `go build` on DesktopOS, would then not need clang for.
- **Costs not measured.** A fault is an exception round trip through the C library's dispatcher,
  and a preemption is a suspension, a register read and write and a resumption. Neither has been
  measured.
- **The rebase.** A new `GOOS` reaches across the standard library and the toolchain, and has to
  be carried to each release, as Rust's port is, and `golang.org/x/sys`'s to each release a port
  locks that is newer than the SDK's.
- **Modules with lists of systems.** Packages such as `golang.org/x/term` and `go-isatty` pick an
  implementation by `GOOS` and need `desktopos` added, as many crates did; fzf's patches in the
  ports repository's `modules` do. If most terminal programs need the same `x/term` change, the SDK
  should carry that module as it carries `x/sys`.
- **Linux's API where DesktopOS has none.** Code that calls what `golang.org/x/sys/unix` has only for
  Linux, such as inotify or `Statfs`, does not compile, and each such port is patched.
