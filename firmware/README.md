# Device firmware

Firmware that drivers hand to their devices. The system image installs it under
`/Desktop/Firmware`. The files are committed as upstream distributes them, unmodified,
since their licenses permit redistribution only in that form; the license for each
set is installed beside it, as those licenses require.

## amdgpu

Microcode for AMD's Picasso APUs, which the [AMD GPU driver](../drivers/amdgpu/README.md)
has the GPU's security processor (the PSP) load into the graphics, compute, SDMA and video
(VCN) engines. `picasso_rlc_am4.bin` replaces `picasso_rlc.bin` on a Picasso in an AM4
socket, which the driver recognizes by PCI revision as amdgpu does. `picasso_gpu_info.bin`
describes the shader layout. The PSP's trusted applications (`picasso_ta.bin`) and the
display microcontroller's firmware are not included, since nothing uses them.

From <https://gitlab.com/kernel-firmware/linux-firmware>, tag `20260916`
(commit `ab23307cfe7f9366c819025ca3e4778299bc2db2`), directory `amdgpu/`.
Redistributable under `LICENSE.amdgpu`, from `LICENSES/` in the same commit, which
also forbids reverse engineering them. On 2026-09-27 each file matched, byte for
byte, the copy Arch Linux installed on a Ryzen 5 PRO 3500U.

`picasso_vcn.bin` is the exception: it is the copy that machine's Linux ran in the driver's
reference captures, which is upstream's from commit `6fa9a1756cd3` (2023-07-24), checked
against GitLab's SHA-256 of that commit's file on 2026-11-06. The tag above has a later one,
from commit `7e20ec1d4147` (2026-08-10), which has not been tried; see
[drivers/video.md](../drivers/video.md#firmware).

Verify a file with `shasum -a 256`.

    e84bcd8bc22af833006d5d0d1df85dc155d8288dae03dbafc68146106f7ba55c  picasso_asd.bin
    7770a26a59c84048f109765410d64dbfdefc313a448a400b92fabcee3f4eff7a  picasso_ce.bin
    69d1efeb5189ede14e4713b6bbf5d08fb26dfabcc46aa3d8aecb6d95f5146854  picasso_gpu_info.bin
    2e955e860ccbacbf2163c467da53410b186cebfc1cf30c41b3e6db5a76017a51  picasso_me.bin
    c51f958b8379d4890fc66251ab3a04ea0b24e8871f2f7b09ad7b41ea22f1d899  picasso_mec.bin
    c51f958b8379d4890fc66251ab3a04ea0b24e8871f2f7b09ad7b41ea22f1d899  picasso_mec2.bin
    7e05268b13337c3aa1701126f9052f7fdd7dd7d9bb3166c2cee2abd85b9dc183  picasso_pfp.bin
    fac145d69ea654c75d7c0e307cf0ae2ea2aabb5d68977b0b27da2c6fa0f3ae63  picasso_rlc.bin
    919c8a8d0d9fe0bd02129173f235efb63cebbe7014c9e32de088c6485cf61410  picasso_rlc_am4.bin
    c7f19468456f1054fb7858f9bce82ce7245c455fe7e049f9e9397989d104372d  picasso_sdma.bin
    87ba462537febcd0d6a312af3068db1dd5a89f2e6e95f7e09fbbbb6ec13ebf3e  picasso_vcn.bin

## iwlwifi

Microcode for Intel's Wireless-AC 9260, which the [iwm driver](../drivers/wireless.md)
loads into the card. OpenBSD installs the same file as `iwm-9260-46`; the driver
maps that name to this one.

From <https://gitlab.com/kernel-firmware/linux-firmware>, tag `20260916`
(commit `ab23307cfe7f9366c819025ca3e4778299bc2db2`), directory `intel/iwlwifi/`.
Redistributable under `LICENCE.iwlwifi_firmware`, from `LICENSES/` in the same commit,
which also forbids reverse engineering it. On 2026-10-06 it matched the copy Arch Linux
installed on the laptop, which Arch compresses: `zstd -19 --check` of this file gives
the SHA-256 Arch's `iwlwifi-9260-th-b0-jf-b0-46.ucode.zst` has,
`f9b5b72373fee20ea8428418427afda7c7d418571f3c1cd167059cacf1e679be`.

    05f4c12514fddfd56fea660b3d2eb6b6e6f4a87a324d5d40464050312ddca911  iwlwifi-9260-th-b0-jf-b0-46.ucode
