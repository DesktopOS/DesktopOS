# Native GPU service

The part of the [native GPU service](../gpu.md) that is the same whatever the device:
the [`Gpu`](../gpu.capnp), `GpuContext` and `GpuResource` interfaces, and the connections
callers reach them through. A GPU driver compiles these sources in (`gpuservice_sources` in
[drivers/meson.build](../meson.build)) and gives the service a backend for its protocol, its
memory and its presenting. The [AMD driver](../amdgpu/README.md) does, with
[AmdBackend](../amdgpu/backend.h), and so does the [Intel driver](../intelgpu/README.md#the-xe-native-context),
with [XeBackend](../intelgpu/native.h), and the [Apple driver](../applegpu/README.md), with
[AgxBackend](../applegpu/native.h); what the service does for a caller is in
[drivers/gpu.md](../gpu.md).

## What the service does

- **Connections** ([connections.h](connections.h)). `Connections` serves the `gpu` class of
  `DeviceProvider.connect`, naming each caller as the Device Manager does (its session, its
  program, whether it may open the display or runs a
  [virtual machine](../gpu.md#virtual-machines), and the process its memory is charged to), and
  makes the `Gpu` service a display's accelerator answers with. Every caller waits at the
  `Gate` until bring-up decides whether there is a GPU, and is answered `kNoCall` if not.
- **Contexts and resources** ([server.cpp](server.cpp)). `Server` makes a context for each
  `createContext`, within a limit per client, and serves its blobs, channels,
  `share`, `adopt`, `attach`, `map` and `present` on the backend's objects, numbering them
  where the client does not. It keeps a buffer's memory for the channels `share` and `adopt` gave
  once its context has released it
  ([Sharing memory between contexts](../gpu.md#sharing-memory-between-contexts)). It runs a
  context's calls one at a time, waits while the device is held (suspended or being reset),
  checks submissions' dependencies against the progress page, and encodes completion tokens.
  It counts the hangs the driver blames on each client and stops serving a program, or a virtual
  machine, that causes too many, fails every context when the driver says so, and lets
  the backend visit the open contexts to lose those a fault or a failed ring touched.
- **Timelines** ([progress.h](progress.h)). `Progress` is a context's progress page and the
  sequences issued and finished on each timeline, including those a restarted ring
  abandoned.
- **vdrm framing** ([vdrm.h](vdrm.h)). `VdrmContext` is the response memory (the blob with ID
  0) and the loop that runs a submission's commands as Mesa's vdrm frames them, copying each
  answer where its command asked and storing its sequence number in the shared header. A context
  has one response memory at a time, and may make it again once its resource is closed. The
  headers are the library's own copies of `drm_hw.h`'s, so a driver needs no Mesa headers to
  use them; the AMD driver checks they match.
- **Memory charges** ([client.h](client.h)). `charge` charges a context's system memory to the
  client's payer.
- **Ring accounting** ([usage.h](usage.h)). `RingUse` keeps what `Gpu.powerSample` reports of a
  ring: the stretches it sat empty, by the program whose work ran last and the one whose
  submission ended the stretch, and each program's submissions and time, which it fills a
  `GpuRingSample` with. The driver tells it when the ring takes work and empties and how long work
  held it, by whatever its hardware lets it measure.

## What a backend gives

A driver derives from `Backend` ([backend.h](backend.h)): the protocol and capset, the
aperture, the timelines a context may have, the present modifiers, a `BackendContext` for each
client, and presenting a buffer. A `BackendContext` runs the client's commands, usually by
deriving from `VdrmContext` and supplying each command's size and handler, claims buffers
(`BackendObject`), gives their memory apart from the context (`BackendMemory`) and attaches
another's, gives the client's view of their memory and releases them, and
exposes its `Progress`. The driver's own description of the device extends `Device`, which holds
the executor and whether the device can be reached.

The driver wires it up in four places:

1. `Connections::connect` for a `gpu` connection, `Connections::accelerate` for a display
   connection's accelerator, and `Connections::payerOf` for its own connections' payers.
2. Once bring-up has started the engines, a `Server` over the device and the backend, opened
   at the gate (`Gate::open`); `Gate::open(nullptr)` if bring-up fails.
3. `Server::retired` when a ring retires work, `hold` and `release` around a suspend or reset,
   `blame` when a client's work hangs the GPU, `fail` when it gives up on the device, and `visit`
   to find
   contexts a fault or a failed ring loses.
4. `onPowerReport` and `onPowerSample` for the power calls, which only the driver can answer,
   with a `RingUse` for each ring.
