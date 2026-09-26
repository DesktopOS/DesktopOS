# Visual style

This is the agreed look for DesktopOS controls and window frames. It is a design: the toolkit
([paint.cpp](paint.cpp)) and the compositor's frames ([frame.cpp](../../services/compositor/frame.cpp))
still draw an earlier version, and [Implementation gaps](#implementation-gaps) lists what separates
them.

The starting point is Windows 2000's scheme and metrics, with Office 2000's behaviour under the
pointer and Encarta 96's scroll bar. Everything is drawn from lines, fills and vector paths, so it
scales with the display.

Colours and fonts are settings in the proposed `system.appearance` domain, whose schema is
[appearance.json](appearance.json). This document names colours by their key there (`colors.face`),
and the schema holds their defaults.

## Principles

- **Flat at rest, raised under the pointer.** A control at rest has at most a one-unit rule. Under
  the pointer it raises by one unit, and pressed it sinks by one. Nothing moves or changes size,
  except that a pressed control's contents shift one unit down and right.
- **Fill says what a control is.** `colors.window` (white) takes typing or a choice;
  `colors.face` (grey) is pressed.
- **Flat colour.** The title bar's left-to-right gradient is the only gradient.
- **Glyphs on whole pixels.** Wherever a glyph is centred, the box's size minus the glyph's is even
  on both axes. Arrows are pixel triangles: 7 × 4 is rows of 7, 5, 3 and 1. Lines are one unit,
  snapped to device pixels at every scale.
- **One height, one grid.** Every control is 22 units tall. Spacing is 4 between related controls
  and 8 for margins and between groups.
- **State isn't colour alone.** Focus is a dotted rectangle, a latched button is sunken, and a
  selection turns grey when its window loses focus.

## Edges

Every control's outline is one of these, drawn inside its bounds.

| Edge | Top and left | Bottom and right |
|---|---|---|
| Rule | `shadow` | `shadow` |
| Raise | `highlight` | `raiseShadow` |
| Sink | `raiseShadow` | `highlight` |
| Etched line | `shadow` | `highlight` |

A raise or sink is one unit. The Windows 2000 two-unit bevel is not used.

## Type

Noto Sans at 12 units for window text (`fonts.ui`). Title bars use the same face and size in bold
(`fonts.caption`), so the title never reads smaller than the text below it. Single-line text is
centred in its row: 22 for controls, 18 for list and check rows.

## Controls

Sizes are logical units at 1×.

**Push button.** 22 tall, at least 72 wide, label centred with 8 either side. At rest a rule;
pointed at, a raise; pressed, a sink. The default button's rule is `darkShadow`, with a raise inside
it when pointed at. Disabled text is `grayText` over a one-unit `highlight` offset.

**Toolbar button.** 22 × 22, a 16-unit icon with 3 on every side; with a label, 3 before the icon, 4
between and 5 after. No edge at rest; raise pointed at; sink pressed. A latched button is sunken on
`latched`. Pointed at, it keeps the sink and shows `face` instead, and nothing else changes. A split
button's two halves raise together; the arrow half is 11 wide with a 7 × 4 arrow.

**Field.** 22 tall: a two-unit ring of `face` around an 18-unit `window` field, so at rest no rule
shows. Pointed at or focused, the ring's outer unit becomes a sink. Text starts 4 in from the outer
edge.

**Combo box.** A field whose drop button is 11 × 18, flush with the field's right edge and its full
height. At rest the button is `face` with a one-unit `window` edge. Pointed at, that edge becomes a
raise; while the list is open, a sink. The 7 × 4 arrow sits 2 in from each side and 7 from top and
bottom. The list opens below with a one-unit black rule and 18-unit rows.

**Spin box.** A field with two 11 × 9 buttons stacked at its right, drawn like the combo's button,
with 5 × 3 arrows 3 in on every side.

**Check box and radio button.** 14 units on 18-unit rows, label 6 after. `window` with a rule; the
rule is `pointedRule` under the pointer, and the fill is `face` while pressed. The tick is 8 × 8, 3
in; the radio dot is 6, 4 in.

**Scroll bar.** 15 wide. Arrow buttons 15 × 16 in `face`, with a 7 × 4 arrow 4 in from the sides
and 6 from top and bottom. The channel is `latched`. The thumb is inset one unit from each side,
13 wide, in `scrollThumb`; its length is the visible fraction of the content, at least 8. While
the pointer is anywhere on the bar, both arrows raise and the thumb turns `scrollThumbPointed`. A
pressed arrow sinks.

**Trackbar.** A four-unit sunken channel in `latched` and an 11 × 17 pointed thumb, with a rule at
rest and a raise when pointed at. Ticks fall on the thumb's centre column.

**Group box.** A rule, with its legend on the top edge. Legend text and contents both start 8 in;
contents start 4 below the legend's line.

**Menu bar.** 20 tall, items 18 tall with 6 either side of the label. Pointed at, an item raises;
while its menu is open, it sinks.

**Menu.** A rule, 2 units of padding, 22-unit rows, and a 22 × 22 gutter with the icon 3 in; the
label starts 6 after the gutter and the shortcut 20 after the label. The highlighted row's label,
shortcut and submenu arrow sit on `selection` in `selectionText`, and its icon raises in the gutter.
A checked item's gutter sinks on `latched` and shows a tick or, for a radio item, a bullet.
Separators are two-unit etched lines with 3 above and below.

**List view.** Header 20 tall, its items raising when pointed at. Rows 18 tall with a 16-unit icon
4 in; the Name header's text also starts 4 in. A selected row is `selectionRow` with its label on
`selection`; in an unfocused window, `inactiveSelectionRow` with its label on `face`.

**Toolbar strip.** 26 tall, holding 22-unit controls with 2 above and below. A grip (3 × 18,
raised) starts it; separators are 2 × 18 etched lines with 3 either side.

**Status bar.** 22 tall, cells divided by 14-unit etched lines.

**Focus.** A one-unit dotted rectangle, 4 in on a push button and around the label on a check box or
radio button.

## Windows and the panel

A window's border is 4 units, the outer one a rule. The title bar is 18 tall: a 16-unit icon 2 in
and centred, the title in `fonts.caption`, and 16 × 14 minimize and close buttons 2 from the right
edge with 2 between them, drawn like push buttons. Their glyphs are 8 × 8, so they sit 4 and 3 in.
The bar is a gradient from `caption.activeStart` to `caption.activeEnd`, or the inactive pair when
the window is unfocused. Neighbouring tiles share one 4-unit splitter with etched edges and a grip,
rather than each drawing a full border.

The panel is 29 tall: 22-unit controls with 3 above and below, and a one-unit rule under them. The
tray is a one-unit sink around the battery and clock.

## Icons

Icons are drawn straight on, as Windows 2000 and Mac OS 9 drew most of theirs. They use flat fills,
a one-unit outline in a darker shade of each hue, and a light edge top-left. Each size is its own
drawing: 16 units for toolbars, menus and lists, and 32 for icon views. One-unit strokes sit on
half-unit coordinates so they fill whole pixels at 1×. [icons/README.md](../../icons/README.md)
describes the pipeline.

## Implementation gaps

- **Theme values are constants.** [theme.h](../../user-include/ui/theme.h) and frame.cpp compile in
  the colours. `appearance.json` is not installed yet, because installing it would put keys in the
  Settings window that nothing reads. It is checked by the `settings configuration` host test.
  Installing it and reading it in the toolkit and compositor are the next step.
- **Controls activate on press.** The toolkit has no pressed appearance because a press activates
  immediately ([README](README.md#layout-and-interaction)). The style's pressed states need
  activation on release, with the press cancelled if the pointer leaves first, as the compositor's
  caption buttons already do.
- **Missing controls.** The toolkit has labels, fields, push buttons, check boxes and scroll regions.
  Radio buttons, combo boxes, spin boxes, trackbars, group boxes, menus, toolbars, list views and
  status bars are still to come; a menu is currently a column of buttons in an overlay window.
- **Scroll bar.** Scroll regions show a position indicator with no arrows and no dragging.
- **Frames.** The title is Noto Sans Bold at 11, not 12. The close glyph
  ([close.svg](../../icons/window/close.svg)) is 8 × 7, so it sits half a unit off centre in its
  14-unit button. Tiles each draw a full border rather than sharing a splitter.
- **Metrics are code.** Sizes stay constants in the toolkit and frame rather than settings, since
  the centring rule above constrains them in pairs that a schema cannot express.
- **Fonts by family.** The font library has no family lookup, so `fonts.*.family` accepts only
  families the system installs.
- **Icons.** The installed sets are drawn in an earlier style, and there is no 32-unit set.
