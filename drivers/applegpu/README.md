# Apple GPU driver

AppleGpu drives the GPU of a MacBook Pro with an M1 Pro (`dt:apple,agx-t6000`), and serves it to
programs as the [Apple native context](../gpu.md#the-apple-native-context) through the
[native GPU service](../gpuservice/README.md). It is adapted from Asahi Linux's driver, under the MIT
half of that driver's license, and the notice is in each file that takes from it.

A processor of the GPU's own runs Apple's firmware, which takes work from queues in memory, schedules
it on the GPU, turns the GPU off when there is none, and keeps its clocks and power within limits. The
driver starts the firmware, keeps the page tables, and turns each job a program submits into the
structures the firmware reads.

## The firmware

The firmware is what the Mac came with, which the boot loader leaves loaded. Its structures belong to
one version, macOS 13.5's ([firmware.h](firmware.h), [jobs.h](jobs.h)), and the driver refuses a GPU
whose devicetree node names another (`apple,firmware-compat`). It is an
[RTKit](../rtkit/README.md) coprocessor with two more endpoints, one to hand it its start-up data and one
for the doorbells that tell it to look at a queue.

What the firmware needs to know of the machine is worked out by the boot loader, which leaves three
tables in memory the GPU's node names: `hw-cal-a`, `hw-cal-b` and `globals`. They hold every clock,
voltage and power limit. The driver copies them as they are and adds only the list of registers the
firmware works, each range of which is a constant of the machine. The driver therefore sets no
voltage, clock or power limit of its own.

The two talk through rings in memory ([channel.h](channel.h)): one for each kind of job at each of four
priorities, one for control messages, and one each for what the firmware has to say: that stamps have
changed, its log, its trace, its statistics.

The start is logged as "Started /soc/gpu@406400000: generation 13, revision 20, with 16 of 16 cores."
A GPU that does not start is logged with the reason and offered to no one, and the machine draws on the
processors.

## Memory

The GPU reaches memory through an MMU of its own, with no IOMMU in front of it, and the driver writes
its tables. So the driver could have the GPU reach any memory, which [the kernel's
documentation](../../kernel/iommu.md) lists with the other devices nothing confines. It maps memory it
allocated, and the registers above, and nothing else. Pages are 16 KB. The kernel gives it device memory
in runs of that size, aligned to it, though its own pages are smaller.

### Address spaces

An address is 40 bits, in two halves ([pagetable.h](pagetable.h), [mmu.h](mmu.h)):

- **The lower half** is each address space's own. A client's is all its own but the first page, which
  catches null pointers, and the last two, one of which the firmware uses. The client chooses where its
  buffers go. It gives a part of at least 512 MB to the driver (`kernel_start` to `kernel_end`), which
  keeps there what the GPU reads and writes for the client's jobs besides its buffers: the tiler's
  buffer and lists, and the state of each queue.
- **The upper half** is the same in every address space. The firmware's own memory and everything the
  driver shares with it are there. A page's protection says what the GPU may do with it and what the
  firmware may, separately ([`protection`](pagetable.h)), and the GPU, running a client's work, may
  write nothing of the upper half and read only what the firmware has it read.

The GPU has 64 address spaces at a time, the first of which is the firmware's. A client's takes a place
in the table when it has work and keeps it until another needs it, as the one unused longest gives its
own up.

The table and the first level of the upper half are shared with the firmware, which changes them too.
`Mmu::Turn` is the lock the two take turns with. What the GPU has cached of a translation is dropped with
`deviceInvalidate`, since the GPU listens to the processors' own invalidations but only the kernel may
issue them.

### What the firmware caches

The firmware caches some of what it reads, and can write a line back after the driver has used the
memory for something else. So a piece of such memory is set aside when it is freed, and reused only after
the firmware has been asked to drop its cache ([`Heap`](memory.h)). The driver asks once 4 MB or 1024
pieces are set aside, and submissions wait for the answer at four times that. Memory both sides write
is mapped uncached and needs none of this.

## Jobs

A client's queue ([client.h](client.h)) is a queue of the firmware's for each kind of job it has used:
vertex, fragment and compute. A scene is a vertex job and a fragment job, and the fragment job waits for
the vertex job. Each firmware queue with work has a *stamp*, a number the GPU counts up as each job ends,
and anything that waits waits for a stamp to reach a value. There are 128, and a queue gives its own
up when it has nothing left to do.

`Queue::submit` takes the commands of one submission, at most 64 jobs, and runs them in order:

1. It checks every command and attachment, so a submission is refused as a whole or not at all.
2. It waits until all of it fits: room in the queues and rings, stamps, a place for the tiler's buffer
   and one for the address space.
3. It builds each job ([render.cpp](render.cpp), [compute.cpp](compute.cpp)). The firmware runs a job as
   a list of small steps, which set registers, start the GPU, wait, and write the times asked for.
4. It gives the firmware all of them at once.

Waiting for other submissions is the client's, as with the other GPUs' contexts: a submission reaches
the driver once what it depends on is done.

### The tiler's buffer

The GPU sorts a scene's triangles into tiles before it draws any, and keeps them in a buffer
([tiler.h](tiler.h)). A scene that does not fit is drawn in parts: what there is so far is drawn, and the
space used again. That is correct and slower. Each client's queue has a buffer, which the driver makes
larger for the next scene when one did not fit, and while a scene runs if the firmware asks, up to 822 MB.
It is the client's memory and is charged to it.

## Faults

The firmware takes a job off the GPU when it reads its commands from an address with nothing behind it, or
runs for more than about 200 ms. It writes down which job it was, tells the driver, and waits. The
driver ends that job with an error and lets the firmware go on. Nothing else is lost, other clients' jobs
go on, and the GPU is not reset. The error is logged as "a job could not finish", with the address where
the GPU gives one.

Shaders have it easier. Under the fault control the boot loader sets (0xb), one that reads an address with
nothing behind it reads zeros, and what it writes there is dropped. Clients are told so, with the
`SOFT_FAULTS` feature, and Mesa leaves out bounds checks that it makes needless.

A job that could not finish loses its [context](../gpu.md#client-isolation), since what it drew is
incomplete. It counts against the program if the firmware names its stamp, or the GPU gives an address and
the job is in the address space that faulted. Any other that was stopped with it ends too, as killed,
which counts against no one. Where neither is known, every job that was stopped is to blame.

Firmware that crashes, or does not answer within a second, cannot be started again without restarting
the machine. Every context is lost, no more are made, and the log says why.
