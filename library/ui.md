# Native UI architecture

DesktopOS owns its native UI framework and uses Skia for general drawing. The
framework owns controls, layout, state, interaction, theme and accessibility;
Skia supplies drawing. The compositor uses GPU rendering where supported, while clients
draw on the CPU. The initial [declarative controls](ui/README.md) and
[Settings app](../apps/settings/README.md) are implemented.

The demo and Terminal use presentation leases and the pinned CPU Skia port; the
compositor selects CPU or Vulkan Graphite through the same scene drawing boundary. See
[composition backends and effects](../services/windows.md#backends).
[Drawing support](drawing/README.md) connects Skia to font resources and surfaces.
See the [Electron proposal](../ports/electron/README.md) for the broader OS gaps.

A declarative native framework can deliver useful DesktopOS applications before
Electron while developing platform facilities that Chromium will also need.
The shared foundation is windowing, presentation, input, text resources and
desktop services. Chromium would retain its own web layout and rendering stack.

Here, native means applications use DesktopOS windows, services, interaction
conventions and controls supplied by its supported toolkit. Controls can render
inside the application process. They do not need a compositor-owned object or
kernel object for every button.

## Boundaries

```mermaid
flowchart TD
  A[Native application] --> B[Declarative toolkit and controls]
  B --> C[Layout, text and drawing in the application]
  C --> K[Skia drawing]
  K --> D[DesktopOS surfaces and presentation]
  E[Electron application] --> F[Chromium layout and rendering]
  F --> G[DesktopOS Ozone backend]
  G --> D
  B --> H[DesktopOS input and desktop services]
  G --> H
  F --> I[Other Chromium and Electron platform adapters]
  I --> H
  D --> J[Compositor and display driver]
```

The Compositor should continue accepting surfaces with buffer lifetimes, damage,
window configuration and input routing. Widget trees, bindings, layout and
application callbacks belong in client libraries. Native applications and
Chromium can then present independently without translating HTML into native
controls or sharing a widget implementation.

Ozone provides interfaces for windows, screens, rendering surfaces, cursors and
some input/clipboard integration. Dialogs, accessibility and other integrations
also need adapters outside Ozone. See the
[Ozone interfaces](https://chromium.googlesource.com/chromium/src/+/main/docs/ozone_overview.md).

## Shared platform work

The existing [window protocol](../services/windows.md) already has logical units,
scale, shared buffers, damage and configuration generations. Extend these
contracts rather than adding a separate display path for each toolkit.

| Foundation | Native toolkit use | Later Chromium/Electron use |
|---|---|---|
| Surfaces and presentation | Render a window and submit damaged regions; pace updates and retire buffers. | Ozone/Viz software output initially; GPU-backed presentation later. |
| Window roles and state | Tiled stacks, floating windows, fullscreen, the desktop panel, client-placed overlays, owner-anchored popups, [passive tooltips](ui/README.md#tooltips), native menu controls, parent-modal dialogs, client-selected cursors and client cursor pictures exist; there are no minimize/maximize buttons. | BrowserWindow integration, submenus, tooltips and browser popups. |
| Input and text composition | [Relative pointer capture](../services/windows.md#relative-pointer-capture) and [keyboard capture](../services/windows.md#keyboard-capture) exist. [Single-line ASCII editing](ui/README.md#text-editing) supports measured pointer placement, selection, word navigation and undo. Layout-aware text and IME composition remain framework work. | Chromium event and input-method adapters. |
| Font resources | Family/style lookup, fallback, installed fonts and locale data. | Native font discovery and access for Chromium's own text stack. |
| Clipboard and drag-and-drop | [Session plain-text clipboard](../services/windows.md#clipboard) is shared through Window capabilities. Typed formats and drag-and-drop remain proposals. | Browser clipboard and drag adapters with permission policy. |
| Accessibility | Controls report [roles, names, values, states and actions](ui/README.md#accessibility) in the process; an OS protocol for them and for focus changes remains. | Export Chromium's accessibility tree through the same OS protocol. |
| Desktop services and preferences | [Open and save dialogs](ui/files.md#dialogs) run in the application's process and return a path. Notifications, URL launching, theme metrics, contrast, text scale and reduced motion remain. | Electron/Chromium platform integration with consistent OS behavior. |

Some existing limits affect the first native framework:

- [Window](../user-include/window/window.h) now provides acquired frame leases and
  paced multi-buffer commits, and reports each frame's buffer age. The Terminal copies
  only what a frame's buffer lacks from its private image. See the
  [presentation contract](../services/windows.md#client-frames). Device flush
  completion supplies no physical vblank guarantee. The
  [firmware framebuffer driver](../drivers/firmwarefb/README.md) supplies the same
  CPU presentation contract for UEFI PCs.
- [Input queues](../services/windows.md#input-and-current-limits) report overflow
  with a reset followed by current focus state. The native adapter clears held
  modifiers on reset and focus changes. Physical key events remain distinct from
  the future composed-text protocol.
- [Executor](executor.md) is single-threaded. Other threads post work to it and stop it, which
  wakes its wait, and hand results to its coroutines through a
  [`Delivery`](executor.md#other-threads), so trees and callbacks stay on the owning UI thread.
  There is no worker pool.
- The [font library](font/README.md) has rasterization but no shaping, bidirectional
  layout or family lookup. Text editing must account for grapheme boundaries,
  selection, caret placement and composition; drawing codepoints is insufficient.

Define input, clipboard and accessibility as capability-controlled protocols.
Clients should receive only their own input and explicitly authorized data.
A file dialog shown by a separate process could return a capability for the selected file without
granting a client the whole filesystem; today's [dialogs](ui/files.md#dialogs) run in the client
and return a path, which suits the namespace every process reaches now. These boundaries also help
future browser confinement.

## Rendering and text

Skia is the general drawing engine for the DesktopOS-owned framework. As UI
requirements expand, use its paths, antialiasing, clipping, transforms, images,
blending and effects instead of growing a parallel general rasterizer. Layout and
controls may draw through Skia's client-side API; service protocols remain
renderer-independent. The project owns UI policy and platform integration while
maintaining a pinned Skia port.

The [CPU port](../ports/skia/README.md) and
[drawing demo](../apps/ui-demo/README.md) implement the current path. The Terminal
uses a private Skia raster surface; the compositor draws chrome and
composes client images with Skia. Skia provides drawing primitives, not buttons,
layout, bindings or a complete text editor.

The [CPU comparison](../apps/ui-demo/measurements.md) favors the specialized native
renderer on its simple scene. The selection accepts Skia's dependency size and
port maintenance in exchange for its broader capabilities and existing GPU
backends. It is not a claim that Skia makes the current scene faster. The comparison
is historical; profile Skia's text integration and realistic UI
scenes as they develop.

HarfBuzz and ICU are candidates for shaping and Unicode behavior alongside the
existing FreeType port. Provide a font catalog and fallback policy; the toolkit
also needs paragraph layout and editing behavior. Skia text modules are another
reuse option to evaluate rather than automatically duplicating that work.

There is useful dependency-porting overlap with Chromium here, but do not require
Chromium to link to the OS's exact Skia shared object. Its pinned version and
configuration may differ. Keep Skia-specific objects out of public service
protocols. Sharing pixel/buffer contracts and font resources remains useful even
when clients ship different rendering libraries.

The compositor's [GPU backend](../services/windows.md#backends) draws with Skia Graphite
and presents through Vulkan on the supported AMD display. Clients draw into shared images
on the CPU, and the GPU samples them in place. Other displays use CPU composition. The
[native GPU service](../drivers/gpu.md) also supports Venus through virtio-gpu; Vulkan on
the UTM runtime is offscreen because QEMU on macOS cannot scan out a Vulkan image. See
the [drawing library](drawing/README.md#vulkan) for context and image ownership. Scene
and chrome drawing take a caller-owned `SkCanvas`; the CPU adapters separately
wrap pixels and complete drawing synchronously before presentation. See
[drawing ownership](drawing/README.md). A picture recorder can also consume the scene without providing pixel storage. Host tests
verify playback after destroying the scene's glyph cache and FreeType faces.
This validates retained image ownership, not GPU synchronization.

GPU drawing inside the framework remains a proposal. That backend must own its device/context
and render resources and record commands without requiring CPU pixel access. The window
protocol's side exists: a client attaches GPU memory as window buffers and commits them, as a
Vulkan swapchain does through `VK_DESKTOP_window_surface`; see
[Buffers drawn on a GPU](../services/windows.md#buffers-drawn-on-a-gpu). Configuration
generations still apply. Keep GPU details out of layout and control state; avoid a synchronous
readback or full-frame CPU copy as the default accelerated presentation path.

The current text adapter keeps owned immutable copies of FreeType masks.
A deferred GPU text path must retain uploaded glyph resources until commands
complete. Skia adoption alone supplies neither GPU drivers nor these resource and
synchronization contracts. Measure a GPU implementation separately; CPU timings
do not predict GPU performance.

## DesktopOS framework

The agreed look for controls and window frames, and what the current drawing lacks of it, is in
[the visual style](ui/style.md).

The framework is owned by DesktopOS. Reusing Skia leaves control over the
application model, native conventions and public UI API with the OS project.
Layout, control state, accessibility and async work belong in the framework;
painting belongs in Skia. A toolkit port is not a prerequisite for this path.

The initial runtime uses typed C++ declarative builders and explicit state
bindings over a control tree with retained interaction state. See its
[implemented contracts and limits](ui/README.md). Applications can declare a column
containing a bound text field and an enabled button. The runtime preserves focus
and caret state for matching control IDs and recomputes layout on declaration
updates. A [window host](ui/README.md#window-host) schedules painting. Actions are guarded by their owner's
lifetime. A markup language or scripting frontend can be considered after these
contracts are established; neither V8 nor a JavaScript runtime is required.

The remaining framework contracts are proposals:

- The [framework structure](#proposed-framework-structure) below: knowing which nodes changed,
  so fingerprinting and painting can skip the rest.
- Accessibility service integration for the [local semantics](ui/README.md#accessibility), and
  delivering their changes.

Avoid implementing CSS or a DOM just for potential Electron compatibility. Chromium
would still use Blink. Building React-style syntax over native controls would also
be a separate application framework, not support for existing Electron apps.

## Proposed framework structure

This section is a proposal. It compares the [declarative controls](ui/README.md) with Elm,
iced, Flutter, Compose, SwiftUI, Dear ImGui, Ratatui and Bubble Tea, and describes changes
drawn from them. The controls README remains the contract for current behavior until each
change lands.

The current model already belongs to that family. An application builds plain `Element`
values, `Tree::update` matches them by ID against retained interaction state, application
state lives outside the tree behind weak bindings, and painting needs only an `SkCanvas`.
Every element, containers included, is a [control](ui/README.md#controls) that measures, paints
and operates its kind, holds what only its kind declares, keeps typed state on its node and
reports its accessibility semantics; Tree routes input but dispatches on no role. A node is
named by the [path of keys](ui/README.md#state-and-identity) from the root. Keep that shape. Hooks, observable state and a style sheet language are not proposed;
rebuilding the whole declaration after each event is enough until a measurement shows
otherwise.

Suggested order: tracking which nodes changed, once a measurement shows fingerprinting matters. [Layout](ui/README.md#layout) follows the constraint
model described here: containers offer room, controls answer with content sizes that may depend
on width, and lengths are content, fixed or weighted fills.

### Window host

The [window host](ui/README.md#window-host) owns a window's tree, input routing, popups,
scroll repeat, cursor and render loop, rebuilds the declaration after input that changed it and
after asynchronous work an action hands it, as Elm's runtime and Bubble Tea's commands do, and
shows [one kind of popup](ui/README.md#popups) for the popups a declaration attaches to its
elements and for the overlays controls open, such as the color panel, which can leave its window.

### Incremental updates

A Settings frame was measured with `tools/run.py test aarch64 --headless --trace=ui` on
2026-10-11, under QEMU's interpreter, over the test suite's window tests: about 40 frames, most of
Settings at 720 x 990 and then 576 x 756 pixels, the rest of the window host tests' small windows.
Times are the guest's, weighted by emulated instructions.
Painting the whole window took 24.4 ms a frame and committing it 7.8 ms, against 1.0 ms to
update the tree, 1.7 ms to lay it out and about 0.2 ms to build the declaration. The window host
now paints and commits only the pixels that changed, which a [`Damage`](ui/README.md#drawing-and-shutdown)
finds by fingerprinting each node's drawing: over the same tests, fingerprinting took 5.6 ms a
frame, painting 10.8 ms and committing 2.8 ms, about 19 ms against 32. This is the window
counterpart of Ratatui comparing each frame's cells with the last.

Measuring the host's steps for a Settings frame on the build machine (the host tests' Settings
form at 480 x 660 units and a scale of 1.5, 59 nodes) then showed layout costing more than
fingerprinting: containers ask their children's sizes again at each level, which measured text
1371 times a layout. The tree now keeps each width it measures until its measure is set again,
which a window host does only when its faces are sized again, and a layout pass keeps each node's
preferred size at each width it was asked for. A layout went from 99 to 12 microseconds there, and
an update, which lays out too, from 131 to 47. Fingerprinting hashes the matrix and clip only when
they change, rather than for every glyph: 58 to 43 microseconds. The same test-suite measurement
on 2026-10-12, whose window tests now include a window host's popups, gave per frame 3.2 ms to
fingerprint, 9.5 ms to paint, 0.8 ms to lay out and 0.4 ms to update the tree.

Every change still rebuilds and reconciles the whole declaration and lays out the whole tree, and
`Damage` draws every node to fingerprint it. Building the Settings declaration takes about 10
microseconds on the build machine, so skipping views whose inputs compare equal, as Compose skips
unchanged composables, would save little now. Knowing which nodes' declarations or interaction
state changed would let fingerprinting skip the rest, and give separate layout, paint and semantic
invalidation; fingerprinting is now the larger cost of the two.

## Remaining work and evidence

The [drawing demo](../apps/ui-demo/README.md) exercises safe frame leases,
resizing, clipping and paced updates through Skia. The Terminal and compositor
use the same drawing engine. Settings exercises schema-generated declarative controls
and persists edits through the settings registry.
Text composition, richer layout, an accessibility service and GPU drawing inside clients
remain future work.

The next increments are proposals:

1. **Extend declarative controls:** [Settings](../apps/settings/README.md) uses the
   schema-generated form and persistent preferences. Restructure the framework as
   [proposed](#proposed-framework-structure).
2. **Native integration:** [native menus](ui/README.md#interaction) use
   shared controls in [owner-anchored popups](../services/windows.md#anchored-popups);
   [text editing](ui/README.md#text-editing) uses the shared clipboard through keyboard requests
   and right-click editing menus; [open and save dialogs](ui/files.md#dialogs) share the Files
   application's browser. Add submenus,
   Unicode text editing, typed clipboard formats, and an accessibility provider.
   Implement services independently of the toolkit so other clients can consume
   them.
3. **Second client:** exercise those protocols from a small client without the
   toolkit, then implement an Ozone backend when Chromium's runtime foundations
   are ready. This tests whether the API boundary actually supports both stacks.

Run host tests for layout, binding lifetime, text and raster output, plus target
integration tests using the existing headless harness on both architectures and
device sets. Human checks still matter for focus, editing and accessibility.
Measure frame time, idle wakeups, memory and input latency on specified workloads
before selecting acceleration or caching work. The demo measurements cover only
their specified CPU workloads and emulated devices; they establish no input-latency or GPU-performance guarantee.

This work closes a meaningful part of Electron's UI integration gap. Networking,
V8/JIT, Node/libuv, process isolation, Mojo and browser storage still require the
separate work described in the Electron proposal. Native toolkit controls would
not automatically replace HTML controls or make existing web content adopt the
OS theme; that requires Chromium theme adapters or application styling.
