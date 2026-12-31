# Declarative controls

`libui.so` owns the client-side control tree and Skia painting. The first client is
[Settings](../../apps/settings/README.md). Public declarations live in
[controls.h](../../user-include/ui/controls.h); window input translation is in
[input.cpp](input.cpp) and the popups it hosts in [popup.cpp](popup.cpp), both in `libui.so`,
which therefore links `libwindow.so`. A program outside the tree finds it through the SDK's `ui`
package.

[Launchers](launcher.md), searchable menus such as the Shell's launcher and each application's
menu, are built on these controls, as are the [file browser and dialogs](files.md). A window's
[commands](commands.md), each declared once, are what its menu lists and its keys run. The
[editor](editor.md) edits many lines of text with standard, vi or Emacs keys.

## State and identity

Applications declare rows, columns, grids, scroll regions, lists, tables, tab controls, labels,
text fields, buttons, icons, checkboxes, radio buttons, combo boxes, color pickers, sliders, graphs,
meters and menus using typed C++ builders. An [`Element`](../../user-include/ui/controls.h) carries only what any element
has: its key, text, tooltip, whether it is enabled, its lengths, its action, its children and its
popups. What only one kind uses, such as a field's binding and length limit, a slider's range
or a row's spacing, goes to its builder, which keeps it in the element's [control](#controls).
Menus are roots; menu items and separators belong directly to them.

A node's ID is the path of keys from the root to it, joined by slashes, as Dear ImGui's ID stack
scopes its IDs: `window/footer/apply`. A key only has to tell an element from its siblings, so a
group of controls a function builds can appear twice under different keys. An element with an
empty key takes one made from its role and its place among the siblings of that role with no key
of their own, as in React and Compose: the third such label is `#label2`. Only a child that keeps
state, such as focus or a caret, while siblings of its role before it come and go needs a key of
its own. `Tree::find` takes a whole path, or the end of one, which finds the first node in
declaration order whose path ends with it, and `names` compares a path with a key or the end of a
path the same way. Focus, hover, presses, captures, the overlay, text targets, popup anchors,
tooltip targets and accessibility nodes all name nodes by their paths.

`Tree::update` rejects keys repeated among siblings, keys with a slash or starting with `#`,
duplicate radio choices within a shared binding and invalid container declarations without
replacing the current tree. It replaces declarations and callbacks while preserving each matching
path's [control state](#controls), such as a caret or a scroll position, while its control's type
matches. Focus remains on an enabled control with the same path and role; removing, disabling or
changing its role clears focus. Reusing a removed path starts with new interaction state.

`State<T>` owns a value. `Binding<T>` holds a weak reference: expired bindings
return a default value, ignore writes and disable their controls. State does not
subscribe to rendering. A [window host](#window-host) calls `Tree::update` after input
that changed the tree, and the application asks it to after any other change to state or
declarations. Updates recompute layout synchronously. The tree does not track invalidation
or deliver semantic changes.

Actions carry a weak `Lifetime` token. Canceling or destroying the owner disables
the action. Dispatch copies an action before invoking it, so a callback can replace
the tree. These objects and callbacks belong to the UI thread. The token suppresses
completion callbacks; it does not cancel I/O or make captured pointers thread safe.

## Layout

Coordinates are logical units, and the sizes are [the visual style's](style.md): buttons,
fields and icons are 22 tall, labels, check boxes and radio buttons 18, and a captioned
field is its caption, a gap and the field. `Tree::layout` accepts outer padding, defaulting to 8.
Declaration updates preserve it.

Layout is one pass down the tree. A container offers each child some room, the child's control
answers with its content size through `Control::measure`, and the container places it with
`Tree::place`, which has the child's control place its own children in turn. During a pass the
tree keeps each node's answer for each width asked (`Tree::preferred`), since containers ask
again at each level, and it keeps the widths its measure gives until the measure is set again. The content size is
a natural width, or none, and a preferred height at the width the child is offered, so a height
can depend on width.

What a child gets along each axis is its [`Length`](../../user-include/ui/controls.h) in
`Element::width` and `Element::height`: its content's length, a fixed one (a number converts to
one), or a fill with a weight. Every length keeps to its `minimum` and `maximum`. Content is the
natural width when the control has one, as a button, check box, radio button or combo box does
once the application gives the tree a text measure with `Tree::measure`; without one, content
fills. A label of `LabelStyle::Heading`, `LabelStyle::Tabular` or `LabelStyle::Display` is measured
in its own face, by the measure `Tree::measureStyle` gives for the style, which the window host sets
with the other, or by the text measure without one; a display label's line is 36 units tall rather than 18. A button is as wide as its label plus 8 either side, at least 72.

A row gives its fixed and content children their widths, shrinking them in proportion when they
do not fit, and shares what is left among its fills by weight, after the gap its `Arrangement`
gives (four units by default) between children. Each child is as tall as the row, or its own
height at the top with `Arrangement::alignTop`. A column keeps `Arrangement::inset` units clear
inside each of its edges, and nothing else has an inset. A column stacks its children at their preferred heights and shares the
height left after them and its gaps among the children whose height fills, down to zero when
space is insufficient; that lets a scroll viewport fill the space between a header and footer.
In a column, a child is its own width up to the column's, and fills the column's otherwise.
Scroll regions and menus stack as a column does, but keep every child's preferred height and
scroll instead. A fill gets its share and keeps to its limits; what a limit holds back is not
given to the others.

The heights here and below are those for Noto Sans at 12 units. Every height that holds a line of
text grows
with a larger UI font by the tree's `Tree::textGrowth`, which the window host sets from the faces
it draws with (`Faces::growth`, [type](style.md#type)), so rows and controls make room for the
text rather than clipping it. An element whose fixed height holds text says so with
`ui::textHeight(length, lines)`, which adds the growth once for each line, as a heading row or a
table shown some rows tall does. `Room::growth` gives the same to a dialog sized to what it shows,
and `Fonts::growth` to a program sizing a window before it draws one.

A label clips its text, and a `ui::paragraph` breaks its text at spaces, and within a word too wide
for a line, as a long file name can be,
with `wrapLines` to fit its width, by the tree's measure, and is 18 units tall for each line,
which the rows, columns and grids around it make room for. Both accept a `LabelStyle`: normal
text, a same-sized bold heading, secondary text in the `secondaryText` color, normal text with
tabular figures, for numbers that hold still as they change, as the shell's clock does, or display
text, bold with tabular figures at twice the size on a 36-unit line, for what a person reads off the
screen to act on, as the [pairing sheet](../../services/policy.md#bluetooth-pairing)'s passkey is.
Headings fall back to regular text when bold is unavailable.

`ui::labelled` makes a row of a label and the controls it names. In a `ui::grid`, the first
children of its rows share one column, as wide as the widest of their content plus 4 (two fifths
of the grid with no text measure), so the controls after them line up and lay out as any row's
children do. A grid can also be given captions that are not among its rows, which the column is
wide enough for too, so that a form whose pages each have a grid, as the Settings window's do,
starts its controls in the same place on every page. Anything in a grid that is not a row spans
it, as a heading does, and a grid stacks its children at their preferred heights. A label's
content is its text's width, which sizes that column, but a label's width fills unless it declares
otherwise.

`ui::etchedLine` divides a window's parts, as above a dialog's buttons: a two-unit
[etched line](style.md#edges) across the width it is given.

A scroll region is 240 units tall unless declared otherwise, clamps its offset after
changes, and clips drawing and hit testing. When its content does not fit, it has a 15-unit
scroll bar at its right edge (`ScrollBar::of` gives its parts, and `ScrollRegion` its offset,
content height and held part): pressing an arrow moves a row, pressing the channel either side
of the thumb moves a page, and the thumb drags. A press on the bar captures the pointer without
moving focus, so a thumb drag continues outside the window until the release. A held arrow
keeps moving while the pointer stays on it, and a held channel until the thumb reaches the
pointer. Custom cell-based surfaces such as the Terminal use `ScrollBar::in` and
`paintScrollBar` to share geometry and appearance while owning their scroll position
and interaction. The caller supplies a canvas scaled to logical units. The tree has
no clock, so its owner calls `Tree::repeat` on `ScrollBar::kRepeatDelay` and
`kRepeatInterval` while `Tree::repeating` is true, as the [window host](#window-host) does.
The content always leaves room for the bar, so it does not reflow when the bar appears.

A list (`ui::list`) is a scroll region of a given number of rows of one height that declares only
the rows it shows. As it lays out it calls its row function for each index in view, and keeps a
row while focus, the pointer, a press, a capture or an overlay is on it, even scrolled out of
view; `Tree::adopt` reconciles the rows it makes with the ones it had, keeping each row's state by
its path. A row with no key of its own is keyed by its index. Rows are made again only when a new
declaration replaces the list or the rows to show change, so laying out with nothing scrolled
makes none. Up, Down, Page Up, Page Down, Home and End that a row has no use for move focus to the
first control in the row they reach, scrolling it into view, which makes it. Tab visits only the
rows made. A list reports how many rows it has to an [accessibility provider](#accessibility),
whose tree holds only the rows made.

### Flows

A flow (`ui::flow`) is a scroll region for a page of sections, such as a
[settings page](../../apps/settings/README.md)'s groups, that makes use of a wide window. While its
sections fit its height in one column, it stacks them as a scroll region does. When they would
scroll, it tries two columns, then three, up to as many as its width holds at the minimum width it
was declared with, `ui::kFlowGap` (24 units) apart, and takes the first number that fits, or the
most if none does, which scrolls the least. The columns share the width beside the always-reserved
scroll bar evenly. Sections keep their order, down the first column and then the next, and each
stays whole in one column: the flow splits them into the runs that leave the tallest column as short
as can be, and where two splits tie, the earlier columns take more. The columns scroll together, as
tall as the tallest, and Tab moves down one column before the next, since it follows the sections'
order. The number of columns is decided as the flow lays out, by the height it is given, so a
section that grows or a window that is resized may change it.

### Layers

`ui::layers` lays its children over one another rather than side by side: each is given all of its
room, and a later one is drawn over those before it and pointed at first, so a point goes to the
topmost child with a control there and to the one beneath where it has none
(`Control::overlaps`, which hit testing follows). It has no natural width, and is as tall as its
tallest child. A [preview](files.md#films) lays a film's controls over its picture this way. Its
`Layering` gives it a `backdrop` color, drawn beneath its children, as a film's black; a `moved`
action, which runs whenever the pointer moves over it, whatever child the pointer is over
(`Control::pointing`, which every node holding the pointer is asked as it moves); and `idle`,
while which the cursor is hidden over it and the pointer moving there is a change that rebuilds the
declaration, as a film's layers are while its controls are hidden.

`ui::hud` is a column drawn as a panel of the [HUD look](style.md#hud-surfaces) within an ordinary
window: the HUD's background at a panel's opacity, inside a one-unit rule, and its children in the
palette `hudColors` makes for one (`HudSurface::Panel`), so a button in it is a
flat plate and its text light. A control's `palette` gives the colors it and everything in it are
drawn in, which painting and [damage](#drawing-and-shutdown) both follow.

### Notices

`ui::notice` is a column on a [raised plate](style.md#controls) with its children 8 units inside its
edge, for what a window says for a while beside what it shows, without a dialog: how far copying
files has come, and what of it failed ([files.md](files.md#progress-and-errors)). It is declared in a
column beside a child whose height fills, which gives it room while it is there.

### Status bars

`ui::statusBar` is 22 units tall, with an etched line across its top, and lays its cells out as a
row does, 4 units in from either end and 10 apart, with a 14-unit etched line in the middle of each
gap. A cell is usually a label, which fills, so the last one takes what the others leave. It goes
along the window's bottom edge: last in the root column, in a window host with no padding, with
the rest of the window in a column whose inset keeps the margin, as the
[Settings window](../../apps/settings/README.md) does.

### Tab controls

A tab control (`ui::tabs`) is a property sheet's: a row of tabs, one for each of its
[`TabPage`](../../user-include/ui/controls.h)s, over a page showing what the chosen tab shows. A
string binding holds the chosen tab's key, and the page shows the one element the declaration gives
it, which the application builds from the same binding, so only the chosen page's controls are in
the tree and the others keep no state while they are not shown. While the binding names no tab, the
first is chosen. `TabStrip::of` gives its parts.

The strip is 22 units tall. A tab is as wide as its title and 6 either side, at least 40, the first
starting 2 in, all shrunk alike when they do not fit; the tabs behind the chosen one stand 2 lower,
and the chosen one is 2 wider either side, covering its neighbors' edges, and open to the page,
whose raised edge starts on the strip's last row. The content is laid out 8 inside the page's edge.
The control has no natural width, and is as tall as its strip, the page's edges and margins, and its
content at the width the page gives it.

A press on a tab chooses it at once, as Windows does, and focuses the control; a press anywhere
else in it is its content's, or no one's. The tabs are one Tab stop, before the page's controls, and
while they have focus Left and Right choose the tab beside the chosen one, Home and End the first
and last, and Control with Tab or Page Down the next, and with Shift+Tab or Page Up the previous,
wrapping around. Control's chords reach only the focused control (see [interaction](#interaction)),
so an application that wants Control+Tab to switch pages from inside them declares it as a window
[command](commands.md). The action runs after the binding is written. To an accessibility provider
its value is the chosen tab's title and its options the titles; `Increment` and `Decrement` choose
the next and previous, and `Tree::set` takes a title or a key.

### Graphs and meters

A graph (`ui::graph`) draws readings over time, as a performance monitor draws the processors' use:
a sunken field ruled in a grid, with each of the [`Graph`](../../user-include/ui/controls.h)'s
series a line through its values over a tint of its color, the newest value at the right edge and
the rest `samples` to the width to its left, so adding a value moves the graph left. Values run
from zero at the bottom to `maximum` at the top and are kept to that range. `lines` horizontal grid
lines divide its height and a vertical one falls every `every` samples, counted back from the
newest. Each series is filled down to the bottom, or in a `stacked` graph to the series before it,
which it is drawn on, as parts of a whole are. A series without a color is drawn in the selection
color. It has no natural width and is 100 units tall unless declared otherwise.

A meter (`ui::meter`) is a level, as a progress bar shows one: a sunken bar 14 units tall, in the
middle of the 18 units it is unless declared otherwise, filled from the left to its fraction, in its
color or the selection's. In a flat palette both are plain fields without edges, and a graph's tint
is stronger and a series without a color has its line in the text color, to show on a dark field.

Both are readings: never focused, pressed or hovered. To an accessibility provider a meter's value
is its level as a percentage of a range from 0 to 100, and a graph's what its declaration says it
reads now (`Graph::value`), with its first series' newest value as its current value.
`Painter::graph` draws a graph's field and series without the edge, which a
[graph icon](#icons-and-alignment) uses.

### Animation

A control can move what it draws from one place to another over several frames. The owner lays out
each frame it is about to draw with `Tree::frame`, saying when that is. During that layout, and no
other, `Tree::now` gives a control's `arrange` the time, which it moves a
[`drawing::Transition`](../../user-include/drawing/transition.h) in its state along by, calling
`Tree::animate` if there is more to come. The owner then draws another frame after this one, as
`Tree::animating` says. Only drawing moves: input finds everything where it is going. A time of 0
puts everything there at once.

The [window host](#window-host) draws each such frame once the display has taken the last, without
building the declaration again. It gives 0 where the compositor draws on the CPU, which has no
[effects](../../services/windows.md#gpu-desktop-effects) either.

A table's rows slide closed over deleted ones when it declares `Table::deleted`, a count that the
application changes as rows are deleted and not as they go for another reason, such as a filter. Each
row left in view starts from where it was last drawn, known by its `TableRow::identity`, and eases
to its place over 120 ms. One that comes into view starts from below. Rows deleted meanwhile have the
rest go on from where they are, and scrolling or resizing the table puts them in their places.

### Tables

A table (`ui::table`) is a list view: rows in columns under a header, as in Windows' details view,
drawn by one control rather than a node per row, so a folder of thousands of files costs only the
rows in view. [`ui::Table`](../../user-include/ui/controls.h) declares its columns, how many rows
there are and a function making the row at an index (a picture and one text per column), a binding
to the selected row's index, a binding to the sort, optionally a binding to the widths the
columns have been dragged to and the items of a context menu, and `contents` naming what the rows
are of: a change to it, as showing another folder makes, scrolls back to the top, or to the row
selected, and closes a context menu opened on the rows. The element's action opens the selected row.
`TableGeometry::of` gives its parts in the tree's coordinates.

Inside a one-unit rule, the header is 20 units tall and the rows 18, with the first column's
picture 16 units square, 4 in. A column is fixed or shares by weight what the fixed ones leave of
the width, less the 15-unit scroll bar's room, which is always kept so columns do not move when the
bar appears. Fixed columns that leave the others less than their least widths (`Length::atLeast`)
shrink in proportion. A column whose cells line up at their end, as sizes do, has its title there
too. A `numeric` column, such as the file browser's sizes and dates, draws its cells with tabular
figures, so numbers written alike line up from row to row. A `meter` column draws each cell's share of
a whole, from `TableRow::values`, as a [meter](#graphs-and-meters) with its text at the end. A cell's
text is cut off at its column's edge, and pointing at a cell cut off so shows its text whole in place
([tooltips](#tooltips)). The rows scroll beneath the header with a bar at the body's right edge that
works as a scroll region's does, and the wheel scrolls them. A table declared tall enough for all its
rows can do without the bar and its room (`Table::scrolls`), and `Table::rowHeight` gives the header
and rows another height, as the Terminal's [tables](../../services/terminal.md#tables) fit theirs to
lines of text.

A press on a row selects it, a press below the last row selects nothing, and a second press on the
selected row within the double-click time opens it, as Enter does while the table has focus. Up,
Down, Page Up, Page Down, Home and End move the selection, starting at the first row when nothing is
selected, and scroll it into view; so does a selection the application makes, and a change of
sort. A selected row that only moves because the application showed or hid rows above it, as
opening a folder in an outline does, is not a new selection, and the rows stay where they are; the
table knows it is the same row by its `TableRow::identity`. Typing selects the next row whose first
cell begins with what was typed, or if none does, the next that holds it, ignoring case: letters
typed within a second of each other add up to one name, the same letter again moves on to the next
row found by it, and a navigation key starts again. A middle press on a row runs `Table::aside`,
where the table has one, and selects nothing. A header raises under the pointer (through `Control::moved`,
which hears the pointer move within a control) and sinks while a press holds it; the release sorts
by its column if the pointer is still on it: ascending, or descending for a `numeric` column, so
the largest or latest comes first. Pressing the column the table is sorted by turns the order
around. The sorted column's header shows an arrow pointing up for ascending and down for
descending. The table only shows and changes the sort; the application sorts the rows and keeps
the selection on the same item when their order changes. `selectionChanged` and `sorted` run after
the bindings are written.

A table with a `widths` binding has a divider at the right edge of each header, which a press
within three units of takes hold of, showing the two-headed cursor, instead of pressing the header.
Dragging it gives the column the width that keeps the divider under the pointer, in whole units,
no narrower than `TableGeometry::kNarrowest` and no wider than leaves each other column its width,
or the least for a fill. Fixed columns shrunk to fit keep the widths they are shown at once one is
dragged. The width goes into the binding by column key, where it replaces the
column's declared width with a fixed one, so the application can keep it between runs and give it
back; fills share what the columns given widths leave, and once no fill is left the rows end at the
last column. `resized` runs when a drag that changed a width ends.

A table declared as an `outline` shows rows within rows, as a folder's contents beneath it. Each
row's first cell is indented `TableGeometry::kIndent` units for each row it is beneath
(`TableRow::depth`), then has 12 units of room for a disclosure triangle (`TableRow::disclosure`),
pointing right while the rows beneath it are hidden and down while they are shown, before its
picture. A press on a triangle asks `Table::disclose` to show or hide the rows beneath that row
without changing the selection, and so does Right on a selected row whose triangle points right, or
Left on one whose triangle points down. Right on a row whose rows are shown selects the first of
them, and Left on a row beneath another selects that one. The table only asks; the application
changes the rows it declares. A `dimmed` row has its picture drawn half transparent, as a file cut
and not yet pasted has.

One row can have a text field in place of its first cell (`Table::edit`), as renaming a file where it
is shown has: over the text from where it starts to the end of the cell, or the width of a tile. The
row scrolls into view and the field gets the keyboard as it appears, and the table gets it back once
the field goes, unless it was moved elsewhere. Keys the field has no use for do nothing, but Escape,
which runs `TableEdit::canceled`. `TableEdit::refused` is shown beneath the field, or above it where
there is no room.

A table with a `selection` binding selects more than one row, as Windows' list views do. The
binding holds every selected row by index, and `selected` is the one the keyboard is on, which is
among them while any is selected. Control with a press adds a row, or takes away one already
selected, leaving the keyboard on the selected row after it, or else before it. Shift with a press
selects the rows from the anchor to it, the anchor being the last row pressed or moved to without
Shift, or the selection the application last made; with Control too, it adds them to those
selected. Shift with Up, Down, Page Up, Page Down, Home or End does the same for the row the key
reaches. Super+A selects every row (`Control::selectAll`), and a press, a navigation key without
Shift or typing selects one row again. A press without Control or Shift on a row among several
selected leaves them until its release, which then selects that row alone, and with Control, a
press on a selected row takes it away only at its release; either way, a press that becomes a
drag leaves the selection as it was. A table without the binding ignores Control and Shift with a
press and selects one row. `selectionChanged` runs after either binding changes, and may rebuild the
tree.

A drag that starts beside a row's picture and text, between tiles or below the rows draws a box in
such a table, which selects the rows it touches and lets go of those it leaves, with the keyboard on
the one it reached last. With Control, or Shift, it adds to what was selected. Held past the top or
bottom it scrolls the rows. `selectionChanged` runs once, as the box is let go. A row is dragged
([drag and drop](#drag-and-drop)) by its picture or text, and a tile by any of it.

A row can be a heading (`TableRow::heading`), a title over the rows after it, as over the favorites
and the volumes in [Files' sidebar](../../apps/files/README.md#the-sidebar), in a table that selects
one row. It is drawn in the heading face without a picture. A press on one does nothing, the keys
and typing pass over it, and it is never opened or dragged.

A table with `tiles` shows its rows as Windows' large icons are: each row's picture over
its first cell's text, centered on up to two lines, with no header. `tilePicture` is the picture's
size, 32 units unless it says otherwise, and the icons and the tiles grow with it. A row with a
`thumbnail` ([image.h](../../user-include/ui/image.h)) shows that in the icon's place, no larger than
a pixel of it to a unit. As many tiles as fit are across, at least 96 units wide, or 12 units wider
than the picture on either side, and sharing the width left beside the scroll bar's room, which is
always kept, and the rest go on downward in the order of the rows. They cannot be placed anywhere else, so a
change of width or order arranges them again. A name breaks where a line of text may, or within a
word too long for a line, and one cut short after two lines is shown whole in a tooltip beneath its
tile. Up, Down and the page keys keep to a column of tiles, Down from above a last row that is not
full going to its last tile, and Left and Right move by one. A press between tiles is one below the
rows. `TableGeometry::across` and `tileWidth` say how they are laid out, and `TableGeometry::shown`
which rows are in view. A declaration that turns rows into tiles, or back, keeps the selected one in
view, and one that changes `tilePicture` keeps the first tile in view at the top.

A row with `TableRow::leads` has a triangle at its right edge, pointing at what selecting it shows
beside the table, as a folder's contents in the next of [columns](#columns).

A table with `openOnPress` is a list of places to go, whose selected row is the one shown, as that
sidebar's is. One press opens a row: the row is drawn chosen while the press holds it, and the
release on it selects it and runs the element's action. A release elsewhere does nothing, nor does
one after the row was dragged. The keys move the selection without opening anything, and Enter opens
the selected row.

A secondary press on the rows selects the row under it, or nothing below the last row, and opens
the [context menu](#context-menus) whose items `Table::menu` returns for that row, so its items can
act on the selection. With `openOnPress` it leaves the selection alone, and while the menu is open
its row is drawn selected and the selected one as without focus. On a row already among several selected, it leaves them selected and moves the
keyboard to it. Without `menu`, or when it returns no items, there is no menu; the header and the
scroll bar open none.

Each selected row is tinted `selectionRow` across its cells, with its name on `selection` while
the table has focus in a focused window, and the focus rule around the name of the one the
keyboard is on; otherwise it is tinted `inactiveSelectionRow` with its name on `face`. With nothing
selected, a focused table draws the focus rule around its first row. To an accessibility provider
a table's value is the name of the row the keyboard is on and its range the rows; `Increment` and
`Decrement` move the selection, `Activate` opens it, and in an outline `Expand` and `Collapse` show and
hide the rows beneath it. Rows are not nodes of their own: `Semantics::table` has the columns and
order, `Control::rows` gives the rows and which are selected, and `Control::sort` sorts by a column as
its header does. Fitting a column to its contents remains
future work.

A table [drags](#drag-and-drop) its rows out when it declares `Table::drag`: a press on a row
selects it, as above, and holds the pointer, and once the pointer has gone `Tree::kDragThreshold`
(4) units from the press, `drag` is asked what the row carries, once, which with several selected
can be all of them, and the drag starts with its icon
keeping the press's place on the row's picture; a press let go sooner is a click. A table that
declares `Table::dropping` takes drops on its rows: as a drag moves over them, `dropping` is asked
what a drop there would do with what the drag offers. It is told where as a `TableSpot`: the row
under the pointer, or none below the last row, the gap between rows nearest it, and whether it is
within a quarter of a row of that gap (`TableSpot::between`), for a table that takes some drops on its
rows and others between them. While the answer
is an action, the row it names is drawn as a selection with focus, or the gap it names as a line
across the rows, for a list whose order a drop changes. The header and the scroll bar take no drops. A drag held within a row of the top or
bottom of the rows scrolls them a row at a time on the scroll bar's schedule, and the wheel
scrolls them too. `Table::dropped` gets the drop: where it landed, the action and the items.

## Interaction

Tab and Shift+Tab traverse enabled controls in declaration order and reveal the
new focus through enclosing scroll regions. Radio groups contribute one stop, as
described below. Space holds the focused button, checkbox, radio button or icon,
drawn pressed, and activates it on the key's release, as Windows does; any
other key, a pointer press, or the window losing focus drops the hold first.

A key pressed with Control or Alt held reaches the focused control as a chord, a
[`KeyPress`](../../user-include/ui/controls.h) naming a key that does not type or the text a key
that does would type, since neither modifier changes it: Control+Z is `Key::Character` with "z".
Each control decides what a chord means, as a text field takes Control+E, Control+Z and Control+Y.
A key pressed with Super is no chord of a control's: `Input` turns the ones that edit into
`Tree::selectAll`, `Tree::undo` and `Tree::search` and the [clipboard](#text-editing)'s, and gives
the rest, and those the focused control has no use for, to the window's
[commands](commands.md#keys).
A control can claim a key (`Control::claims`), which then reaches it before Tab moves focus or Enter
presses the default button, and not its containers: an [editor](editor.md) claims Tab, Enter and
Escape, and a text field Alt with Left, Right, Backspace and Delete. Only a control that claims a chord with Alt hears it; no other control, overlay or root does.

Enter, on the key press, activates `Tree::entered`: the focused push button, icon or table, or a
focused text field with an action, as an address bar has, or otherwise the window's default
button, declared with `ui::defaultButton`. So Enter in any other text field, a checkbox or a radio
button presses the default rather than editing or toggling, and focusing another push button
moves Enter, and the default's darker rule, to it. The rule is drawn only while the window has the
keyboard. With no enabled default, Enter in a field without an action is left to the caller. Repeats
do nothing.

A pointer press focuses the control under it. Text fields place the caret using their
measured glyph advances and drag to select (see [text editing](#text-editing)). Any other
control is held: `Tree::release` activates it only if the pointer is still over it, so a press dragged off a button and released elsewhere does nothing,
and dragging back before releasing still counts. The compositor sends a window the
motion and release that follow a press in it even outside its bounds (see
[grabs](../../services/windows.md#layout-and-decorations)), so the release is not lost by leaving
mid-press. Leaving cancels ordinary control presses; text-selection and slider drags
continue through the compositor grab. Window focus loss, lost input and the held control being removed
or disabled drop the press without activating it,
so a press cannot stay stuck.

`Tree::hover` records the enabled control under the pointer and answers whether that
changed, so callers repaint on a crossing rather than on every motion report.
`Tree::unhover` drops it when the pointer leaves the window or queued input was lost.
Hover is independent of window focus and clears when its control is removed or
disabled. While the pointer holds a press, only the held control can be hovered, so nothing else
lights up under a pointer dragged off it. While a combo box's list is open, only that box can be
hovered: the list covers what is below it and a press anywhere else only closes it, so nothing
there lights up or sets the cursor until the pointer moves after the list closes. Hover and held
presses are drawn as [the visual style](style.md#controls) describes.

Up/Down and Page Up/Down that the focused control has no use for scroll the nearest enclosing
region. Wheel input targets the innermost region under the pointer, which moves by the distance scrolled: `kWheelDetent`, 40 units, for a
wheel's notch, and the fraction a touchpad's fingers moved for each of its frames.
An open list moves a row for each row's height and a slider that takes the wheel a step for each
detent, adding up the fractions until they make one; what is left over carries to the next
scroll over the same control.

### Checkboxes and radio groups

`ui::checkbox` binds a boolean, or a `CheckState` value (`Off`, `On`, `Mixed`). A
checkbox has exactly one state binding. Pointer and Space activation occur on release;
Off becomes On, On becomes Off, and Mixed becomes On. Applications can supply Mixed
for an aggregate or indeterminate value; user activation does not cycle back to Mixed.
The optional change action runs after writing the binding and uses the same guarded
lifetime as other controls. Labels are part of the hit area. Disabled or expired
bindings cannot be focused or changed.

`ui::radioButton` declares a label, a choice string and a shared string binding. The
binding stores the group's selected value, so selecting one cannot leave another
selected. Group membership follows binding identity across containers, and choice
strings must be unique within a group. Selecting the current value keeps it selected
and does not invoke the change action. State writes precede callbacks, which may
replace the tree.

Tab enters the selected enabled member, or the first enabled member when the current
value has no enabled option. Each group has one Tab stop in declaration order, at its
first enabled member's position. Left/Up and Right/Down wrap backward and forward
through enabled members, selecting immediately and revealing the new focus. Pointer
and Space select on release. Enter follows the normal default-button contract.

Both are drawn as [the visual style](style.md#controls) describes, with the tick from the
Controls icon set. Outlines use the drawing target's device-pixel grid, including radio
diameters and ring thickness. Text measurement sizes check/radio labels and hit areas to their
content.

### Menus

A popup menu (`ui::menu`) accepts only `menuItem` and `separator` children. Its root uses
`MenuMetrics::kInset` for outer padding, without gaps between its 22-unit rows and 8-unit
separators. Items have a shared gutter for `MenuMark::Check` or `Radio`, left-aligned labels
and optional right-aligned shortcut text. Shortcut strings are display labels; they do not
register key bindings, which are a window's [commands](commands.md)', so a menu showing a command's
keys takes the text from them, as Files' context menu does. `menuWidth` measures the widest label and shortcut pair; `menuHeight`
includes all rows and the inset. Constrained menus scroll, with keyboard navigation revealing
the selected row. Menu content reserves scrollbar space only while it does not fit.

Up/Down wrap through enabled items, Home/End select the ends, and Enter/Space activate on press
without repeats. A newly opened menu has no selection until keyboard navigation or pointer
motion. Hover selects an enabled row; a press dragged between items activates the row under
the release, including after leaving and returning. Disabled items and separators never
activate. Escape and Tab invoke the menu's dismissal action. The application owns the popup
window and closes it when an action requires it; the compositor withdraws an anchored popup
on focus loss or owner placement changes. The shell's power
and workspace menus use these controls. Submenus and mnemonic/typeahead navigation remain
future work.

A popup trigger passed to [`Input::accept`](../../user-include/ui/input.h) consumes a
left-button press on that control when the compositor marks it as dismissing the owner's
popup. Retain the most recently opened trigger ID after closing the popup: input on the
owner and popup arrives on separate channels. Other controls receive the dismissing click
normally. A window host records the node of an overlay its control opens and closes, such as a
combo box's, and each anchored [declared popup's](#declared-popups) element, as the trigger,
which is how a combo box and the Shell's menu and slider buttons close their popups.

### Context menus

A secondary press, the right button's (`Tree::context`), focuses the enabled control under it and
asks its control (`Control::context`) to open a context menu, which a text field, an editor and a
table with a declared menu do. A [`ContextMenu`](../../user-include/ui/control.h) is a
[menu](#menus) in a tree of its own, opened at the pointer as the control's overlay, which a
[window host](#window-host) shows in a [popup](#popups) hanging from the pointer; without one it
is drawn over the window, kept inside it. A control deriving from `ContextMenuControl` keeps the
menu in its node's `ContextMenuState` and has the overlay's painting and input passed to it. The
menu takes every key while open. Choosing an item closes the menu first and then runs the item's
action, so the action may replace the tree; Escape, Tab, a click outside, owner placement changes,
or input or focus loss dismiss it without one. There is no key that opens a context menu.

### Drag and drop

Controls drag data between windows, and within one, through the compositor's
[drag and drop](../../services/windows.md#drag-and-drop), which carries a drag's items in formats
as the clipboard holds them and hands them only to the window they are dropped on.

A control that captured the pointer with a press asks to drag (`Tree::requestDrag`) once the
pointer has gone `Tree::kDragThreshold` units from the press, with a
[`DragOut`](../../user-include/ui/controls.h): the items, the actions their drop may take, a
picture and label for the icon, with the point of it on the pointer's tip, and any files and
folders the drop hands to the program it lands on. Whatever reads the
window's input takes the request after each event (`Tree::takeDrag`) and starts the drag; a
[window host](#window-host) draws the icon. The capture is the drag's from then on: the compositor
sends no release, and when the drag ends, or could not start because the button came up first,
the reader calls `Tree::dragEnded`, which gives the control its release where the pointer was last
seen. `Tree::dragging` is what a drag started in this tree carries until then.

A drag over the window goes to the tree as `Tree::dragOver` with a
[`DragOffer`](../../user-include/ui/controls.h): the formats the drag holds and the actions a drop
may take, which Shift and Control narrow in the compositor. The innermost enabled control under
the pointer, or else the nearest container around it, that answers with one of those actions
(`Control::dragOver`) is the target, and its answer is what the reader tells the compositor; a
control may draw where the drop would go, as a table draws the row. Nothing reads a drag's items
before the drop, except that a drag this tree started lends its own (`DragOffer::own`), so a
target can refuse a drop that would change nothing, such as a folder on itself. `Tree::dragLeave`
is the drag going elsewhere. On the drop, the reader reads the items and gives them to the target
with the action (`Tree::drop`, `Control::drop`), whose declaration's callback may replace the
tree.

[`Input`](../../user-include/ui/input.h) does this for a window's events: `dragEnter` and
`dragMotion` ask the tree, `drop` and `dragLeave` end what is over the window, `dragEnded` calls
`Tree::dragEnded`, and `reset` does all of that. The answers to send and a drop's items to read are
pending (`Input::dragPending`) until the owning input coroutine awaits `Input::drag`, as it does
for clipboard work: the first entry over the window is always answered, and after it only a
change. `Input::redrag` asks the tree again where the drag last was, after a table has scrolled
under it. Of the controls, only the [table](#tables) drags and takes drops.

### Combo boxes

A combo box (`ui::comboBox`) binds a string to one of a list of choices, and runs an
optional action when a choice changes it. A press on the box opens its list, and a press
on the box again, or anywhere outside the list, closes it; a release on a row chooses
it, so a press dragged from the box to a row and released there chooses in one gesture,
as in Windows. The row under the pointer is highlighted. From the keyboard, Space opens
the list; Up, Down, Page Up, Page Down, Home and End move the highlight; Enter or Space
chooses it; Escape closes the list without choosing; and Tab closes it and moves on. On
a closed, focused box, the arrows, Home and End choose at once. The list is the box's overlay. A
[window host](#window-host) shows it in a [popup](#popups) hanging below the box, as wide as it,
with room for up to twelve 18-unit rows; longer lists scroll. A tree with no host draws it over
the rest of the window below the box. `ComboBox::list` lays out the visible rows, in the popup's
area while one is hosting the list, and none until the popup has an area. The tree reveals
the highlighted choice in either. When some choices do not fit,
the list has a scroll bar inside its rule that works as a scroll region's does, a row at a
time, without moving the highlight or closing the list; the wheel scrolls it too. Losing popup
focus or input closes a hosted list; the owner yielding focus to its popup keeps it open. Losing
window focus or input closes an inline list. A box with no choices cannot be focused, and a button-sized natural
width (its widest choice plus its inset, drop button and ring, at least 72) applies once
the tree has a text measure.

### Sliders

A slider (`ui::slider`) binds a float to a range in whole steps from the minimum.
It is horizontal by default, with minimum at the left and maximum at the right,
22 units tall and filling its available width. Its builder's `Orientation::Vertical` puts the
maximum at the top and the minimum at the bottom, 100 units
tall by default. `Element::height` overrides either height. Its label is descriptive
and is not drawn; applications supply captions and value readouts separately.

`Trackbar::of` gives a 4-unit channel down its middle, 2 units in from either end, where a
field's white starts, and a thumb 11 units along its travel and 17 across, centered across the
control, which covers the channel's end at either limit. A press on the
thumb takes hold of it, and a press beside it moves the thumb there and takes hold of
its middle; either way the thumb follows the pointer until the release, wherever the
pointer goes, which the compositor's grab keeps sending. Up and Right move a step,
Down and Left a step back, Page Up and Page Down a page, and Home and End go to the
minimum and maximum; Space does nothing. The wheel passes over it to the region around it, so
that scrolling a form past a slider never changes it, unless it is declared with
`SliderWheel::Step`, as a slider with nothing around it to scroll is, such as the bar's volume:
then the wheel over it moves a step a detent. Its action
runs after writing each changed value, however it was made, and may rebuild the
tree. Endpoints remain reachable when the range is not an exact multiple of the
step. Matching declaration updates retain a drag; changing its binding or
orientation, removing or disabling it, or canceling input drops it.

### Splitters

A splitter (`ui::splitter`) is a bar `kSplitterWidth` (4) units thick between two parts of a row,
or with `Orientation::Vertical` in its `Split`, of a column, which a person drags to share the room
between them differently, as the bar between a folder tree and a folder's files is in Windows. It
binds the width, or height, of the part beside it, before it or with `Split::after` after it, which
the owner declares at that length while the other part fills what is left. A press on it captures
the pointer, and the part's edge follows the pointer until the release, in whole units within
`Split::least` and `Split::most`, starting from the length it is shown at; its action runs once, at
the release of a drag that changed the length, for the owner to keep it. It is face-colored, the
field color in a flat palette, with a rule along its middle while the pointer is on it or holds it,
and the pointer over it is the resizing cursor for its axis. It takes no focus: an accessibility
provider sets its length as a slider's value, which runs its action. Matching declaration updates
retain a drag; changing its binding or axis drops it. The Viewer's playlist is beside one
([apps/viewer](../../apps/viewer/README.md#the-window)).

### Columns

`ui::columns` puts tables side by side, each at the width it declares and usually with a
[splitter](#splitters) after it, and scrolls across them with a bar along the bottom where they do
not fit, as macOS's column view does for folders within folders. `Columns::current` names the one
the keyboard is in. The application changes it, and focus in any of the columns goes to it with the
next declaration, as it does when the column that had focus is gone. Left and Right that the focused
column has no use for run `Columns::left` and `right`. The others share the current one's Tab stop
when each table names it (`Table::tabStop`).

A declaration with another value of `Columns::asked` scrolls the least that shows the column named
`shown`, and then the current one, as does a change of width. Otherwise the columns stay where they
are, and when the last ones go, the room they took stays until the view is scrolled, so what is
under the pointer does not move. The wheel over a column scrolls its rows, and over the bar, the
columns.

`Table::pressed` runs as a press or a secondary press on a table's rows begins, before it selects
anything, so that the application can make that column the current one. It may rebuild the tree, and
the press goes on with the table there afterward. Since the first press of a double click may scroll
the columns, the second does nothing unless both are on the same row of the same table.

### Spin boxes

A spin box (`ui::spinBox`) binds a number, held as text, to a range. It is a
[field](#text-editing) with two arrows stacked inside its right edge: 72 units wide unless declared
otherwise and 22 tall. An arrow, held to repeat on a scroll arrow's schedule, Up and Down, and the
wheel while the box has focus (so scrolling past one leaves it alone) step it to a whole number of
steps from the minimum, kept to the range; Page Up and Page Down step it by the box's page, which
defaults to ten steps or the whole range. A step is an edit undo can take back, and its action runs
after a step. Typing and pasting edit it as a field, typing only taking digits, a minus sign and
a point, and a number typed outside the range is brought to its nearer end when focus leaves. Its
role is `SpinBox`, its semantics give its range and value, and `Increment` and `Decrement` step it.

### List boxes

A list box (`ui::listBox`) binds an index to one of a list of strings: a [table](#tables) of one
untitled column with no header, sharing a table's selection keys and type-ahead. It is as wide as
its widest item with its insets, rule and a scroll bar's room, once the tree has a text measure, and
240 units tall unless declared otherwise. A press below its rows keeps its selection, unlike a
table's (`Table::keepSelection`), and its column takes the width the bar would use while it has no
bar. `changed` runs after input changes the selection. The rows are measured each time it lays out
while its width is its content's, so a list of very many rows, such as the Viewer's playlist, is a
header-less table given a width, which asks only for the rows it shows.

### Color picking

`ui::colorPicker` builds a compact swatch and an ordinary hex field sharing one string
binding. It edits opaque colors written as `#RRGGBB`; both cases of hex digits are
accepted, and picker gestures write uppercase. The two are a row with the supplied key,
holding `swatch` and `hex`.

Pressing the swatch or Space on its keyboard focus opens a panel over the window's
controls. Drag the hue strip to choose a hue, and the spectrum to choose saturation
horizontally and brightness vertically. Drags clamp at the edges and continue outside
the panel and window until release. Arrows adjust saturation and brightness by .01;
Ctrl+Up/Down moves hue by one degree. Hue and saturation remain selected at black
through matching declaration updates. A changed external binding resynchronizes the
panel; replacing its binding, removing or disabling its swatch dismisses it.

Enter, Space, Escape, an outside press, window focus loss and input reset dismiss the
panel, retaining edits. Tab dismisses it and advances to the hex field. Wheel input
dismisses it without scrolling. The panel is the swatch's overlay: a [window host](#window-host)
shows it in a [popup](#popups) hanging below the swatch, 220 by 206 units, which may leave the
window; a tree with no host draws it inside the window, below the swatch or above it when there
is no room, and small windows clip its help.

Picker gestures write the binding before the optional guarded change action runs;
changing hue at black only moves the marker until brightness changes. Direct hex
editing uses the ordinary [text editing](#text-editing) contract, including clipboard
and undo, and does not invoke the picker's action. An incomplete or invalid hex value
shows a question mark on the swatch, and an empty one, as an optional setting left unset has, an
empty swatch; opening either starts from black. The caller owns
validation of direct edits before saving, as Settings does through its schema.

## Controls

A [`Control`](../../user-include/ui/control.h) is how a kind of element is measured, painted and
operated. An element's `control` is shared and immutable: its builder makes it, holding what
the declaration said that only its kind uses, such as a binding or a range, and it reads the rest
from the element. Its role is what it is to an [accessibility provider](#accessibility), and
`Control::valid` and `accepts` are how `Tree::update` checks a declaration: radio buttons sharing
a binding need different choices, a menu holds only items and separators, and only a menu holds
them; an etched line is the separator anything but a menu holds. What has to last between declarations, such as an open list's
highlighted row or a drag, is the node's `state`, which the control creates. A new declaration
keeps it while its control is of the same type, and the control's `updated` then brings it into
line with the new declaration.

The tree keeps what spans controls: focus, hover, held presses, Tab order, the default button,
the wheel's carried distance, and one overlay. It sends a key to the focused control, and a key
without Control that the control has no use for to its containers in turn, innermost first. A
press goes to the enabled control under the pointer (`Control::hits`), which takes it, holds the
control until the release activates it, or captures the pointer for a drag; a control that is not
`focusable`, such as a scroll region taking a press on its bar, does so without moving focus.
The wheel goes to the innermost enabled control under the pointer that takes it, and revealing
focus asks each container around it to show it (`Control::reveal`). A held part of an overlay or
a capture repeats on the scroll bar's schedule (`Control::repeating`). Enter goes to the
focused control when it takes Enter, and otherwise to the default button (`Control::enters`).
The root's control sees keys and pointer input before anything else but an overlay or a capture,
and sets the padding the tree is laid out within. A control can open an overlay with
`Tree::openOverlay`, drawn over everything and taking every key, press and motion, and the wheel
over it, until it closes: Tab, a cancel, the window losing focus or the node going closes it.
`Painter` draws boxes, rules, bevels and text in the framework's look for any control.

Every element is a control: labels, separators, etched lines, graphs and meters, which only show;
buttons, icons, check boxes, radio buttons and menu items, whose presses are holds; and the
slider, spin box, text field, path field, table, list box, tab control, combo box and color picker. `ColorPicker` and `ComboBox` answer what their
overlays show, and `TextField` a field's caret, selection and scroll. A slider's drag and a
field's selection drag are pointer captures. A radio group's members share one Tab stop through
`Control::tabStop`. Typing reaches the focused control through `Tree::text` and its
`Control::text`: a field inserts it, and a table finds a row by it. A control that edits text gives
the clipboard and plumbing its text through `Control::target`, and hears a cut or paste finish
through `Control::edit` (see [text editing](#text-editing)). Rows, columns, grids, scroll regions, menus,
status bars and [columns that scroll](#columns) are controls that place their children
([layout](#layout)). Scroll regions and menus scroll
themselves: their bars, the wheel, Up, Down and the page keys, and revealing focus all go through
the protocol, so an application's own container can scroll the same way. A menu, always a tree's
root, chooses and activates its items through the root's hooks, and draws its inset and rule as
its padding.

## Icons and alignment

`Icon` is a single role with a glyph, since every picture behaves the same way: a
fixed cell that is hit-tested and behaves as a toolbar button. The folder and file pictures are
for a [table](#tables)'s rows, and the back, forward and up arrows for a file browser's toolbar;
`Pictures::of` finds the picture for a glyph, and `Pictures::large` the one drawn for 32 units that a
table's tiles show, which the folder, file and share glyphs have. The cell is 22 units
square, except the battery's, which is 30 wide because the battery lies on its side; one declared
larger, with room for twice its picture or more, draws the picture at the largest whole multiple of
its size that fits, as a file's preview shows a page or a folder. Available
glyphs are declared by [`ui::Icon`](../../user-include/ui/controls.h).
A graph icon (`ui::graphIcon`) is 48 wide: its picture in the usual square, then a
[graph](#graphs-and-meters) of up to its last 24 readings, from 0 to 1, 24 units wide and 16 tall,
with no grid, as a [meter on the bar](../../services/meters.md) shows the processors' use beside a
chip.
The battery's middle shows what the icon's `Supply` names: the percentage `value` stands
for, in the faces' bold figures, or a charging bolt, or a mains-power plug. The caller
selects the symbol; the [Power service's battery](../../services/power.md#the-battery-on-the-bar)
uses the charging and AC-adapter states. It is drawn in the fill's color over the empty part and knocked out
of the filled part, so it reads across both. The pictures and the checkbox's tick come from the Controls
[icon set](../../icons/README.md), which callers load once with
`ui::Pictures::installed()` and pass to `ui::paint`. `Pictures` holds every icon in the set and
finds one by its name in [`<icons/controls.h>`](../../icons/README.md#adding-an-icon) with `find`,
or by glyph with `of`; nothing in its layout names an icon, so adding one to the set changes
neither it nor programs built against it. A new glyph is the picture in the set, a value at the
end of `ui::Icon`, and its name in `of`, and in `large` where it has a larger picture. The battery's level is filled by
code across the `level` anchor its picture declares, which reaches the outline, and the
middle is centered on it. An unfilled strip a pixel wide, or thinner than the outline, is filled,
so a battery nearly full looks full. Every picture is
[fitted](../drawing/README.md#fitted-icons) to whole pixels at the scale it is drawn at. A picture
missing from the set is not drawn, and without a figures face the battery shows no percentage.

An icon with an action is a control: nothing at rest, a raise under the pointer and a sink
while held. One without is a status display: no edge, and the normal color rather than the
grayed one. A
negative `value` draws an empty battery body with no percentage, meaning the firmware did
not report a level, which is distinct from a flat battery.

`Tree::cursor` names the cursor the control under the pointer, or the one holding a capture of
it, wants (`Control::cursor`, which is told where the pointer is): the I-beam over a text field, a
two-headed arrow over a table's column divider and while one is dragged, and the arrow elsewhere.
Where that control wants the arrow, or there is none under the pointer, the innermost container
around the pointer wanting another has it, as [layers](#layers) hide the cursor over a film while
its controls are hidden, which they say with `kHiddenCursor`. A caller passes it to `Window::setCursor` when it changes, or hides the cursor
with `Window::setCursorImage` and no pixels; see [cursors](../../services/windows.md#cursors).

`Tree::caret` is where the focused control's caret is (`Control::caret`), as far as it is in view. A
[window host](#window-host) passes it to `Window::setCaret` after each frame that moved it; see
[the caret](../../services/windows.md#the-caret).

`Element::label` on an icon or a slider describes it rather than being drawn, and is its name to
an [accessibility provider](#accessibility).

### Images

`ui::image` ([image.h](../../user-include/ui/image.h)) draws a picture the application has in hand,
an `SkImage`, as a decoded file is, rather than one of the framework's icons. It is drawn as large
as the room it is given allows, keeping its proportions, centered in it, and on whole device
pixels, but never at more than one of its pixels to a logical unit, so a small picture keeps its
size rather than blurring, or with `ImageSize::Pixel` to a device pixel, so it shows exactly the
pixels it has; the tree's scale (`Tree::scale`) says how many device pixels a unit is. With
`ImageSize::Fit` it is a pixel to a device pixel at most only in how it measures: it is drawn as
large as its room allows, larger than its pixels too, as a [preview](files.md#previews) a person has
resized draws what it shows until it is decoded again at that size, though only where the room is a unit or more larger than it both ways, so a room rounded up
to whole units around it leaves it sharp. Drawn a pixel to a device pixel, it is copied unfiltered;
otherwise it is smoothed, through mipmaps where it is drawn much smaller. Its content length is
that largest size, a pixel to a device pixel for `Fit`, so it fills only when declared to, and a
column gives it the height its width leaves room for. It takes no input, and an accessibility provider sees it as an icon that does nothing, named by its
`name`, with the picture's size; `Control::image` gives the picture. Damage hashes it by the picture's identity, so a new picture redraws it and the same one
does not.

Given an `Embedded`, the picture has an [embedded
surface](../../services/windows.md#embedded-surfaces) beneath it for another program to draw into,
in the window of whichever host lays the picture out: for a popup's content, as the Space preview's
is, the popup's own host rather than its owner's, which made the `Embedded`. Each layout records
where the picture is, in the window's pixels, and reports it to the tree (`Control::arranged`,
`Tree::embeds`). The first time a host's layout puts it anywhere, the host embeds a surface in its
window and hands the surface's channel to the `Embedded`'s `offer`, or an invalid channel where the
window cannot embed one, for the owner to pass to the program that draws; then it places the surface
beneath the picture before each commit that draws around it, and takes it off when no layout puts it
anywhere. Laid out by another host later, it is embedded and offered there again. The compositor
draws the surface beneath the window, so a host draws into [translucent
buffers](../../services/windows.md#translucent-windows) while it holds one, saying they are opaque
around its surfaces where its face is opaque, so the compositor draws nothing below the rest of the
window. The picture is drawn until the owner sets the `Embedded`'s `showing`, once the other
program's drawing shows on the surface, and is then left out, its area cleared to transparent, so
the surface shows through and whatever is drawn over the picture, as a film's controls are, is drawn
over it. So until then, and
where the window could not embed a surface, the picture shows in its place. A
[preview](files.md#films) shows a film this way.

A row shares its remaining width among zero-width children, so `spacer` (an empty
label) provides right alignment without an alignment property. The desktop bar uses
one to put its launcher on the left and its clock and icons on the right.

### Text editing

Compact fields use their label as an empty-field hint and omit the separate caption.
Single-line fields accept well-formed UTF-8 without control characters, replacing any
selection on insertion or Backspace/Delete; text that is not is refused whole.
`FieldOptions::maxLength` limits the resulting edited value in bytes (4096 by default);
deletion remains possible for an externally supplied longer value. Settings caps its
fields to declared schema limits; other callers choose their own, as the Shell's workspace
name does at 64 bytes. Values are drawn shaped, with fallback, by [drawing::Text](../drawing/README.md#text).
`FieldOptions::secret` masks each character with an asterisk; painting, caret hit testing,
selection geometry and horizontal scrolling measure those mask glyphs. Secret
fields retain ordinary editing and paste, but expose no selection for copy or cut,
including in their context menu. Callers release their tree's editing history when
closing a credential dialog; masking does not provide a secret store.

`FieldOptions::finished` runs when an edit in the field is finished: focus moves from it to another
control, or the window loses focus (`Control::left`, which the tree calls once focus is elsewhere,
after `interrupted`). A press within the focused field does not finish it. A form that saves what
is typed once it is complete, as [Settings](../../apps/settings/README.md#saving) does, sets the
field's action, which Enter runs, to the same; a spin box's `SpinOptions::finished` and a color
picker's hex field, which runs the picker's `changed`, follow the same rule.
`FieldOptions::changed` runs as input changes the value, once the binding holds it, as a field that
narrows a list needs. A field whose `FieldOptions::asked` is a new number takes the keyboard, with
all of its value selected, as it is laid out.

Left/Right collapse a selection toward that edge, or move one character. A character
here is what a person sees, a grapheme cluster from [drawing::breaks](../../user-include/drawing/text.h):
an accent and its letter, a flag or a family of joined emoji moves, deletes and masks as
one. Home/End go to the ends. Alt+Left goes to the start of the word before and Alt+Right to the end
of the word after, and Alt+Backspace and Alt+Delete delete to there, by Unicode's word boundaries
(UAX #29), in which each punctuation mark is a unit of its own and white space between words is
skipped. Shift extends from the selection anchor. Ctrl does the same as Alt with these four keys
(`KeyPress::byWord`), though Ctrl+Left/Right without Shift reach a window only while it has
[captured](../../services/windows.md#workspaces) the pointer or keyboard.

Control with a letter moves and deletes as it does on macOS and in Emacs, wherever text is edited
([keys.h](../../user-include/ui/keys.h)):

| Keys | The same as |
|---|---|
| Ctrl+A, Ctrl+E | Home, End: the start or end of the line |
| Ctrl+B, Ctrl+F | Left, Right: a character back or forward |
| Ctrl+P, Ctrl+N | Up, Down: a line up or down, or in a spin box a step |
| Ctrl+H, Ctrl+D | Backspace, Delete: the character before or after |

Ctrl+K deletes from the caret to the end of the line, or the selection when there is one. What it
deletes does not go to the clipboard.

A double click selects the word, run of white space or mark under the pointer. Super+A selects the whole value.
Super+Z or Ctrl+Z undoes, and Super+Shift+Z, Ctrl+Shift+Z or Ctrl+Y redoes. Adjacent typing and repeated ordinary
deletions group into undo steps; selection replacement and bulk insertion are separate
steps. History retains at most 100 steps and survives matching declaration updates,
while a different binding, externally changed value or changed length limit clears it.

A click places the caret at the nearest measured boundary, Shift+click extends the
selection, double-click selects a word and triple-click selects the whole field.
Double-click drag extends by words. The physical adapter groups clicks within 500 ms
and four logical units. Selection drags continue outside the window until release,
focus loss or input reset. Motion past an edge reveals the active end; there is no
stationary-pointer auto-scroll timer. The retained horizontal viewport moves only
when needed to reveal the caret or accommodate layout/text changes.

Right-clicking an enabled text field (`Tree::context`) opens Cut, Copy and Paste at the pointer,
a [context menu](#context-menus). A click within the selected text preserves the selection;
elsewhere it places the caret without starting a drag. Cut and Copy are disabled without a
selection. Paste remains enabled and an empty or unavailable clipboard leaves the field unchanged.
A command asks for its edit with `Tree::requestEdit`, which whatever reads the window's input
carries out as it would the window's own editing request, with the same normalization, validation
and undo rules as keyboard editing. A control can also ask for text of its own to be copied with
`Tree::requestCopy`, as an [editor](editor.md#the-clipboard)'s yank does. The field keeps its selection while the menu's popup has
focus. A change to the field's value or selection closes the menu. Settings, the Shell launcher
and workspace rename dialog have it through their window hosts.

`Tree::measure` must use the same face as painting for accurate pointer placement;
without a measure, interaction assumes eight logical units per character. Selection
uses the active selection colors while the field has keyboard focus and a muted
fill on window focus loss. Caret rules align to the drawing target's device pixels.
`Tree::text` is separate from physical key navigation. The input adapter inserts the text each key
event carries ([keyboard text](../../services/windows.md#keyboard-text)), and none while Control or Alt
is held, when it passes the key as a chord instead. Text inserted without a key
([inserted text](../../services/windows.md#inserted-text)) goes in whole, whatever is held.
Super+C/X/V copy, cut and paste through the [session clipboard](../../services/windows.md#clipboard).
The compositor delivers standard editing requests on the window input queue.
Ctrl+C/X/V do not invoke clipboard operations. Copy and cut use the selection, which the focused
control gives as its `TextTarget`; with none, they leave the clipboard unchanged. Cut deletes only
after a successful write. The control decides what a paste takes: a field takes the first line,
changes tabs to spaces, and rejects unsupported bytes or an over-limit resulting value atomically.
An empty paste preserves selection. Edit completions check the same control, value, revision and
selection, and are discarded after input reset or window focus loss. Cut and paste are separate
undo steps.
Super+A selects everything in the focused control (`Tree::selectAll`): a field's text, or every
row of a table that selects more than one. Super+Z and Super+Shift+Z undo and redo in it
(`Tree::undo`). Super+F asks what to find in it, Super+G and Super+Shift+G go to the next and
previous match, and Super+Shift+F asks what to replace (`Tree::search`), which only an
[editor](editor.md#keys) answers. None is a clipboard edit, so `Input::accept` carries them out at
once.
Super+Shift+O asks for what the focused control's target names to be
[plumbed](../../services/open.md#plumbing): a field's selection, or all of its text when nothing is
selected. `Input` keeps it until `takePlumb`, and a secret field gives nothing.

Whatever reads the window's input calls `Input::clipboard` whenever `clipboardPending()` is
true after an event, as the [window host](#window-host) does; its result reports whether
editing changed. It also takes `Tree::takeEdit` after each event and passes it to `Input::accept`
as the matching editing request, and `Tree::takeCopy` to `Input::copy`. This uses the existing Window lifetime rather than spawning
detached tasks.
There is no composition protocol or input method; key text comes from the compositor's US
[keymap](../../services/windows.md#keyboard-text).

The adapter clears modifier state on focus transitions and on the window
protocol's [input reset](../../services/windows.md#input).
Control focus survives window focus changes, while keyboard dispatch and its
visual focus indicator are inactive while the window is unfocused.

### Path fields

A path field (`ui::pathField`) is a compact [field](#text-editing) holding a path, for an address
bar, that shows it as its parts while focus is elsewhere. Each part (`ui::Crumb`) is drawn as a
toolbar's icon is, flat at rest, raised under the pointer and sunk while held, with a triangle
between it and the next, and the release of a press on it runs its action. Where the parts do not
all fit, the first give way to a « button whose [menu](#context-menus) lists them, and a last part
too long for the field alone is cut off and shown whole in a tooltip. At least 24 units after the
last are left for a press that edits the path.

A press beside the parts, or focus arriving by Tab or from the application, edits the path as text
with all of it selected. Enter runs the element's action, and focus stays, so that a path that turns
out not to be there can be corrected. Editing ends, with focus going to the control `Crumbs::after`
names, at Escape and when a declaration has another `Crumbs::edition`, which the application changes
once it shows the path typed. The builder's `finished` runs as focus leaves, as a field's does, for
the application to put back the path it shows. `Crumbs::changed` runs as input changes the path, for
the application to say what completes it (`Crumbs::completion`): while the value is what it was made
for and the caret is at its end, the rest is drawn after the caret in gray, and Tab, Right or End
takes it.

A press on a part gives focus to the control `after` names as well, and a middle press runs the
part's `Crumb::aside`. To an accessibility provider the
field is a text field whose value is the path.

## Accessibility

`Tree::accessible` gives the tree as an accessibility provider would see it: a node for each
element, in declaration order, with its path, its bounds and the
[`Semantics`](../description/README.md#the-vocabulary) its control reports through
`Control::semantics`, and `Tree::semantics` gives one node's. Every
node has a role and is enabled, focusable, focused or held as input sees it; its name is its
text, or the description an icon or slider gives instead of drawing one, and its tooltip is its
description. A text field's value is its text, in asterisks when it is secret; a combo box's is
its choice, with its choices as options; a slider's its value, with its range; a color picker's
its color; a battery's its percentage, and whether it is charging or plugged in; a tab control's
the chosen tab's title, with the titles as options; a meter's its level as a percentage; and a
graph's or a graph icon's what it says it reads. A label in the heading style says that it is one.
Check boxes,
radio buttons and marked menu items report whether they are checked, combo boxes and color
pickers whether they are open, a scroll region how far it can scroll and has, and the default
button that it is.

A provider asks for something with `Tree::act`. `Act::Focus` moves focus to anything focusable
and reveals it. `Activate` does what Space or a press would: presses a button or icon, toggles a
check box, selects a radio button, activates a menu item, or opens a combo box's list or a color
picker's panel; it runs a text field's action, as Enter in it does, for one that has one. `Increment` and `Decrement` move a slider a step
and a scroll region a line, and `Expand` and `Collapse` open and close a list, a panel, or the rows
beneath an outline's selected row. Each
node's `actions` say which it takes.

`Tree::set` gives a node a value as typing or choosing it would, in the text its semantics report:
a field's or spin box's text, a slider's number, a combo box's choice, `on` or `off` for a check
box, `on` for a radio button, a color picker's `#RRGGBB`, or a table's row by its first cell. Its
control takes it with `Control::set`, refusing what a person could not give it, and says it takes
values with `Semantics::settable`;
[automation](../automation/README.md#the-protocol) lists what each takes.

The [window host](#window-host) serves these to programs outside the process, as
[automation](../automation/README.md), which also reports when the tree changes.

## Window host

[`ui::WindowHost`](../../user-include/ui/host.h) shows a declared tree in one window and keeps
it current. The owner gives it a view function that builds the declaration, the `Fonts` and
`Pictures` it draws with, the colors to draw in, and options. The owner opens `window()` in
whatever role it needs, such as a tiled window, the desktop panel, or another window's anchored
popup or dialog, then calls `start`, which builds the first declaration so the owner can move
focus into it.

Closing the window, as its close button and Super+Q ask, ends the host as `Closed` unless
`Options::intercept` takes the event. Super+W that neither a control nor a command took asks for the
same.

The host reads the window's input into the tree through an `Input`, first passing each event to
a `TooltipPopup` when `Options::tooltips` is set, and shows the tree's overlay and declared
popups in [popups](#popups) of its own. After an event that changed the tree, it calls the view function again and updates the tree. It
services clipboard requests, sends what Super+Shift+O asked for to `Open.plumb` with
`Options::plumbFolder` and tells `Options::plumbed` the answer, sets the cursor the tree asks for, after input and after each frame a rebuild without input presents, and repeats a held scroll arrow
or channel on the scroll bar's schedule. It starts the drags controls ask for and answers drags over
the window ([drag and drop](#drag-and-drop)), drawing a drag's icon in the window the compositor
gives it: the picture beside the label on the selection color, at about two thirds opacity, at
most `window::kMaximumDragIcon` units wide, until the drag ends. A changed configuration drops a held press and
rebuilds. Each frame measures text with the faces sized for the window's scale, lays the tree
out at the window's size less `Options::footer`, finds what changed with a
[`Damage`](#drawing-and-shutdown), paints that and what the acquired buffer lacks, lets
`Options::decorate` draw over it, and commits the changed pixels as damage. Nothing is drawn while
nothing has changed. The `ui` [trace category](../trace.md) records each rebuild, update, layout,
damage pass, paint and commit.

An action that starts asynchronous work, such as saving what a form edited, hands it to
`perform`, as an awaitable such as a `base::Async` that the host makes and awaits on a later
executor turn. The host rebuilds the declaration when the work finishes, as it does after input,
and counts the work toward `idle` until then, so draining the host waits for it; the work should
end promptly once its owner stops. Settings saves this way. Other changes that do not arrive as
this window's input, such as a service notification or a settings watcher, call `invalidate`. `Options::intercept` sees each
event before the host does and can consume it, and `Options::handled` hears each one after. Unless
`Options::automation` is off, as it is for the windows on the trusted path, the host offers the
window's controls to programs outside it ([automation](../automation/README.md)), and its popups
offer theirs. A host
given the window's [commands](commands.md) (`Options::commands`) refreshes them with every rebuild,
runs the one bound to a key or standard request no control took, and rebuilds after any of them
runs.

`setStatus` says what the window's program is doing, for the marks the desktop shows
([status.md](../../services/status.md)). The host tells the compositor the latest, and `status` is
none again once a person has looked at one that only says there is something to see. `setRestore`
says how the program comes back to the window after a restart
([restore.md](../../services/restore.md#restore-records)), and likewise tells the compositor the latest;
a view can call it as it builds, since what has not changed is not told again.

When the compositor asks the window to close, its input or configuration connection ends, or a
frame cannot be acquired, painted or presented, the host stops itself and reports which through
`Options::ended`, logging all but a close. What that means is the owner's decision: Settings
exits, while a menu is dismissed. `stop` ends drawing, input and popups. The owner waits for
`idle`, through `Options::idle` or `drain`, before closing and destroying the host, and counts
it in its executor's shutdown condition. Callbacks must not destroy the host.

[Settings](../../user-include/ui/settings/window.h) shows its window this way, as does an
application's settings window, and the
[Shell](../../apps/shell/main.cpp) its bar, whose menus, sliders and dialogs are
[declared popups](#declared-popups).

### Declared popups

A view shows a window on an element's behalf by adding a [`Popup`](../../user-include/ui/controls.h)
to its `Element::popups`: `ui::popup` hangs below the element as an
[owner-anchored popup](../../services/windows.md#anchored-popups), lined up with its start,
center or end, or below the bottom of the element's window with `belowWindow`, `ui::dialog`
opens a dialog of the element's window, and `ui::hud` opens a
[HUD surface](../../services/windows.md#hud-surfaces), which only the desktop panel's window can
open and which the compositor places by `Popup::place`, as the launcher is placed, or over the content
of the window `Popup::over` names, as keyboard hints are. A toast opens without the keyboard, takes
it when its window is activated, and stays when it loses it. The popup's `content` is an ordinary
declaration, which may declare popups of its own. Popup IDs are unique within a declaration. A
popup with `focus` takes keyboard focus on its first control when it opens, and one with `focusOn`
on the control that path names, as a file dialog focuses its table or its name field. With
`selectText` as well, the focused control's text is selected, so typing replaces it, as the
shell's Rename Workspace dialog selects the name.

A dialog declared `modeless` opens a [modeless dialog](../../services/windows.md#dialogs),
which leaves the window its presses and its keyboard, so its owner answers keys for it, as the
[preview of a file](files.md#previews) answers Escape. A dialog's caption follows its declaration's
`title`. A modeless dialog declared `fullscreen` is shown over the whole display: the host asks the
compositor each time a declaration changes it, and the compositor grants it while the owner's
window has the focus ([windows](../../services/windows.md#layout-and-decorations)). A person can
still take it out, as with Super+Enter, and a refused request leaves it as it was, so
`fullscreened` hears whether it is, as its configuration says, each time that changes however it
came about, and the host rebuilds the declaration for the owner to declare it so.

A dialog with `fit` is sized to what it shows: each declaration asks it for a size within the room
it may take (`Room`), the most content a floating window may have on the screen, as the window's
own [configuration](../../services/windows.md#window-and-buffer-lifetime) gives it, with the
screen's scale and the fixed-width cell, and the dialog is given each new size at once. Once a
person resizes it by its frame, it keeps their size until it closes, so it is sized to what it shows
again only when it is next opened. Until then the room says it was resized and gives the size its
content has (`Room::resized`, `Room::given`), and each change to it rebuilds the declaration, so
what the dialog shows can follow the size a person gives it. A preview sizes itself so. `Room::tall`
says how tall what is declared would be at a width (`Tree::tall`), for a dialog as tall as what it
shows, and the declaration is rebuilt when the window's text changes size, since that changes the
answer.

`ui::question` declares a dialog that asks or says something: a paragraph, and anything else it is
given, over the buttons that answer it. It is as tall as they are, up to the room there is, so a
file's name in the text can be of any length. It takes the keyboard, and Escape dismisses it.

The host opens a popup when a declaration first includes it, once its window has presented a
frame to place it by, and gives it a window host of its own that draws with the same fonts and
pictures, and the same colors unless `Popup::colors` gives its own, as a HUD surface's
`hudColors` do. A popup's `intercept` sees its input before its host does. Each later
declaration updates the popup's tree and colors; a size change waits until it is opened again,
except a HUD surface's, which is sent at once and placed again by the compositor, and a fitted
dialog's (above). The popup draws nothing from such a declaration until the compositor has answered
and the declaration has been rebuilt for the size it gave, so no frame shows what was declared for
one size at the other. An owner that resizes a host's window itself does the same with
`WindowHost::hold` and `WindowHost::release`, as an
[application menu](launcher.md#application-menus) does. Input that changes a popup's tree, or any
other rebuild of it, runs the top-level view again, so the whole family of windows is declared from
one place. When a declaration leaves a popup out, the host stops its host and releases its window
once the work drains. A popup that has opened is reachable through `WindowHost::popup`.

The person or the compositor can also close one: an anchored popup or an interactive HUD surface
that loses focus, other than a toast (`HudPlace::Toast`, `HudPlace::LockedToast`), one whose
close button is pressed or that the compositor withdraws, one with `escape` set when Escape is
pressed, or one whose window ends. The host then invokes its `dismissed` action and rebuilds,
and it stays closed while declarations still include it, so a view that ignores the dismissal
does not reopen it at once. The `failed` action, or `dismissed` without one, hears a popup that
could not open, such as an anchored popup of an unfocused window. An anchored popup's or HUD
surface's element is the [popup trigger](#menus) for the press that dismisses
it, so that press does not reopen it. Tooltips stay hidden while the window shows a popup.

## Drawing and shutdown

`ui::paint` takes a caller-owned `SkCanvas`, the `ui::Faces` it draws regular and tabular text,
headings and figures with, which also fix the scale it draws at, the `ui::Pictures` it draws icons with, and the colors
to draw in. It requires no pixel mapping or
presentation API. The [window host](#window-host) separately wraps an acquired CPU frame, paints
what changed, destroys the raster wrapper and commits the lease with those pixels as damage. It
describes its window's pixels as the space the window's output composes in (`Window::setColor`
with `kPreferred`) and tags the wrapper with that space (`drawing::spaceOf` of the configuration's
`colorPrimaries`), so Skia converts the palette's sRGB colors, and pictures from the spaces they
say they are in, as it paints them, and draws everything again when the space changes. Where
the compositor refuses the description, it draws in sRGB. Overlay popups, tooltips and the
images dragged items show draw in sRGB, which the compositor converts; see
[color management](../../services/color.md#the-window-library-and-the-toolkit).

[`ui::Damage`](../../user-include/ui/paint.h) finds what changed. Each frame it draws the tree on a
canvas that keeps, instead of pixels, a hash of every drawing operation, with the matrix and clip
it is drawn under, and the pixels it could cover: piece by piece, for each node's own drawing
without its children, the window's background, the root's padding, the overlay, the outline a
[HUD palette](style.md#hud-surfaces) asks for and the owner's decoration. A piece that is new, gone, or hashes differently from the frame last presented
damages what it covered then and covers now; a new size or scale damages everything. Paths are
hashed by their geometry, and images and text by identity, since icons and shaped text are kept
between frames. An operation it cannot hash, such as one with a shader as the color panel's gradients
have, or a clip that is not a rectangle, makes its piece count as changed every frame, so its
pixels are always drawn. `stale` adds what the commits since an acquired buffer was shown changed,
from its [age](../../services/windows.md#client-frames), remembering four; an older or new buffer
is drawn whole. The host clips painting to that region, so whatever overlaps it is drawn again
over it, and commits the changes, or the box around them past sixteen rectangles, and an empty
list when nothing changed. Host tests check that drawing only the damage gives the same pixels
as drawing everything, with one buffer and with two, through hover, presses, typing, toggling,
scrolling and an overlay.

Settings overlaps its window host's input, configuration and presentation with a timer-backed
preview update on one executor. Closing first cancels the view token, stops the host and closes
the timer. The executor continues until the host is idle and all application coroutines finish,
including timer cancellation delivered through its port. The owner then drains ready continuations before closing and destroying
resources. This exercises cancellation on the existing executor. Work on other threads reaches the
UI thread through [`Executor::post` and `Delivery`](../executor.md#other-threads), and a window
host draws its result when that work was handed to `perform`.

### Popups

A window host shows everything a window opens above itself through one mechanism: an
[owner-anchored popup](../../services/windows.md#anchored-popups) with a window host of its own,
counted in the owner's `idle` until it drains. A [declared popup](#declared-popups) shows a
declaration of its own. An overlay shows itself when its control asks, through
`Control::overlayPopup`, for a popup hanging from an anchor at a size: the combo box's list, the
color picker's panel and a text field's menu do. The host claims the overlay with
`Tree::hostOverlay` before the popup opens, so the window's painting leaves it out, gives it the
area the popup was granted with `Tree::overlayViewport`, which the overlay lays itself out in
(`Control::overlayPlaced`), and paints it there with `paintOverlay`. The popup's input goes to the
owner's tree in the owner's coordinates, through an `Input` of the popup's own, so a press on a
combo box dragged into its list and released on a row chooses it, as the grab sends the owner the
release. The popup takes the focus: the owner losing it, or the pointer leaving the owner for it,
closes nothing, and the owner taking the focus back, as a click on it does, closes the overlay
first. The popup's closing, focus loss or lost input closes the overlay, and the overlay closing
closes the popup and gives the overlay back to the window. A popup that cannot open, as when the
owner is not focused, closes its overlay. Owner placement changes dismiss popups.

[Tooltips](#tooltips) keep a host of their own, `TooltipPopup`, since they are passive and
timed.

## Tooltips

Declare plain hover text in `Element::tooltip`; newlines separate rows. `Tree::tipAt`
hit-tests clipped bounds, including passive labels and icons, without changing keyboard focus
or the ordinary control hover state, and answers a [`Tip`](../../user-include/ui/controls.h):
what it is for, its text, and where. Tooltips can also explain disabled controls. Held presses,
open combo lists and color panels suppress tooltip hit testing.

A control can also have a tip *in place* (`Control::tip`): text it drew cut off, which shows
whole over where it was drawn, in the same face and at the same place, inside a flat border, as
soon as the pointer is over it. A [table](#tables) has one for each cell whose text its column, or
the rows' right edge, cuts off, so a name too long for a list can be read by pointing at it; its
target names the row and column, so moving to another cell shows another. Where a control has
one, it stands in place of the element's own tooltip.

[`TooltipPopup`](../../user-include/ui/popup.h) hosts a tip in a
[passive anchored popup](../../services/windows.md#anchored-popups), which pointer input passes
through to the window beneath: an element's tooltip after a 500 ms hover delay, with four
logical units of spacing below the target, and a tip in place at once, its popup's top left
corner on an anchor of no height at its border's corner (`inPlaceTipCorner`).
Send parent events to `accept` before `Input::accept`, and call `refresh` after declarations and
layout change. Leaving or lost input cancels the hover. Buttons, keys, scrolling and owner
focus loss dismiss the tooltip and suppress that target until a pointer crossing. Text updates
redraw an existing tooltip; increased preferred size, a tip in place changing width, or changed
anchor bounds close it and start again. The size and paint callbacks can use `tooltipSize` and
`paintTooltip`, which measure with the current face and draw text with padding and a flat border,
breaking it at newlines and at spaces to keep the tooltip at most 320 units wide, and
`inPlaceTipSize` and `paintInPlaceTip` for a tip in place, on one line however long. Text is
clipped to the granted area; interactive tooltip contents are not implemented.

The host retains its timer, popup and scheduled coroutines until they finish. Call `stop`, then
wait for `idle`/the idle callback or drain before destroying it, its tree, drawing resources or
owner. Applications should include this work in their executor shutdown condition and call
`dismiss` before opening an interactive popup. A window host with `Options::tooltips` does both,
and `quietTooltips` dismisses tooltips while the owner's other windows have the pointer's
attention.

## Appearance

The colors and fonts come from the `system.appearance` settings; [the visual style](style.md)
says where each is used. [`ui::Appearance`](../../user-include/ui/appearance.h) holds them, with the
schema's defaults built in so a program that cannot read the settings draws the same. A program
keeps a `ui::AppearanceSettings`, which opens the domain, and calls `follow` to hear about saved
changes. A [`ui::Fonts`](../../user-include/ui/fonts.h) opens the font `Appearance::ui` names and
the same family in bold, follows the appearance with `restyle`, and sizes a `ui::Faces` for each
window scale with `at`, keeping each scale's until the appearance changes: the UI font at its size for controls' text, the same with tabular figures
([drawing](../drawing/README.md#text)) for numbers that line up, the bold at a fixed size
for figures, the size the battery's picture is drawn to hold, and the fixed-width font
(`Appearance::monospace`) an [editor](editor.md#laying-out-text) draws in. The window host gives the tree that
font's cell (`Tree::cell`) as it gives it the measure. The program gives its `Fonts`,
`Pictures` and colors to its window hosts, which size the faces for each frame and pass them to
`paint`. The compositor, which does not draw with
`paint`, opens and sizes its fonts itself for window frames, the desktop and the caption font.

## Validation

`meson test -C build/aarch64 'declarative controls' --print-errorlogs` runs host
checks for bindings, owner cancellation, identity, focus, hover, editing, scrolling,
accessibility, damage and raster clipping at narrow widths and multiple scales. Recorded pictures are
replayed after destroying their text and compared with direct
painting. The host executable also accepts a PPM output path for visual inspection,
with a color panel preview at `<path>.color.ppm` and a table at `<path>.table.ppm`.

The target window tests exercise Settings through the window RPC path: input
queue recovery, bound editing, focus through resize, idle frame counts, normal
async completion and close during pending presentation and async work. They also
launch `Settings --smoke` through the Loader. Run with `tools/run.py test <arch>
--headless`, both architectures, with and without `--hardware`. These tests do not
replace human keyboard, focus and accessibility checks or establish performance
guarantees.
