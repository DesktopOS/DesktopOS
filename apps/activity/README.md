# Activity

`Activity` shows what the machine is doing, in a window: its processes and their threads, the
processors', memory's, GPUs' and power's use over the last readings, and what its sensors measure.
It is opened from the
launcher, run as `Activity [page]`, or opened on a page by an `activity:` URL, such as
`activity:memory`, as the [meters on the bar](../../services/meters.md) open it. It runs as a
[single instance](../../services/open.md#single-instances): opening it again brings its window
forward, on the page the opening names.

Its figures are the [Stats service](../../services/stats.md)'s and the
[Power service](../../services/power.md)'s battery status, the same the command-line tools report,
formatted by the same code as `free` and `top` ([text.h](../stats/text.h)). A thread of its own
takes each reading ([reader.h](reader.h)), since the clients wait on each answer, and hands it to the
window, so the window draws on while a service is slow to answer. [model.h](model.h) works out shares
and rates from each reading and the one before it, and keeps the last 60 of each for the graphs, so a
graph spans a minute at the usual interval. The [meters on the bar](../../services/meters.md) read
and reckon with the same two, so the bar and the window agree.

## Pages

The pages are a [tab control](../../library/ui/README.md#tab-controls)'s; Control with 1 to 6 shows
each, and Control+Tab and Control+Shift+Tab the next and previous.

**Processes** is a table of the running processes and the kernel, which `ps -a` and `top` list too:
each one's name and identity, whether it is running or exiting, its share of the processors over the
last interval, the processor time it has used, the memory it owns, and its threads. The share counts
one processor busy throughout as 100%, as `top` does, so a process running on several processors at
once shows more, up to 100% for each, and the shares add up to the Processor page's use times the
number of processors. A process first seen in the latest reading has no share yet. The memory is what its page limit counts, its owned pages
([services/stats.md](../../services/stats.md#memory-and-allocators)). The table is an outline: a
process's triangle shows its threads beneath it, with their names, states, shares and times, which
Activity then reads with every reading. A click on a column's header sorts by it; it is sorted by
share, busiest first, to begin with, and rows that read the same go by name, so they hold still
from one reading to the next. The selection stays on the process or thread it was on as rows move.
A Linux guest's monitor shows Linux's processes beneath its threads, by Linux's own process IDs,
times and resident memory ([services/machines.md](../../services/machines.md#what-runs-in-a-guest)).
While they are shown, each reading wakes a guest that is not paused and keeps it from pausing.
They cannot be ended from Activity.

**End Process…** asks the selected process, or a selected thread's process, to stop, as `kill`
does: a program that listens for the request can save its work first, and one that does not ends
at once. **Force End Process…** ends it outright, as `kill -9` does. Each asks first, and the
table's context menu has both. The [Loader](../../library/loader.md#ending-a-chosen-program) ends
it for Activity, which declares `loader:signal`, and refuses a program the machine cannot run
without, which Activity then says; a service or driver ended is started again. The kernel's row
cannot be ended.

**Processor** graphs every processor's use together and each one's alone, with the performance
state each last asked for where it has them, and gives how many processors, processes and threads
there are, how long the machine has been up, and how many calls processors had one another run by
interrupt each second ([kernel/idle.md](../../kernel/idle.md#seeing-what-happened)).

**Memory** graphs the memory in use, with the cache stacked on it, and lists what `free` does: the
total, what is in use, free and cache, the kernel's own memory and what it is made of, what was
reserved at boot, what is held compressed and in how much, the pressure the kernel reports, and the
faults that had to reclaim cache and the pages decompressed since boot. In use means neither free nor
cache, as everywhere ([text.h](../stats/text.h)).

**GPU** shows each GPU a driver serves to programs, as `Stats.gpus` relays it
([services/stats.md](../../services/stats.md#gpus)): how busy it has been, by its firmware's count
where it keeps one and otherwise by the work its graphics ring retired, its clocks, whether its
graphics engine is powered, each ring's share of the last interval and the submissions it holds,
and the programs whose work it ran, busiest first, as the driver names them. The AMD and Intel
drivers report; another GPU says its driver does not, and a machine whose display has no GPU serving
programs, as QEMU's has not, says there is no GPU use to show.

**Power** shows each battery the firmware describes: its charge, whether it is charging or
discharging and at how many watts, the time left or to full where the firmware gives it, how much it
holds against what it was made to hold, its charge cycles and voltage, and a graph of the first
battery's rate. It says whether the power adapter is plugged in, and where the processor counts its
energy ([kernel/energy.md](../../kernel/energy.md)), graphs the package's draw and gives that of the
cores, graphics, memory and whole machine, or each core's, as the processor counts them. A graph of
watts says what its top stands for, which rises in steps as the readings do. Where the processor
reports on its package ([kernel/package.md](../../kernel/package.md)), which only Intel's do, it also
gives what limits its speed now and has since power on, how long its power limits have held it back,
those limits, and the share of the last interval the package spent in each of its idle states.

**Sensors** is a table of everything that measures something about itself or the machine, as
`Stats.sensors` gathers it ([drivers/sensors.md](../../drivers/sensors.md)): the processors, the
system board, the SSD, the GPU and the Wi-Fi card, each with its sensors beneath it, which its
triangle hides. A temperature or a fan's speed has what it reads now, the least and most it has read
since the window opened, and the value the device acts at and the one it turns off at, where it gives
them; a fan's limit is its top speed. A time or a count has only what it reads now, and a sensor that
answers in words has them after its name. Above the table is a graph of the last temperature or fan
selected, or of the first. Reading the sensors wakes the processors and some devices, so it is done
only while this page is shown: the least and most cover only those readings, and the graph starts
again each time the page is shown.

The status bar gives how many processes and threads there are, the processors' and memory's use,
and the first battery's charge.

## Commands

The window's [commands](../../library/ui/commands.md), which its menu lists and its keys run, in
this order:

| Command | Id | Keys | |
|---|---|---|---|
| Processes, Processor, Memory, GPU, Power, Sensors | `page-processes` … `page-sensors` | Control+1 … Control+6 | Show the page, the one shown chosen |
| Next Page, Previous Page | `next-page`, `previous-page` | Control+Tab, Control+Shift+Tab | |
| End Process…, Force End Process… | `end-process`, `force-end-process` | Delete, Shift+Delete | End the selected process, asking first; see Processes |
| Update Speed › Every Half Second … Every 5 Seconds | `update-half-second`, `update-second`, `update-two-seconds`, `update-five-seconds` | | How often it reads, the one in use chosen |
| Meters on the Bar… | `meters` | | Opens Settings at `settings:system.meters`, which chooses the [meters on the bar](../../services/meters.md) |
| Settings | `settings` | Super+, | |
| Close | `close` | Control+W | |

## Settings

Settings runs `Activity --settings`, a form over the application's domain `apps.activity`
([settings.json](settings.json)), as the Editor's is.

| Setting | Default | |
|---|---|---|
| `interval` | 1 | Seconds between readings, from half a second to ten. Each reading wakes the window, the Stats service and what it asks, so a shorter one costs more power |
| `shortcuts` | none | Keys for the commands in place of their own, by id |

## Limitations

- It does not say which processes are services or essential until ending one is refused, and
  cannot stop and resume a process, which only its starter can
  ([ending a chosen program](../../library/loader.md#ending-a-chosen-program)).
- The page shown, the sort, the column widths, the threads shown and the devices whose sensors are
  hidden last only while the window is open.
- Every virtual machine here lacks a battery, the energy counters and the package's figures, so those
  parts of the Power page have been seen only with made-up readings.
- A reading is several calls, not a snapshot, as the Stats service's listings are not; a process that
  starts or ends between them may be missing or counted once without its threads.
- A thread's memory is its process's, so threads have none of their own to show.

`Activity --smoke`, which the suite runs, reads every 0.2 seconds, shows one process's threads, draws
each page once, the Sensors page with the sensors read, and exits.
