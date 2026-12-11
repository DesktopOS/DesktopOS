# Meters

The `Meters` service puts what the machine is doing on the bar: the processors', memory's and GPU's
use, each as a [bar item](../library/bar/README.md) showing its picture with a graph of the latest
readings beside it, a [graph icon](../library/ui/README.md#icons-and-alignment). It serves
`bar.processor`, `bar.memory` and `bar.gpu` ([meters.cpp](meters/meters.cpp)), which the Shell opens
as it starts, as it opens every `bar.` name, and which come before the battery in the default
order of `system.panel.items`.

## Choosing them

Each reading wakes the processor, the Stats service and what it asks, so every meter is off until
the `system.meters` settings turn it on ([settings.json](meters/settings.json)), on the Meters page
of Settings, which Activity's Meters on the Bar command opens:

| Setting | Default | |
|---|---|---|
| `processor` | off | A graph of how busy the processors have been |
| `memory` | off | A graph of the memory in use, besides the cache |
| `gpu` | off | A graph of how busy the GPU has been, where its driver reports it |
| `interval` | 2 | Seconds between readings, from 1 to 10 |

While no meter is on, nothing is read: the service waits for the settings to change, and a meter
turned on again starts with an empty graph rather than one from before. A change shows or hides a
meter at once and takes a reading straight away.

## What they show

The meters read and reckon as [Activity](../apps/activity/README.md) does, with its reader and model
([reader.h](../apps/activity/reader.h), [model.h](../apps/activity/model.h)), so the bar and the window
agree: a reading is taken on a thread of the service's own through the synchronous Stats client, and
the shares are the model's. A graph shows the last 24 readings, each from 0 to 1, newest at the
right, so it spans 24 intervals; until there are that many the rest of its room is empty.
[item.cpp](meters/item.cpp) makes each item's state from the model, and is tested on the build
machine.

| Meter | Graph | Tooltip | Menu |
|---|---|---|---|
| Processors | Every processor's busy time over the interval, as a share of all of their time | The share in use | The share, how many processors, and the package's draw where the processor counts its energy |
| Memory | What is in use, which is neither free, cache nor lazily freed | What is in use of the total | In use, cache, lazily freed and free, what is held compressed if anything is, and the pressure unless it is normal |
| GPU | The first GPU whose driver reports its use: busy by its firmware's count, or by the work its graphics ring retired | The share in use | The share, the graphics clock, and each ring's share of the interval |

Every menu ends with **Open Activity**, which opens Activity on the meter's page through the Open
service, as the URL `activity:processor`, `activity:memory` or `activity:gpu`, and **Hide from the
Bar**, which turns the meter's setting off. The GPU's meter is absent while no GPU's driver reports
its use, whatever its setting says, as on QEMU, whose display has no GPU serving programs; the
[AMD](../drivers/amdgpu/README.md#watching-the-gpu) and
[Intel](../drivers/intelgpu/README.md#watching-the-gpu) drivers report.

Meters calls out to nothing until its first connection has been answered, as Power's battery
waits for its own: it opens its settings and starts reading only then.

## Testing

`useMeters` in [meters.cpp](../apps/testsuite/meters.cpp) follows `bar.processor` and `bar.gpu` as
the Shell does: both absent with the defaults, the processors' shown with a graph whose readings
arrive once `system.meters` turns it on, the GPU's shown only where a GPU reports, and Hide from the
Bar hiding the meter and turning its setting off. It puts the settings back to their defaults.

## Limitations

- The meters read while they are on, whether or not the bar can be seen: with the screen off, or a
  window full screen over the bar, they go on waking the machine at the interval.
- A meter shows one GPU, the first that reports, though Activity shows each.
- A graph has no scale: each is a share from 0 to 1 of its whole, and the menu gives the figures.
