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
| Accessibility | Semantic roles, names, values, states, actions and focus changes. | Export Chromium's accessibility tree through the same OS protocol. |
| Desktop services and preferences | File dialogs, notifications, URL launching, theme metrics, contrast, text scale and reduced motion. | Electron/Chromium platform integration with consistent OS behavior. |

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
- [Executor](executor.md) is single-threaded and `stop()` does not wake a blocked
  port wait. A UI runtime needs reliable cross-thread posting/wakeup and shutdown,
  while keeping its trees and callbacks on the owning UI thread. A full worker
  pool is not a prerequisite for initial controls.
- The [font library](font/README.md) has rasterization but no shaping, bidirectional
  layout or family lookup. Text editing must account for grapheme boundaries,
  selection, caret placement and composition; drawing codepoints is insufficient.

Define input, clipboard and accessibility as capability-controlled protocols.
Clients should receive only their own input and explicitly authorized data.
Dialogs can return selected file capabilities without granting a client the whole
filesystem. These boundaries also help future browser confinement.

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

GPU drawing inside clients remains a proposal. That backend must own its device/context
and render resources and record commands without requiring CPU pixel access. The window
protocol's side, a ready fence on commit and GPU buffers from `acquire`, is in
[Buffers for GPU-drawn clients](../services/windows.md#buffers-for-gpu-drawn-clients);
configuration generations and damage still apply. Keep GPU details out of layout
and control state; avoid a synchronous readback or full-frame CPU copy as the default
accelerated presentation path.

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
updates. The application schedules painting. Actions are guarded by their owner's
lifetime. A markup language or scripting frontend can be considered after these
contracts are established; neither V8 nor a JavaScript runtime is required.

The remaining framework contracts are proposals:

- The [framework structure](#proposed-framework-structure) below: a window host, an open
  control protocol, scoped identity, constraint layout and incremental updates.
- List virtualization.
- Accessibility service integration for the existing local roles and focus state.
- Cross-thread completion delivery to the owning UI thread.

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
Keep that shape. Hooks, observable state and a style sheet language are not proposed;
rebuilding the whole declaration after each event is enough until a measurement shows
otherwise.

Suggested order: the window host with declared popups, the open control protocol, scoped
identity, constraint layout, then incremental updates once measured. The host comes first
because it removes the most duplicated code and the hand-written invalidation. The control
protocol should land before many more controls are added.

### Window host

[Settings](../apps/settings/application.h) and the [Shell](../apps/shell/main.cpp) each build
the same runtime around a tree:

- a wake flag and a render coroutine that acquires, paints and commits frames;
- an input coroutine that routes events through popup hosts and services clipboard requests;
- a scroll-repeat timer, since the tree has no clock;
- cursor following and reconfiguration;
- work counting so the executor stops only after popups and tasks drain;
- the text-measure and popup-paint callbacks.

Each application also calls `Tree::update` itself after every change, so a missed call is a
missed repaint.

A `ui` host would own the Window, Tree, Input, popup hosts, fonts, appearance following,
timers and render loop. The application supplies a view function. The host rebuilds the
declaration after each input event, action and timer it dispatches, and when a task returned
by an action completes, as Elm's runtime and Bubble Tea's commands do. Changes that arrive
from outside the host, such as settings watchers and service notifications, still request a
rebuild explicitly. The host also owns the shutdown order: stop, drain popups and tasks, then
release the window.

Popups would become declarations in the view, as SwiftUI's `popover` and Compose's `Popup`
are: an overlay anchored to an element, which the host turns into an
[owner-anchored popup](../services/windows.md#anchored-popups). Applications would stop wiring
`ControlPopup` and `TooltipPopup` themselves and stop choosing between menu and drop-down
painting in a callback. Inline overlays such as the [color picker](ui/README.md#color-picking)
panel would gain the same anchored host.

### Open control protocol

Each control is currently a `Role` value. `Element` carries every control's fields, `Tree`
keeps every control's interaction state (open lists, the color panel, slider and selection
drags, scroll bar holds) in its own members, and layout, hit testing, input and painting
switch on the role. Adding a control changes all of them, and an application cannot define
one.

The proposed interface gives each control measure, arrange, paint, input and semantics
methods, and a typed retained state that the tree keeps per node and matches by identity and
control type, as iced's widget tag and state do. Declarations stay values. The tree keeps
only what spans controls: focus, hover, pointer capture, Tab order, the default button and
popup anchors. Painting still takes an `SkCanvas` and needs no pixel access. Existing controls
move one at a time; the color picker and combo box hold the most state and would test the
interface first.

### Scoped identity

Every element needs a nonempty ID that is unique across the whole tree, including labels,
spacers and rows. Composite controls derive IDs for their parts (`colorPicker` adds `-hex` and
`-color`), and a reusable group of controls can appear twice in one tree only if its caller
prefixes every ID.

Identity would instead be the path of local keys from the root, the way Dear ImGui's ID stack
scopes IDs. A child's key defaults to its control type and its position among siblings of
that type, as in React and Compose. An explicit key is needed only where children that keep
state are inserted, removed or reordered: a conditional child such as the Shell bar's battery
would need one so the siblings after it keep their state. Tests and `Tree::find` address
elements by path.

### Constraint layout

Layout rules are local to rows and columns. A zero-width row child shares the remaining width,
`expand` shares a column's remaining height, a `spacer` pushes later children right, `aligned`
rows share a label column and `alignTop` keeps preferred heights. Most roles have a fixed
height, and nothing is measured against an available width, so text cannot wrap.

The proposal adopts Flutter's single pass: a parent passes minimum and maximum constraints
down, each child returns its size, and the parent positions it. A small sizing vocabulary like
Ratatui's covers each axis: a fixed length, a minimum, a maximum, and a fill with a weight.
Fill replaces zero-width sharing and `expand`, and a spacer becomes an empty fill. A grid
container replaces `aligned` for forms of labels and controls. Height-for-width measurement
allows wrapped labels and tooltips.

### Incremental updates

Every change rebuilds and reconciles the whole declaration, lays out the whole tree, repaints
the whole window and commits it as damaged, including a hover crossing. The window protocol
already accepts damage rectangles and reports [buffer age](../services/windows.md#client-frames),
and the Terminal uses both.

After measuring a realistic Settings frame, the host would track nodes whose declaration or
interaction state changed, repaint only their bounds and commit those bounds as damage. This
is the window counterpart of Ratatui comparing each frame's cells with the last. Separate
layout, paint and semantic invalidation follow from the same tracking. A later step can skip
rebuilding and laying out views whose inputs compare equal, as Compose skips unchanged
composables.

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
2. **Native integration:** [native menus](ui/README.md#layout-and-interaction) use
   shared controls in [owner-anchored popups](../services/windows.md#anchored-popups);
   [text editing](ui/README.md#text-editing) uses the shared clipboard through keyboard requests
   and right-click editing menus. Add submenus,
   Unicode text editing, typed clipboard formats, a file dialog and an accessibility provider.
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
