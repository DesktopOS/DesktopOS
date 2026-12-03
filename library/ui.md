# Native UI architecture

DesktopOS owns its native UI framework and uses Skia for general drawing. The
framework owns controls, layout, state, interaction, theme and accessibility;
Skia supplies drawing. The compositor uses GPU rendering where supported, while clients
draw on the CPU. The [declarative controls](ui/README.md) are implemented, and
[Settings](../apps/settings/README.md), [Files](../apps/files/README.md) and the
[Shell](../apps/shell/README.md) are built on them.

The demo and Terminal use presentation leases and the pinned CPU Skia port; the
compositor selects CPU or Vulkan Graphite through the same scene drawing boundary. See
[composition backends and effects](../services/windows.md#backends).
[Drawing support](drawing/README.md) connects Skia to font resources and surfaces.
See the [Chromium proposal](https://github.com/desktopos/DesktopOS-Ports/blob/master/chromium/README.md) for the broader OS gaps.

A declarative native framework can deliver useful DesktopOS applications before
Chromium while developing platform facilities that Chromium will also need.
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
| Input and text composition | [Relative pointer capture](../services/windows.md#relative-pointer-capture) and [keyboard capture](../services/windows.md#keyboard-capture) exist. [Single-line UTF-8 editing](ui/README.md#text-editing) moves by grapheme cluster and Unicode word, with measured pointer placement, selection and undo, and the multi-line [editor](ui/editor.md) lays text out in fixed-width cells with standard, vi and Emacs keys. Controls see key chords with Control and Alt. Other keyboard layouts and IME composition remain framework work. | Chromium event and input-method adapters. |
| Font resources | [Installed fonts](drawing/README.md#where-fonts-are-found) with family/style lookup and fallback exist, and [locale conventions](locale.md) come from ICU's data. | Native font discovery and access for Chromium's own text stack. |
| Clipboard and drag-and-drop | A [session clipboard](../services/windows.md#clipboard) of MIME-typed formats is shared through Window capabilities; text fields use plain text and Files its own format. The compositor carries [drags](../services/windows.md#drag-and-drop) of the same items between windows, handing them only to the window they are dropped on; tables [drag and take drops](ui/README.md#drag-and-drop), and Files moves files with them. | Browser clipboard and drag adapters with permission policy. |
| Accessibility | Controls report [roles, names, values, states and actions](ui/README.md#accessibility), and programs given `windows:automate` read, set and activate them over [automation](automation/README.md), which says when they change. An accessibility service, and focus changes delivered as they happen, remain. | Serve Chromium's accessibility tree through the same protocol. |
| Desktop services and preferences | [Open and save dialogs](ui/files.md#dialogs) run in the application's process and return a path. Notifications, URL launching, theme metrics, contrast, text scale and reduced motion remain. | Electron/Chromium platform integration with consistent OS behavior. |

Some existing limits affect the first native framework:

- [Window](../user-include/window/window.h) provides acquired frame leases and
  paced multi-buffer commits, and reports each frame's buffer age. The Terminal copies
  only what a frame's buffer lacks from its private image. See the
  [presentation contract](../services/windows.md#client-frames). Device flush
  completion supplies no physical vblank guarantee. The
  [firmware framebuffer driver](../drivers/firmwarefb/README.md) supplies the same
  CPU presentation contract for UEFI PCs.
- [Input queues](../services/windows.md#input) report overflow
  with a reset followed by current focus state. The native adapter clears held
  modifiers on reset and focus changes. Physical key events remain distinct from
  the future composed-text protocol.
- [Executor](executor.md) is single-threaded. Other threads post work to it and stop it, which
  wakes its wait, and hand results to its coroutines through a
  [`Delivery`](executor.md#other-threads), so trees and callbacks stay on the owning UI thread.
  There is no worker pool.
- [Text](drawing/README.md#text) is shaped with fallback through Skia's text stack ([text](text.md)),
  a line at a time. Fields and the [editor](ui/editor.md) edit by grapheme cluster, and the editor
  lays out many lines in fixed-width cells; composed text and proportional multi-line layout through
  `SkParagraph` remain.

Define input, clipboard and accessibility as capability-controlled protocols.
Clients should receive only their own input and explicitly authorized data.
File [dialogs](ui/files.md#dialogs) already work this way: the Open service shows them in its own
process and adds only the file chosen to what the client sees. These boundaries also help future
browser confinement.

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

Choosing Skia accepts its dependency size and port maintenance in exchange for its
broader capabilities and existing GPU backends, not a claim that it draws simple scenes
faster than a specialized renderer would. Profile Skia's text integration and realistic
UI scenes as they develop.

Shaping, Unicode behavior and fallback come from HarfBuzz and ICU through Skia's text modules;
see [text](text.md).

There is useful dependency-porting overlap with Chromium here, but do not require
Chromium to link to the OS's exact Skia shared object. Its pinned version and
configuration may differ. Keep Skia-specific objects out of public service
protocols. Sharing pixel/buffer contracts and font resources remains useful even
when clients ship different rendering libraries.

The compositor's [GPU backend](../services/windows.md#backends) draws with Skia Graphite
and presents through Vulkan on the supported AMD display. Clients draw into shared images
on the CPU, and the GPU samples them in place. Other displays use CPU composition. The
[native GPU service](../drivers/gpu.md) also supports Venus through virtio-gpu; Vulkan on
the UTM runtime, a Vulkan program can also present full screen there (see
[the UTM runtime](../tools/utm/README.md#scanout-of-venus-memory)). See
the [drawing library](drawing/README.md#vulkan) for context and image ownership. Scene
and chrome drawing take a caller-owned `SkCanvas`; the CPU adapters separately
wrap pixels and complete drawing synchronously before presentation. See
[drawing ownership](drawing/README.md). A picture recorder can also consume the scene without providing pixel storage. Host tests
verify playback after destroying the scene and its text.
This validates retained image ownership, not GPU synchronization.

GPU drawing inside the framework remains a proposal. That backend must own its device/context
and render resources and record commands without requiring CPU pixel access. The window
protocol's side exists: a client attaches GPU memory as window buffers and commits them, as a
Vulkan swapchain does through `VK_DESKTOP_window_surface`; see
[Buffers drawn on a GPU](../services/windows.md#buffers-drawn-on-a-gpu). Configuration
generations still apply. Keep GPU details out of layout and control state; avoid a synchronous
readback or full-frame CPU copy as the default accelerated presentation path.

Text is drawn as Skia text blobs, which Graphite draws from its glyph atlas;
a GPU path must retain uploaded glyph resources until commands complete. Skia adoption alone supplies neither GPU drivers nor these resource and
synchronization contracts. Measure a GPU implementation separately; CPU timings
do not predict GPU performance.

## DesktopOS framework

The agreed look for controls and window frames, and what the current drawing lacks of it, is in
[the visual style](ui/style.md).

The framework is owned by DesktopOS. Reusing Skia leaves control over the
application model, native conventions and public UI API with the OS project.
Layout, control state, accessibility and async work belong in the framework;
painting belongs in Skia. A toolkit port is not a prerequisite for this path.

The runtime uses typed C++ declarative builders and explicit state bindings over a control
tree with retained interaction state; see its [contracts and limits](ui/README.md). The
runtime preserves focus and caret state for matching control IDs and recomputes layout on
declaration updates. A [window host](ui/README.md#window-host) schedules painting. Actions are
guarded by their owner's lifetime. A markup language or scripting frontend can be considered
later; neither V8 nor a JavaScript runtime is required.

The remaining framework contracts are proposals:

- [Incremental updates](#incremental-updates-proposal): knowing which nodes changed, so
  fingerprinting and painting can skip the rest.
- An accessibility service over [automation](automation/README.md), which delivers what changed
  rather than a generation to read the tree again by.

Avoid implementing CSS or a DOM just for potential Electron compatibility. Chromium
would still use Blink. Building React-style syntax over native controls would also
be a separate application framework, not support for existing Electron apps.

## Framework structure

The [declarative controls](ui/README.md) belong to the family of Elm, iced, Flutter, Compose,
SwiftUI, Dear ImGui, Ratatui and Bubble Tea. An application builds plain `Element`
values, `Tree::update` matches them by ID against retained interaction state, application
state lives outside the tree behind weak bindings, and painting needs only an `SkCanvas`.
Every element, containers included, is a [control](ui/README.md#controls) that measures, paints
and operates its kind, holds what only its kind declares, keeps typed state on its node and
reports its accessibility semantics; Tree routes input but dispatches on no role. A node is
named by the [path of keys](ui/README.md#state-and-identity) from the root. Keep that shape.
Hooks, observable state and a style sheet language are not proposed; rebuilding the whole
declaration after each event is enough until a measurement shows otherwise.

The [window host](ui/README.md#window-host) is the runtime: it rebuilds the declaration after
input that changed it and after asynchronous work an action hands it, as Elm's runtime and
Bubble Tea's commands do. Its [`Damage`](ui/README.md#drawing-and-shutdown) paints and commits
only what changed by fingerprinting each node's drawing, the window counterpart of Ratatui
comparing each frame's cells with the last. [Layout](ui/README.md#layout) is a constraint model:
containers offer room, controls answer with content sizes that may depend on width, and lengths
are content, fixed or weighted fills.

### Incremental updates (proposal)

`tools/run.py test aarch64 --headless --trace=ui` on 2026-10-12, under QEMU's interpreter, over
the test suite's window tests (Settings at 720 x 990 and then 576 x 756 pixels, the window host
tests' small windows and their popups), gave per frame 3.2 ms to fingerprint, 9.5 ms to paint,
0.8 ms to lay out and 0.4 ms to update the tree. Times are the guest's, weighted by emulated
instructions.

Every change rebuilds and reconciles the whole declaration and lays out the whole tree, and
`Damage` draws every node to fingerprint it. Building the Settings declaration took about 10
microseconds in an informal measurement on the build machine, so skipping views whose inputs
compare equal, as Compose skips unchanged composables, would save little. Knowing which nodes'
declarations or interaction state changed would let fingerprinting skip the rest, and give
separate layout, paint and semantic invalidation. Build it once a measurement shows
fingerprinting matters.

## Remaining work and evidence

The [drawing demo](../apps/ui-demo/README.md) exercises safe frame leases,
resizing, clipping and paced updates through Skia. The Terminal and compositor
use the same drawing engine. Settings exercises schema-generated declarative controls
and persists edits through the settings registry.
The [Editor](../apps/editor/README.md) exercises the multi-line [editor control](ui/editor.md).
Text composition, proportional multi-line layout, an accessibility service and GPU drawing inside
clients remain future work. [Automation](automation/README.md) reaches every toolkit window's
controls from outside it.

The next increments are proposals:

1. **Framework:** [incremental updates](#incremental-updates-proposal).
2. **Native integration:** submenus (which nested
   [anchored popups](../services/windows.md#anchored-popups) can carry), composed text and
   proportional multi-line text, and an accessibility provider. Implement
   services independently of the toolkit so other clients can consume them.
3. **Second client:** exercise those protocols from a small client without the
   toolkit, then implement an Ozone backend when Chromium's runtime foundations
   are ready. This tests whether the API boundary actually supports both stacks.

Run host tests for layout, binding lifetime, text and raster output, plus target
integration tests using the existing headless harness on both architectures and
device sets. Human checks still matter for focus, editing and accessibility.
Measure frame time, idle wakeups, memory and input latency on specified workloads
before selecting acceleration or caching work. The demo measurements cover only
their specified CPU workloads and emulated devices; they establish no input-latency or GPU-performance guarantee.

This work closes a meaningful part of Chromium's UI integration gap. Networking,
V8/JIT, process isolation, Mojo and browser storage still require the
separate work described in the [Chromium proposal](https://github.com/desktopos/DesktopOS-Ports/blob/master/chromium/README.md). Native toolkit controls would
not automatically replace HTML controls or make existing web content adopt the
OS theme; that requires Chromium theme adapters or application styling.
