# Boot command line

The boot loader passes a command line to the kernel, which stores it for user-space
configuration. The Loader interprets `log=`, `trace=` and `keeplog=`. It propagates
the log and trace settings to child environments.

| Boot option | Environment | Meaning |
|---|---|---|
| `log=info,Vfs=debug` | `DESKTOP_LOG` | Default level and comma-separated `tag=level` overrides |
| `trace=loader,rpc` | `DESKTOP_TRACE` | Comma-separated trace categories, or `all` |
| `aslr=0` | none | Place everything the same way at every launch and on every boot: the kernel runs where it is linked and keeps its regions at their fixed places ([kernel layout](../kernel/layout.md)), the kernel's automatic placement starts at the bottom of each process's arena rather than at a random page, and the Loader gives programs and libraries bases in order from the bottom of the image half; see [address randomization](address-randomization.md). `tools/run.py --debug` adds it unless the command line names `aslr` |
| `smp=1` | none | How many processors to start. Absent starts every one the firmware describes |
| `x2apic=0` | none | Keep the local APICs in xAPIC mode on an x86 processor that offers x2APIC, unless firmware already switched them; see [arch/apic.h](../kernel/arch/x86_64/include/arch/apic.h) |
| `suspendd3=0` | none | PciBus leaves the devices' functions in D0 through a suspend to idle, for a device that does not come back from D3hot; see [drivers/README.md](../drivers/README.md#suspending-to-idle) |
| `sleep=idle` | none | The Acpi service suspends to idle on any machine, where it would otherwise suspend to RAM; see [services/acpi/acpi.md](../services/acpi/acpi.md#suspending) |
| `suspendprobe=5` | none | Seconds, at most 60, to wait after each step of a suspend to idle, logging how the processor package rested; see [kernel/suspend.md](../kernel/suspend.md#finding-what-holds-the-package) |
| `idledepth=0` | none | The deepest idle state a processor may use, counting from 0; see [kernel/idle.md](../kernel/idle.md#choosing-a-state) |
| `tlbtags=0` | none | The most address space tags to use: PCIDs on each x86-64 processor, where fewer than 2 turns them off, or ASIDs for an aarch64 machine; see [kernel/memory/memory.md](../kernel/memory/memory.md#address-space-tags) |
| `guestlarge=0` | none | Map virtual machines' memory in 4 KB pages alone; see [kernel/guests.md](../kernel/guests.md#large-pages) |
| `guestapic=0` | none | Have the kernel deliver virtual machines' interrupts on Intel processors that can do it themselves; see [kernel/guests.md](../kernel/guests.md#delivery-by-the-processor) |
| `pstates=0` | none | Processors keep the frequency firmware left them at, with no performance states given to the kernel. On a Mac this also leaves its clusters' speeds alone; see [kernel/performance.md](../kernel/performance.md#who-decides-what) |
| `hwp=0` | none | Leave Intel's hardware-controlled performance off, so the kernel chooses each processor's frequency from its `_PSS`, which also leaves thread placement off for want of the processors' capacities; see [kernel/performance.md](../kernel/performance.md#hardware-controlled-performance) |
| `hybrid=0` | none | On a machine with two kinds of processor, place threads without regard to kind, as on any other machine; see [kernel/scheduling.md](../kernel/scheduling.md#placement) |
| `watchdog=0` | none | Seconds the hardware watchdog waits for the kernel's next sign of life before resetting the machine, at least 45; `0` leaves it off. Absent is 60. See [kernel/watchdog.md](../kernel/watchdog.md#the-hardware-watchdog) |
| `panicrestart=0` | none | A panic halts the machine once its report is saved, where it would otherwise restart it; see [kernel/watchdog.md](../kernel/watchdog.md#restarting-after-a-panic) |
| `keepconsole=1` | none | Draw kernel output on screen, and keep drawing after a display driver takes it |
| `serial=0` | none | Send no kernel output or logs to the serial port but a panic's. The kernel waits for the port, so on a machine with a slow one, such as a Mac's at 115,200 baud, output takes about 7 ms a line |
| `user=desktopfs:<uuid>` | none | The volume mounted at `/User`, in place of the one volume marked as a user volume or the lock screen's question when several are; if it is encrypted, the lock screen starts at it. `user=none` means no `/User` or `/Home`. See [storage.md](../services/storage.md#the-system-and-user-volumes) |
| `keeplog=/Volumes/USB/log.txt` | none | Keep the log at this absolute path; see [kept logs](../services/output.md#kept-logs) |
| `audiotest=required` | none | Set by `tools/run.py test --audio`; the audio suite fails if no playback driver bound. `audiotest=recording`, set where the device also records, runs the microphone suite as well |
| `audiodevices=N` | none | Set by `tools/run.py test --audio` with more than one `--audio-device`; with two or more, the audio suite chooses between their outputs |
| `nettest=required` | none | Set by `tools/run.py test` when the machine has a virtio network device; the ethernet suite fails if no driver bound |
| `netecho=49152` | none | Set by `tools/run.py test` beside `nettest=`: the port of the TCP echo server it runs on the host, which the sockets suite reaches at 10.0.2.2 |
| `netdns=49153` | none | Set by `tools/run.py test` beside `nettest=`: the port of the DNS server it runs on the host, which the name resolution suite names in the network settings; see [name resolution](../services/network.md#name-resolution) |
| `netdns6=required` | none | Set by `tools/run.py test` beside `nettest=` when the host has an IPv6 DNS server, without which QEMU's router advertisements name none; the network suite then waits for the one they name |
| `netntp=49154`, `netntprefuse=49155` | none | Set by `tools/run.py test` beside `nettest=`: the ports of an SNTP server it runs on the host and of one that refuses, for the clock suite; see [the clock](../services/network.md#the-clock) |
| `nethttp=49156`, `nethttps=49157` | none | Set by `tools/run.py test` beside `nettest=`: the ports of its HTTP and HTTPS fixtures (`FixtureHandler`), for the TLS, curl and SSH suites |
| `netssh=49158`, `netsshuser=`, `netsshdir=` | none | Set by `tools/run.py test` beside `nettest=` when the host has `sshd`: the port it serves SSH on, the host user it logs in as, and a host directory the suite copies files into; see [the OpenSSH port](../ports/openssh/README.md#validation) |
| `netsmb=49162`, `netsmbuser=` | none | Set by `tools/run.py test` beside `nettest=` when the host has Samba: the port it serves SMB on and the user the suite logs on as; see [services/smb.md](../services/smb.md#tests) |
| `usbnettest=52:54:00:12:34:59` | none | Set by a headless `tools/run.py test` beside `nettest=`: the address of the USB network adapter the suite's `useUsbEthernet` has plugged in; see [drivers/ethernet.md](../drivers/ethernet.md#testing) |
| `software=testbus,testgpu,wirelesssim` | none | Devices with no hardware behind them, comma-separated, which the Device Manager offers as `software:<name>`; see [drivers/README.md](../drivers/README.md#enumeration-and-matching). Set by `tools/run.py test`: `testgpu` always, `wirelesssim` beside `nettest=`, and `testbus` where `endEnumeratingBus` runs |
| `testgpu=intel` | none | The GPU `software=testgpu` offers virtual machines is Intel's, rather than AMD's; see [services/vms.md](../services/vms.md#testing-the-gpu) |
| `btports=49159,49160,49161,49162,49163` | none | Set by `tools/run.py test` when it started RootCanal and the simulated Bluetooth peripherals: the ports of the control connections of the mouse, keyboard, phone, gamepad and headphones, which the suite reaches at 10.0.2.2; see [drivers/bluetooth.md](../drivers/bluetooth.md#testing-under-qemu) |
| `camport=49164` | none | Set by `tools/run.py test` when it started the simulated USB cameras: the port of their control connection, which the suite reaches at 10.0.2.2; see [drivers/camera.md](../drivers/camera.md#testing-under-qemu) |
| `headsetport=49165` | none | Set by `tools/run.py test` when it started the simulated USB headset: the port of its control connection, which the suite reaches at 10.0.2.2; see [drivers/usbaudio.md](../drivers/usbaudio.md#testing-under-qemu) |
| `bthci=1` | none | The Bluetooth driver logs every HCI packet, for [tools/btsnoop.py](../tools/btsnoop.py) to turn into a btsnoop file; the log then holds pairing's keys. See [drivers/bluetooth.md](../drivers/bluetooth.md#one-driver-every-controller) |
| `i8042mux=0` | none | The PS/2 controller driver leaves the controller's auxiliary devices merged on one port rather than multiplexing them; see [drivers/README.md](../drivers/README.md#multiplexing) |
| `iommu=0` | none | Leave every IOMMU as firmware left it rather than translating, for a machine whose devices do not work translated; the boot report still describes each unit. See [kernel/iommu.md](../kernel/iommu.md) |
| `iommugpu=0` | none | Leave a VT-d unit with only display controllers behind it as firmware left it, for a machine whose GPU does not work translated; its other devices stay translated. See [kernel/iommu.md](../kernel/iommu.md#the-kernels-part) |
| `iommutest=required` | none | Set by `tools/run.py test --iommu`, which adds QEMU's iommu-testdev: the suite's IOMMU test asks drivers/iommutest what translation let through and refused, and fails if it was not bound. See [kernel/iommu.md](../kernel/iommu.md#testing) |
| `wirelesstest=52:54:00:12:34:57` | none | Set by `tools/run.py test` beside `software=wirelesssim`: the address of the second virtio network device the simulated access points bridge to; the wireless suite fails if no simulated radio bound. See [drivers/wireless.md](../drivers/wireless.md#testing-under-qemu) |
| `measure=composition,writes` | none | Benchmarks the test suite runs besides its checks: `composition`, see [measuring composition](../services/windows.md#measuring-composition), `writes`, see [write throughput](../services/storage.md#write-throughput), `cachedreads`, see [reads that fail](../services/files.md#reads-that-fail), `fsync`, see [flush cost](../services/storage.md#flush-cost), `manyfiles`, see [many files](../services/storage.md#many-files), `fatwrites`, see [FAT write throughput](../services/storage.md#fat-write-throughput), `diskreads`, see [measuring and checking a disk's reads](../drivers/README.md#measuring-and-checking-a-disks-reads), `crypto`, see [testing and measuring](../services/storage.md#testing-and-measuring), `reservations`, see [measuring reservations](../kernel/memory/reservations.md#testing-and-measuring), and `heap`, see [the C library](README.md#the-c-library) |
| `tests=useExecutorQueue,channel-calls` | none | Set by `tools/run.py test --tests`: the test suite runs only the tests named, comma-separated; see [running some tests](../apps/testsuite/README.md#running-some-tests) |
| `keepgoing=1` | none | The test suite goes on after a test that fails, and names those that did at its end; see [running some tests](../apps/testsuite/README.md#running-some-tests) |
| `graphics=vulkan` | none | Set by `tools/run.py --graphics`; the test suite expects a Vulkan device only when it is `vulkan` |
| `composition=cpu` | none | The compositor composes on the CPU even where it could use the GPU; see [backends](../services/windows.md#backends) |
| `cursor=software` | none | The compositor draws the cursor even where the display engine could; see [input](../services/windows.md#input) |
| `power=off` | none | Set by `tools/run.py test`: how the suite ends, `off`, `restart` or `none` (it starts a shell); see [services/power.md](../services/power.md#testing) |
| `previouslog=Restarting-the-machine.` | none | Set by `tools/run.py test --power restart` and `--lockup` on the PC for the boot after the reset: text, hyphens standing for spaces, that the suite's `previous log` test requires in what the boot before kept; see [the kept log](../kernel/boot.md#the-kept-log) |
| `debughang=1` | none | The kernel stops a processor, or overflows a kernel stack, when a program asks with `debugHang`, as `logview --hang` and `tools/run.py test --lockup` do; without it the kernel refuses, since any program could stop the machine. See [kernel/watchdog.md](../kernel/watchdog.md#testing) |
| `lockuptest=soft` | none | Set by `tools/run.py test --lockup`: the suite's `lockup` test hangs a processor at dispatch level (`soft`) or with every interrupt masked (`hard`), or overflows its own thread's kernel stack (`stack`), or waits while the harness has QEMU raise a machine check exception (`check`); see [kernel/watchdog.md](../kernel/watchdog.md#testing) |
| `firstboottest=1` | none | Set by `tools/run.py test --disk`: the suite's `useFirstBoot` test checks that the user disk's data volume took the rest of the disk and an identity of its own; see [a first boot](../services/storage.md#a-first-boot) |
| `formattest=<guid>`, `replicatest=<guid>` | none | Set by `tools/run.py test`: the partitions of the blank disk it attaches, which the suite's `useFormatting` formats, the second for a replica; see [formatting a partition](../services/storage.md#formatting-a-partition) |
| `tpmtest=required` | none | Set by `tools/run.py test --tpm`; the suite's `useTpm` checks the TPM only with it; see [drivers/tpm.md](../drivers/tpm.md#under-qemu) |
| `installtest=write` | none | Set by `tools/run.py test --install`: `write` installs the system onto a disk with `boot` in its command line, `boot` checks the installed system on the second boot, and `fallback` the build the loader fell back to on the third; see [installing to a disk](../kernel/boot.md#installing-to-a-disk) |
| `gfxoff=0` | none | The AMD GPU driver keeps the graphics engine powered while idle; see [its README](../drivers/amdgpu/README.md#current-behavior) |
| `gfxcg=0` | none | The AMD GPU driver leaves graphics clock gating off; see [its README](../drivers/amdgpu/README.md#current-behavior) |
| `soccg=0` | none | The AMD GPU driver leaves the clock gating outside the graphics and video engines (the memory hubs, HDP and the PCIe interface) as firmware set it; see [its README](../drivers/amdgpu/README.md#current-behavior) |
| `displaydcc=0` | none | The AMD GPU driver's display scans out nothing compressed: it offers only the tiled layout and refuses a compressed present; see [its README](../drivers/amdgpu/README.md#compressed-surfaces) |
| `displaycg=0` | none | The AMD GPU driver leaves the display controller's clock gating as firmware left it, which on the laptop is off; see [its README](../drivers/amdgpu/README.md#waking-the-display) |
| `paneloff=0` | none | The AMD GPU driver leaves the laptop panel powered, with its link up and timing generator running, while the screen is blank; see [its README](../drivers/amdgpu/README.md#blanking-the-panel) |
| `hdmipoll=0` | none | The HDA driver does not read an HDMI codec's pins every two seconds while it waits for the codec's first unsolicited response; see [drivers/hda.md](../drivers/hda.md) |
| `wifipm=0` | none | The Intel Wi-Fi driver does not save power with the access point, so the radio's receiver stays on between beacons; see [drivers/wireless.md](../drivers/wireless.md#the-iwm-driver) |
| `wifibf=0` | none | The Intel Wi-Fi driver does not have the firmware filter beacons, so each one reaches the host; see [drivers/wireless.md](../drivers/wireless.md#the-iwm-driver) |
| `wifiax=0` | none | The Intel Wi-Fi 7 driver leaves 802.11ax out and joins 5 GHz networks at 802.11ac rates; see [drivers/wireless.md](../drivers/wireless.md#the-iwlmld-driver) |
| `wifidebug=2` | none | How much the Intel Wi-Fi 7 driver logs of its own steps at the debug level: 0 nothing, 1 each step of starting the firmware and each command it sends, 2 and more also what moves. Absent is 1 when the driver keeps debug lines and 0 otherwise; see [drivers/wireless.md](../drivers/wireless.md#the-iwlmld-driver) |
| `jackpoll=1` | none | The HDA driver reads a headphone jack every 100 ms even where the pin sends unsolicited responses when it changes; see [drivers/hda.md](../drivers/hda.md) |
| `macspeakers=1` | none | The Mac sound driver plays to the built-in speakers as well, which only software keeps from being damaged; see [drivers/audio.md](../drivers/audio.md#a-macs-speakers) |
| `amdgpufault=1` | none | The AMD GPU driver ends its checks with a fault that stops the first MEC, then resets the GPU and serves clients if that brings it back; see [its README](../drivers/amdgpu/README.md#resetting-the-gpu) |
| `amdgpucycle=1` | none | The AMD GPU driver suspends and resumes itself once bring-up settles, with the power on, so the panel goes dark and comes back; see [its README](../drivers/amdgpu/README.md#checking-without-sleeping) |

`keepconsole=`: Without it, the kernel draws nothing but a panic, and the screen
shows the boot splash until the compositor's first frame. Setting it draws the
kernel's output from entry onwards and keeps drawing after a display driver takes
the screen. The driver then draws over the kernel and the kernel over the driver,
which is why it is a bring-up tool rather than something to leave on. See
[the kernel console](../services/output.md#the-kernel-console).

Command-line values override the `system.boot` and `system.log` settings. `loglevel`
changes log levels after boot; see
[changing levels while running](../services/output.md#changing-levels-while-running). An empty `trace=` disables
configured tracing. Unknown keys and words without `=` are ignored. The shared
`logWalkSpecification` parser keeps Logger and fallback log filtering consistent.
The Loader also applies trace settings to the kernel through `traceControl`.

## Passing options

```sh
tools/run.py test x86_64 --headless --command-line "log=debug"
tools/run.py test aarch64 --headless --trace=loader,rpc
```

`--trace` appends a `trace=` option after the supplied command line. On QEMU virt,
`-append` becomes `/chosen/bootargs` in the devicetree. On the PC, the runner uses
`mcopy` to write `/EFI/BOOT/CommandLine.txt` into the boot image after
building it, which is where the EFI loader reads it. It writes the file on every
run, including an empty command line, so options from a previous run do not
persist. Changing these options requires no recompilation.

For a USB stick, [tools/deploy.py](../tools/deploy.py) accepts `--command-line`
with `write`, `update`, `system`, and `boot-args`:

```sh
tools/deploy.py write test --disk /dev/disk4 --command-line "log=debug keeplog=/User/log.txt"
tools/deploy.py update test --disk /dev/disk4 --command-line "log=info"
tools/deploy.py boot-args test --disk /dev/disk4 --command-line ""
```

The command line is written to the stick's EFI partition before ejecting, without
changing the source image. An explicit value overrides arguments supplied by
`--image`; an empty value clears them. When `--command-line` is omitted, `write`
uses the image's arguments, `update --image` copies the image's arguments, and
`update` without `--image` and `system` leave the stick's arguments unchanged.
`boot-args` without `--command-line` clears the arguments.

### On an installed system

Every [boot partition](../services/files.md#boot-partitions) is read only to
programs without `vfs:boot`, so a shell cannot write the file. From the launcher's
Run row:

```sh
sysinstall --set-command-line "log=info keeplog=/Home/Kept.log"
```

writes it beside the loader that started this boot, as the loader says
(`systemBootSource`), so the next boot of the same build reads it: `\EFI\DesktopOS\`
on a disk `sysinstall` installed to, or a stick's `\EFI\BOOT\`. `sysinstall --list`
shows that directory and its command line. [Editor](../apps/editor/README.md) can
change it too, opened on that `CommandLine.txt`: saving it asks on the trusted path.
`sysinstall` refuses a line of more than 511 bytes, or of more than one line. It
writes the new line to `CommandLine.txt.new`, flushed and read back, and then
replaces the old file; FAT cannot rename over a file, so the old one goes first, and
a stop between the two leaves no file, which the next boot reads as an empty line. A network boot's line is its server's
(`tools/netboot.py serve --command-line`). An install sets the installed build's
with `--command-line` ([installing to a disk](../kernel/boot.md#installing-to-a-disk)).

## Kernel interface

[commandline.cpp](../kernel/kernel/commandline.cpp) copies the firmware string into
a fixed 4 KB buffer (`kCommandLineCapacity` in
[command_line.h](../common-include/desktop/command_line.h)) before its source memory
becomes unavailable. Longer strings are truncated, as they are by the PC's EFI loader,
which passes the line on in a buffer of the same size. `tools/run.py`,
`tools/drive.py` and `sysinstall` refuse a line longer than 4,095 bytes rather than
boot with its last options lost. The kernel reads the few options it acts on before
any program runs, and stores the whole line for programs.

`systemCommandLine(buffer, length)` is unprivileged. `length` is the buffer's
capacity on entry; the whole NUL-terminated line is copied when it fits, and
otherwise nothing is and the call returns `kBufferTooSmall` with `length` set to the
size needed, terminator included. Callers can query the size with zero capacity and
need not depend on the kernel's limit. See
[system.h](../common-include/base/system/system.h) for the declaration.

[trace.md](trace.md) lists trace categories. [output.md](../services/output.md)
describes Logger configuration and the debug-port fallback.
