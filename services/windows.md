# Windows and composition

The Compositor owns the display framebuffer. Clients render into shared pagesets
and submit them through the [Window interface](compositor/window.capnp).
Every program with a window is a client, normally through the
[window library](../user-include/window/window.h): the [shell](../apps/shell/README.md),
Settings, Files, the Terminal and the [drawing demo](../apps/ui-demo/README.md) among them.

It composes onto the outputs of `display/0` ([display.capnp](../drivers/display.capnp)). The first
is the first lit when the compositor starts, or else the first with a display connected, which it
lights at the mode chosen for that display, or else its preferred mode (see
[Coordinates and scaling](#coordinates-and-scaling)). Every other output with a display connected
is lit the same way whenever one is plugged in, and composed as the first is (see
[Backends](#backends)). Each output in use shows a
workspace of its own (see [Workspaces](#workspaces)), so windows are on every output, each on one.
The primary output, where the panel is and where an output going away gives its workspaces, is the
built-in display while it is in use, and otherwise the first in use. The outputs sit in one space
of pixels where a person put them (`Compositor.placeOutput`, which Settings' Display page calls),
each touching another along an edge and overlapping none (`arrangement::arrange` in
[arrangement.h](compositor/arrangement.h), tested on the build machine). A display placed where it
does not touch another, or over one, goes to the nearest place that touches and overlaps none, and
within a few units of lining up with a neighbor's edges or middle, it lines up. Where each sat is
kept in the record of the set of displays connected (see [Workspaces](#workspaces)), so the same
displays connected again sit as they did; a display not seen with these goes to the right of the
others, its top level with the primary's. A mouse or touchpad moves the pointer across them where two meet, and elsewhere it stops at
the edge; an absolute pointing device, as QEMU's tablet is, reaches only the first
(`Seat::extend`, tested on the build machine). The cursor is drawn on the output it is over (see
[Input](#input)). A display taken away puts its output out, and its workspaces go
to the primary output; with none other in use, the first keeps its workspaces and its screen's size
until a display is connected again. `Compositor.outputs` reports each output, its display's identity,
whether it is in use, and where, and what its display is taken to show
([color.md](color.md#characterizing-a-display)). [displays.md](displays.md) gives an overview of several
displays, from the model to the drivers.

| Component | Responsibility |
|---|---|
| `Scene` | Combine window buffers into damaged output regions |
| `Layout` | Tile the screen and move the dividers between windows |
| `Floating` | Place the windows out of the tree, above it |
| `Workspaces` | Hold a layout and floating layer per workspace, one shown, and where applications go back to |
| `WorkspaceFile` | Keep the workspaces in a file under `/User/State` |
| `Frame` | Draw borders, captions and buttons |
| `Seat` | Track pointer state, grabs and input focus |
| `Statuses` | Hold what each window says it is doing; see [status.md](status.md) |
| `RestoreRecords` | Pass how each program comes back to its windows to the Policy service; see [restore.md](restore.md) |
| Compositor service | Serve clients and coordinate display flushes |

Scene, layout, floating, workspace, frame and seat logic is tested on the host without a display
service; see [Validation](#validation). Pixel data remains in shared memory; RPC carries configuration, buffer
identifiers, damage rectangles and ready fences, and no renderer-specific objects. Renderer
commands and caches live in the client.

The compositor composes on the GPU where the display's GPU allows it, and on the CPU
everywhere else; see [Backends](#backends). Clients draw on the CPU either way, through the
same Window interface, and where the compositor composes on the GPU they may also draw on
it; see [Buffers drawn on a GPU](#buffers-drawn-on-a-gpu).

## Backends

At startup, `Screen::chooseBackend` opens a `GpuDevice` ([gpu-backend.h](compositor/gpu-backend.h))
on the GPU the display presents with, when its driver shares memory with clients as the AMD, Intel and
Apple drivers do, and a `GpuBackend` on it for the first output, when `drawing::VulkanDisplay` can
take that output by its connector's name and it is the output's size. That is the AMD laptop, the
XPS 13 and the MacBook Pro. Anywhere else, including QEMU and UTM, whose Venus shares no
memory with clients, and with `composition=cpu` on the boot command line, the compositor stays on
the CPU. The log says which it chose, and why
when it is the CPU.

A GPU that failed is [shown on the desktop](crashreporter.md#the-gpu), since the person loses speed and
HDR to it. That is one the display's driver has but could not start, or that the compositor could not
draw with, at startup; and later, an output that fell back to the CPU and did not come back to the GPU
at the next attempt. A machine whose display has no GPU the compositor composes on, as under QEMU, has
none to fail, and neither has one with `composition=cpu`. A display driver that declines its device,
leaving the firmware's framebuffer, is not noticed either.

Having chosen the GPU, every output composes there once it is lit: each has a `GpuBackend` of
its own on the one device, with its own swapchain, presents, pacing and cursor plane, and is
logged as composing on the GPU, or on the CPU and why. Window buffers are the device's, so
every output's backend samples them in place, and a window moving between outputs is drawn
from the same memory. An output whose backend cannot open composes on the CPU, drawing each
window buffer's pages, so a buffer a client drew on the GPU, which has none, shows nothing
there. An output that goes dark closes its backend, and opens another when it is lit again, or
once it unblanks if it was lit again while dark. One whose size or composition space changes
closes its backend and opens another on the same device at once, so the buffers that device made
are still sampled in place.

On the CPU, each window buffer is an ordinary pageset the compositor maps. The Scene draws
into a raster surface over the display's framebuffer, and a pass sends all of its damaged
rectangles in one `Output.flush`, which the driver shows together. A failed flush marks
every rectangle damaged again, since it does not say which reached the screen. A pass starts once
the last flush is answered, which [a Mac's display](../drivers/README.md#a-macs-built-in-display)
does when the picture is on the screen, so there the passes follow its refreshes.

The compositor makes these pagesets but the client pays for them: each buffer's charge is
passed with `pagesetCharge`, before the client gets its handle, to the payer of the
connection the window was made on, the program that opened `windows`
([Provider.connect](loader/service_registry.capnp)). A
program drawing large or many windows is then what its page limit and the out-of-memory
killer count them against; see
[pageset charges](../kernel/memory/memory.md#pageset-charges). The window's dialogs and
popups share its payer. On the GPU a buffer is allocated through the compositor's GPU
context, and one in system memory is charged to the compositor, which opened the GPU, so it
passes the charge on the same way; frame buffer memory is no process's
([Each context's memory](../drivers/gpu.md#each-contexts-memory)).

On the GPU, each window buffer is a
[shared image](../library/drawing/README.md#shared-images). The client maps its pages and
draws into them as before, and Graphite samples the same memory in place, so a commit
copies nothing. The compositor also maps the pages, for the CPU path's raster image.

A pass that would draw starts only once no present is queued, and then at the time `Pacing`
([pacing.h](compositor/pacing.h)) gives: a margin before the next refresh it can still make,
predicted from when presents reached the screen, a refresh period apart at the output's own
refresh rate (60 Hz's where it reports none). Damage from pointer reports and commits
during a refresh is drawn by that one pass. A pass per report or commit would queue a present
each, and a commit behind two queued presents would be answered two or three refreshes later,
so a client that draws a frame per answer, as `ui-demo` does, would run at a half or a third
of the rate. When nothing has been shown for 250 ms the pass starts at once, and its present
gives the next prediction. A pass that draws nothing, or one while the display is dark, never
waits, and neither does one on an output lit with variable refresh, which shows each present as
it comes, so there is no refresh to aim for.

The margin is the costliest of the recent passes plus a guard. A pass's cost is what it took
the CPU to record and submit and the GPU to draw. The guard stands for what those leave out:
the timer starting the pass late, the present thread waking for the GPU's fence, and the
flip's own write. Starting too late costs a whole refresh, and starting too early only the
difference, so the two directions differ. A higher prediction takes effect at once. A lower
one must stay clear of the margin for a run of passes, and then moves it a small step. A pass
that misses its refresh raises the margin further and holds it for a few seconds of passes.
`Pacing` has the numbers; they are not yet measured on the laptop. A present's report is the
refresh plus the waiting thread's latency, so one slightly later than predicted does not move
the prediction.

`Compositor.passes` gives each pass's margin and whether it missed. A commit's answer gives
`deadline`: the latest the window's next commit can arrive and be drawn for the next refresh. The deadline is the start of the pass the Pacing
predicts, so it holds only as well as the prediction does; zero means no pass is paced, as
on the CPU.

A pass acquires one of the swapchain's three images without waiting and damages what that
image missed since it was last drawn. It composites the Scene into the image with Graphite,
then queues the image to be shown and returns. If every image is shown or queued, the pass
draws nothing and its damage waits. `GpuBackend`'s own thread waits for each present to
reach the screen and wakes the coroutine awaiting it through a `Delivery`. The compositor's
thread is in the [interactive class](../kernel/performance.md#interactive-threads) only while
a pass draws, on either path, and normal for everything else it does, such as routing input.

A pass's commits are answered as soon as it has queued its present. Since a pass that draws
starts only once every earlier present is on the screen, every earlier pass has been drawn by
then, and a buffer the commits replaced is sampled by nothing, so its client may draw into it
while the frame that replaced it waits for the refresh. That keeps a program the GPU limits
fed with three swapchain images, as Wayland compositors do by answering when they draw a frame.
Answering only once the frame reached the screen would hold each buffer a refresh longer, and
leave the GPU idle while such a client waited for one (see
[the AMD driver's clock limits](../drivers/amdgpu/README.md#clock-limits)). Two things still
read a replaced buffer after that, and while either may, the pass's commits are answered once
it is on the screen: the display, when it is showing one of a window's buffers
[as it is](#showing-a-buffer-as-it-is), until a later present replaces it; and a
[workspace snapshot](#workspace-transitions), whose copy is submitted before the next pass and
finishes before that pass is on the screen. A pass that draws nothing answers its commits with
the newest queued present, which may still sample a buffer they replaced, or at once if none is
queued. Input to photon is measured once the frame is on the screen either way. A present
reaching the screen frees an image, and wakes a pass that found none.

Nothing is drawn while the display is dark, from a blank request until an unblank is
answered, since presenting fails then. A blank waits until the queued presents are shown.
The damage waits, and the unblank wakes a pass. Commits are answered meanwhile, on either path,
as a [hidden tab's](#layout-and-decorations) are: at most about once a second. A client may wait
for its answer before it draws again, as a Vulkan swapchain waits for an image without end, so a
program drawing in the dark would otherwise stop until the screen lit. A buffer the display was
[showing as it is](#showing-a-buffer-as-it-is) can come back to its client a moment before the
blank takes effect.

A Vulkan failure falls back to the CPU. An image that cannot be acquired or presented, or a
present that cannot be shown, falls back the output it was for; a window buffer that cannot be
shared or mirrored falls back every output. The output's swapchain is closed, what its queued
presents carried is answered, and its windows are shown again with their buffers' raster
images. Its Scene is attached again, so frame caches are remade for the CPU canvas and
everything is damaged. The CPU path's first flush then shows the output's own surface again.
The device and the buffers it made stay for their clients.

The usual failure is the GPU driver resetting a hung GPU, which loses the compositor's context
if it had work in flight ([Resetting the GPU](../drivers/amdgpu/README.md#resetting-the-gpu)),
after which a new context works. So the compositor tries the GPU again, as `Recovery`
([recovery.h](compositor/recovery.h)) times it: 3 s after the fallback, once the driver has
noticed the hang and reset, then 10, 30 and 60 s after each attempt that fails, and never while
the output is dark. Each output keeps its own `Recovery`. An attempt opens a new `GpuBackend`,
on the device the other outputs present on, or, when none does, on a new `GpuDevice`, whose
Vulkan device connects to the driver anew while buffers still hold the lost one
([the Mesa port](../ports/mesa/README.md#radv)). On success the output's windows are shown
again and its Scene attached again, as for the fallback, so everything there is redrawn on the
GPU.
A fallback within a minute of returning goes on from the delay after the one that brought it
back rather than starting over: the compositor is not told whose work hung the GPU, and its own
drawing may be what fails, so a GPU that keeps failing is tried a few times, further apart, and
the driver stops serving a program it blames for four resets in a minute. After the last attempt
fails, the compositor stays on the CPU.

Each buffer keeps the `GpuDevice`, Vulkan context and GPU connection it was made with, since its
client goes on drawing into it after a new device replaces the one that made it; the old context
goes when the last such buffer is released. A buffer's texture is sampled only by backends on
the device that made it. A buffer with pages that an output's backend cannot sample, made on the
CPU or by an earlier device, is drawn there through a mirror (`Mirror` in
[buffers.h](compositor/buffers.h)): a buffer the current device makes, kept with the client's, into
which the compositor copies the client's pages whole before a pass draws, once a commit has shown
them. Copying only then is what makes it safe, since a pass starts only once no present is queued
and so the GPU has finished sampling. A mirror costs a buffer's memory, counted against the
compositor's GPU context, and a copy of the window per commit, until the client acquires buffers
again, as it does when the window's size changes. The image a buffer is drawn with in its
window's color space holds the mirror it was made from, if any, and so the device that made it.

The GPU path also samples buffers clients drew on the GPU; see
[Buffers drawn on a GPU](#buffers-drawn-on-a-gpu), and shows a fullscreen window's buffer on
the display as it is when nothing else would be drawn; see
[Showing a buffer as it is](#showing-a-buffer-as-it-is). The display engine draws the cursor;
see [Input](#input). It does not offer these, which would each be separate work: **overlay
planes** for a window's buffer that does not cover the screen, and **a render thread** that
would take drawing off the executor.

Its costs: the compositor loads Mesa at every boot where such a GPU is found (opening the
display took about 70 ms in `graphitepresent`), and window buffers count against its GPU
context's limits, though each in system memory is charged to its client. A client that changes its buffer while it is sampled garbles only its own
window, as on the CPU path.

### GPU memory

On the GPU the compositor holds GPU memory of its own, beyond the window buffers it passes to
their clients. On the Intel GPU that is system memory charged to the compositor, so it is most of
what `ps` shows as owned beyond private; on the AMD GPU it is mostly VRAM, which counts against no
process. It is:

- each output's swapchain, three images the output's size;
- what Graphite keeps for the device's context and for each output's recorder
  ([vulkan.h](../user-include/drawing/vulkan.h)): textures drawn into, such as a translucent
  window's layer, a workspace snapshot and the frame caches, and buffers of vertices, uniforms
  and uploads, which it keeps once drawn with to use again: up to `VulkanContext::kBudget`,
  96 MB, for the context, and four of an output's images' worth, at least 32 MB, for its
  recorder (`VulkanDisplay::budget`);
- each output's uploads of images that were not on the GPU, such as the wallpaper and cached
  raster glyphs, which Graphite does not count against any budget, since the display holds
  them; the trims below and a 64 MB cap limit them instead;
- and the driver's own: its state pools, the pipelines Graphite compiles, which it never frees,
  and the [mirrors](#backends) of buffers it cannot sample.

The compositor gives back what nothing uses as Chromium's GPU process does
(`Screen::trimGpu` in [compositor.cpp](compositor/compositor.cpp)). After a pass on the GPU, at
most once a second, Graphite frees what nothing has used for five seconds. A second after the
last pass, it frees everything nothing uses, and again a second after that: Graphite counts a
resource as used when it learns it was let go, which the first trim may be the first to learn,
so what the last passes let go of goes with the second. Each trim also lets go of an output's
uploads whose image nothing besides the display holds, so a replaced wallpaper's goes, while
the shown one is never uploaded again however long windows cover it; past 64 MB of uploads the
least recently drawn go at once. When memory comes under pressure
([`systemPressureObject`](../kernel/memory/memory.md#volatile-memory-and-pressure)), everything
nothing uses goes at once, and at the critical level also each recorder's atlases and glyphs and
every upload, which later passes make again; the log says how much went.

`Compositor.memory` gives these figures, without the driver's own, and
`gpumemory [seconds]` ([gpumemory.cpp](../apps/displays/gpumemory.cpp)) prints them, once or once
a second.

### GPU desktop effects

The GPU backend enables [Scene's effects](compositor/scene.h). Floating windows, including
dialogs, and overlays cast a faint broad shadow and a smaller contact shadow. Tiled windows
and the panel cast none. Shadow sizes follow the display scale, and damage includes their
pixels outside the frame when a surface moves, changes order, becomes tiled or closes.
Shadows are filled rectangles with normal blur masks, an offset and a translucent black
paint. On Graphite these use its analytic rectangle blur with a cached integral lookup
texture, rather than image-filter layers and separable blur passes over the window's area.
Clipping to each damaged region leaves window movement independent of a shadow image cache.

Menus, dialogs, floating windows and tiled windows fade in over 120 ms with their first
visible committed buffer, and fade out over 120 ms when their channel closes. Frame,
content, shadow and emphasis are drawn into one independently owned transparent surface
and its snapshot blends at the window's opacity over the content beneath it. The surface
covers the damaged part of the window and its shadow; a canvas unable to allocate it uses
a saved opacity layer. Snapshot ownership keeps the intermediate image valid through GPU
completion. A fading window's text stays at the granted geometry, neither moved nor scaled.
Configuration, focus and input routing take effect immediately.
The panel appears and departs immediately. Selecting an already displayed tab does not
replay its entrance. [Workspace slides](#workspace-transitions) move the workspace as a unit
without restarting its windows' entrance fades.

A closing window leaves the layout and input seat immediately. Scene retains its last
image and backing resources until the fade completes, preserving its order relative to
surviving surfaces as arrangement raises them. Closing during an entrance samples its
current opacity before fading out. A window without a visible buffer leaves immediately.
The retained image is removed when the fade completes, effects are disabled, or Scene is
reattached. A live window's buffers are released by the usual rules.

#### Smoked glass

Beneath a window that asked for it ([translucent windows](#translucent-windows)), Scene draws what
is below as [`drawing::smokedGlass`](../user-include/drawing/glass.h) makes it: blurred by a
Gaussian of 10 logical units, a little more colorful, and darkened on a curve that keeps dark tones
and brings white down to 52 percent, so light text on the window stays readable over anything. The
panel's lies over the wallpaper; the launcher's, menus' and notifications' over windows. The top row
of a surface other than the panel adds the light behind it to its outline, as an edge of glass
catches it.

The blur is drawn on copies halved until it needs only a few pixels, once: Scene keeps the result
with the window and draws it again as it is while the window's own content, the cursor and hints
change. Anything drawn below the window where it lies has it made again, and all of the window
redrawn, since the blur spreads a change over it. It takes in only what is directly behind the
window, as if that were mirrored past the window's edges, so nothing changing beside the window
does either. A still of a window alone, such as a screenshot of one, has the plain color, since
nothing is behind it.

#### Workspace transitions

Showing another workspace slides its content horizontally over 180 ms with cubic ease-out.
A later workspace enters from the right while the outgoing view exits left; an earlier
one reverses this. Jumps across several workspace positions take the same duration without
showing intermediate workspaces. The desktop below the panel, including window frames and
shadows, moves as one plane. The panel, global overlays, the panel's dialogs and the cursor
stay fixed.

Before switching placement, the GPU backend captures [Scene's workspace painting](compositor/scene.h)
into an independent GPU image. It submits the copy on the presentation queue before any
later present can release the sampled client buffers. There is no CPU pixel readback or
wait for the GPU. The outgoing view stays frozen while the incoming workspace uses live
commits. Closing windows in the outgoing workspace leave with that captured view; closing
global overlays continue their fades at fixed positions. Retargeting samples the current
transition at the switch's monotonic time and captures that composition, then immediately
starts a new 180 ms slide to the requested workspace; transitions do not queue. Only the
active outgoing image is retained by Scene; GPU work already submitted retains its own
image references until completion.

Workspace selection, focus and keyboard routing change immediately. Pointer button or scroll
activity settles the slide before input is routed against the destination's granted geometry;
enabling relative pointer capture also settles it. Deleting or resetting a workspace, restoring
workspace settings, reattaching Scene, disabling effects or locking the session ends the slide. Drop
hints and confirmations are removed when a slide starts. Slides use the GPU presentation pacing and
damage the workspace while active, then stop scheduling frames.

A [three-finger swipe](#input-devices) holds the workspace shown as far out of its place as the
fingers have gone, 50 mm for its whole width, with the workspace beside it coming in
(`Scene::holdWorkspace`). The one shown goes on drawing its windows' commits, and focus stays in it,
while the one beside is a picture of its windows' last buffers, painted when it first comes into view
(`Scene::paintHidden`). Past the first and last workspace it gives up to a tenth of its width, with
the wallpaper shaded beyond its edge. As a finger lifts, the workspaces settle on the one that fills
more of the screen, or if the fingers were moving at 40 mm/s or more, on the one they were moving
toward, or back if they had turned round. Only then is the workspace switched, as above but from
where the fingers left it, in the 120 to 250 ms that begin at about their speed. A swipe that begins
during a slide takes it up where it is. [swipe.h](compositor/swipe.h) has these rules, tested on the
build machine. A press or a scroll from another device settles a held workspace, and those fingers
move it no more.

A swipe is not followed on the CPU, or to or from a workspace with a fullscreen window, which covers
the panel the others slide beneath: the switch comes at once, 5 mm after the swipe begins.

CPU switching and switching while the GPU display is dark are immediate. Failure to allocate
a snapshot also skips the optional slide; recording or submission failure invokes the normal
CPU fallback.

#### Layout motion

When a tiled window opens, closes, moves to another tile or workspace, or floats or joins a
stack, the tiles that stay on screen move their frames to the new arrangement over 120 ms
with cubic ease-out, starting from where each is drawn, so a change during a move retargets
it. Only the frame moves: chrome is drawn at the moving frame with its usual thickness, and
the client's buffer is drawn at its own size from the content's top-left corner, cropped,
with the window face filling the rest, as an outdated buffer is between a resize and the
client's next commit. Text is never stretched, and a buffer committed for the new size during
the move is drawn at once. A closing window fades in place while its neighbors grow over it.

Only `Screen::arrange` callers that change which tiles a workspace holds ask for motion (see
`Motion` in [compositor.cpp](compositor/compositor.cpp)); dragging a divider, floating window
movement, fullscreen, workspace switches and output or scale changes place windows at once.
Configuration and input routing use the new geometry immediately, so a press during the move
reaches the window that will be there. Floating windows, dialogs, overlays and the panel
never move this way.

#### Other desktop effects

The placement hint fades in at its first target and eases between subsequent targets over
120 ms. Changing target samples the previous transition at the input event's monotonic time
and starts from there, so even targets that follow continuous pointer reports keep moving.
Its rule and fill share the fade, and dropping or canceling removes the hint immediately.
A successful caption or tab drop into a stack or out to a floating window leaves a
selection-colored outline at the actual granted destination, fading over 180 ms.
Cancellation and ordinary floating-window movement do not show this confirmation.

The selected caption's background and title colors ease between their focused and unfocused
states over 120 ms. Reversing focus samples the current color before retargeting. Only the
caption background blends cached endpoint images; titles, icons and buttons are drawn
once at their fixed geometry. Focus and input routing change immediately.

A parent with a visible dialog receives a faint black shade over its frame and content,
easing to or from alpha 24/255 over 160 ms. A dialog without its first buffer does not dim
its parent. Each parent is shaded once, including in nested chains, and unrelated windows
are unaffected. Scene tracks the direct parent separately from Seat's innermost modal input
target, so a pending nested dialog does not interrupt a parent's shade. Pressing
a blocked parent briefly highlights the innermost dialog's frame with a selection-colored
outline that fades over 260 ms; repeated presses restart that pulse. The press itself is
handled as [Dialogs](#dialogs) describes.

The Scene samples transitions from monotonic time before drawing each paced GPU pass, and
samples hint motion when its target changes.
Active transitions request subsequent passes through the presentation queue and
pacing timer; there is no effects timer or continuous redraw after they settle. Drawing
stops while the display is dark, and an elapsed transition finishes on the next lit pass.
Reattaching the Scene for mode, scale or appearance changes, or switching fullscreen, finishes
transitions at their target geometry and focus colors, and clears drop confirmations and attention pulses.
Effects do not redraw client buffers.

CPU composition disables these effects: no shadow filters, window fades, layout motion, hint or
focus transitions, parent shading, attention pulses or drop confirmations. Windows, menus,
tiles, hints and focus colors appear immediately, and closing windows depart immediately. Falling
back from the GPU cancels the transitions, removes the effects and redraws with the CPU
backend. This also applies to `composition=cpu` and the CPU compositor in QEMU, even when Vulkan is available offscreen.

### Sharing the screen

Other programs can change what the screen shows: a `Output.flush` shows the framebuffer, and
a Vulkan program presents its own images. `Output.showing` reports each change
([display.capnp](../drivers/display.capnp)), with whether the screen shows the framebuffer
and whether the compositor's connection flushed it last. The compositor's own flushes and
presents change nothing it reacts to. It redraws the whole screen when the screen is not its
picture:

- On the GPU it never flushes, so the framebuffer on the screen is another program's. It
  showed after a flush, or after another program's image went away. The redraw's present
  takes the screen back.
- On the CPU its picture is the framebuffer, which every Display client maps, so a flush
  through another connection may have written over it.

While another program's image is shown, the compositor leaves it alone rather than fight
for the screen. On the CPU, though, its next flush still shows the framebuffer again, as
`Output.flush` always does. AMD, Intel, VirtioGpu, AppleDcp and FirmwareFb implement `Output.showing`
with the shared `display::Showing` ([showing.h](../user-include/display/showing.h)).

On the laptop on 2026-09-30, composing on the GPU, the desktop came back as soon as the
suite's display test had flushed its test picture, and as soon as `vkpresent` and
`graphitepresent` ended. That was seen on the screen; nothing logs it.

## Coordinates and scaling

Window dimensions and input coordinates use logical units. Scale is an integer in
120ths: 120 means 1.0, 180 means 1.5 and 240 means 2.0. Buffer dimensions and damage
use pixels. An input event also says which of its unit's pixels the pointer is on
(`pastX` and `pastY`), for a client that needs the pixel. Use the shared conversion helpers so allocation and rendering agree
on rounding. Placement uses whole logical units, and an output's logical size is
rounded down, so at a scale that does not divide it, as the system scale or one set by
hand may not (see the scales offered, below), the output can have up to a unit of pixels
past it on the right and bottom. Tiles on those edges, and fullscreen windows,
reach the output's last pixel; the panel is as many whole units wide as
reach it (`window::logicalCovering`), and the output crops the fraction of a unit
past its edge.

Clients report the scale they rendered at. When it differs from the output scale,
the compositor resamples. The Terminal sizes its text again at the configured
scale. Logical units provide density-independent
layout; the configured scale does not itself measure a display's physical density.

Each output has a scale of its own, and a window takes the scale of the output it is
on. Scales are
settings a person reads and writes as multipliers, 2.0 for 200%, which the
compositor converts to the 120ths everything below it counts in
([display-scale.h](compositor/display-scale.h)). A display takes:

- its own scale in `system.display.displays`, by the identity `Compositor.outputs`
  reports, which Settings' Display page sets;
- otherwise the one its EDID's size gives: of the scales offered it (below), the one
  whose logical units per inch, along the diagonal, are nearest 127 for a built-in
  panel, which is seen from nearer, and 109 for any other display. The laptop's
  25-inch 2560x1440 monitor comes out at 100%, and the XPS 13's 2560x1600 panel, 226 per
  inch, at 166⅔%;
- otherwise, where its size is not known, `system.display.scale`, 2.0 by default, if that
  leaves it at least 1280x800 logical units (either way up), and 100% if not
  (`scaleFromPixels`). So a 2560x1600 display is drawn at 200%, and 1920x1080 and 1280x800
  ones at 100%. The key is not on Settings' Display page;
  `Settings set system.display.scale 1.5` changes it.

A display's size is not known where its EDID gives none, where it has no EDID, as the
firmware's framebuffer has none, and where the output is a window on a host
(`OutputInfo.emulated` in [display.capnp](../drivers/display.capnp)), as a virtual
machine's is. QEMU gives such a window an EDID, but with nothing from the host to go by it
makes the size up, at 100 pixels per inch whatever the host's screen.

The scales offered a display, which Settings' Display page lists and a size picks from, depend
on its mode (`offeredScales` in [display-scale.h](compositor/display-scale.h)): from 100% to
400%, those that make its logical size whole units both ways, and whose units meet whole pixels
at least every 5 units, which a scale of p/q in lowest terms does every q. A 2560x1600 panel is
offered 160% and 166⅔% but not 150% or 175%. Of a display with [a camera](#beside-a-camera) only
the width has to be whole, since few scales divide its height. A scale set by hand or saved at
another mode is still drawn at; `Compositor.outputs` reports the scales offered with the size the
EDID gives.

Each entry in `system.display.displays` may also name a mode, its width, height and
refresh rate, which the display is lit at when it offers it: of that size, at the
refresh rate nearest the one named. A display without one is lit at its preferred
mode. Where the mode offers variable refresh, the display is lit with it unless the entry's
`variableRefresh` is off: each frame is shown when it is drawn, down to the mode's slowest
refresh rate when nothing changes ([display.capnp](../drivers/display.capnp)'s
`OutputMode`). `Compositor.outputs` lists the modes each display offers, and whether each has
variable refresh.

### Beside a camera

A display may have a camera in the middle of its first rows, as a MacBook Pro's has in 64 of its 2234,
which its driver says (`OutputInfo.camera` in [display.capnp](../drivers/display.capnp)). The
panel takes those rows, as tall as they are where they are taller than it is, and
`Compositor.outputs` says which part of their width the camera takes, which the Shell
[leaves empty](../apps/shell/README.md#compositor-integration). Nothing else is placed there: tiles,
floating windows, menus, popups and HUD surfaces are below, on an output without a panel as well. A
fullscreen window is as tall as the rest, and the rows are black above it (`Scene::blacken`). The
pointer goes everywhere, behind the camera included.

### One space for every output

The space every output shares counts in pixels at the system scale: the seat keeps
the pointer there, and windows' frames and content are placed there for input. An
output at another scale covers its logical size there, so the pointer crosses the same
logical distance on each, and an output's own pixels are converted to and from it at
its edges. `Compositor.outputs` reports where each output sits in logical units, its
logical size, and its scale.

The compositor follows the settings with a settings
[`Watcher`](../library/settings.md#following-changes) and applies a new value when
it is saved, whether by the Settings command or window or by editing
`/User/Settings/System/Display.json`. That includes a user file found once `/User`
attaches after the compositor started. A new scale is applied to an output the way a
new mode is: its logical size changes, and its windows are laid out again and
reconfigured with the new scale. A new mode lights the display again at it, which the
display engine reports as a new mode. A new system scale also changes the shared space,
so every output is laid out again.

A reconfigured window keeps showing the buffer it has until its client commits one
for the new configuration. `Scene` draws that outdated buffer unscaled from the
content's top-left corner, cropped where the content shrank and filled with the
window face color where it grew, rather than resampling it; see `Scene::show` in
[scene.h](compositor/scene.h). A [translucent window](#translucent-windows) is not
filled there, and what is beneath it shows. The same rule applies to every reconfiguration,
including a divider drag and a display resize, except an overlay's: a popup, menu or
HUD surface on screen stays drawn at its old size and place, with its shadow, until its client
commits a buffer for the new size, so it changes size in one step. Its input uses the new
geometry at once, as every window's does. A buffer committed for the current
configuration at a scale other than the output's is still resampled to fill its
window: with linear filtering when composing on the GPU, and with the nearest pixel on the
CPU, where filtering is slow. With linear filtering a window's damage grows by one buffer
pixel on each side before it is mapped to the screen, since each screen pixel then blends
the buffer pixels on either side. The window library always commits at the configured
scale, so only a client drawing through the raw protocol at another scale is resampled.

Composition is one uninterrupted call during which the compositor answers nothing
else. Resampling a full-screen buffer through Skia's raster path is the expensive
case, which is why outdated buffers are drawn unscaled. Resampling every outdated
buffer, the first pass after a scale change took about 2.7 seconds for a 2560×1920
output, and composition over the whole test suite 48 seconds. Drawn unscaled, that
pass took 0.12–0.22 seconds, against 0.12 seconds for the first frame at startup,
and the suite's composition 5.3 seconds. Measured with
`tools/run.py test aarch64 --headless --trace=app` (TCG, 2026-09-22) and temporary
spans around `Scene::composite` and its drawing steps. Composition is not split
across executor turns; at this cost a pass is no longer than a full redraw.

## Window and buffer lifetime

`createWindow` returns a dedicated channel. A window becomes visible after its first
accepted commit and is destroyed when the channel closes. A process may hold several
windows.

`configure(since)` returns immediately when the supplied generation differs from
the current one; otherwise it waits for a change. A resize or layout change updates
the content dimensions and generation.

A configuration also gives the most content a floating window may have on the screen
(`largestWidth` and `largestHeight`): the area below the panel less a frame, which
`Window.setSize` holds a size within, so a client sizing a window to what it shows can
fit it there itself, keeping its proportions. It changes with the screen or the panel.
`resized` says a person has resized the window by its frame since it opened, for such a
client to stop sizing it, as a [preview](../library/ui/files.md#previews) keeps the size
a person gave it.

It gives the fastest and slowest the window's output refreshes (`refreshMillihertz` and
`slowestRefreshMillihertz`, in thousandths of a hertz), so a client can pace its drawing to the
display: equal at a fixed rate, and apart where the output is lit with
[variable refresh](#coordinates-and-scaling), as seldom as the mode's slowest rate. Both are zero
where the output reports no rate. Either changing, as when the window moves to another output or
its display is lit at another mode, is a new configuration.

`acquire(width, height, format)` allocates a buffer in the compositor and returns its ID,
pageset and stride. `PixelFormat` is opaque `xrgb8888`, the default, or premultiplied
`argb8888` for a [translucent window](#translucent-windows); `xrgb2101010` is for
[buffers drawn on a GPU](#buffers-drawn-on-a-gpu) only, and `nv12` and `p010` are
[video samples](#buffers-of-video-samples). The pages cover at least `stride * height` bytes, which is what
a client maps; a GPU allocation may extend past that. Clients must use the returned
stride rather than assume tightly packed rows.

`commit` submits a buffer, render scale, configuration generation and damage list
as one operation. The damage is where the buffer differs from the one the window showed before,
in its pixels; the compositor redraws only that much of the window. A window's first commit,
and one whose buffer differs in size or scale from the one it replaces, redraws all of it
whatever the list says. A stale generation or zero scale returns `kInvalid` before
changing the scene. One commit may be outstanding per window; another returns
`kNotReady`. The reply identifies replaced buffers that are now safe to reuse, gives the
deadline for the next commit, and says when the commit before reached the screen; see
[Backends](#backends) for when it comes and [Showing a frame at a time](#showing-a-frame-at-a-time)
for the last.

A commit outstanding when its channel closes, as when the program drawing through a
[`connect`](#buffers-drawn-on-a-gpu) channel ends, no longer holds back the window's other
channels. It is still answered by the pass that carries it, so the buffer it replaced stays
until nothing reads it; one still held for its [ready fence](#ready-fences) goes with the
channel. A commit that has waited more than five seconds for its answer is logged once, with
whether a pass has carried it and whether its output is dark, since its client has most likely
stopped drawing.

Each input event carries when the input that made it reached the machine, the
interrupt its driver stamped, and a commit carries the newest such time the window had
read. The compositor measures from it to the frame's presentation; see
[input to photon](../library/trace.md#input-to-photon). The window library sends the
newest time `input` returned with every commit; the C surface API for Vulkan sends none.
`release` disposes of an allocation, returning `kNotReady` while it is displayed
or referenced by an outstanding commit, and `kNotFound` for an unknown ID.
Recommitting the current buffer remains allowed by the raw protocol and releases
nothing; the safe client API does not offer a writable lease on that buffer.

On the GPU, the driver revokes a buffer's pages when the compositor frees it on `release`.
The client library unmaps a buffer only after `release` is answered and does not touch
it in between. A raw-protocol client that kept writing a released buffer would fault.

### Translucent windows

A buffer acquired as `argb8888` holds premultiplied 0xAARRGGBB pixels, which the compositor blends
over what is beneath the window rather than copying. Such a window hides nothing, so composition
draws the windows below it and the desktop wherever it lies over them, and a change beneath it shows
through without its client committing again. A shadow is never drawn under a window's own frame,
which a translucent window would show. Blending works on both backends: on the CPU from the raster
image, on the GPU from a shared image whose stored alpha is sampled instead of forced to one. The
scene's host tests check the blend and a change showing through. A buffer drawn on the GPU and
attached as `argb8888` is blended the same way ([buffers drawn on a GPU](#buffers-drawn-on-a-gpu)).
The client library's `Window::setTranslucent` chooses the format for later acquisitions, and a
[window host](../library/ui/README.md#window-host) whose palette has a translucent face
(`Colors::faceOpacity`) sets it. The desktop panel and HUD surfaces use it for their dark,
see-through look. A window translucent only where it leaves holes for its [embedded
surfaces](#embedded-surfaces) says so, and hides what is below it everywhere else.

A translucent window can ask with `Window.setBackdrop` to show what is beneath it through
[smoked glass](#smoked-glass) instead. It names a plain color that is drawn beneath it wherever the
compositor draws no effects, so one face serves both: over glass it can be more transparent than
text could be read on without. The window library's `Window::setBackdrop` makes the call, and a
window host makes it for a palette with a `Colors::backdrop`, which `ui::hudColors` gives the
desktop's own surfaces.

### Window colors

A window's pixels are sRGB unless it says otherwise with `Window.setColor`, which describes the
next commit's and later ones' primaries and transfer function, or names the space its output
composes in, which `configure` reports as `color` (the window library's
`Configuration::colorPrimaries`). The compositor draws a described window's
buffers converted into that space, clipping colors outside it, and shows one as it is only where the
window drew in that space. An
output composes in sRGB, or in its display's own primaries when the display is wide or its display
engine cannot convert to it. A window described as HDR is tone mapped to what its output shows
([HDR](color.md#hdr)), which `configure` reports as its `headroom`. A program calls it through `Window::setColor`, or for a Vulkan
swapchain's window, which sets it from the swapchain's color space, `desktop_window_surface_set_color`
([surface.h](../user-include/window/surface.h)). See [color management](color.md#windows),
which also describes the displays' side.

### Ready fences

A commit may carry `ready`, an event end whose peer is held by whatever is still drawing
the buffer. The compositor makes the checks above at the call, then holds the commit
until `window::kFrameReady` ([fence.h](../user-include/window/fence.h)) is set on that end,
and only then puts the buffer in the scene, damages it and wakes a pass. Until then the
previous buffer stays on screen, the commit is the window's outstanding one, so another
returns `kNotReady`, and the committed buffer cannot be released. A configuration change
meanwhile does not refuse it, as one after an ordinary commit does not. A fence already
set when the commit arrives is treated as no fence.

If the peer closes without setting the signal, the commit fails with `kPeerClosed` and
changes nothing. A producer that never signals and never closes holds only its own
window's commit; the compositor has no deadline for it. Closing the window abandons the
wait.

There is no release fence. The reply names released buffers only once nothing in the
compositor reads them: on the CPU path after the flush, and on the GPU path once the pass
that replaced them is queued, or on the screen where something may still read them (see
[Backends](#backends)). Any producer, including a GPU, may write a released buffer as soon
as the reply arrives.

An event pair is the fence because it already exists, a port waits on it like anything
else on the compositor's executor, and its `kSignalPeerClosed` tells a waiter that the
producer is gone, which a value on a timeline would not. A commit's fence costs one
`eventCreate` and one handle in the message. Waiting on a GPU timeline directly would
have tied the compositor to libgpu's progress page and to futex waits outside its port.

The window library passes no fence: its frames are drawn on the CPU before commit. The
suite's raw-protocol test covers a held commit, its release once signaled and an
abandoned fence.

### Showing a frame at a time

A commit's answer gives `shown`: when the window's previous commit reached the screen, in
microseconds on the monotonic clock. On the GPU that is the refresh that showed it, as
[`refreshed`](#keeping-in-step-with-the-refreshes) has it; on the CPU, when the driver's flush
returned. It is zero where that commit was not shown, as for a window off the screen or a dark
display, and for a window's first commit. A frame's own time comes with the next commit's answer
rather than its own, since the GPU path answers a commit once its pass is queued, before the frame
is on the screen (see [Backends](#backends)), and by the next answer every earlier pass has reached
it.

A commit may also carry `target`: the earliest it is to be shown, on the same clock, or with
`relative`, how long after the window's previous commit was shown. The compositor makes the
checks above at the call, then holds the commit as it holds one for its
[ready fence](#ready-fences): the previous buffer stays on screen, the commit is the window's
outstanding one and its buffer cannot be released. A commit may carry both, and enters the scene
once its fence is set and its time has come. A time more than a second away is taken as a second
away.

The compositor puts the commit in the scene where the pass for the first refresh at or after the
target takes it, or with `nearest`, the refresh nearest it (`Pacing::release` in
[pacing.h](compositor/pacing.h)): halfway between the start of the pass for the refresh before that
one and the start of the pass for that one, so the time the timer wakes late and the prediction
moving do not change the refresh it makes. A target up to a millisecond and a half past a refresh,
or a quarter of a period where that is less, is still for that refresh: a client counts from when a
frame was shown, in the output's rate, and the prediction can have moved since
(`Pacing::tolerance`). Where nothing predicts refreshes, as on the CPU or when nothing has been
shown for a while, it enters at its target, or half a period before it with `nearest`, and is shown
by the next pass. On an output lit with variable refresh there are no refreshes to choose among: a
pass starts at once and is shown as it is drawn, so the commit enters as long before the target as
passes take to reach the screen, and is shown about at it, no sooner than the output's fastest rate
allows. How long they take is an average of how long after they were due to start they were shown,
leaving out those the display may have held back (`Pacing::lag`). A Mac's panel, which starts to
show a frame only every 240th of a second, shows one at the 240th nearest its target.

A relative time counts from the time the next answer would give. Where the commit before has
been answered but its frame is not on the screen yet, the commit waits to learn when it gets
there; after a commit that was not shown, and for a window's first, it counts from when the
compositor knows that. One timer serves every window, armed for the earliest commit due
(`Screen::releaseTimed`).

This is what Vulkan's `VK_EXT_present_timing` asks of a window system, which Mesa's window
surface offers with it ([the Mesa port](../ports/mesa/README.md#windows)). The suite's window test
checks a commit held for its time, for its time and its fence in either order, times counted
from a frame shown, not yet shown and not shown, and `shown` in each answer; `useWindows`
checks, through the compositor, that a commit for a time is neither answered nor shown much
before it.

### Keeping in step with the refreshes

A client that times its frames by a clock of its own, as Chromium's begin frames are, asks
`refreshed` for the latest refresh of its window's output that the compositor knows the time of,
with the output's fastest rate in thousandths of a hertz as the window's configuration gives it.
While the output refreshes at a fixed rate the refreshes after it come a period apart, so the
client can start each frame a fixed time before one. With variable refresh it is when the output
last showed a frame, and the next refresh comes with the next present, no sooner than the fastest
rate allows. An embedded surface is answered for its window's output.

The time is when the compositor last saw one of its presents reach the output (`Pacing::refresh` in
[pacing.h](compositor/pacing.h)): the refresh it predicted from the one before where the display's
report came at most a millisecond and a half after it, and otherwise, or with variable refresh, the
report's own time. It can be old, since the compositor presents only when something changed: a
client drawing every frame keeps it current with its own, and after the output has been idle a
client gets the last. Times extrapolated from it move away from the real refreshes by however far
the configured rate is from the output's real one, which over a second is a tenth of a millisecond
for a rate a hundred parts per million off. It is zero before the compositor has shown anything on
the output, after the output stops composing on the GPU, and wherever it composes on the CPU, where
a flush returning says nothing of when the screen refreshes.

The suite's window test checks that `refreshed` answers what the compositor gives and the
configuration's rate; `useWindows` checks, through the compositor, that the rate is the
configuration's and the time not yet to come.

### Client frames

[`Window`](../user-include/window/window.h) opens a window by title or takes an
owned, dedicated Window channel through `attach`. `setTitle` changes its caption
and tab label, including a hidden tab in a visible stack; an empty title clears it.
The [protocol](compositor/window.capnp) specifies the size limit and acknowledgment.
Title updates schedule decoration drawing without changing configuration or content
buffers. It belongs to one executor thread. `acquire()` returns a move-only `Frame`
containing a writable surface and a configuration snapshot. Only one acquisition,
lease or submission may be active
per window. An overlapping acquisition returns an invalid frame. Input and
configuration watches may run concurrently. A thread holding a frame is
interactive (`threadSetLatency`), so its processor runs at the fastest allowed state
while it draws: from the acquisition until the commit is sent or the frame is
dropped, when the thread gets back the class it had, which may be one the program
chose. A frame dropped on another thread leaves the one that acquired it interactive.
See [kernel/performance.md](../kernel/performance.md#interactive-threads).

A frame's pixels may be written only while its lease is held. Commit consumes the
lease; discarding an unsubmitted frame makes its buffer available again. The
client normally alternates between two shared buffers, reusing the replaced one
only after the compositor reports its release. A configuration watch changes
metadata without unmapping held frames. Acquisition retires available allocations
of obsolete sizes, keeping displayed memory until it is replaced.

A frame reports its buffer's age: how many of this window's commits ago its contents
were presented, 1 for the latest and 2 for the one before. With two alternating buffers
a reused buffer's age is 2. A frame of age n holds the image of n commits ago, so redrawing
what the n - 1 commits since then damaged, along with this frame's own changes, completes
it. An age of 0 means the contents are unspecified, and the whole frame must be drawn:
a newly allocated buffer, one whose last lease was dropped without committing, one the
compositor rejected, or one last presented for another configuration generation, even
at the same pixel size. The library tracks ages itself from the commits it numbers; the
protocol carries none. Damage describes differences from the last accepted image, not
from whatever an acquired buffer used to contain.

Ages are sound because the compositor only reads a buffer's pages and never replaces
them while the allocation lives. On the CPU path the Scene borrows the pages as a raster
image. On the GPU path a buffer is a linear shared image created for sampling and
copying, never as a render target, and moving the Screen between backends shows the
same pages with another image. The GPU path relies on the driver, RADV or ANV, keeping a linear
image's memory unchanged across layout transitions, which
[the shared image check](../library/drawing/README.md#shared-images) tests. Window
pagesets are not volatile, so the kernel's compression preserves them. Anything that
writes a client buffer from the compositor side would have to report that buffer's
contents as unknown.

The Terminal maintains a private image, copies into each acquired frame what its age
says it lacks, and submits its dirty rows; see
[terminal.md](terminal.md#resizing-and-presentation). It captures pixels and damage
without suspending; edits made during presentation remain pending for the next frame.

Commit returns `kPresented`, `kReconfigured`, or `kFailed`. A stale lease returns
`kReconfigured`; a server rejection refreshes configuration to detect a change the
client has not yet observed. Redraw the complete image and submit full damage for
the new configuration.
An uncertain commit failure stops the connection because it does not establish
which buffers the compositor accepted. Stop the window, drain its outstanding
coroutines with their referenced objects alive, then close it. An unsubmitted
frame retains its mapped storage even if the window closes, but cannot be committed.

Damage is clipped to buffer bounds. It describes pixels the client changed, avoiding
an extra logical-to-pixel conversion in the receiver. On the CPU path the display driver
provides no vblank event: completion follows the device flush, not a guarantee that a
physical panel has scanned out the frame. On the GPU path, completion follows the flip
to the image that holds the frame.

### Buffers drawn on a GPU

A client can draw its window on the GPU, where the compositor composes on the GPU: Vulkan
programs present into a window through `VK_DESKTOP_window_surface`
([the Mesa port's window surfaces](../ports/mesa/README.md#windows)), which is built on two
Window calls any client can make itself. There is no CPU path for these buffers, by design:
where the compositor composes on the CPU, or under Venus, whose driver does not attach memory
to the compositor's context, they are refused, and Vulkan offers the window no surface support.

`Window.connect` gives another channel to the same window. Calls on it share the window's
configuration, buffers and one outstanding commit; only the channel `createWindow`, `dialog` or
`popup` gave decides when the window ends, and its end closes the others. A Vulkan swapchain
presents from a thread of its own, with blocking calls, while the window's own channel belongs
to the client's executor, so it needs a channel no one else answers on. Buffers are released
when the channel that acquired or attached them closes, each once nothing shows it, so a
swapchain that is destroyed, or replaced when the window changes size, leaves nothing behind.
A window may have eight connections, and eight buffers it acquired and eight it attached. The
window library's `Window::connect` gives the channel, and
[`<window/surface.h>`](../user-include/window/surface.h) is the C interface Mesa uses over one:
blocking calls any thread may make. Its `Window::attachPixels` attaches a buffer on the window's own
executor, as VmWorker does with those of [Linux's programs](vms/bridge.md#pictures).

`Window.attach` makes a GPU resource the client drew into a buffer: a channel to a
`GpuResource` of the compositor's GPU, with its size, stride, offset, the DRM format modifier
naming its layout, the layout's memory planes after the pixels, and its format, `xrgb8888` for an
opaque buffer, `argb8888` for a [translucent](#translucent-windows) one, `xrgb2101010` for an
opaque one in [ten bits a component](color.md#window-buffers-in-ten-bits), or `nv12` or
`p010` for [video samples](#buffers-of-video-samples) a decoder on the GPU left. The client allocates
this memory, unlike every other buffer, which the compositor mints:

- **It counts against the client's GPU context**, and its system memory is charged to the
  client ([Each context's memory](../drivers/gpu.md#each-contexts-memory)). Memory the
  compositor allocated would count against the compositor's context, which every window shares,
  so one program could exhaust its limits for all.
- **Mesa's window-system code allocates and exports its images**, as it does for Wayland's
  `linux-dmabuf` and for the display backend here; importing memory someone else made would
  need a path through Mesa's image creation it does not have.
- **Nothing is taken on trust.** The compositor opens the resource through its own connection
  to the GPU, which says whether it is that GPU's (`kNotFound` if not) and how large it is. The
  layout must fit in that size, so sampling it cannot read past the memory, which would lose the
  compositor's GPU context. Only linear and the GPU's `presentModifiers` are taken, layouts the
  display can also show as they are. Some carry compression metadata. AMD's DCC is in planes
  after the pixels, which the client names; a layout given more or fewer planes than it has is
  refused, the driver refuses an image whose planes are not where its layout puts them, and the
  size check covers them too. Intel's compressed Tile4 keeps
  its metadata in flat CCS, outside the memory.
- **The client leaves each buffer readable.** A buffer with compression metadata may hold fast
  clears only the device that drew it can decode until it moves to Vulkan's present layout, which
  resolves them. Mesa's window surface commits an image only after that, since Vulkan presents
  only from that layout. The compositor samples the buffer as it is and never writes it, even to
  change its metadata (see [the drawing library](../library/drawing/README.md#imported-images)).

The compositor's Vulkan driver imports the memory, which attaches the client's buffer to the
compositor's own GPU context (`GpuContext.attach`, [drivers/gpu.md](../drivers/gpu.md#sharing-memory-between-contexts)).
That attachment keeps the memory alive whatever the client does, so a client that exits mid-frame
cannot pull it out from under a pass. Graphite samples it as a texture, as it does a shared
image, and [buffer ages](#client-frames) stay sound because the compositor only ever samples a
client buffer. After a fall back to the CPU these buffers have no raster image, so their
windows show nothing until their clients commit buffers of pages. A return to the GPU opens
another device, since a GPU reset may have lost the last one, and a swapchain goes on committing
the buffers it attached rather than attaching them again. So the compositor keeps a descriptor
for each buffer's resource while the buffer lasts, and imports it into that device the first
time the device draws it, and the window shows again with nothing asked of its client, even one
whose GPU context has gone, since the descriptor keeps the memory. A buffer
the new device cannot import is logged and shows nothing until its client attaches another.

A client commits a GPU buffer as any other, once the GPU has finished drawing it, or with a
[ready fence](#ready-fences) a producer sets when it has. Its damage is what Vulkan's
`VK_KHR_incremental_present` names for the present, which RADV and ANV offer: up to
`DESKTOP_WINDOW_MOST_DAMAGE` rectangles, more becoming the one that bounds them, and all of the
buffer for a present that names none and for a swapchain's first, since the regions are relative
to the image presented before. Mesa's window surface waits for each
frame's rendering on the CPU and then commits; a ready fence the GPU driver sets on completion
would save the client that wakeup and is not implemented. The commit's answer is the frame
callback, so a swapchain presents first in first out at the compositor's pace, with three or
four images: one shown, one committed, one being drawn. FIFO is the only present mode; others
would need a commit to replace an outstanding one. With `VK_EXT_present_timing`, a present's time
is its commit's [target](#showing-a-frame-at-a-time), and when it reached the screen comes with the
answer to the commit after it.

The suite's window test checks `connect`, `attach`, commits through a second channel and
release on close with a stand-in for the GPU's buffers, on every machine.
[vkwindow](../apps/vulkan/vkwindow.cpp), which the suite also runs, presents 240 frames into a
window through Vulkan where the AMD or Intel GPU drives the display, and says there is no window
support anywhere else. It has run on the laptop.

### Showing a buffer as it is

When one window's buffer alone makes up an output, as a fullscreen window's does with nothing
over it, the compositor has that output show the buffer as it is rather than composing a copy of
it. That saves the GPU's pass over every pixel each frame, and its reading and writing a
screenful of memory, which a fullscreen video or game otherwise costs once more on top of the
client's own drawing. It applies to [buffers drawn on a GPU](#buffers-drawn-on-a-gpu) only,
since the display can read only the GPU's memory.

The Scene says which buffer, if any, makes up the screen alone (`Scene::sole`, tested on the
build machine): the topmost window's, drawn pixel for pixel over the whole output, or all of it
below its [camera](#beside-a-camera), without a frame, opaque, fully faded in and neither dimmed
nor emphasized, with nothing over it, the cursor included, and nothing animating. A fullscreen
video qualifies once its player hides the cursor; moving the pointer brings the cursor back and
composition with it. A buffer is offered to the display only if it is opaque and the size that
covers an output composing on the GPU; the compositor imports it then through a connection of
its own to the display's GPU, since only a resource reached that way may be presented
([drivers/gpu.md](../drivers/gpu.md)), and the output's backend presents it on that output.

A pass that finds such a buffer takes the Scene's damage and presents the buffer instead of a
swapchain image, through the same queue: the backend's thread presents it and waits until it is
on the screen. The pass's commits are answered as for a composed frame, except that while the
display shows one of the window's buffers as it is, the next pass's commits are answered only
once that pass is on the screen, since the display goes on reading the buffer they replace until
then. A commit of another of the window's buffers is shown even when it damaged nothing, since
the display goes on reading the buffer it replaces, which the commit's answer gives back. The buffer on the screen is
kept until a later present replaces it. Composing again redraws each swapchain image in full,
since none holds what the screen showed meanwhile.

The AMD driver shows only frame buffer memory in the display's layouts, linear at the pipe's
pitch or one of the GPU's tiled ones, compressed or not; see [The display
engine](../drivers/amdgpu/README.md#the-display-engine). The Intel driver shows only buffers
that fill the panel, linear or Tile4, compressed or not ([Presenting from the
GPU](../drivers/intelgpu/README.md#presenting-from-the-gpu)). Each says so
only when asked to show a buffer: a buffer it refuses is composed from then on, the screen is
composed again in full, and the log says so once per window. The log also says the first time
a window is shown as it is, as `Showing Chromium's fullscreen window on the display as it is.`;
each later change between showing and composing is a debug line. `Compositor.passes` marks the
passes that composed nothing as `scannedOut`.

If a client's GPU context ends while its buffer is on the screen, the AMD driver shows the firmware's
framebuffer and the Intel driver its own surface until the next pass. A buffer the display would show only where the window
does not cover the screen, as a video playing in a window, would need an overlay plane: a second
display pipe, which the driver does not program. An [embedded surface](#embedded-surfaces) is drawn
beneath its window, as such a plane would be beneath the window's.

### Embedded surfaces

A window can give part of itself to another program to draw into, as a file's preview gives the
helper decoding a film the rectangle its pictures show in, so the pictures go from the program that
decodes them to the compositor without passing through the program showing them, which pays nothing
for them and cannot be attacked through them. `Window.embed` makes a surface and answers a channel to
it, which the window's program passes to the other; `Window.placeEmbedded` puts it beneath a
rectangle of the window's buffer, in the buffer's pixels, from the window's next commit on, so it
moves in step with what the window draws around it and over it. A window may have
`window::kMaximumEmbedded` surfaces at once. One whose channel has closed stops counting once the
compositor takes it away, in the pass its closing starts or the first after that answers a commit
it left, whatever `configure` it left waiting. So a window can show films one after another, each
on a surface of its own, without running out, provided the program drawing each closes its channel
as the film ends (`useWindows` in the test suite embeds three times the limit in turn).

The channel serves the [Window protocol](compositor/window.capnp), of which a surface takes the
calls that give it buffers and show them: `configure`, `acquire`, `release`, `commit`, `attach` and
`setColor`. Anything else is refused, since a surface has no title, input, popups or place of its own;
input over it goes to the window. Its configuration is its rectangle's size in pixels at a scale of
120, zero while it is not placed. Its commits take a buffer of any size, at any generation, since the
compositor scales what it shows to fill the rectangle, and are answered as a window's are, through
the passes that draw the window, at most once a second while the window is hidden. It holds at most
four buffers it acquired, which the window's program pays for, and `window::kMaximumEmbeddedAttached`
it attached, whose GPU memory the program drawing into it pays for: as many as a decoder on the GPU
decodes pictures into, so each is attached once and committed whenever a picture is decoded into it.

The Scene draws a surface beneath the window's buffer, scaled to its rectangle, with linear
filtering on the GPU and the nearest pixel on the CPU, and clipped to the window's content
(`Scene::embed` in [scene.h](compositor/scene.h), tested on the build machine). So it shows only
where the window is [translucent](#translucent-windows) and leaves its pixels transparent, and
whatever the window draws there, as a film's controls, is drawn over it, blended where the window's
pixels are themselves translucent. An opaque window hides its surfaces. This is how a video underlay
works: the window's buffer as the plane above, with a hole where the video shows, rather than the
video drawn over the window, so a film can have controls over it, and a display engine with a plane
beneath its primary one could one day show the video there without composing it. An opaque surface
hides what is beneath the window as an opaque window does, so composing damage within it, as each
new picture is, starts at that window and draws nothing below it.

A window whose pixels are opaque but for the holes it leaves for its surfaces says so with each
commit (`opaqueAround`, the window library's `Window::setOpaqueAround`), as a [window
host](../library/ui/README.md#window-host) with an opaque face does. Its buffer is then blended only
within the rectangles where its surfaces are placed, and copied elsewhere as opaque pixels are,
whatever their alpha, so it hides what is below it everywhere but in a hole whose surface shows
nothing yet, and composing what changes around the film, or below the window, draws nothing below
it there. Without it, a translucent window with a surface is translucent all over, and what is below
it is drawn beneath it wherever it changes. The scene's host tests check both, and that damage around
and within the holes draws what drawing the whole screen does; the window test checks the protocol.

A surface's rectangle is in the window's buffer pixels, so it scales and moves with the window's
buffer, and fades, dims and slides between workspaces with it. A window with a surface shown beneath
it is never [shown as it is](#showing-a-buffer-as-it-is).

The surface goes with the window, and while the window's closing image fades, the surface's last
buffer fades with it. When its channel closes, as when the program drawing into it ends, it takes no
more calls, but its last buffer stays shown until the window commits again, so the window can draw
what is to be there in its place first rather than leave what is below it showing through the hole
meanwhile.

The suite's window test embeds a surface through the raw protocol in a translucent window that
draws nothing, places it, commits a buffer of another size at a stale generation, and checks it
fills its rectangle and only that, and that a pixel the window draws there covers it.

A surface takes the window's own pixel formats and [video samples](#buffers-of-video-samples),
which Previewer shows a film's pictures in.

### Buffers of video samples

A buffer can hold video samples as a decoder gives them, rather than pixels, for the compositor to
make colors of as it draws them, so a program showing a film converts nothing:
`acquire(width, height, nv12)`, or `p010` for samples of more than eight bits, with the `matrix`
the samples become red, green and blue by (BT.601, BT.709 or BT.2020's non-constant luminance) and
whether they use the `fullRange` rather than video's narrower one. It answers two pagesets: `pages`,
a plane of luma, `width` by `height` samples `stride` bytes a row, and `chroma`, half as wide and
high, rounded up, `chromaStride` bytes a row, each pair of samples the blue difference then the red.
NV12 has a byte a sample, and P010 two, little-endian, ten bits in the highest. Such a buffer is
committed, released and charged as a window's are, and is never shown as it is; the window
library's `Window::acquire` with `Samples` gives a `Frame` whose `planes()` are the two.

On the GPU, each plane is a [shared image](../library/drawing/README.md#shared-images) of one or two
channels, eight or sixteen bits each, and Graphite samples the two as one image, converting and
scaling as it draws ([gpu-backend.cpp](compositor/gpu-backend.cpp)), so a commit copies nothing.
On the CPU, and for a GPU that cannot sample the planes, the compositor makes them into pixels at
each commit ([samples.h](compositor/samples.h)), each its own luma with the chroma of the two by
two it lies in, and draws those, or mirrors them, as a buffer of pixels. Composing on the CPU, it
also converts them there from the window's [color description](color.md#hdr) where it has one, by a
table. The compositor's host test
checks that conversion; the previews suite commits films' pictures to a surface as samples and
checks the colors they fill it with on the CPU.

Samples a decoder on the GPU left in its own memory are [attached](#buffers-drawn-on-a-gpu) rather
than copied: `Window.attach` with `nv12` or `p010` and the same `matrix` and `fullRange`, its
`stride` and `offset` the luma plane's and its one plane after them the chroma's. Both planes are in
the layout `modifier` names: linear, as AMD's video engine decodes, or Tile4, as Intel's does,
compressed (`I915_FORMAT_MOD_4_TILED_LNL_CCS`) or not. A layout with metadata planes after its
pixels, as DCC has, is refused, since the one plane is the chroma's. The chroma may come through a
resource of its own, `chroma`, as Mesa's VA-API driver exports a surface's planes even where they
share memory. The compositor imports each plane as an image of its own ([imported
images](../library/drawing/README.md#imported-images)), each checked against the size of the memory
it lies in, and samples the two as it does an acquired buffer's. Like any attached buffer, these are
refused where the compositor composes on the CPU, where the client copies the samples into a buffer
it acquires instead. The window library's `Window::attachSamples` attaches them, `commit` with the
buffer's identifier shows one, and `released` says which the compositor has stopped reading. The
suite's window test attaches and commits such buffers on an embedded surface with a stand-in for the
GPU's memory.

## Layout and decorations

Clients receive content dimensions and do not set screen positions. Layout owns
placement, and windows are tiled: the screen is a binary tree of splits with a
stack of windows at each leaf, so stacks cover the screen exactly and never overlap.
A stack shows one of its windows; the others wait behind it as tabs in its caption.
Every window in a stack is configured with the stack's size, so showing another tab
is immediate. Stacks are how a workspace holds many windows without dividing the screen
into ever smaller tiles. Window management stays in the compositor process, since a
separate window manager would add a round trip to every frame of a drag; its rules are in
the host-tested classes in the table above rather than in `compositor.cpp`.

A new window goes back where one of its application's windows was, if it can (see
[Where windows go back to](#where-windows-go-back-to)). Otherwise it goes where the screen
has room, and is shown. The first window makes a stack that fills the screen. With one stack
on screen, the next goes beside it, in a stack taking the right half of the screen, or the
bottom half of a screen taller than wide. Where a stack beside it has collapsed (below), the
window goes there instead, and that stack takes back its share. With two or more stacks on
screen, a new window becomes the last tab of the focused window's stack, so it moves nothing
else. A window opened while no stack has focus, as when an overlay does, joins the largest
stack, the newest of equals. A screen without room for two stacks across it takes every
window as a tab, and so does a window opening without the focus (see
[Activation](#activation)). `Layout::arrive` decides, tested on the build machine.

Moving a window out of its stack (below) halves
the stack, putting the window in the half on the chosen side. When a shown tab
closes, the tab that took its place in the strip is shown, or the one before it if
it was last. A stack whose last window closes is replaced by its sibling, restoring
the arrangement that preceded the split, unless an application goes back to it: then
it collapses, keeping its place in the tree with no area while its neighbors have its
space, and takes back the share its dividers record when a window is placed in it
again. A collapsed stack's edges are not dividers, and it cannot be focused or dropped
on.

A tab waiting behind another is not drawn and receives no pointer input. Its commits
are answered at most about once a second: the first at once, and each later one by a
pass at least a second after the last, which a timer wakes for if nothing else
does. A window that draws a frame per answer, as an animation does, so slows to about
a frame a second while it is hidden, and its newest frame is there when it is shown.
It hears `hidden` as it is hidden and `shown` as it is shown ([Input](#input)). The suite's
`hideTabs` checks both rates and both events.

| Keys | Action |
|---|---|
| Super+Page Down, Super+Page Up | Show the next or previous tab of the focused stack |
| Super+Left, Right, Up or Down | Focus the stack across that side of the focused one, or past its output's edge, on the output beside |
| Super+Shift+Left, Right, Up or Down | Move the focused window one step that way, or past its output's edge, to the output beside |
| Super+Enter | Toggle the focused window in or out of fullscreen |
| Super+. | Float the focused window, or put a floating one back in the tree, as its frame's float button does |
| Super+Space, or the Copilot key | Open or close the launcher; see [Panel events](#panel-events) |
| Super+Shift+V | Open the launcher at the clipboard's history; see [Panel events](#panel-events) |
| Super+Ctrl+Space | Open or close the [emoji picker](../apps/shell/emoji.md); see [Panel events](#panel-events) |
| Super+M | Ask the focused window for its menu, as its caption icon does; see [Window menus](#window-menus) |
| Super+J | Label the focused window's controls for activation by typing; see [Panel events](#panel-events) |
| Super+; | Go to the window with the most urgent [status](status.md#the-status-key), and from there to the next |
| Super+Shift+O | Ask the focused window to open what is selected in it; see [plumbing](open.md#plumbing) |
| Super+, | Ask the focused window for its application's settings |
| Super+Q | Ask the focused window to close, as its frame's close button does; nothing while the panel has focus, as it does when no window is open |
| Super+Alt+1, 2 or 3 | Take a screenshot of the screen, of the focused window, or of a selection; see [Screenshots](#screenshots) |
| Super+L | Lock the session; see [The locked session](#the-locked-session) |
| Super, held alone | Show the guide to the keys while it is held; see [The guide to the keys](#the-guide-to-the-keys) |

The stack across a side is, of those along that edge, the one sharing most of it. A
window moved while it shares its stack moves out into a new stack on that side; one
alone in its stack moves into the stack across that side as its last tab, and its
own stack's area returns to the stack it was split from. Moving it again carries it
on.

At an output's edge, where the tree has no stack across, the keys reach the output beside on
that side, whose edge meets this one's over the most of it. Focusing goes to the stack along
that output's facing edge level with the middle of the focused window, or else to what its
workspace would focus, or to nothing on an empty workspace, and that output becomes current.
Moving takes the window, with its dialogs, to the workspace shown there: a tiled one into the
stack along the facing edge as its last tab, a floating one floating where it was, held inside.

Fullscreen presents one tiled or floating window over the entire display, or all of it below
[its camera](#beside-a-camera), without its caption, borders or tab strip. The panel, other
windows and independent overlays are hidden from drawing and pointer input. The app's owned
dialogs and popups remain available. The fullscreen button beside Close enters fullscreen for
its own window or tab, using the same command as Super+Enter. A dialog has none. Super+Enter
toggles once per press; holding the keys does not toggle again. Since fullscreen hides the
caption buttons, Super+Enter restores the normal placement. The panel, overlays and modal
dialogs cannot enter fullscreen on their own.

A program can ask for a window to open fullscreen with `Compositor.createWindow`'s
`presentation` (`window::Presentation::kFullscreen` in the window library). It opens in its
normal place, as any other, and enters fullscreen as if Super+Enter had been pressed on it,
so the same keys and actions take it out and put it back. The request gives way to what a
person did: when the window goes back to where one of its application's windows closed (see
[Where windows go back to](#where-windows-go-back-to)), it is fullscreen only if that one
was. Only a tiled window can ask; the panel or an overlay asking is refused.

An open window asks to enter or leave fullscreen with `Window.setFullscreen`
([`Window::setFullscreen`](../user-include/window/window.h)), which does what Super+Enter does
on it. Entering needs the window to be shown and focused, or to own the focused popup, so only
the window being used can take the screen; a window whose dialog has focus cannot enter. A modeless
dialog, which is never focused, can enter while its parent is focused or owns the focused popup;
its parent, with its own dialogs and popups, stays shown and focused beneath it, so the keys typed
at the parent, as a browser's arrows choosing what its preview shows, still reach it, and focusing
it does not end the dialog's fullscreen. Leaving needs neither, and a window in a hidden workspace
leaves without that workspace being shown. The reply says whether the window is fullscreen
afterwards. The panel, overlays and modal dialogs get `kNoCall`. Every window's configuration says whether it is fullscreen (`configure`'s `fullscreen`,
`Configuration::fullscreen`), and changes its generation when that changes, however it changed:
a person takes a window out and puts it back as they would any other, so a client follows its
configuration rather than what it asked for. The suite's `openPresented` checks entering, leaving
and the refusals, and a modeless dialog entering and leaving.

The workspace keeps the window's normal tile or floating rectangle, so toggling back
restores its placement. Moving or floating the window, selecting another tab,
focusing an unrelated window, closing the fullscreen window or sending it to another
workspace leaves fullscreen. Switching workspaces keeps each workspace's fullscreen
state until it is shown again. Which window is fullscreen is saved with
[the workspaces](#keeping-workspaces), and whether each application's windows were, as part of where
they go back to.
Presentation uses the physical display extent, including at fractional density;
clients receive the resulting content size through the ordinary configure event.

A window that says what it is doing has its [status](status.md)'s mark in its caption, or in its tab,
between the icon and the title.

Dragging a caption or tab moves its window once the pointer has gone 4 units from
the press ([seat.h](compositor/seat.h)). While the drag lasts, the part of the
screen the window would take is shown in the selection color, translucent, over the
windows: over a stack's caption, the whole stack, which the window would join as a
tab; within a quarter of the stack's width or height of an edge, the half on that
side, where it would make a new stack; anywhere else, the window floating there (see
below). Over the panel, it is the place the panel shows another workspace, which the window
would be sent to (see [Workspaces](#workspaces)). On release it goes there, shown and focused,
unless it went to another workspace. A drop over nothing, onto the
caption of the stack it is already a tab of, or onto an edge of a stack it has alone
leaves it where it was. `Layout::dropAt` decides, tested on the build machine. Over another
output, the stacks are those of the workspace shown there, and the window goes to that workspace
on release, with its dialogs. A floating window being moved goes there as the pointer crosses,
held within reach of that output's area (see [Floating windows](#floating-windows)), and a
dialog stays on its parent's output.

### Floating windows

A floating window is out of the tree, framed like any other, above every stack and
below the overlays ([floating.h](compositor/floating.h), tested on the build
machine). Floating windows overlap in the order they were last pressed or focused,
and the one in front is raised by either. None is larger than the area below the panel or
smaller than a tile can be dragged to. A window floats wholly inside that area when it starts
to, moved back and then shrunk if it must be, but a person can move one partly past any of its
edges but the top. It is kept within reach there: its caption stays below the panel and above
the bottom, and at least `Floating::kReach` (100 units) of its width stays on the screen, which
leaves some of the caption beside the buttons to drag it back by. The part past the edge is
drawn nowhere, even where another output is beside it, and the pointer finds the window only on
its own output.

A window floats when Super+. is pressed on it or its float button is clicked, over the
middle of the stack it leaves, or when its caption or tab is dropped in the middle of a
stack, with its caption centered under the pointer. It floats at the size its client asked for
with `Window.setSize`, or at half the width and height of the area below the panel. Super+. or
the float button on a floating window puts it back as a tab of the stack under its middle.
The float button is the leftmost caption button, and a dialog has none. Each tab's acts on its own
window, as Super+. does on the focused one, and it is latched while its window floats.

Whichever way a person floats a window or puts one back in the tree, by Super+., the float
button or by dropping it, is remembered for its application in the workspace holding the window:
the application's next window there opens floating, in the middle at half the size until its
client sizes it, or tiled. This holds whether or not the application has other windows open, and
overrides where it would otherwise go back to. Another workspace keeps its own choice, or none,
for the same application. Each workspace keeps at most 64, forgetting the oldest choice.

A program can ask for a window to open floating with `Compositor.createWindow`'s
`presentation` (`window::Presentation::kFloating` in the window library), for a window
that sits beside the application's own rather than among them: the Settings window and
every application's settings window ask to, as [`FormWindow`](../user-include/ui/settings/window.h)
does. It floats in the middle at half the size until its client
sizes it, whatever is remembered or chosen for its application, and is kept apart from
the application as a dialog is: closing it remembers nothing for the application, and
neither Super+., the float button nor dropping it records a choice for the application's windows. A person
can still put it in the tree. Only a tiled window can ask; the panel or an overlay
asking is refused.

`Window.setSize` asks for a content size while floating, which the compositor grants
no larger than the area and no smaller than a frame can be. A floating window takes it at
once, about its middle, held inside the area along each axis it was inside along and within
reach along one a person moved it partly past, so a client resizing itself neither pushes it
off the screen nor pulls it back on; a tiled one keeps the size, and floats at it later. A
display or panel change holds each floating window again the same way. A fullscreen
window returns its display content size and keeps its normal placement and preferred size.

Dragging a floating window's caption moves it, within reach as above, and dragging any edge or
corner resizes it: a dragged edge stops at the area's edge, at the frame's minimum size, and
where the window would be larger than the area, and an edge past the area's stays where it is. While it is moved, only a stack's caption is a target: dropped there, it
joins that stack as a tab, and dropped anywhere else it stays where it was moved to,
so moving one across the stacks does not tile it.

Pressing a tab shows its window and focuses it; tabs are selected on the press, as
they are elsewhere, while close buttons act on release. Each tab has its own close
button, which closes that tab's window whether or not it is shown.

Each split stores its divider as a fraction of what it divides, so an arrangement
survives a display of a different size. Dragging a frame edge or corner moves the
divider that forms that edge; an edge at the screen boundary is not a divider and
does not move. A divider stops where either side would fall below
`Frame::kMinimumWidth` or `kMinimumHeight`. Frame geometry is converted to output
pixels before insetting content, avoiding inconsistent rounding along shared edges, and
each of a tile's edges is converted on its own, so neighbors meet without a gap or an
overlap. Neighbors share the [splitter](../library/ui/style.md#windows-and-the-panel)
between them, each drawing its own part (see `Frame`), so a press on either part drags
the divider.

Frames are drawn as [the visual style](../library/ui/style.md#windows-and-the-panel)
describes, in the `system.appearance` colors: a flat border, gradient caption, and
close, fullscreen and float buttons, with the caption divided into tabs for a stack. There is no maximize
button, since a tiled window already has the room the screen can give it, and no
minimize, since a stack holds the windows not being looked at.
The icon is shared by all windows. Metrics live in the frame code rather than in
the protocol. The button glyphs, the icon and the pointer are paths drawn through
Skia rather than bitmaps scaled by a whole number, so a scale of 1.5 draws them at
that size instead of rounding up to 2.

Caption buttons are drawn like the toolkit's push buttons: a face fill with a rule at
rest, a one-unit raise while the pointer is on it and a sink while it is held down; all
three occupy the same ring, so a button neither moves nor changes size between them. `Seat::pointing` reports which window's chrome the pointer
is on and which of its buttons is raised or pressed. Chrome changes damage the caption;
the [GPU focus transition](#gpu-desktop-effects) also redraws it while its colors settle.

Pressing a frame edge or caption starts a grab that persists until release, including
outside the window, so a drag never reaches the client below. Caption buttons activate on release over the originally
pressed button. Content drags likewise retain their target during the grab. A grab
holds the pointed-at window and button where they were, so nothing else lights up
under a pointer dragged off a held button.

Close produces an input event. The client can finish work or decline; the compositor
does not force termination. Closing the channel removes the window and schedules
repainting even if no further commits arrive.

### Dialogs

`Window.dialog` opens a dialog of the window it is called on: a framed floating window
centered over its parent, or over the screen for the panel's, at 320 by 200 units until
its client sizes it with `Window.setSize`. Its channel can be passed to another process to draw, as
a program passes one to the Open service for a [file dialog](open.md#the-powerbox), which takes it
over ([below](#dialogs-drawn-by-another-program)); the dialog is still charged to the program that
made it. It takes focus as it opens. While it is
open, it is modal to its parent: a press of any button anywhere on the parent, frame
included, focuses the dialog instead and reaches neither the parent's client nor its
frame, and focusing the parent by keyboard focuses the dialog. A dialog of a dialog
takes them in turn, the newest over each. Motion and scrolling still reach the parent.
A dialog always floats: Super+. leaves it be, and dropping it on a stack's
caption only moves it. Nor can it be fullscreen, so its caption has only Close; a modeless one can
ask to be (below). An overlay has no dialogs. A dialog outlives a parent that closes first, and is
then drawn and focused as an ordinary floating window, though it still cannot be tiled.

A dialog opened `modeless` is neither modal nor ever focused, for a window that shows what its
parent chooses, as a file's preview follows the selection while the person types at the parent.
Each size its client asks for places it beside its parent rather than over it: right of it
where there is room, or else left of it, or else as far toward the side with more room as the area
below the panel allows, with its middle level with the parent's (`besideArea` in
[floating.h](compositor/floating.h), tested on the build machine), wherever the parent is by then.
Once a person moves or resizes it, it stays where they put it, and a size asked for later is taken
about its middle as for any floating window. It opens without taking focus,
and a press on it, its frame included, reaches it, or grabs the frame, without focusing it, but
raises it; focus passing on from a window that went never lands on
it, and focusing it focuses its parent instead. Its parent is pressed and typed at as though it were
not there, and is not shaded. It stays above its parent in the floating layer, raised whenever the
parent is, and its caption is active while its parent's is. Since it never has the keyboard, its
client takes any keys it answers, such as Escape to close it, through its parent. A window can have
a modal and a modeless dialog at once, the modal one taking the parent's presses as usual. A
modeless dialog's client can ask for it to be fullscreen
([Layout and decorations](#layout-and-decorations)) while its parent has the focus, as a preview
shows its file over the whole display; its parent keeps the keyboard, beneath it. The suite's
`useDialogs` checks the sizes, the focus and the refusals, and that a modeless dialog leaves the
focus where it was; the seat's handling of one is tested on the build machine.

#### Dialogs drawn by another program

A program that draws a dialog another program made, as the Open service draws a file dialog, takes
it over with `Compositor.adopt`, passing the channel `Window.dialog` gave, and draws it through the
channel the answer gives. A program with no window to make a dialog of hands over a floating window
instead (`window::Window::makeWindow`), and what follows is as true of it. The compositor finds the
dialog by that channel's far end, its own end of the dialog's channel, so only a holder of that
channel can take a dialog over, and only for itself. Every other channel to the dialog closes as it
is taken over: the one handed over, any `Window.connect` made through it, and the dialogs, popups
and menus opened through them, so the program that made it can no longer draw it, read what is typed
there or lay anything over it. A dialog is taken over once, and only through its own channel; a
connection, a popup or a window the desktop's programs alone make is `kInvalid`, and a second taking
over `kBusy`.

It stays the program's dialog in every other way: modal to its window, charged to it, named and
shown with its icon, listed as its dialog for [automation](../library/automation/README.md). But
the program drawing it is the one its [clipboard](#clipboard) use, its [drags and the drops on
it](#drag-and-drop) are, as are those of the dialogs, popups and menus opened through it once it
is taken over: a file dialog's copies are the Open service's, and files dropped on it are given to
the Open service, which sees them already, rather than to the program. `useDialogs` takes a dialog
and a window over and checks the channels closed and the refusals.

### Workspaces

A workspace is a named task context with its own tree of stacks, its own floating windows and
its own focus ([workspaces.h](compositor/workspaces.h), tested on the build machine). Each is on
one output, and each output shows one of its own; the panel and overlays belong to none and are
always shown. The compositor starts with one, named "Workspace 1", on the first output, until it
has read the ones it kept, and an output lit later shows a new one.

One output is current, the one a person is working on: the output of whatever focus moved to last,
or of the workspace shown last. A new window opens in the workspace it shows, but for one [used off
screen](#windows-used-off-screen), and a dialog in its parent's, so a window in a hidden workspace
can open one there without being seen. HUD surfaces such as the launcher open on it too. Workspaces
are kept under `/User` across restarts, all on the primary output; see [Keeping
workspaces](#keeping-workspaces). The panel's dialogs, such as the power prompt, move to each
workspace shown on the panel's output, since they are modal to the panel. A window in a hidden
workspace is treated like a tab waiting behind another: it is not drawn, the pointer cannot reach
it, and its commits are answered at most about once a second. Each workspace uses its output's
layout bounds, below the panel on the primary, and a fullscreen window covers its own output and
hides only the rest of it; [GPU workspace transitions](#workspace-transitions) animate its
presentation.

An output whose display has been away for two seconds gives its workspaces to the primary output,
hidden and in their places, except that one holding no windows and still named as a new one is
deleted. The one it showed is shown on the primary if it held the focused window. Until then its
windows are hidden, and a display back within the two seconds, as some monitors come back from
standby, changes nothing. The built-in display with its lid closed while another is in use goes at
once, the panel with it (see [Display blanking](#display-blanking)).

Each display is known by an identity from its EDID: its manufacturer, product and serial number,
with the connector's name added where the EDID gives no serial number, so two displays of one
model are told apart by where they are plugged in. The displays connected make a set, and the
compositor keeps a record for each set it has seen, the 16 connected most recently: which
workspaces each display held, in order, and which it showed, following every change while the set
is connected. When a set connects again, whether a display arrived or one left, each display
named gets back the workspaces it held that are still there; a display arriving shows what it
showed, and the others keep what they show while it is still theirs. A display not in any record
with the others shows a new workspace, and the rest stay where they are. `Workspaces` keeps the
records, tested on the build machine; the suite's `useOutputs`, run with `tools/run.py --outputs
2`, takes the second output's display away and plugs it back in through the host fixture and
checks its workspace goes to the primary output and comes back, shown.

Showing a workspace shows it on its own output, leaving the others alone, and focuses the window
focused there when it was left, or else its top floating window, or else its newest stack's
window. One already shown on another output is focused there, and the pointer stays where it is.
One with nothing to focus takes focus from a window on another output, so typing follows the
person to that output, and a launcher opened there gives focus back to nothing when it closes.
Leaving a workspace ends any relative pointer capture, and a drag in progress unless the dragged
window is carried along (below).

| Keys | Action |
|---|---|
| Super+1 to Super+9 | Show that workspace on its output, counting from the first whatever output each is on |
| Super+Shift+1 to Super+Shift+9 | Send the focused window to that workspace |
| Ctrl+Left or Right | Show the current output's workspace before or after the one it shows |
| Super+Ctrl+Shift+Left or Right | Take the focused window to that workspace, and show it |
| Super+Ctrl+D | Make a workspace after the last, on the current output, and show it |
| Super+Ctrl+Delete | Delete the workspace shown on the current output |
| Super+Alt+Left, Right, Up or Down | Move the workspace the current output shows to the output beside on that side |

Ctrl+Left and Ctrl+Right are the only shortcuts without Super, so no window sees them, a program in
the Terminal included, unless the focused window has captured the [pointer](#relative-pointer-capture)
or the [keyboard](#keyboard-capture), as a game steered with them has. With Shift or Alt as well they
are the window's.

The number after the last workspace's makes a new one, so Super+Shift with it sends a window
to a fresh workspace; numbers past that do nothing. Previous and next stop at the current
output's first and last. A workspace moved to another output keeps its number and its windows,
laid out again for that output, and is shown there, which becomes current; its own output shows
the workspace before it there, or after it, or, with no other, the one the other output showed,
which the two exchange. A press on an output's desktop where no window is makes it current, as
showing a workspace there does. `Compositor.moveWorkspace` moves any workspace to an output in use
by the same rule, which the shell asks for when a workspace's button is dropped on another output's
bar; one not shown goes on waiting, hidden, on the other output.
Touchpads also switch with a [three-finger horizontal swipe](#input-devices): left shows the
next workspace and right shows the previous one, stopping at the ends like the shortcuts.

A window sent elsewhere goes with its dialogs, or with the window it is a dialog of. A tiled
one goes where a new window there would with nothing remembered: beside the only stack shown,
or as the last tab of the stack focused there, or of its largest stack. A floating one floats
where it was. It becomes the window that workspace focuses when shown.
Where it left, focus goes to the tab its stack now shows, or as if the workspace had just been
shown. The panel's dialogs are not sent.

Dragging a window's caption or tab onto the panel sends it too, where the panel shows a
workspace. The panel says where with `Window.setWorkspaceTargets`: a rectangle of its own for
each workspace, by identifier. While the pointer is over one naming a workspace other than the
window's, the target is shown in the selection color as any drop is, and released there, the
window is sent as Super+Shift with that workspace's number sends it; the workspace shown stays
shown. A target naming the window's own workspace or one that has gone is passed over, and so is
the whole panel while a fullscreen window hides it. The shell's workspace buttons are its targets
([apps/shell/README.md](../apps/shell/README.md#workspaces)). `Workspaces::targetAt` decides,
tested on the build machine; the suite's `useCurrentWindow` checks that only the panel may say
where its targets are.

Held over one target for 0.6 seconds instead, the window is carried to that workspace, which is
shown, as Super+Ctrl+Shift with an arrow carries it, and the drag goes on there, so it can be
dropped anywhere in that workspace's arrangement. A window fullscreen there leaves fullscreen, as
focusing another window makes it. Moving off the target or onto another starts the time again,
and from the workspace shown, its own target is passed over while the others still carry the
window on. Released over no target, the window stays where it was carried, which is where a
window sent there goes. `Spring` times the hold,
tested on the build machine.

On 2026-10-28, under QEMU on aarch64 and composing on the CPU, a Terminal dropped on the shell's
second workspace button was sent there, and one held over it was carried there and dropped to split
beside the window already in it.

Deleting a workspace gives its windows to the one before it on its output, or after it for the
first there: the tiled ones as tabs of the stack focused there, and the floating ones floating where
they were. It shows that one if the deleted one was shown, and the window focused stays shown. The last workspace on an output cannot be deleted.

New workspaces are named "Workspace" and the lowest number no other's name has, and can be
renamed. Names are 1 to 64 bytes, need not be unique, and there are at most 32 workspaces.
Programs list, follow, show, make, rename and delete them with the `Compositor` calls in
[window.capnp](compositor/window.capnp), naming each by an identifier that, unlike its
position, stays the same for its life. The list also says how many windows each workspace holds,
not counting dialogs, and following it hears when that changes. The shell's workspace buttons are
one such program ([apps/shell/README.md](../apps/shell/README.md#workspaces)). The suite's
`useWorkspaces` checks the calls, their refusals, the counts and focus following the workspace
shown.

### The current window

The current window is the one the panel names: the window with keyboard focus, or the window a
focused dialog belongs to. When the panel, one of its dialogs or an overlay takes focus, as a
press on the panel or a window's own menu does, the window that had it stays current for as long
as it is shown, and otherwise the window that showing the workspace would focus is current. A
workspace with no windows has none.

`Compositor.current` reports it, with its title and its program as the Loader names it (see
[Where windows go back to](#where-windows-go-back-to)), and following it hears another window
becoming current or its title changing. `Compositor.currentMenu` asks it for its menu as Super+M
does; see [Window menus](#window-menus). Both need `windows:desktop`, since a title can say what a
person is doing in another program. The suite's `useCurrentWindow` checks what is reported, a new
title, the menu's placement and a closed window ceasing to be current.

### Where windows go back to

Each window is for an application: the name the Loader gives the program that opened the
compositor connection the window was made on, which is its name in `/Desktop/Apps`,
`/Desktop/Tools` or `/Desktop/Services`, or the absolute path it was launched from anywhere else. The Loader passes
it with each connection (`Provider.connect` in
[service_registry.capnp](loader/service_registry.capnp)), so a program cannot claim another's
name or a name of its own choosing. A tiled window opened for a launch entry its program keeps for
itself ([kept entries](open.md#kept-entries)), as a browser opens a web application's window for
that application's entry, is for the entry instead: the program's name, `//` and the entry's id
(`applications::entryIdentity` in [catalog.h](../user-include/applications/catalog.h)), which no
program's name or path holds. So its frame shows the entry's icon, the panel names it, Quick Launch
pins it, and it goes back where that entry's windows were rather than its program's. The compositor
takes the entry only if its catalog lists it for that program, so a program can be only its own
entries, and what the window may do is still its program's. A window opened for an entry its program
does not keep is the program's, with its icon and name, but goes back only where the program's
others of that entry were: [Linux's windows](vms/bridge.md#identity) without an entry are of unlike
programs, which have only the Linux component in common. Dialogs float over their parents and are
not remembered, nor are windows that asked to float (see [Floating windows](#floating-windows)), the
panel or overlays.

Application names and paths use the filesystem's [case-insensitive matching](../user-include/filesystem/name.h)
for placement memory, float choices and other windows already open. Non-ASCII bytes compare
unchanged. Spelling is preserved in the saved file; case variants share one entry. When loading
a file with case variants, the last entry supplies the places or float choice, and the next
save writes a single entry for that application.

When a window closes, its workspace remembers a place for it, for its application: the stack
it was a tab of, which is kept and collapses if it is left empty, or the area it floated at,
and whether it was fullscreen. An application has a place for each of up to four of its
windows, the one closed last first, and two windows that were tabs of one stack have two places
in it. A window opened in the workspace shown goes back to the first of its application's places
there that none of the application's open windows went back to: into that stack, which takes
back its space if it had collapsed, or floating at that area, where the first size its client
asks for with `Window.setSize` is kept for later rather than applied. When that window closes,
its place moves to wherever the window is then and becomes the first. A window that went back
to no place adds one, and the oldest of five is forgotten. A stack no place names is replaced by
its sibling when it empties. So windows left side by side open side by side again, and windows
left as tabs of one stack open as tabs. A window with no place free, or whose stack has gone,
goes where any new window goes (see [Layout and decorations](#layout-and-decorations)). A
person's choice to float or tile the application's windows in that workspace (see
[Floating windows](#floating-windows)) overrides both.

Whether the window opens fullscreen follows the same memory, ahead of its client's
[request](#layout-and-decorations): when the window goes back to a place, it is fullscreen if
the window that left the place was and not otherwise, even when its stack has gone or a float
choice places it elsewhere. Otherwise it is fullscreen only if its client asked.

Nothing is learned and nothing prompts: a workspace is always its current arrangement. It
remembers at most 64 applications, forgetting the one remembered longest ago and
the stacks only it kept. Reset Arrangement in the shell's workspace menu, which is
`Compositor.resetWorkspace`, forgets them all, with the workspace's float choices and its
collapsed stacks, leaving its windows where they are. Collapsed stacks are not shown, so a drag cannot target one, and are
not forgotten after a time. `Workspaces::open` and `forget` decide all of this, tested on the
build machine.

### Keeping workspaces

`WorkspaceFile` ([workspace-file.h](compositor/workspace-file.h)) keeps every workspace's
identifier, name and tree of stacks, with their dividers, where each application goes back to in
it and whether fullscreen, its float choices, and the windows in it that are to
[come back](restore.md), with which is shown and the records of the sets
of displays, in `/User/State/Compositor/Workspaces.json`. It is JSON rewritten whole
under a temporary name and renamed over the old one, a second after the arrangement last
changed, and only when it would differ. Each window still open counts as closed where it is,
the one last focused in its workspace closing last. The file is state the compositor keeps rather
than a preference a schema describes, so it is not in the settings store; one small document
read once and rewritten whole needs nothing more than this.

The compositor reads the file once `/User` appears, which can be after it starts, and writes nothing
before then, so a saved arrangement is never replaced by the empty one it starts with. Restored
workspaces keep their identifiers and start on the primary output, and the record of the displays
connected then puts back what it names, as each later display arriving does. The windows that were
in them are [asleep](restore.md) where they were, and the stacks with none are collapsed, where each
window opens as its application goes back to it. A workspace [lent to a
program](#windows-used-off-screen) is not kept: the file holds what that program ending would leave.
Windows already open when the file is read are placed again in the workspace shown, and the one
fullscreen there asks to be again. A file that cannot be read, is not JSON, or does not describe
workspaces is logged and replaced at the next save.

`Compositor.closeAll`, which is how a stop begins, saves at once and then stops saving until
another window opens, so the file holds what was on screen rather than the empty screen the
closing programs leave, and does not wait on a delay the stop might not allow. It asks the windows to
close once the file is written. The host tests
check saving and restoring through JSON; the suite's `keepWorkspaces` checks that the file is
written under `/User` with a place for the suite named as the Loader names it, and
`openPresented` that a request for fullscreen is granted with nothing remembered and gives way
to a remembered place, and that a window that asked to float takes the size it asks for at
once and leaves its application's place as it was.

## The desktop

Where no window covers, the screen shows the desktop: the chosen scheme's `desktop` color in
`system.appearance`, and over it the picture `wallpaper.image` names, placed as `wallpaper.placement` says. The
[schema](../library/ui/appearance.json) describes the placements; center and tile draw a picture
pixel per logical unit, so the picture follows display scaling as everything else does. By
default the picture is the boot splash's scene, filling the screen, so the first frame continues
the splash; see [the default wallpaper](../artwork/README.md#the-default-wallpaper).

The Compositor reads the file when the setting names another path, or again after a read that
failed, and keeps its bytes. It decodes them with Skia's PNG, JPEG, GIF, WebP, AVIF and BMP decoders
([the port](../ports/skia/README.md)), the first frame of an animated one, into sRGB from the profile
the file carries, if it carries one ([color](color.md#composition)), turns the picture
upright by its EXIF orientation, and
composes it over the color into one opaque image the output's size
([wallpaper.h](compositor/wallpaper.h)). That happens again only when the output's size or scale,
the placement or the color changes. The Scene copies the image pixel for pixel wherever it would
have filled with the color, so a pass costs about what the fill did, rather than the much slower
scaled draw described at `Scene::show`. A JPEG is decoded reduced, in libjpeg-turbo's eighths, as
far as its placement allows without enlarging it again; other formats decode whole. The picture
slides with its workspace during a [workspace transition](#workspace-transitions).

All of that is done [beside composition](#work-beside-composition), and the screen shows the picture
it had, over the color past that picture's edges where the output has grown, until the new one is
ready. Of several changes made while one is being composed, only the last is composed after it. The
first picture is composed before the first frame, which it holds up, so that frame continues the
splash.

A path that cannot be read, a file larger than 64 MB, one that will not decode, or one that would
decode to more than 2^25 pixels logs an error and shows the color. The host tests check placement
and drawing; the suite's `useWallpaper` checks reading and the PNG and JPEG decoders, and its
`ImageFixture` Skia's WebP and AVIF ones.

A file changed in place under the same path shows only once the setting next changes or the
Compositor restarts.

## Input

Keyboard focus is click-to-focus: a press of any button anywhere on a window, chrome included,
makes it the window being typed at, and it keeps that until another window is pressed,
it goes away, or its workspace is hidden. A tab takes focus when it is shown, and a program a
person has just opened may bring one of its windows forward ([Activation](#activation)).

A new window takes focus as it is created only when its program is one a person is using, so a
program cannot open one to take the keyboard, and with it the [clipboard](#clipboard), from
whatever the person is using:

- a window of the desktop's, whose program holds `windows:desktop`, as the Shell's and the suite's
  are, the trusted window, and a popup or HUD surface, whose owner has the focus;
- a window of the program drawing the focused window, as its dialogs and further windows are;
- a window of a program that the program drawing the focused window launched, directly or through
  others, as a command run in the Terminal is: the Loader names each program's launchers to the
  compositor (`Provider.connect`'s `launchers`);
- the first window of a program allowed to come forward ([Activation](#activation)), as one the
  launcher, Files or `open` started is.

A panel takes focus only when nothing has it, so a bar opened for a display plugged in later leaves
typing where it was. Any other window opens without focus, where it covers nothing being used: in a
stack, as a tab behind the one the stack showed, tinted to ask for attention until it is shown;
floating, beneath the focused window when that floats too; never fullscreen. Its program being
allowed to come forward within ten seconds brings it forward then. `Activations` in
[activation.h](compositor/activation.h) decides, tested on the build machine as `window
activation`; the suite's `useDeclaredUse` checks that a window opened while a program that did not
launch it has the focus cannot read the clipboard.

When the focused window closes, focus goes to the tab its stack shows next,
or to the newest remaining window on the current output if the stack went with it, or to none
when that output shows none (`Seat::place`, tested on the build machine). Rearranging the layout
does not change it. Pointer focus follows hit testing and grabs.
The Windows keys (Super) belong to the compositor: they, and every key pressed while
one is held, are kept from windows along with those keys' repeats and releases, as are
[Ctrl+Left and Ctrl+Right](#workspaces)
([shortcuts.h](compositor/shortcuts.h), tested on the build machine). A key already
held when Super goes down was seen by its window and is released to it. A window
with [keyboard capture](#keyboard-capture) receives them instead.
Super+C/X/V/A send `copy`, `cut`, `paste` and `selectAll` requests to the focused window on the
same input queue, Super+, sends `settings`, which asks for the application's settings window, and
Super+Shift+O sends `plumb`, which asks it to open what is selected.
Presses and repeats of Super+C/X/V issue requests; the others answer only their press,
and no release issues one. These bindings match only with the modifiers named.

A window hears what a person does with its [status](status.md#the-calls) on the same queue:
`statusChosen`, `statusSeen` and `statusAction`.

Any other key that types, pressed with Super alone or with Shift, goes to the focused window as a
`chord` event when the compositor has no shortcut for it, with the key, the
[text](#keyboard-text) it types, whether Shift was held and whether it is a repeat. No release
follows. These are the application's: a text control undoes on Super+Z and the Editor, the Terminal
and Chromium find on Super+F ([commands](../library/ui/commands.md#keys)). Super+W closes a tab or
document, and a window whose application has neither closes on it as on Super+Q, which the
[window host](../library/ui/README.md#window-host) does for its windows; a program that reads its
input itself does it or leaves Super+W alone. A popup with the focus gets chords as it does requests,
and the panel gets none.

Requests and chords follow the current keyboard focus,
including popup focus, and queue overflow discards them like key events. Clients
implement the requested operation; the compositor does not edit application state.

A window hears `hidden` when it goes off screen, as a tab another of its stack's tabs replaces,
in a hidden workspace, or behind a window that took the screen in fullscreen, and `shown` when it
comes back. It starts shown and hears only changes. A popup hears neither, since its owner hiding
withdraws it. A client may stop drawing while hidden: nothing it draws is seen, and its commits
are answered slowly ([Layout and decorations](#layout-and-decorations)).

`Window.input` waits for events. When its 256-event queue fills, the service clears
the backlog and queues `reset`, the current `focused` or `unfocused` state,
`captureChanged` and `keyboardCaptureChanged` with the current capture states, `shown` or
`hidden`, and the new event.
Clients must clear held keys, buttons and transient interaction on
`reset`. A close request the client has not read is replayed after recovery so overflow cannot
erase it. While one is unread another adds nothing, and a client that keeps its window, as one that
asks a person first may, is asked again the next time. This does not recover loss in upstream
device queues. Pointer coordinates are whole logical units, so sub-unit precision
is lost at higher scales.

The cursor is drawn by the display engine on each output that composes on the GPU and whose
display takes a cursor (`Output.setCursor`, `Output.moveCursor`), and hidden there while the
pointer is on another output. The pointer moving then costs a
few register writes and no GPU pass, so the GPU stays in its low-power state, and the cursor moves
without waiting for a pass. A fullscreen window's buffer can be shown as it is with the cursor over
it. Everywhere else, including the CPU path, QEMU and UTM, and with `cursor=software` on the boot
command line, the Compositor draws one software cursor after the scene, positioned by its hotspot.

`CursorPlane` ([cursor-plane.h](compositor/cursor-plane.h)) decides what each output's display
is told, and the Screen makes each output's calls one at a time, so a burst of pointer reports
sends the newest position. The Scene renders the current cursor, shadow included, into a picture at the output's
scale and gives it to the display, and draws it itself until the display has answered. The
display is given a new picture whenever the cursor changes and whenever the output's scale, mode or
composition space does, such as a scale chosen in Settings taking over from the display's own once
the user volume opens. A picture
that would not fit in a message, at most `window::kMaximumCursorBytes`, is drawn by the Scene
until the next picture is tried. A failed call hands that output's cursor to its Scene for good,
as does its falling back to the CPU. Frame buttons
come from the Window [icon set](../icons/README.md). The caption icon, and each tab's in a stack,
is the program's own from its launcher entries, which the Compositor follows through the
[application catalog](../user-include/applications/catalog.h) by the name the Loader gave the window
(see [launcher.md](../apps/shell/launcher.md#icons)); a program with none shows the Window set's
generic icon. A press on the icon, or beside it in the caption's padding, asks the window for its
[menu](#window-menus) and does not move the window. The pointer protocol
supports relative and absolute motion; the default QEMU configuration supplies a
tablet. Key repeats are forwarded from the device.

### Activation

`Window.activate` brings a window forward as a person choosing it would: the workspace it is on is
shown, it becomes the tab its stack shows, it is raised if it floats, another window's fullscreen
there ends, and it takes focus. `Compositor.showWindow` does the same for a program a person is
[using windows through](#windows-used-off-screen). A program may do it only just after a person has
opened it: the Open service calls `Compositor.allowActivation`, which needs `windows:activate`, with
the program's session as it starts a program or gives a running [single
instance](open.md#single-instances) an opening, naming the program that asked it, and the program
may then activate one window, or open one that takes the focus, once, within ten seconds
([activation.h](compositor/activation.h), tested on the build machine as `window activation`). A
window of the program that opened without focus in the ten seconds before comes forward at once
instead, as when a program opens its window before the Open service has asked. The Shell calls it
too, for an application whose [item on the bar](#items-on-the-bar) a person chose an action of, and
VmManager for Linux's windows. The program that asked must be one a person is using, one that has
focus or had it in the last ten seconds, as the launcher has as it closes, or one it launched, or
one allowed to come forward itself, which passes that on; so a program cannot pull the screen to
itself by asking the Open service to open itself; otherwise `allowActivation` allows nothing and
fails with `kNotReady`. The program with the focus can ask for a tab (`Open.files`'s `tab`), as Files
does for Open in New Tab: the window opens as the last tab of the stack the focused window is in,
whatever [place](#where-windows-go-back-to) its application has. Without an allowance `Window.activate` fails with `kAccessDenied`; the
panel, overlays and dialogs get `kNoCall`. The application decides which window an opening brings
forward, or opens a new one instead, which takes focus as any new window does:
[Settings](../apps/settings/README.md) shows the domain an opening names and brings its window
forward.

The suite's `useActivation` starts a child of itself whose window is a tab hidden behind the suite's
own and shows a new workspace: the child's activation is refused until the suite allows its session,
then shows the first workspace with the child's tab focused, and is refused again.

### Keyboard text

Each `key` event carries `text`: the UTF-8 the key types, from the compositor's keymap
([window/keymap.h](../user-include/window/keymap.h)), which the seat keeps and which sees every key,
including those the compositor keeps from windows. The layout is US. Shift and Caps Lock are
followed by the keymap, so Caps Lock is one state for the seat rather than one per window, and
it reverses Shift for letters only. Every keyboard's Caps Lock light shows it: the compositor calls
`Keyboard.setLights` on each keyboard when it turns over and on each keyboard it opens while it is
on ([Keyboard lights](../drivers/README.md#keyboard-lights)). The keypad types digits and operators, as with Num Lock on. A
release, a modifier, and a key whose meaning is not text (Enter, Tab, Backspace, Escape, the
arrows, the function keys) carry none. Control and Alt do not change the text, so a client sees
which letter Control+C is and decides what Control means: text fields ignore text typed with
Control or Alt, and the [Terminal](terminal.md) turns it into a control byte. Other layouts,
dead keys and input methods are not implemented; see [text](../library/text.md).

### Inserted text

A `text` event carries text to insert where typing goes, though no key types it: what a person chose
for the window from the desktop's own surfaces. A client treats it as typed text,
whatever modifiers are held. It can be several characters, or one of several code points, such as a
flag, and arrives whole, in order with other input. The toolkit gives it to the focused control
([text editing](../library/ui/README.md#text-editing)) and the Terminal to its program
([inserted text](terminal.md#inserted-text)), and Linux's programs in a virtual machine have it
[from their window bridge](vms/bridge.md#input). A program with no use for it ignores it.

`Compositor.insertText` sends one to the window that was [current](#the-current-window) when it was
asked. A window whose keyboard a [surface beside its caret](#hud-surfaces) has borrowed hears it at
once. Any other hears it once it has the focus again and within a second, so the surface that asks
can close first; if the focus goes to another window, the text goes nowhere. The clipboard is not
involved. It is the one way to type into another program's window, so it is held to what choosing
text needs:

- It needs `windows:insert`, which only the Shell declares, for its
  [emoji picker](../apps/shell/emoji.md); no bundle may, and full access does not cover it.
- The text is at most `window::kMaximumInsertion` bytes of UTF-8 without control characters or line
  breaks (`window::insertable`, [insertion.h](../user-include/window/insertion.h)), so it cannot
  press Enter in a terminal. It can type any other character, a letter an application acts on among
  them.
- It is refused while the session is [locked](#the-locked-session) or a
  [trusted window](#the-trusted-path) is open.

The suite's `useInsertedText` checks what is delivered and what is refused, `useLockedSession` the
refusal while locked, and `useDeclaredUse` the scope.

### The caret

`Window.setCaret` says where the caret is that typing goes to, in logical units of the window's
content, whether or not the window has the focus: a rectangle, or an empty one for none. The
compositor keeps the last one and tells no other program. It is what the
[emoji picker](../apps/shell/emoji.md) opens beside. A client calls it when the caret moves:

- The toolkit's window host, after each frame, with the focused control's caret as far as it is in
  view (`Tree::caret`): a text field's, a spin box's, an [editor](../library/ui/editor.md)'s or its
  prompt's.
- The [Terminal](terminal.md#inserted-text), with the cursor's cell once output pauses.
- [Linux's window bridge](vms/bridge.md#input), for the Wayland programs that say where theirs is.

### Clipboard

`Window.writeClipboard`, `Window.readClipboard` and `Window.clipboardFormats` share data across
windows in one compositor session. A window may use them while the window with keyboard focus
is drawn by the same program, as the Loader names it
([Provider.connect](loader/service_registry.capnp)), so a program copies and pastes from its own
dialogs, popups and menus, and one in the background can neither read what another copied nor
replace it; any of them is `kAccessDenied` otherwise. Opening a window does not get around this,
since a new window takes focus only for a program a person is using ([Input](#input)). A dialog is
drawn by the program that made it until another takes it over ([dialogs drawn by another
program](#dialogs-drawn-by-another-program)), so while a file dialog has the focus only the Open
service reads the clipboard, not the program it is a dialog of. The compositor owns the stored
value; closing the writer leaves it available, while restarting the compositor clears it.
[clipboard.md](clipboard.md) says what threats this and the [history](#clipboard-history) answer,
and how other systems answer them.

What the clipboard holds is a list of formats, each a MIME type naming bytes, so one copy can be
offered in more than one form, as copied files can be offered both in a file manager's format and
as plain text of their paths, which a text field pastes. A write replaces every format, and a write of
none clears the clipboard. A read names one format and gets its bytes, or nothing when the
clipboard does not hold it. `clipboardFormats` lists the formats it holds, in the order the write
gave them, so a reader that takes several, such as a browser, asks for the ones there are.
`text/plain` (`window::kClipboardText`) is UTF-8 text, which is what text fields copy and paste;
other formats hold any bytes. Bytes are preserved without line-ending
normalization, including embedded NULs. The formats in use are `text/plain`,
[a file manager's files](../library/ui/files.md#cut-copy-paste-and-delete), and those ported
programs write beside text, such as Chromium's `text/html`.

A copy holds at most [`window::kMaximumClipboardBytes`](../user-include/window/clipboard.h)
(64 MB) in at most `kMaximumClipboardFormats` (16) formats, each named by a MIME type without
parameters, lower case (`window::validClipboardFormat`). Its bytes travel in the call's message
while they come to at most `kInlineClipboardBytes` (32 KB) together, which is what fits beside
RPC framing in a channel message, and otherwise in one anonymous pageset the writer sends with the
call, each format at an offset in it. The compositor takes such a pageset only when it cannot
fault or stall copying from it: anonymous, not revocable, holding the range, and given with
`kRead` and `kAlloc`, so it can claim every page of the range first, as
[object.h](../common-include/base/system/object.h) asks of a server mapping a client's memory. It
copies the bytes into memory of its own before it checks any of them, so what the writer changes in
its pageset afterwards changes nothing. A copy past the inline bound is held in an anonymous
pageset of the compositor's, charged to the writer while it runs ([Pageset
charges](../kernel/memory/memory.md#pageset-charges)), which the kernel may compress while
nothing reads it ([Clip](compositor/clip.h)). A read answers in its message up to the same bound,
and otherwise with a new pageset holding that format's bytes alone, charged to the reader, so a
reader holds none of the compositor's memory. Bytes past the inline bound are copied, checked and
compared [beside composition](#work-beside-composition). Writes, reads and lists take turns in the
order they arrive (`ClipboardHost::clipboardTurn`), so a program that reads what it has just written
gets it, though another window's write waits for the copy before it. The turn is given up while the
Open service is asked about a write's files.

Writes past those bounds, with a format named twice or not a MIME type, with bytes in the message
past the inline bound or beside a pageset, or with a pageset the compositor will not take, return
`kInvalid` and leave the stored value unchanged; plain text that is not UTF-8 returns
`kIllegalSequence`, and a copy the compositor cannot hold `kNoMemory`. A service without shared
clipboard storage returns `kNoCall`. There are no lazy ownership callbacks: what is copied is held
whole, and outlives the writer. A drag carries data the same way; see [Drag and drop](#drag-and-drop).

`clipboardFormats` gives each format's size and the clipboard's generation, a number that changes
with each write, clear and expiry. As it changes, the focused window hears `clipboardChanged` on
its input queue, and a program's window that takes the focus after a change the program was not
told of hears it then, so a program learns of a change without reading what was copied; a program
without focus hears nothing. A write says what becomes of the copy (`keep`,
`window::ClipboardKeep`): it joins the clipboard's history, amends the newest entry, joins none, or
is a secret, such as a password, which is cleared too when the session locks. A write may also
expire: the compositor clears the clipboard that many microseconds later if it still holds that
write, so a password manager's copy goes without the program having the focus to clear it. What
`keep` decides is the [history](#clipboard-history)'s.

The client helpers [`Window::writeClipboard`, `Window::readClipboard` and
`Window::clipboardFormats`](../user-include/window/window.h) write a list of formats or plain text
alone, with `window::ClipboardOptions`, where empty text clears the clipboard, read one format or
plain text, and list the formats, with their sizes and the generation; they make and read the
pagesets themselves. They return false on refusal, transport failure or stopping the Window. Reads
and lists leave the caller's string or list unchanged on failure. Pending calls follow Window's
stop/drain/close lifetime. Toolkit integration and single-line paste policy are described in
[text editing](../library/ui/README.md#text-editing). The suite's window test checks the bounds
and the pagesets the compositor refuses with a service of its own; `useClipboardChanges` checks a
copy of several MB, the change notice and expiry through the compositor, and `useLockedSession`
a secret cleared by the lock.

#### Clipboard history

The compositor keeps what was copied in this session, newest first, the entry the clipboard holds
among them ([clipboard-history.h](compositor/clipboard-history.h), tested on the build machine as
`clipboard history`). Each entry records its formats and bytes, the program that copied it, when,
and what a person is shown of it: a text's start on one line, a file list's first file and how many,
an image's format and its size in pixels read from its header, decoding nothing, or else its first
format, and for a secret only that it is one. A copy the same as an entry, in formats and bytes,
makes that entry the newest again rather than adding another. `keep` decides the rest:

- `history`, the default, joins it;
- `amend` replaces the newest entry while it is still what the clipboard holds and the same program
  copied it, as Emacs's kills that join the last do, and otherwise joins as `history` does;
- `current` and `secret` join nothing: the entry is what the clipboard holds until another is, or the
  clipboard is cleared, and then goes.

Past 25 entries, or past 64 MB in entries other than the one the clipboard holds, the oldest go, and
one over 16 MB is kept only while the clipboard holds it (`ClipboardHistory::kEntries`, `kBytes`,
`kEntryBytes`). The history is the session's: restarting the compositor empties it, but for the
pinned entries. With `system.clipboard`'s `history` off ([clipboard.json](compositor/clipboard.json)),
every entry but the pinned ones and the one the clipboard holds is forgotten, and no more are kept.

Pinned entries are kept apart from those bounds, at most 25 of them and 64 MB together, and a secret
or `current` copy cannot be pinned. They are kept on the user volume until they are unpinned
([clipboard-pins.h](compositor/clipboard-pins.h)): an index,
`/User/State/Compositor/Clipboard.json`, rewritten whole as the [workspaces'](#keeping-workspaces)
file is, and each entry's bytes in a file of its own under `/User/State/Compositor/Clipboard/`,
written as it is pinned and removed as it is unpinned or forgotten. The index is read once the user
volume is there, and nothing is written before; an entry's bytes are read back only when it is
used, and one whose file is missing or of another size is forgotten. An index entry that is
malformed, names a format the clipboard would refuse or passes the bounds is left out and logged
([clipboard-index.h](compositor/clipboard-index.h), tested on the build machine as `clipboard
pinned index`). The files are read and written [beside composition](#work-beside-composition), and
pinning, unpinning and forgetting are answered once they are.
Like any program's state, the files are readable by programs that see the whole namespace, and
encrypted with the volume where that is.

An entry holding a file list ([files cut and copied](#files-cut-and-copied)) is checked again as it
is used: the Open service is asked whether the program that copied it may still offer it, and once
that program has ended, or no longer sees the files, the entry loses the file list and keeps what it
held besides, the paths' text among them. So a file list copied before a folder's grant was revoked
moves nothing it no longer may, and one pinned in an earlier session, or copied by a Files window
since closed, pastes as text.

`Compositor.clipboardHistory` lists the entries with a generation, long-polled as
`Compositor.pointers` is; `useClipboardEntry` makes one what the clipboard holds and, with `paste`,
sends the window that was current a `paste` request once it has the focus again, as Super+V does,
within a second; `pinClipboardEntry`, `removeClipboardEntry` and `clearClipboardHistory`, which
leaves the pinned entries and the one the clipboard holds, change it. Each needs `windows:clipboard`,
which only the Shell declares and no bundle may, since the history holds what every program copied;
the Shell shows it as the launcher's [Clipboard menu](../apps/shell/launcher.md#the-clipboard-menu).
The suite's `useClipboardHistory` reads and changes the history through the compositor and checks a
pinned entry's files, and `useDeclaredUse` checks the scope and a file list used again once the
program that copied it has ended.

#### Files cut and copied

A file manager's files, cut or copied (`window::kClipboardFiles` in
[clipboard.h](../user-include/window/clipboard.h): `cut` or `copy`, then each path after a NUL),
name files for whatever pastes them, or takes them dropped, to move or copy, and the program doing
that may see more than the one that wrote them. So the compositor takes them, on the clipboard or in
a drag, only from a program that sees every one whole, and for a cut, or a drag offering a move, may
change each: before it writes the clipboard or starts the drag, it asks the
[Open service](open.md#dropped-files) (`Open.sees`), which asks the Loader (`Loader.sees`), about the
program drawing the window. Otherwise the write or drag fails with `kAccessDenied`, but for a drag
that offers copying too, which then offers only copying, and with `kInvalid` for data naming no
file, or a path that is not absolute or holds `.` or `..`. A drag's mark is not what is asked about,
since its action rather than the mark says whether the files move. A program
that sees the whole namespace, as the Files application and the Open service's file dialogs do, may
offer any. A paste or a drop in a file manager therefore acts only on files the program that cut,
copied or dragged them could have read or changed itself. The paths are asked about in one message, so
files whose paths do not fit in one, 64 KB, as about 1,000 of 50 characters do not, can be neither
copied nor dragged: the call fails with `kAccessDenied`. The suite's window test checks the
refusals and what is asked, and `useOpening` what the Loader answers.

### Drag and drop

A window drags data to another, or within itself, through the compositor, which moves the pointer
and so knows what is under it ([seat.h](compositor/seat.h), tested on the build machine).
`Window.drag` starts one from a window holding the left button it pressed in its content, so a
client cannot start a drag the person did not begin; it is refused with `kNotReady` once the
button has come up, during another drag, during relative pointer capture, or while the
[trusted window](#the-trusted-path) is open, and opening that window ends a drag. The drag
offers items in formats, as a clipboard write does, under the same bounds and checks, and the
actions their drop may take ([window/drag.h](../user-include/window/drag.h)): copy, move and link.
It may also hand over files and folders the dragging program sees, which the drop gives to the
program it lands on (below).

From then until the release, the press is the drag's. The source hears the pointer leave, and the
content of whichever window is under the pointer, the source's own included, hears `dragEnter` with
where it is, the actions offered and the formats held, then `dragMotion` as it moves and `dragLeave`
when it goes, in place of the pointer's motion and buttons; scrolling still reaches it, so a list
can be scrolled with the wheel while something is held over it. A window with a dialog over it is
no target. The target answers each `dragEnter` and `dragMotion` with `Window.acceptDrag`: one
action offered, or none. The cursor shows the last answer: `drag-move`, `drag-copy` or
`drag-link`, and `not-allowed` for none or no target, unless the drag carries a window that would
go somewhere there ([carrying a window](#carrying-a-window)). A layout change moves the drag as it moves
the pointer's focus: a target that goes or moves away hears it leave, and what is now under the
pointer hears it come.

Shift and Control narrow what is offered, as in Windows: Control asks for a copy, Shift for a move
and both for a link, so a target is offered only that, or nothing when the source does not offer
it, and neither leaves the target to choose its own default among them all. A change while the
drag is over a target sends it `dragMotion` with the new actions, and an answer no longer offered
is dropped until it answers again. Escape ends the drag without a drop.

The release drops on the target if its last answer was an action: it hears `drop`, with where and
which action, and then reads the items with `Window.dropped`, in every format, until another drag
starts, their bytes in a pageset of its own past the inline bound, as a clipboard read's are. Only the window dropped on can read them, and nothing reads them before the drop, so
holding something over a window shows it the formats and nothing else. The source then hears
`dragEnded` with the action taken, or none when the release found no target that took it, Escape
or `Window.cancelDrag` ended it, or the source closed. The action is what the target last
accepted; nothing reports whether the target then did it.

A drag's files (`Window.drag`'s `files`, `window::DragFile`) are paths, which count toward the
clipboard's bytes, at most `window::kMaximumDragFiles` (64), each absolute without `.` or `..`.
Dropped on a window of another program, they are given to that program before the window can read
what was dropped: the compositor asks the [Open service](open.md#dropped-files) to give them, naming
the dragging program as theirs, and `Window.dropped` answers once that is done or has failed, which
the log notes. Each is given as the dragging program sees it, to change only where the drag asked and
that program may, for as long as the program it was dropped on runs. A drop on a window of the same
program, or a release over nothing, gives nothing. Files a drag carries in a file manager's format
are checked as they are on the clipboard ([files cut and copied](#files-cut-and-copied)). A window's
program here is the one drawing it,
the one that took over a dialog drawn by another ([dialogs drawn by another
program](#dialogs-drawn-by-another-program)), and is known by the session
the Loader named when it connected (`Provider.connect`), never by anything a client sends. A move leaves the source to remove what
it moved where the target has not, as dragging selected text does; a file manager's target moves
the files itself.

A drag may have an icon: given a size, at most `window::kMaximumDragIcon` (256) units a side, and
the point on it that rides on the pointer's tip, `Window.drag` returns a window the compositor
shows there, above every other window and taking no input, until the drag ends, when it is taken
off the screen and asked to close. Its client draws it as any window, translucent if it likes
([translucent windows](#translucent-windows)). It is held on the screen as an overlay is, so near
an edge it slides along it rather than leaving. Without one the cursor alone shows the drag, and
nothing does while a finger holds it ([touchscreens](#touchscreens)).

The input queue's events carry the formats on `dragEnter`, so an answer to `Window.input` stops
short of 64 events once their text and formats reach 32 KB, and the rest follow on the next read.
A queue overflow loses drag events as it loses others; a client treats `reset` as the drag having
left. The suite's window presentation test checks what the service refuses and what the window
library sends and reads; the build machine's input routing test checks where a drag goes.

### Carrying a window

A drag can carry a window of its program (`Window.drag`'s `carries`), as a browser's tab torn out
of its tab strip does: its items are what the program's own windows read, and dropped where nothing
takes it, a window goes there. While the drag is over no window whose last answer was an action,
the compositor shows where a window would go if it were dropped there, as it does for a window
dragged by its caption ([Layout and decorations](#layout-and-decorations)): over a stack's caption,
the whole stack, which it would join as a tab; within a quarter of a stack's width or height of an
edge, the half on that side; anywhere else in a stack, a window floating there at half the area. The
cursor is `drag-move` then, and the drag's icon shows only then, since a window that takes the drag
shows what it carries itself, as a tab strip shows the tab. Over the panel, a fullscreen workspace or
no stack, a window has nowhere to go, and the cursor is `not-allowed` as for any drag.

Released there, the drag ends with no action, and its source hears `dragEnded` with a `placement`,
a number naming that place. The program opens a tiled window there with `Compositor.createWindow`'s
`placement` (`Window::open`'s), as a browser opens the window holding a torn-off tab, or moves one of
its tiled windows there with `Window.place`, as a browser whose only tab was dragged out moves that
window. Either goes as its caption dropped at that point would put it, by the arrangement as it is
when the window goes, shown and focused: a window already where it would go stays, and its
application's choice to float or not is remembered as for a caption dropped there
([floating windows](#floating-windows)). A placement is used once, only by the program whose drag
left it, and only within `window::kPlacementMicroseconds` (5 seconds) of the release; a window opened
with one that is not opens as any other, `Window.place` answers `kNotFound`, and a placement naming a
workspace since deleted leaves the window where it is. The compositor holds at most 16, forgetting
the oldest ([placements.h](compositor/placements.h), tested on the build machine). Released over a
window that took it, the drag is dropped there as any other, and Escape ends it with neither.

### Relative pointer capture

`Window.setRelativePointer(enabled)` requests exclusive pointer input for a focused,
placed application window or dialog. Panels and overlays return `kNoCall`; enabling
returns `kNotReady` when the window lacks focus or placement, has a modal dialog,
is blocked by emergency release, or a conflicting frame drag is active. Releasing
is idempotent and affects only the calling window. The native
[Window wrapper](../user-include/window/window.h) returns false on refusal.

While captured, the compositor hides the desktop cursor and freezes its position.
All pointer buttons and scrolling go to the owner, bypassing frame hit testing.
Relative reports produce `relativeMotion` with signed `dx`/`dy`, positive right/down,
in device counts, without mouse speed, [acceleration](#pointer-acceleration), output
scaling or screen clamping, and scrolling in whole detents without wheel acceleration. Captured
button/scroll events have no meaningful pointer position. Absolute motion is ignored:
an absolute tablet cannot provide unbounded relative movement. Touchpad motion remains
processed by the gesture recognizer and its speed and acceleration settings before capture
routing.

`captureChanged` reports each transition on the same ordered queue as motion and
buttons, before the first captured report and before `unfocused` on focus loss.
Clear held buttons and pending relative movement on either transition. Buttons held
across a transition are suppressed until released. Adjacent queued relative events
are summed when their deltas fit in Int32; no coalescing crosses a button, key, scroll
or state event. Overflow recovery restores capture state but loses queued deltas.

Capture ends on explicit release, focus loss, removal from the visible layout,
opening a modal dialog, client disconnect, a compositor close request, or idle screen
blanking. The cursor resumes at its frozen desktop position. **Super+Escape** releases
capture inside the compositor, without waiting for the client. That window cannot
recapture until a fresh left press in its content or a focus change; ordinary Escape
continues to reach the application. Other compositor shortcuts remain available, except
Ctrl+Left and Ctrl+Right, which are the window's while it has the pointer.

For QEMU games, use `tools/run.py production aarch64 --relative-pointer` (or `x86_64`).
This replaces the virtio/USB tablet with a relative mouse; hardware-mode x86_64
already has a relative PS/2 mouse. The host viewer must also capture the host pointer
for movement beyond its window. See the [SPICE viewer controls](../tools/utm/README.md).

### Keyboard capture

`Window.setKeyboardCapture(enabled)` asks for every key while the window has focus,
the Super keys and the compositor's shortcuts included, for a program that passes keys
on to another machine, such as a remote desktop viewer. The same windows may ask as
for [relative pointer capture](#relative-pointer-capture), with the same refusals
(`kNoCall` for panels and overlays, `kNotReady` for a window without focus or
placement, with a modal dialog, or blocked by an emergency release), and releasing is
idempotent.

While the focused window holds it, a Super key's press reaches the window, as do keys
pressed while that Super is held, except **Super+Escape** (with or without Shift),
which ends both captures inside the compositor. The window then cannot capture the
keyboard again until a fresh left press in its content or a focus change. Brightness,
volume, mute and media keys stay with the compositor. Super+C/X/V arrive as keys, not as `copy`,
`cut` and `paste` requests, and Super with any other key as keys too, not as a `chord`. A key's repeats and release go where its press went, so a
Super key pressed during capture is released to the window even after capture ends,
and one pressed before capture began stays with the compositor.

`keyboardCaptureChanged` reports each transition on the input queue, before
`unfocused` when focus moves. Clear held keys on either transition. Capture ends on
explicit release, Super+Escape, focus loss, removal from the layout, opening a modal
dialog, a compositor close request and client disconnect. Unlike pointer capture,
idle blanking leaves it in place. Overflow recovery restores it with the other states.
The host tests check the shortcut and seat rules; the suite's window tests check that
a focused dialog may capture and an unfocused window may not.

### Input devices

The Compositor reads every device of the classes `pointer`, `touchpad`, `touchscreen` and
`keyboard`, following each with `DeviceRegistry.watch`, so a device bound after it starts is read
once it appears: a USB mouse plugged in, or a touchpad whose drivers are on the system volume.
Pointing devices share one pointer, and keyboards type into the focused window. A pointer says first what it is (`Pointer.describe`): a
mouse, a pointing stick or a tablet, which decides its [acceleration](#pointer-acceleration), and
the identity its [settings](#mouse-and-touchpad-settings) are kept by. A tablet's axes are handed to
the Seat before each batch it reports, since the Seat scales a position by the range of the device
that reported it.

A touchpad reports contacts, not motion ([touchpad.capnp](../drivers/touchpad.capnp)), and
[gestures.h](compositor/gestures.h) turns them into pointer reports and workspace steps. Windows
receive its pointer input as from a mouse with a wheel, but for the phases of its
[scrolling](#scrolling); the compositor keeps [workspace swipes](#workspace-transitions) to itself.
It is tested on the build machine. What it does:

- One finger moves the pointer, measured in millimeters of finger travel, with the touchpad's
  [acceleration](#pointer-acceleration).
- Two fingers scroll, a wheel detent every 3 mm in either direction, reported each frame as the
  fraction of a detent the fingers moved. Scrolling starts once they have moved farther than a tap
  may, so the unsteadiness of a two-finger tap does not scroll or cancel it; the distance before
  that is then scrolled too. With natural scrolling the content follows the fingers;
  without it they turn the wheel. Fingers that leave the surface still moving at 40 mm/s or more keep it
  scrolling, slowing over about a third of a second, until it stops or a finger lands.
- Three fingers swipe horizontally between [workspaces](#workspaces), which
  [follow them](#workspace-transitions): left goes to the next and right to the previous. A swipe
  begins once each finger has traveled 3 mm in the same direction, or as far as a tap may if that is
  farther, with horizontal travel at least twice vertical travel, while the same three contacts stay
  down; landing or replacing a finger before then restarts the measurement. It ends as a finger
  lifts or another lands, and pressing the button takes it back. It goes one workspace at most, and
  another requires lifting all fingers. The gesture does not depend on natural scrolling, pointer
  speed or screen scale. Once three fingers start a swipe, lifting them one at
  a time does not scroll or move the pointer. A physical button press starts a drag instead.
- Pressing a clickpad is a left click with one finger on the surface, a right click with two and a
  middle click with three. The release is the button that was pressed. While the button is held,
  the finger that moves drags, and two fingers moving together while another contact holds the
  button scroll, without coasting. With enough contacts down for either, nothing happens until one
  has moved farther than a tap may, and what they are doing then lasts until one lands or lifts. A
  finger left from such a scroll drags once it has moved as far again.
- With tap to click, a tap, every finger up within 180 ms having moved at most 1.5 mm, clicks the
  same way: one finger left, two right, three middle. The tap sensitivity setting multiplies both
  limits.
- A contact the device marks as not a finger is ignored until it lifts. On a clickpad, a contact
  that lands in the bottom 8 mm is a resting thumb until it travels 2 mm, so it neither turns
  pointing into scrolling nor a left click into a right one.

### Touchscreens

A touchscreen reports contacts as a touchpad does ([touchscreen.capnp](../drivers/touchscreen.capnp)),
and [touchscreen.h](compositor/touchscreen.h) turns them into the input a mouse would have made,
tested on the build machine. Touch is an addition to the mouse rather than a mode: nothing is drawn
larger, the cursor stays where the mouse left it, and windows receive a touch as pointer input,
telling it from a mouse's only by the phases of its [scrolling](#scrolling). There are no
settings.

Touches land on the built-in display, the panel a laptop's touchscreen covers, the surface's range
scaled to that display's area wherever it sits among the others; on a machine without one, on the
primary output. While that display is not in use, as with the lid closed, touches do nothing and do
not light the screen. What they do:

- A finger landing puts the pointer under it. Lifted without having pressed, it is a tap: a left
  click where it landed. A tap within 500 ms and 5 mm of the last clicks where that one did, so two
  make a double click.
- A finger that moves more than 2 mm before it presses scrolls, the content following it by the
  logical units it crosses at 40 a detent, the distance the native toolkit moves a scroll region by;
  a flick coasts as a touchpad's does. The pointer stays where the finger landed.
- A finger held still for 300 ms presses the left button where it is, and drags once it moves more
  than 2 mm.
- A second finger landing before the first presses or scrolls makes it a two-finger touch. Moving
  together more than 2 mm, the fingers scroll as one does. Lifted within 250 ms of the first landing
  without scrolling, they right click where the first landed.
- Fingers landing during a press or a one-finger scroll change nothing. A third finger ends a
  two-finger touch, and three landing together do nothing. A finger landing while a flick coasts
  stops it, then scrolls if it moves, and neither clicks nor presses.
- A contact the device marks as not a finger is ignored until it lifts, and a finger marked so
  during a touch ends the touch without a click.

A touch moves the pointer and leaves the cursor where it is ([seat.h](compositor/seat.h)'s `Seat`,
tested on the build machine). The window under the cursor hears the pointer leave and the one
touched hears it come. The pointer stays where the finger lifted, and what it is over stays hovered,
until a mouse, touchpad or pointing stick moves, presses a button or starts a scroll, which takes
the pointer back to the cursor. A scroll under way goes on where it began. While a finger holds a
button, a mouse moves only the cursor and its presses reach no one until released; while a mouse
holds one, a finger does nothing. The cursor shows what is under it. Over the content of the window
touched, it keeps the cursor that window's client chose before the touch, unless the client hides
it. A drag a finger holds shows no drag cursor, only its icon.

### Scrolling

Windows receive scrolling in 120ths of a detent ([window.capnp](compositor/window.capnp)'s
`InputEvent`): a mouse wheel's notch is 120, and a touchpad sends what its fingers moved, so
content scrolls smoothly. The native controls move a scroll region by that distance, 40 logical
units a detent, and step lists and sliders once a whole row or detent has added up; see
[library/ui/README.md](../library/ui/README.md). A client that moves content 40 logical units a
detent keeps it under a touchscreen's fingers, as Chromium does with a touchscreen's or touchpad's
scrolling.

Each scroll event also carries its `ScrollPhase`. A wheel's is `wheel`. Two fingers on a touchpad,
or one or two on a touchscreen, send `began` with the first distance they scroll, `changed` as they
go on, and `ended`, with no distance, once they stop: one lifts, another joins two or a touchpad's
button is pressed or released. Coasting after a flick is
`momentum`, and `momentumEnded`, with no distance, closes the gesture, as coasting stops, as a
finger landing stops it, or at once after `ended` when nothing coasts. Every event of a gesture
goes to the window it began over, until `momentumEnded`, though the pointer moves to another
meanwhile ([seat.h](compositor/seat.h)'s `Seat::pointer`, tested on the build machine). The
compositor does the coasting, so a window moves content by every event's distance alike; the phases
are for what acts on a gesture as a whole. A two-finger swipe across goes back or forward in the
native toolkit ([commands.md](../library/ui/commands.md#standard-ids)) and in Chromium, which turns
the phases into its own scroll phases and navigates when a page is scrolled past its edge.

A mouse's side buttons are the pointer's `back` and `forward` buttons
([pointer.capnp](../drivers/pointer.capnp)), which reach windows as any other button does and
focus them as a right press does.

### Pointer acceleration

How far the pointer moves depends on how fast the device moves, as on other desktop systems: a
careful movement is fine enough to place the pointer on a pixel, and a quick one crosses the screen
([pointer-acceleration.h](compositor/pointer-acceleration.h), tested on the build machine). Each
kind of device has a curve of gain against speed in millimeters a second, linear between its points,
whose gain never falls, so a quicker movement always goes further. The speed setting multiplies the
result at every speed, so doubling it doubles every movement, and acceleration off replaces the
curve with one fixed gain. Both apply in logical pixels, times the screen's scale, so the pointer
crosses the same share of the screen at every scale. A fraction of a pixel left over is carried into
the next report.

Speed is measured from the reports' own times over about the last 30 ms of movement, so a mouse
reporting a thousand times a second moves as one reporting 125 times does, and a finger's
unsteadiness from one frame to the next does not make the gain jump. A pause of 50 ms or a turn of
more than a right angle starts the measurement again, and the first report after one is taken as
slow, since its own interval is unknown.

| Device | Unit | Gain with acceleration | Without |
|---|---|---|---|
| Mouse | One logical pixel a count | 0.5 at 4 mm/s and below, 1 at 40 mm/s, 2.5 at 300 mm/s and above | 1 |
| Pointing stick | One logical pixel a count | The mouse's, its counts taken as eight a millimeter | 1 |
| Touchpad | Four logical pixels a millimeter | 1 at 25 mm/s and below, 4 at 225 mm/s and above | 2 |

A mouse's speed is measured from the resolution its driver gives (`countsPerInch` in
[pointer.capnp](../drivers/pointer.capnp)), which only the PS/2 driver knows, having set it; for
the others, as if it reported 1000 counts an inch (`kNominalCountsPerInch`), as libinput assumes,
since most mice count 800 to 1600. Only where a movement falls on the curve depends on this: a count
is worth the same pixels whatever the resolution, as on Windows, so a mouse's own resolution button
changes its speed. A pointing stick's counts say how hard it is pushed, not how far anything moved,
so its notional eight a millimeter only places a light push on the curve's slow part and a firm one
on its fast part. The mouse and stick curves' points are starting values to tune by feel; the
touchpad's were chosen by feel on the HP EliteBook 745 G6.

A wheel's detents are worth more the faster it turns: one at a time, or up to 12 a second, a detent
each, so careful scrolling is exact; rising to four detents each at 60 a second and above, measured
over the last 150 ms of turning. A turn the other way starts again at one. Wheel acceleration
leaves a touchpad's scrolling alone, which already follows the fingers.

### Mouse and touchpad settings

Mice and touchpads are set separately, in two domains whose schemas are beside the compositor:
[mouse.json](compositor/mouse.json) is `system.mouse`, for mice, pointing sticks and tablets, and
[touchpad.json](compositor/touchpad.json) is `system.touchpad`.

| Key | Default | Meaning |
|---|---|---|
| `system.mouse.speed` | 1.0 | Multiplies relative motion at every speed |
| `system.mouse.acceleration` | true | Quick movements go further than slow ones |
| `system.mouse.naturalScrolling` | false | Reverses the wheel |
| `system.mouse.wheelAcceleration` | true | Quick spins of the wheel scroll further than slow ones |
| `system.mouse.devices` | none | Each pointer's own values for the four above, by identity |
| `system.touchpad.speed` | 1.0 | Multiplies the touchpad's motion at every speed |
| `system.touchpad.acceleration` | true | Quick strokes go further than slow ones |
| `system.touchpad.tapToClick` | true | Taps click |
| `system.touchpad.tapSensitivity` | 1.0 | Multiplies how long and how far a tap may last and move, from 0.5 to 2.0 |
| `system.touchpad.naturalScrolling` | true | Two-finger scrolling moves content with the fingers |

Each mouse, stick or tablet may have values of its own, as each display does: an entry in
`system.mouse.devices` named by the identity its driver gives (`Pointer.describe`), such as
`hid:<vendor>:<product>/<name>`, `ps2:pointingStick` or `virtio:tablet`, which is the same for
every device of its model, so two alike share theirs. A pointer without an entry, or a value its entry leaves out, takes
the domain's own. `Compositor.pointers` ([window.capnp](compositor/window.capnp)) lists the
pointers the compositor reads, each identity once, with the name and kind their drivers give and
whether they have a wheel; the list changes as one comes or goes.

The PS/2 driver tells a laptop's pointing stick from a mouse by the port it is on
([PS/2](../drivers/README.md#multiplexing)), so the laptop's stick and a USB or Bluetooth mouse are
set apart. A touchpad's PS/2 side driven as a mouse, on a machine whose touchpad has no other bus,
is a mouse.

Mouse speed and acceleration leave absolute pointers alone, since a position is where the pointer
is. The Compositor follows both domains with a settings
watcher and reads the current values with each batch of reports, so a change made in the Settings
window or with `Settings set` applies from the next report.

### Display blanking

The Compositor turns the picture off with `Output.blank` (see
[display.capnp](../drivers/display.capnp)) once no keyboard or pointer input has arrived for
`system.power.displayOffOnBattery` minutes while the machine runs on its battery, five by default,
or `system.power.displayOffOnAC` minutes otherwise, ten by default
([power/settings.json](power/settings.json)); zero disables idle blanking. It counts as on battery
only when the firmware's AC adapter reports itself offline, so a machine with no adapter, or none
the system can read, counts as plugged in. The adapter is read at startup and after the firmware
reports a battery change or waking. The countdown starts when the Compositor starts, and a changed
setting or power source applies at once, counted from the last input. Every display in use is
blanked.

For its last 8 seconds, or the last quarter of a countdown shorter than 32, the backlight dims to
40% of the brightness set, as a warning. Input, or anything else that moves the countdown, brightens
it again, and that input reaches windows, since the screen showed what it was aimed at. The
[brightness](#brightness) that programs read stays the one set. A display without a backlight goes
dark without dimming.

While [the session is locked](#the-locked-session) the picture goes off after
`system.power.idleWhileLocked` minutes instead, one by default, where that is sooner. That countdown
starts no earlier than the session was locked, so one that locks itself after hours without input
shows its lock screen first. Zero leaves it to the other timeouts. Before the user volume is there,
as at [the boot's lock screen](lock.md#unlocking-at-boot), the system's setting applies.

A program can hold the screen lit with a display hold
([Holding the machine awake](power.md#holding-the-machine-awake)). The Power service names the
programs holding one with `Compositor.holdDisplay`, and while any of them has a window on screen
(one the compositor would tell its client is shown) the screen does not go dark when idle; a closed
lid still blanks it, and a hold does not light a screen already dark. The Compositor works out who
shows a window whenever it arranges the windows, which every window opening, closing, moving,
changing workspace or going fullscreen does, and answers `Compositor.displayHolders` with the
programs that do, which tells Power whether each hold applies. When the last of them stops showing
one, the countdown starts over from then. The holders go with the connection that named them, so
the Power service ending lets the screen go dark again. The rules are in [idle.h](compositor/idle.h)
with the rest. A
laptop panel's backlight goes off, and on the AMD driver the panel is then switched off
([Blanking the panel](../drivers/amdgpu/README.md#blanking-the-panel)); a monitor on the AMD
driver loses its link, so it goes into standby ([Lighting a connector](../drivers/amdgpu/README.md#lighting-a-connector)). A display put
out loses its blanking (`Output.blank`), so one lit again while the screen is blank, as a monitor
whose standby took its hot plug pin away and gave it back, is blanked again.

The machine waking from a suspend counts as input, so the power button that woke it lights the
screen and the countdown starts again. A brightness key the firmware reports counts too.
`Compositor.idle` in [window.capnp](compositor/window.capnp) answers how long it has been since
the last of these or the end of a display hold; the Power service sleeps the machine by it (see
[sleeping when idle](power.md#sleeping-when-idle)).

Closing the first ACPI lid blanks the display through the same path, even when idle blanking is
disabled, unless another display is in use: then the built-in display goes dark alone and goes
away as an unplugged display does, its workspaces and the panel going to the others, which go on as
if no lid had closed; opening the lid brings it back, with its set of displays' record putting its
workspaces back (`Screen::followLid`; seen on the laptop on 2026-11-17, with a monitor on its
HDMI port).
The Compositor reads its state at startup and after every firmware event, so it also handles
starting with a closed lid and coalesced lid notifications. Input leaves the display blank while
the lid is closed; reopening lights it and starts a fresh idle countdown. An absent or unreadable
lid leaves the previous state alone. See [ACPI lids](acpi/acpi.md#the-lid). Whether closing the lid
also suspends the machine is the Power service's decision, not the Compositor's; see
[the lid](power.md#the-lid). The screen is blanked either way.

With the lid open, `Compositor.light`, which the panel calls for a new
[toast](status.md#the-toast), lights an idle-blanked screen and starts the countdown over, keeping
nothing from windows, and any input lights it again. What arrived in the batch of
reports that woke it is partly kept from windows, since it was aimed at a screen showing nothing:
key and button presses, with their repeats and releases, and scrolling. Motion is delivered, so
the cursor is where the pointer went.
Input while the lid is closed keeps presses and scrolling from windows in the same way; suppressed
keys and buttons stay suppressed until released, even across reopening. The rules are in
[idle.h](compositor/idle.h) and tested on the build machine. Blank requests run one at a time and
follow the latest desired state after each reply, including a lid transition during a request.

While blank, the Compositor keeps compositing and answering commits, so clients do not stall, but
sends no flushes; unblanking shows the whole framebuffer. The input readers read the clock once per
batch rather than rearming a timer, and the idle timer is armed only while a countdown runs, with a
second of slack.

What blanking does to the hardware depends on the driver. virtio-gpu points the scanout at no
resource, which the host shows as inactive output. The firmware framebuffer can only write black,
so the backlight stays on. The AMD driver blanks the pipe and switches the panel's backlight off;
see [the backlight](../drivers/amdgpu/README.md#the-backlight). The Intel driver switches off
the backlight, the pipe and the panel's link and power; see
[Blanking](../drivers/intelgpu/README.md#blanking). A Mac's panel is
[turned off](../drivers/README.md#a-macs-built-in-display).

A display that refuses `blank` turns blanking off for the rest of the Compositor's run, and a
warning says so.

### Brightness

The Compositor owns the display's brightness, a percentage from 0, the dimmest the panel stays lit
at, to 100. It is the only program that sets the backlight, through `Output.setBrightness` (see
[display.capnp](../drivers/display.capnp)), and saves key and RPC changes to
`system.display.brightness`, 100 by default. Other programs read, follow and set it through
`Compositor.brightness` and `Compositor.setBrightness` in [window.capnp](compositor/window.capnp).

The level it sends is the square of the percentage's share of the levels, and the drivers make a
level a duty cycle in proportion. The eye sees light as nearer the square root of its intensity, so
equal steps of the percentage look about equal, with the finest near the floor, as ChromeOS's power
manager maps them: 50% is a quarter of the way from the floor to the brightest, and 5% is a
quarter of a percent ([brightness.h](compositor/brightness.h)).

At startup the Compositor applies the saved brightness and asks the first output's display for its
own, which says whether it has a backlight. A display without one answers `kNoCall`, as does
`Compositor.brightness` from then on; only the built-in panels of the AMD and Intel GPU drivers and
of [a Mac](../drivers/README.md#a-macs-built-in-display) have one. If the settings cannot be read, the brightness is the level firmware left, as the percentage
that maps to it. `Compositor.brightness` waits for that first answer. It
asks again, and sends the brightness again, whenever the first output shows another display, as the
AMD driver's does when it lights the panel after starting with the lid closed.

A change from a brightness key or `Compositor.setBrightness` answers the callers following it at
once and eases the backlight there over 100 ms in steps of 1/120 s (`Screen::moveBacklight`), so
holding a key or dragging the slider moves the light without jumps. A change while the display is dark
is sent as one step. It is written to the user's file once changes have stopped for a second, so holding
a key or dragging the slider writes the file once. A brightness saved by another program, such as
the Settings app or `Settings set`, reaches the Compositor through its settings watcher and applies
the same way. One such save made in the second before the Compositor writes its own can lose
whichever of the two the watcher reread last.

The brightness keys move it a step of 5, to the next multiple of 5 above or below
([brightness.h](compositor/brightness.h), tested on the build machine). They arrive two ways, and
the Compositor takes both:

- As `brightnessUp` and `brightnessDown` from a keyboard. These are kept from windows. Like any
  key, the press that lights a blank screen does nothing else. The virtio keyboard reports them for
  evdev's brightness codes. The PS/2 keyboard reports `e0 12` and `e0 17`, which the HP EliteBook
  745 G6 sends for its brightness keys unless Fn is held. A HID keyboard reports the consumer
  page's `0x6f` and `0x70`.
- As the same events from the ACPI service's `watch` on `firmware/0`, where laptop firmware reports
  them as video notifications (see [acpi.md](acpi/acpi.md#brightness-keys)). These count as input
  and light a blank screen.

The Compositor publishes the [bar item](../library/bar/README.md) `bar.brightness` while the
display has a backlight it sets: a sun whose tooltip gives the percentage, and which opens a slider
that changes the brightness as `Compositor.setBrightness` does. Each brightness key announces the
item, at a limit too, so the bar shows the level it left; nothing else does.

### Volume keys

The Compositor keeps `volumeUp`, `volumeDown` and `volumeMute` from windows. It
sends each press or repeat of the volume keys to `Audio.stepMasterVolume`, which
also unmutes, and each press of the mute key to `Audio.toggleMasterMuted`; the
mute key's repeats and every release do nothing. Like brightness keys, the press
that lights an idle-blanked screen only wakes it. Volume, mute and their saved
settings belong to the [audio service](audio.md#master-volume), and so does
[the volume on the bar](audio.md#the-volume-on-the-bar), which the keys' calls announce. The keys work without a
configured stream or an output device.

The Compositor opens audio on the first of these keys and sends steps and toggles
one at a time in keyboard order, buffering up to 64 pending. Further input is
dropped while that queue is full. A failed open or call is logged and discards
pending ones; a later key tries opening audio again.

The PS/2 driver maps the standard extended codes `e0 20` (mute), `e0 2e` (down)
and `e0 30` (up). The virtio driver maps evdev codes 113, 114 and 115. HID
keyboards report the consumer page's `0xe2`, `0xea` and `0xe9`, as a volume knob does for each step
it turns, or the keyboard page's `0x7f`, `0x81` and `0x80`.

### The microphone mute key

The Compositor keeps `microphoneMute` from windows, and each press mutes or unmutes
[the microphones](microphones.md#level-and-mute), whose bar item then says which. The press goes
through the same queue as the volume keys', and like theirs, the one that lights an idle-blanked
screen only wakes it. It arrives two ways:

- From a keyboard. The PS/2 driver maps `e0 01`, which HP's EliteBooks send for it (from Linux's
  table of keyboards), and the virtio driver evdev code 248.
- As the ACPI service's `microphoneMute`, where the firmware reports it as an event of its own, as
  [Dell's](acpi/acpi.md#dells-microphone-mute-key) does. This one counts as input and lights a blank
  screen.

The keys' lights are left as the firmware has them.

### Media keys

The Compositor keeps a keyboard's play/pause, next, previous and stop keys from windows and gives
each press to one program that plays something; repeats and releases do nothing. The press that
lights an idle-blanked screen only wakes it. A program takes part by saying whether it has
something to play, and whether it plays now, with `Compositor.setPlayback`, and waits for the keys
meant for it with `Compositor.mediaKey`, both on one connection. `window::MediaSession` in
[window/media.h](../user-include/window/media.h) is the client side. `windows` is enough for it.

A key goes to the program with the keyboard focus if it has something to play, and otherwise to the
one that started playing last. One that pauses keeps that place, so the next press resumes it, until
another starts or it has nothing to play or goes away. A program that has played nothing yet gets
the keys only while it has the focus. With nothing to control, a key does nothing. All four keys go
to the same program, which ignores what it cannot do. `MediaPlayers` in
[media-players.h](compositor/media-players.h) decides, tested on the build machine as `media key
routing`.

`Compositor.pausePlayback` gives every player that says it plays its play/pause key, and leaves one
that is paused alone. The [Audio service](audio.md#choosing-the-output) calls it when headphones
disconnect.

A remote control, such as [headphones' buttons](../drivers/bluetooth.md#buttons-and-volume), tells
play from pause, and its buttons come through `Compositor.pressRemote`. Pause pauses everything that
plays. Play does nothing while something plays, and otherwise goes where a play/pause key would.
Stop, next and previous go where those keys do. `Compositor.playing` says whether anything plays, for
the remote to show. These three calls need `windows:media`, which only the system's manifests grant.

The keys work while the session is locked and during [keyboard capture](#keyboard-capture). At most
16 presses wait for a program that has not asked for them.

The [Viewer](../apps/viewer/README.md#the-media-keys) takes part, as does the
[preview window](../library/ui/files.md#recordings) of Files and of the system's file dialogs.

The PS/2 driver maps `e0 22` (play/pause), `e0 19` (next), `e0 10` (previous) and `e0 24` (stop).
The virtio driver maps evdev codes 164, 163, 165 and 166. HID keyboards report the consumer page's
`0xcd`, `0xb5`, `0xb6` and `0xb7`.

### Panel events

Super+Space is the panel's to answer, so it reaches the panel's input queue as an event of its own
rather than as a key: `launcher`, which opens or closes the
[launcher](../apps/shell/launcher.md). It answers only its press, as Super+Enter does ([shortcuts.h](compositor/shortcuts.h), tested on the build machine). Without a
panel it goes nowhere; during [keyboard capture](#keyboard-capture) Super+Space reaches the
captured window, as other shortcuts do. The Copilot key does the same: it sends Super+Shift+F23,
which the compositor binds to the launcher too. So does a keyboard's launcher key, which is the
consumer page's `0x2a0`, a Mac keyboard's Launchpad key, or `0x2a2`. Mission Control, `0x29f`, has
nothing to open and is not mapped.

Super+Shift+V is the panel's as well: `clipboard`, which opens the launcher at its Clipboard menu.
So is Super+Ctrl+Space, `emoji`, which opens or closes the [emoji picker](../apps/shell/emoji.md).
A Super key held alone is the panel's too: `guide` asks it to show
[the guide to the keys](#the-guide-to-the-keys), and `guideEnd` to hide it. So is Super+J, `hints`,
which asks it to label the focused window's controls for activation by typing, or take the labels
away ([keyboard hints](../apps/shell/README.md#keyboard-hints)), and Super+;, `status`, which asks it
to go to the most urgent [status](status.md#the-status-key). Super+Alt+1, 2 and 3 are
`screenshotScreen`, `screenshotWindow` and `screenshotSelection`, for which it takes a
[screenshot](#screenshots).

### Cursors

Cursors are named: the names are the icons in the Cursors set,
[icons/cursors.json](../icons/cursors.json), and the generated `<icons/cursors.h>` declares them.
Which one is shown depends on the part of the window under the cursor, which is under the pointer
except while a finger has the pointer ([touchscreens](#touchscreens)):

| Under the cursor | Cursor |
|---|---|
| A window's content | The one its client chose with `Window.setCursor`, or its picture from `Window.setCursorImage`; the arrow until it chooses |
| Anything, while a mouse drags a window's data | What dropping it there would do: `drag-move`, `drag-copy`, `drag-link` or `not-allowed` ([Drag and drop](#drag-and-drop)) |
| A frame edge or corner that moves a divider | The resize arrow for the edges it moves (`resize-ew`, `resize-ns`, `resize-nwse`, `resize-nesw`) |
| An edge of the screen, the caption, its buttons, or nothing | `arrow` |

A corner whose one edge is the screen's shows the arrow for the other edge alone: `Layout::reach`
answers what a drag on a part would move, and `cursorFor` in [seat.h](compositor/seat.h) maps that
to a name. While a button is held, the cursor stays the one for the part the press took hold of,
so a dragged edge keeps its resize arrow and a drag begun in content keeps its client's cursor.

`setCursor` takes a name and nothing else, so a window's cursors are the system's. It answers
`kNotFound` for a name the set lacks, leaving the previous choice, and `kInvalid` for a name over 64
bytes. The empty name is the arrow. [`Window::setCursor`](../user-include/window/window.h) is the
client call; the UI framework's `Tree::cursor` answers the I-beam over a text field and the arrow
elsewhere, and Settings and the Shell pass it on when it changes. The Compositor builds every
cursor's paths once at startup, along with the silhouette each casts a soft shadow from, down and to
the right. The shadow is drawn with or without desktop effects, and is part of the area the cursor
damages. There are no animated cursors, so `busy` is a still hourglass, and `progress` the arrow
with a small one beside it.

`setCursorImage` replaces the name with a picture of the client's, for a program showing another
machine's cursor, such as a remote desktop viewer: premultiplied 32-bit pixels, a hotspot in them,
and how many of them make a logical unit, as a commit's scale. The compositor copies it into an
image when it arrives and draws it scaled to the output, with the nearest pixel when that is a
whole number of screen pixels per picture pixel and linear filtering otherwise, and casts no shadow
for it. A picture with no
pixels hides the cursor over the content, and `setCursor` goes back to a named cursor. Pictures are
limited to 256 pixels a side and 48 KB
([window/cursor.h](../user-include/window/cursor.h)), since they travel in the message; a
client with a larger cursor scales it down and raises the scale. The scene's host tests check
where a picture is drawn and its transparency; the suite checks the refusals.

## Window roles

`createWindow` takes one of five roles, decided when the window is made and never
afterwards: where a window is placed and whether it is in the tiled layout are not
things a client changes under its own drawing. Floating is not a role: a person moves a
tiled window between the tree and the [floating layer](#floating-windows), and its client
sees only a new `configure`.

**tiled** is an application window. The screen is a tree of splits with a stack of
these at every leaf, and the compositor draws a frame around the one shown.

**panel** is the undecorated surface above the tiled area of one output, which the
[desktop shell](../apps/shell/README.md#compositor-integration) owns, one on every output in use.
`createWindow` names the output, and a panel is shown while its output is in use. Panel input
is client input even along its top edge. A second request for one output's is refused. Each
panel's workspace targets are its own, the [panel events](#panel-events) go to the current
output's, and a HUD surface is the panel's of the output it opens on and
closes with it.

**overlay** is an undecorated surface outside the layout. A client creates an
independently positioned one with `createWindow`, or an owner-anchored one with
[`Window.popup`](#anchored-popups); the panel also opens [HUD surfaces](#hud-surfaces). A dialog is a framed window owned by another window; see [Dialogs](#dialogs).

**trusted** is the system's own surface for asking a person something, above and modal to
everything else; see [The trusted path](#the-trusted-path).

**lock** is the lock screen, which shows only while the session is locked; see [The locked
session](#the-locked-session).

An overlay is outside the layout, so it takes room from nothing and moves nothing
-- a tiled window beside one is configured as though it were not there. It is
drawn last and pointed at first, in the order the overlays were created, which the
compositor re-establishes on every arrangement: a window made after an overlay
would otherwise be on top of it.

`Window.setGeometry` says where an independently positioned overlay goes, in logical units,
and answers with what was granted. A rectangle is held inside the output -- moved first, and shrunk only
if it still will not fit -- rather than refused, because a menu that would not fit
is still a menu and a client doing that arithmetic would be doing it against a
screen size it learned a moment ago. A screen that changes size holds every overlay
again. A content size change advances the configuration generation, so the client
learns it through `configure`; moving without resizing does not. Placement damages
the old and new footprints and schedules composition of the retained buffer without
requiring another client commit. The geometry reply acknowledges placement, not
presentation. `setGeometry` is `kNoCall` on tiled windows, the panel and owner-anchored popups.

**Independently positioned overlay dismissal** belongs to the client. A press elsewhere
makes that window the focus, so an overlay is told it was unfocused and its client closes the
channel. The dismissing click also reaches whatever is under it; swallowing it
would need a popup-specific pointer grab, which is not implemented.

At most sixteen overlays exist at once, and a seventeenth is refused with `kNoMemory`. The
panel and an independently positioned overlay are drawn where no other window can
cover them, so only a program given `windows:desktop` may make one; anything else
asking is refused with `kAccessDenied`. A popup, a menu and a dialog need nothing more
than a window to own them.

## Anchored popups

`Window.popup` opens an undecorated overlay owned by the requesting window, with its own
channel. [`Window::openPopup`](../user-include/window/window.h) is the library wrapper.
The anchor and granted placement are in the owner's logical content coordinates. The
placement says which side of the anchor the popup goes on (`popupArea` and `besideArea` in
[popup.h](compositor/popup.h), tested on the build machine):

- **below**, for a list or menu from a control: below the anchor, or above it where below has
  no room, starting at the anchor's left edge;
- **right**, for a submenu: right of the anchor with its top level with the anchor's, or left of
  it where the right has no room;
- **left**, for a submenu of one that had to open on the left: the same, trying the left first.

When neither side fits, the popup goes on the larger and is shrunk; along the other axis it is
held inside the output. An anchor spanning the entire output leaves no side, so placement is held
over it. The popup's `configure` gives its drawable size and scale; acquired frame leases and
commits follow the ordinary window contract. The popup draws its own border and cannot call
`setGeometry` or `setSize`.

An interactive popup may open popups of its own, as a menu opens a submenu beside the item that
asks for it, so a window's popups form a chain. An owner has one interactive popup at a time:
creating another withdraws the previous one, and with it the popups it opened, and requests their
closure. The owner must have keyboard focus, or own the focused popup through any part of the
chain, and must be visible, so a menu whose submenu has focus can replace that submenu. Creation
takes keyboard focus while the caption of the window the chain belongs to stays active. A popup
owned by a dialog activates that dialog's caption, without activating its modal parent. Focus
moving within the chain's popups, to one a popup opened or one it belongs to, leaves them all
open: a menu stays open beside its focused submenu, and a submenu stays open while its menu is
clicked, for the client to close as it decides. Focus leaving the chain's popups withdraws every
one, so a click on the window or elsewhere closes the whole chain. Closing the focused popup
returns keyboard focus to the nearest popup or window of those it belongs to that is still open
and visible.
Clicking another window preserves that new focus. Owner removal/hiding, owner placement changes,
and output scale changes withdraw a popup, and the popups it opened, from drawing and input and
post `close`. The client remains responsible for stopping, draining and closing each channel. A
popup is non-modal: dismissing clicks reach the underlying window. A left-button press in the
content of the window a chain belongs to that takes focus from one of its popups carries
`InputEvent.dismissedPopup`; a press on a popup in the chain dismisses nothing and carries none.
Clients can consume a press on that popup's trigger; see
[popup trigger input handling](../library/ui/README.md#interaction). A press begun in the owner
still sends drag motion and release to the owner; the combo host translates popup input back to
the same owner coordinates.

Passing `tooltip = true` creates a passive popup. Its owner must be visible but can be
unfocused. The compositor draws it above other windows while excluding it from the seat:
pointer motion, buttons and scrolling reach the window underneath, and keyboard focus and
active captions stay where they were. Closing a tooltip does not restore focus. Owner
removal/hiding, owner placement changes and output scale changes still withdraw it and post
`close`; owner focus changes alone do not. An owner has one tooltip at a time, which a new
tooltip replaces, beside its interactive popup, which a tooltip leaves open; so a tooltip can
show over a menu while its submenu stays open. A tooltip has no popups of its own. Clients own
the hover delay, text and dismissal policy; see [toolkit tooltips](../library/ui/README.md#tooltips).

The RPC reports `kNoCall` for a tooltip, an independently positioned overlay, a HUD surface or the
trusted window as owner; `kNotReady` for a hidden owner, or one requesting an interactive popup
that neither has focus nor owns the focused popup; `kInvalid` for a zero or oversized popup size,
an oversized anchor, or an anchor not intersecting owner content; and `kNoMemory` when channel
creation or the overlay limit refuses the request. Partially clipped anchors are accepted. An
anchor may have no width or height, counting as a unit wide or tall for intersecting the owner:
one of no height puts a popup placed below it with its top on it, as a
[tip in place](../library/ui/README.md#tooltips) lies over the text it shows whole. The overlay limit includes owned
popups, hidden ones too.

A popup can move and hide without closing, so a client that shows one surface in several places,
as a browser does its address bar's suggestions, keeps one window, and whatever draws it, such as
a GPU surface on a [channel of its own](#buffers-drawn-on-a-gpu), throughout.
`Window.placePopup` ([`Window::placePopup`](../user-include/window/window.h)) takes the arguments
`Window.popup` takes, but the tooltip flag, and places the popup as a new one would be placed;
a new size reaches it through `configure`. It skips the focus check and the replacing an opening
makes. `Window.setPopupShown` (`Window::setPopupShown`) hides a popup or shows it again. A hidden
popup is out of drawing and input, gives up focus as a closing one does, and withdraws the
popups it opened, but stays open itself: its owner moving, hiding or changing scale leaves it, and
it closes only with its owner or its own channel. While hidden it is not its owner's interactive
popup or tooltip, so another opens beside it without replacing it, and focus leaving a chain does
not withdraw it. Showing it places it where it last asked to be, relative to where its owner is
then, with the checks and replacing a new popup gets, and an interactive one takes focus; it shows
the buffer it last committed until it commits another. Both report `kNoCall` for any window but a
popup `Window.popup` opened, so a window's menu has neither, and `kNotReady` for a withdrawn popup
or one whose owner is gone; showing reports `kNotReady` as opening would refuse the owner, and
`kInvalid` where the owner no longer reaches the anchor.

The suite's `usePopups` checks placement, nesting, replacing, the tooltip beside an interactive
popup, focus coming back, moving, hiding and showing again, and the refusals; the seat's handling
of a chain is tested on the build machine.

The shell's menus and level sliders use anchored popups, and a
[window host](../library/ui/README.md#popups) shows combo lists, color panels and text-field
context menus in them for Settings and the Shell. Toolkit interaction
and painting are documented in [declarative controls](../library/ui/README.md#interaction)
and [text editing](../library/ui/README.md#text-editing).

## Window menus

An application's menu is the one place its commands live: the system has no menu bar and asks
applications for no other kind. The application draws it, as a
[launcher](../library/ui/launcher.md) anchored to its window; the compositor decides when it is
asked for and where it goes.

- **Asking.** A press on a window's caption icon, or on the padding beside it, and Super+M send the
  window `menu` on its input queue. The press asks on the press, as a menu opens, focusing the
  window and showing its tab first; its release reaches no one. Super+M asks the window whose
  caption is active, so with the menu focused it reaches the menu's owner, which closes it. A press
  on the icon that takes focus from the window's popup closes that popup and carries
  `dismissedPopup`, so a client that sees it leaves its menu closed rather than opening it again.
  Super+M answers only its press ([shortcuts.h](compositor/shortcuts.h)). A window with no menu
  ignores the request. The panel asks the [current window](#the-current-window) for its menu with
  `Compositor.currentMenu`, which focuses that window first. A press on the panel that took focus
  from that window's menu makes the next such call do nothing, so a panel control that opens the
  menu also closes it.
- **Opening.** `Window.menu` opens an [anchored popup](#anchored-popups) whose place the compositor
  chooses: its top left corner at the left edge of the caption icon of the window's own tab, and
  at the bottom of the caption, which is the content's top edge. A window with no caption, as a
  fullscreen one or the panel, has its menu at its content's top left corner. A menu the panel
  asked for hangs instead from the bottom of the panel, at the left edge the panel gave; only that
  menu does, and a press on the caption icon or Super+M puts the next one back under the icon. Placement is
  otherwise a popup's, below and then above, held inside the output (`popupArea` in
  [popup.h](compositor/popup.h)). A menu takes `setSize`, placed again by the same rule, and every
  arrangement places it again, so it follows its icon when a tab joins or leaves the stack.
- **Everything else is a popup's**: the owner must be focused or own the focused popup and be shown,
  a new interactive popup or menu withdraws the one before, a menu may open popups of its own for
  its submenus, and focus leaving the menu and its popups or an owner that moves, resizes or hides
  withdraws it and posts `close`. An overlay, a menu included, has no menu: `kNoCall`.

The suite's `useMenus` checks placement, resizing, replacing and the refusals. The icon press, the
seat's handling of it and the keys are tested on the build machine (the frame, seat and shortcuts
tests).

## Window commands

A window says what its [commands](../library/ui/commands.md) are with `Window.setCommands`: for
each, an id, a title, the words a search finds it by, the keys that run it as text, whether it can
run now, whether it turns something on and off and is on, and whether as one of a set, whether it
is destructive, and the submenu and group its menu shows it in. Each call replaces the list. The compositor refuses one with too many commands, an id that is not lower-case
letters, digits and hyphens or that repeats, an empty title, text too long or not UTF-8
([window.capnp](compositor/window.capnp) gives the limits), and keeps the list before. The window
answers its own keys; the compositor keeps the list for the desktop to read.

`Compositor.currentCommands` reads the [current window's](#the-current-window) list, with the window
and its program, at once. `Compositor.runCommand` asks that window to run one, which reaches it as
`command` on its input queue, naming the id, ordered with its other input. It refuses a window that
is no longer current, or an id the window did not give, with `kNotFound`, and a command the window
gave as disabled with `kInvalid`. Both need `windows:desktop`. A window whose commands changed since
it said ignores a `command` for one it no longer has or cannot run. The Shell's launcher lists the
current window's commands this way ([launcher.md](../apps/shell/launcher.md#the-current-windows-commands)).

The suite's `useCurrentWindow` gives commands, reads them back, runs one and checks the refusals.

## Automation

A program given `windows:automate` can list the windows and reach a window's controls, which the
window serves itself on a channel the compositor hands both sides; see
[automation](../library/automation/README.md). `Compositor.windows` lists every window but the
trusted window, tooltips and a drag's icon, with its kind, owner, program, title, whether it offers
its controls, and whether it is focused, current and on screen, and waits for a change as
`Compositor.workspaces` does. A window offers its controls by keeping `Window.automation` waiting,
and `Compositor.automate` answers that call with one end of a new channel and the asker with the
other, or keeps the end for the window's next call, up to `window::kMaximumAutomationWaiting` of
them. Nothing passes through the compositor after that.

`Window.automation` is `kNoCall` for the trusted window, so nothing reaches what the
[trusted path](#the-trusted-path) asks, and for a tooltip and a drag's icon, which take no input.
`Compositor.automate` is `kNotFound` for a window it does not list and `kNoCall` for one that has
not offered its controls.

`Compositor.highlight` draws a rectangle of a listed window's content, given in its logical units,
as the [Inspector](../apps/inspector/README.md) shows the control it describes: the selection color
a quarter opaque inside a two-unit rule, as a drop hint is drawn, over every window and under the
cursor, clipped to the window's content and shown only while the window is on screen. It is placed
again with every arrangement, so it follows the window as it moves, scrolls out of view with it and
comes back. There is one at a time; a new one replaces it, and an empty rectangle, the window
going, or the connection that asked for it closing takes it away. The suite's `useAutomation`
checks these calls; how the highlight looks is checked by eye.

### Windows used off screen

A program that shows a person other programs' windows itself, through their controls, as
[`tui`](../apps/tui/README.md) does as text, can keep those windows off the screen meanwhile. There
is no hidden state for a window: the program is lent a [workspace](#workspaces)
(`Compositor.lendWorkspace`), an ordinary one but for three things. It is made after the last when
the first window goes there, and goes when it holds none and is not shown. It is not
[kept](#keeping-workspaces) across a restart. And it ends when the program's connection closes,
however the program ended. So a person finds what is in it among their workspaces, and nothing is
left behind.

- **Windows put aside** (`setAside`) go there with their dialogs, and back when they are asked
  for or the workspace ends: to their tab or area in the workspace they came from, whose stack is
  kept, collapsed, if it was left empty, and fullscreen again if that workspace is hidden. One a
  person has moved since stays where they put it. The focus stays where it was, as in the terminal
  `tui` runs in, which the caller cannot put aside.
- **Windows opened through the program** open there as tabs, whatever they asked for or their
  application remembers, without the focus: those of an application opened with
  [`behind`](open.md), those a program opens while the caller says it shows a window of it
  (`useWindow`), and those of what that program has the Open service open, as Files does a file.
  When the workspace ends they join the workspace shown, behind the tab shown there. One closed
  there leaves nothing for its application to go back to.
- **The window used** counts as shown for its [program's band](#program-bands).

A person deleting the workspace ends it the same way, and the program is lent another when it next
needs one. If there are already as many workspaces as there may be, windows open where they would
have, behind. `Compositor.windows` says which workspace holds each window and which are in the
caller's own.

`Workspaces::lend`, `setAside`, `bringBack`, `openAside` and `reclaim` decide where windows go,
tested on the build machine; the suite's `useAutomation` checks the calls, and that a connection
closing and `tui` ending put a window back.

## Screenshots

`Compositor.screenshot` answers with a picture of what the screen shows, for a program given
`windows:screenshots`, which only the Shell is and no bundle may be. The
[Shell](../apps/shell/README.md#screenshots) asks for one when it hears Super+Alt+1, 2 or 3, and
saves it. The call says what the picture is of:

- **The screen** is the whole of the current output.
- **The window** is the one whose frame is active, so the window a focused popup or menu belongs to,
  or the [current window](#the-current-window) while the panel or the launcher has focus. It comes
  with its frame and what it has open: dialogs, popups and menus. The picture is as large as they
  reach on its output, shows them whatever covers them, and is clear around them, without shadows.
- **A selection** is a rectangle of one output that a person draws with the pointer, and the call
  waits for it. The screen goes on changing beneath a shade that leaves out what is selected, the
  cursor is a crosshair, and no window hears the pointer (`Seat::withholdPointer`). Dragging with
  the left button selects, as far as the edges of the output it was pressed on
  ([selection.h](compositor/selection.h), tested on the build machine), and letting go takes the
  picture. Escape, another button, or letting go where it was pressed cancels it, failing the call
  with `kInterrupted`. So does anything that would leave the wrong thing selected, or keep the
  screen from being pictured: a change to the outputs, the session locking, the screen going dark,
  or a trusted window opening. A selection ends a window's [pointer
  capture](#relative-pointer-capture), and cannot start while a button is held.

No picture has the cursor, notifications, the guide to the keys, keyboard hints, a drag's icon, or
what the compositor itself draws over the windows, and a window on its way out is not in one. Every
pixel is opaque but around a window. There is no picture of a locked session, of a
[trusted window](#the-trusted-path) or of anything while one is open, or of a dark output:
`kNotReady`.

The pixels are in the space the output [prefers](#window-colors), which the answer describes, so a
wide display's colors are kept and [night light](color.md#night-light) is not in them, and in ordinary
range on an output lit in [HDR](color.md#hdr-displays) too. They are drawn
for the picture rather than read back from the display, by `Scene::paintStill`: on the CPU into the
answer's memory, or on the GPU into an image then copied there. The memory, which is charged to the
caller, is made [beside composition](#work-beside-composition), and the picture is of the screen as it
is once the memory is there. The compositor goes on drawing frames while the GPU draws the picture,
asking every millisecond whether it has finished. After five seconds the call fails.

The suite's `useScreenshots` checks the pictures of the screen and of a window, who may take one, one
selection at a time, and that a trusted window ends a selection and allows no picture. Reading a
picture back without waiting is checked by its `Graphite`, on a machine with a Vulkan device. What is in a
picture and how a selection is drawn are tested on the build machine by `compositing`, and the
pointer being withheld by `input routing`.

## Items on the bar

The compositor carries installed applications' [bar items](../library/bar/README.md#items-of-applications)
to the desktop, since a bundle provides no service the Shell could open. `Compositor.addBarItem`
takes the end of a channel the caller serves BarItem on and needs `windows:bar`, which a bundle may
declare. An item can be for a [launch entry](open.md#kept-entries) the application keeps, whose name
and icon it then has. The compositor holds each until the desktop takes it with `Compositor.nextBarItem`, which
needs `windows:desktop` and answers with the item, the application as the Loader names it and the
session of the program that put it there, so the Shell knows whose it is from the compositor rather
than from the item, and can let that program [come forward](#activation) when a person chooses one
of its actions. At most 16 wait to be taken; another is refused with kOutOfBounds. One `nextBarItem`
call waits at a time.

## The guide to the keys

Holding a Super key alone asks for a guide to the keys that apply: those of the focused window's
commands, and the compositor's own. Once a Super key has been held 750 ms (`kGuideDelay` in
[compositor.cpp](compositor/compositor.cpp)) with no other key pressed since the first went down,
Shift and Control included, the panel hears `guide`; letting go of Super, or pressing any other key
with it, as a shortcut does, sends `guideEnd`. A Super key that reached a window during
[keyboard capture](#keyboard-capture) asks for nothing (`Shortcuts::alone` in
[shortcuts.h](compositor/shortcuts.h), tested on the build machine).

The panel draws the guide. `Compositor.currentCommands` gives it the current window's
[commands](#window-commands), and `Compositor.desktopKeys` the compositor's keys, each with what it
does, in the order the guide shows them: one entry stands for keys that do the same to different
places, as Super and an arrow or a digit, or the same both ways, as Super+Page Down and Up. They are
written from the compositor's own bindings, so the guide cannot list a key the compositor does not
answer. The Shell's guide is described in [apps/shell/README.md](../apps/shell/README.md#the-guide-to-the-keys).

## HUD surfaces

`Window.hud` opens a HUD surface of the panel: an overlay with no frame for the desktop's own
transient windows, the [launcher](../apps/shell/launcher.md), volume and brightness
notifications, and the [toast](status.md#the-toast). Only the panel may open one; any other window gets `kNoCall`.

- **Placement is the compositor's.** The client gives a content size and a placement:
  `launcher`, centered across with its top edge a fifth of the way down and below the panel, so a
  list that grows or shrinks keeps its top, and one too tall for the room below is shortened to end
  eight units above the bottom, as long as that leaves it a third of the output's height;
  `notification`, eight units in from the right edge and under the panel; or `caret`, below. `toast` goes where a
  notification does, and so does `lockedToast`, which shows only while the session is
  [locked](#the-locked-session). Each is held inside the output, moved up before it is shrunk
  (`hudArea` in [popup.h](compositor/popup.h), tested on the build machine). `setSize` changes
  the size and places it again by the same rule; `setGeometry` is `kNoCall`. Every arrangement
  places them again, so a fullscreen window hiding the panel moves a notification to the top.
- **Or over a window.** `over` lays it over the content of a window `Compositor.windows` lists, at
  that window's size rather than the one given, which `setSize` leaves as it is, for
  [keyboard hints](../apps/shell/README.md#keyboard-hints). Every arrangement places it again over
  the window, and it is sent `close` once the window goes or leaves the screen. A window not listed
  or not on screen is `kNotFound`.
- **Or beside the caret.** `caret` puts it four units below the [caret](#the-caret) of the
  [current window](#the-current-window), or above it where below has no room, starting at the caret
  across and shortened if neither side has room for it (`caretArea` in
  [popup.h](compositor/popup.h)). It goes where `launcher` does if that window has no caret in view
  or is on another output. It keeps the place it opened at while the caret moves.
- **Above everything.** HUD surfaces belong to no workspace, a fullscreen window does not hide
  them, and they are drawn and pointed at above other overlays.
- **Interactive** ones take keyboard focus as they open, whether or not the panel has it, without
  leaving fullscreen, except a toast, which appears unasked and takes the pointer but not focus, even
  when it is pressed: the panel gives it focus with `Window.activate`, which is `kNotReady` while the
  session is locked or a trusted window is open. When one closes with focus, focus goes back to the window that had it
  when it opened, if that is still open and shown; otherwise the usual successor rule applies.
  Dismissal is the client's, as for an independently positioned overlay: it is told `unfocused`
  when a press elsewhere or a workspace change moves focus.
- **Borrowing the keyboard.** An interactive one beside the caret types into the window it opened
  over, which is not told that it lost the focus: it hears the keys it holds let go of, its caption
  stays active, and a field being edited in it goes on being edited. It gets the keyboard back
  without an event, and hears `unfocused` only if another window takes the focus instead. Until then
  keys, the [clipboard](#clipboard) and captures are the surface's, as with any other. The surface is
  sent `close` once the window goes or leaves the screen. `Seat::lender` in
  [seat.h](compositor/seat.h) is that window, tested on the build machine.
- **Passive** ones are outside the seat, like [tooltips](#anchored-popups): pointer input and
  focus pass through them.
- **They close with the panel**, which sends each `close`.

They count against the overlay limit. The suite's `useHud` checks who may open one, placement,
resizing, focus taken and given back, focus left alone by a passive surface and by a toast until it is
activated, and closing with the panel, and `useInsertedText` one beside the caret.

## The trusted path

A trusted window is the surface on which the system asks a person something only they may answer,
as the [review sheet](../security.md#the-review-sheet) asks whether an application may do what it
declares: the [trusted path](../security.md#policy-and-the-trusted-path). `createWindow` makes one
with the `trusted` role, which only a program given `windows:trusted` may ask for, and only one is
open at a time; a second is `kBusy`. The same scope lets it wait until a person is at the window it has
[something to ask](status.md#what-the-desktop-asks) for.

- **Placed by the compositor.** It is undecorated, so its client draws its own border and title,
  and centered on the output at the size `setSize` asks for, shrunk to fit (`trustedArea` in
  [popup.h](compositor/popup.h)). `setGeometry` is `kNoCall`. It is in no workspace, a fullscreen
  window does not hide it, and it has no dialogs, popups or capture.
- **Above everything.** It is drawn and pointed at above every other window, HUD surfaces included,
  over a shade across the whole output. The shade is drawn with or without effects; no client's
  window can draw outside itself, so a program can imitate the sheet but not what surrounds it.
- **Modal to everything.** While it is open, every other window is modal to it, as to a
  [dialog](#dialogs): a press anywhere else focuses it and reaches no one, a window opened meanwhile
  does not take focus, and pointer and keyboard capture end and cannot start. The compositor's
  shortcuts still work, so Super+Q closes it, which its client takes as a refusal.
- **Input waits.** A program can make one open under the pointer or while a person is typing, by
  asking for something that needs one, and have a click or key meant for itself answer it. So no key
  or button reaches it until it has been on screen for half a second, counted from the pass that
  first drew it, and a key's repeats and release, or a button's release, reach it only if its press
  did ([trusted.h](compositor/trusted.h), tested on the build machine).
- **Focus goes back** when it closes to the window that had it, as an interactive HUD surface's
  does.

No [screenshot](#screenshots) is taken while one is open, and it cannot offer its controls to
[automation](#automation). [Text is not inserted](#inserted-text) into any window meanwhile, and
there is no other synthesized input.
The suite's `useTrusted` checks the refusals, placement, modality and focus.

## The locked session

While the session is locked, every window but the lock screen is hidden from every output, which
shows its wallpaper, except a toast the panel made for it ([`lockedToast`](#hud-surfaces)), which lies
over the lock screen and never has the keyboard: each hears `hidden`, its buffers are not drawn, and the pointer cannot reach
it. Keyboard focus goes to the lock screen, the keys and buttons that reach it wait as a trusted
window's do, and the compositor's shortcuts do nothing; the volume, brightness and media keys still
work.
Pointer and keyboard capture end, and a drag is cancelled. Unlocking shows every window again and
gives focus back to the window that had it, if it is still open.

Super+L locks the session, and so does `Compositor.lock`; only `Compositor.unlock` unlocks it, so
it stays locked, covered, while no lock screen is open. `Compositor.locked` answers whether it is
and waits for a change, as `brightness` does, which the Power service follows too, so
`windows:desktop` is enough for it. The other two calls, and a window with the `lock` role, need
`windows:lock`: a lock window is placed, drawn and given input as a trusted window is, one at
a time, and is hidden while the session is not locked, when it takes no focus. A trusted window
open when the session locks is hidden with the rest. The [Lock service](lock.md) draws the lock
screen and asks for the password; the suite's `useLockedSession` checks the hiding, focus and
refusals.

## Program bands

The compositor gives each program with a window a [band](../kernel/memory/memory.md#process-bands),
which orders what the kernel takes memory from first ([bands.h](compositor/bands.h)): focused for
the program whose window has the keyboard focus, visible for one showing a window, background for
one whose windows are all hidden, and long hidden once none has shown for five minutes. A window
shows when it is on a workspace a display in use shows, the tab its stack shows, and not behind a
fullscreen window, or when a program shows it to a person [itself](#windows-used-off-screen). While
the session is locked only the lock screen shows, so every other program is background, and long
hidden after five minutes. A program whose last window closes has its band taken back. The band goes
to the process the program's windows are charged to, through `processSetBand` with the
`rank-processes` system right. The policy is tested on the build machine as `program bands`, and the
suite's `useProcessBands` checks that a focused window ranks its program focused.

## Limits

Displays are arranged with the pointer on Settings' Display page only; the keyboard
does not move them. On the GPU path there are no overlay
planes or render thread; see [Backends](#backends). [window-management-proposal.md](window-management-proposal.md) proposes what window management
does next.

## Validation

The compositor's rules have host tests: `compositing` (the Scene), `window placement`, `floating
windows`, `workspaces`, `window frames`, `input routing` (the Seat), `idle blanking`, `media key
routing`, `touchpad gestures`, `workspace swipes`, `GPU pass pacing`, `display cursor`, `smoked
glass`, `brightness`, `window shortcuts` and `screenshot selection`, run with `meson test -C
build/aarch64 <name> --print-errorlogs`. The Scene's tests compare scaled partial composition, with
padded strides, against full redraws, and incremental effect damage against full redraws at scales
120, 180 and 240: screen-edge shadows, window fades, closure during an entrance, interrupted hint
and focus motion, pending and visible nested dialogs, attention pulses, drop confirmations, CPU
fallback, workspace slides (fixed global surfaces and cursor, live destination commits, independent
outgoing images, retargeting both ways, cleanup) and swipes, glass (over glass, moved, and over what
changes), closing fades (retained buffer lifetime, identifier reuse, order around surviving windows)
and layout motion (unstretched buffers, retargeting, landing without ease or effects, decorated
tiles). These draw on raster canvases. The suite's [Graphite test](../apps/testsuite/graphite.cpp)
compares the shadow filters, smoked glass, blended caption backgrounds, workspace snapshots and
interrupted slides on Vulkan with CPU drawing wherever a Vulkan device is available, including image
lifetime after the Scene, the caption cache and the capture surfaces are destroyed.

On the target, the suite runs the window service against controlled presentation completion
to check pending commits, protected releases, repeated configuration changes and shutdown,
and compares the Terminal's edits during presentation, scrolling and cursor restoration
against a full redraw at scales 120, 150, 180 and 240. The demo checks pause, resize and close
while presentation is pending; see [its tests](../apps/ui-demo/README.md#tests). Tests named in
the sections above cover the rest.

Runs: on 2026-09-10 the suite passed with `tools/run.py test aarch64 --headless` and its
`x86_64` counterpart, with and without `--hardware`, at scales 240 and 180; on 2026-10-03 the
host tests named above and both headless suites passed, and Vulkan offscreen drawing was
checked with `tools/run.py test aarch64 --headless --graphics vulkan` through UTM's Venus
device. GPU composition on the AMD laptop was measured on 2026-09-30 (see
[Composition on the laptop](#composition-on-the-laptop)), before the desktop effects.

### Work beside composition

Input, layout, the windows' calls and composition share one thread, so anything that keeps it for
long delays the next frame of every window. What could is given to one of three
[workers](../library/executor.md#workers), and the thread goes on meanwhile:

| Worker | Work |
| --- | --- |
| `files` | Reading and writing the [workspaces](#keeping-workspaces), the [pinned copies](#clipboard-history) and the saved [brightness](#brightness), whose JSON files are each written with an `fsync` |
| `clipboard` | Copying, checking, comparing and summarizing clips past the inline bound, for the [clipboard](#clipboard), its history and [drags](#drag-and-drop) |
| `pictures` | Reading, decoding and scaling the [wallpaper](#the-desktop), making the memory of a [screenshot](#screenshots), and loading the fonts of window titles |

They are apart so that a paste waits for neither the disk nor a picture. The [application
catalog](../apps/shell/launcher.md#application-catalog) is read again on a worker of its watcher's.

A caption shows a window's new title at once when the caption font has all its characters
(`Text::covers`). For any other the caption keeps the title before it, or none in a new window, until
a worker has drawn the title once where nobody sees it, since finding a font with a character opens
each installed font in turn. The characters the caption font has are loaded the same way as the
compositor starts.

A handler that waits for a worker can find its window gone, since a window goes as its channel closes
whether or not a call on it is waiting; see `WindowService::life_`.

The longest the thread was kept by each of these, with the work on it and on a worker, measured
2026-12-19 by timing every turn of the executor over 3 ms in a build made for that, under
`tools/run.py test x86_64 --headless` with KVM on a Core i9-9980XE, composing 1280 by 960 pixels on
the CPU:

| Work | On the thread | On a worker |
| --- | --- | --- |
| Checking a copy of 5,000 files, then refused ([why](#files-cut-and-copied)) | 7,008 ms | under 3 ms |
| Setting a wallpaper of 24 megapixels | 383 ms | 7 ms, a frame |
| Copying 64 MB | 322 ms | under 3 ms |
| The first title in Japanese | 159 ms | under 3 ms |
| Pinning a copy of 15 MB | 103 ms | under 3 ms |
| The first frame of the first window | 90 ms | 9 ms, a frame |
| Reading 64 MB back | 52 ms | under 3 ms |

Still on the thread, and so able to delay a frame:

- Drawing: each frame composed on the CPU, and a screenshot there, which costs about what a frame of
  the whole screen does. On the GPU a screenshot's pixels are copied out on the thread once the GPU
  has finished.
- The first frame that shows a new wallpaper on the GPU, which uploads the picture.
- Opening the GPU again after it has failed, changing the caption font, and reading a display's color
  profile or a program's icon for the first time.

None of those on the GPU has been measured.

### Measuring composition

The Compositor records each output's last 1024 composition passes that drew something: when
each began, how long drawing the damage took (recording it, on the GPU), how long presenting it
took (the pass's one `Output.flush` round trip on the CPU, and until the image was on the screen
on the GPU), how many rectangles and pixels it covered, and on the GPU how long the GPU took to
draw it. `Compositor.passes(since, output)` returns an output's after a sequence number, which
each output counts on its own, and the primary output's unless `output` names another.
`Compositor.redraw` damages the whole screen and answers once the pass that drew it has
presented it.

`passes [-o output] [seconds]` ([passes.cpp](../apps/displays/passes.cpp)) watches them on the
machine, for ten seconds unless told otherwise: the outputs, then a line a second with how many
passes ran, how many showed a buffer as it is or missed their refresh, the pixels they drew and
their recording, GPU and presenting times, then the spread of each over the whole watch and of
the time between passes' starts. A pass that drew nothing is not recorded, so a window whose commits change
nothing on the screen, such as a tab the compositor holds back behind another (see
[Layout and decorations](#layout-and-decorations)), makes no lines; `hey` lists which windows
it counts as hidden.

The suite's `measureComposition`, which runs only when the boot command line has
`measure=composition` (`tools/run.py test <arch> --command-line measure=composition`), opens a window and commits 60 frames each of three
changes: its whole content, a band one line of text tall, and a 32-pixel square. It then
redraws the whole screen 60 times and runs `ui-demo` for 120 frames in a tab in front
of the window. Finally it draws an overlay once, lets its entrance settle, and moves
its retained buffer 60 times, with a 16,667 us pause after each geometry reply. This
exercises shadows and movement damage without repainting client content. The requested
size is 400 by 300 logical units, clamped to the display; CPU composition runs the same
workload with effects disabled. For each workload it logs pass recording, presentation, the
rectangles and pixels presented, GPU drawing where available, and call response times. Geometry replies acknowledge
placement rather than presentation, so their count need not equal the number of passes.
The workload fails if moving the shown overlay produces no composition passes.
While `ui-demo` animates, it also times `Compositor.passes` calls that ask for nothing,
one after another. That is how late the compositor answers input or a commit while
something animates.
Anything else drawn meanwhile, such as the cursor, is counted with them.

### Presentation under QEMU

Presenting on the CPU path, from `tools/run.py test aarch64 --headless --command-line
measure=composition` (virtio-gpu, 2560x1920, TCG on QEMU 11.1.1) and the same on x86_64
with `--hardware` (the firmware framebuffer over QEMU's standard VGA, 3840x2160), on an
M1 Pro MacBook Pro, 2026-10-09. Medians of `presentMicroseconds` from two runs on
aarch64 and one on x86_64, flushing each rectangle with a `Output.flush` of its own and
flushing them all with one, as the compositor does.
The moving overlay is the only workload whose passes present two rectangles; every
other pass presents one.

| Workload | aarch64, a flush each | aarch64, one flush | x86_64 firmware, a flush each | x86_64 firmware, one flush |
| --- | ---: | ---: | ---: | ---: |
| A line of text | 695, 1,008 us | 569, 551 us | 1,209 us | 1,195 us |
| A 32-pixel square | 656, 862 us | 604, 519 us | 415 us | 385 us |
| The whole screen | 1,366, 1,839 us | 1,279, 1,232 us | 47,233 us | 47,457 us |
| A moving overlay, 2 rectangles | 1,971, 1,916 us | 1,309, 1,300 us | 6,772 us | 6,333 us |

On virtio-gpu, a flush queues every rectangle's transfer and then its flush, three
commands outstanding at once, so a one-rectangle pass waits for the device once rather
than twice, and a two-rectangle pass saves a compositor round trip as well. On the
firmware framebuffer, the copy into write-combining memory dominates, and the list
saves only the second round trip. The host was busy during some runs, which is why
both are given twice on aarch64.

### Composition on the laptop

`measureComposition` in the x86_64 test build on the HP EliteBook 745 G6 (Ryzen with Vega 8,
1920x1080 at a scale of 240/120, the suite's window and the Terminal each 948x1028 side by
side, graphics clock at the 200 MHz the SMU keeps for this load), from kept logs of
2026-09-30: the CPU columns from a run before the GPU backend existed, and the GPU columns
from the last run of the day. Medians:

| Workload | Pixels | CPU: drawing | CPU: answered | GPU: recording | GPU: on the GPU | GPU: answered |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| The whole window | 974,544 | 1,083 us | 2,242 us | 133 us | 1,247 us | 15,838 us |
| A line of text | 37,920 (GPU: 75,840) | 71 us | 195 us | 177 us | 237 us | 15,841 us |
| A 32-pixel square | 1,024 (GPU: 2,048) | 41 us | 144 us | 176 us | 155 us | 15,841 us |
| The whole screen | 2,073,600 | 2,335 us | 3,814 us | 1,058 us | 2,227 us | 16,633 us |

On the GPU a line or square draws twice its pixels, once where it changed and once as the
other swapchain image's catch-up. A whole-screen redraw costs the compositor 1.1 ms of CPU
time on the GPU path against 3.8 ms on the CPU path. In that build commits on the GPU were
answered once their frame was on the screen, about a frame; see [Backends](#backends) for when
they are answered. While `ui-demo` animated, the compositor
answered calls after a median of 32 us (at most 2.7 ms).

The whole-screen CPU figure fills the desktop only where no window is, and draws each
caption's gradient once and copies it; filling the whole desktop and drawing every gradient
took 6.3 ms.
The whole-screen GPU figure is with paths drawn from an atlas
(`VulkanContext::Paths::kAtlas`). With Graphite's default multisampling, a pass that drew
the frames' icons and the cursor rendered the whole screen multisampled and took the GPU
20.7 ms.

The suite's shared image check drew a 1920x1080 shared image, linear in write-back system
memory, over a full-screen surface in a median of 1,770 us on the GPU, against 1,549 us for
the same pixels from a texture Graphite made. Sampling in place costs about 14% more and
saves copying every commit, which is why window buffers are shared images.
