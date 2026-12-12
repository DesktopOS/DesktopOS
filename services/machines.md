# The Machines service

`Machines` ([machines.cpp](machines/machines.cpp)) runs Linux in a virtual machine, a *guest*, for
the `linux` command. It serves `Machines` ([machines.capnp](machines/machines.capnp)) as `machines`,
which the full-access programs a person runs declare ([manifest.h](loader/manifest.h)). It starts
one guest and gives it every command, and a [monitor](#the-monitor) program runs that guest on the
kernel's [guests](../kernel/guests.md).

The monitor runs on x86_64 only, with AMD's SVM. Elsewhere, and when the kernel turned guests off
for the machine, `Machines.run` is `kNoCall`.

## Running a command

```
linux [command [argument ...]]
```

[linux.cpp](machines/linux.cpp) runs a command in Linux, or a login shell without one, and exits as
the command does: with its exit code, or 128 plus the number of the signal that ended it.

- **On a terminal**, when its input and output both are one, the command gets a terminal of the same
  size in Linux, with `TERM` and `COLORTERM` passed on, and a change of size follows it. The host's
  terminal is raw while the command runs, so keys such as Control-C reach Linux's terminal, which
  signals the command there. `linux` puts the terminal back as it exits, and when it is ended.
- **Otherwise** its input, output and errors are pipes: what `linux` reads is the command's input,
  and the end of it closes the command's, and the command's output and errors are `linux`'s.
- **Ending `linux`** hangs up on the command: Linux sends its process group `SIGHUP`.

Commands run as root, starting in root's home directory, with a base environment of `PATH`, `HOME`,
`USER`, `LOGNAME`, `SHELL` and `LANG`. A command that cannot be found or started exits with 127,
after a line saying why, as a shell's does.

`linux` says, and exits with 1, when Linux is not installed, when the computer cannot run virtual
machines, and when the guest could not start or stopped while the command ran. The Machines
service's and the monitor's log lines say why.

## The service

`Machines.run` is `kNotFound` without the Linux component, `/User/Apps/Linux/Kernel` and
`/User/Apps/Linux/System.img` ([below](#the-guest)). The first starts a monitor, which asks the
service for the guest (`MachineHost.start`). The service makes it with `guestCreate`, paid for by
the monitor, and answers with the guest, the pages of the component's files, and the guest's size:

- **Processors:** as many as the computer has, up to `kGuestMostVcpus`.
- **Memory:** half the computer's, from 512 MiB to 4 GiB, in 2 MiB steps. A page costs nothing
  until Linux touches it.

Callers that arrive while the guest starts wait for it. Each gets a session: one end of a channel
whose other end the monitor takes with `MachineHost.next` and connects to Linux, and on which the
caller speaks the [agent's protocol](machines/agent.md).

The guest stops after five minutes with no session. The monitor asks first (`MachineHost.stop`),
naming how many sessions it has taken, and the service agrees only if it has given no more, so a
session given as the monitor asks is not lost: the monitor goes on, and asks again later. Once the
service has agreed, a new caller starts a new monitor. When a monitor ends, its sessions close.

## The monitor

`Monitor` ([monitor/main.cpp](machines/monitor/main.cpp)) is a tool the service launches for each
guest, restricted to the log and the channel it is started with, as a
[background program](../library/loader.md#background-programs), so that it is asked to end as the
machine stops. One thread runs each of the guest's processors; another
([sockets.cpp](machines/monitor/sockets.cpp)) moves bytes between the sessions and the guest.

The guest is a PC with nothing of a PC's but its processors
([machine.cpp](machines/monitor/machine.cpp)):

- **Memory** below 3 GiB, less the display's range below 1 MiB, and from 4 GiB for the rest. The
  monitor maps the same pages into itself to read and write what Linux shares with its devices
  ([memory.cpp](machines/monitor/memory.cpp)).
- **The system image** at the first gigabyte boundary above the memory and 4 GiB, mapped to read
  and run but not write.
- **Interrupts:** the kernel's x2APIC on each processor, and an I/O APIC with 24 pins, edge only
  ([ioapic.cpp](machines/monitor/ioapic.cpp)). A multiprocessor table at `0xf0000` names the
  processors, the I/O APIC and its pins. There is no ACPI, PIC, PIT or PCI.
- **Devices:** four virtio-mmio devices from `0xd0000000`, on pins from 5, which the kernel's command
  line names ([virtio.cpp](machines/monitor/virtio.cpp), [devices.cpp](machines/monitor/devices.cpp)):
  a console, whose output goes to the log, vsock ([sockets.cpp](machines/monitor/sockets.cpp)),
  the system image as persistent memory, and entropy. A device's registers are reached through
  instructions the monitor decodes ([decode.cpp](machines/monitor/decode.cpp)): moves to and from
  memory, and moves with zero extension.
- **Processor identity:** the host's features less those the kernel does not switch for a guest,
  KVM's signature with no features of its own, which keeps Linux in x2APIC mode, and the time
  stamp counter's rate. Memory type ranges are on, all write-back.
- **Model-specific registers:** those the kernel keeps, and a few Linux sets that change nothing
  here. Any other raises a general protection fault, as on a processor without it.
- **Ports** read as zero, which tells Linux there is no PIC or PIT, except the first serial port's
  status. A write to the keyboard controller's or the reset control port's reset stops the guest.

Linux starts in 64-bit mode at its kernel's entry, with an identity map of the first 4 GiB, its
boot parameters and a memory map, as a boot loader leaves it. The first processor's start-up
interrupts to the others start their threads in real mode.

The guest stops when every processor halts with its interrupts off, as Linux's `poweroff` leaves
them, or when one resets, as a panic does: the monitor ends, and logs a reset as an error.

### Debugging

With `--command-line log=info,Monitor=debug` (`tools/run.py`), the monitor gives Linux
`earlyprintk` on the first serial port and leaves out `quiet`, so the whole of Linux's log reaches
the console, from its first line. It also logs each model-specific register Linux reaches for that
the monitor does not keep.

## The guest

The Linux component is built in DesktopOS-Ports (its `linux` port) and installed in
`/User/Apps/Linux`: `Kernel`, a Linux kernel built for this guest, and `System.img`, an EROFS image of
an Alpine Linux userland with the agent. Linux reads the image in place: it is persistent memory,
which Linux maps rather than copies, so programs run from the host's file pages. Nothing in Linux
writes to it; `/tmp`, `/run`, `/root` and the rest that change are memory, and are lost when the
guest stops.

The agent is Linux's first process. It mounts what the image needs, tells the monitor it is ready,
takes the time from it, and runs the commands sessions ask for. Its protocol is
[agent.md](machines/agent.md).

## Testing

The suite's `linux` runs `linux` with pipes and on a terminal, and checks exit codes, output, a
missing command and the terminal's size. It skips itself when the Linux component is not installed,
and under QEMU with more than one processor, as `guests` does
([kernel/guests.md](../kernel/guests.md#testing)). Install the component in the test media first:

```bash
(cd ../DesktopOS-Ports && ./ports.py install linux --mode test --arch x86_64)
tools/run.py test x86_64 --headless --tests linux --command-line smp=1
```

A rebuilt data volume, as after a change to the test media, does not have it, so install it again
after building. Under QEMU's emulation Linux starts in about 4 seconds (that command, on an M4 Mac
mini, 2026-12-11). A production build took 565 ms, once (`linux` in a Terminal,
`tools/drive.py run x86_64 --command-line smp=1`, the same computer and date).

## Limitations

- **No network**, and no host folders: a command starts in root's home whatever folder `linux` was
  run from.
- **One guest**, shared by every command, with root's identity.
- **Nothing installs the component** but `ports.py install`.
- **Untried on a real computer.**
