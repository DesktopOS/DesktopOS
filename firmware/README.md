# Device firmware

Firmware that drivers hand to their devices. The system image installs it under
`/Desktop/Firmware`. The files are committed as upstream distributes them, unmodified,
since their licenses permit redistribution only in that form; the license for each
set is installed beside it, as those licenses require.

The firmware of an Apple silicon Mac's wireless card, for Wi-Fi and for Bluetooth, is Apple's and may
not be redistributed. The Asahi installer, which puts m1n1 on a Mac, copies it from macOS to the boot
partition, as `vendorfw/firmware.tar`. The [bwfm driver](../drivers/wireless.md#the-bwfm-driver) and
the [Bluetooth driver](../drivers/bluetooth.md#the-broadcom-transport) read it there
([vendorfirmware.h](../drivers/vendorfirmware/vendorfirmware.h)).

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

## i915

Firmware for the display microcontroller (DMC) of Xe3LPD display 30.02, the Dell XPS 13
DX13260's Wildcat Lake, which the [Intel GPU driver](../drivers/intelgpu/README.md#the-display-microcontroller)
loads into the display engine: the main DMC, which saves and restores the display across the
DC6 power state, and a DMC per pipe, whose events the driver leaves disabled. Version 2.31.

From <https://gitlab.com/kernel-firmware/linux-firmware>, tag `20261124` (commit
`c46910a4cbd8332ac45205424c5383dfbcb99ac5`, blob `69046a9b174d49fd12e32ed6c64703e30263a1de`),
directory `i915/`, added by commit `563b533d4f56`. It is the newest for this display there and
on the main branch as of 2026-11-30. Redistributable under `LICENSE.i915`, from `LICENSES/` in
the same commit. Its SHA-256 is the one Linux 7.2.15's xe logged loading it on the laptop on
2026-11-30.

    dbc2923b62a6fc9663b928719dd0504df6adba85a0f5b49e1482b7afbc4b36b7  xe3lpd_3002_dmc.bin

## xe

The GuC firmware for Panther Lake, which the Dell XPS 13 DX13260's Wildcat Lake GTs run (Linux's
xe loads the same file for both), and which the [Intel GPU driver](../drivers/intelgpu/README.md#the-gt)
uploads into each GT's GuC: the microcontroller that schedules the GT's engines and manages its
power. Version 70.83.0, submission interface 1.46.0.

From <https://gitlab.com/kernel-firmware/linux-firmware>, tag `20261124` (commit
`c46910a4cbd8332ac45205424c5383dfbcb99ac5`, blob `cbffbc5d406021fceb7cd59293e4d610309065d8`),
directory `xe/`, added by commit `f51d6d83dbad` ("Update GUC to v70.83.0"). It is the newest for
this platform there and on the main branch as of 2026-12-01; Linux 7.2.15 ran 70.72.1 on the
laptop. Redistributable under `LICENSE.xe`, from `LICENSES/` in the same commit, which also forbids
reverse engineering it. Its SHA-256 matched GitLab's for that tag's copy on 2026-12-01.

    b16050e2e2cab6de907f4bbfbb3b96481786e429486a77b7c38d9d54fab2d6af  ptl_guc_70.bin

