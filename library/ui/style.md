# Visual style

This is the agreed look for DesktopOS controls and window frames. The toolkit
([paint.cpp](paint.cpp)) and the compositor's frames ([frame.cpp](../../services/compositor/frame.cpp))
draw it; [Implementation gaps](#implementation-gaps) lists the remaining differences.

The starting point is Windows 2000's scheme and metrics, with Office 2000's behavior under the
pointer and Encarta 96's scroll bar. Everything is drawn from lines, fills and vector paths, so it
scales with the display.

Colors and fonts are settings in the `system.appearance` domain, whose schema is
[appearance.json](appearance.json). The colors are a [scheme](#schemes)'s, and this document names
them by their key within one (`face`, `hud.rule`); the schema holds Standard's. The domain also
holds the desktop's [wallpaper](../../services/windows.md#the-desktop).

## Principles

- **Flat at rest, raised under the pointer.** A control at rest has at most a one-unit rule. Under
  the pointer it raises by one unit, and pressed it sinks by one. Nothing moves or changes size,
  except that a pressed control's contents shift one unit down and right.
- **Fill says what a control is.** `window` (white) takes typing or a choice; `face` (gray) is
  pressed.
- **Flat color.** Gradients are used for title bars and the color picker's spectrum and hue strip.
- **Crisp edges, smooth glyphs.** Axis-aligned fills and outlines snap to device pixels.
  One-unit rules use the nearest whole pixel width, at least one pixel, shared by controls and
  frames. Every side of an outline uses that width; see
  [pixel alignment](../drawing/README.md#pixel-alignment). The straight edges of icons are
  [fitted](../drawing/README.md#fitted-icons) to pixels too; their curves and slopes, and arrows, are
  antialiased.
- **Compact metrics, one grid.** Buttons, fields and icon cells are 22 units tall; check and radio rows
  are 18. Spacing is 4 between related controls
  and 8 for margins and between groups. These are the metrics for Noto Sans at 12 units; the
  heights that hold text grow with a larger font ([type](#type)), the default included.
- **State isn't color alone.** Focus is a one-unit rule in a color of its own, a latched button is
  sunken, and a selection turns gray when its window loses focus.

## Edges

Every control's outline is one of these, drawn inside its bounds.

| Edge | Top and left | Bottom and right |
|---|---|---|
| Rule | `shadow` | `shadow` |
| Raise | `highlight` | `raiseShadow` |
| Sink | `raiseShadow` | `highlight` |
| Etched line | `shadow` | `highlight` |

A raise or sink is one logical unit, with the pixel width above. The Windows 2000 two-unit bevel
is not used.

## Type

The defaults use Noto Sans at 13 units for window text (`fonts.ui`) and the same face and size in
bold for title bars (`fonts.caption`). The two settings can be customized independently. Single-line text is
centered in its row. The Terminal draws its cells in JetBrainsMono Nerd Font Mono at 13 units
(`fonts.monospace`).

The metrics in this document fit Noto Sans at 12 units, whose ascent and descent span 16.3 units;
at the default 13 units they grow by one, so controls are 23 units tall and list and check rows
19.
A UI font whose span is taller grows every height that holds a line of text by the difference,
rounded to whole units (`Faces::growth`): a label's or paragraph's line, a list, check, table,
drop-down or menu row, a push button, field, combo box, spin box or horizontal trackbar, a tab
strip, a table's header, a status bar, the launcher's rows and the panel, and so the dialogs and
popups sized to hold them. Icons, rules, indicators, gaps and margins keep their sizes, and
pictures and marks are centered in the taller rows. A font no taller grows nothing. Noto Sans grows
them by 1 at 13 units, 3 at 14, 5 at 16 and 16 at 24, the same at every scale, since text is sized
exactly. The title bar does not grow; `fonts.caption` is held to what fits it.

Section headings use the UI family and size in bold, with regular text as a fallback. Settings
reserves a 26-unit heading row, adding space above and below the ink between groups. Supporting
labels use `secondaryText`; status messages use normal text. Numbers that line up in a column or
change in place, such as file sizes and dates and the clock, use tabular figures. Text baselines and horizontal
centering round once at the UI's device scale.

## Controls

Sizes are logical units at 1×.

**Push button.** 22 tall, at least 72 wide, label centered with 8 either side. At rest a rule;
pointed at, a raise; pressed, a sink. The default button's rule is `darkShadow`, with a raise inside
it when pointed at. Disabled text is `grayText` over a one-unit `highlight` offset, so it reads as
embossed, unless the scheme turns `emboss` off, which draws it flat.

**Toolbar button.** 22 × 22, a 16-unit icon with 3 on every side; with a label, 3 before the icon, 4
between and 5 after. No edge at rest; raise pointed at; sink pressed. A latched button is sunken on
`latched`. Pointed at, it keeps the sink and shows `face` instead, and nothing else changes. A split
button's two halves raise together; the arrow half is 11 wide with a 7 × 4 arrow.

**Field.** 22 tall: a two-unit ring of `face` around an 18-unit `window` field, so at rest no rule
shows unless the scheme sets `fieldRule`, which rules the ring's outer unit. Pointed at or focused,
that unit becomes a sink. Text starts 4 in from the outer edge.

**Combo box.** A field whose drop button is 11 × 18, flush with the field's right edge and its full
height. At rest the button is `face` with a one-unit `window` edge. Pointed at, that edge becomes a
raise; while the list is open, a sink. The arrow is a smooth 7 × 4 triangle, 2 in from each side
and 7 from top and bottom. The list opens below with a one-unit black rule and 18-unit rows.

**Color picker.** A 22-unit swatch button beside a hex field. The button has a rule at rest,
raises under the pointer and sinks while its panel is open. Keyboard focus is inside its
outline. The panel draws a saturation/brightness spectrum and a hue strip; fixed
black and white markers remain visible against the chosen colors. See
[color picking](README.md#color-picking) for interaction and window constraints.

**Spin box.** A field with two 11 × 9 buttons stacked at its right, drawn like the combo's button,
with 5 × 3 arrows 3 in on every side.

**Check box and radio button.** 14 units on 18-unit rows, label 6 after. `window` with a rule; the
rule is `pointedRule` under the pointer, and the fill is `face` while pressed. The tick is 8 × 8, 3
in; the radio dot is 6, 4 in. Mixed checkboxes show an 8 × 2 horizontal mark.
Disabled indicators use `face` with gray marks and text; keyboard focus surrounds the label.

**Scroll bar.** 15 wide, in `latched`. Each end has a 15 × 16 arrow area holding a 13 × 14
button in `face`, inset one unit so the channel shows around it. The button's arrow is a smooth
block arrow, 7 × 7: a 7 × 4 head over a 3 × 3 stem, 3 in from the sides and ends. The thumb is
inset one unit from each side, 13 wide, in `scrollThumb`; its length is the visible fraction of
the content, at least 8. While the pointer is anywhere on the bar, both buttons raise and the thumb
turns `scrollThumbPointed`. A pressed arrow sinks while the pointer is over it, and repeats after
400 ms and every 50 ms after that. A press in the channel pages the same way, until the thumb
reaches the pointer.

**Trackbar.** A four-unit sunken channel in `latched`, 2 in from either end as a field's white is,
and an 11 × 17 pointed thumb, with a rule at rest and a raise when pointed at. Ticks fall on the thumb's center column.

**Group box.** A rule, with its legend on the top edge. Legend text and contents both start 8 in;
contents start 4 below the legend's line.

**Menu bar.** 20 tall, items 18 tall with 6 either side of the label. Pointed at, an item raises;
while its menu is open, it sinks.

**Menu.** A one-unit rule, 2 units of padding and 22-unit rows. A 22-unit gutter reserves
space for a tick or radio mark. Labels start at its right edge; shortcut text is right-aligned,
4 units from the row's right edge, with at least 20 units between it and the label. Highlighted
rows use `selection` and `selectionText`, including the mark. Separators use a one-unit `shadow`
rule in an 8-unit row. Menu icons and submenu arrows remain proposals.

**List view.** Header 20 tall, its items raising when pointed at and sinking while pressed, with a
one-unit rule between them at rest; the sorted column's title is followed by a 7 × 4 arrow, up for
ascending and down for descending. Rows 18 tall with a 16-unit icon
4 in; the Name header's text also starts 4 in. A selected row is `selectionRow` with its label on
`selection`; in an unfocused window, `inactiveSelectionRow` with its label on `face`.

**List box.** A list view with no header, in the same 18-unit rows. Its selected row is tinted as a
list view's is.

**Toolbar strip.** 26 tall, holding 22-unit controls with 2 above and below. A grip (3 × 18,
raised) starts it; separators are 2 × 18 etched lines with 3 either side.

**Status bar.** 22 tall, along the window's bottom edge, with an etched line across its top. Cells
start 4 in, divided by 14-unit etched lines with 4 either side.

**Notice.** A raise around an 8-unit margin, as wide as the window's contents and above its status
line. Its buttons are at its right, and an etched line divides its parts.

**Tab control.** Tabs 19 tall standing on the page, as wide as their titles and 6 either side, at
least 40, each with a highlight up its left and across its top and a `raiseShadow` down its right,
the unit at each top corner cut away. The chosen tab is 2 wider either side and 2 taller, its title
a unit higher, and has no edge along its bottom, so it opens onto the page; focus is inside it. The page has a raise and keeps an 8-unit margin.

**Graph.** A sunken `window` field ruled in `latched`, four rows by default and a column every ten
samples. A series is a one-unit antialiased line in its color, the selection's by default, over the
same color at about a third of its opacity, filled to the bottom or the series it is stacked on.

**Meter.** A sunken `window` bar 14 tall filled from the left in the selection color, as Windows
2000's smooth progress bar is, but on the field color rather than the face.

**Etched line.** Two units: `shadow` over `highlight`, dividing a window's parts, as above a
dialog's buttons.

**Focus.** A one-unit rule in `pointedRule`, 3 in on a push button, 2 in on a toolbar button, and
around the label on a check box or radio button. Controls draw it with `Painter::focus`, which
draws the [HUD's](#hud-surfaces) instead in a flat palette.

## Windows and the panel

A window's border is 3 units, rounded outward as one extent, with a rule at the outside. The title
bar is 20 tall: a 16-unit icon 2 in
and centered, the title in `fonts.caption`, and 16 × 14 caption buttons drawn like push buttons.
Close sits 2 from the right edge, then Fullscreen and Float to its left with 2-unit gaps. Close has
an 8 × 8 glyph; Fullscreen has a 10 × 10 glyph of four arrows pointing outward diagonally; Float has
a 10 × 10 glyph of one window lifted over another. A floating window's Float is latched, as a latched
toolbar button is. A dialog has only Close. A tab too narrow for every button drops Float, then
Fullscreen. The bar is a
gradient from `caption.activeStart` to `caption.activeEnd`, or the inactive pair when the window is
unfocused.
Unless a scheme sets them, the active gradient runs from its accent to a lighter tone of it, with
white text, and the inactive one is Standard's dark text over light grays.
Neighboring tiles share one splitter rather than each drawing a border: 3 units of the face with a
one-unit `shadow` rule down the middle, the same weight as the rule at the screen's edge. The rules
of the splitters meet in a T where three tiles meet, and a cross where four do. Either side of the
rule drags the divider.

A stack of windows divides the title bar evenly into tabs, each with its own icon, title and caption
buttons. The tab shown is the gradient; the others are the face inside a one-unit `shadow` rule, as a
control at rest, with their titles in `text`.

The panel is 29 tall: 22-unit controls with 3 above and below, and a one-unit rule under them in
`hud.rule`. It is drawn in the [HUD look](#hud-surfaces), as are the menus, sliders and
tooltips it opens; its dialogs are framed and classic.

With GPU composition, floating surfaces have soft shadows, windows, popups and dialogs fade in and
out, and placement hints ease between targets and briefly confirm a drop. Caption focus
colors ease between states, and a visible dialog dims its parent and highlights its own frame
when the blocked parent is pressed. The frame and control metrics stay fixed.
See [GPU desktop effects](../../services/windows.md#gpu-desktop-effects) for their timing,
ownership and CPU behavior.

## HUD surfaces

The desktop's own surfaces are the one deliberate departure from the classic look: the panel and
the menus, sliders and tooltips it opens, the launcher and the volume and brightness notifications,
which are [HUD surfaces](../../services/windows.md#hud-surfaces), windows' menus, and the [lock
screen](../../services/lock.md#the-lock-screen). They are dark,
translucent and without frame or title bar, so they read as the desktop's own rather than an
application's. Their colors are a scheme's `hud`: a background covering part of what is beneath,
and opaque text, secondary text, search field, selection and rules. `ui::hudColors` makes their
palette for one of three kinds of surface:

- **The bar** covers `hud.opacity` percent, 88 by default, and rules its own bottom edge. It
  sits over the wallpaper or a window's title bar, rarely over text.
- **What opens over windows**, the launcher, the bar's menus and sliders, the key guide,
  notifications, windows' menus and the lock screen, covers `hud.popupOpacity` percent, 95 by
  default, so the text of a window beneath does not ghost through its rows, and has a one-unit
  `hud.rule` outline (`Colors::outline`), so it has an edge over a dark window. `ui::paint` draws
  the outline around the window's edge, over what its tree draws.
- **A panel within a window** ([`ui::hud`](README.md#layers)), as a film's controls are over the
  film, covers `hud.panelOpacity` percent, 75 by default, so more of the picture beneath shows
  through, and draws its own face and one-unit rule.

With GPU composition the first two are smoked glass: what is beneath them is blurred and darkened
([smoked glass](../../services/windows.md#smoked-glass)), so nothing ghosts through however little
they cover, and they cover `hud.glassOpacity` percent, 75 by default, or their own opacity where
that is less. At 100 percent they are not glass, and neither is a surface whose own opacity is 100,
as High Contrast's are. The palette names the glass as `Colors::backdrop`, with the plain color that
makes up the difference between the two opacities where the compositor draws no glass.

The palette's `Colors::faceOpacity` carries the opacity to the UI host, which then draws into
[translucent buffers](../../services/windows.md#translucent-windows), and its `Colors::flat` draws
controls as plates rather than bevels: a push button is a plate in the field color, a toolbar icon
has none at rest, and either is `latched` under the pointer and the selection while held. A latched
toolbar icon (`ui::latch`) is on the selection while it is on. A
trackbar is a `latched` track with a thumb in the secondary text color, brightening to the text
color under the pointer, and a menu's rule is `latched` rather than `shadow`. Keyboard focus is a
one-unit rule in `hud.selection` rather than `pointedRule`: around the whole of a push button or
toolbar icon, and where the classic look puts it on anything else. A graph or meter is a
plain field with no edge, and a graph's series is its line in the text color over a tint of the
selection at about two thirds opacity, as the bar's meters draw it. Only the background
is translucent.

A [launcher](launcher.md), which is what the Shell's launcher and windows' menus are, is a compact
search field over rows 26 tall, 6 below it. A row has a 16-unit picture 10 in from its left, its
name 10 after that, and its detail and a menu's `›` right-aligned 10 in from its right; it is
`selection` while selected and `latched` under the pointer. A row with a second line, as the lock
screen's volumes have, is 42 tall, with the note below the name in the secondary text color. A
toggle's picture is a 14-unit box or
radio button in `hud.field` inside a one-unit `hud.secondaryText` rule, with the check or a 6-unit
dot in the text color while it is on. A separator is a 9-unit row with a one-unit `latched` rule
across it, 10 in from each side. Rows that do not fit have a scroll bar 6 wide, 4 to their right:
a `latched` channel and a thumb at least 16 long in the secondary text color, brightening to the
text color under the pointer or while dragged.

## Schemes

A color scheme is a named set of every color above, and `scheme` in `system.appearance` chooses
the one drawn in. A scheme sets the colors it changes, and each it leaves out is made from its
`accent`, as below, or is Standard's. A person can change a shipped scheme or add one in Settings.

Standard is the Windows 2000 look. The others [appearance.json](appearance.json) ships change the
face, bevels and text with the accent, so each is a look of its own rather than another title bar:
light ones on tinted faces (Glacier, Parchment, Wisteria), dark ones (Ember, Graphite), Ink's black
rules on off-white, and High Contrast, white on black for low vision. Several run their title bars
between two hues. Two settings shape how a scheme draws rather than coloring anything:

- `fieldRule` rules a field, combo box or spin box at rest, where Standard shows only the face
  around it. A scheme whose face and window are alike needs it, as High Contrast's black on black
  does, and Ink uses it for its outlined look.
- `emboss`, on by default, draws disabled text over the highlight. Off, as in High Contrast and
  Ink, disabled text is flat `grayText`, which High Contrast makes green.

The selection and the focused title bar's left end are the accent itself, and these colors, which a
scheme leaves empty unless it sets them, are made from it by `ui::accented`:

| Color | Made as |
|---|---|
| `caption.activeEnd` | the accent, 0.25 lighter |
| `pointedRule` | a mid tone, at about half the accent's chroma |
| `selectionRow` | a tint of `window`, 0.135 from its lightness toward the middle, at a quarter of the accent's chroma |
| `hud.selection` | a mid tone a little more saturated than the accent, for white text on a dark surface |
| `hud.background`, `hud.field`, `hud.rule` | three dark tones, at a fifth of its chroma |

Each keeps the accent's hue at a fixed OKLCH lightness, or for the selection row one a step from the
window's, and the share of its chroma that [appearance.cpp](appearance.cpp) gives, reduced where
sRGB cannot show it. Lightness in OKLCH is perceptual, so every accent gives the contrasts
Standard's navy does, a gray accent gives grays, the selection row is a pale tint behind dark text
on a light window and a shade behind light text on a dark one, and the HUD leans toward the
scheme's hue without leaving near-black. From Standard's navy, the fractions make the Windows 2000
title bar and Office 2000 rule and selection row blues.

Colors a scheme sets are drawn as supplied, so a scheme that changes the face sets the bevels, text
and unfocused title bar to go with it. The `declarative controls` host test
([controls_test.cpp](../../apps/settings/controls_test.cpp)) checks that in each shipped scheme the
text on the window, face and selection rows, secondary text, selected text, both title bars' text
and the HUD's text, over glass with white behind it as well, reach WCAG 2's 4.5:1 contrast for text,
and that disabled text contrasts with the face as much as Standard's does.

## Icons

Icons are drawn straight on, as Windows 2000 and Mac OS 9 drew most of theirs. They use flat fills,
a one-unit outline in a darker shade of each hue, and a light edge top-left. Each size is its own
drawing: 16 units for toolbars, menus and lists, and 32 for icon views. One-unit strokes sit on
half-unit coordinates so they fill whole pixels at 1×. [icons/README.md](../../icons/README.md)
describes the pipeline.

## Implementation gaps

- **Missing controls.** See the [implemented controls](README.md). Group boxes,
  menu bars, submenus and toolbar strips remain future work. The list view's
  ([`ui::table`](README.md#tables)) header items have no grip for resizing them.
- **Trackbar ticks.** Horizontal and vertical trackbars have no ticks, so their thumbs are
  square-ended rather than pointed, as Windows draws a trackbar with ticks on neither side.
  The thumb raises while the pointer is
  anywhere on the trackbar, not only on the thumb.
- **Popups.** A popup does not follow an owner that moves. The compositor nests popups for
  submenus ([anchored popups](../../services/windows.md#anchored-popups)), but the toolkit's
  menus have none yet.
- **Metrics are code.** Sizes stay constants in the toolkit and frame rather than settings, since
  the centering rule above constrains them in pairs that a schema cannot express. Only the UI
  font changes them, by growing the heights that hold text ([type](#type)).
- **Icons.** There are 32-unit drawings of a folder, a page and a share only, and no icons yet for
  menus. Lists have a folder and a page, toolbars back, forward and up arrows and a file browser's
  views, and players the symbols for playing, pausing, previous,
  next, shuffle, repeat, a slide show and entering and leaving full screen.
