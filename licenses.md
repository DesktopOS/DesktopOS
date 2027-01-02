# Licenses

[README.md](README.md#license) says which license covers which part of the source. This describes
the notices that go into a system image.

A system image carries what the licenses of the code built into it require of a binary copy, under
`/Desktop/Licenses`: DesktopOS's own license as `DesktopOS`, and an entry named after each
third-party component. [meson.build](meson.build) lists them, at `license_files`. An entry is the
upstream project's license file where it has one naming its copyright holders. The OpenBSD sources,
Mesa, libdrm, Python's HACL\* hashes, openrsync, the files of the AMD, Intel and Apple GPU, Bluetooth,
Mac USB-C and Mac display drivers that take from Linux's amdgpu, xe, i915, hci_bcm4377, atc and appledrm
and Asahi Linux's GPU driver, and those of the Mac sound drivers that take from OpenBSD's and Asahi
Linux's instead carry a notice in each file, which [tools/license_notices.py](tools/license_notices.py)
collects; for Mesa and libdrm, from just the sources the Vulkan drivers are linked from. openrsync's `compats.c`, and the `config.h` its
configure writes, each join several projects' sources, so every notice in them is collected. Vim's
syntax files, plugins and manual are installed as source, under `/Desktop/Data/Vim`, so those under
terms of their own carry their notices there
([ports/vim/README.md](ports/vim/README.md#what-is-left-out)). Each font's license is installed
beside it in `/Desktop/Fonts`, and covers the kernel console's bitmap font, which is derived from
Cascadia Code; each firmware file's is beside it in `/Desktop/Firmware`.

Code added to the image needs an entry unless its license asks nothing of a binary copy. These
components need none:

| Component | Why |
|---|---|
| LLVM's compiler-rt builtins, linked into every program, and llvm-libc, linked into the kernel | Apache-2.0 WITH LLVM-exception, whose exception waives the attribution conditions for portions of LLVM that compiling embeds in an object. libc++, libc++abi and libunwind are installed as libraries of their own, so their licenses are included. |
| Boost | BSL-1.0 requires its notice only in source copies, not in machine-executable object code. |
| zlib, libpng | Their licenses require the notice only in source distributions. |
| toybox | 0BSD. |
| dr_libs | Public domain under the Unlicense, or MIT No Attribution, at the user's choice; Previewer compiles in its WAV, FLAC and MP3 decoders, the last derived from minimp3, which is CC0. |
| tz | Public domain. Its BSD-licensed `date.c` and `strftime.c` are not built, and its code runs only on the build machine. |
| freestnd-cxx-hdrs | GCC's freestanding headers, whose GCC Runtime Library Exception lets the code compiled from them be distributed on any terms. |
