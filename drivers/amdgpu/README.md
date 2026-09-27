# AMD GPU driver

AmdGpu drives the integrated GPU of Raven-family APUs: Raven (`pci:1002:15dd`),
Picasso (`pci:1002:15d8`) and Raven2, which shares Raven's device ID and is told apart
by its strap revision. These are GFX9 (Vega) parts with a DCN 1.0 display engine, a
PSP 10 security processor and an SMU 10 power controller. It is built for x86-64 only.

## Current behavior

The driver identifies the chip, reports the state firmware left it in, asks the SMU
what it is running, reads the firmware the PSP will load, maps the carve-out, and
starts the PSP and has it load the engines' firmware. Its register writes are the
SMU's mailbox and the PSP's ring. On binding it:

1. Checks the vendor and device ID in configuration space against its chip table.
2. Maps the register BAR (BAR 5). The firmware framebuffer lies in BAR 0 of the same
   function, so PciBus sizes BAR 5 with decoding left on; see
   [BAR sizing](../README.md#enumeration-and-matching).
3. Logs the variant, the frame buffer's range in the GPU's address space and in
   physical memory, and a fixed set of registers: memory size, straps, frame buffer
   location, the graphics block's status and engine control registers, and the PSP
   and SMU message registers.
4. Calls `logSync`, then sends the SMU the four queries amdgpu starts with,
   `GetSmuVersion`, `GetDriverIfVersion`, `GetMinGfxclkFrequency` and
   `GetMaxGfxclkFrequency`, and logs the answers. None changes the SMU's state. The
   mailbox handshake, in [smu.cpp](smu.cpp), is amdgpu's `smu10_smumgr.c`: wait for
   the previous response, clear it, write any argument, write the message, and wait
   for the new response, each wait bounded at 100 ms.
5. Reads the firmware the PSP will load from `/Desktop/Firmware/amdgpu`: ASD, SDMA,
   CE, PFP, ME, both MECs and the RLC, whose file depends on the package; see
   [firmware/README.md](../../firmware/README.md). Each file must pass amdgpu's one
   check, that its header's size is the file's, and hold its image within it. The
   versions are logged. Only Picasso's files are installed, so a Raven or Raven2 logs
   that its files are missing.
6. Maps the whole carve-out write-combining, as amdgpu maps the GPU's memory for the
   CPU, through a physical pageset at the location the memory controller reports; the
   manifest grants `physical-memory` for it. The kernel refuses a physical pageset
   over memory its allocator manages, so a machine whose firmware reported the
   carve-out as RAM would fail here rather than share it. The driver
   checks CPU access by writing 64 bytes 1 GiB in, reading them back, and restoring
   what was there, far from the firmware framebuffer at the start and the PSP's
   region at the end.
7. Logs both memory hubs' apertures and translation controls as firmware left them,
   then starts the PSP as amdgpu does, calling `logSync` before each step: gives it a
   4 KiB kernel-mode ring and waits for its answer, then sends `SETUP_TMR` to reserve
   the top 4 MiB of the carve-out as its trusted region and waits up to 2 s for the
   fence. The ring, fence and 1 KiB command buffer are in the 4 MiB below. Unlike
   amdgpu, the driver programs neither hub first; every address it gives the PSP is in
   the frame buffer, which firmware placed. See [psp.cpp](psp.cpp).
8. Has the PSP load the SDMA, graphics (CE, PFP, ME), compute (MEC1 and MEC2) and
   RLC firmware, one `LOAD_IP_FW` command per image in amdgpu's order, each copied
   page-aligned into a staging area in the same 4 MiB and preceded by `logSync`. As
   amdgpu does, each compute file becomes two images, the engine's and its jump
   table's, and the RLC file four, its three save/restore lists before the RLC's own.
   Twelve images in all, about 700 KiB. Video and display firmware, ASD and the trusted
   applications are not loaded. Loading starts nothing; every engine stays halted.

It presents the device class `gpu` and serves no interface yet. It is not a `display`
driver, so the Device Manager still gives the firmware framebuffer to FirmwareFb.

Every address comes from the hardware at run time: BARs from PCI enumeration, and the
frame buffer from the memory controller's own registers. The chip table in
[registers.h](registers.h) holds only per-chip facts: register offsets and the IP
base table, taken from Linux's amdgpu, which is MIT licensed. The Raven family uses
the Vega 10 base table, as amdgpu's `soc15_reg_base_init` does.

QEMU emulates no AMD GPU, so this driver runs only on hardware.

## Reference data

On 2026-09-27 Linux 7.2.5 was booted on a Ryzen 5 PRO 3500U (Picasso, device `15d8`,
PCI revision `d2`, HP EliteBook 745 G6, BIOS R74 01.33.00). The captures stay outside
the repository. Among them is a trace of every register access amdgpu made while
binding: 34,455 reads and writes, with no events dropped. To make it, the machine was
booted with `modprobe.blacklist=amdgpu`, and the driver was then bound with the
`amdgpu` trace events enabled, so it started from the state firmware left.

The same day this driver ran on that machine (commit `1e9657ff`, test build,
`keeplog=1`) and read the registers below. Each matches the first value amdgpu read in
the trace, except `RLC_CNTL`, which amdgpu first read only after loading firmware
through the PSP; a dash marks a register it did not read before writing.

| Register | This driver | Linux trace | Meaning |
|---|---|---|---|
| `RCC_CONFIG_MEMSIZE` | `00000800` | same | 2048 MiB carve-out |
| `RCC_DEV0_EPF0_STRAP0` | `312d15d8` | same | strap revision 1, so not Raven2 |
| `MC_VM_FB_LOCATION_BASE`/`TOP` | `f400`/`f47f` | same | GPU range `f400000000`-`f47fffffff` |
| `MC_VM_FB_OFFSET` | `00000060` | same | physical `60000000`-`dfffffff` |
| `GB_ADDR_CONFIG` | `24000011` | same | before amdgpu's golden value `24000042` |
| `GRBM_STATUS` | `00003028` | - | idle: command FIFO space, depth and color blocks clean |
| `GRBM_STATUS2` | `00000008` | - | idle |
| `CP_ME_CNTL` | `15000000` | same | graphics front end (ME, PFP, CE) halted |
| `CP_MEC_CNTL` | `50000000` | - | both compute micro engines halted |
| `RLC_CNTL` | `00000000` | `00000001` after PSP loading | RLC stopped |
| `MP0_SMN_C2PMSG_33` | `80000000` | same | read once, first, by amdgpu |
| `MP0_SMN_C2PMSG_81` | `0000007e` | - | nonzero; PSP 11 reads that as its secure OS running |
| `MP1_SMN_C2PMSG_90` | `00000001` | same | SMU mailbox idle, last response OK |

On that machine the carve-out is the gap in the firmware memory map between low RAM
and the PCI window. The processor reaches all of it at its physical address, so an
APU needs neither BAR 0 nor a contiguous DMA pool to reach its frame buffer. BAR 0 is
a 256 MiB window, BAR 2 holds the doorbells (2 MiB), and BAR 5 the registers
(512 KiB). The function has three MSI-X vectors.

In the trace amdgpu sent the SMU 34 messages, every one answered OK. Its first
queries returned firmware `041e5d00` (4.30.93), driver interface 6, and a graphics
clock range of 200 to 1200 MHz; each answer came within about 150 polls of the
response register. This driver's queries (commit `2ea2f90f`) returned the same four
values on the same machine.

The firmware files' versions match those amdgpu reported in debugfs: ASD `210000ed`,
SDMA `a9`, CE `50`, PFP `c3`, ME `a7`, MEC and MEC2 `1d8`, and RLC `6f`. On the same
machine this driver (commit `56c6bdd7`) read the same versions from the installed
files, chose `picasso_rlc.bin` for PCI revision `d2`, and mapped the carve-out, whose
probe write read back.

In the trace amdgpu programmed both memory hubs and the interrupt ring before its
first PSP access. It then created the ring at GPU `f400fa1000` (4 KiB, type 2), which
the PSP answered with `80020000`, and submitted twenty commands back to back, each a
64-byte frame advancing the write pointer by 16 dwords; one more followed much later.
Completion is a fence in memory, so no register polling appears. amdgpu placed the
trusted region at `f47fc00000`, the top 4 MiB, and its allocator reported no part of
the carve-out reserved by firmware.

The trace records registers, not the commands in memory, but amdgpu's code accounts
for its twenty: `SETUP_TMR`, fifteen `LOAD_IP_FW` (this driver's twelve, video, and
the display microcontroller's two), ASD, and the trusted applications, one of which
fails with status `0x7` on every boot.

Linux loads the graphics, compute and SDMA firmware through the PSP on this chip. One
PSP `LOAD_TA` fails with status `0x7` on every boot, and Linux continues. Loading with
`amdgpu.fw_load_type=0` (direct loading) oopsed before any firmware was loaded:
that path omits the PSP and powerplay blocks, and the display code dereferenced the
missing powerplay object. So it is unknown whether the hardware accepts direct
loading. The SMU's firmware (4.30.93) is part of the system firmware; the driver only
sends it messages.

## Proposed bring-up

This section is a proposal. Each step is meant to be one hardware boot, compared
against the trace:

1. **SMU.** Done as far as it is needed now; see [Current behavior](#current-behavior).
   The trace shows that firmware leaves the graphics block powered and that Linux
   never sends `PowerUpGfx`. GFXOFF, which powers the block down while idle, stays
   off until the driver sends `EnableGfxOff`, which amdgpu does only after its init.
   The one power message SDMA needs is `PowerUpSdma`, which amdgpu sends just before
   starting it.
2. **The PSP.** Done; see [Current behavior](#current-behavior). The trusted region
   and ring were confirmed on the laptop with commit `2a334d57`, before any memory
   hub was programmed. This comes first because firmware leaves every engine halted
   with no firmware loaded: in the trace amdgpu's PSP ring traffic starts before its
   first SMU message, and it touches no SDMA register until the PSP has loaded
   firmware. amdgpu also sets up GMC 9's system aperture and a VMID 0 GART before
   this; neither is needed while everything the GPU reads is in the carve-out.
3. **SDMA.** One SDMA ring. The first milestone is an SDMA fill of a carve-out buffer
   followed by a fence written to memory, which the driver polls, so interrupts are
   not yet needed.
4. **Interrupts and the graphics engines.** The IH ring on an MSI-X vector, so
   fences can wake waiters, then the graphics ring and one compute queue completing an
   end-of-pipe fence.
5. **Per-process address spaces.** A VMID per context with four-level GPUVM page
   tables.
6. **Vulkan.** RADV from the pinned Mesa with the ACO compiler, over a DesktopOS
   winsys replacing its libdrm_amdgpu calls, as
   [the Venus backend](../../ports/mesa/vn_renderer_desktop.c) replaced virtio's.
   vkinfo and the Graphite test then run unchanged.
7. **Presentation.** Render into the firmware framebuffer, which is in the
   carve-out, then flip by rewriting the display engine's surface address, without
   porting amdgpu's display core. Mode changes wait for a display driver.

Clock and power gating, video decode, RAS and GPU reset are left out; until reset
exists, a hang needs a reboot.

Architectural work this needs:

- **A device-neutral GPU interface.** [gpu.capnp](../gpu.capnp) carries Venus
  capsets, blob IDs and virtio flags. Contexts, memory objects, mappings, submission
  and the [progress page](../../user-include/gpu/progress.h) should become a common
  core, with device-specific parts beside it.
- **Pinned system memory.** Buffers outside the carve-out need pages that stay
  resident with known physical addresses for as long as the GPU can reach them.
  Scattered pagesets are not pinned today.
- **Logs from hardware.** The laptop has no serial port or network driver, and a hung
  GPU can take the screen with it. The [kept log](../../services/output.md#kept-logs)
  survives on the stick's data volume on a boot with `keeplog=1`; each step that can
  hang should call `logSync` first, so the lines saying what it was about to do are
  stored.