The HuC firmware for Panther Lake, release 10.3.3, which the driver uploads into the media GT's
WOPCM and has its GuC authenticate ([The HuC](../drivers/intelgpu/README.md#the-huc)). From the
same tag (blob `5b67d55101be1952ae067f4a746971fecc49ffcf`), added by commit `0ef7a160` ("xe: First
HuC release for Pantherlake"), the only one for this platform there and on the main branch as of
2026-12-02. Linux loaded the same file on the laptop (the SHA-256 its log gave matched on
2026-12-02), under the same license.

    93e9aaf15362630441042a31fe864f9e4df76b401ada91de6df64e0f6b8adbca  ptl_huc.bin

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

`iwlwifi-bz-b0-wh-b0-c109.ucode` is from the same repository, tag `20261124` (commit
`c46910a4cbd8332ac45205424c5383dfbcb99ac5`, blob `ae6e3e74d1034dabec4f041978e3a0420b1cf6d3`),
version `109.b165461c.0`, under the same license, which is unchanged in that tag. It is
the newest for this card there and on the main branch as of 2026-11-30, and the newest
Linux 7.4 loads.

    f6ab2aca557bf8d4d9518413eee45fe09594f63934bda5dfe3801a74517a4dba  iwlwifi-bz-b0-wh-b0-c109.ucode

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

Firmware for the Bluetooth controller integrated in the Dell XPS 13 DX13260's chipset, Intel's
BlazarIW (CNVi `0x901` step 1, CNVr `0xa10` step 1, hardware variant `0x22`), which the
[Bluetooth driver](../drivers/bluetooth.md#intel-firmware) loads over PCIe:
`ibt-1190-01a1-iml.sfi` is the intermediate loader the bootloader takes first,
`ibt-1190-01a1-pci.sfi` the operational firmware the loader names, and `ibt-1190-01a1-pci.ddc` its
device configuration. Both `.sfi` files are of week 44 2026, as their Write Boot Params commands
say, and signed with both RSA and ECDSA headers.

From the same repository, tag `20261124` (commit `c46910a4cbd8332ac45205424c5383dfbcb99ac5`),
directory `intel/`, and the newest there on 2026-12-10. Under the same license. Linux on the
laptop, in the 2026-11-29 capture, loaded older builds of both `.sfi` files, from commit
`df9a23cc65d4`, and the same `.ddc`; the driver's plan of those older files matched the capture's
Secure Send commands one for one, in type and length.

    71b9b56bff7f11f10f5a001b7bf0c59348dc24ec4fe3fe4a13b3b34627e946a4  ibt-1190-01a1-iml.sfi
    e0fb10fe29f60607d6507ced3f697492d9611f62c4765feaee59c4bd4101d3e7  ibt-1190-01a1-pci.ddc
    a6c21255ae6386c144fee096eb8a61804be754ae93c2973ad52d5621fa638c4b  ibt-1190-01a1-pci.sfi

## cirrus

Firmware for the two Cirrus Logic CS35L56 speaker amplifiers of the Dell XPS 13 DX13260 (PCI
subsystem `1028:0e53`), which the [Intel audio driver](../drivers/intelaudio/README.md#the-amplifiers)
downloads into each amplifier's HALO DSP. `CS35L56_Rev4.5.9.wmfw` is the DSP's firmware, version
4.5.9, the same for every speaker ID; the `.bin` files are the tuning for each amplifier (`ampl`,
`ampr`) of each speaker ID (`spkid1` to `spkid3`), which two of the laptop's GPIO pins give.
linux-firmware installs the firmware under one name per speaker ID,
`cs35l56-b2-dsp1-misc-10280e53-spkidN.wmfw`, as links to this file; the driver opens it by this
name. The XPS 13 DX13260 with subsystem `1028:0e54` takes the same files.

From <https://gitlab.com/kernel-firmware/linux-firmware>, tag `20261124` (commit
`c46910a4cbd8332ac45205424c5383dfbcb99ac5`), directory `cirrus/`. They are the newest for this
laptop there and on the main branch as of 2026-12-05. Redistributable under `LICENSE.cirrus`, from
`LICENSES/` in the same commit, which permits redistribution only in complete and unmodified form
and only for use with Cirrus Logic's devices, and forbids reverse engineering them. The SHA-256s of
the `.wmfw` and the speaker ID 2 tunings are the ones Linux 7.2.15 logged loading them on the
laptop on 2026-11-30.

    38115ffd970c9b241eb136e7db758bca58fe8615d5db6e1ca8d53ea51cb8a82b  CS35L56_Rev4.5.9.wmfw
    6ada3398b823209c1b2fa87b5228fefd9cf5353bbf6eab07150829c885319963  cs35l56-b2-dsp1-misc-10280e53-spkid1-ampl.bin
    8297337ae01f028f92ccd26b7c1f38736cafe0d1698e72d9220f74394677ad2b  cs35l56-b2-dsp1-misc-10280e53-spkid1-ampr.bin
    58f62f05c343e2a6caf38ac231f74460c4437b303b3bb79c0fe22e4f62697818  cs35l56-b2-dsp1-misc-10280e53-spkid2-ampl.bin
    8fd9a674d93e46d7eb69cacda619c7c55fe84f2b94b080c700880f1a7be2f2c9  cs35l56-b2-dsp1-misc-10280e53-spkid2-ampr.bin
    bf1349f33e24109ef99965606ee30a8a31596c88bcef6967c8d2bd00d2f88082  cs35l56-b2-dsp1-misc-10280e53-spkid3-ampl.bin
    5093554e46cd321cb651ce8576ccee0fd75e36b1615929ebd402b822f87cf401  cs35l56-b2-dsp1-misc-10280e53-spkid3-ampr.bin

## sof

Sound Open Firmware for the audio DSP of the Dell XPS 13 DX13260's Wildcat Lake controller
(`8086:4d28`), which the [Intel audio driver](../drivers/intelaudio/README.md#the-dsp) boots
and runs its speakers', microphones' and monitors' pipelines on. `sof-wcl.ri` is the DSP's base firmware, IPC4, version
2.15.0.1, signed with Intel's production key; `sof-wcl-openmodules.ri` is the library of
modules (gain, mixers, equalizers, dynamic range control and others) the base firmware loads
beside it as library 1. `sof-sdca-1amp-id2.tplg` and `sof-sdca-mic-id4.tplg` are the topologies
Linux takes for the speakers' and the microphones' SoundWire functions, which describe their
pipelines, and `sof-hdmi-pcm5-id5.tplg` the one it takes for monitors' sound. Linux opens these
as `intel/sof-ipc4/wcl/sof-wcl.ri`, `intel/sof-ipc4/wcl/sof-wcl-openmodules.ri`,
`intel/sof-ipc4-tplg/sof-sdca-1amp-id2.tplg`, `intel/sof-ipc4-tplg/sof-sdca-mic-id4.tplg` and
`intel/sof-ipc4-tplg/sof-hdmi-pcm5-id5.tplg`.

From <https://github.com/thesofproject/sof-bin>, tag `v2026.09.2` (commit
`fcd5ae85ead7ecd67ff199335b61fac825843ca0`): the firmware from
`v2.15.x/sof-ipc4-v2.15/wcl/intel-signed/` and the topologies from
`v2.15.x/sof-ipc4-tplg-v2.15.1/`. Redistributable under `LICENCE.Intel`, from the same
commit: the BSD 3-clause license with Intel's limited patent grant, and the licenses of the
libraries the firmware is built with. Each file's SHA-256, but the monitors' topology's, is the
one Linux 7.2.15 logged loading it on the laptop on 2026-11-30.

    375688f46958291dc544aeae04d770e31caef0e6a622a765eed0d0f1a4f7bf18  sof-wcl.ri
    d763326a6a544b9348dfced92d385f821efe80f29eaa988283121946b3f33674  sof-wcl-openmodules.ri
    e7fadf0144db855614299376778734336a30d2a7c548325799c4a508dbe971bf  sof-sdca-1amp-id2.tplg
    ff6976a7ff2436b92ad9e35957b86247c23db104cb2eb9004eb12530d0dab20c  sof-sdca-mic-id4.tplg
    f7c62d88a4450a955f61356a03d1e22ad2c7bbb38c0e657e1cc055e038f0b1c4  sof-hdmi-pcm5-id5.tplg
