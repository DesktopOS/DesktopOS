# Go: the work that remains (proposal)

This is a proposal for what is not built yet. What is built, the toolchain's port to
`GOOS=desktopos`, `desktop-go` and the suite's `GoFixture`, is described in
[README.md#go](README.md#go) and [the SDK](../library/sdk.md#go).

## Decisions

- **The first port is fzf**, in the ports repository: it exercises terminals, `os/exec`
  through `sh -c`, `SIGWINCH` and the poller without a large dependency tree.
- **The `go` command on DesktopOS** ([later](#later)) is deferred.
- **cgo is part of the next phase.**
- **Go stays out of the OS tree's own build** until something there needs it.

## The standard library's tests

At each Go release rather than in the suite: a `tools/go-test.py` builds each standard
package's tests with `go test -c`, stages them with their `testdata` on the test image, boots
once and runs them, reporting each package's result. [README.md](README.md#go) then records the
result with the command, configuration and date, and the failures that remain.

## Name lookups through the system's resolver

Go's own resolver reads `/etc/resolv.conf` and asks the network service's DNS servers itself.
The C library's `getaddrinfo` asks the network service's resolver, which knows more of the
system's configuration. Calling it through trampolines, as Go on macOS does without cgo
(`net/cgo_unix_syscall.go`), would make it the default.

## The SDK and ports

- **`golang.org/x/sys`.** Most third-party Go code reaches the C library through
  `golang.org/x/sys/unix`, which, like crates.io's libc, has no DesktopOS support. It would be a
  submodule, `external/go-sys`, at a release, with DesktopOS's files as `patches/x-sys`, generated
  from the SDK's headers as the `syscall` package's tables are, exported as `share/go/x-sys`, with a
  cgo program generated from the module that compares every constant and type with the SDK's
  headers, as `LibcTest` does for the libc crate.
- **cgo.** `runtime/cgo` for `desktopos`, with `desktop-cc` as the C compiler: threads started with
  `pthread_create` and the system stack's bounds from `pthread_getattr_np`. `desktop-go` would then
  stop setting `CGO_ENABLED=0`.
- **Ports.** `port.go` in `ports.py` vendors the port's modules with `go mod vendor` through a
  module cache in the ports repository's build directory, the one step that needs the network,
  replaces the vendored `golang.org/x/sys` with the SDK's (keeping the version
  `vendor/modules.txt` names), applies `modules/<module>@<version>/*.patch`, and builds offline with
  `-mod=vendor`. `module-edit` and `module-save` work as `crate-edit` and `crate-save` do. A port
  that locks a newer `x/sys` than the SDK carries moves the SDK's forward.
- **fzf**, built by `port.go`. Done when `./ports.py test fzf --arch all` builds it and it runs in a
  terminal on aarch64.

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
  be carried to each release, as Rust's port is.
- **Modules with lists of systems.** Packages such as `golang.org/x/term` and `go-isatty` pick an
  implementation by `GOOS` and need `desktopos` added, as many crates did. If most terminal
  programs need the same `x/term` change, the SDK should carry that module as it carries `x/sys`.
