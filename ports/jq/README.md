# jq port

DesktopOS installs jq as `/Desktop/Apps/jq` in both test and production system
images. The pinned upstream submodule is [jq 1.8.2](https://github.com/jqlang/jq/releases/tag/jq-1.8.2),
with its bundled Oniguruma regex engine and decNumber decimal representation.
Initialize both repositories with:

```sh
git submodule update --init --recursive external/jq
```

The executable uses the system's shared C library and normal inherited standard
streams. JSON files, shell pipelines, raw input/output, slurping, streaming JSON,
filter files, module imports and Unicode regular expressions use upstream's
implementations. See the [upstream manual](https://jqlang.org/manual/) for filter
syntax and command-line options. For example:

```sh
toybox printf '%s\n' '{"items":[1,2,3]}' | jq '.items | add'
jq -r '.properties.level.default' /Desktop/Settings/System/Log.schema.json
jq -n --arg name DesktopOS '{name: $name}'
```

The default module search paths are `~/.jq` and `/Desktop/Libraries/jq`.
An explicit `-L directory` replaces the default search list; repeated `-L` adds
directories in command-line order. Upstream also optionally loads definitions
from `$HOME/.jq`. The system image carries no additional jq modules. Store user
filters and modules on a writable volume and select them with `-f` and `-L`.
`/Desktop` is read-only; file access follows the [file service contract](../../services/files.md).

## Build integration

[meson.build](meson.build) declares jq as a system application.
[jq-port.py](../../tools/jq-port.py) reads the jq and Oniguruma source lists from
their upstream makefiles. It generates the embedded builtin filters, version and
configuration headers, plus a copy of `main.c` with DesktopOS's module search
paths. The checked-in upstream lexer and parser require no host Flex or Bison.
The submodules stay unmodified.

[config.h](config.h) describes the little-endian LP64 targets and the enabled
mlibc APIs. It also declares the `scalb` and `significand` math functions that
mlibc builds without exposing in its public math header. jq's libraries are linked
into the executable; this port does not install a separate libjq or libonig SDK
library. Copyright notices for jq, decNumber and Oniguruma are installed under
`/Desktop/Licenses/jq`.

jq requests an 8 MiB initial stack through `PT_GNU_STACK` to support upstream's
deeply nested value operations. See the [Loader contract](../../library/loader.md#image-placement-and-relocation)
for stack sizing. Calendar conversions use the system C library, including its
[time overlay](../../tools/mlibc-overlay.py) for Gregorian day-of-year calculation
and normalization of timestamps before the Unix epoch.
jq uses its bundled `strptime` parser under a private symbol; mlibc's parser
does not implement every directive. The bundled parser uses C-locale names and
does not implement alternate representations (`%E`/`%O`).

## Validation

The `useJq` system test in [testsuite.cpp](../../apps/testsuite/testsuite.cpp)
checks exact CLI output and statuses, file and filter loading, arguments, regex,
date/math builtins, and zsh pipelines with JSON, raw and streaming input. It also
launches the pinned upstream interpreter, regex and optional test files through
`jq --run-tests`, including their module fixtures. Upstream's `man.test` and
`manonig.test`, generated from the manual's examples, are not installed or run:
they mostly repeat builtins the others cover. Those fixtures are
installed only in test images under `/Desktop/Test/jq`.

```sh
tools/run.py test aarch64 --headless
tools/run.py test x86_64 --headless
```
