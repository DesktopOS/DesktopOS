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

From <https://gitlab.com/kernel-firmware/linux-firmware>, tag `20261019`
(commit `a2dcb924f0897368b0b4f305cbf9808cdda90ce0`), directory `amdgpu/`.
Redistributable under `LICENSE.amdgpu`, from `LICENSES/` in the same commit, which
also forbids reverse engineering them. On 2026-11-08 each file matched GitLab's SHA-256
of that tag's copy. On 2026-09-27 each except `picasso_vcn.bin` matched, byte for byte,
the copy Arch Linux installed on a Ryzen 5 PRO 3500U.

That machine's Linux ran an earlier `picasso_vcn.bin` in the driver's reference captures,
upstream's from commit `6fa9a1756cd3` (2023-07-24); see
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
    d376048d547b418effa4f357a4d1cddd418d101874f6a679144ab4df069f3aeb  picasso_vcn.bin

## iwlwifi

Microcode for Intel's Wireless-AC 9260, which the [iwm driver](../drivers/wireless.md)
loads into the card. OpenBSD installs the same file as `iwm-9260-46`; the driver
maps that name to this one. And for the Wi-Fi 7 BE213 of the Dell XPS 13's Wildcat
Lake (a Bz MAC with a Wh radio), which the
[iwlmld driver](../drivers/wireless.md#the-iwlmld-driver) loads under this name; it
carries its PNVM, the radio's calibration, inside it.

From <https://gitlab.com/kernel-firmware/linux-firmware>, tag `20260916`
(commit `ab23307cfe7f9366c819025ca3e4778299bc2db2`), directory `intel/iwlwifi/`.
Redistributable under `LICENCE.iwlwifi_firmware`, from `LICENSES/` in the same commit,
which also forbids reverse engineering it. On 2026-10-06 it matched the copy Arch Linux
installed on the laptop, which Arch compresses: `zstd -19 --check` of this file gives
the SHA-256 Arch's `iwlwifi-9260-th-b0-jf-b0-46.ucode.zst` has,
`f9b5b72373fee20ea8428418427afda7c7d418571f3c1cd167059cacf1e679be`.

    05f4c12514fddfd56fea660b3d2eb6b6e6f4a87a324d5d40464050312ddca911  iwlwifi-9260-th-b0-jf-b0-46.ucode

`iwlwifi-bz-b0-wh-b0-c106.ucode` is from the same repository, tag `20261124` (commit
`c46910a4cbd8332ac45205424c5383dfbcb99ac5`), version `106.c88d33af.0`, under the same
license, which is unchanged in that tag. It is the version the laptop's Linux 7.2.15
ran on 2026-11-30, which logged this SHA-256 for it, so the driver can be compared with
Linux's trace of the same file; newer versions up to `c109` exist and change a dozen
commands' versions.

    ecdc58ba83c6ae84f0bd61f87b6aa65844a579696ae091822c35fac0dd80102e  iwlwifi-bz-b0-wh-b0-c106.ucode

## intel-bluetooth

Firmware for the Bluetooth half of Intel's Wireless-AC 9260, hardware variant `0x12`
(18) revision `0x10` (16), which the [Bluetooth driver](../drivers/bluetooth.md#the-hardware) loads
from the controller's bootloader: `ibt-18-16-1.sfi` is the operational firmware, signed
for the bootloader's secure boot, and `ibt-18-16-1.ddc` the device configuration sent once
it runs. Build 201 of week 12 2024, as its Write Boot Params command says.

From <https://gitlab.com/kernel-firmware/linux-firmware>, tag `20261019`
(commit `a2dcb924f0897368b0b4f305cbf9808cdda90ce0`), directory `intel/`.
Redistributable under `LICENCE.ibt_firmware`, from `LICENSES/` in the same commit, which
also forbids reverse engineering it. On 2026-11-13 both files matched what the laptop's Linux loads: `zstd -19 --check` of each
gives the SHA-256 Arch's compressed copy had in the Linux capture
([Data from Linux](../drivers/bluetooth.md#data-from-linux)),
`0d3c7c44b5ca38425b72c56235d6712f04a77d09ce321ad106468ab70b23cdb7` for the `.sfi` and
`189cb834d7fcea6b14e35f5dcb5b5906b259781cf5f55cebb3ef16756f3e88f2` for the `.ddc`.

    fe272982577efdc289cfe3e8bedafca607c0b7d6c9df1aab1880e22ef930d077  ibt-18-16-1.ddc
    a0604a0685a322e0ab2c3bd019bf862498c7b2b440ca6f515e0c8d7f849ac517  ibt-18-16-1.sfi
