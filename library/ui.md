# Native UI: presentation support and proposed framework

Status on 2026-09-09: presentation leases, the Console migration and the drawing
demo are implemented. A pinned CPU Skia port now runs beside the native raster
backend in the drawing demo. Framework selection remains a proposal; the renderer
comparison is an experiment, not a toolkit selection.
See the [Electron proposal](../ports/electron/README.md) for the broader OS gaps.

A declarative native framework can deliver useful DesktopOS applications before
Electron while developing platform facilities that Chromium will also need.
The shared foundation is windowing, presentation, input, text resources and
desktop services. Chromium would retain its own web layout and rendering stack.

Here, native means applications use DesktopOS windows, services, interaction
conventions and controls supplied by its supported toolkit. Controls can render
inside the application process. They do not need a compositor-owned object or
kernel object for every button. A ported toolkit with a DesktopOS backend and
control style can also fulfill this role.

## Boundaries

```mermaid
flowchart TD
  A[Native application] --> B[Declarative toolkit and controls]
  B --> C[Layout, text and drawing in the application]
  C --> D[DesktopOS surfaces and presentation]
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
| Window roles and state | Main windows, modal dialogs, anchored popups, minimize/maximize, cursors and focus. | BrowserWindow integration, menus, tooltips and browser popups. |
| Input and text composition | Pointer capture, keyboard navigation, layout-aware text, IME composition, selection and caret geometry. | Chromium event and input-method adapters. |
| Font resources | Family/style lookup, fallback, installed fonts and locale data. | Native font discovery and access for Chromium's own text stack. |
| Clipboard and drag-and-drop | Typed data exchange between applications. | Browser clipboard and drag adapters with permission policy. |
| Accessibility | Semantic roles, names, values, states, actions and focus changes. | Export Chromium's accessibility tree through the same OS protocol. |
| Desktop services and preferences | File dialogs, notifications, URL launching, theme metrics, contrast, text scale and reduced motion. | Electron/Chromium platform integration with consistent OS behavior. |

Some existing limits affect the first native framework:

- [Window](../user-include/window/window.h) now provides acquired frame leases and
  paced multi-buffer commits. The Console copies its private image into each frame
  so partial damage does not depend on reused-buffer contents. See the
  [presentation contract](../services/windows.md#client-frames). Device flush
  completion supplies no physical vblank guarantee.
- [Input queues](../services/windows.md) may discard old events. Define recovery
  for dropped key/button releases and focus changes before maintaining control
  state across events. Keep physical key events distinct from composed text.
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

The [CPU Skia port](../ports/skia/README.md) supplies paths, clipping, transforms,
images, blending and raster surfaces. The [drawing comparison](../apps/ui-demo/README.md)
uses the same frame presentation path for Skia and the existing native renderer.
Skia provides drawing primitives, not buttons, layout, bindings or a complete text
editor. See [Skia's API overview](https://skia.org/docs/user/api/).

HarfBuzz and ICU are candidates for shaping and Unicode behavior alongside the
existing FreeType port. Provide a font catalog and fallback policy; the toolkit
also needs paragraph layout and editing behavior. Skia text modules are another
reuse option to evaluate rather than automatically duplicating that work.

There is useful dependency-porting overlap with Chromium here, but do not require
Chromium to link to the OS's exact Skia shared object. Its pinned version and
configuration may differ. Keep Skia-specific objects out of public service
protocols. Sharing pixel/buffer contracts and font resources remains useful even
when clients ship different rendering libraries.

GPU rendering is an eventual goal, including compositor acceleration. Keep scene
commands independent of CPU pixel mappings and window transport. The demo's
`ScenePainter` is a small experiment boundary, not a public canvas API. Its CPU
adapters complete drawing synchronously before committing their frame leases.

A future GPU backend must own its device/context and render resources, record
commands without requiring CPU pixel access, and transfer a render-completion
fence with the submitted buffer. The compositor must wait before sampling it and
return a release fence before reuse or retirement. Buffer import/export must
specify format, planes, stride/modifiers and access rights; configuration
generations and damage still apply. Device loss and shutdown must drain or cancel
GPU work before freeing resources. These are proposals, not current protocol
facilities. Keep GPU details out of layout and control state; avoid a synchronous
readback or full-frame CPU copy as the default accelerated presentation path.

The shared-glyph experiment keeps owned immutable copies of FreeType masks.
A deferred GPU text path must retain uploaded glyph resources until commands
complete. Skia adoption alone supplies neither GPU drivers nor these resource and
synchronization contracts. Measure a GPU implementation separately; CPU timings
do not predict GPU performance.

## Declarative framework options

Declarative UI needs a runtime model as well as convenient syntax. For example,
an application can declare a column containing a bound text field and an enabled
Save button. The toolkit must preserve focus and editing state while those
declarations change, recompute layout, invalidate painting and cancel callbacks
when their owner disappears.

| Option | Fit and remaining cost |
|---|---|
| DesktopOS C++ toolkit | Closest fit to the current implementation language and allows control over native conventions. Start with typed declarative builders and explicit state bindings over a retained tree. The OS project owns layout, controls, text editing, accessibility, inspection tools and long-term API design. |
| Slint with a DesktopOS backend/style | Reuses a declarative language, reactive runtime and controls. Its custom platform/window interfaces and software renderer make it a candidate for a bounded port experiment. Building its C++ integration from source also requires a Rust toolchain/runtime port. Validate desktop requirements such as multiple windows, IME, accessibility and dynamic font fallback; an embedded framebuffer demo would not prove them. |
| Qt Quick/QML with a DesktopOS platform port | Reuses QML, controls and broader Qt infrastructure. Requires Qt Core/event-dispatch support as well as QPA, fonts, input and other selected modules. Qt Quick has a software rendering path, with feature limitations. This is a substantial toolkit port and may make sense if Qt application compatibility is itself a goal. |

Sources: [Slint backend/renderer interfaces](https://docs.slint.dev/latest/docs/slint/guide/backends-and-renderers/backends_and_renderers/),
[Slint C++ source build](https://docs.slint.dev/latest/docs/cpp/mcu/generic/),
[Qt Quick](https://doc.qt.io/qt-6/qtquick-index.html),
[Qt platform abstraction](https://doc.qt.io/qt-6/qpa.html),
[Qt Quick software limitations](https://doc.qt.io/qt-6/qtquick-visualcanvas-adaptations-software.html).

The recommended first investment is the shared platform contracts and one small
native application. Evaluate Slint's porting surface before committing to a new
UI language. If owning the framework is a project goal, typed C++ declarations
can establish the model first; a compiled markup language or scripting frontend
can be added later. Neither V8 nor a JavaScript runtime is required for this path.

For an in-house toolkit, establish these contracts early:

- Stable component identity and explicit ownership for state, bindings and events.
- Retained layout/render nodes with separate layout, paint and semantic invalidation.
- Intrinsic measurement, constrained layout, scrolling and eventual list virtualization.
- Focus traversal, keyboard activation and accessibility roles on the first controls.
- Theme values shared by controls and shell decorations through a common definition.
- Async work whose completions return to the UI thread and respect view lifetime.

Avoid implementing CSS or a DOM just for potential Electron compatibility. Chromium
would still use Blink. Building React-style syntax over native controls would also
be a separate application framework, not support for existing Electron apps.

## Sequence and evidence

The [drawing demo](../apps/ui-demo/README.md) exercises the presentation foundation.
The CPU comparison and its limits are recorded there; subsequent phases are proposals.

1. **Presentation and drawing:** acquired frame leases, safe Console presentation,
   a resizable demo, clipped shapes/text and paced updates are implemented, with
   buffer-lifetime and fractional-scale tests. Native and Skia CPU rendering now
   share this presentation backend, with a separate Skia capability scene.
2. **Declarative controls:** build a small Settings application with a bound field,
   buttons, checkboxes and a scrolling list. Demonstrate keyboard operation,
   preserved focus after state changes and clean shutdown during async work.
3. **Native integration:** add robust text editing, menus/popups, clipboard, a file
   dialog and an accessibility provider. Implement services independently of the
   toolkit so other clients can consume them.
4. **Second client:** exercise those protocols from a small client without the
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
