#include "../files/sidebar.h"
#include "../files/trashview.h"
#include "../shell/model.h"
#include "../shell/toasts.h"
#include "arrangement.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPictureRecorder.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <drawing/glass.h>
#include <drawing/raster.h>
#include <fcntl.h>
#include <filesystem/name.h>
#include <fstream>
#include <functional>
#include <icons/controls.h>
#include <icons/cursors.h>
#include <iterator>
#include <sys/stat.h>
#include <tuple>
#include <ui/appearance.h>
#include <ui/editor/editor.h>
#include <ui/files/dialog.h>
#include <ui/files/info_window.h>
#include <ui/files/notice.h>
#include <ui/files/preview_window.h>
#include <ui/files/renaming.h>
#include <ui/fonts.h>
#include <ui/image.h>
#include <ui/paint.h>
#include <ui/settings/form.h>
#include <unistd.h>

namespace desktop::settings {
namespace {
// The family text is drawn in, which drawing::installedFonts() reads from the source tree.
constexpr const char *kFamily = "Noto Sans";

int failures = 0;
void check(bool condition, const char *message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    ++failures;
  }
}

// Control with the key that types `text`, as Input passes a chord: Control+Z is "z".
ui::KeyPress control(std::string text, bool shift = false) {
  return {.key = ui::Key::Character, .shift = shift, .control = true, .text = std::move(text)};
}

// A press and a release in the same place, which is what activates a control.
bool click(ui::Tree &tree, float x, float y) {
  bool pressed = tree.press(x, y);
  return tree.release(x, y) && pressed;
}

// A field's edit is finished once focus leaves it for another control or the window loses focus,
// and not by a press within it; a spin box's step runs its action rather than its finish.
void finishing() {
  ui::Lifetime owner;
  ui::State<std::string> text("");
  ui::State<std::string> number("1");
  int finished = 0, stepped = 0, numbered = 0;
  ui::Tree tree;
  tree.update(ui::column(
      "root",
      {ui::field("name", "Name", text.bind(),
                 {.compact = true, .finished = {owner.token(), [&] { ++finished; }}}),
       ui::spinBox("count", "Count", number.bind(),
                   {.minimum = 0, .maximum = 10, .finished = {owner.token(), [&] { ++numbered; }}},
                   {owner.token(), [&] { ++stepped; }}),
       ui::button("other", "Other", {owner.token(), [] {}})}));
  tree.layout(300, 200);
  auto name = tree.find("name")->bounds;
  click(tree, name.x + 4, name.y + 10);
  click(tree, name.x + 8, name.y + 10);
  check(ui::names(tree.focus(), "name") && finished == 0,
        "a press in the field focused does not finish its edit");
  check(tree.key(ui::Key::Tab) && ui::names(tree.focus(), "count") && finished == 1,
        "Tab to the next control finishes it");
  check(tree.key(ui::Key::Up) && number.get() == "2" && stepped == 1 && numbered == 0,
        "a spin box's step runs its action rather than its finish");
  auto other = tree.find("other")->bounds;
  click(tree, other.x + 4, other.y + 4);
  check(numbered == 1, "a press on another control finishes the spin box's edit");
  click(tree, name.x + 4, name.y + 10);
  tree.focusWindow(false);
  check(finished == 2, "the window losing focus finishes an edit");
  tree.focusWindow(true);
}

void editing() {
  {
    ui::State<std::string> named("report.txt");
    ui::Tree naming;
    naming.update(ui::field("name", "Name", named.bind(), {.selected = {{0, 6}}}));
    check(ui::TextField::anchor(*naming.find("name")) == 0 &&
              ui::TextField::caret(*naming.find("name")) == 6,
          "a new field selects what its options say");
  }
  ui::State<std::string> value("one two_three, four");
  ui::Tree tree;
  auto view = [&] { return ui::field("edit", "Name", value.bind(), {.compact = true}); };
  tree.update(view());
  tree.measure([](std::string_view text) { return float(text.size()) * 8; });
  tree.layout(240, 40, 4);
  auto x = [](size_t at) { return 8 + float(at) * 8; };
  click(tree, x(2), 12);
  check(ui::TextField::caret(*tree.find("edit")) == 2,
        "pointer places caret by measured glyph advances");
  tree.press(x(1), 12);
  tree.hover(x(3), 12);
  tree.unhover();
  tree.release(x(3), 12);
  check(tree.textTarget()->selected == "ne", "selection drag survives leaving the window");
  tree.key(ui::Key::Right);
  check(ui::TextField::caret(*tree.find("edit")) == 3 &&
            ui::TextField::anchor(*tree.find("edit")) == 3,
        "an arrow collapses selection toward its direction");
  tree.key(ui::Key::Right, true, false, true);
  check(tree.textTarget()->selected == " two_three",
        "Ctrl Shift moves the active end to the next word's, which holds underscores");
  auto byWord = [&](ui::Key key) {
    ui::KeyPress press;
    press.key = key;
    press.alt = true;
    return tree.key(press);
  };
  byWord(ui::Key::Left);
  check(ui::TextField::caret(*tree.find("edit")) == 0 && tree.textTarget()->selected.empty(),
        "Alt Left goes to the start of the word before a selection, which it ends");
  check(byWord(ui::Key::Left), "and is the field's even where it goes nowhere");
  byWord(ui::Key::Right);
  check(ui::TextField::caret(*tree.find("edit")) == 3, "Alt Right goes to a word's end");
  tree.key(control("f"));
  check(ui::TextField::caret(*tree.find("edit")) == 4, "Control+F goes a character forward");
  tree.key(control("b"));
  check(ui::TextField::caret(*tree.find("edit")) == 3, "and Control+B back");
  tree.key(ui::Key::Right, true, false, true);
  tree.text("X");
  tree.text("Y");
  check(value.get() == "oneXY, four", "typing replaces selection then inserts at the caret");
  tree.key(control("z"));
  check(value.get() == "oneX, four", "selection replacement is its own undo step");
  tree.key(control("z"));
  check(value.get() == "one two_three, four" && tree.textTarget()->selected == " two_three",
        "undo restores the text and selection");
  tree.key(control("y"));
  tree.key(control("y"));
  tree.key(ui::Key::Home);
  tree.text("A");
  tree.update(view());
  tree.text("B");
  tree.key(control("z"));
  check(value.get() == "oneXY, four", "typing groups survive declaration updates");
  tree.key(ui::Key::Home);
  tree.key(ui::Key::Delete, false, false, true);
  check(value.get() == ", four", "Ctrl Delete removes a word at the caret");
  tree.key(ui::Key::End);
  tree.key(ui::Key::Backspace, false, false, true);
  check(value.get() == ", ", "Ctrl Backspace removes the previous word");
  value.set("one two three");
  tree.update(view());
  tree.key(ui::Key::Home);
  byWord(ui::Key::Right);
  byWord(ui::Key::Delete);
  check(value.get() == "one three", "Alt Delete removes to a word's end, past the space before it");
  byWord(ui::Key::Backspace);
  check(value.get() == " three", "Alt Backspace removes to a word's start");
  tree.key(control("d"));
  tree.key(ui::Key::Right);
  tree.key(control("h"));
  check(value.get() == "hree", "Control+D removes the next character and Control+H the one before");
  tree.key(ui::Key::Right);
  tree.key(ui::Key::Right, true);
  tree.key(control("k"));
  check(value.get() == "hee", "Control+K removes a selection");
  check(tree.key(control("k")) && value.get() == "h" && !tree.key(control("k")),
        "or else what follows the caret");
  value.set("one two_three, four");
  tree.update(view());
  check(!tree.key(control("z")), "external bound values discard stale edit history");
  tree.key(ui::Key::End);
  tree.text("!");
  check(tree.undo() && value.get() == "one two_three, four" && tree.undo(true) &&
            value.get() == "one two_three, four!" && tree.undo() && !tree.undo(),
        "the window's undo and redo are the field's");
  check(!tree.search(), "a field is not searched");
  tree.press(x(5), 12, false, 2);
  tree.release(x(5), 12);
  check(tree.textTarget()->selected == "two_three", "double click selects a word");
  tree.press(x(5), 12, false, 3);
  tree.release(x(5), 12);
  check(tree.textTarget()->selected == value.get(), "triple click selects the whole field");
  tree.key(ui::Key::Home);
  tree.press(x(3), 12, true);
  tree.release(x(3), 12);
  check(tree.textTarget()->selected == "one", "Shift click extends the existing anchor");
  auto before = value.get();
  check(tree.context(x(3) - 1, 12) && tree.textTarget()->selected == "one" &&
            ui::names(tree.overlay(), "edit"),
        "context click preserves selection through the last selected glyph and opens a menu");
  // The menu opens at the pointer: Cut, Copy and Paste, chosen by the arrows or the pointer.
  check(tree.key(ui::Key::Down) && tree.key(ui::Key::Enter) && tree.overlay().empty() &&
            tree.takeEdit() == ui::Tree::Edit::Cut && value.get() == before,
        "the menu's Cut asks for the edit, leaving the clipboard to whoever reads the input");
  tree.context(x(3) - 1, 12);
  check(!tree.text("z") && value.get() == before, "an open menu takes typing");
  check(tree.key(ui::Key::Escape) && tree.overlay().empty() && !tree.takeEdit(),
        "Escape dismisses the menu without an edit");
  tree.context(x(3) - 1, 12);
  tree.press(230, 12);
  check(tree.overlay().empty(), "a press outside the menu dismisses it");
  tree.release(230, 12);
  check(tree.textTarget()->selected == "one", "context click does not begin a selection drag");
  check(tree.context(x(5), 12) && tree.textTarget()->selected.empty() &&
            ui::TextField::caret(*tree.find("edit")) == 5,
        "context click outside selection places the caret");
  tree.key(ui::Key::Down);
  tree.key(ui::Key::Enter);
  check(tree.takeEdit() == ui::Tree::Edit::Paste,
        "without a selection, Cut and Copy are disabled and Down reaches Paste");
  tree.selectAll();
  check(tree.context(x(22), 12) && tree.textTarget()->selected == value.get(),
        "context click past the text keeps a selection that reaches its end");
  tree.key(ui::Key::Escape);
  tree.key(ui::Key::Home);
  tree.key(ui::Key::Right, true);
  tree.key(ui::Key::Right, true);
  tree.key(ui::Key::Right, true);
  auto target = *tree.textTarget();
  tree.update(view());
  check(tree.edit(target, ui::Tree::Edit::Paste, "first"),
        "clipboard edit tokens survive unchanged declarations");
  check(!tree.edit(target, ui::Tree::Edit::Paste, "late"),
        "clipboard edit tokens reject changed values");
  target = *tree.textTarget();
  tree.update(ui::column("root", {}));
  tree.update(view());
  tree.key(ui::Key::Tab);
  check(!tree.edit(target, ui::Tree::Edit::Paste, "late"),
        "removed and recreated IDs reject old clipboard edits");
  tree.selectAll();
  tree.text("hello");
  tree.key(control("a"));
  check(ui::TextField::caret(*tree.find("edit")) == 0, "Control+A goes to the start");
  tree.key(control("e"));
  check(ui::TextField::caret(*tree.find("edit")) == 5 && tree.textTarget()->selected.empty(),
        "Control+E goes to the end");
  tree.key(control("A", true));
  check(tree.textTarget()->selected == "hello", "Shift selects as they move");
  tree.selectAll();
  tree.text("01234567890123456789");
  tree.layout(60, 40, 4);
  float offset = ui::TextField::offset(*tree.find("edit"));
  tree.key(ui::Key::Left);
  check(ui::TextField::offset(*tree.find("edit")) == offset,
        "moving inside the viewport keeps it stable");
  tree.key(ui::Key::Home);
  check(ui::TextField::offset(*tree.find("edit")) == 0,
        "Home reveals the beginning of a long value");
  tree.key(ui::Key::End, true);
  tree.update(ui::field("edit", "Name", value.bind(), {.compact = true, .maxLength = 3}));
  check(tree.text("abc") && value.get() == "abc",
        "selection replacement observes the resulting length");
  check(!tree.text("d"), "field limit rejects an insertion without changing the value");
  tree.selectAll();
  check(tree.text("abc") && tree.textTarget()->selected.empty(),
        "typing an identical value still collapses its selection");
  tree.focusWindow(false);
  check(!tree.textTarget() && !tree.text("x"),
        "inactive fields reject editing and clipboard capture");
  check(!tree.context(x(1), 12) && tree.overlay().empty(), "inactive fields reject context menus");
  tree.focusWindow(true);
  auto disabled = view();
  disabled.enabled = false;
  tree.update(std::move(disabled));
  check(!tree.context(x(1), 12) && tree.overlay().empty(), "disabled fields reject context menus");
  tree.update(ui::button("button", "Button", {}));
  tree.layout(240, 40, 4);
  check(!tree.context(12, 12) && tree.overlay().empty(), "other controls open no context menu");
}

void choices() {
  ui::Lifetime owner;
  ui::State<std::string> value("second"), other("second");
  ui::State<bool> flag(false);
  ui::State<ui::CheckState> mixed(ui::CheckState::Mixed);
  ui::Tree tree;
  int changes = 0, toggles = 0;
  auto changed =
      ui::Action{owner.token(), [&] {
                   ++changes;
                   tree.update(ui::column(
                       "root", {ui::radioButton("first", "First", "first", value.bind()),
                                ui::radioButton("second", "Second", "second", value.bind())}));
                 }};
  auto view = [&] {
    auto disabled = ui::radioButton("disabled", "Disabled", "disabled", value.bind());
    disabled.enabled = false;
    return ui::column(
        "root",
        {ui::checkbox("before", "Before", flag.bind(), {owner.token(), [&] { ++toggles; }}),
         ui::column("options",
                    {ui::radioButton("first", "First", "first", value.bind()), std::move(disabled),
                     ui::radioButton("second", "Second", "second", value.bind())}),
         ui::radioButton("other", "Other", "second", other.bind()),
         ui::checkbox("mixed", "Mixed", mixed.bind())});
  };
  tree.update(view());
  tree.layout(200, 160);
  tree.key(ui::Key::Tab);
  check(ui::names(tree.focus(), "before"), "Tab visits an independent checkbox");
  tree.key(ui::Key::Space);
  check(!flag.get() && toggles == 0, "checkbox press does not change its binding");
  tree.keyUp(ui::Key::Space);
  check(flag.get() && toggles == 1, "checkbox change callback follows the binding update");
  tree.key(ui::Key::Tab);
  check(ui::names(tree.focus(), "second"), "Tab enters the selected radio group member");
  tree.key(ui::Key::Right);
  check(ui::names(tree.focus(), "first") && value.get() == "first",
        "radio arrows wrap and skip disabled choices");
  tree.key(ui::Key::Down);
  check(ui::names(tree.focus(), "second") && value.get() == "second",
        "Down selects the next enabled choice");
  tree.key(ui::Key::Tab);
  check(ui::names(tree.focus(), "other") && other.get() == "second",
        "a different binding is a separate radio group");
  tree.key(ui::Key::Tab, true);
  check(ui::names(tree.focus(), "second"), "Shift Tab enters the previous group's selected member");
  auto first = tree.find("first")->bounds;
  click(tree, first.x + 25, first.y + 8);
  check(value.get() == "first", "clicking a radio label selects its shared value");
  tree.key(ui::Key::Space);
  tree.keyUp(ui::Key::Space);
  check(value.get() == "first", "Space does not deselect a selected radio");
  value.set("absent");
  tree.update(view());
  click(tree, first.x + 25, first.y + 8);
  tree.key(ui::Key::Tab);
  check(ui::names(tree.focus(), "other"),
        "Tab leaves a clicked radio through the group's single stop");
  tree.key(ui::Key::Tab);
  tree.key(ui::Key::Space);
  tree.keyUp(ui::Key::Space);
  check(mixed.get() == ui::CheckState::On, "mixed checkbox activates to checked");
  tree.key(ui::Key::Space);
  tree.keyUp(ui::Key::Space);
  check(mixed.get() == ui::CheckState::Off, "a checked mixed-capable checkbox toggles off");
  value.set("absent");
  tree.update(view());
  tree.key(ui::Key::Tab);
  tree.key(ui::Key::Tab);
  check(ui::names(tree.focus(), "first"),
        "a group with no selected member enters its first enabled choice");
  auto duplicate = ui::column("bad", {ui::radioButton("a", "A", "same", value.bind()),
                                      ui::radioButton("b", "B", "same", value.bind())});
  check(!tree.update(std::move(duplicate)) && tree.root().id == "root",
        "duplicate radio values reject the declaration atomically");
  tree.update(
      ui::column("root", {ui::radioButton("first", "First", "first", value.bind(), changed),
                          ui::radioButton("second", "Second", "second", value.bind(), changed)}));
  value.set("second");
  tree.layout(200, 70);
  first = tree.find("first")->bounds;
  click(tree, first.x + 2, first.y + 2);
  check(value.get() == "first" && changes == 1 && ui::names(tree.focus(), "first"),
        "radio callbacks can safely rebuild their tree after changing the binding");
  tree.update(ui::radioButton("first", "First", "first", value.bind(), changed));
  click(tree, 10, 10);
  check(changes == 1, "selecting the current radio does not invoke change callbacks");
  owner.cancel();
  tree.update(ui::checkbox("before", "Before", flag.bind(), {owner.token(), [&] { ++toggles; }}));
  tree.layout(200, 40);
  click(tree, 10, 10);
  check(!flag.get() && toggles == 1, "canceled checkbox callbacks are not invoked");
}

void menus() {
  ui::Lifetime owner;
  int chosen = 0, dismissed = 0;
  ui::Tree tree;
  auto view = [&] {
    return ui::menu(
        "menu",
        {ui::menuItem("first", "First", {owner.token(), [&] { chosen = 1; }}, true,
                      ui::MenuMark::Check, "Ctrl+F"),
         ui::separator("separator"),
         ui::menuItem("disabled", "Disabled", {owner.token(), [&] { chosen = 2; }}, false),
         ui::menuItem("last", "Last", {owner.token(), [&] { chosen = 3; }}, true,
                      ui::MenuMark::Radio)},
        {owner.token(), [&] { ++dismissed; }});
  };
  auto menu = view();
  check(ui::menuHeight(menu, 0) == 80, "menu height includes its rows, separator and inset");
  check(ui::menuHeight(menu, 3) == 80 + 3 * 3, "and each row grows with the text");
  check(ui::menuWidth(menu, [](std::string_view text) { return text.size() * 6; }) == 122,
        "menu width reserves the gutter and shortcut gap");
  check(tree.update(std::move(menu)), "menu declarations accepted");
  tree.layout(160, 80);
  check(tree.key(ui::Key::Down) && ui::names(tree.focus(), "first"),
        "Down selects the first menu item");
  tree.key(ui::Key::Down);
  check(ui::names(tree.focus(), "last"), "menu navigation skips separators and disabled rows");
  tree.key(ui::Key::Down);
  check(ui::names(tree.focus(), "first"), "Down wraps in a menu");
  tree.key(ui::Key::Up);
  check(ui::names(tree.focus(), "last"), "Up wraps in a menu");
  check(!tree.key(ui::Key::Enter, false, true) && chosen == 0, "menu key repeat never activates");
  check(tree.key(ui::Key::Enter) && chosen == 3, "Enter activates the highlighted menu item");
  auto first = tree.find("first")->bounds, last = tree.find("last")->bounds;
  tree.press(first.x + 2, first.y + 2);
  tree.hover(last.x + 2, last.y + 2);
  check(ui::names(tree.focus(), "last"), "menu drag highlights the release candidate");
  tree.unhover();
  tree.hover(last.x + 2, last.y + 2);
  chosen = 0;
  tree.release(last.x + 2, last.y + 2);
  check(chosen == 3, "menu drag survives leaving and returning before release");
  auto disabled = tree.find("disabled")->bounds;
  tree.press(first.x + 2, first.y + 2);
  chosen = 0;
  tree.release(disabled.x + 2, disabled.y + 2);
  check(chosen == 0, "disabled release row never activates");
  tree.key(ui::Key::Escape);
  tree.key(ui::Key::Tab);
  check(dismissed == 2, "Escape and Tab dismiss a menu");
  tree.layout(160, 40);
  check(ui::ScrollBar::of(tree.root()).shown, "constrained menus have a scroll bar");
  tree.key(ui::Key::End);
  check(tree.find("last")->clip.height == ui::MenuMetrics::kRow,
        "keyboard menu navigation reveals the entire row");
  tree.key(ui::Key::Home);
  tree.wheel(10, 10, 40);
  check(ui::ScrollRegion::offset(tree.root()) == 40, "wheel input scrolls menu content");
  auto invalid = ui::menu("bad", {ui::button("button", "Button", {owner.token(), [] {}})});
  check(!tree.update(std::move(invalid)) && tree.root().id == "menu",
        "invalid menu children preserve the current view");
  // Actions may replace the tree, including the selected node, during activation.
  tree.update(ui::menu("reentrant", {ui::menuItem("replace", "Replace", {owner.token(), [&] {
                                                                           tree.update(ui::column(
                                                                               "replacement", {}));
                                                                         }})}));
  tree.key(ui::Key::Down);
  tree.key(ui::Key::Space);
  check(tree.root().id == "replacement", "menu actions safely replace their tree");
}

void popupLists() {
  ui::State<std::string> value("First");
  ui::Tree tree;
  tree.update(ui::column(
      "root", {ui::comboBox("combo", {"First", "Second", "Third", "Fourth"}, value.bind())}));
  tree.layout(100, 32);
  tree.key(ui::Key::Tab);
  tree.key(ui::Key::Space);
  tree.hostOverlay(true);
  check(tree.overlayHosted() && !ui::ComboBox::list(tree).shown,
        "a pending popup list has no inline rows before its viewport arrives");
  tree.release(5, 45);
  tree.unhover();
  check(value.get() == "First" && ui::names(ui::ComboBox::opened(tree), "combo"),
        "pending popup rows cannot be selected and owner leave preserves the list");
  tree.overlayViewport({-20, -58, 100, 56});
  auto list = ui::ComboBox::list(tree);
  check(list.shown && list.count == 3 && list.list.x == -20 && list.list.y == -58,
        "popup lists use the granted viewport beyond the parent bounds");
  tree.unhover();
  check(ui::names(ui::ComboBox::opened(tree), "combo"),
        "leaving the owner does not close a popup list");
  tree.key(ui::Key::End);
  check(ui::ComboBox::highlighted(tree) == 3 && ui::ComboBox::list(tree).first == 1,
        "popup navigation reveals choices in its own viewport");
  auto row = ui::ComboBox::list(tree).row(1);
  tree.hover(row.x + 2, row.y + 2);
  tree.release(row.x + 2, row.y + 2);
  check(value.get() == "Third" && ui::ComboBox::opened(tree).empty(),
        "a release outside the owner chooses a popup row");
  tree.key(ui::Key::Space);
  tree.overlayViewport({0, 30, 100, 10});
  check(ui::ComboBox::list(tree).row(0).height == 8,
        "a tiny popup clips its row's hit area inside the border");
  tree.release(5, 45);
  check(!ui::ComboBox::opened(tree).empty(),
        "a release below a tiny popup never chooses its clipped row");
  tree.cancel();
  tree.overlayViewport({});
  check(tree.overlayHosted() && !ui::ComboBox::list(tree).shown,
        "clearing a popup viewport keeps inline painting suppressed until release");
  tree.hostOverlay(false);
  check(!tree.overlayHosted(), "closing the host restores inline list layout");
}

// A schema tree this test owns. Its domains are fixtures, not proposed settings: what is being
// checked is that each schema shape produces the control it should, so one of each shape has to
// exist somewhere, and the installed tree declares only what the system actually has.
const char *kDisplaySchema = R"json(
{
  "title": "Display", "type": "object", "additionalProperties": false,
  "properties": {
    "scale": {"type": "number", "title": "Display scaling", "minimum": 0.5, "maximum": 4.0,
              "default": 2.0, "x-ui-unit": "x"}
  }
}
)json";

const char *kExampleSchema = R"json(
{
  "title": "Example", "type": "object", "additionalProperties": false,
  "properties": {
    "name": {"type": "string", "title": "Example name", "default": "My Desktop",
             "minLength": 1, "maxLength": 80},
    "enabled": {"type": "boolean", "title": "Enabled", "default": true},
    "rotation": {"type": "integer", "title": "Rotation", "enum": [0, 90, 180, 270], "default": 0},
    "flags": {"type": "array", "title": "Flags", "minItems": 8, "maxItems": 8,
              "items": {"type": "boolean"},
              "default": [true, true, true, false, false, false, false, false]},
    "color": {"type": "string", "format": "color", "title": "Accent", "default": "#123456"},
    "note": {"type": "string", "title": "Note", "default": ""}
  }
}
)json";

// Read only, and sorted ahead of the display domain, so that its label sits where the first control
// would otherwise be. Its empty default is what an editable field could not be applied with.
const char *kBootSchema = R"json(
{
  "title": "Boot", "type": "object", "readOnly": true,
  "properties": {
    "traceCategories": {"type": "string", "title": "Traced categories", "default": ""}
  }
}
)json";

bool writeTree(const std::string &path, const char *text) {
  for (size_t position = path.find('/', 1); position != std::string::npos;
       position = path.find('/', position + 1)) {
    ::mkdir(path.substr(0, position).c_str(), 0700);
  }
  const int descriptor = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (descriptor < 0) {
    return false;
  }
  const auto length = std::strlen(text);
  const bool written = ::write(descriptor, text, length) == static_cast<ssize_t>(length);
  return ::close(descriptor) == 0 && written;
}

// The framework's pictures from the Controls set the build compiled, read once out of
// ICON_DIRECTORY. Empty when it cannot be read, which the icon checks below then report.
const ui::Pictures &controlPictures() {
  static const auto pictures = [] {
    std::ifstream file(std::string(ICON_DIRECTORY) + std::string(icons::controls::kSet) + ".icons",
                       std::ios::binary);
    std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    auto set = drawing::Icons::copy(bytes);
    return set ? ui::Pictures(*set) : ui::Pictures();
  }();
  return pictures;
}

std::string scratchRoot() {
  char buffer[128];
  std::snprintf(buffer, sizeof(buffer), "/tmp/desktopos-settings-form-%ld",
                static_cast<long>(::getpid()));
  return buffer;
}

void removeTree(const std::string &root) {
  for (const char *leaf :
       {"/System/System/Display.schema.json", "/System/System/Boot.schema.json",
        "/System/Apps/Example.schema.json", "/System/Apps/Sliders.schema.json",
        "/User/Apps/Sliders.json", "/User/System/Display.json", "/User/Apps/Example.json",
        "/System/Apps/Maps.schema.json", "/User/Apps/Maps.json", "/System/Apps/Zones.schema.json",
        "/User/Apps/Zones.json", "/zone1970.tab", "/System/Apps/Paths.schema.json",
        "/User/Apps/Paths.json", "/System/Apps/Titled.schema.json", "/User/Apps/Titled.json",
        "/System/Apps/Rich.schema.json", "/User/Apps/Rich.json"}) {
    ::unlink((root + leaf).c_str());
  }
  for (const char *leaf :
       {"/System/System", "/System/Apps", "/System", "/User/System", "/User/Apps", "/User", ""}) {
    ::rmdir((root + leaf).c_str());
  }
}

// The registry the form tests are built on. Returned by pointer because the form holds schema nodes
// that belong to it, so it has to outlive every tree built from it.
std::unique_ptr<Registry> scratchRegistry(const std::string &root) {
  const bool seeded = writeTree(root + "/System/System/Display.schema.json", kDisplaySchema) &&
                      writeTree(root + "/System/Apps/Example.schema.json", kExampleSchema) &&
                      writeTree(root + "/System/System/Boot.schema.json", kBootSchema);
  check(seeded, "the form test schema tree was written");
  auto registry = std::make_unique<Registry>(
      Roots{root + "/System", root + "/User", root + "/Bundles", root + "/State"});
  std::vector<Diagnostic> diagnostics;
  check(registry->load(diagnostics) && diagnostics.empty(), "the form test schema tree loaded");
  return registry;
}

// A splitter's part follows a drag of it, in whole units within its limits, the filling part
// taking what is left; the owner hears once, when the drag ends; a part after it grows as it moves
// back; and the pointer over it shows that it moves across.
void splitters() {
  ui::Lifetime owner;
  ui::State<float> width(100);
  int kept = 0;
  bool after = false;
  auto view = [&] {
    auto side = ui::column("side", {});
    side.width = width.get();
    auto rest = ui::column("rest", {});
    rest.width = ui::fill();
    std::vector<ui::Element> parts{std::move(side),
                                   ui::splitter("split", "Width", width.bind(),
                                                {.least = 50, .most = 200, .after = after},
                                                {owner.token(), [&] { ++kept; }}),
                                   std::move(rest)};
    if (after) {
      std::swap(parts.front(), parts.back());
    }
    return ui::row("root", std::move(parts), {.gap = 0});
  };
  ui::Tree tree;
  tree.update(view());
  tree.layout(400, 100, 0);
  auto bar = tree.find("split")->bounds;
  check(bar.x == 100 && bar.width == ui::kSplitterWidth && tree.find("rest")->bounds.x == 104,
        "a splitter lies between its part and the part filling the rest");
  tree.hover(bar.x + 1, bar.y + 10);
  check(tree.cursor() == icons::cursors::kResizeEw, "the pointer over a splitter moves across");
  tree.press(bar.x + 1, bar.y + 10);
  tree.hover(bar.x + 31.4f, bar.y + 10);
  check(width.get() == 130 && kept == 0, "a dragged splitter's part follows it in whole units");
  tree.update(view());
  tree.layout(400, 100, 0);
  check(tree.find("rest")->bounds.x == 134, "the filling part takes what the drag leaves");
  tree.hover(bar.x + 500, bar.y + 10);
  check(width.get() == 200, "a splitter's part grows no larger than its most");
  tree.hover(bar.x - 500, bar.y + 10);
  check(width.get() == 50, "nor smaller than its least");
  tree.release(bar.x - 500, bar.y + 10);
  check(kept == 1, "the owner hears of the size once the drag ends");

  after = true;
  width.set(100);
  tree.update(view());
  tree.layout(400, 100, 0);
  bar = tree.find("split")->bounds;
  tree.press(bar.x + 1, bar.y + 10);
  tree.hover(bar.x - 19, bar.y + 10);
  check(width.get() == 120, "a part after its splitter grows as the splitter moves back");
  tree.release(bar.x - 19, bar.y + 10);
  check(kept == 2, "and the owner hears of that too");
}

void horizontalSliders() {
  ui::Lifetime owner;
  ui::State<float> value(0);
  ui::Tree tree;
  int changes = 0;
  std::function<ui::Element(ui::Orientation)> along = [&](ui::Orientation orientation) {
    return ui::column("root", {ui::slider("level", "Level", value.bind(), -1, 1, 0.25f, 0.5f,
                                          {owner.token(),
                                           [&] {
                                             ++changes;
                                             tree.update(along(ui::Orientation::Horizontal));
                                           }},
                                          orientation)});
  };
  auto view = [&] { return along(ui::Orientation::Horizontal); };
  tree.update(view());
  tree.layout(127, 60);
  auto bounds = tree.find("level")->bounds;
  auto bar = ui::Trackbar::of(*tree.find("level"));
  check(bounds.height == 22 && bar.travel == 100 && bar.thumb.x == bounds.x + 50 &&
            bar.thumb.width == 11 && bar.thumb.height == 17 && bar.channel.height == 4,
        "horizontal sliders have a compact row and a thumb halfway across at half their range");
  tree.key(ui::Key::Tab);
  check(ui::names(tree.focus(), "level") && tree.key(ui::Key::Right) && value.get() == 0.25f &&
            changes == 1,
        "horizontal arrows update the binding before a callback rebuilds the tree");
  check(tree.key(ui::Key::Left) && value.get() == 0 && tree.key(ui::Key::PageUp) &&
            value.get() == 0.5f && tree.key(ui::Key::PageDown) && value.get() == 0,
        "horizontal sliders share step and page keyboard adjustment");
  tree.key(ui::Key::Home);
  check(value.get() == -1 && ui::Trackbar::of(*tree.find("level")).thumb.x == bounds.x,
        "Home places the minimum at the left");
  tree.key(ui::Key::End);
  check(value.get() == 1 && ui::Trackbar::of(*tree.find("level")).thumb.x == bounds.x + 100,
        "End places the maximum at the right");
  check(tree.press(bounds.x + 5.5f, bounds.y + 10) && value.get() == -1,
        "pressing the horizontal track jumps to the pointer and holds the thumb");
  tree.hover(bounds.x + 55.5f, bounds.y + 10);
  check(value.get() == 0 && ui::names(tree.captured(), "level"),
        "a horizontal drag survives a callback rebuilding the declarations");
  tree.unhover();
  tree.hover(1000, -1000);
  check(value.get() == 1 && ui::names(tree.captured(), "level"),
        "a slider drag survives leaving the window and clamps beyond the right end");
  tree.hover(-1000, 1000);
  check(value.get() == -1, "a horizontal drag clamps beyond the left end");
  tree.release(-1000, 1000);
  bar = ui::Trackbar::of(*tree.find("level"));
  tree.press(bar.thumb.x + 1, bar.thumb.y + 1);
  tree.hover(bar.thumb.x + 26, bar.thumb.y + 1);
  check(value.get() == -0.5f, "grabbing a horizontal thumb preserves the grabbed offset");
  tree.release(bar.thumb.x + 26, bar.thumb.y + 1);
  check(!tree.wheel(bounds.x + 20, bounds.y + 10, -40) && value.get() == -0.5f,
        "the wheel leaves a slider alone unless it is declared to take it");
  auto disabled = view();
  disabled.children.front().enabled = false;
  tree.update(std::move(disabled));
  check(tree.focus().empty() && !tree.press(bounds.x + 20, bounds.y + 10),
        "disabled horizontal sliders drop focus and reject pointer edits");
  tree.update(view());
  bar = ui::Trackbar::of(*tree.find("level"));
  tree.press(bar.thumb.x + 1, bar.thumb.y + 1);
  tree.update(along(ui::Orientation::Vertical));
  check(tree.pressed().empty(), "changing orientation discards a grab from the other axis");
  tree.update(view());
  tree.layout(24, 60);
  bar = ui::Trackbar::of(*tree.find("level"));
  check(bar.travel == 0 &&
            std::isfinite(ui::Trackbar::valueAt(tree.find("level")->element, bar, 0)),
        "a slider with no thumb travel has a finite value");
  tree.update(ui::column("root", {ui::slider("level", "Level", value.bind(), 0, 1, 0.3f, 0.6f)}));
  tree.key(ui::Key::Home);
  check(tree.key(ui::Key::End) && value.get() == 1,
        "End reaches the maximum even when it is between whole steps");
}

void sliderForm() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  check(writeTree(root + "/System/Apps/Sliders.schema.json", R"json({
    "type": "object", "properties": {
      "speed": {"type": "number", "minimum": 0.25, "maximum": 4, "default": 1.037,
                "x-ui-control": "slider", "x-ui-step": 0.05},
      "count": {"type": "integer", "minimum": 0, "maximum": 10, "default": 3,
                "x-ui-control": "slider"},
      "incomplete": {"type": "number", "minimum": 0, "default": 1,
                     "x-ui-control": "slider"},
      "readonly": {"type": "number", "minimum": 0, "maximum": 10, "default": 3,
                   "readOnly": true, "x-ui-control": "slider"}
    }
  })json"),
        "slider form fixture written");
  std::vector<Diagnostic> diagnostics;
  check(registry->load(diagnostics), "slider form fixture loaded");
  Form form;
  std::vector<Form::Saving> asked;
  form.save = [&](Form::Saving when) { asked.push_back(when); };
  form.build(*registry);
  form.select("apps.sliders");
  ui::Tree tree;
  // A readout is as wide as its text, and at least 64, as a window's measure makes it.
  tree.measure([](std::string_view text) { return 8.0f * static_cast<float>(text.size()); });
  tree.update(form.view());
  tree.layout(640, 480);
  auto speed = tree.find("apps.sliders.speed");
  check(speed && speed->element.role() == ui::Role::Slider && speed->bounds.height == 22 &&
            tree.find("apps.sliders.speed-value")->element.label == "1.037",
        "a bounded annotated number produces a horizontal slider and exact stored readout");
  check(tree.find("apps.sliders.incomplete")->element.role() == ui::Role::TextField &&
            tree.find("apps.sliders.readonly-value")->element.role() == ui::Role::Label,
        "incomplete slider annotations fall back to fields and read-only settings stay labels");
  Diagnostic error;
  check(form.apply(*registry, error) && registry->get("apps.sliders.speed")->asNumber() == 1.037,
        "an unedited value between slider steps is preserved by saving");
  auto bounds = speed->bounds;
  auto bar = ui::Trackbar::of(*speed);
  click(tree, bar.thumb.x + 1, bar.thumb.y + 1);
  check(tree.key(ui::Key::Right) && form.field("apps.sliders.speed")->content.get() == "1.1" &&
            registry->get("apps.sliders.speed")->asNumber() == 1.037 && asked.size() == 1 &&
            asked.back() == Form::Saving::Settled,
        "a fractional slider gesture updates the value with a clean decimal spelling, and asks to "
        "save it once it settles");
  tree.update(form.view());
  check(tree.find("apps.sliders.speed-value")->element.label == "1.1" &&
            form.apply(*registry, error, true),
        "saving writes the slider's value");
  check(registry->get("apps.sliders.speed")->asNumber() == 1.1,
        "the persisted number has no float binding noise");
  auto count = tree.find("apps.sliders.count")->bounds;
  click(tree, count.x + 5.5f, count.y + 10);
  tree.key(ui::Key::Right);
  check(form.apply(*registry, error) && registry->get("apps.sliders.count")->asInteger() == 1,
        "integer sliders retain their schema type when saved");
  check(registry->set("apps.sliders.speed", Value(2.037), error) &&
            form.refresh(*registry, "apps.sliders"),
        "an external slider value refreshes the form");
  tree.update(form.view());
  check(tree.semantics("apps.sliders.speed")->current == 2.037f &&
            tree.find("apps.sliders.speed-value")->element.label == "2.037",
        "refresh updates both the thumb and exact readout without quantizing the stored value");
  click(tree, bounds.x + 5.5f, bounds.y + 10);
  check(registry->set("apps.sliders.speed", Value(3.0), error) &&
            form.refresh(*registry, "apps.sliders") &&
            form.field("apps.sliders.speed")->content.get() == "0.25",
        "an external update preserves an edited slider");
  form.select("system.display");
  form.select("apps.sliders");
  tree.update(form.view());
  check(tree.find("apps.sliders.speed-value")->element.label == "0.25",
        "slider edits survive switching domains");
  form.restoreDefaults();
  tree.update(form.view());
  check(tree.find("apps.sliders.speed-value")->element.label == "1.037" &&
            tree.semantics("apps.sliders.speed")->current == 1.037f,
        "Restore defaults restores the slider thumb and readout");
  tree.layout(1600, 480);
  check(
      tree.find("apps.sliders.speed")->bounds.width == Form::kControl &&
          tree.find("apps.sliders.speed-value")->bounds.x ==
              tree.find("apps.sliders.speed")->bounds.x + Form::kControl + 4,
      "a wide window stretches a slider no wider than the form's sliders grow, its readout beside");
  removeTree(root);
}
// A map's entries: those the schema ships, one added and one removed, the shipped ones put back by
// Restore defaults, one another writer adds, and a key choosing among them.
void mapForm() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  check(writeTree(root + "/System/Apps/Maps.schema.json", R"json({
    "type": "object", "properties": {
      "chosen": {"type": "string", "default": "Classic", "x-ui-keys-of": "schemes"},
      "schemes": {"type": "object", "title": "Schemes",
        "default": {"Classic": {}, "Paper": {"background": "#FFFFFF"}},
        "additionalProperties": {"type": "object", "additionalProperties": false, "properties": {
          "background": {"type": "string", "format": "color", "default": "#000000"},
          "rows": {"type": "integer", "default": 24},
          "link": {"type": "string", "minLength": 1}}}}
    }
  })json"),
        "map form fixture written");
  std::vector<Diagnostic> diagnostics;
  check(registry->load(diagnostics), "map form fixture loaded");
  Form form;
  form.build(*registry);
  form.select("apps.maps");
  auto *map = form.mapAt("apps.maps.schemes");
  check(map && Form::entryNames(*map) == std::vector<std::string>{"Classic", "Paper"},
        "a map lists the entries its schema ships");
  check(form.field("apps.maps.schemes.Paper.background") &&
            form.field("apps.maps.schemes.Paper.background")->content.get() == "#FFFFFF" &&
            form.field("apps.maps.schemes.Classic.rows")->content.get() == "24",
        "shipped entries show their settings, with their entry schema's defaults filled in");
  ui::Tree tree;
  tree.update(form.view());
  tree.layout(640, 480);
  check(tree.find("apps.maps.schemes-entries") &&
            tree.find("apps.maps.schemes-entries")->element.role() == ui::Role::ComboBox &&
            tree.find("apps.maps.schemes.Classic.rows") &&
            !tree.find("apps.maps.schemes.Paper.rows"),
        "a map shows its entries to choose from and only the chosen entry's settings");
  check(tree.find("apps.maps.chosen") &&
            tree.find("apps.maps.chosen")->element.role() == ui::Role::ComboBox,
        "a key naming a map's entries is a drop-down of them");
  auto chosen = tree.find("apps.maps.chosen-section");
  auto schemes = tree.find("apps.maps.schemes-section");
  check(chosen && schemes && schemes->bounds.x == chosen->bounds.x &&
            schemes->bounds.y > chosen->bounds.y,
        "a map is a section of its page, below the settings before it in a narrow window");
  // With no text measure, the list of pages takes half the window.
  tree.layout(2400, 200);
  chosen = tree.find("apps.maps.chosen-section");
  schemes = tree.find("apps.maps.schemes-section");
  check(schemes->bounds.y == chosen->bounds.y &&
            schemes->bounds.x == chosen->bounds.x + chosen->bounds.width + ui::kFlowGap &&
            chosen->bounds.width >= Form::kColumn &&
            tree.find("apps.maps.schemes-name")->element.width.maximum == Form::kControl &&
            tree.find("apps.maps.schemes-name")->bounds.width <= Form::kControl,
        "and beside them in a wide window it would not fit, its new entry's name kept short");
  tree.layout(640, 480);
  check(tree.find("status")->element.label.empty(),
        "an optional key no entry sets, which has no empty spelling, needs no value");
  auto *emptied = form.field("apps.maps.schemes.Classic.rows");
  emptied->content.set("");
  tree.update(form.view());
  check(tree.find("status")->element.label.empty(),
        "an entry's setting being emptied is not named while it is typed");
  emptied->entered = "";
  tree.update(form.view());
  check(tree.find("status")->element.label.ends_with(" / Schemes / Classic / rows needs a value."),
        "an entry's setting emptied and finished needs a value, and the status line names it");
  emptied->content.set("24");
  emptied->entered = "24";

  // An added name with a dot in it is one entry, and a shipped entry can go.
  check(!form.addEntry(*map, "Paper") && !form.addEntry(*map, "") &&
            form.addEntry(*map, "my.scheme"),
        "a name already used, or none, is refused and a new one added");
  auto *rows = form.field(R"(apps.maps.schemes."my.scheme".rows)");
  check(rows && rows->content.get() == "24", "an added entry starts at its schema's defaults");
  rows->content.set("30");
  check(form.removeEntry(*map, "Classic") &&
            Form::entryNames(*map) == std::vector<std::string>{"Paper", "my.scheme"},
        "a shipped entry is removed from the list");
  Diagnostic error;
  check(form.apply(*registry, error), "saving writes a map's changes");
  const auto *added = registry->get(R"(apps.maps.schemes."my.scheme".rows)");
  const auto *background = registry->get(R"(apps.maps.schemes."my.scheme".background)");
  check(added && added->asInteger() == 30 && background && background->asString() == "#000000" &&
            !registry->get("apps.maps.schemes.Classic") && registry->get("apps.maps.schemes.Paper"),
        "an added entry keeps its edit and defaults, and a removed shipped one is gone");

  // Restore defaults is the schema's entries again: the added one goes and Classic comes back.
  form.restoreDefaults();
  check(Form::entryNames(*map) == std::vector<std::string>{"Paper", "Classic"},
        "Restore defaults shows the shipped entries");
  check(form.apply(*registry, error) && registry->get("apps.maps.schemes.Classic") &&
            !registry->get(R"(apps.maps.schemes."my.scheme")") &&
            registry->get("apps.maps.schemes.Paper.background")->asString() == "#FFFFFF",
        "saving puts the shipped entries back");

  // Another writer's entry appears in a map nobody is editing.
  check(registry->set("apps.maps.schemes.Night.rows", Value(40), error) &&
            form.refresh(*registry, "apps.maps") &&
            Form::entryNames(*map) == std::vector<std::string>{"Classic", "Paper", "Night"},
        "an entry added elsewhere appears");

  // An optional key with no empty spelling is unset by emptying it, as a color a scheme makes
  // from its accent is.
  form.field("apps.maps.schemes.Paper.link")->content.set("https://example.com/");
  check(form.apply(*registry, error) && registry->get("apps.maps.schemes.Paper.link"),
        "an optional key is written");
  form.field("apps.maps.schemes.Paper.link")->content.set("");
  tree.update(form.view());
  form.field("apps.maps.schemes.Paper.link")->entered = "";
  tree.update(form.view());
  check(tree.find("status")->element.label == form.status,
        "an optional key emptied needs no value");
  check(form.apply(*registry, error) && !registry->get("apps.maps.schemes.Paper.link") &&
            registry->get("apps.maps.schemes.Paper.background")->asString() == "#FFFFFF",
        "and saving unsets it, keeping the rest of its entry");
  form.field("apps.maps.schemes.Paper.link")->content.set("https://example.com/");
  check(form.apply(*registry, error), "an optional key is written again");
  form.restoreDefaults();
  check(form.field("apps.maps.schemes.Paper.link")->content.get().empty() &&
            form.apply(*registry, error) && !registry->get("apps.maps.schemes.Paper.link"),
        "Restore defaults empties an optional key its schema ships no value for");

  // Enter in the new entry's name adds it, as Add does.
  map->name.set("Typed");
  tree.update(form.view());
  check(tree.act(tree.find("apps.maps.schemes-name")->id, ui::Act::Focus) &&
            tree.key(ui::Key::Enter) && Form::entryNames(*map).back() == "Typed",
        "Enter in a new entry's name adds it");

  // The map shows the entry the key names: in a form opened on it, and once the key names another,
  // here or elsewhere. An entry picked to look at stays shown until then.
  check(registry->set("apps.maps.chosen", Value("Paper"), error), "the key names another entry");
  Form opened;
  opened.build(*registry);
  check(opened.mapAt("apps.maps.schemes")->selected.get() == "Paper",
        "a form opens on the entry the key names, not the first");
  check(form.refresh(*registry, "apps.maps") && map->selected.get() == "Paper",
        "a map moves to the entry the key names elsewhere");
  map->selected.set("Classic");
  form.refresh(*registry, "apps.maps");
  check(map->selected.get() == "Classic", "an entry picked to look at stays while the key holds");
  // Down in the closed drop-down chooses the entry after Paper.
  const auto names = Form::entryNames(*map);
  const auto next = std::find(names.begin(), names.end(), "Paper") + 1;
  check(next < names.end(), "an entry follows Paper");
  tree.update(form.view());
  check(next < names.end() && tree.act(tree.find("apps.maps.chosen")->id, ui::Act::Focus) &&
            tree.key(ui::Key::Down) && form.field("apps.maps.chosen")->content.get() == *next &&
            map->selected.get() == *next,
        "choosing another entry with the key's drop-down shows it");
  tree.update(form.view());
  check(next < names.end() && tree.find(path::join("apps.maps.schemes", *next) + ".rows") &&
            !tree.find("apps.maps.schemes.Classic.rows"),
        "and its settings");
  removeTree(root);
}

// A time zone as a region and a place, listed from a table shaped like the database's: UTC alone,
// then choosing a region and a place, then a zone the table does not list.
void zoneForm() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  check(writeTree(root + "/System/Apps/Zones.schema.json", R"json({
    "type": "object", "properties": {
      "zone": {"type": "string", "default": "UTC", "x-ui-control": "zone"}}
  })json"),
        "zone form fixture written");
  check(writeTree(root + "/zone1970.tab",
                  "# country\tcoordinates\tzone\tcomments\n"
                  "US\t+404251-0740023\tAmerica/New_York\tEastern (most areas)\n"
                  "AR\t-3436-05827\tAmerica/Argentina/Buenos_Aires\n"
                  "GB,GG,IM,JE\t+513030-0000731\tEurope/London\n"),
        "zone table written");
  std::vector<Diagnostic> diagnostics;
  check(registry->load(diagnostics), "zone form fixture loaded");
  Form form;
  form.zoneTable = root + "/zone1970.tab";
  form.build(*registry);
  form.select("apps.zones");
  auto *field = form.field("apps.zones.zone");

  ui::Tree tree;
  tree.update(form.view());
  tree.layout(640, 480);
  auto *region = tree.find("apps.zones.zone-region");
  check(region && region->element.role() == ui::Role::ComboBox &&
            !tree.find("apps.zones.zone-place"),
        "UTC is a region with no places");

  // The region after UTC is America, whose first place is chosen with it.
  auto bounds = region->bounds;
  click(tree, bounds.x + 4, bounds.y + 4);
  tree.key(ui::Key::Down);
  tree.key(ui::Key::Enter);
  check(field && field->content.get() == "America/Argentina/Buenos_Aires",
        "choosing a region chooses its first place");
  tree.update(form.view());
  tree.layout(640, 480);
  auto *place = tree.find("apps.zones.zone-place");
  check(place && place->element.role() == ui::Role::ComboBox &&
            field->place.get() == "Argentina/Buenos Aires",
        "a region's places are shown with spaces for underscores");
  bounds = place->bounds;
  click(tree, bounds.x + 4, bounds.y + 4);
  tree.key(ui::Key::Down);
  tree.key(ui::Key::Enter);
  check(field->content.get() == "America/New_York", "choosing a place names the zone");

  Diagnostic error;
  check(form.apply(*registry, error) &&
            registry->get("apps.zones.zone")->asString() == "America/New_York",
        "Apply writes the zone");
  check(registry->set("apps.zones.zone", Value("US/Eastern"), error) &&
            form.refresh(*registry, "apps.zones"),
        "a zone the table does not list is loaded");
  tree.update(form.view());
  check(field->region.get() == "US" && field->place.get() == "Eastern",
        "a zone the table does not list is still shown");
  removeTree(root);
}

// Choices with titles: radio buttons captioned by them, and a drop-down of them that sets the
// choice behind the title chosen.
void titledChoicesForm() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  check(writeTree(root + "/System/Apps/Titled.schema.json", R"json({
    "type": "object", "properties": {
      "cycle": {"type": "string", "default": "automatic", "enum": ["automatic", "h12"],
                "x-ui-enum-titles": ["As the locale has it", "12-hour"]},
      "place": {"type": "string", "default": "en-US", "enum": ["en-GB", "en-US", "fr-FR"],
                "x-ui-enum-titles": ["English (United Kingdom)", "English (United States)",
                                     "French (France)"],
                "x-ui-control": "dropdown"}}
  })json"),
        "titled form fixture written");
  std::vector<Diagnostic> diagnostics;
  check(registry->load(diagnostics), "titled form fixture loaded");
  Form form;
  form.build(*registry);
  form.select("apps.titled");
  auto *place = form.field("apps.titled.place");

  ui::Tree tree;
  tree.update(form.view());
  tree.layout(640, 480);
  auto *radio = tree.find("apps.titled.cycle-h12");
  check(radio && radio->element.label == "12-hour", "a radio button is captioned by its title");
  auto *list = tree.find("apps.titled.place");
  check(list && list->element.role() == ui::Role::ComboBox &&
            place->shown.get() == "English (United States)",
        "a drop-down shows the chosen value's title");

  auto bounds = list->bounds;
  click(tree, bounds.x + 4, bounds.y + 4);
  tree.key(ui::Key::Down);
  tree.key(ui::Key::Enter);
  check(place->content.get() == "fr-FR", "choosing a title chooses the value behind it");
  Diagnostic error;
  check(form.apply(*registry, error) && registry->get("apps.titled.place")->asString() == "fr-FR",
        "Apply writes the chosen value");
  removeTree(root);
}

// A path setting: a field with Browse beside it, which asks the window to choose a file of the
// kinds the schema lists, and whose choice Apply saves.
void fileForm() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  check(writeTree(root + "/System/Apps/Paths.schema.json", R"json({
    "type": "object", "properties": {
      "picture": {"type": "string", "default": "", "title": "Picture", "x-ui-control": "file",
                  "x-ui-file-types": [{"name": "Pictures", "extensions": ["png", "jpg"]}]}}
  })json"),
        "path form fixture written");
  std::vector<Diagnostic> diagnostics;
  check(registry->load(diagnostics), "path form fixture loaded");
  Form form;
  form.build(*registry);
  form.select("apps.paths");
  ui::Tree tree;
  tree.update(form.view());
  tree.layout(640, 480);
  auto *browse = tree.find("apps.paths.picture-browse");
  check(tree.find("apps.paths.picture")->element.role() == ui::Role::TextField && browse &&
            !browse->element.enabled,
        "a path setting is a field, and Browse is disabled with nothing to browse with");

  std::string asked;
  std::vector<ui::files::Filter> offered;
  form.browse = [&](Form::Field &field, std::vector<ui::files::Filter> types) {
    asked = field.key;
    offered = std::move(types);
    field.content.set("/Home/Beach.png");
  };
  tree.update(form.view());
  tree.layout(640, 480);
  auto bounds = tree.find("apps.paths.picture-browse")->bounds;
  click(tree, bounds.x + 4, bounds.y + 4);
  check(asked == "apps.paths.picture" && offered.size() == 1 && offered[0].name == "Pictures" &&
            offered[0].extensions == std::vector<std::string>{"png", "jpg"},
        "Browse asks for a file of the kinds the schema lists");
  Diagnostic error;
  check(form.apply(*registry, error) &&
            registry->get("apps.paths.picture")->asString() == "/Home/Beach.png",
        "Apply saves the path chosen");
  removeTree(root);
}

void colorPicker() {
  for (uint32_t rgb :
       {0u, 0xffffffu, 0xff0000u, 0x00ff00u, 0x0000ffu, 0x808080u, 0x123456u, 0xa5f013u}) {
    check(ui::ColorHSV::fromRGB(rgb).rgb() == rgb && ui::parseColor(ui::formatColor(rgb)) == rgb,
          "color conversion round-trips RGB bytes");
  }
  check(ui::parseColor("#aAbBcC") == 0xaabbcc && !ui::parseColor("#fff") &&
            !ui::parseColor("123456") && !ui::parseColor("#GG0000") && !ui::parseColor("#12345678"),
        "colors accept six hex digits and reject malformed or alpha values");
  ui::Lifetime owner;
  ui::State<std::string> value("#FF0000");
  ui::Tree tree;
  int changes = 0;
  bool available = true;
  auto view = [&] {
    auto picker = ui::colorPicker(
        "color", "Color", value.bind(),
        {owner.token(), [&] {
           ++changes;
           check(bool(ui::parseColor(value.get())),
                 "picker writes a valid color before its action");
           tree.update(ui::column("root", {ui::colorPicker("color", "Color", value.bind())}));
         }});
    // Disabling the swatch is independent of the row and its separately editable hex field.
    picker.children.front().enabled = available;
    return ui::column("root", {std::move(picker)});
  };
  tree.update(view());
  tree.layout(320, 260);
  check(tree.key(ui::Key::Tab) && ui::names(tree.focus(), "color/swatch") &&
            tree.key(ui::Key::Space),
        "Tab and Space open the color panel");
  check(!tree.key(ui::Key::Space, false, true) && ui::ColorPicker::panel(tree).shown,
        "a repeating open key leaves the panel open");
  auto panel = ui::ColorPicker::panel(tree);
  check(panel.panel.x >= 0 && panel.panel.y >= 0 && panel.panel.x + panel.panel.width <= 320 &&
            panel.panel.y + panel.panel.height <= 260,
        "color panel stays inside its window");
  tree.press(panel.hue.x + panel.hue.width / 2, panel.hue.y + 2);
  check(value.get() == "#00FFFF" && changes == 1 && ui::ColorPicker::panel(tree).shown,
        "hue selection writes the binding and permits a callback to rebuild the tree");
  tree.release(panel.hue.x + panel.hue.width / 2, panel.hue.y + 2);
  tree.update(view());
  tree.press(panel.spectrum.x + panel.spectrum.width - 1, panel.spectrum.y + 20);
  tree.hover(panel.spectrum.x + panel.spectrum.width + 200, panel.spectrum.y + 1000);
  check(value.get() == "#000000", "a spectrum drag clamps outside the panel");
  tree.update(view());
  // Hue stays meaningful at zero brightness, where RGB alone cannot recover it.
  check(ui::ColorPicker::panel(tree).color.hue == 0.5f &&
            ui::ColorPicker::panel(tree).color.saturation == 1,
        "declaration updates retain hue and saturation at black");
  tree.unhover();
  check(ui::ColorPicker::panel(tree).shown, "leaving the window keeps an active color drag");
  tree.release(panel.spectrum.x + panel.spectrum.width + 20, panel.spectrum.y - 20);
  check(value.get() == "#00FFFF", "release applies the final clamped drag position");
  auto released = value.get();
  tree.hover(panel.spectrum.x, panel.spectrum.y);
  check(value.get() == released, "pointer motion after release does not edit a color");
  check(tree.key(ui::Key::Left) && value.get() != released, "arrows adjust saturation");
  auto hue = ui::ColorPicker::panel(tree).color.hue;
  check(tree.key(ui::Key::Up, false, false, true) && ui::ColorPicker::panel(tree).color.hue != hue,
        "Control with Up and Down adjusts hue");
  tree.key(ui::Key::Tab);
  check(!ui::ColorPicker::panel(tree).shown && ui::names(tree.focus(), "color/hex"),
        "Tab dismisses the panel and reaches its hex field");
  tree.selectAll();
  check(tree.text("#abcdef") && value.get() == "#abcdef" && !tree.text("0"),
        "the shared hex field accepts direct input and enforces seven bytes");
  tree.update(view());
  auto swatch = tree.find("color/swatch")->bounds;
  tree.press(swatch.x + 2, swatch.y + 2);
  check(ui::ColorPicker::panel(tree).color.rgb() == 0xabcdef,
        "opening resynchronizes from edited hex");
  tree.key(ui::Key::Escape);
  check(!ui::ColorPicker::panel(tree).shown && value.get() == "#abcdef",
        "Escape keeps the chosen color");
  tree.key(ui::Key::Space);
  value.set("#00FF00");
  tree.update(view());
  check(ui::ColorPicker::panel(tree).color.rgb() == 0x00ff00,
        "external binding changes update an open panel");
  tree.focusWindow(false);
  check(!ui::ColorPicker::panel(tree).shown, "window focus loss dismisses the color panel");
  tree.focusWindow(true);
  tree.key(ui::Key::Space);
  available = false;
  tree.update(view());
  check(!ui::ColorPicker::panel(tree).shown && tree.focus().empty(),
        "disabling the swatch drops panel and focus");
  available = true;
  tree.update(view());
  tree.press(swatch.x + 2, swatch.y + 2);
  tree.press(319, 259);
  check(!ui::ColorPicker::panel(tree).shown, "an outside press dismisses the panel");
  tree.press(swatch.x + 2, swatch.y + 2);
  ui::State<std::string> other("#112233");
  tree.update(ui::colorPicker("color", "Color", other.bind()));
  check(!ui::ColorPicker::panel(tree).shown, "replacing the binding dismisses its panel");
  tree.press(swatch.x + 2, swatch.y + 2);
  check(tree.cancel() && !ui::ColorPicker::panel(tree).shown,
        "input reset cancels color interaction");
  {
    ui::State<std::string> transient("#000000");
    tree.update(ui::colorPicker("expired", "Expired", transient.bind()));
  }
  check(!ui::enabled(tree.find("expired")->element),
        "an expired color binding disables its swatch");

  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  Form form;
  std::vector<Form::Saving> asked;
  form.save = [&](Form::Saving when) { asked.push_back(when); };
  form.build(*registry);
  form.select("apps.example");
  tree.update(form.view());
  tree.layout(400, 660);
  const auto *control = tree.find("apps.example.color/swatch");
  auto *field = form.field("apps.example.color");
  check(control && field && control->element.role() == ui::Role::ColorPicker,
        "a schema color string produces a picker");
  if (control && field) {
    auto bounds = control->bounds;
    tree.press(bounds.x + 2, bounds.y + 2);
    panel = ui::ColorPicker::panel(tree);
    tree.press(panel.spectrum.x, panel.spectrum.y);
    tree.release(panel.spectrum.x, panel.spectrum.y);
    check(field->content.get() == "#FFFFFF" && !asked.empty() &&
              asked.back() == Form::Saving::Settled && field->entered == "#FFFFFF",
          "Settings picker edits the form's binding and asks to save once it settles");
    Diagnostic error;
    check(form.apply(*registry, error, true) &&
              registry->get("apps.example.color")->asString() == "#FFFFFF",
          "saving persists a picked color through schema validation");
    field->content.set("#XYZ123");
    check(!form.apply(*registry, error) && error.path == "apps.example.color" &&
              field->content.get() == "#XYZ123",
          "invalid direct hex input is refused, and stays to be corrected");
    form.restoreDefaults();
    tree.update(form.view());
    check(field->content.get() == "#123456" && ui::ColorPicker::panel(tree).color.rgb() == 0x123456,
          "Restore defaults updates the shared color binding and open panel");
  }
  removeTree(root);
}

// Each of a form's edits asks to be saved once it is complete: typing once the field is left or
// Enter is pressed, and Restore defaults once it is confirmed.
void savingEdits() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  Form form;
  std::vector<Form::Saving> asked;
  form.save = [&](Form::Saving when) { asked.push_back(when); };
  form.build(*registry);
  form.select("apps.example");
  ui::Tree tree;
  auto declare = [&] {
    tree.update(form.view());
    tree.layout(400, 660);
  };
  declare();
  auto *name = form.field("apps.example.name");
  auto box = tree.find("apps.example.name")->bounds;
  click(tree, box.x + 4, box.y + 10);
  name->content.set("Typed");
  declare();
  check(asked.empty() && name->entered != "Typed", "typing asks for nothing");
  check(tree.key(ui::Key::Tab) && asked.size() == 1 && asked.back() == Form::Saving::Now &&
            name->entered == "Typed",
        "leaving the field finishes the edit and asks to save it at once");
  declare();
  click(tree, box.x + 4, box.y + 10);
  name->content.set("Entered");
  declare();
  check(tree.key(ui::Key::Enter) && asked.size() == 2 && name->entered == "Entered",
        "so does Enter in it");

  // The press on Restore defaults leaves the field, which finishes its edit again.
  auto reset = tree.find("reset")->bounds;
  click(tree, reset.x + 4, reset.y + 4);
  declare();
  const auto before = asked.size();
  check(tree.find("reset-confirm") && tree.find("reset-cancel") && !tree.find("reset") &&
            name->content.get() == "Entered",
        "Restore defaults asks first, and changes nothing yet");
  auto cancel = tree.find("reset-cancel")->bounds;
  click(tree, cancel.x + 4, cancel.y + 4);
  declare();
  check(tree.find("reset") && asked.size() == before && name->content.get() == "Entered",
        "Cancel leaves the settings as they were");
  click(tree, reset.x + 4, reset.y + 4);
  declare();
  auto confirm = tree.find("reset-confirm")->bounds;
  click(tree, confirm.x + 4, confirm.y + 4);
  declare();
  check(tree.find("reset") && name->content.get() == "My Desktop" && asked.size() == before + 1 &&
            asked.back() == Form::Saving::Now,
        "Restore puts the defaults back and asks to save them at once");
  removeTree(root);
}

void controls() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  Form form;
  form.build(*registry);
  auto *name = form.field("apps.example.name");
  auto *notifications = form.field("apps.example.enabled");
  auto *rotation = form.field("apps.example.rotation");
  auto *scale = form.field("system.display.scale");
  check(name && notifications && rotation && scale, "every schema property produced a control");
  if (!name || !notifications || !rotation || !scale) {
    removeTree(root);
    return;
  }

  ui::Tree tree;
  check(tree.update(form.view()), "generated Settings declaration accepted");
  tree.layout(400, 600);

  // A list down the left names every domain, system ones first, and the form shows one domain at a
  // time beside it, opening on the first.
  const auto *picker = tree.find("pages");
  check(picker && picker->element.role() == ui::Role::Table &&
            tree.semantics(picker->id)->maximum == 3 && form.selected() == "system.boot",
        "the list names each domain and the form opens on the first");
  check(tree.find("system.boot.traceCategories") && !tree.find("system.display.scale") &&
            !tree.find("apps.example.name"),
        "only the chosen domain's settings are shown");

  // A read-only key is shown and cannot be edited, and its empty value needs none.
  check(form.field("system.boot.traceCategories")->readOnly &&
            tree.find("status")->element.label.empty(),
        "a read-only key is a label that needs no value");

  // Down on the focused list chooses the next domain, and the form shows its settings instead.
  check(tree.key(ui::Key::Tab) && ui::names(tree.focus(), "pages"), "Tab reaches the list first");
  check(tree.key(ui::Key::Down) && form.selected() == "system.display",
        "Down on the list chooses the next domain");
  tree.update(form.view());
  check(tree.find("system.display.scale") && !tree.find("system.boot.traceCategories"),
        "and the form shows that domain's settings instead");
  check(scale->title == "Display scaling (0.5-4 x)", "a numeric caption carries range and unit");

  // A press on a row chooses it, and one below the rows changes nothing.
  auto rows = ui::TableGeometry::of(*tree.find("pages"));
  auto last = rows.row(2);
  click(tree, last.x + 2, last.y + 2);
  check(form.selected() == "apps.example", "a press on a row chooses it");
  tree.update(form.view());
  check(tree.find("apps.example.name") && !tree.find("system.display.scale"),
        "and the chosen domain replaces the last");
  click(tree, last.x + 2, last.y + 40);
  check(form.selected() == "apps.example", "a press below the rows keeps the page shown");
  tree.update(form.view());

  // The schema chooses a field, checkbox or radio group for each leaf value.
  check(tree.find("apps.example.rotation-90")->element.role() == ui::Role::RadioButton,
        "an enum property produces a radio button per choice");
  check(ui::enabled(tree.find("apps.example.rotation-0")->element) &&
            tree.semantics("apps.example.rotation-0")->checked == ui::Checked::On,
        "the selected enum choice remains enabled");
  check(tree.find("apps.example.rotation-name")->bounds.y ==
                tree.find("apps.example.rotation-0")->bounds.y &&
            tree.find("apps.example.rotation-name")->bounds.height == 18,
        "the radio group caption keeps its row height and aligns with the first choice");
  check(tree.key(ui::Key::Tab) && ui::names(tree.focus(), "apps.example.name"),
        "the domain's fields follow the drop-down");
  tree.key(ui::Key::Home);
  tree.text("A");
  check(name->content.get() == "AMy Desktop", "field writes the bound value");
  tree.update(form.view());
  check(ui::names(tree.focus(), "apps.example.name") &&
            ui::TextField::caret(*tree.find("apps.example.name")) == 1,
        "rebuild preserves focus and caret");
  tree.text("B");
  tree.key(ui::Key::Delete);
  tree.key(ui::Key::Backspace);
  check(name->content.get() == "Ay Desktop", "insertion, Delete and Backspace edit at the caret");
  check(!tree.text("\n") && !tree.text("\xff") && !tree.text("a\x7f"),
        "a field refuses a line break, ill-formed UTF-8 and control characters");

  // Any other text, edited by the character a person sees: e and a combining accent, or a flag
  // of two regional indicators, is one character to Left, Backspace and Delete.
  tree.key(ui::Key::End);
  check(tree.text("\xc3\xa9") && name->content.get() == "Ay Desktop\xc3\xa9",
        "a field takes text beyond ASCII");
  tree.text("e\xcc\x81");
  tree.key(ui::Key::Backspace);
  check(name->content.get() == "Ay Desktop\xc3\xa9", "Backspace removes an accented letter whole");
  tree.text("\xf0\x9f\x87\xba\xf0\x9f\x87\xb8");
  tree.key(ui::Key::Left);
  tree.key(ui::Key::Left);
  tree.key(ui::Key::Delete);
  check(name->content.get() == "Ay Desktop\xf0\x9f\x87\xba\xf0\x9f\x87\xb8",
        "Left steps over a flag whole");
  tree.key(ui::Key::End);
  tree.key(ui::Key::Backspace);
  check(name->content.get() == "Ay Desktop", "Backspace removes a flag whole");

  // Unicode's word boundaries: letters beyond ASCII belong to the word.
  tree.text("\xc3\xa9");
  tree.key(ui::Key::Backspace, false, false, true);
  check(name->content.get() == "Ay ", "Control+Backspace removes a word with an accented letter");
  tree.key(ui::Key::Backspace, false, false, true);
  tree.text("Ay Desktop");
  tree.key(ui::Key::Tab);
  tree.key(ui::Key::Space);
  check(!tree.key(ui::Key::Space, false, true), "a held Space repeats nothing");
  check(tree.keyUp(ui::Key::Space) && !notifications->flag.get(),
        "keyboard toggles binding on Space's release");
  tree.update(form.view());
  check(ui::names(tree.focus(), "apps.example.enabled"), "checkbox focus survives state update");

  // Selecting an enum radio button is the schema-driven way to set that property.
  check(click(tree, tree.find("apps.example.rotation-90")->bounds.x + 2,
              tree.find("apps.example.rotation-90")->bounds.y + 2),
        "an enum radio button takes a click");
  check(rotation->content.get() == "90", "the enum radio button set its property");

  // The array's elements scroll on their own, so a long array does not push the rest of the form
  // off the window.
  tree.update(form.view());
  while (!ui::names(tree.focus(), "apps.example.flags-7") && tree.key(ui::Key::Tab)) {
  }
  check(ui::names(tree.focus(), "apps.example.flags-7") &&
            ui::ScrollRegion::offset(*tree.find("apps.example.flags-items")) > 0,
        "Tab reveals clipped array items");
  tree.key(ui::Key::Tab, true);
  check(ui::names(tree.focus(), "apps.example.flags-6"), "reverse traversal");
  auto flags = tree.find("apps.example.flags-items")->clip;
  tree.wheel(flags.x + 2, flags.y + 2, -10000);
  tree.update(form.view());
  check(ui::ScrollRegion::offset(*tree.find("apps.example.flags-items")) == 0,
        "declaration refresh preserves wheel position");
  tree.focusWindow(false);
  check(!tree.key(ui::Key::Space), "unfocused window rejects keys");
  tree.focusWindow(true);

  // Restoring defaults puts the shown domain's controls back to what its schema declares, and
  // leaves the domains not on screen alone.
  scale->content.set("3");
  form.restoreDefaults();
  check(name->content.get() == "My Desktop" && notifications->flag.get() &&
            rotation->content.get() == "0",
        "restore defaults reads the shown domain's defaults out of its schema");
  check(scale->content.get() == "3", "and leaves another domain's edit as it was");
  scale->content.set("2");

  name->content.set("");
  tree.update(form.view());
  check(tree.find("status")->element.label == form.status,
        "a required field being emptied is not named while it is typed");
  name->entered = "";
  form.select("system.display");
  tree.update(form.view());
  check(tree.find("status")->element.label.ends_with(" / Example name needs a value."),
        "the status line names it once its edit is finished, though another domain is shown");
  form.select("apps.example");
  name->content.set("My Desktop");
  name->entered = "My Desktop";
  tree.update(form.view());
  check(tree.find("status")->element.label == form.status,
        "and shows the form's status again once it has a value");
  check(form.field("apps.example.note")->content.get().empty() &&
            tree.find("status")->element.label == form.status,
        "a string the schema lets be empty needs no value");

  // Applying writes each domain's own file, and a fresh registry reads them back.
  scale->content.set("1.25");
  rotation->content.set("90");
  Diagnostic error;
  check(form.apply(*registry, error), "the generated form saved every domain");
  Registry reopened(registry->roots());
  std::vector<Diagnostic> diagnostics;
  check(reopened.load(diagnostics) && diagnostics.empty(), "the written tree reloaded");
  check(reopened.get("system.display.scale")->asNumber() == 1.25 &&
            reopened.get("apps.example.rotation")->asInteger() == 90 &&
            reopened.get("apps.example.flags")->asArray().size() == 8,
        "each domain's values reached its own file");

  // Saving what is complete leaves an edit still being typed in its control, until it is finished.
  name->content.set("Half typed");
  check(form.apply(*registry, error, true) &&
            registry->get("apps.example.name")->asString() == "My Desktop" &&
            name->content.get() == "Half typed",
        "a save of complete edits leaves one still being typed");
  name->entered = name->content.get();
  check(form.apply(*registry, error, true) &&
            registry->get("apps.example.name")->asString() == "Half typed",
        "and saves it once it is finished");

  // A field that will not parse as its schema type is refused before anything is written, and one
  // that parses but breaks a constraint is refused by the schema. Both name the fully-qualified key
  // rather than the tail of it, because that is what the person typed and what the CLI would take.
  scale->content.set("wide");
  check(!form.apply(*registry, error) && error.path == "system.display.scale",
        "a value that is not the schema's type names the key it came from");
  scale->content.set("9");
  check(!form.apply(*registry, error) && error.path == "system.display.scale",
        "a value outside the schema's range names the key it came from");
  rotation->content.set("0");
  check(!form.apply(*registry, error) && error.path == "system.display.scale" &&
            registry->get("apps.example.rotation")->asInteger() == 0 && scale->content.get() == "9",
        "a refused edit stays in its control and keeps no other from being saved");
  Registry unchanged(registry->roots());
  diagnostics.clear();
  check(unchanged.load(diagnostics) && unchanged.get("system.display.scale")->asNumber() == 1.25,
        "a refused apply left the file as it was");

  // A change made elsewhere reaches a control that was not edited, and an edit in progress is kept
  // and marked rather than replaced.
  form.load(*registry);
  rotation->content.set("180");
  check(registry->set("apps.example.enabled", Value(false), error) &&
            registry->set("apps.example.rotation", Value(int64_t(270)), error),
        "another writer changed two keys");
  check(form.refresh(*registry, "apps.example") && !notifications->flag.get() &&
            rotation->content.get() == "180",
        "a refresh shows an unedited change and keeps an edit");
  tree.update(form.view());
  check(tree.find("apps.example.rotation-name")->element.label.find("changed elsewhere to 270") !=
            std::string::npos,
        "an edit a change went under names the new value");
  check(!form.refresh(*registry, "apps.example"), "a refresh with nothing new changes nothing");

  // Apply writes only what was edited here, so a key another writer saved is not written over.
  check(registry->set("system.display.scale", Value(1.5), error), "another writer saved a scale");
  check(form.apply(*registry, error), "an apply with an edit in one domain succeeded");
  Registry merged(registry->roots());
  diagnostics.clear();
  check(merged.load(diagnostics) && merged.get("system.display.scale")->asNumber() == 1.5 &&
            merged.get("apps.example.rotation")->asInteger() == 180 &&
            !merged.get("apps.example.enabled")->asBoolean(),
        "an apply leaves keys it did not edit as another writer saved them");
  tree.update(form.view());
  check(tree.find("apps.example.rotation-name")->element.label.find("changed elsewhere") ==
            std::string::npos,
        "an applied edit is no longer marked");

  removeTree(root);

  ui::Binding<std::string> binding;
  ui::Action action;
  std::shared_ptr<bool> pending;
  int calls = 0;
  {
    ui::State<std::string> state("owned");
    binding = state.bind();
    ui::Lifetime lifetime;
    action = {lifetime.token(), [&] { ++calls; }};
    pending = lifetime.token().lock();
    action.invoke();
    lifetime.cancel();
    action.invoke();
    tree.update(ui::column("root", {ui::field("field", "Name", binding)}));
    tree.key(ui::Key::Tab);
  }
  binding.set("expired");
  action.invoke();
  check(!binding.valid() && binding.get().empty() && calls == 1 && !*pending && !tree.text("late"),
        "expired state and canceled owners reject callbacks and edits");
  ui::State<std::string> value(std::string(64, 'a'));
  auto limited = ui::field("edit", "Name", value.bind(), {.maxLength = 64});
  tree.update(ui::column("root", {std::move(limited)}));
  tree.key(ui::Key::Tab);
  check(!tree.text("b") && value.get().size() == 64, "field enforces its input limit");
  tree.key(ui::Key::Home);
  tree.update(ui::column("root", {}));
  tree.update(ui::column("root", {ui::field("edit", "Name", value.bind())}));
  check(ui::TextField::caret(*tree.find("edit")) == 64 && tree.focus().empty(),
        "removed IDs lose interaction state");
  {
    ui::Lifetime lifetime;
    tree.update(ui::column("root", {ui::button("replace", "Replace", {lifetime.token(), [&] {
                                                                        ++calls;
                                                                        tree.update(
                                                                            ui::column("root", {}));
                                                                      }})}));
    tree.key(ui::Key::Tab);
    tree.key(ui::Key::Enter);
    check(calls == 2 && !tree.find("replace"), "callback can replace its own declaration");
    pending = lifetime.token().lock();
  }
  check(!*pending, "owner destruction cancels a token retained by asynchronous work");
}
// The two icon glyphs, drawn into a raster and counted by color.
//
// They come from the Controls set as the build compiled it, and there is no reference image to
// compare against, so what is asserted is what the drawing has to be true of. Counting one color
// rather than every pixel that is not the background is the whole trick: the battery's body is
// opaque either way, so a count of marked pixels cannot tell a full battery from an empty one,
// while a count of the fill's own color can.
void icons() {
  constexpr uint32_t kExtent = 32;

  auto faces = ui::Faces::open(kFamily, 14, 120);
  check(faces && faces->figures(), "fonts loaded for the icons");
  if (!faces || !faces->figures()) {
    return;
  }

  // A tooltip's text wraps to keep it at most 320 wide, and a short one keeps one line.
  auto shortTip = ui::tooltipSize("Help", *faces);
  std::string long_;
  for (int i = 0; i < 40; ++i) {
    long_ += "word ";
  }
  auto longTip = ui::tooltipSize(long_, *faces);
  check(longTip.width <= 320 && longTip.height > 2 * shortTip.height,
        "long tooltip text wraps within the tooltip's width");

  // The body and its fill alone, without anything in the middle, to measure the fill by.
  auto plain = ui::Faces::open(kFamily, 14, 120, false);
  auto bare = controlPictures().without(icons::controls::kCharging).without(icons::controls::kPlug);

  ui::Lifetime owner;

  auto painted = [&](ui::Element element, uint32_t color,
                     const ui::Pictures &pictures = controlPictures(), ui::Faces *with = nullptr) {
    std::vector<uint32_t> pixels(size_t(kExtent) * kExtent, 0);
    auto target = drawing::wrapRaster({pixels.data(), kExtent, kExtent, kExtent * 4});
    if (!target) {
      check(false, "icon raster created");
      return size_t(0);
    }

    ui::Tree tree;
    tree.update(ui::row("bar", {std::move(element)}));
    tree.layout(kExtent, kExtent, 0);
    check(ui::paint(*target->getCanvas(), tree, with ? *with : *faces, pictures, ui::Colors{}),
          "icon painted");

    size_t drawn = 0;
    for (auto pixel : pixels) {
      drawn += (pixel == drawing::opaque(color)) ? 1 : 0;
    }

    return drawn;
  };

  // With `alone`, the battery is drawn with nothing in its middle.
  auto battery = [&](float level, ui::Supply supply, uint32_t color, bool alone = false) {
    auto element = ui::icon("battery", ui::Icon::Battery, "Battery", {}, level, supply);
    return alone ? painted(std::move(element), color, bare, plain.get())
                 : painted(std::move(element), color);
  };

  check(painted(ui::icon("power", ui::Icon::Power, "Power", {owner.token(), [] {}}),
                ui::Colors{}.text) > 0,
        "the power glyph marks the square it was given");
  check(painted(ui::icon("volume", ui::Icon::Volume, "Volume", {owner.token(), [] {}}),
                ui::Colors{}.text) > 0,
        "volume glyph uses the control tint");
  check(painted(ui::icon("muted", ui::Icon::VolumeMuted, "Muted", {owner.token(), [] {}}),
                ui::Colors{}.text) > 0,
        "so does the muted volume glyph");
  check(painted(ui::icon("brightness", ui::Icon::Brightness, "Brightness", {owner.token(), [] {}}),
                ui::Colors{}.text) > 0,
        "so does the brightness glyph");

  // A latching icon is pressed while on, and says so to an accessibility provider; pressing it
  // runs its action, which the owner turns it on or off by.
  {
    bool on = false;
    auto latching = [&] {
      return ui::row("bar", {ui::latch("shuffle", ui::Icon::Shuffle, "Shuffle", on,
                                       {owner.token(), [&] { on = !on; }})});
    };
    ui::Tree tree;
    tree.update(latching());
    tree.layout(kExtent, kExtent, 0);
    auto off = tree.semantics("bar/shuffle");
    check(off && off->checked == ui::Checked::Off &&
              painted(latching().children[0], ui::Colors{}.latched) == 0,
          "a latching icon that is off is checked off and drawn on nothing");
    const auto *node = tree.find("bar/shuffle");
    (void)tree.press(node->bounds.x + 4, node->bounds.y + 4);
    (void)tree.release(node->bounds.x + 4, node->bounds.y + 4);
    tree.update(latching());
    auto pressed = tree.semantics("bar/shuffle");
    check(on && pressed && pressed->checked == ui::Checked::On &&
              painted(latching().children[0], ui::Colors{}.latched) > 0,
          "pressed, it runs its action, and on it is checked and drawn sunk on the latched color");
  }

  auto ink = ui::Colors{}.text;
  auto paper = ui::Colors{}.window;
  auto empty = battery(0.0f, ui::Supply::Battery, ink, true);
  auto half = battery(0.5f, ui::Supply::Battery, ink, true);
  auto full = battery(1.0f, ui::Supply::Battery, ink, true);
  check(empty > 0, "an empty battery still has an outline");
  check(half > empty, "a half-full battery is more filled in than an empty one");
  check(full > half, "and a full one more than a half-full one");

  // Negative is no reading, which draws the body and leaves it alone: the same as empty, and
  // deliberately not less, because an outline nobody can see is not a reading either. Nor is there
  // a percentage to draw in it.
  check(battery(-1.0f, ui::Supply::Battery, ink, true) == empty,
        "no reading draws the body and nothing in it");
  check(battery(-1.0f, ui::Supply::Battery, ink) == empty, "no reading draws no percentage");

  // What is in the middle is drawn in the fill's color over the empty part, and knocked out of
  // the fill over the filled part.
  auto percent = battery(0.0f, ui::Supply::Battery, ink);
  check(percent > empty, "the percentage is drawn in an empty battery");
  check(battery(1.0f, ui::Supply::Battery, paper) > battery(1.0f, ui::Supply::Battery, paper, true),
        "and shows through the fill of a full one");

  auto bolt = battery(0.0f, ui::Supply::Charging, ink);
  auto plug = battery(0.0f, ui::Supply::Mains, ink);
  check(bolt > empty, "charging draws a bolt");
  check(plug > empty, "mains power draws a plug");
  check(bolt != percent && plug != percent && bolt != plug,
        "the bolt and the plug take the percentage's place");
}

// The battery is on whole pixels at every scale, wherever on the bar it falls: drawn in no colors
// but its own, the same from the top down as from the bottom up, with an outline of one width and
// nothing between it and a full battery's fill.
void batteryAlignment() {
  const ui::Colors colors;
  const auto ink = drawing::opaque(colors.text), paper = drawing::opaque(colors.window),
             face = drawing::opaque(colors.face);
  for (uint32_t scale : {90u, 120u, 144u, 150u, 180u, 200u, 210u, 240u, 300u}) {
    constexpr uint32_t width = 40, height = 32;
    const auto pw = window::pixelsFor(width, scale), ph = window::pixelsFor(height, scale);
    auto faces = ui::Faces::open(kFamily, 12, scale, false);
    check(bool(faces), "battery faces opened");
    if (!faces) {
      continue;
    }

    // The battery without a percentage, cropped to what it marks.
    auto drawn = [&](float level, ui::Supply supply) {
      std::vector<uint32_t> pixels(size_t(pw) * ph);
      auto surface = drawing::wrapRaster({pixels.data(), pw, ph, pw * 4});
      ui::Tree tree;
      tree.update(
          ui::row("bar", {ui::icon("battery", ui::Icon::Battery, "Battery", {}, level, supply)}));
      tree.layout(width, height, 3);
      surface->getCanvas()->translate(0.3f, 0.7f);
      check(ui::paint(*surface->getCanvas(), tree, *faces, controlPictures(), colors),
            "battery painted");

      uint32_t left = pw, top = ph, right = 0, bottom = 0;
      for (uint32_t y = 0; y < ph; ++y) {
        for (uint32_t x = 0; x < pw; ++x) {
          if (pixels[size_t(y) * pw + x] != face) {
            left = std::min(left, x), right = std::max(right, x + 1);
            top = std::min(top, y), bottom = std::max(bottom, y + 1);
          }
        }
      }
      std::vector<std::vector<uint32_t>> rows;
      for (auto y = top; y < bottom; ++y) {
        auto row = pixels.begin() + static_cast<ptrdiff_t>(size_t(y) * pw);
        rows.emplace_back(row + left, row + right);
      }
      return rows;
    };
    auto count = [](const auto &rows, uint32_t color) {
      ptrdiff_t found = 0;
      for (const auto &row : rows) {
        found += std::ranges::count(row, color);
      }
      return found;
    };

    for (auto supply : {ui::Supply::Battery, ui::Supply::Mains}) {
      for (float level : {0.0f, 0.37f, 0.98f, 1.0f}) {
        auto rows = drawn(level, supply);
        ptrdiff_t all = 0;
        for (const auto &row : rows) {
          all += static_cast<ptrdiff_t>(row.size());
        }
        check(all > 0 && count(rows, ink) + count(rows, paper) + count(rows, face) == all,
              "a battery's edges are on whole pixels");
        check(std::equal(rows.begin(), rows.end(), rows.rbegin()),
              "a battery is the same from the top as from the bottom");
      }
    }
    check(count(drawn(1.0f, ui::Supply::Battery), paper) == 0 &&
              count(drawn(0.98f, ui::Supply::Battery), paper) == 0,
          "a full or nearly full battery's fill meets its outline");

    // Down the middle of an empty one, and across it, the outline is as wide on every side.
    auto empty = drawn(0.0f, ui::Supply::Battery);
    if (!empty.empty()) {
      const auto &across = empty.front();
      auto edge = std::ranges::find(across, face) - across.begin();
      auto middle = static_cast<size_t>(edge) / 2;
      const auto &row = empty[empty.size() / 8 + 2];
      auto stroke = std::lround(std::max(1.0f, std::round(scale / 120.0f)));
      for (long i = 0; i <= stroke; ++i) {
        auto wanted = i < stroke ? ink : paper;
        auto at = static_cast<size_t>(i);
        check(empty[at][middle] == wanted && row[at] == wanted &&
                  row[static_cast<size_t>(edge) - 1 - at] == wanted,
              "a battery's outline is as wide on every side");
      }
    }
  }
}

// A tab control: its tabs along its top, the chosen one taller and wider and the page's content
// inside its margin; a press, the arrows, Home and End, and Control with Tab or the page keys
// choosing; one Tab stop before the page; and what an accessibility provider sees and sets.
void tabControls() {
  ui::Lifetime owner;
  ui::State<std::string> chosen("first");
  int changes = 0;
  std::vector<ui::TabPage> pages = {{"first", "First"}, {"second", "Second"}, {"third", "Third"}};
  auto view = [&] {
    auto content = ui::button(chosen.get() + "-button", "Go", {owner.token(), [] {}});
    return ui::column("window", {ui::tabs("tabs", pages, chosen.bind(), std::move(content),
                                          {owner.token(), [&] { ++changes; }}),
                                 ui::button("after", "After", {owner.token(), [] {}})});
  };
  ui::Tree tree;
  tree.measure([](std::string_view text) { return float(text.size()) * 8; });
  check(tree.update(view()), "a tab control's declaration is accepted");
  tree.layout(400, 300, 0);
  const auto *node = tree.find("tabs");
  auto strip = ui::TabStrip::of(tree, *node);
  const auto b = node->bounds;
  check(strip.tabs.size() == 3 && strip.chosen == 0, "a tab control has a tab for each page");
  check(strip.tabs[0].x == b.x && strip.tabs[0].y == b.y && strip.tabs[0].width == 56 &&
            strip.tabs[0].height == 22,
        "the chosen tab stands 2 taller and 2 wider either side, reaching the edge");
  check(strip.tabs[1].x == b.x + 54 && strip.tabs[1].y == b.y + 2 && strip.tabs[1].width == 60 &&
            strip.tabs[1].height == 19,
        "the others are as wide as their titles and their padding, below the chosen one's top");
  check(strip.page.y == b.y + 21 && strip.content.x == b.x + 9 && strip.content.y == b.y + 30,
        "the page starts on the strip's last row, and its content inside its edge and margin");
  const auto *content = tree.find("tabs/first-button");
  check(content && content->bounds.x == strip.content.x && content->bounds.y == strip.content.y,
        "the chosen page's content is laid out in the page");
  check(b.height == 21 + 18 + 22, "a tab control is as tall as its strip, page and content");

  check(tree.press(strip.tabs[1].x + 4, strip.tabs[1].y + 4) && chosen.get() == "second" &&
            changes == 1 && ui::names(tree.focus(), "tabs"),
        "a press on a tab chooses it, runs the action and focuses the tabs");
  tree.release(strip.tabs[1].x + 4, strip.tabs[1].y + 4);
  tree.update(view());
  check(tree.find("tabs/second-button") && !tree.find("tabs/first-button"),
        "the page shows what the application declares for the chosen tab");
  check(tree.key(ui::Key::Right) && chosen.get() == "third", "Right chooses the next tab");
  tree.update(view());
  check(!tree.key(ui::Key::Right) && chosen.get() == "third", "and stops at the last");
  check(tree.key(ui::Key::Home) && chosen.get() == "first", "Home chooses the first");
  check(tree.key(ui::Key::End) && chosen.get() == "third", "End the last");
  check(tree.key(ui::KeyPress{.key = ui::Key::Tab, .control = true}) && chosen.get() == "first",
        "Control+Tab chooses the next, wrapping around");
  check(tree.key(ui::KeyPress{.key = ui::Key::Tab, .shift = true, .control = true}) &&
            chosen.get() == "third",
        "and with Shift the previous");
  check(tree.key(ui::KeyPress{.key = ui::Key::PageUp, .control = true}) && chosen.get() == "second",
        "as Control+Page Up does");
  tree.update(view());
  tree.key(ui::Key::Tab);
  check(ui::names(tree.focus(), "second-button"), "Tab moves from the tabs into the page");
  check(!tree.press(b.x + 200, b.y + 60), "a press on the page's empty face is not the tabs'");

  auto semantics = tree.semantics("tabs");
  check(semantics && semantics->role == ui::Role::Tabs && semantics->value == "Second" &&
            semantics->options.size() == 3 && semantics->settable,
        "an accessibility provider sees the chosen tab's title and the titles");
  check(tree.set("tabs", "Third") && chosen.get() == "third", "and chooses one by its title");
  check(tree.act("tabs", ui::Act::Decrement) && chosen.get() == "second", "or a step either way");

  chosen.set("missing");
  tree.update(view());
  check(ui::TabStrip::of(tree, *tree.find("tabs")).chosen == 0,
        "a binding naming no tab shows the first chosen");
  ui::Tree repeated;
  check(!repeated.update(ui::tabs("tabs", {{"a", "A"}, {"a", "B"}}, chosen.bind(),
                                  ui::label("content", "Content"))),
        "tabs sharing a key are refused");
}

// A graph draws its series over a field and grid, newest at the right; a stacked one draws each
// series on the last; a meter fills its bar to its level; and a graph icon draws its picture and
// a graph beside it.
void graphsAndMeters() {
  auto faces = ui::Faces::open(kFamily, 14, 120);
  check(faces != nullptr, "fonts loaded for the graphs");
  if (!faces) {
    return;
  }
  const ui::Colors colors;
  constexpr uint32_t kWidth = 120, kHeight = 110;
  // What a tree of `element` paints, as rows of pixels.
  auto painted = [&](ui::Element element) {
    std::vector<uint32_t> pixels(size_t(kWidth) * kHeight, 0);
    auto target = drawing::wrapRaster({pixels.data(), kWidth, kHeight, kWidth * 4});
    if (!target) {
      check(false, "graph raster created");
      return pixels;
    }
    ui::Tree tree;
    tree.update(ui::column("window", {std::move(element)}));
    tree.layout(kWidth, kHeight, 0);
    check(ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), colors),
          "graph painted");
    return pixels;
  };
  // How many pixels in rows `top` to `bottom`, columns `left` to `right`, are neither the field's
  // nor the face's nor the grid's: those a series drew.
  auto inked = [&](const std::vector<uint32_t> &pixels, uint32_t left, uint32_t right, uint32_t top,
                   uint32_t bottom) {
    size_t count = 0;
    for (auto y = top; y < bottom; ++y) {
      for (auto x = left; x < right; ++x) {
        auto pixel = pixels[size_t(y) * kWidth + x];
        count += pixel != drawing::opaque(colors.window) && pixel != drawing::opaque(colors.face) &&
                         pixel != drawing::opaque(colors.latched)
                     ? 1
                     : 0;
      }
    }
    return count;
  };

  {
    ui::Tree tree;
    tree.update(ui::column("window", {ui::graph("graph", "Use", {}), ui::meter("level", "L", 0)}));
    tree.layout(kWidth, kHeight, 0);
    check(tree.find("graph")->bounds.height == 100 && tree.find("level")->bounds.height == 18,
          "a graph is 100 units tall and a meter 18, unless declared otherwise");
  }

  // A quarter of the way up, held for the newest ten of sixty samples.
  ui::Graph low;
  low.series.push_back({std::vector<float>(10, 0.25f), std::nullopt, "Use"});
  low.lines = 0;
  low.every = 0;
  low.value = "25%";
  auto pixels = painted(ui::graph("graph", "Use", low));
  check(inked(pixels, 100, 118, 76, 98) > 100, "a series tints the field below its line");
  check(inked(pixels, 100, 118, 2, 70) == 0, "and leaves it clear above");
  check(inked(pixels, 2, 70, 76, 98) == 0, "and to the left of its oldest value");

  // Stacked, a second series sits on the first: a quarter more reaches halfway.
  ui::Graph stacked = low;
  stacked.stacked = true;
  stacked.series.push_back({std::vector<float>(10, 0.25f), 0x00c00000u, "More"});
  pixels = painted(ui::graph("graph", "Use", stacked));
  check(inked(pixels, 100, 118, 52, 72) > 100 && inked(pixels, 100, 118, 2, 46) == 0,
        "a stacked series is drawn on the one before it");
  stacked.stacked = false;
  pixels = painted(ui::graph("graph", "Use", stacked));
  check(inked(pixels, 100, 118, 52, 72) == 0, "and an unstacked one from the bottom");

  {
    ui::Tree tree;
    tree.update(ui::column("window", {ui::graph("graph", "Use", low)}));
    auto semantics = tree.semantics("graph");
    check(semantics && semantics->role == ui::Role::Graph && semantics->value == "25%" &&
              semantics->name == "Use",
          "an accessibility provider reads what a graph says it reads");
  }

  auto filled = [&](float fraction) {
    auto meterPixels = painted(ui::meter("level", "Level", fraction));
    size_t count = 0;
    for (auto pixel : meterPixels) {
      count += pixel == drawing::opaque(colors.selection) ? 1 : 0;
    }
    return count;
  };
  // The bar's inside is 118 wide and 12 tall.
  check(filled(0) == 0, "an empty meter fills nothing");
  check(filled(0.5f) == 59 * 12, "a meter fills its bar from the left to its level");
  check(filled(2) == 118 * 12 && filled(-1) == 0, "kept from empty to full");
  {
    ui::Tree tree;
    tree.update(ui::column("window", {ui::meter("level", "Level", 0.426f)}));
    auto semantics = tree.semantics("level");
    check(semantics && semantics->role == ui::Role::Meter && semantics->value == "43%" &&
              semantics->current == 43 && semantics->maximum == 100,
          "an accessibility provider reads a meter as a percentage");
  }

  {
    ui::Lifetime owner;
    auto icon = ui::graphIcon("meter", ui::Icon::Processor, "Processors",
                              std::vector<float>(24, 0.5f), "50% in use", {owner.token(), [] {}});
    check(icon.width.value == ui::kGraphIconWidth, "a graph icon is 48 units wide");
    ui::Tree tree;
    tree.update(ui::row("bar", {icon}));
    tree.layout(kWidth, 22, 0);
    auto semantics = tree.semantics("meter");
    check(semantics && semantics->role == ui::Role::Icon && semantics->value == "50% in use",
          "a graph icon reads as what it says it reads");
    auto iconPixels = painted(ui::row("bar", {std::move(icon)}));
    check(inked(iconPixels, 3, 19, 3, 19) > 0, "it draws its picture");
    check(inked(iconPixels, 23, 46, 11, 19) > 0 && inked(iconPixels, 23, 46, 3, 10) == 0,
          "and beside it a graph filled to its readings");
  }
}

// A picture drawn to fit: shrunk into less room, keeping its proportions, never enlarged past a
// pixel to a unit, centered, and nothing at all for none; and an icon given room enough drawn at a
// whole multiple of its size.
void images() {
  constexpr uint32_t kExtent = 64;
  constexpr uint32_t kRed = 0xffff0000;
  auto faces = ui::Faces::open(kFamily, 14, 120);
  check(faces != nullptr, "fonts loaded for the images");
  if (!faces) {
    return;
  }

  auto picture = [](int width, int height, bool opaque = false) {
    SkBitmap bitmap;
    bitmap.allocN32Pixels(width, height, opaque);
    bitmap.eraseColor(kRed);
    bitmap.setImmutable();
    return bitmap.asImage();
  };

  // The box covered by pixels of `color`, or with `except` of anything but it.
  struct Covered {
    uint32_t left = kExtent, top = kExtent, right = 0, bottom = 0;
    size_t pixels = 0;
  };
  auto drawn = [&](ui::Element element, uint32_t color, bool except = false) {
    std::vector<uint32_t> pixels(size_t(kExtent) * kExtent, 0);
    Covered covered;
    auto target = drawing::wrapRaster({pixels.data(), kExtent, kExtent, kExtent * 4});
    if (!target) {
      check(false, "image raster created");
      return covered;
    }
    element.width = ui::fill();
    element.height = ui::fill();
    ui::Tree tree;
    tree.update(ui::column("room", {std::move(element)}));
    tree.layout(kExtent, kExtent, 0);
    check(ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), ui::Colors{}),
          "image painted");
    for (uint32_t y = 0; y < kExtent; ++y) {
      for (uint32_t x = 0; x < kExtent; ++x) {
        if ((pixels[y * kExtent + x] == color) != except) {
          covered.left = std::min(covered.left, x);
          covered.top = std::min(covered.top, y);
          covered.right = std::max(covered.right, x + 1);
          covered.bottom = std::max(covered.bottom, y + 1);
          ++covered.pixels;
        }
      }
    }
    return covered;
  };

  auto wide = drawn(ui::image("wide", picture(128, 32), "Wide"), kRed);
  check(wide.left == 0 && wide.right == 64 && wide.top == 24 && wide.bottom == 40 &&
            wide.pixels == 64 * 16,
        "a picture too large shrinks to fit, keeping its proportions, centered");
  auto small = drawn(ui::image("small", picture(16, 8), "Small"), kRed);
  check(small.left == 24 && small.right == 40 && small.top == 28 && small.bottom == 36,
        "a small one is drawn at its own size in the middle, not enlarged");
  auto fit = drawn(ui::image("fit", picture(16, 8), "Fit", ui::ImageSize::Fit), kRed);
  check(fit.left == 0 && fit.right == 64 && fit.top == 16 && fit.bottom == 48,
        "one drawn to fit grows to fill its room, keeping its proportions, centered");
  check(drawn(ui::image("none", nullptr, "None"), kRed).pixels == 0, "none draws nothing");

  // In a tile, 32 units each way, with an edge inside that around one with no transparency.
  auto tiled = [&](sk_sp<SkImage> image) {
    ui::Table tiles;
    tiles.columns = {{"name", "Name"}};
    tiles.count = 1;
    tiles.tiles = true;
    tiles.row = [thumbnail = std::make_shared<ui::Thumbnail>(std::move(image))](size_t) {
      return ui::TableRow{.icon = ui::Icon::File, .cells = {"a"}, .thumbnail = thumbnail};
    };
    return drawn(ui::table("tiles", std::move(tiles)), kRed);
  };
  auto tile = tiled(picture(128, 32));
  check(tile.left == 8 && tile.right == 40 && tile.top == 19 && tile.bottom == 27,
        "a tile shows its thumbnail in place of its icon, keeping its proportions, centered");
  tile = tiled(picture(128, 32, true));
  check(tile.left == 9 && tile.right == 39 && tile.top == 19 && tile.bottom == 27,
        "with an edge around one that has none of its own");
  tile = tiled(picture(4, 4));
  check(tile.pixels == 16, "and a small one at its own size");

  ui::Tree measured;
  measured.update(ui::column("room", {ui::image("tall", picture(40, 80), "Tall")}));
  measured.layout(20, 200, 0);
  const auto *tall = measured.find("tall");
  check(tall && tall->bounds.width == 20 && tall->bounds.height == 40,
        "its content height follows the width it is given");

  // Anything but the window's color, since a picture draws in several.
  auto large =
      drawn(ui::icon("large", ui::Icon::File, "Page"), drawing::opaque(ui::Colors{}.window), true);
  check(large.pixels > 0 && large.right - large.left > 32 && large.bottom - large.top > 32,
        "an icon with room for four times its size is drawn at four times it");
}

// The installed system.appearance schema and ui::Appearance's built-in defaults describe the same
// appearance, and a store's values reach it.
void appearance() {
  std::ifstream file(APPEARANCE_SCHEMA);
  std::string json{std::istreambuf_iterator<char>(file), {}};
  Schema schema;
  Diagnostic error;
  check(Schema::parse(json, schema, error), "the appearance schema parses");

  Store defaults(schema);
  check(defaults.loadText("", "", error), "an empty appearance loads");
  check(ui::Appearance::from(defaults) == ui::Appearance{},
        "the built-in appearance is the schema's defaults");

  check(ui::accented(ui::Colors{}) == ui::Colors{},
        "the built-in colors marked as made from the accent are what it makes");

  Store edited(schema);
  check(edited.loadText("",
                        R"({"scheme": "Glacier",
                            "schemes": {"Glacier": {"face": "#102030", "hud": {"rule": "#010203"}}},
                            "fonts": {"ui": {"size": 14}, "monospace": {"size": 16}},
                            "wallpaper": {"image": "/User/Home/Beach.jpg", "placement": "tile"}})",
                        error),
        "a user appearance loads");
  auto look = ui::Appearance::from(edited);
  check(look.colors.face == 0x00102030 && look.ui.size == 14 && look.monospace.size == 16,
        "user values are read");
  check(look.wallpaper.image == "/User/Home/Beach.jpg" &&
            look.wallpaper.placement == ui::Wallpaper::Placement::kTile,
        "the wallpaper's path and placement are read");
  Store shipped(schema);
  check(shipped.loadText("", R"({"scheme": "Glacier"})", error) &&
            look.colors.text == ui::Appearance::from(shipped).colors.text &&
            look.colors.text != ui::Colors{}.text && look.caption.bold,
        "and everything else keeps the scheme's value or its default");

  // Glacier leaves its selection, selection row and HUD to its accent, so they are made from it,
  // except the one color the user set.
  ui::Colors glacier;
  glacier.accent = look.colors.accent;
  glacier.window = look.colors.window;
  glacier = ui::accented(glacier);
  check(look.colors.accent != ui::Colors{}.accent && look.colors.selection == look.colors.accent &&
            look.colors.caption.activeStart == look.colors.accent &&
            look.colors.selectionRow == glacier.selectionRow &&
            look.colors.hud.background == glacier.hud.background &&
            look.colors.hud.rule == 0x00010203,
        "a scheme's colors come from its accent unless it sets them");
  check(look.colors.hud.background != ui::Colors{}.hud.background &&
            look.colors.selectionRow != ui::Colors{}.selectionRow,
        "a different accent makes different colors");

  Store unknown(schema);
  check(unknown.loadText("", R"({"scheme": "Nowhere"})", error) &&
            ui::Appearance::from(unknown).colors == ui::Colors{},
        "a scheme no scheme has draws in the built-in colors");

  // The selection row is a tint of the window: pale behind text on a light window, and a shade
  // on a dark one, where a pale row would lose the light text drawn on it.
  ui::Colors dark;
  dark.window = 0x00202020;
  dark = ui::accented(dark);
  auto brightest = [](uint32_t rgb) {
    return std::max({rgb >> 16 & 0xff, rgb >> 8 & 0xff, rgb & 0xff});
  };
  check(brightest(dark.selectionRow) < 0x80 && dark.selectionRow != dark.window,
        "a dark window's selection row is a shade of it");

  // A gray accent makes grays: nothing in the family leans toward a hue it does not have.
  ui::Colors gray;
  gray.accent = 0x00505050;
  gray = ui::accented(gray);
  for (uint32_t made : {gray.caption.activeEnd, gray.pointedRule, gray.selectionRow,
                        gray.hud.selection, gray.hud.background, gray.hud.field, gray.hud.rule}) {
    auto r = made >> 16 & 0xff, g = made >> 8 & 0xff, b = made & 0xff;
    check(std::max({r, g, b}) - std::min({r, g, b}) <= 1, "a gray accent makes grays");
  }

  // Every scheme the schema ships keeps text readable on what it is drawn on, by WCAG 2's
  // contrast ratio, 4.5 for text. Disabled text is held only to Standard's own contrast.
  auto luminance = [](uint32_t rgb) {
    auto channel = [](uint32_t value) {
      double c = value / 255.0;
      return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(rgb >> 16 & 0xff) + 0.7152 * channel(rgb >> 8 & 0xff) +
           0.0722 * channel(rgb & 0xff);
  };
  auto contrast = [&](uint32_t a, uint32_t b) {
    auto x = luminance(a), y = luminance(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
  };
  const Value *schemes = defaults.get("schemes");
  check(schemes && schemes->isObject() && schemes->asObject().size() > 1,
        "the schema ships schemes");
  for (const auto &entry : schemes && schemes->isObject() ? schemes->asObject() : Value::Object{}) {
    const auto &name = entry.first;
    Store chosen(schema);
    if (!chosen.loadText("", R"({"scheme": ")" + name + R"("})", error)) {
      check(false, "a shipped scheme can be chosen");
      continue;
    }
    const auto c = ui::Appearance::from(chosen).colors;
    const std::pair<uint32_t, uint32_t> text[] = {
        {c.text, c.window},
        {c.text, c.face},
        {c.secondaryText, c.face},
        {c.text, c.selectionRow},
        {c.text, c.inactiveSelectionRow},
        {c.selectionText, c.selection},
        {c.caption.activeText, c.caption.activeStart},
        {c.caption.inactiveText, c.caption.inactiveStart},
        {c.hud.text, c.hud.background},
        {c.hud.secondaryText, c.hud.background},
        {c.hud.selectionText, c.hud.selection},
    };
    bool readable = std::all_of(std::begin(text), std::end(text), [&](const auto &pair) {
      return contrast(pair.first, pair.second) >= 4.5;
    });
    if (!readable) {
      std::fprintf(stderr, "%s: ", name.c_str());
    }
    check(readable, "a shipped scheme's text contrasts with what it is drawn on");

    // What the desktop's own surfaces draw over glass, with the brightest behind it there can be,
    // and over a plain backdrop with white behind that.
    for (auto surface : {ui::HudSurface::Bar, ui::HudSurface::Popup}) {
      auto hud = ui::hudColors(c, surface);
      auto over = [](uint32_t color, double alpha, uint32_t below) {
        uint32_t made = 0;
        for (int shift : {0, 8, 16}) {
          made |= static_cast<uint32_t>(std::lround((color >> shift & 0xff) * alpha +
                                                    (below >> shift & 0xff) * (1 - alpha)))
                  << shift;
        }
        return made;
      };
      auto brightest = static_cast<uint32_t>(std::lround(255 * drawing::kGlassBrightest));
      auto glass = over(hud.face, hud.faceOpacity / 255.0, brightest * 0x010101);
      // The bar's only secondary text is the names of workspaces with nothing in them.
      const double secondary = surface == ui::HudSurface::Bar ? 3 : 4.5;
      check(contrast(hud.text, glass) >= 4.5 && contrast(hud.secondaryText, glass) >= secondary,
            "a shipped scheme's text is readable over glass");
      if (hud.backdrop) {
        auto plain = over(hud.face, hud.faceOpacity / 255.0,
                          over(*hud.backdrop, (*hud.backdrop >> 24) / 255.0, 0xffffff));
        check(contrast(hud.text, plain) >= 4.5 && contrast(hud.secondaryText, plain) >= 4.5,
              "a shipped scheme's text is readable over a plain backdrop");
      }
    }
    check(contrast(c.grayText, c.face) >= contrast(ui::Colors{}.grayText, ui::Colors{}.face) - 0.1,
          "a shipped scheme's disabled text is as legible as Standard's");
  }
}

// Flexible button positions exercise pixel phases at fractional DPI. Opposite edges
// must have the same width even when their logical bounds fall between device pixels.
void outlines() {
  ui::Lifetime lifetime;
  ui::Colors colors;
  for (auto [scale, thickness] :
       {std::pair{90u, 1u}, {120u, 1u}, {150u, 1u}, {180u, 2u}, {240u, 2u}, {300u, 3u}}) {
    constexpr uint32_t width = 101, height = 48;
    auto pw = window::pixelsFor(width, scale), ph = window::pixelsFor(height, scale);
    std::vector<uint32_t> pixels(size_t(pw) * ph);
    auto surface = drawing::wrapRaster({pixels.data(), pw, ph, pw * 4});
    auto faces = ui::Faces::open(kFamily, 12, scale);
    check(surface && faces, "outline resources opened");
    if (!surface || !faces) {
      continue;
    }
    ui::Tree tree;
    tree.update(ui::column(
        "root", {ui::row("buttons", {ui::button("first", "", {lifetime.token(), [] {}}),
                                     ui::button("second", "", {lifetime.token(), [] {}})})}));
    tree.layout(width, height);
    auto &canvas = *surface->getCanvas();
    canvas.translate(0.25f, 0.75f);
    check(ui::paint(canvas, tree, *faces, controlPictures(), colors), "outline controls painted");
    auto factor = static_cast<float>(scale) / window::kUnitScale;
    for (auto id : {"first", "second"}) {
      auto b = tree.find(id)->bounds;
      auto left = static_cast<uint32_t>(std::lround(b.x * factor + 0.25f));
      auto top = static_cast<uint32_t>(std::lround(b.y * factor + 0.75f));
      auto right = static_cast<uint32_t>(std::lround((b.x + b.width) * factor + 0.25f));
      auto bottom = static_cast<uint32_t>(std::lround((b.y + b.height) * factor + 0.75f));
      auto at = [&](uint32_t x, uint32_t y) { return pixels[size_t(y) * pw + x] & 0xffffff; };
      auto cx = (left + right) / 2, cy = (top + bottom) / 2;
      for (uint32_t i = 0; i <= thickness; ++i) {
        auto expected = i < thickness ? colors.shadow : colors.face;
        check(at(left + i, cy) == expected && at(right - 1 - i, cy) == expected &&
                  at(cx, top + i) == expected && at(cx, bottom - 1 - i) == expected,
              "all four button edges have the chosen device-pixel thickness");
      }
    }
  }
}

// A popup's HUD palette rules a one-unit outline around the window in `hud.rule`, at any scale,
// over a face denser than the bar's, which draws none.
void hudOutline() {
  ui::Colors scheme;
  auto bar = ui::hudColors(scheme, ui::HudSurface::Bar);
  auto popup = ui::hudColors(scheme, ui::HudSurface::Popup);
  auto panel = ui::hudColors(scheme, ui::HudSurface::Panel);
  check(popup.backdrop && bar.backdrop && popup.faceOpacity > bar.faceOpacity &&
            popup.latched == scheme.hud.rule,
        "a popup's HUD face is denser than the bar's, and its rules are the HUD's");
  check(!panel.backdrop && panel.faceOpacity < 0xff, "a panel in a window is clear, not glass");
  scheme.hud.menuOpacity = 100;
  auto opaque = ui::hudColors(scheme, ui::HudSurface::Popup);
  auto beside = ui::hudColors(scheme, ui::HudSurface::Bar);
  check(!opaque.backdrop && opaque.faceOpacity == 0xff &&
            ui::hudColors(scheme, ui::HudSurface::Panel).faceOpacity == 0xff &&
            beside.faceOpacity == bar.faceOpacity && beside.backdrop == bar.backdrop,
        "solid menus are not glass, and leave the bar as it was");
  scheme.hud.menuOpacity = ui::Colors{}.hud.menuOpacity;
  for (uint32_t scale : {120u, 240u}) {
    constexpr uint32_t width = 60, height = 40;
    auto pw = window::pixelsFor(width, scale), ph = window::pixelsFor(height, scale);
    auto thickness = scale / window::kUnitScale;
    auto faces = ui::Faces::open(kFamily, 12, scale);
    check(faces != nullptr, "HUD outline faces opened");
    if (!faces) {
      continue;
    }
    ui::Tree tree;
    tree.update(ui::column("root", {}));
    tree.layout(width, height);
    for (const auto *colors : {&bar, &popup}) {
      std::vector<uint32_t> pixels(size_t(pw) * ph);
      auto surface = drawing::wrapRaster({pixels.data(), pw, ph, pw * 4});
      check(surface && ui::paint(*surface->getCanvas(), tree, *faces, controlPictures(), *colors),
            "a HUD surface painted");
      if (!surface) {
        continue;
      }
      auto ruled = [&](uint32_t x, uint32_t y) {
        return pixels[size_t(y) * pw + x] == (0xff000000 | scheme.hud.rule);
      };
      bool edges = true;
      for (uint32_t i = 0; i < thickness; ++i) {
        edges = edges && ruled(i, ph / 2) && ruled(pw - 1 - i, ph / 2) && ruled(pw / 2, i) &&
                ruled(pw / 2, ph - 1 - i);
      }
      const bool inside = ruled(thickness, ph / 2) || ruled(pw / 2, thickness);
      if (colors == &popup) {
        check(edges && !inside, "a popup's HUD surface has a one-unit outline");
      } else {
        check(!ruled(0, ph / 2) && !ruled(pw / 2, 0), "the bar has no outline");
      }
    }
  }
}

// A scheme's field rule rings a field at rest and gives way to the sink under the pointer, and a
// scheme that does not emboss draws disabled text with nothing lighter than the face beneath it.
void schemeKnobs() {
  ui::Lifetime owner;
  ui::State<std::string> text("");
  constexpr uint32_t width = 120, height = 40;
  auto faces = ui::Faces::open(kFamily, 12, window::kUnitScale);
  check(faces != nullptr, "scheme knob faces opened");
  if (!faces) {
    return;
  }
  std::vector<uint32_t> pixels;
  auto painted = [&](const ui::Colors &colors, ui::Element element, bool pointed = false) {
    pixels.assign(size_t(width) * height, 0);
    auto surface = drawing::wrapRaster({pixels.data(), width, height, width * 4});
    ui::Tree tree;
    tree.update(ui::column("root", {std::move(element)}));
    tree.layout(width, height);
    auto bounds = tree.find("control")->bounds;
    if (pointed) {
      tree.hover(bounds.x + bounds.width / 2, bounds.y + bounds.height / 2);
    }
    check(surface && ui::paint(*surface->getCanvas(), tree, *faces, controlPictures(), colors),
          "a scheme knob painted");
    return bounds;
  };
  auto at = [&](float x, float y) { return pixels[size_t(y) * width + size_t(x)] & 0x00ffffff; };

  ui::Colors ruled;
  ruled.fieldRule = 0x00123456;
  auto field = [&] { return ui::field("control", "Name", text.bind(), {.compact = true}); };
  auto b = painted(ui::Colors{}, field());
  check(at(b.x, b.y + b.height / 2) == ui::Colors{}.face, "a field has no rule at rest by default");
  b = painted(ruled, field());
  check(at(b.x, b.y + b.height / 2) == 0x00123456 && at(b.x + 1, b.y + b.height / 2) == ruled.face,
        "a scheme's field rule rings a field at rest");
  b = painted(ruled, field(), true);
  check(at(b.x, b.y + b.height / 2) == ruled.raiseShadow,
        "the field's sink replaces its rule under the pointer");
  check(!ui::hudColors(ruled, ui::HudSurface::Popup).fieldRule,
        "a HUD palette's fields have no rule");

  auto lighter = [&](ui::Rect r, uint32_t face) {
    size_t count = 0;
    for (auto y = r.y + 1; y < r.y + r.height - 1; ++y) {
      for (auto x = r.x + 1; x < r.x + r.width - 1; ++x) {
        auto pixel = at(x, y);
        count += (pixel >> 16 & 0xff) > (face >> 16 & 0xff) &&
                 (pixel >> 8 & 0xff) > (face >> 8 & 0xff) && (pixel & 0xff) > (face & 0xff);
      }
    }
    return count;
  };
  auto disabled = [&] { return ui::button("control", "Apply", {owner.token(), [] {}}, false); };
  b = painted(ui::Colors{}, disabled());
  check(lighter(b, ui::Colors{}.face) > 0, "disabled text is embossed by default");
  ui::Colors flat;
  flat.emboss = false;
  b = painted(flat, disabled());
  check(lighter(b, flat.face) == 0, "a scheme can draw disabled text without the emboss");
}

void choicePainting() {
  ui::Colors colors;
  ui::State<ui::CheckState> mixed(ui::CheckState::Mixed);
  ui::State<std::string> value("first"), disabledValue("disabled");
  for (uint32_t scale : {120u, 150u, 180u, 240u}) {
    constexpr uint32_t width = 180, height = 100;
    auto pw = window::pixelsFor(width, scale), ph = window::pixelsFor(height, scale);
    std::vector<uint32_t> pixels(size_t(pw) * ph);
    auto target = drawing::wrapRaster({pixels.data(), pw, ph, pw * 4});
    auto faces = ui::Faces::open(kFamily, 12, scale);
    check(target && faces, "choice painting resources opened");
    if (!target || !faces) {
      continue;
    }
    auto disabled = ui::radioButton("disabled", "Disabled", "disabled", disabledValue.bind());
    disabled.enabled = false;
    ui::Tree tree;
    tree.update(ui::column("root", {ui::checkbox("mixed", "Mixed", mixed.bind()),
                                    ui::radioButton("first", "First", "first", value.bind()),
                                    ui::radioButton("second", "Second", "second", value.bind()),
                                    std::move(disabled)}));
    tree.measure([&](std::string_view text) { return faces->measure(text); });
    tree.layout(width, height);
    tree.key(ui::Key::Tab);
    check(ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), colors),
          "choice states painted");
    auto atCentre = [&](const char *id) {
      auto bounds = tree.find(id)->bounds;
      float factor = float(scale) / window::kUnitScale;
      auto x = size_t((bounds.x + 7) * factor), y = size_t((bounds.y + 9) * factor);
      return pixels[y * pw + x] & 0xffffff;
    };
    check(atCentre("mixed") == colors.text, "mixed checkbox draws its mark at fractional scale");
    check(atCentre("first") == colors.text && atCentre("second") == colors.window &&
              atCentre("disabled") == colors.grayText,
          "selected, unselected and disabled radio states remain distinct");
    SkPictureRecorder recorder;
    check(ui::paint(*recorder.beginRecording(pw, ph), tree, *faces, controlPictures(), colors),
          "choice states recorded");
    auto picture = recorder.finishRecordingAsPicture();
    auto expected = pixels;
    faces.reset();
    target->getCanvas()->clear(0xff000000);
    target->getCanvas()->drawPicture(picture);
    check(pixels == expected,
          "radio and mixed checkbox recordings retain resources after face destruction");
  }
}

void secretPainting() {
  auto faces = ui::Faces::open(kFamily, 14, 120);
  check(bool(faces), "secret field font loaded");
  if (!faces) {
    return;
  }
  constexpr uint32_t width = 200, height = 40;
  auto draw = [&](std::string password) {
    ui::State<std::string> value(std::move(password));
    ui::Tree tree;
    auto field = ui::field("secret", "Password", value.bind(), {.compact = true, .secret = true});
    tree.update(std::move(field));
    tree.measure([&](std::string_view text) { return faces->measure(text); });
    tree.layout(width, height, 4);
    tree.key(ui::Key::Tab);
    tree.selectAll();
    std::vector<uint32_t> pixels(width * height);
    auto surface = drawing::wrapRaster({pixels.data(), width, height, width * 4});
    check(surface &&
              ui::paint(*surface->getCanvas(), tree, *faces, controlPictures(), ui::Colors{}),
          "secret field painted with selection and caret");
    return pixels;
  };
  check(draw("iiiiiiii") == draw("WWWWWWWW"),
        "secret text, selection and caret draw only masked glyphs");
}

void popupPainting() {
  for (uint32_t scale : {120u, 150u, 240u}) {
    constexpr uint32_t width = 180, height = 120;
    auto pw = window::pixelsFor(width, scale), ph = window::pixelsFor(height, scale);
    std::vector<uint32_t> pixels(size_t(pw) * ph);
    auto target = drawing::wrapRaster({pixels.data(), pw, ph, pw * 4});
    auto faces = ui::Faces::open(kFamily, 12, scale);
    check(target && faces, "popup painting resources opened");
    if (!target || !faces) {
      continue;
    }
    ui::State<std::string> value("First");
    ui::Tree tree;
    tree.update(
        ui::column("root", {ui::comboBox("combo", {"First", "Second", "Third"}, value.bind()),
                            ui::label("underneath", "Content underneath the list")}));
    tree.measure([&](std::string_view text) { return faces->measure(text); });
    tree.layout(width, height);
    tree.key(ui::Key::Tab);
    auto paint = [&] {
      check(ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), ui::Colors{}),
            "popup owner painted");
    };
    paint();
    auto top = static_cast<uint32_t>(
        std::ceil((tree.find("combo")->bounds.y + tree.find("combo")->bounds.height) * scale /
                  window::kUnitScale));
    std::vector<uint32_t> underneath(pixels.begin() + size_t(top) * pw, pixels.end());
    auto preserved = [&] {
      return std::equal(underneath.begin(), underneath.end(), pixels.begin() + size_t(top) * pw);
    };
    tree.key(ui::Key::Space);
    auto viewport = ui::ComboBox::list(tree).list;
    paint();
    check(!preserved(), "an inline list covers the owner's content");
    tree.hostOverlay(true);
    paint();
    check(preserved(), "a pending popup leaves the owner's covered content visible");
    tree.overlayViewport(viewport);
    paint();
    check(preserved(), "a granted popup keeps the list out of the owner's pixels");
    tree.cancel();
    tree.overlayViewport({});
    tree.hostOverlay(false);
    paint();
    check(preserved(), "popup closure preserves the owner's covered content");
  }
}

// Drawing only what Damage says changed, and what an older buffer lacks, gives the same pixels as
// drawing everything, through hover, presses, typing, toggling, scrolling and an overlay, with
// one buffer and with two in turn.
void damage() {
  constexpr uint32_t scale = 150, width = 320, height = 300;
  auto pw = static_cast<int>(window::pixelsFor(width, scale));
  auto ph = static_cast<int>(window::pixelsFor(height, scale));
  auto faces = ui::Faces::open(kFamily, 14, scale);
  check(bool(faces), "damage test font loaded");
  if (!faces) {
    return;
  }
  ui::Lifetime owner;
  ui::State<std::string> text("text"), chosen("One");
  ui::State<bool> ticked(false);
  ui::State<float> level(3);
  auto view = [&] {
    std::vector<ui::Element> rows;
    for (int index = 0; index < 12; ++index) {
      rows.push_back(ui::label({}, "Row " + std::to_string(index)));
    }
    return ui::column("root",
                      {ui::row("buttons", {ui::button("one", "One", {owner.token(), [] {}}),
                                           ui::button("two", "Two", {owner.token(), [] {}})}),
                       ui::field("text", "Text", text.bind(), {.compact = true}),
                       ui::checkbox("tick", "Tick", ticked.bind()),
                       ui::comboBox("pick", {"One", "Two", "Three"}, chosen.bind()),
                       ui::slider("level", "Level", level.bind(), 0, 10, 1, 5),
                       ui::scroll("rows", std::move(rows), 90)});
  };
  ui::Tree tree;
  tree.update(view());
  tree.measure([&](std::string_view value) { return faces->measure(value); });
  tree.layout(width, height);

  for (int buffers : {1, 2}) {
    std::vector<std::vector<uint32_t>> stored(buffers, std::vector<uint32_t>(size_t(pw) * ph, 0));
    std::vector<uint32_t> expected(size_t(pw) * ph);
    ui::Damage damage;
    int frame = 0;
    bool same = true, small = true;
    auto present = [&](bool whole) {
      auto &pixels = stored[frame % buffers];
      // The first use of each buffer has no contents to keep.
      uint32_t age = frame < buffers ? 0 : static_cast<uint32_t>(buffers);
      auto changed = damage.changed(tree, *faces, controlPictures(), ui::Colors{}, pw, ph);
      auto stale = damage.stale(changed, age);
      {
        auto target =
            drawing::wrapRaster({pixels.data(), uint32_t(pw), uint32_t(ph), uint32_t(pw) * 4});
        target->getCanvas()->clipRegion(stale);
        ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), ui::Colors{});
      }
      {
        auto target =
            drawing::wrapRaster({expected.data(), uint32_t(pw), uint32_t(ph), uint32_t(pw) * 4});
        ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), ui::Colors{});
      }
      same = same && pixels == expected;
      int64_t area = 0;
      for (SkRegion::Iterator part(changed); !part.done(); part.next()) {
        area += int64_t(part.rect().width()) * part.rect().height();
      }
      small = small && (whole || area < int64_t(pw) * ph / 4);
      damage.presented(changed);
      ++frame;
    };
    present(true);
    present(true);
    auto bounds = [&](const char *path) { return tree.find(path)->bounds; };
    auto one = bounds("one"), two = bounds("two");
    tree.hover(one.x + 2, one.y + 2);
    present(false);
    tree.hover(two.x + 2, two.y + 2);
    present(false);
    tree.press(two.x + 2, two.y + 2);
    present(false);
    tree.release(two.x + 2, two.y + 2);
    present(false);
    tree.act("text", ui::Act::Focus);
    tree.text("s");
    tree.update(view());
    present(false);
    tree.act("tick", ui::Act::Activate);
    tree.update(view());
    present(false);
    tree.act("level", ui::Act::Increment);
    tree.update(view());
    present(false);
    auto rows = bounds("rows");
    tree.wheel(rows.x + 4, rows.y + 4, 40);
    present(false);
    tree.act("pick", ui::Act::Expand);
    present(false);
    tree.act("pick", ui::Act::Collapse);
    present(false);
    tree.unhover();
    present(false);
    check(same, buffers == 1 ? "drawing what changed matches drawing everything"
                             : "and so does drawing what two alternating buffers lack");
    check(small, "a change draws less than a quarter of the window");
  }
}

void raster(const char *output) {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  for (uint32_t scale : {120u, 150u, 240u}) {
    for (uint32_t width : {1u, 240u, 480u}) {
      constexpr uint32_t height = 660;
      auto pw = window::pixelsFor(width, scale), ph = window::pixelsFor(height, scale);
      auto stride = pw + 7;
      constexpr uint32_t guard = 0x12abcdef;
      std::vector<uint32_t> pixels(size_t(stride) * ph + 32, guard);
      auto target = drawing::wrapRaster({pixels.data() + 16, pw, ph, stride * 4});
      check(bool(target), "raster surface created");
      if (!target) {
        continue;
      }
      Form form;
      form.build(*registry);
      form.select("apps.example");
      ui::Tree tree;
      tree.update(form.view());
      tree.layout(width, height);
      tree.key(ui::Key::Tab);
      tree.key(ui::Key::Tab);
      tree.selectAll();
      sk_sp<SkPicture> picture;
      {
        auto faces = ui::Faces::open(kFamily, 14, scale);
        check(bool(faces), "font loaded");
        if (!faces) {
          return;
        }
        tree.measure([&](std::string_view value) { return faces->measure(value); });
        tree.layout(width, height);
        check(ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), ui::Colors{}),
              "Settings raster painted");
        SkPictureRecorder recorder;
        check(ui::paint(*recorder.beginRecording(pw, ph), tree, *faces, controlPictures(),
                        ui::Colors{}),
              "Settings recorded");
        picture = recorder.finishRecordingAsPicture();
      }
      auto expected = pixels;
      target->getCanvas()->clear(0xff000000);
      target->getCanvas()->drawPicture(picture);
      check(pixels == expected, "recorded controls retain text resources after face destruction");
      bool intact = true;
      for (size_t i = 0; i < 16; ++i) {
        intact &= pixels[i] == guard && pixels[pixels.size() - 1 - i] == guard;
      }
      for (uint32_t y = 0; y < ph; ++y) {
        for (uint32_t x = pw; x < stride; ++x) {
          intact &= pixels[16 + size_t(y) * stride + x] == guard;
        }
      }
      check(intact, "narrow and scaled painting preserves guard pixels");
      if (output && scale == 120 && width == 480) {
        auto file = std::fopen(output, "wb");
        check(bool(file), "preview opened");
        if (!file) {
          continue;
        }
        std::fprintf(file, "P6\n%u %u\n255\n", pw, ph);
        for (uint32_t y = 0; y < ph; ++y) {
          for (uint32_t x = 0; x < pw; ++x) {
            auto value = pixels[16 + size_t(y) * stride + x];
            unsigned char rgb[] = {static_cast<unsigned char>(value >> 16),
                                   static_cast<unsigned char>(value >> 8),
                                   static_cast<unsigned char>(value)};
            std::fwrite(rgb, 1, 3, file);
          }
        }
        std::fclose(file);
      }
    }
  }
  removeTree(root);
}

void colorPainting(const char *output) {
  for (uint32_t scale : {120u, 150u, 240u}) {
    for (uint32_t width : {1u, 100u, 320u}) {
      constexpr uint32_t height = 280;
      uint32_t pw = window::pixelsFor(width, scale), ph = window::pixelsFor(height, scale);
      std::vector<uint32_t> pixels(size_t(pw) * ph + 32, 0x12abcdef);
      auto target = drawing::wrapRaster({pixels.data() + 16, pw, ph, pw * 4});
      ui::State<std::string> value("#3A6EA5");
      ui::Tree tree;
      tree.update(ui::column("root", {ui::label("title", "Choose a color", ui::LabelStyle::Heading),
                                      ui::colorPicker("color", "Color", value.bind())}));
      tree.layout(width, height);
      tree.key(ui::Key::Tab);
      tree.key(ui::Key::Space);
      sk_sp<SkPicture> picture;
      {
        auto faces = ui::Faces::open(kFamily, 12, scale);
        check(bool(target) && bool(faces), "color picker drawing resources opened");
        if (!target || !faces) {
          return;
        }
        check(ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), ui::Colors{}),
              "color picker and panel paint at narrow and scaled sizes");
        SkPictureRecorder recorder;
        ui::paint(*recorder.beginRecording(pw, ph), tree, *faces, controlPictures(), ui::Colors{});
        picture = recorder.finishRecordingAsPicture();
      }
      auto expected = pixels;
      target->getCanvas()->clear(0);
      target->getCanvas()->drawPicture(picture);
      check(pixels == expected, "color picker gradients and labels survive recorded playback");
      bool intact = true;
      for (size_t i = 0; i < 16; ++i) {
        intact &= pixels[i] == 0x12abcdef && pixels[pixels.size() - 1 - i] == 0x12abcdef;
      }
      check(intact, "color panel preserves raster guards");
      if (output && scale == 120 && width == 320) {
        auto path = std::string(output) + ".color.ppm";
        auto file = std::fopen(path.c_str(), "wb");
        check(bool(file), "color preview opened");
        if (file) {
          std::fprintf(file, "P6\n%u %u\n255\n", pw, ph);
          for (size_t i = 16; i < pixels.size() - 16; ++i) {
            unsigned char rgb[] = {static_cast<unsigned char>(pixels[i] >> 16),
                                   static_cast<unsigned char>(pixels[i] >> 8),
                                   static_cast<unsigned char>(pixels[i])};
            std::fwrite(rgb, 1, 3, file);
          }
          std::fclose(file);
        }
      }
    }
  }
}

// A page of the window's own is listed among the system's domains, alphabetically, and shows in
// place of settings, without Apply.
void pages() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  Form form;
  int shown = 0;
  form.pages.push_back(
      {.name = "privacy",
       .heading = "Privacy",
       .view = [] { return std::vector<ui::Element>{ui::label("page-text", "A page")}; },
       .shown = [&shown] { ++shown; }});
  form.build(*registry);

  ui::Tree tree;
  tree.update(form.view());
  tree.layout(400, 600);
  const auto *picker = tree.find("pages");
  check(picker && tree.semantics(picker->id)->maximum == 4 && form.selected() == "system.boot",
        "the list names the page, and the form opens on the first domain");

  form.select("privacy");
  tree.update(form.view());
  check(form.selected() == "privacy" && shown == 1 && tree.find("page-text") &&
            !tree.find("reset") && !tree.find("system.boot.traceCategories"),
        "selecting a page brings it up to date and shows it without Restore defaults or settings");

  form.select("system.display");
  tree.update(form.view());
  tree.key(ui::Key::Tab);
  check(ui::names(tree.focus(), "pages") && tree.key(ui::Key::Down) &&
            form.selected() == "privacy" && shown == 2,
        "the page follows Display in the list, and choosing it brings it up to date again");
  tree.update(form.view());
  check(tree.key(ui::Key::Down) && form.selected() == "apps.example",
        "the system's domains and the page come before the others");
  form.select("privacy");
  form.build(*registry);
  check(form.selected() == "privacy", "a rebuild keeps the page shown");
  removeTree(root);
}

// A page standing in for a domain takes its place in the list, and selecting the domain selects
// the page, as the Display page does for system.display.
void replacingPages() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  Form form;
  form.pages.push_back(
      {.name = "displays", .heading = "Display", .replaces = "system.display", .view = [] {
         return std::vector<ui::Element>{ui::label("page-text", "A page")};
       }});
  form.build(*registry);

  ui::Tree tree;
  tree.update(form.view());
  tree.layout(400, 600);
  const auto *picker = tree.find("pages");
  check(picker && tree.semantics(picker->id)->maximum == 3,
        "the list names the page in place of the domain it stands in for");
  form.select("system.display");
  tree.update(form.view());
  check(form.selected() == "displays" && tree.find("page-text") &&
            !tree.find("system.display.scale"),
        "selecting the domain shows the page");
  removeTree(root);
}

void fixedFooter() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  Form form;
  form.build(*registry);
  form.select("apps.example");
  ui::Tree tree;
  tree.update(form.view());
  tree.measure([](std::string_view value) { return float(value.size()) * 6; });
  tree.layout(400, 220);
  auto category = tree.find("pages")->bounds;
  auto reset = tree.find("reset")->bounds;
  auto status = tree.find("status")->bounds;
  auto viewport = tree.find("settings")->bounds;
  auto footer = tree.find("footer")->bounds;
  check(ui::ScrollBar::of(*tree.find("settings")).shown &&
            viewport.x >= category.x + category.width && viewport.y + viewport.height < footer.y &&
            footer.y + footer.height <= 212,
        "a short Settings window keeps its list beside and its footer below the scroll viewport");
  tree.wheel(viewport.x + 1, viewport.y + 1, 10000);
  check(ui::ScrollRegion::offset(*tree.find("settings")) > 0, "the settings body scrolls");
  tree.update(form.view());
  auto same = [](ui::Rect a, ui::Rect b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
  };
  check(same(category, tree.find("pages")->bounds) && same(reset, tree.find("reset")->bounds) &&
            same(status, tree.find("status")->bounds),
        "scrolling and rebuilding keep the list, Restore defaults and status fixed");
  tree.key(ui::Key::Tab);
  tree.key(ui::Key::Tab);
  auto field = tree.find("apps.example.name")->bounds;
  check(ui::names(tree.focus(), "apps.example.name") && field.y >= viewport.y &&
            field.y + field.height <= viewport.y + viewport.height,
        "Tab reveals a field within the body without moving the footer");
  tree.layout(400, 360);
  check(tree.find("settings")->bounds.height > viewport.height &&
            tree.find("footer")->bounds.y + tree.find("footer")->bounds.height <= 352,
        "resizing grows the settings viewport and keeps the footer in the window");
  removeTree(root);
}

// In a wide window, the settings and their buttons fill the window beside the list, their controls
// start in the same place on every page, check boxes and radio buttons line up with the white of
// the fields, and the status bar runs along the window's bottom edge.
void formLayout() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  Form form;
  form.build(*registry);
  form.select("system.display");
  ui::Tree tree;
  tree.measure([](std::string_view value) { return float(value.size()) * 6; });
  tree.update(form.view());
  tree.layout(1200, 400, 0);
  const auto display = tree.find("system.display.scale")->bounds.x;
  const auto pane = tree.find("pane")->bounds;
  const auto bar = tree.find("status-bar")->bounds;
  const auto edge = tree.find("edge")->bounds;
  check(pane.x + pane.width == 1200 - 8 && pane.x > tree.find("pages")->bounds.x,
        "the settings beside the list grow with a wide window, to its margin");
  check(bar.x == 0 && bar.width == 1200 && bar.height == 22 && bar.y + bar.height == 400 &&
            tree.find("status")->element.label == form.status && !tree.find("help"),
        "the status bar spans the window's bottom edge and says the form's status, without help");
  check(edge.height == 2 && edge.width == pane.width &&
            edge.y >= tree.find("settings")->bounds.y + tree.find("settings")->bounds.height &&
            edge.y + edge.height < tree.find("reset")->bounds.y,
        "an etched line divides the settings from their buttons");

  form.select("apps.example");
  tree.update(form.view());
  tree.layout(1200, 400, 0);
  const auto field = tree.find("apps.example.name")->bounds.x;
  check(field == display, "every page's controls start in one column");
  check(tree.find("apps.example.enabled")->bounds.x == field + 2 &&
            tree.find("apps.example.rotation-0")->bounds.x == field + 2,
        "check boxes and radio buttons start where a field's white does");
  removeTree(root);
}

// A number stepped by its arrows, the keys and the wheel, typed within its limits.
void spinBoxes() {
  ui::Lifetime owner;
  ui::State<std::string> value(std::string("4"));
  ui::State<std::string> other{std::string()};
  int changes = 0;
  ui::Tree tree;
  bool enabled = true;
  auto view = [&] {
    auto spin =
        ui::spinBox("count", "Count", value.bind(), {.minimum = 0, .maximum = 10, .step = 2},
                    {owner.token(), [&] { ++changes; }});
    spin.enabled = enabled;
    return ui::column("root", {std::move(spin), ui::field("other", "Other", other.bind())});
  };
  tree.update(view());
  tree.layout(200, 100);
  auto bounds = tree.find("count")->bounds;
  check(tree.find("count")->element.role() == ui::Role::SpinBox && bounds.width == 72 &&
            bounds.height == 22,
        "a spin box is a compact, narrow field");
  tree.key(ui::Key::Tab);
  check(tree.key(ui::Key::Up) && value.get() == "6" && changes == 1,
        "Up steps the value and reports it");
  check(tree.key(ui::Key::PageUp) && value.get() == "10", "Page Up steps further, to the maximum");
  check(tree.key(ui::Key::Up) && value.get() == "10" && changes == 2,
        "a step at the end of the range changes nothing but is still taken");
  value.set("3");
  tree.update(view());
  tree.key(ui::Key::Down);
  check(value.get() == "2", "a step from between steps lands on a whole step");
  check(!tree.text("x") && value.get() == "2", "letters are not typed into a number");
  tree.text("9");
  check(value.get() == "29", "digits are typed as into a field");
  tree.key(ui::Key::Tab);
  check(value.get() == "10", "a number out of range is brought to its nearer end as focus leaves");
  value.set("4");
  tree.update(view());
  check(!tree.wheel(bounds.x + 4, bounds.y + 4, -40) && value.get() == "4",
        "the wheel over a spin box without focus is left for scrolling");
  click(tree, bounds.x + bounds.width - 8, bounds.y + 6);
  check(value.get() == "6" && ui::names(tree.focus(), "count"),
        "a press on the upper arrow focuses and steps up");
  check(tree.wheel(bounds.x + 4, bounds.y + 4, -40) && value.get() == "8",
        "the wheel steps the focused spin box");
  click(tree, bounds.x + bounds.width - 8, bounds.y + 16);
  check(value.get() == "6", "a press on the lower arrow steps down");
  tree.press(bounds.x + bounds.width - 8, bounds.y + 6);
  check(tree.repeating() && tree.repeat() && value.get() == "10", "a held arrow repeats");
  tree.release(bounds.x + bounds.width - 8, bounds.y + 6);
  enabled = false;
  tree.update(view());
  check(!tree.press(bounds.x + bounds.width - 8, bounds.y + 6) && value.get() == "10",
        "a disabled spin box takes no input");
}

// A list of choices: as wide as its widest item, selecting on a press and keeping the selection
// below its rows.
void listBoxes() {
  ui::Lifetime owner;
  ui::State<std::optional<size_t>> selected(std::optional<size_t>(1));
  int changes = 0;
  ui::Tree tree;
  auto view = [&] {
    return ui::column("root", {ui::listBox("items", {"One", "Three", "Eleven"}, selected.bind(),
                                           {owner.token(), [&] { ++changes; }})});
  };
  tree.measure([](std::string_view text) { return float(text.size()) * 6; });
  tree.update(view());
  tree.layout(300, 300);
  auto *node = tree.find("items");
  check(node && node->bounds.width == 36 + 8 + 15 + 2,
        "a list box is as wide as its widest item, with its insets, rule and scroll bar's room");
  auto rows = ui::TableGeometry::of(*node);
  check(rows.header.height == 0 && rows.body.y == node->bounds.y + 1, "a list box has no header");
  auto row = rows.row(2);
  click(tree, row.x + 2, row.y + 2);
  check(selected.get() == 2u && changes == 1, "a press on a row selects it");
  click(tree, row.x + 2, row.y + 100);
  check(selected.get() == 2u && changes == 1, "a press below the rows keeps the selection");
  tree.key(ui::Key::Up);
  check(selected.get() == 1u && changes == 2, "the keys move the selection");
  tree.text("e");
  check(selected.get() == 2u, "typing finds a row");

  // A window's first layout can be at a height with no room for a row, before it takes its size.
  selected.set(0);
  ui::Tree opening;
  opening.measure([](std::string_view text) { return float(text.size()) * 6; });
  auto filled = view();
  filled.children.front().height = ui::fill();
  opening.update(std::move(filled));
  opening.layout(300, 16);
  opening.layout(300, 40);
  check(ui::TableGeometry::of(*opening.find("items")).offset == 0,
        "a list shorter than a row shows its selection's top, and so stays at the top once taller");

  // A long list given a width asks for none of its rows to lay out, only those it draws.
  size_t asked = 0;
  ui::State<std::optional<size_t>> chosen(std::optional<size_t>(0));
  ui::Table many;
  many.columns = {{"name", {}, ui::fill()}};
  many.count = 100000;
  many.row = [&](size_t index) {
    ++asked;
    return ui::TableRow{.cells = {"Row " + std::to_string(index)}};
  };
  many.selected = chosen.bind();
  many.header = false;
  auto list = ui::table("long", std::move(many));
  list.width = 200;
  list.height = ui::fill();
  ui::Tree longer;
  longer.measure([](std::string_view text) { return float(text.size()) * 6; });
  longer.update(ui::column("root", {std::move(list)}));
  longer.layout(300, 300);
  check(asked < 100, "a list given a width does not ask for every row to lay out");
}

// The controls the schema's annotations choose beyond a field: a spin box, presets, a font, a list
// to reorder, a map of single values and an array of objects, and a setting depending on another.
void richForm() {
  const auto root = scratchRoot();
  auto registry = scratchRegistry(root);
  check(writeTree(root + "/System/Apps/Rich.schema.json", R"json({
    "type": "object", "properties": {
      "size": {"type": "integer", "minimum": 8, "maximum": 24, "default": 12, "title": "Size",
               "x-ui-control": "spin", "x-ui-unit": "units"},
      "timeout": {"type": "number", "minimum": 0, "maximum": 240, "default": 5, "title": "Timeout",
                  "x-ui-unit": "min", "x-ui-control": "dropdown", "x-ui-presets": [0, 5, 10],
                  "x-ui-enum-titles": ["Never", "5 minutes", "10 minutes"]},
      "auto": {"type": "boolean", "default": true, "title": "Automatic"},
      "servers": {"type": "array", "title": "Servers", "default": ["a", "b"],
                  "items": {"type": "string"},
                  "x-ui-enabled-when": {"key": "auto", "value": true}},
      "family": {"type": "string", "default": "Noto Sans", "title": "Family",
                 "x-ui-control": "font"},
      "opens": {"type": "object", "title": "Opens", "default": {}, "x-ui-entry-noun": "type",
                "additionalProperties": {"type": "string", "minLength": 1, "title": "Application",
                                         "x-ui-control": "application"}},
      "programs": {"type": "object", "title": "Programs", "default": {"Web": true, "Gone": true},
                   "x-ui-entry-noun": "application", "x-ui-entry-names": "applications",
                   "additionalProperties": {"type": "boolean", "title": "Allowed",
                                            "default": true}},
      "nets": {"type": "array", "title": "Nets", "default": [], "x-ui-entry-title": "name",
               "x-ui-entry-noun": "net",
               "items": {"type": "object", "additionalProperties": false, "required": ["name"],
                         "properties": {
                           "name": {"type": "string", "minLength": 1},
                           "join": {"type": "boolean", "default": true, "title": "Join"},
                           "secret": {"type": "string", "x-ui-hidden": true}}}}
    }
  })json"),
        "rich form fixture written");
  std::vector<Diagnostic> diagnostics;
  check(registry->load(diagnostics), "rich form fixture loaded");
  Form form;
  form.fontFamilies = [](bool) { return std::vector<std::string>{"Mono", "Serif"}; };
  form.applications = [] {
    return std::vector<Form::Choice>{{"Text editor", "Editor"}, {"Web", "/User/Apps/Web/Web"}};
  };
  form.applicationName = [](const std::string &application) {
    return application == "Web" ? "Web Browser" : "";
  };
  form.build(*registry);
  form.select("apps.rich");
  auto declare = [&](ui::Tree &tree) {
    tree.update(form.view());
    tree.layout(640, 900);
  };
  ui::Tree tree;
  declare(tree);

  auto *size = form.field("apps.rich.size");
  check(size && size->title == "Size" && tree.find("apps.rich.size") &&
            tree.find("apps.rich.size")->element.role() == ui::Role::SpinBox &&
            tree.find("apps.rich.size-unit")->element.label == "units",
        "an annotated number is a spin box captioned by its title, with its unit beside it");

  auto *timeout = form.field("apps.rich.timeout");
  check(timeout && timeout->title == "Timeout" && timeout->shown.get() == "5 minutes" &&
            tree.find("apps.rich.timeout")->element.role() == ui::Role::ComboBox,
        "a number with presets is a drop-down of their titles");
  Diagnostic error;
  check(registry->set("apps.rich.timeout", Value(7), error) && form.refresh(*registry, "apps.rich"),
        "a value between the presets loads");
  declare(tree);
  check(timeout->shown.get() == "7 min",
        "a value between the presets is still shown, with its unit");

  check(tree.find("apps.rich.family")->element.role() == ui::Role::ComboBox &&
            tree.semantics("apps.rich.family")->options ==
                std::vector<std::string>{"Mono", "Serif", "Noto Sans"},
        "a font setting lists the families, and one not installed as what the setting says");

  auto *servers = form.field("apps.rich.servers");
  check(servers && servers->content.get() == R"(["a","b"])" &&
            tree.find("apps.rich.servers")->element.role() == ui::Role::Table,
        "a list of strings is a list box of them");
  servers->row.set(size_t(0));
  servers->item.set("c");
  declare(tree);
  check(!ui::enabled(tree.find("apps.rich.servers-up")->element) &&
            ui::enabled(tree.find("apps.rich.servers-down")->element),
        "the first row cannot be moved up");
  auto *adding = tree.find("apps.rich.servers-add");
  click(tree, adding->bounds.x + 4, adding->bounds.y + 4);
  check(servers->content.get() == R"(["a","c","b"])" && servers->row.get() == 1u &&
            servers->item.get().empty(),
        "an item is added after the selected row and selected");
  declare(tree);
  auto *down = tree.find("apps.rich.servers-down");
  click(tree, down->bounds.x + 4, down->bounds.y + 4);
  check(servers->content.get() == R"(["a","b","c"])" && servers->row.get() == 2u,
        "a row moves down and stays selected");
  servers->item.set("c");
  declare(tree);
  adding = tree.find("apps.rich.servers-add");
  click(tree, adding->bounds.x + 4, adding->bounds.y + 4);
  check(servers->content.get() == R"(["a","b","c"])" &&
            form.status.ends_with("already in Servers."),
        "an item already listed is refused");
  servers->row.set(size_t(0));
  declare(tree);
  auto *remove = tree.find("apps.rich.servers-remove");
  click(tree, remove->bounds.x + 4, remove->bounds.y + 4);
  check(form.apply(*registry, error), "saving writes a list");
  const auto *written = registry->get("apps.rich.servers");
  check(written && written->isArray() && written->asArray().size() == 2 &&
            written->asArray()[0].asString() == "b" && written->asArray()[1].asString() == "c",
        "a list is written whole in its order");

  // A setting that depends on another, with its caption too, is disabled until the other allows it.
  check(ui::enabled(tree.find("apps.rich.servers")->element), "a dependent setting starts enabled");
  form.field("apps.rich.auto")->flag.set(false);
  declare(tree);
  check(!ui::enabled(tree.find("apps.rich.servers")->element) &&
            !ui::enabled(tree.find("apps.rich.servers-add")->element) &&
            !tree.find("apps.rich.servers-label")->element.enabled,
        "a dependent setting and its caption are disabled when the other does not allow it");
  form.field("apps.rich.auto")->flag.set(true);

  // A map of single values, chosen from the applications.
  auto *opens = form.mapAt("apps.rich.opens");
  check(form.addEntry(*opens, "text/plain"), "an entry is added to a map of single values");
  declare(tree);
  check(tree.find("status")->element.label.ends_with(
            "Opens / text/plain / Application needs a value."),
        "a new entry of a single value needs that value before it is saved");
  check(form.apply(*registry, error) && !registry->get("apps.rich.opens.text/plain") &&
            Form::entryNames(*opens) == std::vector<std::string>{"text/plain"},
        "and waits in the form for it, though the rest is saved");
  auto *chosen = form.field("apps.rich.opens.text/plain");
  check(chosen && tree.find("apps.rich.opens.text|plain")->element.role() == ui::Role::ComboBox &&
            tree.semantics("apps.rich.opens.text|plain")->options.front() == "Text editor",
        "an application setting lists them by the names people see");
  chosen->content.set("/User/Apps/Web/Web");
  check(form.apply(*registry, error) &&
            registry->get("apps.rich.opens.text/plain")->asString() == "/User/Apps/Web/Web",
        "the chosen application is written by the name a setting uses");

  // A map of applications, by the names people see, which programs add to.
  auto *programs = form.mapAt("apps.rich.programs");
  programs->selected.set("Web");
  declare(tree);
  auto listed = tree.semantics("apps.rich.programs-entries")->options;
  check(std::ranges::contains(listed, "Web Browser") && std::ranges::contains(listed, "Gone") &&
            programs->shown.get() == "Web Browser" && !tree.find("apps.rich.programs-add"),
        "a map of applications lists them by name, and has no Add");

  // An array of objects, as named entries: what the form cannot show of one is kept.
  auto *nets = form.mapAt("apps.rich.nets");
  check(nets && nets->noun == "net" && form.addEntry(*nets, "home"), "an array entry is added");
  auto *join = form.field("apps.rich.nets.#0.join");
  check(join && join->flag.get(), "an added array entry starts at its schema's defaults");
  check(form.apply(*registry, error), "saving writes an array of objects");
  check(registry->set(
            "apps.rich.nets",
            [] {
              Value::Array elements;
              elements.emplace_back(Value::Object{
                  {"name", Value("home")}, {"join", Value(true)}, {"secret", Value("kept")}});
              elements.emplace_back(Value::Object{{"name", Value("work")}});
              return Value(std::move(elements));
            }(),
            error) &&
            form.refresh(*registry, "apps.rich") &&
            Form::entryNames(*nets) == std::vector<std::string>{"home", "work"},
        "an array changed elsewhere is read again, its entries named by the title member");
  declare(tree);
  nets->selected.set("work");
  declare(tree);
  check(tree.find("apps.rich.nets.#1.join") && !tree.find("apps.rich.nets.#1.name") &&
            !tree.find("apps.rich.nets.#0.join") && !tree.find("apps.rich.nets.#1.secret"),
        "only the chosen entry is shown, without the member that names it or a hidden one");
  form.field("apps.rich.nets.#0.join")->flag.set(false);
  check(form.removeEntry(*nets, "work") && form.apply(*registry, error), "saving writes the array");
  const auto *array = registry->get("apps.rich.nets");
  check(array && array->asArray().size() == 1 &&
            array->asArray()[0].find("join")->asBoolean() == false &&
            array->asArray()[0].find("secret")->asString() == "kept",
        "an array is written whole, keeping what the form cannot show");
  removeTree(root);
}

// Lengths: fills share by weight, fixed and content lengths stay, and minimums and maximums hold.
// Every height that holds a line of text grows with the text: by nothing for Noto Sans at 12 units,
// and by how much taller a larger font's text is, the same at every scale.
void textGrowth() {
  for (uint32_t scale : {120u, 150u, 180u, 200u}) {
    auto growth = [&](uint32_t size) {
      auto faces = ui::Faces::open("Noto Sans", size, scale, false);
      return faces ? faces->growth() : -1.0f;
    };
    check(growth(12) == 0 && growth(8) == 0, "12 units, or a smaller size, grows nothing");
    check(growth(13) == 1 && growth(14) == 3 && growth(16) == 5 && growth(24) == 16,
          "a larger font grows rows by the span its text adds, the same at every scale");
  }
  check(ui::textGrowth("Noto Sans", 14) == 3 && ui::textGrowth("No Such Family", 14) == 0,
        "the growth for a family and size, without sizing faces");
  if (auto faces = ui::Faces::open("Noto Sans", 12, 120, false)) {
    SkFontMetrics metrics;
    faces->text().font().getMetrics(&metrics);
    check(std::abs(metrics.fDescent - metrics.fAscent - ui::Faces::kFittedSpan) < 0.01f,
          "the metrics fit Noto Sans at 12 units");
  }

  constexpr float kGrowth = 3;
  ui::Lifetime owner;
  ui::State<bool> on(false);
  ui::State<std::string> text("value"), choice("One"), count("1"), page("first");
  ui::Table table;
  table.columns = {{"name", "Name", ui::fill()}};
  table.count = 40;
  table.row = [](size_t index) { return ui::TableRow{.cells = {std::to_string(index)}}; };
  auto files = ui::table("table", std::move(table));
  files.height = 200;
  auto heading = ui::label("heading", "Heading", ui::LabelStyle::Heading);
  heading.height = ui::textHeight(26);
  auto shown = ui::label("shown", "Shown");
  shown.height = ui::textHeight(18 * 3, 3);
  auto view = [&] {
    return ui::column(
        "root",
        {std::move(heading), std::move(shown), ui::label("label", "Label"),
         ui::paragraph("paragraph", "one two three four five six"),
         ui::button("button", "Button", {owner.token(), [] {}}),
         ui::checkbox("check", "Check", on.bind()), ui::field("captioned", "Caption", text.bind()),
         ui::field("compact", "Compact", text.bind(), {.compact = true}),
         ui::comboBox("combo", {"One", "Two", "Three"}, choice.bind()),
         ui::spinBox("spin", "Count", count.bind(), {.minimum = 0, .maximum = 9}),
         ui::tabs("tabs", {{"first", "First"}}, page.bind(), ui::label("page", "Page")),
         std::move(files), ui::statusBar("status", {ui::label("cell", "Cell")})},
        {.gap = 0, .inset = 0});
  };
  ui::Tree tree;
  tree.measure([](std::string_view value) { return 8.0f * static_cast<float>(value.size()); });
  tree.textGrowth(kGrowth);
  check(tree.update(view()), "a column of controls declares");
  tree.layout(160, 2000, 0);
  auto height = [&](std::string_view key) {
    const auto *node = tree.find(key);
    return node ? node->bounds.height : -1;
  };
  check(height("label") == 18 + kGrowth && height("check") == 18 + kGrowth,
        "a label's line and a check box's row grow");
  check(height("paragraph") == 2 * (18 + kGrowth), "as does each line of a paragraph");
  check(height("button") == 22 + kGrowth && height("compact") == 22 + kGrowth &&
            height("combo") == 22 + kGrowth && height("spin") == 22 + kGrowth &&
            height("status") == ui::kStatusBarHeight + kGrowth,
        "push buttons, fields, combo and spin boxes and status bars grow");
  check(height("captioned") == 18 + 4 + 22 + 2 * kGrowth,
        "a captioned field's caption and box each grow");
  check(height("heading") == 26 + kGrowth && height("shown") == 3 * (18 + kGrowth),
        "a text height grows by the growth for each line it holds");
  auto strip = ui::TabStrip::of(tree, *tree.find("tabs"));
  check(strip.strip.height == ui::TabStrip::kStrip + kGrowth &&
            strip.tabs.front().height == ui::TabStrip::kStrip + kGrowth,
        "a tab control's strip grows");
  auto geometry = ui::TableGeometry::of(*tree.find("table"));
  check(geometry.header.height == ui::TableGeometry::kHeader + kGrowth &&
            geometry.rowHeight == ui::TableGeometry::kRow + kGrowth &&
            geometry.row(1).y == geometry.body.y + geometry.rowHeight,
        "a table's header and rows grow");
  check(geometry.rowAt(geometry.body.x + 4, geometry.body.y + 18 + kGrowth / 2) == 0,
        "and a point is on the row drawn there");

  // Open, the combo box's rows grow, and so does a menu's.
  tree.focusOn(tree.find("combo")->id);
  tree.key(ui::Key::Space);
  auto list = ui::ComboBox::list(tree);
  check(list.shown && list.rowHeight == ui::DropDown::kRow + kGrowth &&
            list.row(1).y == list.row(0).y + ui::DropDown::kRow + kGrowth,
        "an open combo box's rows grow");
  auto menu = ui::menu("menu", {ui::menuItem("first", "First", {}), ui::separator("rule"),
                                ui::menuItem("second", "Second", {})});
  check(ui::menuHeight(menu, kGrowth) == ui::menuHeight(menu, 0) + 2 * kGrowth,
        "a menu's rows grow, and its separators do not");
}

void lengths() {
  ui::Tree tree;
  auto a = ui::label("a", "A");
  a.width = ui::fill();
  auto b = ui::label("b", "B");
  b.width = ui::fill(2);
  auto c = ui::label("c", "C");
  c.width = 40;
  tree.update(ui::row("row", {a, b, c}));
  tree.layout(106 + 2 * 8 + 2 * 4, 40);
  check(tree.find("a")->bounds.width == 22 && tree.find("b")->bounds.width == 44 &&
            tree.find("c")->bounds.width == 40,
        "a row's fills share what its fixed children leave, by weight");

  a.width = ui::fill().atLeast(30);
  b.width = ui::fill().atMost(10);
  tree.update(ui::row("row", {a, b, c}));
  check(tree.find("a")->bounds.width == 33 && tree.find("b")->bounds.width == 10,
        "a fill keeps to its minimum and maximum");

  auto top = ui::label("top", "Top");
  auto middle = ui::label("middle", "Middle");
  middle.height = ui::fill(3);
  auto bottom = ui::label("bottom", "Bottom");
  bottom.height = ui::fill();
  tree.update(ui::column("column", {top, middle, bottom}));
  tree.layout(100, 18 + 2 * 4 + 80 + 2 * 8);
  check(tree.find("top")->bounds.height == 18 && tree.find("middle")->bounds.height == 60 &&
            tree.find("bottom")->bounds.height == 20,
        "a column's fills share its remaining height by weight");

  auto wide = ui::button("wide", "Wide", {});
  wide.width = ui::content().atLeast(120);
  tree.update(ui::column("column", {wide}));
  tree.measure([](std::string_view value) { return float(value.size()) * 6; });
  tree.layout(300, 100);
  check(tree.find("wide")->bounds.width == 120, "a content length grows to its minimum");

  // Eight units a letter, so "one two" is 56 wide.
  auto eight = [](std::string_view text) { return 8.0f * static_cast<float>(text.size()); };
  auto lines = ui::wrapLines("one two three\nfour", 60, eight);
  check(lines.size() == 3 && lines[0] == "one two" && lines[1] == "three" && lines[2] == "four",
        "text wraps at the spaces where a line would grow too wide, and at newlines");
  lines = ui::wrapLines("unbreakable", 40, eight);
  check(lines.size() == 3 && lines[0] == "unbre" && lines[1] == "akabl" && lines[2] == "e",
        "a word too wide for a line is broken where it is full");
  lines = ui::wrapLines("a unbreakable b", 40, eight);
  check(lines.size() == 4 && lines[0] == "a" && lines[1] == "unbre" && lines[3] == "e b",
        "from a line of its own, with what follows it after its end");
  lines = ui::wrapLines("e\u0301e\u0301", 8, [](std::string_view text) {
    return 8.0f * static_cast<float>(std::ranges::count(text, 'e'));
  });
  check(lines.size() == 2 && lines[0] == "e\u0301", "and never within a character");
  check(ui::wrapLines("unbreakable", 4, eight).size() == 11 &&
            ui::wrapLines("unbreakable", 0, eight).size() == 1,
        "a line has at least one, and no room at all breaks no words");
  lines = ui::wrapLines("long-word", 48, eight);
  check(lines.size() == 2 && lines[0] == "long-" && lines[1] == "word",
        "text wraps where Unicode's line breaking allows, such as after a hyphen");

  auto note = ui::paragraph("note", "one two three four five");
  tree.update(ui::column("column", {note, ui::label("after", "After")}));
  tree.measure(eight);
  tree.layout(80 + 2 * 8, 200);
  check(tree.find("note")->bounds.height == 3 * 18 &&
            tree.find("after")->bounds.y == 8 + 3 * 18 + 4,
        "a wrapping label is a line tall for each line at its width, and pushes what follows");
  tree.layout(400, 200);
  check(tree.find("note")->bounds.height == 18, "and one line when it fits");

  // A question is as tall as what it says, whatever its host shows.
  auto asked = [&](std::string text) {
    auto popup =
        ui::question("ask", "Ask", {ui::paragraph("question", std::move(text))},
                     {ui::defaultButton("yes", "Yes", {}), ui::button("no", "No", {})}, {}, 200);
    ui::Room room{.height = 300};
    room.tall = [&](float width) { return tree.tall(popup.content, width, popup.padding); };
    auto size = popup.fit(room);
    ui::Tree shown;
    shown.measure(eight);
    shown.update(std::move(popup.content));
    shown.layout(size.width, size.height, popup.padding);
    auto answer = shown.find("no")->bounds;
    check(size.width == 200 && (size.height == 300 || answer.y + answer.height + 8 == size.height),
          "a question ends just below its buttons");
    return size.height;
  };
  auto brief = asked("Delete it?");
  check(brief == 8 + 18 + 8 + 22 + 8 && asked("Delete " + std::string(60, 'n') + "?") == brief + 54,
        "a name too long for a line makes it taller");
  check(asked(std::string(2000, 'n')) == 300, "as far as the screen has room");

  // A label in a style with a face of its own is as wide as that face draws it: tabular figures
  // can be wider than a font's default ones.
  auto size = ui::label("size", "1,111 KB", ui::LabelStyle::Tabular);
  size.width = ui::content();
  auto name = ui::label("name", "1,111 KB");
  name.width = ui::content();
  tree.update(ui::row("row", {size, name}));
  tree.measureStyle(ui::LabelStyle::Tabular,
                    [](std::string_view text) { return 10.0f * static_cast<float>(text.size()); });
  tree.layout(400, 40);
  check(tree.find("size")->bounds.width == 80 && tree.find("name")->bounds.width == 64,
        "a tabular label is measured in the tabular face, other text in the regular one");

  ui::Element bad = ui::label("bad", "Bad");
  bad.width = ui::fill().atLeast(20).atMost(10);
  check(!tree.update(bad), "a length whose minimum passes its maximum is refused");
}

// A flow keeps its sections in one column while they fit its height, and otherwise lays them down
// as few columns as fit them, at least its minimum wide, or as many as its width holds.
void flows() {
  ui::Tree tree;
  auto view = [](float height) {
    std::vector<ui::Element> sections;
    for (const char *name : {"a", "b", "c", "d"}) {
      auto section = ui::label(name, name);
      section.height = 50;
      sections.push_back(std::move(section));
    }
    auto flowed = ui::flow("flow", std::move(sections), 100, height);
    return ui::column("root", {std::move(flowed)});
  };
  // 403 wide leaves 384 beside the scroll bar: three columns of 100 and the gaps between them.
  tree.update(view(4 * 50 + 3 * 4));
  tree.layout(403, 400, 0);
  auto at = [&](const char *name) { return tree.find(name)->bounds; };
  check(at("a").x == 0 && at("d").x == 0 && at("d").y == 3 * 54 && at("a").width == 384 &&
            !ui::ScrollBar::of(*tree.find("flow")).shown,
        "sections that fit stay in one column as wide as the flow");
  tree.update(view(120));
  tree.layout(403, 400, 0);
  check(at("b").x == 0 && at("b").y == 54 && at("c").x == 180 + ui::kFlowGap && at("c").y == 0 &&
            at("c").width == 180 && at("d").y == 54 && !ui::ScrollBar::of(*tree.find("flow")).shown,
        "sections that would scroll flow into as few columns as fit them");
  tree.update(view(60));
  tree.layout(403, 400, 0);
  check(at("b").x == 0 && at("c").x == 112 + ui::kFlowGap && at("c").y == 0 &&
            at("d").x == 2 * (112 + ui::kFlowGap) && ui::ScrollBar::of(*tree.find("flow")).shown &&
            ui::ScrollRegion::content(*tree.find("flow")) == 104,
        "with no number of columns fitting, as many as fit across scroll the least, the earlier "
        "columns taking more");
  tree.layout(200, 400, 0);
  check(at("d").x == 0 && ui::ScrollRegion::content(*tree.find("flow")) == 4 * 50 + 3 * 4,
        "a flow too narrow for two columns scrolls one");
}
} // namespace
// The cursor a tree asks for follows what the pointer is over: the I-beam on a text field and the
// arrow on anything else, including nothing.
void cursors() {
  ui::Lifetime owner;
  ui::State<std::string> typed("");
  ui::Tree tree;
  tree.update(ui::column("root", {ui::field("name", "Name", typed.bind()),
                                  ui::button("go", "Go", {owner.token(), [] {}})}));
  tree.layout(480, 400);

  check(tree.cursor() == icons::cursors::kArrow, "nothing pointed at is the arrow");

  auto centre = [&](const char *id, float &x, float &y) {
    const auto *node = tree.find(id);
    check(node != nullptr, "a control to point at");
    x = node ? node->bounds.x + node->bounds.width / 2 : 0;
    y = node ? node->bounds.y + node->bounds.height / 2 : 0;
  };

  float x = 0, y = 0;
  centre("name", x, y);
  tree.hover(x, y);
  check(tree.cursor() == icons::cursors::kText, "a text field is the I-beam");

  centre("go", x, y);
  tree.hover(x, y);
  check(tree.cursor() == icons::cursors::kArrow, "a button is the arrow");

  centre("name", x, y);
  tree.hover(x, y);
  tree.unhover();
  check(tree.cursor() == icons::cursors::kArrow, "and leaving is the arrow again");
}

// A table as tall as its rows are, of the height asked for, does not scroll: it has no bar or room
// for one, and leaves the wheel to what it is in.
void unscrolledTables() {
  ui::Table table;
  table.columns = {
      {.key = "name", .title = "Name"},
      {.key = "full", .title = "Full", .width = ui::fixed(80), .numeric = true, .meter = true}};
  table.count = 3;
  table.row = [](size_t index) {
    return ui::TableRow{.cells = {"Volume " + std::to_string(index), "50%"},
                        .values = {std::nullopt, 0.5}};
  };
  table.rowHeight = 17.5f;
  table.scrolls = false;
  auto rows = ui::table("rows", std::move(table));
  rows.height = ui::fixed(4 * 17.5f + 2);
  ui::Tree tree;
  tree.update(ui::column("root", {std::move(rows)}));
  tree.layout(200, 72, 0);
  const auto &node = *tree.find("rows");
  auto geometry = ui::TableGeometry::of(node);
  const auto &last = geometry.columns.back();
  check(geometry.header.height == 17.5f && geometry.rowHeight == 17.5f &&
            geometry.body.height == 3 * 17.5f && !geometry.bar.shown,
        "a table's header and rows have the height it gives them");
  check(last.x + last.width == geometry.body.x + geometry.body.width,
        "a table that does not scroll keeps no room for a bar");
  check(!tree.wheel(50, 40, ui::kWheelDetent), "nor takes the wheel");
}

// A table: selecting and opening rows, moving the selection, finding a row by typing, sorting by
// its header, and starting again at the top for new contents.
void tables() {
  std::vector<std::string> names;
  for (const char *name : {"Apple", "banana", "Cherry", "chives", "Date"}) {
    names.push_back(name);
  }
  while (names.size() < 30) {
    names.push_back("z" + std::to_string(names.size()));
  }
  ui::State<std::optional<size_t>> selected(std::nullopt);
  ui::State<ui::TableSort> sort(ui::TableSort{"name", false});
  ui::State<std::string> address("/one");
  ui::State<ui::TableWidths> widths({});
  ui::Lifetime lifetime;
  int opened = 0, changes = 0, sorts = 0, went = 0, defaults = 0, resized = 0, removed = 0,
      pasted = 0;
  std::optional<size_t> removedRow;
  std::string contents = "/one";
  std::function<void()> chosen;
  auto view = [&] {
    ui::Table table;
    table.columns = {{"name", "Name"}, {"size", "Size", ui::fixed(80), true, true}};
    table.count = names.size();
    table.row = [&](size_t index) { return ui::TableRow{ui::Icon::File, {names[index], "1 KB"}}; };
    table.selected = selected.bind();
    table.sort = sort.bind();
    table.widths = widths.bind();
    table.contents = contents;
    table.selectionChanged = {lifetime.token(), [&] {
                                ++changes;
                                if (chosen) {
                                  chosen();
                                }
                              }};
    table.sorted = {lifetime.token(), [&] { ++sorts; }};
    table.resized = {lifetime.token(), [&] { ++resized; }};
    table.menu = [&](std::optional<size_t>) {
      auto row = selected.get();
      return std::vector<ui::Element>{
          ui::menuItem("remove", "Remove",
                       {lifetime.token(),
                        [&, row] {
                          ++removed;
                          removedRow = row;
                        }},
                       row.has_value()),
          ui::menuItem("paste", "Paste", {lifetime.token(), [&] { ++pasted; }})};
    };
    auto files = ui::table("files", std::move(table), {lifetime.token(), [&] { ++opened; }});
    files.height = ui::fill();
    auto field = ui::field("address", "Address", address.bind(), {.compact = true});
    field.action = {lifetime.token(), [&] { ++went; }};
    return ui::column("window",
                      {std::move(field), std::move(files),
                       ui::defaultButton("ok", "OK", {lifetime.token(), [&] { ++defaults; }})});
  };
  ui::Tree tree;
  check(tree.update(view()), "a table declares");
  tree.layout(300, 252, 0);
  const auto &node = *tree.find("files");
  auto geometry = ui::TableGeometry::of(node);
  check(node.bounds.height == 200 && geometry.header.height == ui::TableGeometry::kHeader &&
            geometry.columns.size() == 2 && geometry.columns[1].width == 80 &&
            geometry.columns[0].width == 300 - 2 - ui::ScrollBar::kWidth - 80,
        "fixed columns keep their width and fills share what is left, beside the scroll bar");
  check(geometry.bar.shown, "rows that do not fit scroll");
  auto rowY = [&](size_t index) {
    auto g = ui::TableGeometry::of(*tree.find("files"));
    return g.row(index).y + 9;
  };

  click(tree, 40, rowY(2));
  check(selected.get() == 2 && changes == 1 && opened == 0, "a press on a row selects it");
  check(tree.press(40, rowY(2), false, 2) && opened == 1 && changes == 1,
        "a second press on the selected row opens it");
  tree.release(40, rowY(2));
  tree.key(ui::Key::Down);
  check(selected.get() == 3 && changes == 2, "Down moves the selection");
  tree.key(ui::Key::End);
  geometry = ui::TableGeometry::of(*tree.find("files"));
  check(selected.get() == 29 && geometry.offset == 30 * 18 - geometry.body.height,
        "End selects the last row and scrolls it into view");
  tree.key(ui::Key::Home);
  check(selected.get() == 0 && ui::TableGeometry::of(*tree.find("files")).offset == 0,
        "Home selects the first row and scrolls back");
  check(tree.key(ui::Key::Enter) && opened == 2 && defaults == 0,
        "Enter opens the selected row rather than pressing the default button");
  check(tree.semantics("files")->value == "Apple" &&
            tree.semantics("files")->role == ui::Role::Table,
        "a table reports its selected row");

  check(tree.text("c") && selected.get() == 2, "typing a letter selects the next row it begins");
  check(!tree.text("h") && tree.text("i") && selected.get() == 3,
        "letters typed together find a longer name");
  tree.key(ui::Key::Home);
  tree.text("b");
  check(selected.get() == 1, "typing ignores case");

  // The header: a press and release on a column sorts by it, descending if it is numeric, again
  // turns it around, and a press dragged off its header does nothing.
  auto header = [&](size_t column) {
    auto g = ui::TableGeometry::of(*tree.find("files"));
    return std::pair{g.columns[column].x + 10, g.header.y + 10};
  };
  auto [sizeX, headerY] = header(1);
  check(click(tree, sizeX, headerY) && sort.get() == ui::TableSort{"size", true} && sorts == 1,
        "pressing a numeric column's header sorts by it, largest first");
  click(tree, sizeX, headerY);
  check(sort.get() == ui::TableSort{"size", false} && sorts == 2,
        "pressing the sorted column's header turns the order around");
  auto [nameX, nameY] = header(0);
  check(click(tree, nameX, nameY) && sort.get() == ui::TableSort{"name", false} && sorts == 3,
        "pressing another column's header sorts by it, ascending");
  tree.press(nameX, nameY);
  tree.hover(sizeX, headerY);
  tree.release(sizeX, headerY);
  check(sort.get() == ui::TableSort{"name", false} && sorts == 3,
        "a header press released over another header does nothing");
  tree.unhover();
  check(tree.hover(nameX, nameY) && tree.hover(sizeX, headerY) && !tree.hover(sizeX + 2, headerY),
        "moving between headers redraws, and within one does not");

  tree.key(ui::Key::End);
  contents = "/two";
  tree.update(view());
  tree.layout(300, 252, 0);
  check(ui::TableGeometry::of(*tree.find("files")).offset > 0,
        "what is still selected in new contents is in view");
  selected.set(std::nullopt);
  contents = "/three";
  tree.update(view());
  tree.layout(300, 252, 0);
  check(ui::TableGeometry::of(*tree.find("files")).offset == 0, "new contents start at the top");
  selected.set(25);
  tree.update(view());
  tree.layout(300, 252, 0);
  geometry = ui::TableGeometry::of(*tree.find("files"));
  check(geometry.row(25).y >= geometry.body.y &&
            geometry.row(25).y + 18 <= geometry.body.y + geometry.body.height,
        "a selection the application makes is scrolled into view");
  check(tree.wheel(40, rowY(25), -ui::kWheelDetent) &&
            ui::TableGeometry::of(*tree.find("files")).offset < geometry.offset,
        "the wheel scrolls the rows");
  click(tree, 40, geometry.body.y + geometry.body.height - 1);
  check(tree.find("files"), "a press below the rows keeps the table");

  click(tree, 20, 11);
  check(tree.key(ui::Key::Enter) && went == 1 && defaults == 0,
        "a field with an action takes Enter rather than the default button");

  // Dragging the divider at a header's right edge resizes its column, within limits, and leaves
  // the sort alone.
  geometry = ui::TableGeometry::of(*tree.find("files"));
  float divider = geometry.columns[0].x + geometry.columns[0].width;
  float dividerY = geometry.header.y + 10;
  float before = geometry.columns[0].width;
  tree.hover(divider, dividerY);
  check(tree.cursor() == icons::cursors::kResizeEw, "a divider shows the resizing cursor");
  tree.press(divider + 1, dividerY);
  tree.hover(divider - 39, dividerY);
  check(ui::TableGeometry::of(*tree.find("files")).columns[0].width == before - 40 && resized == 0,
        "dragging a divider resizes its column as it goes");
  tree.hover(-500, dividerY);
  check(tree.cursor() == icons::cursors::kResizeEw &&
            ui::TableGeometry::of(*tree.find("files")).columns[0].width ==
                ui::TableGeometry::kNarrowest,
        "a column is no narrower than the narrowest, and the cursor stays while dragging");
  tree.hover(1000, dividerY);
  tree.release(1000, dividerY);
  geometry = ui::TableGeometry::of(*tree.find("files"));
  check(widths.get().at("name") == geometry.columns[0].width && resized == 1 &&
            geometry.columns[0].width + geometry.columns[1].width <=
                300 - 2 - ui::ScrollBar::kWidth &&
            sort.get() == ui::TableSort{"name", false} && sorts == 3,
        "the widths binding keeps the width, which leaves the other columns room");
  widths.set({{"size", 100}});
  tree.update(view());
  tree.layout(300, 252, 0);
  geometry = ui::TableGeometry::of(*tree.find("files"));
  check(geometry.columns[1].width == 100 &&
            geometry.columns[0].width == 300 - 2 - ui::ScrollBar::kWidth - 100,
        "a width the application gives takes the place of the declared one");

  // A secondary press selects the row under it, or none below the rows, and opens the declared
  // menu, whose items run once it has closed.
  names.resize(3);
  contents = "/three";
  tree.update(view());
  tree.layout(300, 252, 0);
  check(tree.context(40, rowY(1)) && selected.get() == 1 && ui::names(tree.overlay(), "files"),
        "a secondary press on a row selects it and opens the table's menu");
  check(tree.key(ui::Key::Down) && tree.key(ui::Key::Enter) && tree.overlay().empty() &&
            removed == 1 && removedRow == 1,
        "a menu item runs once the menu has closed");
  check(tree.context(40, rowY(2) + 40) && !selected.get() && ui::names(tree.overlay(), "files"),
        "a secondary press below the rows selects none");
  tree.key(ui::Key::Down);
  tree.key(ui::Key::Enter);
  check(pasted == 1 && removed == 1, "the menu leaves out what needs a row");
  tree.context(40, rowY(0));
  contents = "/four";
  tree.update(view());
  check(tree.overlay().empty(), "new contents close a menu opened on the rows before");
  check(!tree.context(40, ui::TableGeometry::of(*tree.find("files")).header.y + 5),
        "the header opens no menu");
  selected.set(0);
  tree.update(view());
  tree.layout(300, 252, 0);
  chosen = [&] { tree.update(view()); };
  check(tree.context(40, rowY(1)) && selected.get() == 1 && ui::names(tree.overlay(), "files"),
        "the menu opens though selecting the row rebuilt the tree");
}

// A table as an outline: a press on a triangle and Right and Left ask for the rows beneath a row,
// and the arrows move into and out of them.
void tableOutlines() {
  struct Item {
    std::string name;
    unsigned depth;
    ui::Disclosure disclosure;
  };
  std::vector<Item> items = {{"Folder", 0, ui::Disclosure::Closed},
                             {"file", 0, ui::Disclosure::None}};
  ui::State<std::optional<size_t>> selected(std::nullopt);
  ui::State<ui::TableSort> sort(ui::TableSort{"name", false});
  std::vector<std::pair<size_t, bool>> asked;
  auto view = [&] {
    ui::Table table;
    table.columns = {{"name", "Name"}};
    table.count = items.size();
    table.row = [&](size_t index) {
      const auto &item = items[index];
      return ui::TableRow{ui::Icon::Folder, {item.name}, item.depth,
                          item.disclosure,  false,       item.name};
    };
    table.selected = selected.bind();
    table.sort = sort.bind();
    table.outline = true;
    table.disclose = [&](size_t index, bool open) { asked.emplace_back(index, open); };
    return ui::table("outline", std::move(table));
  };
  ui::Tree tree;
  tree.update(view());
  tree.layout(300, 200, 0);
  auto geometry = ui::TableGeometry::of(*tree.find("outline"));
  auto triangle = geometry.disclosure(0, 0);
  click(tree, triangle.x + triangle.width / 2, triangle.y + triangle.height / 2);
  check(asked == std::vector<std::pair<size_t, bool>>{{0, true}} && !selected.get(),
        "a press on a triangle asks for the rows beneath and leaves the selection alone");
  items = {{"Folder", 0, ui::Disclosure::Open},
           {"inner", 1, ui::Disclosure::Closed},
           {"deep", 2, ui::Disclosure::None},
           {"file", 0, ui::Disclosure::None}};
  tree.update(view());
  tree.layout(300, 200, 0);
  geometry = ui::TableGeometry::of(*tree.find("outline"));
  check(geometry.disclosure(1, 1).x == triangle.x + ui::TableGeometry::kIndent,
        "a row beneath another is indented a step");
  click(tree, 200, geometry.row(0).y + 9);
  check(tree.key(ui::Key::Right) && selected.get() == 1 && asked.size() == 1,
        "Right on an open row moves into the rows beneath");
  check(tree.key(ui::Key::Right) && asked.back() == std::pair<size_t, bool>{1, true},
        "Right on a closed row asks to open it");
  selected.set(2);
  tree.update(view());
  check(tree.key(ui::Key::Left) && selected.get() == 1, "Left moves out to the row above");
  selected.set(0);
  tree.update(view());
  check(tree.key(ui::Key::Left) && asked.back() == std::pair<size_t, bool>{0, false},
        "Left on an open row asks to close it");
  selected.set(3);
  tree.update(view());
  check(!tree.key(ui::Key::Left) && !tree.key(ui::Key::Right) && asked.size() == 3,
        "Left and Right do nothing on a row with nothing beneath it at the top");

  // Rows opened above the selected row push it down without scrolling to it, and a selection the
  // application moves to another row still scrolls.
  items.clear();
  for (int i = 0; i < 30; ++i) {
    items.push_back({"row" + std::to_string(i), 0, ui::Disclosure::Closed});
  }
  tree.update(view());
  tree.layout(300, 200, 0);
  tree.key(ui::Key::End);
  tree.update(view());
  tree.layout(300, 200, 0);
  auto offset = ui::TableGeometry::of(*tree.find("outline")).offset;
  items[0].disclosure = ui::Disclosure::Open;
  items.insert(items.begin() + 1, 10, {"more", 1, ui::Disclosure::None});
  selected.set(*selected.get() + 10);
  tree.update(view());
  tree.layout(300, 200, 0);
  check(ui::TableGeometry::of(*tree.find("outline")).offset == offset && offset > 0,
        "a selected row that rows opened above push down leaves the rows where they are");
  selected.set(5);
  tree.update(view());
  tree.layout(300, 200, 0);
  check(ui::TableGeometry::of(*tree.find("outline")).offset < offset,
        "a selection the application moves to another row is scrolled into view");
}

// A cell whose text is cut off has a tip in place, over where the text starts, naming the row and
// column; one whose text fits has none, and the table's own tooltip stands there instead.
void tableTips() {
  std::vector<std::string> names = {"short", "a name far too long for the column it is shown in"};
  auto view = [&] {
    ui::Table table;
    table.columns = {{"name", "Name", ui::fixed(120)}, {"size", "Size", ui::fill(), true}};
    table.count = names.size();
    table.row = [&](size_t index) {
      return ui::TableRow{
          .icon = ui::Icon::File, .cells = {names[index], "1 KB"}, .identity = names[index]};
    };
    auto made = ui::table("rows", std::move(table));
    made.tooltip = "The rows";
    return made;
  };
  ui::Tree tree;
  tree.measure([](std::string_view text) { return float(text.size()) * 8; });
  tree.update(view());
  tree.layout(300, 200, 0);
  const auto *node = tree.find("rows");
  auto geometry = ui::TableGeometry::of(*node);
  auto fits = tree.tipAt(geometry.columns[0].x + 30, geometry.row(0).y + 9);
  check(fits && !fits->inPlace && fits->target == node->id && fits->text == "The rows",
        "a cell whose text fits leaves the table's own tooltip");
  auto row = geometry.row(1);
  auto cut = tree.tipAt(geometry.columns[0].x + 30, row.y + 9);
  check(cut && cut->inPlace && cut->text == names[1] && cut->anchor.y == row.y &&
            cut->anchor.height == row.height &&
            cut->anchor.x == geometry.columns[0].x + 4 + 16 + 4 &&
            cut->target == node->id + "#" + names[1] + "/name",
        "a cell whose text is cut off shows it whole in place, from where it starts");
  auto other = tree.tipAt(geometry.columns[1].x + 30, row.y + 9);
  check(other && !other->inPlace, "another cell of the row with room for its text has no tip");
}

// Drag and drop on a table: a press on a row that moves far enough asks to drag it, once, keeping
// where the press was on the row's picture; a drag over the rows asks the declaration what a drop
// would do and draws the row it names; the drop gives it the items.
void tableDrags() {
  using namespace desktop::window;
  std::vector<std::string> rows = {"Folder", "file", "other"};
  ui::State<std::optional<size_t>> selected(std::nullopt);
  ui::State<ui::TableSort> sort(ui::TableSort{"name", false});
  std::vector<size_t> dragged;
  struct Landed {
    std::optional<size_t> row;
    uint8_t action;
    std::string data;
  };
  std::vector<Landed> landed;
  auto view = [&] {
    ui::Table table;
    table.columns = {{"name", "Name"}};
    table.count = rows.size();
    table.row = [&](size_t index) { return ui::TableRow{ui::Icon::File, {rows[index]}}; };
    table.selected = selected.bind();
    table.sort = sort.bind();
    table.drag = [&](size_t index) -> std::optional<ui::DragOut> {
      dragged.push_back(index);
      return ui::DragOut{{{"text/plain", rows[index]}}, kDragMove, ui::Icon::File, rows[index]};
    };
    table.dropping = [&](const ui::TableSpot &at, const ui::DragOffer &offer) -> ui::TableDrop {
      return offer.holds("text/plain") ? ui::TableDrop{kDragCopy, at.row} : ui::TableDrop{};
    };
    table.dropped = [&](const ui::TableSpot &at, uint8_t action, std::vector<ClipboardItem> items) {
      landed.push_back({at.row, action, items.empty() ? std::string() : items[0].data});
    };
    return ui::table("rows", std::move(table));
  };
  ui::Tree tree;
  tree.update(view());
  tree.layout(300, 200, 0);
  auto geometry = ui::TableGeometry::of(*tree.find("rows"));
  auto first = geometry.row(0);
  float x = first.x + 30, y = first.y + 9;
  tree.press(x, y);
  check(!tree.captured().empty() && selected.get() == 0,
        "a press on a row that can be dragged selects it and holds the pointer");
  tree.hover(x + 2, y + 1);
  check(!tree.takeDrag(), "moving less than the threshold is still a press");
  tree.hover(x + ui::Tree::kDragThreshold, y);
  auto out = tree.takeDrag();
  check(out && dragged == std::vector<size_t>{0} && out->label == "Folder" && out->hotspotX == 26 &&
            out->hotspotY == 9 && tree.dragging() && (*tree.dragging())[0].data == "Folder",
        "moving far enough asks to drag the row, keeping the press's place on its picture");
  tree.hover(x + 40, y + 20);
  check(!tree.takeDrag() && dragged.size() == 1, "and asks once");
  check(tree.dragEnded() && tree.captured().empty() && !tree.dragging(),
        "the drag's end lets go of the press");
  auto second = geometry.row(1);
  check(click(tree, x, second.y + 9) && !tree.takeDrag() && tree.captured().empty() &&
            selected.get() == 1,
        "a press let go before it moves far is a click");

  // A drop's target is usually not the window being typed at.
  tree.focusWindow(false);
  ui::DragOffer offer{{"text/plain"}, kDragCopy | kDragMove};
  bool changed = false;
  check(tree.dragOver(x, second.y + 9, offer, changed) == kDragCopy && changed &&
            ui::names(tree.dropTarget(), "rows"),
        "a drag over a row the declaration takes would drop there, focused or not");
  check(tree.dragOver(x, second.y + 10, offer, changed) == kDragCopy && !changed,
        "and moving within the row changes nothing drawn");
  check(tree.dragOver(x, geometry.header.y + 5, offer, changed) == kDragNone && changed &&
            tree.dropTarget().empty(),
        "the header takes no drop");
  ui::DragOffer picture{{"image/png"}, kDragCopy};
  check(tree.dragOver(x, second.y + 9, picture, changed) == kDragNone && !changed,
        "nor do rows the declaration refuses");
  tree.dragOver(x, second.y + 9, offer, changed);
  check(tree.dragLeave() && tree.dropTarget().empty(), "leaving takes the target away");
  ui::DragOffer linking{{"text/plain"}, kDragLink};
  check(tree.dragOver(x, second.y + 9, linking, changed) == kDragNone,
        "an answer the drag does not offer is none");
  tree.dragOver(x, second.y + 9, offer, changed);
  check(tree.drop(x, second.y + 9, kDragCopy, {{"text/plain", "dropped"}}) && landed.size() == 1 &&
            landed[0].row == 1 && landed[0].action == kDragCopy && landed[0].data == "dropped" &&
            tree.dropTarget().empty(),
        "the drop gives the declaration where, which action and the items");
  check(!tree.drop(x, second.y + 9, kDragCopy, {}), "and only once");

  // Held near the bottom of rows that go on, a drag scrolls them, and stops at the end.
  rows.assign(40, "row");
  tree.update(view());
  tree.layout(300, 200, 0);
  geometry = ui::TableGeometry::of(*tree.find("rows"));
  float bottom = geometry.body.y + geometry.body.height - 2;
  tree.dragOver(x, bottom, offer, changed);
  check(tree.repeating() && tree.repeat() && ui::TableGeometry::of(*tree.find("rows")).offset > 0,
        "a drag held at the bottom of the rows scrolls them");
  tree.dragOver(x, geometry.body.y + geometry.body.height / 2, offer, changed);
  check(!tree.repeating(), "and one in the middle does not");
  tree.dragLeave();
}

// A list of places to go: headings that nothing selects or opens, rows one press opens once it is
// released on them, a menu that leaves the selection alone, and drops between the rows.
void tablePlaces() {
  using namespace desktop::window;
  std::vector<std::string> rows = {"Near", "home", "work", "Far", "abroad"};
  ui::State<std::optional<size_t>> selected(std::nullopt);
  ui::Lifetime lifetime;
  std::vector<std::optional<size_t>> opened, menus;
  std::vector<size_t> dragged;
  std::vector<ui::TableSpot> landed;
  ui::TableSpot at;
  bool drags = false;
  auto view = [&] {
    ui::Table table;
    table.columns = {{"name", {}}};
    table.count = rows.size();
    table.row = [&](size_t index) {
      return ui::TableRow{.cells = {rows[index]}, .heading = index == 0 || index == 3};
    };
    table.selected = selected.bind();
    table.header = false;
    table.openOnPress = true;
    table.menu = [&](std::optional<size_t> row) {
      menus.push_back(row);
      return std::vector<ui::Element>{ui::menuItem("remove", "Remove", {lifetime.token(), [] {}})};
    };
    table.drag = [&](size_t index) -> std::optional<ui::DragOut> {
      dragged.push_back(index);
      return drags ? std::optional(ui::DragOut{{{"text/plain", rows[index]}}, kDragMove})
                   : std::nullopt;
    };
    table.dropping = [&](const ui::TableSpot &spot, const ui::DragOffer &) {
      at = spot;
      return ui::TableDrop{.action = kDragMove, .gap = spot.gap};
    };
    table.dropped = [&](const ui::TableSpot &at, uint8_t, std::vector<ClipboardItem>) {
      landed.push_back(at);
    };
    return ui::table("rows", std::move(table),
                     {lifetime.token(), [&] { opened.push_back(selected.get()); }});
  };
  ui::Tree tree;
  tree.update(view());
  tree.layout(200, 200, 0);
  auto y = [&](size_t index) { return ui::TableGeometry::of(*tree.find("rows")).row(index).y + 9; };
  using Opened = std::vector<std::optional<size_t>>;

  tree.press(40, y(1));
  check(opened.empty() && !selected.get(), "a press held on a row has opened nothing yet");
  tree.release(40, y(1));
  check(opened == Opened{1} && selected.get() == 1, "its release opens and selects the row");
  tree.press(40, y(2));
  tree.hover(40, y(4));
  tree.release(40, y(4));
  check(opened.size() == 1 && selected.get() == 1, "a release on another row opens neither");
  tree.press(40, y(2));
  tree.hover(40 + ui::Tree::kDragThreshold, y(2));
  tree.release(40 + ui::Tree::kDragThreshold, y(2));
  check(dragged == std::vector<size_t>{2, 2} && opened == (Opened{1, 2}),
        "a row that carries nothing opens though the pointer slipped along it");
  drags = true;
  tree.press(40, y(1));
  tree.hover(40 + ui::Tree::kDragThreshold, y(1));
  check(tree.takeDrag().has_value(), "a row that carries something is dragged");
  tree.dragEnded();
  check(opened.size() == 2 && selected.get() == 2, "and is not opened");
  click(tree, 40, y(0));
  click(tree, 40, y(4) + 20);
  check(opened.size() == 2 && selected.get() == 2,
        "a heading, and the room below the rows, open nothing");

  check(tree.context(40, y(1)) && menus == Opened{1} && selected.get() == 2 &&
            ui::names(tree.overlay(), "rows"),
        "a secondary press opens the row's menu and leaves the selection where it was");
  tree.key(ui::Key::Escape);

  // The keys pass over headings, and open a row only at Enter.
  tree.key(ui::Key::Down);
  check(selected.get() == 4 && opened.size() == 2, "Down passes over a heading");
  tree.key(ui::Key::Up);
  tree.key(ui::Key::Home);
  check(selected.get() == 1, "Home stops at the first row that is not one");
  tree.key(ui::Key::Up);
  check(selected.get() == 1, "and Up goes no further");
  tree.key(ui::Key::Enter);
  check(opened.size() == 3 && opened.back() == 1, "Enter opens the row");
  tree.text("f");
  check(selected.get() == 1 && !tree.set("rows", "Far"),
        "neither typing nor a provider finds a heading");

  // A drop goes in the gap nearest it.
  ui::DragOffer offer{{"text/plain"}, kDragMove};
  bool changed = false;
  check(tree.dragOver(40, y(1) - 5, offer, changed) == kDragMove && changed,
        "a drag near the top of a row would drop above it");
  check(at.between && at.row == 1, "which is said to be between rows");
  tree.dragOver(40, y(1) - 3, offer, changed);
  check(!changed && !at.between, "and further in draws the same until it is nearer another gap");
  tree.dragOver(40, y(1) + 5, offer, changed);
  check(changed, "as it is past the row's middle");
  tree.drop(40, y(1) + 5, kDragMove, {});
  check(landed.size() == 1 && landed[0].row == 1 && landed[0].gap == 2,
        "the drop is given the row and the gap");
  tree.dragOver(40, y(4) + 40, offer, changed);
  tree.drop(40, y(4) + 40, kDragMove, {});
  check(landed.size() == 2 && !landed[1].row && landed[1].gap == rows.size(),
        "one below the rows goes after the last");
}

// Files' sidebar: favorites and then volumes, opened by a press, with folders dropped or added
// among the favorites, which can be moved and removed.
void sidebar() {
  using namespace desktop::window;
  using desktop::files::Sidebar;
  namespace files = ui::files;
  std::vector<std::string> opened;
  std::vector<std::pair<std::vector<std::string>, size_t>> dropped;
  std::vector<std::pair<files::FileList, std::string>> filed;
  std::vector<std::string> trashed;
  int changes = 0, resizes = 0;
  Sidebar places({.opened = [&](const std::string &path) { opened.push_back(path); },
                  .trashed = [&](std::vector<std::string> paths) { trashed = std::move(paths); },
                  .changed = [&] { ++changes; },
                  .filed = [&](files::FileList list,
                               std::string folder) { filed.emplace_back(std::move(list), folder); },
                  .dropped = [&](std::vector<std::string> paths,
                                 size_t at) { dropped.emplace_back(std::move(paths), at); },
                  .folder = [](const std::string &path) { return !path.ends_with(".txt"); },
                  .volumeMenu =
                      [](const Sidebar::Volume &volume) {
                        return volume.share ? std::vector<ui::Element>{ui::menuItem(
                                                  "disconnect", "Disconnect", {})}
                                            : std::vector<ui::Element>{};
                      },
                  .resized = [&] { ++resizes; }});
  using Paths = std::vector<std::string>;
  places.favorites({"/Home", "/", "relative", "/User/", "/home"});
  check(places.favorites() == Paths{"/Home", "/", "/User"} && changes == 0,
        "favorites are absolute folders, each once");
  places.volumes({{"/Volumes/Work"}, {"/Volumes/Media", true}}, {});

  ui::Lifetime owner;
  ui::Tree tree;
  std::string shown = "/Home";
  bool focused = false;
  auto show = [&] {
    auto parts = places.view(shown, focused, 600, owner);
    auto rest = ui::column("rest", {});
    rest.width = ui::fill();
    parts.push_back(std::move(rest));
    check(tree.update(ui::row("body", std::move(parts), {.gap = 0})), "the sidebar declares");
    tree.layout(600, 300, 0);
  };
  show();
  // Favorites, Home, /, User, Volumes, Media, Work, Trash.
  auto names = [&] {
    std::string result;
    const auto &list = *tree.find("places");
    for (const auto &row : list.element.control->rows(tree, list, 0, 100)) {
      result += row.cells[0] + (row.selected ? "*," : ",");
    }
    return result;
  };
  check(names() == "Favorites,Home*,/,User,Volumes,Media,Work,Trash,",
        "favorites come first, then volumes by name, with the folder shown selected");
  auto y = [&](size_t index) {
    return ui::TableGeometry::of(*tree.find("places")).row(index).y + 9;
  };
  click(tree, 40, y(6));
  check(opened == Paths{"/Volumes/Work"}, "a press on a volume opens it");
  shown = "/Volumes/Work";
  show();
  check(names() == "Favorites,Home,/,User,Volumes,Media,Work*,Trash,", "which is then selected");
  click(tree, 40, y(7));
  shown = Sidebar::kTrash;
  show();
  check(opened.back() == Sidebar::kTrash && names().ends_with("Trash*,"),
        "the Trash comes last, and is opened as a place is");
  shown = "/Volumes/Work";
  show();
  focused = true;
  tree.key(ui::Key::Up);
  show();
  check(names().find("Media*") != std::string::npos,
        "the selection stays where the keys move it while the list is focused");
  shown = "/Home/Pictures";
  show();
  check(names().find('*') == std::string::npos, "a folder that is no place selects nothing");
  focused = false;

  // Adding, moving and removing.
  places.add({"/Home/Pictures", "/user"});
  check(places.favorites() == Paths{"/Home", "/", "/Home/Pictures", "/user"} && changes == 1,
        "folders are added after the last, a favorite among them moving there");
  places.favorites({"/Home", "/", "/User", "/Home/Pictures"});
  check(changes == 1 && places.holds("/home/pictures"), "the owner's own changes are not told");
  places.add({"/Home/Pictures"}, 1);
  check(places.favorites() == Paths{"/Home", "/Home/Pictures", "/", "/User"} && changes == 2,
        "one is moved up");
  places.add({"/Home/Pictures"}, 1);
  places.add({"/Home/Pictures"}, 2);
  check(changes == 2, "and left where it is on either side of itself");
  places.add({"/Home"}, 3);
  check(places.favorites() == Paths{"/Home/Pictures", "/", "/Home", "/User"}, "or moved down");
  places.remove({"/Home/Pictures", "/Elsewhere"});
  check(places.favorites() == Paths{"/", "/Home", "/User"}, "a favorite is removed");

  // The context menus.
  show();
  tree.context(40, y(2));
  tree.key(ui::Key::End);
  tree.key(ui::Key::Enter);
  check(places.favorites() == Paths{"/", "/User"}, "a favorite's menu removes it");
  show();
  check(!tree.context(40, y(0)) || tree.overlay().empty(), "a heading has no menu");
  tree.context(40, y(5));
  tree.key(ui::Key::End);
  tree.key(ui::Key::Enter);
  check(places.favorites() == Paths{"/", "/User", "/Volumes/Work"}, "a volume's adds it");

  // Dropping files: into the favorite or volume they are held over, linked to between favorites and
  // where there is no place, and refused where they change nothing.
  // Favorites, /, User, Work, Volumes, Media, Work, Trash.
  show();
  ui::DragOffer offer{{std::string(files::kClipboardFiles)}, kDragCopy | kDragMove | kDragLink};
  bool changed = false;
  auto over = [&](float at) { return tree.dragOver(40, at, offer, changed); };
  check(over(y(2)) == kDragMove && over(y(5)) == kDragMove && over(y(5) - 8) == kDragMove,
        "files are moved into a favorite, or a volume, to its very edge");
  tree.drop(40, y(2), kDragMove, files::dragItems({"/Home/a.txt", "/User", "/User/b.txt"}));
  check(filed.size() == 1 && filed[0].second == "/User" && filed[0].first.cut &&
            filed[0].first.paths == Paths{"/Home/a.txt"},
        "leaving out what is there already, and the folder itself");
  offer.actions = kDragCopy;
  check(over(y(5)) == kDragCopy && over(y(2) - 6) == kDragCopy, "or copied, as with Control");
  tree.drop(40, y(5), kDragCopy, files::dragItems({"/Home/Music"}));
  check(filed.size() == 2 && filed[1].second == "/Volumes/Media" && !filed[1].first.cut &&
            dropped.empty(),
        "a copy going into it too");
  offer.actions = kDragCopy | kDragMove | kDragLink;
  check(over(y(1) - 6) == kDragLink, "between two favorites they are linked to");
  tree.drop(40, y(1) - 6, kDragLink, files::dragItems({"/Home/Music", "/Home/a.txt"}));
  check(dropped.size() == 1 && dropped[0].first == Paths{"/Home/Music", "/Home/a.txt"} &&
            dropped[0].second == 0,
        "files dropped above the first are given to be added there");
  check(over(y(4)) == kDragLink && over(y(7) + 40) == kDragLink, "as below them");
  tree.drop(40, y(7) + 40, kDragLink, files::dragItems({"/Home/Music"}));
  check(dropped.size() == 2 && dropped[1].second == 3 && filed.size() == 2,
        "where they are added after the last favorite");
  // The Trash is after a volume or two, whichever favorites there are.
  auto last = [&] {
    return y(tree.find("places")->element.control->rows(tree, *tree.find("places"), 0, 100).size() -
             1);
  };
  check(tree.dragOver(40, last(), offer, changed) == kDragMove, "files move to the Trash");
  tree.drop(40, last(), kDragMove, files::dragItems({"/Home/a.txt"}));
  check(trashed == Paths{"/Home/a.txt"} && dropped.size() == 2, "and are given to go there");
  auto own = files::dragItems({"/Home/a.txt"});
  offer.own = &own;
  check(over(y(1)) == kDragMove && over(y(1) - 6) == kDragMove && over(y(4)) == kDragNone,
        "a file is no favorite, so a favorite takes it to its edge");
  own = files::dragItems({"/a.txt"});
  check(over(y(1)) == kDragNone, "nor is one moved into the folder it is in");
  own = files::dragItems({"/Music"});
  check(over(y(1)) == kDragLink, "where a folder is added beside it instead");
  own = files::dragItems({"/User"});
  check(tree.dragOver(40, y(2) + 4, offer, changed) == kDragNone &&
            tree.dragOver(40, y(1) - 6, offer, changed) == kDragLink,
        "a folder already there is only moved");
  tree.dragLeave();

  // Dragging a favorite moves it in the list, and carries nothing another control takes.
  tree.press(40, y(2));
  tree.hover(40, y(1));
  auto out = tree.takeDrag();
  check(out && out->label == "User" && out->files.empty() && out->items.size() == 1 &&
            out->items[0].format == Sidebar::kFavorite && out->actions == kDragMove,
        "a favorite dragged carries only itself");
  if (out) {
    ui::DragOffer moving{{std::string(Sidebar::kFavorite)}, kDragMove, &out->items};
    check(tree.dragOver(40, y(2), moving, changed) == kDragNone &&
              tree.dragOver(40, y(1) - 6, moving, changed) == kDragMove,
          "to anywhere but beside itself");
    tree.drop(40, y(1) - 6, kDragMove, out->items);
    tree.dragEnded();
    check(places.favorites() == Paths{"/User", "/", "/Volumes/Work"}, "and goes where dropped");
  }
  show();
  tree.press(40, y(6));
  tree.hover(40, y(5));
  check(!tree.takeDrag(), "a volume is not dragged");
  tree.release(40, y(5));

  // The splitter, and a window too narrow for the width kept.
  auto bar = tree.find("split")->bounds;
  check(bar.x == Sidebar::kWidth, "the splitter is beside the list");
  tree.press(bar.x + 1, 100);
  tree.hover(bar.x + 31, 100);
  tree.release(bar.x + 31, 100);
  check(places.width() == Sidebar::kWidth + 30 && resizes == 1, "a drag of it is kept");
  auto narrow = places.view(shown, false, 300, owner);
  check(narrow[0].width == ui::fixed(300 - ui::kSplitterWidth - Sidebar::kLeastBeside) &&
            places.width() == Sidebar::kWidth + 30,
        "a narrow window shows it narrower and keeps the width");
}

// A name edited where it is shown: a field over it with the name but its extension selected, taken
// by Enter or leaving it, left alone by Escape, and kept with the reason when it is refused, in
// each view.
void editingNames() {
  namespace files = ui::files;
  std::vector<files::Entry> entries{{"folder.d", true, 0, 0, 0, "Folder"},
                                    {"notes.txt", false, 5, 0, 0, "Text"},
                                    {"taken.txt", false, 5, 0, 0, "Text"}};
  files::Browser *self = nullptr;
  std::vector<std::pair<std::string, std::string>> renamed;
  files::Browser browser(
      {.load =
           [&](const std::string &path, uint64_t request) {
             auto listed = path == "/Home" ? entries : std::vector<files::Entry>{};
             self->listed(request, {files::Listing::Status::Listed, std::move(listed)});
           },
       .outline = true,
       .multiple = true,
       .renamed =
           [&](const std::string &path, const std::string &name) {
             if (name == "taken.txt") {
               return std::string("taken.txt already exists.");
             }
             renamed.emplace_back(path, name);
             return std::string();
           }});
  self = &browser;
  ui::Lifetime owner;
  ui::Tree tree;
  tree.measure([](std::string_view text) { return 6.0f * static_cast<float>(text.size()); });
  auto lay = [&] {
    check(tree.update(browser.view("browser", owner)), "a name edited declares");
    tree.layout(600, 300, 0);
  };
  using Names = std::vector<std::pair<std::string, std::string>>;
  browser.go("/Home");
  for (auto view : {files::View::Details, files::View::Icons, files::View::Columns}) {
    browser.viewAs(view);
    lay();
    auto table = std::string(browser.keyboard());
    auto field = table + "/name";
    auto focus = [&] { return ui::names(tree.focus(), field); };
    tree.focusOn(tree.find(table)->id);
    browser.selectPath("/Home/notes.txt");
    browser.edit("/Home/notes.txt");
    lay();
    const auto *shown = tree.find(field);
    auto row = ui::TableGeometry::of(*tree.find(table)).row(1);
    check(shown && focus() && shown->bounds.width > 40 && shown->bounds.x >= row.x &&
              shown->bounds.y > row.y - 4 &&
              shown->bounds.y + shown->bounds.height < row.y + row.height + 4,
          "a field is over the name, with the keyboard");
    tree.key(ui::Key::Down);
    check(focus() && browser.selection()->name == "notes.txt", "whose keys move no selection");
    check(!tree.key(ui::Key::Space), "a space typed in it is left to be typed");
    tree.text("diary");
    tree.key(ui::Key::Enter);
    lay();
    check(renamed == Names{{"/Home/notes.txt", "diary.txt"}} && !browser.editing() &&
              !tree.find(field) && ui::names(tree.focus(), table),
          "typing replaces all but the extension, and Enter gives the name and the keyboard back");

    browser.edit("/Home/folder.d");
    lay();
    tree.text("other");
    tree.key(ui::Key::Escape);
    lay();
    check(renamed.size() == 1 && !browser.editing() && ui::names(tree.focus(), table),
          "Escape leaves the name");
    browser.edit("/Home/folder.d");
    lay();
    tree.text("set");
    browser.refresh();
    lay();
    check(focus(), "listing the folder again leaves what is typed");
    const auto bounds = tree.find(table)->bounds;
    click(tree, bounds.x + 10, bounds.y + bounds.height - 30);
    lay();
    check(renamed.size() == 2 && renamed.back().second == "set" && !browser.editing(),
          "a folder's name is replaced whole, and leaving the field gives it");

    tree.focusOn(tree.find(table)->id);
    browser.edit("/Home/notes.txt");
    lay();
    tree.text("taken");
    tree.key(ui::Key::Enter);
    lay();
    check(renamed.size() == 2 && browser.editing() && focus(),
          "a name refused stays to be changed");
    click(tree, bounds.x + 10, bounds.y + bounds.height - 30);
    lay();
    check(!browser.editing() && browser.status() == "taken.txt already exists.",
          "and once left, the status line says why");
    browser.edit("/Home/notes.txt");
    lay();
    tree.key(ui::Key::Enter);
    check(renamed.size() == 2 && !browser.editing(), "the same name changes nothing");

    // One not listed yet, as a folder just made is not.
    browser.edit("/Home/New Folder");
    lay();
    check(browser.editing() && !tree.find(field), "a name is edited once it is shown");
    entries.push_back({"New Folder", true, 0, 0, 0, "Folder"});
    browser.refresh();
    lay();
    check(tree.find(field) && focus(), "which gives it the keyboard");
    entries.pop_back();
    browser.refresh();
    lay();
    check(!browser.editing() && !tree.find(field), "and no longer once it has gone");
    browser.edit("/Home/notes.txt");
    browser.go("/Elsewhere");
    check(!browser.editing(), "or another folder is shown");
    browser.go("/Home");
    renamed.clear();
  }
}

// Files' Trash: what is in it, sorted, put back or deleted by the rows selected, and measured.
void trashView() {
  using desktop::files::TrashView;
  TrashView::Items restored, erased;
  int left = 0;
  TrashView trash({.putBack = [&](const TrashView::Items &items) { restored = items; },
                   .erase = [&](const TrashView::Items &items) { erased = items; },
                   .back = [&] { ++left; }});
  TrashView::Items items{{"/T/3/0/set", "/Home/set", 300, true, 0},
                         {"/T/2/0/b.txt", "/Home/Notes/b.txt", 200, false, 2048},
                         {"/T/1/0/a.txt", "/Home/a.txt", 100, false, 1024}};
  ui::Lifetime owner;
  ui::Tree tree;
  auto show = [&] {
    std::vector<ui::Element> parts{trash.toolbar("toolbar", owner), trash.table(owner)};
    check(tree.update(ui::column("browser", std::move(parts))), "the Trash declares");
    tree.layout(700, 300, 0);
  };
  auto names = [&] {
    std::string result;
    const auto &list = *tree.find(TrashView::kTable);
    for (const auto &row : list.element.control->rows(tree, list, 0, 100)) {
      result += row.cells[0] + (row.selected ? "*," : ",");
    }
    return result;
  };
  show();
  check(!tree.find("toolbar/empty")->element.enabled && trash.status() == "0 items",
        "an empty Trash cannot be emptied");
  trash.hold(items);
  show();
  check(names() == "set,b.txt,a.txt," && trash.status() == "3 items",
        "the last deleted comes first, and folders are not counted until measured");
  check(trash.unmeasured().size() == 1 && trash.unmeasured()[0].held == "/T/3/0/set",
        "folders are to be measured");
  trash.measured({{"/T/3/0/set", 1024}});
  check(trash.unmeasured().empty() &&
            trash.status() == "3 items, " + ui::files::formatSize(4096, {}),
        "and then counted");

  auto y = [&](size_t index) {
    return ui::TableGeometry::of(*tree.find(TrashView::kTable)).row(index).y + 9;
  };
  click(tree, 40, y(1));
  show();
  check(trash.selected().size() == 1 && tree.find("toolbar/put-back")->element.enabled,
        "a row is selected");
  tree.find("toolbar/put-back")->element.action.invoke();
  check(restored.size() == 1 && restored[0].from == "/Home/Notes/b.txt", "and put back");
  items.push_back({"/T/4/0/new.txt", "/Home/new.txt", 400, false, 10});
  trash.hold(items);
  show();
  check(names() == "new.txt,set,b.txt*,a.txt," && trash.unmeasured().empty(),
        "what else is deleted leaves the selection and what was measured");
  tree.find("toolbar/erase")->element.action.invoke();
  check(erased.size() == 1 && erased[0].held == "/T/2/0/b.txt", "the selection is deleted alone");
  tree.find("toolbar/empty")->element.action.invoke();
  check(erased.size() == 4, "and emptying deletes everything");

  const auto &list = *tree.find(TrashView::kTable);
  click(tree, ui::TableGeometry::of(list).columns[0].x + 20, list.bounds.y + 9);
  show();
  check(names() == "a.txt,b.txt*,new.txt,set,", "a header sorts it, keeping the selection");

  // The next row is selected once what was has gone, or else the one before.
  auto drop = [&](std::string_view from) {
    std::erase_if(items, [&](const auto &item) { return item.from == from; });
    trash.hold(items);
    show();
  };
  drop("/Home/Notes/b.txt");
  check(names() == "a.txt,new.txt*,set,", "an item gone leaves the next one selected");
  drop("/Home/a.txt");
  check(names() == "new.txt*,set,", "one not selected leaves the selection");
  click(tree, 40, y(1));
  drop("/Home/set");
  check(names() == "new.txt*,", "the last leaves the one before it");
  drop("/Home/new.txt");
  check(names().empty(), "and an empty Trash nothing");
  tree.find("toolbar/back")->element.action.invoke();
  check(left == 1, "Back leaves it");
}

// A table that selects more than one row: Control with a press adds a row or takes it away,
// Shift with a press or an arrow selects from the anchor, Super+A selects every row, and a press on
// a row among several selected keeps them until its release, so they can be dragged together.
void tableSelections() {
  using namespace desktop::window;
  std::vector<std::string> rows = {"a", "b", "c", "d", "e", "f"};
  ui::State<std::optional<size_t>> selected(std::nullopt);
  ui::State<std::set<size_t>> selection({});
  ui::State<ui::TableSort> sort(ui::TableSort{"name", false});
  ui::Lifetime lifetime;
  int changes = 0;
  std::vector<std::set<size_t>> dragged;
  auto view = [&] {
    ui::Table table;
    table.columns = {{"name", "Name"}};
    table.count = rows.size();
    table.row = [&](size_t index) { return ui::TableRow{ui::Icon::File, {rows[index]}}; };
    table.selected = selected.bind();
    table.selection = selection.bind();
    table.sort = sort.bind();
    table.selectionChanged = {lifetime.token(), [&] { ++changes; }};
    table.drag = [&](size_t) -> std::optional<ui::DragOut> {
      dragged.push_back(selection.get());
      return ui::DragOut{{{"text/plain", "rows"}}, kDragMove, ui::Icon::File, "rows"};
    };
    table.menu = [&](std::optional<size_t>) {
      return std::vector<ui::Element>{ui::menuItem("remove", "Remove", {lifetime.token(), [] {}})};
    };
    return ui::table("rows", std::move(table));
  };
  ui::Tree tree;
  tree.update(view());
  tree.layout(300, 200, 0);
  auto y = [&](size_t index) { return ui::TableGeometry::of(*tree.find("rows")).row(index).y + 9; };
  float x = 14; // on a row's picture
  auto toggle = [&](size_t index) {
    tree.press(x, y(index), false, 1, true);
    tree.release(x, y(index));
  };
  using Rows = std::set<size_t>;

  click(tree, x, y(1));
  check(selected.get() == 1 && selection.get() == Rows{1} && changes == 1,
        "a press selects one row");
  toggle(3);
  check(selected.get() == 3 && selection.get() == (Rows{1, 3}) && changes == 2,
        "Control with a press adds a row");
  tree.press(x, y(4), true);
  tree.release(x, y(4));
  check(selected.get() == 4 && selection.get() == (Rows{3, 4}),
        "Shift with a press selects from the last row pressed without it");
  tree.press(x, y(1), true, 1, true);
  tree.release(x, y(1));
  check(selection.get() == (Rows{1, 2, 3, 4}), "and with Control too, adds those rows");
  toggle(2);
  check(selected.get() == 3 && selection.get() == (Rows{1, 3, 4}),
        "Control with a press takes a row out, and the keyboard moves to the next selected");

  tree.press(x, y(3));
  check(selection.get() == (Rows{1, 3, 4}) && selected.get() == 3,
        "a press on a row among several selected keeps them while it is held");
  tree.hover(x + ui::Tree::kDragThreshold, y(3));
  auto out = tree.takeDrag();
  check(out && dragged.size() == 1 && dragged[0] == (Rows{1, 3, 4}),
        "so dragging it drags them all");
  tree.dragEnded();
  check(selection.get() == (Rows{1, 3, 4}), "and the drag's end leaves them selected");
  click(tree, x, y(3));
  check(selection.get() == Rows{3} && selected.get() == 3,
        "a press released without dragging selects that row alone");

  tree.key(ui::Key::Down, true);
  tree.key(ui::Key::Down, true);
  check(selected.get() == 5 && selection.get() == (Rows{3, 4, 5}), "Shift with Down extends");
  tree.key(ui::Key::Up, true);
  tree.key(ui::Key::Up, true);
  tree.key(ui::Key::Up, true);
  check(selected.get() == 2 && selection.get() == (Rows{2, 3}),
        "and with Up goes back past the anchor");
  tree.key(ui::Key::Down);
  check(selected.get() == 3 && selection.get() == Rows{3}, "an arrow alone selects one row");
  check(tree.selectAll() && selection.get().size() == rows.size() && selected.get() == 3,
        "Super+A selects every row, leaving the keyboard where it was");
  check(tree.context(x, y(0)) && selection.get().size() == rows.size() && selected.get() == 0,
        "a secondary press on a row among those selected keeps them");
  tree.closeOverlay();
  tree.context(x, y(5) + 40);
  check(selection.get().empty() && !selected.get(), "and one below the rows selects none");
  tree.closeOverlay();

  toggle(2);
  toggle(2);
  check(selection.get().empty() && !selected.get(),
        "taking the last row out leaves nothing selected");
  selected.set(4);
  selection.set({4});
  tree.update(view());
  tree.press(x, y(1), true);
  tree.release(x, y(1));
  check(selection.get() == (Rows{1, 2, 3, 4}),
        "a selection the application makes is where Shift selects from");

  // A drag from beside a name or below the rows draws a box, which selects the rows it touches and
  // tells the owner once it is let go.
  const float past = 200;
  dragged.clear();
  click(tree, x, y(5));
  changes = 0;
  tree.press(past, y(1));
  check(selection.get() == Rows{1} && changes == 1, "a press beside a name selects its row");
  tree.hover(past + 20, y(3));
  check(selection.get() == (Rows{1, 2, 3}) && selected.get() == 3 && changes == 1 &&
            !tree.takeDrag(),
        "a drag from there selects the rows it touches, dragging none");
  tree.hover(past + 20, y(2));
  check(selection.get() == (Rows{1, 2}), "and gives back those it leaves");
  tree.release(past + 20, y(2));
  check(selection.get() == (Rows{1, 2}) && changes == 2 && dragged.empty(),
        "letting go keeps them and tells the owner");
  tree.press(past, y(5) + 40, false, 1, true);
  tree.hover(past, y(4));
  tree.release(past, y(4));
  check(selection.get() == (Rows{1, 2, 4, 5}) && changes == 3,
        "with Control, a box from below the rows adds to those selected");
  click(tree, past, y(5) + 40);
  check(selection.get().empty() && !selected.get(), "a press there alone selects nothing");
  click(tree, past, y(2));
  check(selection.get() == Rows{2}, "as a press beside a name alone selects its row");

  // Without a selection binding, the modifiers select one row as a press does.
  ui::State<std::optional<size_t>> single(std::nullopt);
  auto one = [&] {
    ui::Table table;
    table.columns = {{"name", "Name"}};
    table.count = rows.size();
    table.row = [&](size_t index) { return ui::TableRow{ui::Icon::File, {rows[index]}}; };
    table.selected = single.bind();
    table.sort = sort.bind();
    return ui::table("rows", std::move(table));
  };
  ui::Tree singleTree;
  singleTree.update(one());
  singleTree.layout(300, 200, 0);
  click(singleTree, x, y(1));
  singleTree.press(x, y(3), true, 1, true);
  singleTree.release(x, y(3));
  check(single.get() == 3 && !singleTree.selectAll(),
        "a table without a selection binding selects one row");
}

// A table drawn whole matches one drawn only where Damage says it changed, through hovering a
// header, selecting a row and scrolling; and its pictures, header and selection draw.
void tablePainting(const char *output) {
  constexpr uint32_t scale = 150, width = 320, height = 200;
  auto pw = static_cast<int>(window::pixelsFor(width, scale));
  auto ph = static_cast<int>(window::pixelsFor(height, scale));
  auto faces = ui::Faces::open(kFamily, 12, scale);
  check(bool(faces), "table test font loaded");
  if (!faces) {
    return;
  }
  ui::State<std::optional<size_t>> selected(std::nullopt);
  ui::State<ui::TableSort> sort(ui::TableSort{"name", false});
  auto view = [&] {
    ui::Table table;
    table.columns = {{"name", "Name"},
                     {"size", "Size", ui::fixed(70), true},
                     {"modified", "Modified", ui::fixed(110)}};
    table.count = 40;
    table.row = [](size_t index) {
      return ui::TableRow{
          index < 3 ? ui::Icon::Folder : ui::Icon::File,
          {"Item " + std::to_string(index), index < 3 ? "" : "12 KB", "2026-10-14 09:30"}};
    };
    table.selected = selected.bind();
    table.sort = sort.bind();
    return ui::table("files", std::move(table));
  };
  ui::Tree tree;
  tree.update(view());
  tree.measure([&](std::string_view value) { return faces->measure(value); });
  tree.layout(width, height, 0);

  std::vector<uint32_t> pixels(size_t(pw) * ph, 0), expected(size_t(pw) * ph);
  ui::Damage damage;
  bool same = true;
  auto present = [&] {
    auto changed = damage.changed(tree, *faces, controlPictures(), ui::Colors{}, pw, ph);
    {
      auto target =
          drawing::wrapRaster({pixels.data(), uint32_t(pw), uint32_t(ph), uint32_t(pw) * 4});
      target->getCanvas()->clipRegion(damage.stale(changed, 1));
      ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), ui::Colors{});
    }
    {
      auto target =
          drawing::wrapRaster({expected.data(), uint32_t(pw), uint32_t(ph), uint32_t(pw) * 4});
      ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), ui::Colors{});
    }
    same = same && pixels == expected;
    damage.presented(changed);
  };
  present();
  auto geometry = ui::TableGeometry::of(*tree.find("files"));
  tree.hover(geometry.columns[1].x + 10, geometry.header.y + 10);
  present();
  tree.press(40, geometry.row(1).y + 9);
  tree.release(40, geometry.row(1).y + 9);
  present();
  tree.wheel(40, 100, ui::kWheelDetent);
  present();
  tree.key(ui::Key::Up);
  present();
  check(same, "drawing only a table's damage matches drawing it whole");

  // The selected row is tinted across its cells, and its name sits on the selection color.
  geometry = ui::TableGeometry::of(*tree.find("files"));
  auto pixel = [&](float x, float y) {
    return expected[size_t(window::pixelsFor(uint32_t(y), scale)) * pw +
                    window::pixelsFor(uint32_t(x), scale)] &
           0xffffff;
  };
  auto row = geometry.row(*selected.get());
  check(pixel(geometry.columns[1].x + 4, row.y + 2) == ui::Colors{}.selectionRow &&
            pixel(geometry.columns[0].x + 25, row.y + 2) == ui::Colors{}.selection,
        "a focused table draws its selected row on the selection colors");
  check(pixel(geometry.header.x + 2, geometry.header.y + 2) == ui::Colors{}.face,
        "the header is drawn on the face");
  if (output) {
    auto path = std::string(output) + ".table.ppm";
    if (auto *file = std::fopen(path.c_str(), "wb")) {
      std::fprintf(file, "P6\n%d %d\n255\n", pw, ph);
      for (auto value : expected) {
        unsigned char rgb[] = {static_cast<unsigned char>(value >> 16),
                               static_cast<unsigned char>(value >> 8),
                               static_cast<unsigned char>(value)};
        std::fwrite(rgb, 1, 3, file);
      }
      std::fclose(file);
    }
  }
}

// Rows shown as tiles, how the keys move among them, and a tile's name cut short.
// Rows left by a delete start where they were drawn and close the gap, in a table that asks for it
// and a frame that says when it is.
void closingRows() {
  constexpr uint32_t kWide = 340, kHigh = 140;
  constexpr uint64_t kStart = 1'000'000, kLong = 1'000'000;
  ui::Colors colors;
  auto faces = ui::Faces::open(kFamily, 12, 120);
  check(faces != nullptr, "closing rows' faces opened");
  if (!faces) {
    return;
  }
  for (bool tiled : {false, true}) {
    ui::State<std::optional<size_t>> selected(std::nullopt);
    std::vector<std::string> names{"a", "b", "c", "d", "e", "f", "g", "h", "i", "j"};
    uint64_t deleted = 0;
    ui::Tree tree;
    auto view = [&] {
      ui::Table table;
      table.columns = {{"name", "Name"}};
      table.count = names.size();
      table.row = [&names](size_t index) {
        return ui::TableRow{
            .icon = ui::Icon::File, .cells = {names[index]}, .identity = names[index]};
      };
      table.selected = selected.bind();
      table.header = false;
      table.tiles = tiled;
      table.deleted = deleted;
      return ui::table("files", std::move(table));
    };
    auto drawn = [&](uint64_t now) {
      tree.frame(now, kWide, kHigh, 0);
      std::vector<uint32_t> pixels(size_t(kWide) * kHigh);
      auto surface = drawing::wrapRaster({pixels.data(), kWide, kHigh, kWide * 4});
      check(surface && ui::paint(*surface->getCanvas(), tree, *faces, controlPictures(), colors),
            "closing rows painted");
      return pixels;
    };
    auto row = [&](size_t index) { return ui::TableGeometry::of(*tree.find("files")).row(index); };
    // What one frame shows in one place is what another shows in another.
    auto same = [&](const std::vector<uint32_t> &a, ui::Rect at, const std::vector<uint32_t> &b,
                    ui::Rect there) {
      for (uint32_t y = 2; y + 2 < static_cast<uint32_t>(at.height); ++y) {
        for (uint32_t x = 2; x + 2 < static_cast<uint32_t>(at.width); ++x) {
          auto pixel = [&](const std::vector<uint32_t> &from, ui::Rect r) {
            return from[(static_cast<size_t>(r.y) + y) * kWide + static_cast<size_t>(r.x) + x];
          };
          if (static_cast<uint32_t>(at.y) + y < kHigh - 1 &&
              static_cast<uint32_t>(there.y) + y < kHigh - 1 && pixel(a, at) != pixel(b, there)) {
            return false;
          }
        }
      }
      return true;
    };
    tree.update(view());
    auto before = drawn(kStart);
    check(!tree.animating(), "rows at rest ask for no frames");

    auto remove = [&](std::string_view name) {
      std::erase(names, name);
      ++deleted;
      tree.update(view());
      // As input before the frame may lay it out, which starts nothing.
      tree.layout(kWide, kHigh, 0);
    };
    auto was = row(2);
    remove("b");
    auto first = drawn(kStart + kLong);
    check(tree.animating() && same(first, was, before, was) && !same(first, row(1), before, was),
          "after a delete the next row is drawn where it was");
    check(same(first, row(0), before, row(0)), "those before it stay");
    check(ui::TableGeometry::of(*tree.find("files")).rowAt(row(1).x + 50, row(1).y + 9) == 1,
          "a press finds it where it is going");
    auto middle = drawn(kStart + kLong + 40'000);
    check(tree.animating() && !same(middle, was, before, was) && !same(middle, row(1), before, was),
          "it moves on");

    // Another goes meanwhile: the rest go on from where they are.
    remove("a");
    auto again = drawn(kStart + kLong + 40'000);
    bool still = true;
    for (uint32_t y = 0; y < kHigh; ++y) {
      // The scroll bar beside them is where it will be at once.
      for (uint32_t x = 0; x < kWide - ui::ScrollBar::kWidth - 1; ++x) {
        auto at = size_t(y) * kWide + x;
        still = still && (row(0).contains(static_cast<float>(x), static_cast<float>(y)) ||
                          again[at] == middle[at]);
      }
    }
    check(still, "another delete meanwhile moves nothing at once");
    auto last = drawn(kStart + 2 * kLong);
    check(!tree.animating() && same(last, row(0), before, was), "and they come to rest");
    tree.update(view());
    check(drawn(kStart + 3 * kLong) == last && !tree.animating(), "where they stay");

    // Fewer rows for another reason, more of them, and a frame that moves nothing.
    names.erase(names.begin());
    tree.update(view());
    (void)drawn(kStart + 4 * kLong);
    check(!tree.animating(), "rows hidden by a filter leave the rest in place at once");
    names.push_back("k");
    ++deleted;
    tree.update(view());
    (void)drawn(kStart + 5 * kLong);
    check(!tree.animating(), "and so do rows that are added");
    remove("e");
    (void)drawn(0);
    check(!tree.animating(), "nothing moves where nothing is to");
  }
}

// The file browser's rows close over an entry deleted from the folder shown, and not over ones it
// hides for another reason, in each of its views.
void browserDeletes() {
  namespace files = ui::files;
  using Listed = files::Listing::Status;
  for (auto layout : {files::View::Details, files::View::Icons, files::View::Columns}) {
    uint64_t asked = 0;
    // The columns beside it list other folders.
    files::Browser browser({.load = [&](std::string path, uint64_t request) {
      asked = path == "/Notes" ? request : asked;
    }});
    browser.viewAs(layout);
    std::vector<files::Entry> entries;
    for (const char *name : {"a.txt", "b.png", "c.txt", "d.png", "e.txt"}) {
      entries.push_back({name, false, 1, 1});
    }
    browser.go("/Notes");
    browser.listed(asked, {Listed::Listed, entries});
    ui::Lifetime owner;
    ui::Tree tree;
    tree.measure([](std::string_view text) { return static_cast<float>(text.size() * 7); });
    auto moves = [&](uint64_t now) {
      check(tree.update(browser.view("files", owner)), "a browser of files declares");
      tree.frame(now, 700, 400);
      return tree.animating();
    };
    check(!moves(1'000'000), "a folder's rows are where they are at once");
    entries.erase(entries.begin() + 1);
    browser.reload();
    browser.listed(asked, {Listed::Listed, entries});
    check(moves(2'000'000) && moves(2'050'000) && !moves(3'000'000),
          "after a delete they close the gap");
    browser.filter({"Text", {"txt"}});
    check(browser.shown().size() == 3 && !moves(4'000'000), "but not as a filter hides some");
  }
}

void tiles() {
  constexpr float kTall = ui::TableGeometry::kTileAround + 32;
  ui::State<std::optional<size_t>> selected(std::nullopt);
  ui::State<std::set<size_t>> selection(std::set<size_t>{});
  size_t count = 8;
  bool tiled = true;
  float picture = 32;
  auto view = [&] {
    ui::Table table;
    table.columns = {{"name", "Name"}, {"size", "Size", ui::fixed(60)}};
    table.count = count;
    table.row = [](size_t index) {
      return ui::TableRow{ui::Icon::Folder,
                          {index == 1 ? "a very long name that never could fit on two lines"
                                      : "Item " + std::to_string(index),
                           "x"}};
    };
    table.selected = selected.bind();
    table.selection = selection.bind();
    table.tiles = tiled;
    table.tilePicture = picture;
    return ui::table("files", std::move(table));
  };
  ui::Tree tree;
  tree.measure([](std::string_view text) { return 6.0f * static_cast<float>(text.size()); });
  tree.update(view());
  // Three across, beside the room kept for the bar: rows of three, three and two.
  tree.layout(2 + 3 * 100 + ui::ScrollBar::kWidth, 2 + 2 * kTall, 0);
  auto geometry = ui::TableGeometry::of(*tree.find("files"));
  check(geometry.across == 3 && geometry.tileWidth == 100 && geometry.header.height == 0 &&
            geometry.content() == 3 * kTall && geometry.bar.shown,
        "tiles fill the width and then go downward, with no header");
  auto fourth = geometry.row(3), fifth = geometry.row(4);
  check(fourth.x == geometry.body.x && fourth.y == kTall + geometry.body.y &&
            fifth.x == fourth.x + 100 && fifth.y == fourth.y,
        "a tile is below the one as many before it as there are across");
  check(geometry.rowAt(fifth.x + 50, fifth.y + 40) == 4 && !geometry.rowAt(fifth.x, fifth.y + 40),
        "with background between them");

  click(tree, geometry.row(1).x + 50, geometry.row(1).y + 30);
  check(selected.get() == 1, "a press on a tile selects it");
  tree.key(ui::Key::Down);
  check(selected.get() == 4, "Down goes to the tile below");
  tree.key(ui::Key::Right);
  check(selected.get() == 5, "Right goes to the next");
  tree.key(ui::Key::Down);
  check(selected.get() == 7, "and Down to the last above a row that is not full");
  tree.key(ui::Key::Down);
  check(selected.get() == 7, "and no further");
  geometry = ui::TableGeometry::of(*tree.find("files"));
  check(geometry.offset == kTall, "the tile gone to is scrolled into view");
  tree.key(ui::Key::Up);
  tree.key(ui::Key::Left);
  tree.key(ui::Key::Left);
  check(selected.get() == 2, "Left goes back past the start of a row");
  tree.key(ui::Key::Up);
  check(selected.get() == 2, "Up stays in the first row");
  tree.key({ui::Key::Right, true});
  check(selection.get() == std::set<size_t>{2, 3}, "Shift selects from tile to tile");
  tree.key(ui::Key::Home);
  check(selected.get() == 0, "Home goes to the first");

  geometry = ui::TableGeometry::of(*tree.find("files"));
  auto tip = [&](size_t index) {
    auto at = geometry.row(index);
    return tree.tipAt(at.x + 50, at.y + 30);
  };
  check(tip(1) && !tip(1)->inPlace && tip(1)->text.starts_with("a very long") && !tip(2),
        "a tile whose name is cut short shows it in a tooltip");

  // Larger, there are fewer across, and the first in view stays at the top.
  count = 100;
  tree.update(view());
  tree.layout(2 + 3 * 100 + ui::ScrollBar::kWidth, 2 + 2 * kTall, 0);
  selected.set(30);
  tree.update(view());
  selected.set(0);
  tree.update(view());
  tree.wheel(150, 40, 20 * kTall);
  geometry = ui::TableGeometry::of(*tree.find("files"));
  check(geometry.shown().first == 60 && geometry.shown().second == 66,
        "the tiles in view are known");
  picture = 128;
  tree.update(view());
  geometry = ui::TableGeometry::of(*tree.find("files"));
  check(geometry.across == 1 && geometry.rowHeight == kTall + 96 && geometry.shown().first == 60 &&
            geometry.offset == 60 * geometry.rowHeight,
        "larger tiles keep the first in view at the top");
  selected.set(61);
  tree.update(view());
  picture = 32;
  tree.update(view());
  geometry = ui::TableGeometry::of(*tree.find("files"));
  check(geometry.across == 3 && geometry.shown().first == 60, "as smaller ones do");

  // As rows again, it scrolls to the one selected.
  selected.set(60);
  tiled = false;
  tree.update(view());
  geometry = ui::TableGeometry::of(*tree.find("files"));
  auto row = geometry.row(60);
  check(geometry.header.height > 0 && geometry.across == 1 && row.y >= geometry.body.y &&
            row.y + row.height <= geometry.body.y + geometry.body.height,
        "tiles shown as rows keep the selected one in view");
}

// Columns side by side: where the keyboard goes, what scrolls into view, and their bar.
void columnsControl() {
  ui::Lifetime lifetime;
  std::vector<std::unique_ptr<ui::State<std::optional<size_t>>>> selected;
  size_t count = 3, current = 1, shown = 0;
  uint64_t asked = 0;
  std::string went;
  auto view = [&] {
    std::vector<ui::Element> parts;
    while (selected.size() < count) {
      selected.push_back(
          std::make_unique<ui::State<std::optional<size_t>>>(std::optional<size_t>()));
    }
    for (size_t index = 0; index < count; ++index) {
      ui::Table table;
      table.columns = {{"name", "Name"}};
      table.header = false;
      table.count = 3;
      table.row = [](size_t row) { return ui::TableRow{.cells = {std::to_string(row)}}; };
      table.selected = selected[index]->bind();
      table.tabStop = std::to_string(current);
      table.pressed = {lifetime.token(), [&, index] { went += "p" + std::to_string(index); }};
      parts.push_back(ui::table(std::to_string(index), std::move(table),
                                {lifetime.token(), [&] { went += "o"; }}));
      parts.back().width = 100;
    }
    auto columns = ui::columns("files", std::move(parts),
                               {.current = std::to_string(current),
                                .shown = std::to_string(shown),
                                .asked = asked,
                                .left = {lifetime.token(), [&] { went += "<"; }},
                                .right = {lifetime.token(), [&] { went += ">"; }}});
    columns.height = ui::fill();
    return ui::column(
        "root", {ui::button("first", "First", {lifetime.token(), [] {}}), std::move(columns)});
  };
  ui::Tree tree;
  check(tree.update(view()), "columns declare");
  tree.layout(250, 200, 0);
  auto left = [&](const char *key) { return tree.find(key)->bounds.x; };
  check(left("files/0") == 0 && left("files/1") == 100 && left("files/2") == 200,
        "columns are side by side at their widths");
  check(tree.find("files/0")->bounds.height < tree.find("files")->bounds.height,
        "above a bar where they do not fit");

  tree.key(ui::Key::Tab);
  tree.key(ui::Key::Tab);
  check(ui::names(tree.focus(), "files/1"), "Tab goes to the current column alone");
  tree.key(ui::Key::Tab);
  check(ui::names(tree.focus(), "first"), "and past the others");
  tree.key({ui::Key::Tab, true});
  tree.key(ui::Key::Left);
  tree.key(ui::Key::Right);
  check(went == "<>", "Left and Right ask to go to the column before and after");

  current = 2;
  tree.update(view());
  check(ui::names(tree.focus(), "files/2") && left("files/2") == 200,
        "the keyboard follows the current column, which does not scroll unless it is asked to");
  shown = 2;
  ++asked;
  tree.update(view());
  check(left("files/2") == 150, "asked to be shown, a column scrolls the least that shows it");
  count = 2;
  current = 1;
  tree.update(view());
  check(ui::names(tree.focus(), "files/1") && left("files/1") == 50,
        "a column that goes gives the keyboard to the current one, and leaves the rest in place");
  tree.act("first", ui::Act::Focus);
  current = 0;
  tree.update(view());
  check(ui::names(tree.focus(), "first"), "the keyboard elsewhere stays there");

  // Presses are heard before they select, and a double click whose first press was elsewhere does
  // nothing.
  went.clear();
  auto row = ui::TableGeometry::of(*tree.find("files/1")).row(1);
  click(tree, row.x + 20, row.y + 5);
  check(went == "p1" && selected[1]->get() == 1, "a press on a column is heard");
  tree.press(row.x + 20, row.y + 5, false, 2);
  tree.release(row.x + 20, row.y + 5);
  check(went == "p1p1o", "and a second opens the row");
  row = ui::TableGeometry::of(*tree.find("files/0")).row(1);
  tree.press(row.x + 80, row.y + 5, false, 2);
  tree.release(row.x + 80, row.y + 5);
  check(went == "p1p1o" && !selected[0]->get(), "but not one whose first was on another column");
}

// A path shown as its parts until it is edited.
void pathFields() {
  ui::Lifetime lifetime;
  ui::State<std::string> path(std::string("/Home/Music/Albums"));
  std::vector<std::string> names{"/", "Home", "Music", "Albums"};
  std::string went;
  uint64_t edition = 0;
  int entered = 0, finished = 0;
  auto view = [&] {
    ui::Crumbs crumbs{.after = "ok", .edition = edition};
    for (const auto &name : names) {
      crumbs.parts.push_back({name, {lifetime.token(), [&, name] { went = name; }}});
    }
    auto address = ui::pathField("address", "Address", path.bind(), std::move(crumbs),
                                 {lifetime.token(), [&] { ++finished; }});
    address.action = {lifetime.token(), [&] { ++entered; }};
    return ui::column("root",
                      {std::move(address), ui::button("ok", "OK", {lifetime.token(), [] {}})});
  };
  // Ten units a character, so the parts are 20, 50, 60 and 70 wide with 10 between each.
  ui::Tree tree;
  tree.measure([](std::string_view text) { return 10.0f * static_cast<float>(text.size()); });
  check(tree.update(view()), "a path field declares");
  tree.layout(400, 100, 0);
  tree.act("ok", ui::Act::Focus);
  auto cursor = [&](float x) {
    tree.hover(x, 11);
    return tree.cursor();
  };
  check(cursor(50) == icons::cursors::kArrow && cursor(300) == icons::cursors::kText,
        "a path's parts are pressed, and the rest of its field edited");
  click(tree, 50, 11);
  check(went == "Home" && ui::names(tree.focus(), "ok"),
        "a press on a part runs its action and edits nothing");
  went.clear();
  tree.press(50, 11);
  tree.release(300, 11);
  check(went.empty(), "unless it is let go of elsewhere");

  click(tree, 300, 11);
  const auto *field = tree.find("address");
  check(ui::names(tree.focus(), "address") && ui::TextField::anchor(*field) == 0 &&
            ui::TextField::caret(*field) == path.get().size(),
        "a press beside the parts edits the path, all of it selected");
  tree.text("/Volumes");
  check(path.get() == "/Volumes" && tree.key(ui::Key::Enter) && entered == 1 &&
            ui::names(tree.focus(), "address"),
        "Enter goes to the path typed, which can be corrected until it is shown");
  ++edition;
  tree.update(view());
  check(ui::names(tree.focus(), "ok"), "and being shown ends the edit");
  tree.act("address", ui::Act::Focus);
  finished = 0;
  check(tree.key(ui::Key::Escape) && ui::names(tree.focus(), "ok") && finished == 1,
        "as Escape does, telling the owner to put the path back");

  // With no room for them all, the first give way to a button whose menu lists them.
  tree.layout(200, 100, 0);
  click(tree, 10, 11);
  check(tree.overlay() == tree.find("address")->id && ui::names(tree.focus(), "ok") && went.empty(),
        "parts that do not fit are in a menu");
  tree.key(ui::Key::Down);
  tree.key(ui::Key::Down);
  tree.key(ui::Key::Enter);
  check(tree.overlay().empty() && went == "Home", "from which they are chosen");
  click(tree, 10, 11);
  names.pop_back();
  tree.update(view());
  check(tree.overlay().empty(), "which closes when the path changes");
}

// A browser's icons and columns, over folders kept here: what each view shows, how the columns
// follow the selection and the keyboard, and the address bar's parts.
void browserViews() {
  namespace files = ui::files;
  std::map<std::string, std::vector<files::Entry>> volume = {
      {"/", {{"Home", true}, {"Volumes", true}, {"readme", false, 1, 1}}},
      {"/Home", {{"Music", true}, {"Pictures", true}, {"a.txt", false, 3, 3}, {"b.txt", false}}},
      {"/Home/Music", {{"Albums", true}, {"song.mp3", false, 9, 9}}},
      {"/Home/Music/Albums", {{"one", true}}},
      {"/Home/Pictures", {}},
      {"/Volumes", {{"Data", true}}},
  };
  std::vector<std::pair<std::string, uint64_t>> asked;
  std::vector<std::string> opened, followed;
  bool later = false;
  std::string sealed; // a folder that cannot be read
  int viewed = 0, selections = 0;
  files::Browser *self = nullptr;
  auto listing = [&](const std::string &path) {
    if (path == sealed) {
      return files::Listing{files::Listing::Status::Failed, {}};
    }
    auto found = volume.find(path);
    return found == volume.end() ? files::Listing{files::Listing::Status::NotFound, {}}
                                 : files::Listing{files::Listing::Status::Listed, found->second};
  };
  std::set<std::string> pictured;
  files::Browser browser(
      {.load =
           [&](std::string path, uint64_t request) {
             asked.emplace_back(path, request);
             if (!later) {
               self->listed(request, listing(path));
             }
           },
       .opened = [&](const files::Item &item) { opened.push_back(item.path); },
       .selected = [&] { ++selections; },
       .outline = true,
       .multiple = true,
       .outlined = [&] { followed = self->opened(); },
       .views = true,
       .viewed = [&] { ++viewed; },
       .thumbnail = [&](const files::Item &item) -> std::shared_ptr<const ui::Thumbnail> {
         pictured.insert(item.path);
         return nullptr;
       }});
  self = &browser;
  auto answer = [&] {
    for (auto &[path, request] : std::exchange(asked, {})) {
      browser.listed(request, listing(path));
    }
  };
  ui::Lifetime owner;
  ui::Tree tree;
  tree.measure([](std::string_view text) { return 6.0f * static_cast<float>(text.size()); });
  auto lay = [&] {
    check(tree.update(browser.view("browser", owner)), "the browser's declaration is valid");
    tree.layout(900, 400, 0);
  };
  using Paths = std::vector<std::string>;
  auto rows = [&](const char *key) {
    const auto *node = tree.find(key);
    Paths result;
    for (const auto &row :
         node ? node->element.control->rows(tree, *node, 0, 99) : std::vector<description::Row>{}) {
      result.push_back((row.selected ? "*" : "") + row.cells.front());
    }
    return result;
  };

  browser.go("/Home");
  lay();
  check(browser.viewAs() == files::View::Details &&
            ui::TableGeometry::of(*tree.find("files")).columns.size() == 4,
        "a browser starts with the details");
  check(browser.inView(tree).empty() && pictured.empty(), "which show no thumbnails");
  browser.disclose("/Home/Music", true);
  browser.selectPath("/Home/Music/song.mp3");
  lay();
  click(tree, tree.find("view-icons")->bounds.x + 5, 11);
  lay();
  auto geometry = ui::TableGeometry::of(*tree.find("files"));
  check(browser.viewAs() == files::View::Icons && viewed == 1 && geometry.tileWidth > 0 &&
            rows("files") == Paths{"*Music", "Pictures", "a.txt", "b.txt"} && followed.empty(),
        "a button shows icons, with the folder holding what was selected in the outline selected");

  // Larger icons, a step at a time, and which are in view.
  auto names = [&] {
    std::string all;
    for (const auto *item : browser.inView(tree)) {
      all += (all.empty() ? "" : " ") + item->name;
    }
    return all;
  };
  check(names() == "Music Pictures a.txt b.txt" && !browser.resizeIcons(-1), "all are in view");
  const auto small = geometry.rowHeight;
  check(browser.resizeIcons(1) && browser.iconSize() == 64, "icons grow a step");
  browser.iconSize(1000);
  lay();
  geometry = ui::TableGeometry::of(*tree.find("files"));
  check(browser.iconSize() == 128 && !browser.resizeIcons(1) && geometry.rowHeight == small + 96,
        "to the largest there is");
  check(rows("files").size() == 4 && pictured.contains("/Home/a.txt") && pictured.size() == 4,
        "and each asks for its thumbnail");
  browser.iconSize(32);

  // Columns: each folder from the root to the one shown, and the one selected in it.
  browser.viewAs(files::View::Columns);
  lay();
  check(viewed == 1 && rows("files/0") == Paths{"*Home", "Volumes", "readme"} &&
            rows("files/1") == Paths{"*Music", "Pictures", "a.txt", "b.txt"} &&
            rows("files/2") == Paths{"Albums", "song.mp3"} && !tree.find("files/3") &&
            browser.folder() == "/Home" && browser.keyboard() == "files/1" &&
            followed == Paths{"/", "/Home/Music"},
        "columns show each folder within the last, and the contents of the one selected");
  check(browser.status() == "4 items", "the status line counts the folder shown");
  tree.act(browser.keyboard(), ui::Act::Focus);
  auto key = [&](ui::Key press) {
    tree.key(press);
    lay();
  };
  key(ui::Key::Down);
  check(browser.selection()->name == "Pictures" && rows("files/2").empty() && tree.find("files/2"),
        "another folder selected replaces the last column");
  key(ui::Key::Down);
  check(!tree.find("files/2"), "and a file selected takes it away");
  key(ui::Key::Right);
  check(browser.folder() == "/Home", "with nowhere for Right to go");
  key(ui::Key::Home);
  key(ui::Key::Right);
  check(browser.folder() == "/Home/Music" && browser.selection()->name == "Albums" &&
            ui::names(tree.focus(), "files/2") && rows("files/3") == Paths{"one"} &&
            rows("files/1").front() == "*Music" && browser.canBack(),
        "Right goes into the folder selected");
  key(ui::Key::Left);
  check(browser.folder() == "/Home" && ui::names(tree.focus(), "files/1") &&
            browser.selection()->name == "Music" && !tree.find("files/3"),
        "and Left comes out of it");

  // A press on a column goes to its folder.
  auto press = [&](const char *column, size_t row, unsigned clicks = 1) {
    auto at = ui::TableGeometry::of(*tree.find(column)).row(row);
    tree.press(at.x + 30, at.y + 5, false, clicks);
    tree.release(at.x + 30, at.y + 5);
    lay();
  };
  selections = 0;
  press("files/2", 1);
  check(browser.folder() == "/Home/Music" && browser.selection()->name == "song.mp3" &&
            ui::names(tree.focus(), "files/2") && selections > 0,
        "a press on a file in the last column goes there and selects it");
  press("files/2", 1, 2);
  check(opened == Paths{"/Home/Music/song.mp3"}, "and a second opens it");
  press("files/0", 1);
  check(browser.folder() == "/" && browser.selection()->name == "Volumes" &&
            rows("files/1") == Paths{"Data"} && !tree.find("files/2"),
        "a press on the first takes the rest away");
  browser.back();
  lay();
  check(browser.folder() == "/Home/Music" && rows("files/1").front() == "*Music",
        "Back returns to the folder before, with its columns");

  // The address bar's parts.
  auto address = tree.find("address")->bounds;
  tree.press(address.x + 30, address.y + 11);
  tree.release(address.x + 30, address.y + 11);
  lay();
  check(browser.folder() == "/Home" && browser.selection()->name == "Music" &&
            ui::names(tree.focus(), "files/1"),
        "a part of the path goes to that folder, with the one below it selected");
  tree.act("address", ui::Act::Focus);
  tree.text("/Vol");
  volume["/Home"].push_back({"new", false});
  browser.refresh();
  lay();
  check(ui::names(tree.focus(), "address") && tree.semantics("address")->value == "/Vol" &&
            browser.shown().size() == 5,
        "a folder listed again leaves the path being typed alone");
  tree.key(ui::Key::Enter);
  lay();
  check(browser.status() == "/Vol does not exist." && ui::names(tree.focus(), "address"),
        "a path that is not there is left to correct");
  tree.text("umes");
  tree.key(ui::Key::Enter);
  lay();
  check(browser.folder() == "/Volumes" && browser.keyboard() == "files/1" &&
            ui::names(tree.focus(), "files/1"),
        "and one that is there takes the keyboard to it");
  tree.act("address", ui::Act::Focus);
  tree.text("x");
  tree.key(ui::Key::Escape);
  lay();
  check(tree.semantics("address")->value == "/Volumes" && ui::names(tree.focus(), "files/1"),
        "Escape puts back the path");

  // Listings that take a while leave their columns empty until they arrive.
  later = true;
  asked.clear();
  browser.go("/Home/Music");
  answer();
  lay();
  check(browser.folder() == "/Home/Music" && tree.find("files/2") && rows("files/1").empty(),
        "a folder's own column does not wait for those before it");
  answer();
  lay();
  check(rows("files/1").front() == "*Music" && asked.empty(), "which fill as they are listed");

  // One that cannot be read is explained while it is selected.
  later = false;
  sealed = "/Home/Pictures";
  browser.go("/Home");
  browser.select("a.txt");
  lay();
  tree.act(browser.keyboard(), ui::Act::Focus);
  key(ui::Key::Up);
  check(browser.status() == "/Home/Pictures could not be read." && tree.find("files/2"),
        "a folder selected that cannot be read is an empty column, and the status line says why");
  key(ui::Key::Up);
  check(browser.status() == "5 items", "until another is selected");
  sealed.clear();
  browser.go("/Home/Music");
  later = true;
  asked.clear();

  // What changes is followed, and a folder that goes takes its column.
  browser.select("Albums");
  browser.viewAs(files::View::Details);
  browser.viewAs(files::View::Columns);
  answer();
  volume["/Home/Music"].erase(volume["/Home/Music"].begin());
  volume.erase("/Home/Music/Albums");
  browser.refresh();
  answer();
  lay();
  check(!browser.selection() && !tree.find("files/3"), "a folder deleted takes its column with it");
  volume.erase("/Home/Music");
  browser.refresh();
  while (!asked.empty()) {
    answer();
  }
  lay();
  check(browser.folder() == "/Home" && !tree.find("files/2"),
        "and one shown gives way to the folder it was in");

  // Files are dropped into the column they are dropped on.
  later = false;
  browser.go("/Home/Pictures");
  lay();
  check(browser.landing(std::nullopt).folder == "/Home/Pictures",
        "a drop goes to the folder shown");
  browser.columnWidth(150);
  lay();
  check(tree.find("files/0")->bounds.width == 150 && tree.find("files/2")->bounds.width == 150 &&
            browser.columnWidth() == 150,
        "the owner gives back the width it kept");
  auto bar = tree.find("split-1")->bounds;
  tree.press(bar.x + 2, bar.y + 20);
  tree.hover(bar.x + 42, bar.y + 20);
  tree.release(bar.x + 42, bar.y + 20);
  lay();
  check(tree.find("files/1")->bounds.width == 190 && tree.find("files/0")->bounds.width == 150 &&
            browser.columnWidth() == 190,
        "and one dragged is the width new ones take");
}

// The browser's views as a person sees them, written beside the other pictures when asked for.
void browserPainting(const char *output) {
  namespace files = ui::files;
  if (!output) {
    return;
  }
  constexpr uint32_t scale = 150, width = 760, height = 420;
  auto pw = static_cast<int>(window::pixelsFor(width, scale));
  auto ph = static_cast<int>(window::pixelsFor(height, scale));
  auto faces = ui::Faces::open(kFamily, 13, scale);
  if (!faces) {
    return;
  }
  files::Browser *self = nullptr;
  files::Browser browser(
      {.load =
           [&](std::string path, uint64_t request) {
             std::vector<files::Entry> entries;
             for (auto name : {"Applications", "Documents", "Music", "Pictures",
                               "A folder with quite a long name indeed", "Work"}) {
               entries.push_back({name, true, 0, 1760000000, 0, "Folder"});
             }
             for (auto name : {"notes.txt", "annual_report_final_version_2_reviewed.txt",
                               "holiday.png", ".profile", "todo.md", "budget.csv", "song.flac"}) {
               entries.push_back({name, false, 12345, 1760000000, 0, "Text document"});
             }
             self->listed(request, {files::Listing::Status::Listed, std::move(entries)});
           },
       .outline = true,
       .multiple = true,
       .views = true,
       .icon =
           [](const files::Item &item) {
             return item.name == "Work" ? ui::Icon::Share : ui::Icon::None;
           }});
  self = &browser;
  ui::Lifetime owner;
  ui::Tree tree;
  tree.measure([&](std::string_view value) { return faces->measure(value); });
  browser.go("/Home/Documents/Pictures");
  browser.dim({"/Home/Documents/Pictures/Music"});
  constexpr std::pair<const char *, files::View> kViews[] = {{"icons", files::View::Icons},
                                                             {"details", files::View::Details},
                                                             {"columns", files::View::Columns}};
  for (auto [name, view] : kViews) {
    browser.viewAs(view);
    browser.select(view == files::View::Columns ? "Applications" : "holiday.png");
    browser.sortBy(browser.sorting());
    tree.update(browser.view("browser", owner));
    tree.textGrowth(1);
    tree.layout(width, height, 4);
    tree.act(browser.keyboard(), ui::Act::Focus);
    if (view == files::View::Icons) {
      auto tile = ui::TableGeometry::of(*tree.find("files")).row(8);
      tree.press(tile.x + 40, tile.y + 30, false, 1, true);
      tree.release(tile.x + 40, tile.y + 30);
    }
    auto address = tree.find("address")->bounds;
    tree.hover(address.x + 40, address.y + 10);
    std::vector<uint32_t> pixels(size_t(pw) * ph, 0);
    auto target =
        drawing::wrapRaster({pixels.data(), uint32_t(pw), uint32_t(ph), uint32_t(pw) * 4});
    ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), ui::Colors{});
    auto path = std::string(output) + ".files-" + name + ".ppm";
    if (auto *file = std::fopen(path.c_str(), "wb")) {
      std::fprintf(file, "P6\n%d %d\n255\n", pw, ph);
      for (auto value : pixels) {
        unsigned char rgb[] = {static_cast<unsigned char>(value >> 16),
                               static_cast<unsigned char>(value >> 8),
                               static_cast<unsigned char>(value)};
        std::fwrite(rgb, 1, 3, file);
      }
      std::fclose(file);
    }
  }
}

// How far copying files has come and what failed, and the notice a browser's window shows of both.
void notices() {
  namespace files = ui::files;
  using std::chrono::seconds;
  constexpr uint64_t kGigabyte = 1024 * 1024 * 1024;
  locale::Preferences preferences;
  locale::Locale american(preferences);

  files::Progress progress;
  check(progress.fraction() == 0 && !progress.left() &&
            progress.text(american) == "Preparing\u2026",
        "nothing is said of a copy until what there is to copy has been counted");
  progress.ofBytes = 4 * kGigabyte;
  progress.ofEntries = 1;
  progress.bytes = kGigabyte;
  check(std::abs(progress.fraction() - 0.25f) < 0.01f && !progress.left() &&
            progress.text(american) == "1.0 GB of 4.0 GB",
        "a copy says how much of it is done");
  progress.working = seconds(40);
  check(progress.text(american) == "1.0 GB of 4.0 GB, about 2 minutes left",
        "and how long is left once its rate is known");
  progress.working = seconds(3);
  check(progress.text(american) == "1.0 GB of 4.0 GB, about 10 seconds left",
        "to five seconds in the last minute");
  progress.working = seconds(1300);
  check(progress.text(american) == "1.0 GB of 4.0 GB, about 1 hour left",
        "and to the hour above one");
  progress.bytes = 5 * kGigabyte;
  check(progress.fraction() == 1 && progress.text(american).starts_with("4.0 GB of 4.0 GB"),
        "a file that grew does not take a copy past its end");
  files::Progress deleting;
  deleting.ofEntries = 4000;
  deleting.entries = 1000;
  check(deleting.fraction() == 0.25f && deleting.text(american) == "1,000 of 4,000 items",
        "deleting, and copying what holds nothing, counts items");

  files::Failures failures;
  for (size_t i = 0; i < files::Failures::kMost + 5; ++i) {
    failures.add("Could not copy " + std::to_string(i) + ".");
  }
  files::Failures all;
  all.add("Could not copy a.");
  all.add(failures);
  check(all.listed.size() == files::Failures::kMost && all.more == 6,
        "failures past those listed are counted");

  // The notice in the browser's window, between its table and status line.
  ui::Lifetime owner;
  files::Notice notice;
  bool shown = false;
  std::string pressed;
  files::Browser browser({.load = [](std::string, uint64_t) {},
                          .notice = [&]() -> std::optional<ui::Element> {
                            return shown ? std::optional(notice.view("notice", american))
                                         : std::nullopt;
                          }});
  ui::Tree tree;
  auto lay = [&] {
    check(tree.update(browser.view("browser", owner)), "the browser's declaration is valid");
    tree.layout(400, 300, 0);
  };
  lay();
  const auto whole = tree.find("files")->bounds.height;
  check(!tree.find("notice"), "nothing is shown while there is nothing to say");
  shown = true;
  notice.close = {owner.token(), [&] { pressed = "close"; }};
  notice.doing = {
      "Copying film.mkv to Media", progress, false, {owner.token(), [&] { pressed = "cancel"; }}};
  lay();
  const auto *shownNotice = tree.find("notice");
  check(shownNotice && tree.find("progress") && tree.find("cancel") && !tree.find("close") &&
            tree.find("files")->bounds.height < whole &&
            shownNotice->bounds.y >=
                tree.find("files")->bounds.y + tree.find("files")->bounds.height &&
            tree.find("status")->bounds.y >= shownNotice->bounds.y + shownNotice->bounds.height,
        "a copy's progress takes room from the table rather than covering it");
  check(tree.act(tree.find("cancel")->id, ui::Act::Activate) && pressed == "cancel",
        "and can be canceled");
  notice.doing->canceling = true;
  lay();
  check(!tree.act(tree.find("cancel")->id, ui::Act::Activate), "once");
  notice.doing.reset();
  notice.failures.add("Could not copy film.mkv: the volume is full.");
  lay();
  const auto one = tree.find("notice")->bounds.height;
  check(tree.find("failure-0") && !tree.find("failures") && !tree.find("progress") &&
            tree.act(tree.find("close")->id, ui::Act::Activate) && pressed == "close",
        "what failed is shown until it is closed");
  notice.failures.add(failures);
  lay();
  check(tree.find("failures") && tree.find("more") && tree.find("notice")->bounds.height > one &&
            tree.find("notice")->bounds.height < 120,
        "many failures scroll in a few lines");

  // The status of the window doing it.
  files::Notice::Doing doing{"Copying film.mkv to Media", progress, false, {}};
  doing.progress.bytes = doing.progress.ofBytes / 3;
  doing.progress.entries = 0;
  auto status = files::statusOf(doing);
  auto hundredths = status.progress.value_or(0) * 100;
  check(status.state == window::StatusState::kWorking && status.line == doing.title &&
            hundredths > 1 && std::abs(hundredths - std::round(hundredths)) < 0.001f,
        "a window copying files is working, with how much is done to the hundredth");
  doing.progress.ofEntries = 0;
  check(!files::statusOf(doing).progress, "and without it until what there is to do is counted");
  check(files::statusOf({}, {}).state == window::StatusState::kNone,
        "nothing that ended is nothing to say");
  status = files::statusOf({"Deleted 3 items", "Copied film.mkv to Media"}, {});
  check(status.state == window::StatusState::kNew &&
            status.line == "Copied film.mkv to Media, and 1 more",
        "what finished is new, the latest first");
  files::Failures some;
  some.add("Could not copy a: permission denied.");
  some.add("Could not copy b: permission denied.");
  status = files::statusOf({"Copied film.mkv to Media"}, some);
  check(status.state == window::StatusState::kFailed &&
            status.line == "Could not copy a: permission denied. And 1 more.",
        "unless some of it failed");
  some = {};
  some.add("Could not copy " + std::string(200, 'a') + ".");
  check(window::problemOf(files::statusOf({}, some)) == window::StatusProblem::kNone,
        "a name too long for a status is cut");
}

// Searching below a folder, with what is found given by hand as the owner's search gives it: the
// folder's own entries narrowed, what is found under them, how it is laid out and sorted, what
// acting on it does, and when it ends.
void searching() {
  namespace files = ui::files;
  std::map<std::string, std::vector<files::Entry>> volume = {
      {"/", {{"Home", true}}},
      {"/Home", {{"Music", true, 0, 9}, {"holiday.txt", false, 5, 2}, {"notes.txt", false, 7, 1}}},
      {"/Home/Music", {{"Albums", true}, {"song.mp3", false, 9, 9}}},
      {"/Home/Work/plans", {{"holidays.md", false, 30, 5}, {"other.md", false, 1, 1}}},
  };
  std::optional<files::Query> query;
  uint64_t asked = 0;
  int ends = 0, selections = 0, sorts = 0;
  std::vector<std::string> opened;
  files::Browser *self = nullptr;
  files::Browser browser(
      {.load =
           [&](std::string path, uint64_t request) {
             auto found = volume.find(path);
             self->listed(request,
                          found == volume.end()
                              ? files::Listing{files::Listing::Status::NotFound, {}}
                              : files::Listing{files::Listing::Status::Listed, found->second});
           },
       .search =
           [&](std::optional<files::Query> sought, uint64_t request) {
             ends += !sought;
             query = std::move(sought);
             asked = request;
           },
       .opened = [&](const files::Item &item) { opened.push_back(item.path); },
       .selected = [&] { ++selections; },
       .outline = true,
       .multiple = true,
       .views = true,
       .sorted = [&] { ++sorts; },
       .dropped = [](files::FileList, std::string) {}});
  self = &browser;
  ui::Lifetime owner;
  ui::Tree tree;
  auto show = [&] {
    check(tree.update(browser.view("browser", owner)), "a search declares");
    tree.layout(900, 400, 0);
  };
  auto names = [&] {
    std::string result;
    for (const auto &item : browser.shown()) {
      result += item.name + ",";
    }
    return result;
  };
  auto item = [](std::string path, bool folder, uint64_t size = 0, uint64_t modified = 0) {
    files::Item made;
    made.name = files::leaf(path);
    made.path = std::move(path);
    made.folder = folder;
    made.size = size;
    made.modified = modified;
    return made;
  };
  auto cells = [&](size_t row) {
    const auto *node = tree.find("files");
    auto rows = node->element.control->rows(tree, *node, 0, 99);
    return row < rows.size() ? rows[row].cells : std::vector<std::string>{};
  };

  browser.go("/Home");
  browser.disclose("/Home/Music", true);
  show();
  browser.narrow();
  show();
  check(!query && ends == 0 && tree.find("contents"), "nothing is sought until something is typed");
  tree.text("holi");
  show();
  check(query && query->folder == "/Home" && query->text == "holi" && !query->contents &&
            query->hidden && query->paths.empty(),
        "what is typed is sought below the folder shown");
  check(names() == "holiday.txt," && browser.leading() &&
            browser.status().starts_with("Searching, 1 item"),
        "the folder's own entries are narrowed at once, without the outline");
  auto first = asked;
  browser.found(first, {.items = {item("/Home/Work/plans/holidays.md", false, 30, 5),
                                  item("/Home/Music/Holiday", true, 0, 4)}});
  show();
  check(names() == "holiday.txt,Holiday,holidays.md," && cells(1).at(1) == "Music" &&
            cells(2).at(1) == "Work/plans" && cells(0).at(1).empty(),
        "what is found below comes after them, folders first, with the folder each is in");
  check(browser.selection()->path == "/Home/holiday.txt", "the first entry stays selected");
  browser.found(first, {.items = {item("/Home/a/holiday", false)}, .done = true});
  check(names() == "holiday.txt,Holiday,holiday,holidays.md," &&
            browser.status().starts_with("4 items"),
        "what is found later goes where it sorts, until the search is done");
  browser.found(first, {.items = {item("/Home/b/holiday", false)}});
  check(names() == "holiday.txt,Holiday,holiday,holidays.md,", "and nothing comes after that");

  // Typing more keeps what still fits until the next search has something.
  tree.focusOn(tree.find(files::Browser::kSearch)->id);
  tree.key(ui::Key::End);
  tree.text("days");
  check(names() == "holidays.md," && browser.leading() &&
            browser.selection()->path == "/Home/Work/plans/holidays.md" && asked != first,
        "typing more keeps what was found that still fits");
  browser.found(first, {.items = {item("/Home/late/holidays", false)}});
  check(names() == "holidays.md,", "what an earlier search finds is dropped");
  browser.found(asked, {.done = true, .unread = 2});
  check(names().empty() && browser.status().contains("2 could not be read"),
        "what the new one does not find goes once it is done");
  for (int i = 0; i < 4; ++i) {
    tree.key(ui::Key::Backspace);
  }
  std::vector<files::Item> all = {
      item("/Home/Work/plans/holidays.md", false, 30, 5), item("/Home/Music/Holiday", true, 0, 4),
      item("/Home/Music/Holiday/holiday.png", false, 90, 6), item("/Home/a/holiday", false, 1, 7)};
  browser.found(asked, {.items = all, .done = true, .cut = true});
  show();
  check(names() == "holiday.txt,Holiday,holiday,holiday.png,holidays.md," &&
            browser.status().starts_with("5 items, more not shown"),
        "a search that found all it may says so");

  // Sorting, where by folder lasts only as long as the search.
  browser.sortOn(files::kSize);
  check(names() == "holiday.txt,holiday.png,holidays.md,holiday,Holiday," ||
            names() == "holiday.txt,Holiday,holiday.png,holidays.md,holiday,",
        "what is found is sorted by the column the folder is");
  browser.sortOn(files::kName);
  auto before = sorts;
  browser.sortOn(files::kFolder);
  check(names() == "holiday.txt,Holiday,holiday,holiday.png,holidays.md," && sorts == before,
        "and by where it is, which the owner does not keep");

  // Acting on what was found.
  auto rows = ui::TableGeometry::of(*tree.find("files"));
  ui::DragOffer offer{{std::string(files::kClipboardFiles)},
                      window::kDragCopy | window::kDragMove | window::kDragLink};
  check(browser.dropping(1, offer).action == window::kDragMove &&
            !browser.dropping(2, offer).action && !browser.dropping(std::nullopt, offer).action &&
            rows.columns.size() == 5,
        "files are dropped only on a folder found");
  browser.selectPaths({"/Home/Music/Holiday", "/Home/Music/Holiday/holiday.png"});
  check(browser.selectedPaths() == std::vector<std::string>{"/Home/Music/Holiday"},
        "what is in a folder selected goes with it, wherever it is listed");
  browser.leave({"/Home/Music/Holiday"});
  check(browser.selection()->path == "/Home/Work/plans/holidays.md" && !browser.leading(),
        "as it does when it is deleted, which selects what comes after");
  browser.changed({"/Home/Music/Holiday"}, {"/Elsewhere/holiday"});
  check(names() == "holiday.txt,holiday,holidays.md,", "what has gone is no longer found");
  browser.changed({"/Home/a/holiday"}, {"/Home/a/holiday 2"});
  check(query && query->paths == std::vector<std::string>{"/Home/a/holiday 2"} &&
            query->text == "holi" && browser.status().starts_with("Searching"),
        "and what is there now is looked at");
  browser.found(asked, {.items = {item("/Home/a/holiday 2", false),
                                  item("/Home/Work/plans/holidays.md", false, 31, 5)},
                        .done = true});
  check(names() == "holiday.txt,holiday 2,holidays.md,", "once, though it was found before");
  check(browser.find("/Home/Work/plans", "HOLIDAYS.md") && !browser.lists("/Home/Work/plans") &&
            browser.lists("/Home"),
        "only what was found is known of the folders it is in");
  browser.selectPath("/Home/Work/plans/holidays.md");
  browser.locate("/Home/Work/plans/holidays.md");
  show();
  check(browser.folder() == "/Home/Work/plans" && names() == "holidays.md,other.md," &&
            browser.selection()->name == "holidays.md" && !browser.narrowing() && !query &&
            browser.sorting().column == files::kName,
        "showing one in its folder ends the search");

  // Looking in files, and views other than details.
  browser.viewAs(files::View::Columns);
  browser.go("/Home");
  show();
  check(tree.find("files/1"), "the folder is shown in columns");
  browser.narrow();
  show();
  tree.text("tune");
  show();
  check(browser.viewAs() == files::View::Columns &&
            tree.find("files")->element.role() == ui::Role::Table &&
            !tree.find("view-icons")->element.enabled && names().empty(),
        "what is sought is shown as details");
  tree.act("contents", ui::Act::Activate);
  check(browser.contents() && query && query->contents,
        "files are looked in once that is asked for");
  auto had = selections;
  browser.found(asked, {.items = {item("/Home/notes.txt", false, 7, 1),
                                  item("/Home/Music/song.mp3", false, 9, 9)},
                        .done = true});
  show();
  check(names() == "notes.txt,song.mp3," && cells(0).at(1).empty() && selections == had + 1 &&
            browser.selection()->name == "notes.txt",
        "one in the folder shown is among its own entries, and the first is selected");
  browser.selectPath("/Home/Music/song.mp3");
  show();
  tree.act("files", ui::Act::Focus);
  had = ends;
  browser.widen();
  show();
  check(browser.selection() && browser.selection()->path == "/Home/Music" && tree.find("files/1") &&
            ui::names(tree.focus(), "files/1") && ends == had + 1 && !browser.contents(),
        "closing the field brings the view back, with the folder holding what was selected");
  browser.found(asked, {.items = {item("/Home/x/tune", false)}});
  check(!names().contains("tune"), "and nothing more is found");

  // A Save dialog keeps its name and its folder when searching selects a file.
  std::string saved;
  uint64_t searched = 0;
  files::FileDialog *shown = nullptr;
  files::FileDialog dialog(
      {.load =
           [&](std::string path, uint64_t request) {
             auto found = volume.find(path);
             shown->browser().listed(
                 request, found == volume.end()
                              ? files::Listing{files::Listing::Status::File, {}}
                              : files::Listing{files::Listing::Status::Listed, found->second});
           },
       .search = [&](std::optional<files::Query>, uint64_t request) { searched = request; }});
  shown = &dialog;
  auto start = [&](files::FileDialog::Mode mode) {
    dialog.show(
        {.mode = mode, .path = "/Home", .name = "draft.txt", .chosen = [&](std::string path) {
           saved = std::move(path);
         }});
    tree.update(dialog.view());
    dialog.browser().narrow();
    check(tree.update(dialog.view()), "a dialog's search declares");
    tree.layout(600, 420, 0);
    tree.text("holidays");
    dialog.browser().found(
        searched, {.items = {item("/Home/Work/plans/holidays.md", false, 30)}, .done = true});
  };
  start(files::FileDialog::Mode::Save);
  check(dialog.name() == "draft.txt" && dialog.where() == "/Home",
        "a search in a Save dialog names nothing by itself");
  dialog.accept();
  check(saved == "/Home/draft.txt", "so it saves where it would have");
  start(files::FileDialog::Mode::Open);
  check(dialog.name() == "holidays.md" && dialog.where() == "/Home/Work/plans",
        "an Open dialog takes the first file found");
  dialog.name("other.md");
  dialog.accept();
  check(dialog.browser().folder() == "/Home/Work/plans" && dialog.shown(),
        "a name in a folder not listed is looked for there");
  start(files::FileDialog::Mode::Open);
  dialog.accept();
  check(saved == "/Home/Work/plans/holidays.md", "and what was found is opened from where it is");
}

// Finding what is in a folder and going on from it: the search field, sorting from the menu, what
// the status line counts, opening several entries and folders aside, and completing a path.
void finding() {
  namespace files = ui::files;
  std::vector<std::pair<std::string, uint64_t>> asked;
  std::vector<std::string> aside, opened;
  std::vector<size_t> several;
  int sorts = 0;
  files::Browser browser(
      {.load = [&](std::string path, uint64_t request) { asked.emplace_back(path, request); },
       .opened = [&](const files::Item &item) { opened.push_back(item.name); },
       .several = [&](std::vector<files::Item> items) { several.push_back(items.size()); },
       .aside = [&](const std::string &folder) { aside.push_back(folder); },
       .home = "/Users/me",
       .outline = true,
       .multiple = true,
       .sorted = [&] { ++sorts; }});
  auto answer = [&](std::vector<files::Entry> listed) {
    auto [path, request] = asked.back();
    browser.listed(request, {files::Listing::Status::Listed, std::move(listed)});
    return path;
  };
  auto names = [&] {
    std::string result;
    for (const auto &item : browser.shown()) {
      result += item.name + ",";
    }
    return result;
  };
  browser.go("/Home");
  answer({{"Music", true, 0, 9},
          {"Movies", true, 0, 1},
          {"holiday music.txt", false, 2048, 3},
          {"notes.txt", false, 1024, 2},
          {".config", true, 0, 1}});
  ui::Lifetime owner;
  ui::Tree tree;
  auto show = [&] {
    check(tree.update(browser.view("browser", owner)), "the browser declares");
    tree.layout(600, 300, 0);
  };
  show();
  tree.focusOn(tree.find("files")->id);

  // The search field, which narrows the folder shown and leaves with it.
  check(!tree.find(files::Browser::kSearch), "there is no search field until it is asked for");
  browser.narrow();
  show();
  check(browser.narrowing() && ui::names(tree.focus(), files::Browser::kSearch) &&
            !tree.find("contents"),
        "the search field has the keyboard as it appears");
  tree.text("MUS");
  show();
  check(names() == "Music,holiday music.txt," && browser.selection() &&
            browser.selection()->name == "Music",
        "typing leaves the entries holding it, the first selected");
  check(browser.status().starts_with("2 items"), "which the status line counts");
  tree.key(ui::Key::Enter);
  check(asked.back().first == "/Home/Music", "Enter opens the one selected");
  browser.go("/Home");
  answer({{"Music", true, 0, 9}, {"notes.txt", false, 1024, 2}});
  browser.disclose("/Home/Music", true);
  check(browser.opened().empty(), "nothing is opened in the outline while something is sought");
  browser.widen();
  show();
  browser.disclose("/Home/Music", true);
  answer({{"song.flac", false, 1, 1}, {"list.txt", false, 1, 1}});
  browser.narrow();
  show();
  tree.text("not");
  check(names() == "notes.txt,", "a folder opened is not, while something is sought");
  browser.widen();
  show();
  check(!browser.narrowing() && names() == "Music,list.txt,song.flac,notes.txt,",
        "closing the field shows everything");
  browser.narrow();
  show();
  tree.text("zzz");
  browser.disclose("/Home/Music", false);
  browser.go("/Elsewhere");
  answer({{"b.txt", false, 1, 1}});
  check(!browser.narrowing() && names() == "b.txt,", "as showing another folder does");

  // Sorting other than from a header.
  browser.go("/Home");
  answer({{"b", false, 1, 1}, {"a", false, 3, 1}, {"c", false, 2, 1}});
  browser.sortOn(files::kSize);
  check(names() == "a,c,b," && sorts == 1, "sorting by size starts with the largest");
  browser.sortOn(files::kSize);
  check(names() == "b,c,a," && sorts == 2, "and again turns it around");
  browser.sortOn(files::kName);
  check(names() == "a,b,c,", "names start with the first");
  browser.reverse();
  check(names() == "c,b,a," && browser.sorting().descending, "or the last once reversed");
  browser.reverse();

  // The status line's size of the files selected, and the room there is.
  browser.selectPath("/Home/a");
  check(browser.status() == "3 items, 1 selected (3 bytes)", "a file selected has its size");
  browser.room("/Elsewhere", 5);
  check(browser.status() == "3 items, 1 selected (3 bytes)", "room elsewhere is not this one's");
  browser.room("/Home", 2048);
  check(browser.status() == "3 items, 1 selected (3 bytes), 2.0 KB free", "nor is this one's lost");

  // Opening several at once, and folders aside.
  show();
  tree.focusOn(tree.find("files")->id);
  tree.selectAll();
  tree.key(ui::Key::Enter);
  check(several == std::vector<size_t>{3} && opened.empty(), "Enter opens all of those selected");
  browser.go("/Home/Music");
  answer({{"Albums", true, 0, 1}, {"a.flac", false, 1, 1}});
  show();
  auto rows = ui::TableGeometry::of(*tree.find("files"));
  check(tree.aside(40, rows.row(0).y + 9) &&
            aside == std::vector<std::string>{"/Home/Music/Albums"} &&
            browser.folder() == "/Home/Music",
        "a middle press on a folder opens it aside");
  tree.aside(40, rows.row(1).y + 9);
  check(aside.size() == 1, "but not on a file");

  // The address bar's completion.
  auto type = [&](std::string_view text) {
    tree.act("address", ui::Act::Focus);
    tree.selectAll();
    tree.text(std::string(text));
    show();
  };
  auto address = [&] {
    tree.selectAll();
    auto target = tree.textTarget();
    return target ? target->selected : std::string();
  };
  auto requests = asked.size();
  type("al");
  check(asked.size() == requests && tree.key(ui::Key::Tab) && address() == "Albums/",
        "a folder's name is completed from the folder shown, ignoring case");
  type("/Vol");
  check(asked.back().first == "/", "or from the folder typed, once it is listed");
  answer({{"Volumes", true, 0, 1}, {"Volatile.txt", false, 1, 1}});
  show();
  tree.key(ui::Key::End);
  check(address() == "/Volumes/", "as End does, passing over files");
  type("~/Doc");
  check(asked.back().first == "/Users/me", "the home folder is typed as ~");
  answer({{"Documents", true, 0, 1}});
  show();
  tree.key(ui::Key::Right);
  check(address() == "~/Documents/", "and stays so as it is completed");
  tree.key(ui::Key::Enter);
  check(asked.back().first == "/Users/me/Documents", "until it is shown");
  answer({});
  type("zz");
  tree.key(ui::Key::Tab);
  check(!ui::names(tree.focus(), "address"), "with nothing to complete, Tab leaves the field");
}

// What renaming several files makes of their names, what it refuses, and the dialog that asks.
void renaming() {
  namespace files = ui::files;
  using Kind = files::NameRule::Kind;
  const locale::Locale american;
  constexpr uint64_t kModified = 1792595045; // 2026-10-21
  std::vector<files::Renamed> entries = {{"/Home/IMG_1.jpg", false, kModified},
                                         {"/Home/img_2.JPG", false, kModified},
                                         {"/Home/v1.5 img", true}};
  std::set<std::string> others = {"photo 3.jpg"};
  auto taken = [&](const std::string &folder, std::string_view name) {
    return folder == "/Home" && std::ranges::any_of(others, [&](const std::string &other) {
             return filesystem::sameName(other, name);
           });
  };
  // The new names, each followed by its problem.
  auto names = [&](const files::NameRule &rule) {
    files::rename(entries, rule, american, taken);
    std::string all;
    for (const auto &entry : entries) {
      all += (all.empty() ? "" : "|") + entry.name + (entry.problem.empty() ? "" : "!") +
             entry.problem;
    }
    return all;
  };
  check(names({.find = "img_", .with = "Beach "}) == "Beach 1.jpg|Beach 2.JPG|v1.5 img",
        "text is replaced ignoring case, and what does not hold it keeps its name");
  check(names({.find = "img_", .with = "a", .matchCase = true}) == "IMG_1.jpg|a2.JPG|v1.5 img",
        "or matching it");
  check(names({.find = "jpg", .with = "png"}) == "IMG_1.jpg|img_2.JPG|v1.5 img" &&
            names({.find = "jpg", .with = "png", .extensions = true}) ==
                "IMG_1.png|img_2.png|v1.5 img",
        "extensions are left alone unless they are included");
  check(names({.find = "1", .with = "2"}) == "IMG_2.jpg!Already exists|img_2.JPG|v2.5 img",
        "a name one of them keeps is not taken by another");
  check(names({.find = "img_1"}) == "!Empty|img_2.JPG|v1.5 img",
        "a name is not left with only its extension");
  check(names({.find = "_", .with = "/"}) ==
            "IMG/1.jpg!Holds a slash|img/2.JPG!Holds a slash|v1.5 img",
        "a name cannot hold a slash");
  check(names({.kind = Kind::Number, .name = "Photo"}) == "Photo 1.jpg|Photo 2.JPG|Photo 3",
        "files are numbered in order");
  check(names({.kind = Kind::Number, .start = "009", .before = true}) ==
            "009 IMG_1.jpg|010 img_2.JPG|011 v1.5 img",
        "with as many digits as the first has, and before their own names");
  check(names({.kind = Kind::Number, .name = "Photo", .start = "3"}) ==
            "Photo 3.jpg!Already exists|Photo 4.JPG|Photo 5",
        "a name something else has is refused, ignoring case");
  check(!files::follows({.kind = Kind::Number, .start = "x"}) &&
            names({.kind = Kind::Number, .start = "x"}) == "IMG_1.jpg|img_2.JPG|v1.5 img",
        "a number that is not one changes nothing");
  check(names({.kind = Kind::Date}) == "IMG_1 2026-10-21.jpg|img_2 2026-10-21.JPG|v1.5 img!No date",
        "the date follows the name, and a volume that keeps none is said to");
  check(names({.kind = Kind::Capitals, .capitals = locale::Capitals::kWords}) ==
            "Img_1.jpg|Img_2.JPG|V1.5 Img",
        "words are capitalized");

  // Names are exchanged and passed on, and none is given twice.
  entries = {{"/Home/a1", false}, {"/Home/a2", false}, {"/Home/a3", false}};
  others = {"a4"};
  check(names({.kind = Kind::Number, .name = "a"}) == "a 1|a 2|a 3", "names are free");
  entries = {{"/Home/n 1", false}, {"/Home/n 2", false}};
  others.clear();
  check(names({.kind = Kind::Number, .name = "n", .start = "2"}) == "n 2|n 3",
        "a name another of them leaves can be taken");
  check(names({.find = "1", .with = "x"}) == "n x|n 2" && names({.find = " 1"}) == "n|n 2",
        "text is taken away");
  entries = {{"/Home/ab", false}, {"/Home/aab", false}, {"/Home/b/ab", false}};
  check(names({.find = "a"}) == "b!Same as another|b!Same as another|b",
        "two in one folder cannot have one name, and two in different folders can");

  // The dialog follows what is typed, and Rename waits for names that can be used.
  ui::Lifetime owner;
  int accepted = 0, canceled = 0;
  files::Renaming asking(
      {{"/Home/one.txt", false}, {"/Home/two.txt", false}}, american,
      [](const std::string &, std::string_view name) { return name == "3.txt"; });
  ui::Tree tree;
  auto lay = [&] {
    auto popup = asking.question(owner, {owner.token(), [&] { ++accepted; }},
                                 {owner.token(), [&] { ++canceled; }});
    check(tree.update(std::move(popup.content)), "the renaming dialog is valid");
    tree.layout(popup.width, popup.height, popup.padding);
  };
  auto said = [&] { return tree.find("note")->element.label; };
  lay();
  check(!tree.act(tree.find("rename")->id, ui::Act::Activate) && asking.changes().empty() &&
            said() == "0 of 2 names change.",
        "nothing is renamed until a name changes");
  check(tree.set(tree.find("find")->id, "one") && tree.set(tree.find("with")->id, "3"),
        "the text to replace can be typed");
  lay();
  check(!tree.act(tree.find("rename")->id, ui::Act::Activate) && asking.changes().empty() &&
            said() == "1 name cannot be used.",
        "a name that is taken holds up the rest");
  check(tree.set(tree.find("with")->id, "1"), "another name can be typed");
  lay();
  auto changes = asking.changes();
  check(tree.act(tree.find("rename")->id, ui::Act::Activate) && accepted == 1 &&
            changes.size() == 1 && changes[0].path == "/Home/one.txt" && changes[0].name == "1.txt",
        "and only what changes is renamed");
  check(tree.act(tree.find("keep")->id, ui::Act::Activate) && canceled == 1, "or nothing");
}

// Browsing folders without a volume: paths, sorting, sizes, and a Browser and FileDialog given
// listings by hand, as the Files application and the dialogs are given them by the system.
void browsing() {
  namespace files = ui::files;
  check(files::normalize("b/../c/./d//", "/a") == "/a/c/d" && files::normalize("/..") == "/" &&
            files::normalize("") == "/" && files::parent("/a/b") == "/a" &&
            files::parent("/a") == "/" && files::leaf("/a/b") == "b" && files::leaf("/").empty() &&
            files::join("/", "x") == "/x",
        "paths are normalized as an address bar expects");
  // The locale's conventions, from the ICU data ICU_DATA names; the test runs in UTC.
  locale::Locale american;
  locale::Locale german({.tag = "de-DE"});
  check(files::formatSize(1, american) == "1 byte" &&
            files::formatSize(512, american) == "512 bytes" &&
            files::formatSize(1536, american) == "1.5 KB" &&
            files::formatSize(12 * 1024, american) == "12 KB" &&
            files::formatSize(10189, american) == "10 KB" &&
            files::formatSize(3 * 1024 * 1024, american) == "3.0 MB",
        "sizes are written in units of 1024");
  check(files::formatSize(1536, german) == "1,5 KB", "sizes are written in the locale's numbers");
  check(files::formatTime(0, american).empty() &&
            files::formatTime(1760000000, american) == "10/9/2025, 8:53\u202fAM" &&
            files::formatTime(1760000000, german) == "9.10.2025, 08:53",
        "times are the locale's short local date and time");
  files::Filter pictures{"Pictures", {"png", "jpg"}};
  check(pictures.matches("A.PNG") && !pictures.matches("a.bmp") && !pictures.matches(".png") &&
            files::Filter{"All", {}}.matches("x") && pictures.label() == "Pictures (*.png, *.jpg)",
        "a filter matches extensions ignoring case");

  std::vector<files::Entry> entries = {{"beta.txt", false, 30, 3},  {"Alpha", true, 0, 9},
                                       {"alpha.txt", false, 10, 2}, {"zed", true, 0, 1},
                                       {"Gamma.txt", false, 20, 1}, {".hidden", false, 5, 5}};
  auto names = [](const std::vector<files::Entry> &list) {
    std::string result;
    for (const auto &entry : list) {
      result += entry.name + ",";
    }
    return result;
  };
  auto sorted = entries;
  files::sort(sorted, {"name", false}, american);
  check(names(sorted) == "Alpha,zed,.hidden,alpha.txt,beta.txt,Gamma.txt,",
        "folders come first and names ignore case");
  files::sort(sorted, {"name", true}, american);
  check(names(sorted) == "zed,Alpha,Gamma.txt,beta.txt,alpha.txt,.hidden,",
        "descending keeps folders first");
  files::sort(sorted, {"size", false}, american);
  check(names(sorted) == "Alpha,zed,.hidden,alpha.txt,Gamma.txt,beta.txt,",
        "sizes sort files, and folders keep their names' order");
  files::sort(sorted, {"modified", true}, american);
  check(names(sorted) == "Alpha,zed,.hidden,beta.txt,alpha.txt,Gamma.txt,",
        "times sort newest first when descending");
  std::vector<files::Entry> typed = {{.name = "b.txt", .type = "Text"},
                                     {.name = "c.png", .type = "PNG picture"},
                                     {.name = "Folder", .folder = true, .type = "Folder"},
                                     {.name = "a.txt", .type = "Text"},
                                     {.name = "d", .type = "File"}};
  files::sort(typed, {"type", false}, american);
  check(names(typed) == "Folder,d,c.png,a.txt,b.txt,",
        "types sort by what they are called, and files of one type by name");
  std::vector<files::Entry> numbered = {{"file10", false, 1, 1},
                                        {"\u00c9t\u00e9", false, 1, 1},
                                        {"file2", false, 1, 1},
                                        {"Zebra", false, 1, 1},
                                        {"eta", false, 1, 1}};
  files::sort(numbered, {"name", false}, american);
  check(names(numbered) == "eta,\u00c9t\u00e9,file2,file10,Zebra,",
        "names sort by the locale, accents beside their letters and numbers by value");

  // A browser lists through its owner; here the test answers each request itself.
  std::vector<std::pair<std::string, uint64_t>> asked;
  std::vector<std::string> opened;
  int sorts = 0;
  bool beside = false;
  files::Browser browser(
      {.load = [&](std::string path, uint64_t request) { asked.emplace_back(path, request); },
       .opened = [&](const files::Entry &entry) { opened.push_back(entry.name); },
       .selected = {},
       .sorted = [&] { ++sorts; },
       .beside =
           [&] {
             std::vector<ui::Element> parts;
             if (beside) {
               parts.push_back(ui::column("aside", {}));
               parts.back().width = 100;
             }
             return parts;
           }});
  auto answer = [&](files::Listing::Status status, std::vector<files::Entry> listed = {}) {
    auto [path, request] = asked.back();
    browser.listed(request, {status, std::move(listed)});
    return path;
  };
  browser.go("/Home");
  check(browser.loading() && browser.folder().empty(), "a browser shows nothing until listed");
  answer(files::Listing::Status::Listed, entries);
  check(browser.folder() == "/Home" && browser.shown().size() == 6 && !browser.selection() &&
            browser.status() == "6 items",
        "a listed folder shows every entry, hidden ones included by default");
  browser.showHidden(false);
  check(browser.shown().size() == 5 && browser.status() == "5 items, 1 hidden",
        "hidden files can be left out");
  ui::Lifetime owner;
  ui::Tree tree;
  auto view = [&] { return browser.view("browser", owner); };
  tree.update(view());
  tree.layout(400, 300, 0);
  check(!tree.find("back")->element.enabled && tree.find("up")->element.enabled,
        "Back waits for history and Up for a parent");

  // In a narrow window the other columns shrink so that names keep some room, all within the table.
  auto columns = ui::TableGeometry::of(*tree.find("files")).columns;
  tree.layout(900, 300, 0);
  auto wide = ui::TableGeometry::of(*tree.find("files")).columns;
  check(columns[0].width >= 100 && columns[2].width < wide[2].width &&
            columns.back().x + columns.back().width <= 400 && wide[0].width > columns[0].width,
        "names keep room in a narrow window");

  // Dragging a divider there starts from the widths the columns are shown at.
  tree.layout(400, 300, 0);
  auto drag = [&](size_t column, float by) {
    auto geometry = ui::TableGeometry::of(*tree.find("files"));
    float x = geometry.columns[column].x + geometry.columns[column].width;
    float y = geometry.header.y + 10;
    tree.press(x, y);
    tree.hover(x + by, y);
    tree.release(x + by, y);
    tree.layout(400, 300, 0);
    return ui::TableGeometry::of(*tree.find("files")).columns;
  };
  auto near = [](float left, float right) { return std::abs(left - right) <= 1.5f; };
  auto held = drag(1, 30);
  check(near(held[1].width, columns[1].width) && near(held[2].width, columns[2].width) &&
            near(held[3].width, columns[3].width),
        "a column widened where there is no room keeps its width");
  auto narrowed = drag(2, -20);
  check(near(narrowed[2].width, columns[2].width - 20) &&
            near(narrowed[1].width, columns[1].width) && narrowed[0].width > columns[0].width,
        "a column narrowed there follows the pointer, and the names take the room");
  browser.columnWidths({});

  // What the owner puts beside the table is left of it, under the toolbar.
  beside = true;
  tree.update(view());
  tree.layout(400, 300, 0);
  auto listed = tree.find("files")->bounds, aside = tree.find("aside")->bounds;
  auto address = tree.find("address")->bounds;
  check(aside.x == 0 && aside.width == 100 && listed.x == 100 && listed.width == 300 &&
            listed.y == aside.y && listed.height == aside.height &&
            listed.y >= address.y + address.height,
        "what is beside the table takes its width from it");
  beside = false;
  tree.update(view());

  // Opening a folder, then going up and back.
  browser.select("Alpha");
  browser.open();
  check(asked.back().first == "/Home/Alpha", "opening a folder lists it");
  answer(files::Listing::Status::Listed, {{"inner", false, 1, 1}});
  check(browser.folder() == "/Home/Alpha" && browser.canBack(), "the folder joins the history");
  browser.up();
  answer(files::Listing::Status::Listed, entries);
  check(browser.folder() == "/Home" && browser.selection() && browser.selection()->name == "Alpha",
        "going up selects the folder it came from");
  browser.back();
  check(answer(files::Listing::Status::Listed, {{"inner", false, 1, 1}}) == "/Home/Alpha" &&
            browser.canForward(),
        "back returns to the folder before");
  browser.forward();
  answer(files::Listing::Status::Listed, entries);
  check(browser.folder() == "/Home" && !browser.canForward(), "forward goes where back left");
  check(browser.find("GAMMA.TXT") && browser.find("GAMMA.TXT")->name == "Gamma.txt" &&
            browser.find("/Home", "alpha") && browser.find("/Home", "alpha")->name == "Alpha",
        "names are found ignoring case, as volumes compare them");

  // An entry made is selected once the listing that shows it arrives.
  browser.reveal({"/Home/made"});
  check(!browser.selection() || browser.selection()->path != "/Home/made",
        "an entry was selected before it was listed");
  auto made = entries;
  made.push_back({"made", true, 0, 1});
  browser.refresh();
  answer(files::Listing::Status::Listed, made);
  check(browser.selection() && browser.selection()->path == "/Home/made" &&
            browser.selectedItems().size() == 1,
        "an entry revealed was not selected once listed");
  browser.refresh();
  answer(files::Listing::Status::Listed, entries);

  // Opening a file goes to the owner; a sort keeps the selection on the same entry.
  browser.select("beta.txt");
  browser.open();
  check(opened == std::vector<std::string>{"beta.txt"}, "opening a file goes to the owner");
  tree.layout(400, 300, 0);
  auto sizes = ui::TableGeometry::of(*tree.find("files"));
  check(sorts == 0, "what the owner sorts by is not told to it");
  click(tree, sizes.columns[1].x + 10, sizes.header.y + 10);
  check(sorts == 1 && browser.sorting() == ui::TableSort{"size", true},
        "a press on a header tells the owner what the entries are sorted by");
  browser.sortBy({"size", true});
  check(browser.shown().front().name == "zed" && browser.selection()->name == "beta.txt",
        "sorting keeps the selected entry selected");

  // An address that names a file shows its folder with the file selected; one that cannot be
  // listed leaves the folder and says why.
  browser.go("/Home/Alpha/inner");
  answer(files::Listing::Status::File);
  answer(files::Listing::Status::Listed, {{"inner", false, 1, 1}});
  check(browser.folder() == "/Home/Alpha" && browser.selection()->name == "inner",
        "a file's path shows it selected in its folder");
  browser.go("missing");
  answer(files::Listing::Status::NotFound);
  check(browser.folder() == "/Home/Alpha" &&
            browser.status() == "/Home/Alpha/missing does not exist.",
        "a path that does not exist leaves the folder shown");
  browser.go("/elsewhere");
  auto stale = asked.back().second;
  browser.go("/Home");
  browser.listed(stale, {files::Listing::Status::Listed, {}});
  check(browser.loading(), "a listing for a superseded request is ignored");
  answer(files::Listing::Status::Listed, entries);

  // Following the folder shown: a refresh keeps the selection and waits for a navigation under
  // way, and a folder found removed gives way to the nearest one above it.
  std::vector<std::string> shownFolders;
  files::Browser followed(
      {.load = [&](std::string path, uint64_t request) { asked.emplace_back(path, request); },
       .opened = {},
       .selected = {},
       .shown = [&](const std::string &folder) { shownFolders.push_back(folder); }});
  followed.go("/a/b/c");
  auto respond = [&](files::Listing::Status status, std::vector<files::Entry> listed = {}) {
    auto [path, request] = asked.back();
    followed.listed(request, {status, std::move(listed)});
    return path;
  };
  respond(files::Listing::Status::Listed, {{"one", false, 1, 1}, {"two", false, 1, 1}});
  followed.select("two");
  followed.refresh();
  respond(files::Listing::Status::Listed,
          {{"new", false, 1, 1}, {"one", false, 1, 1}, {"two", false, 1, 1}});
  check(followed.shown().size() == 3 && followed.selection()->name == "two" &&
            shownFolders == std::vector<std::string>{"/a/b/c"},
        "a refresh shows new entries, keeps the selection, and is not another folder shown");
  followed.go("/elsewhere");
  auto requests = asked.size();
  followed.refresh();
  check(asked.size() == requests, "a refresh waits for a navigation under way");
  respond(files::Listing::Status::Listed, {});
  followed.go("/a/b/c");
  respond(files::Listing::Status::Listed, {});
  followed.refresh();
  check(respond(files::Listing::Status::NotFound) == "/a/b/c" &&
            respond(files::Listing::Status::NotFound) == "/a/b" &&
            respond(files::Listing::Status::Listed) == "/a" && followed.folder() == "/a" &&
            followed.status() == "0 items" && shownFolders.back() == "/a",
        "a removed folder gives way to the nearest folder above it");

  // A change during a listing of the folder shown may have come after it was read.
  followed.refresh();
  requests = asked.size();
  followed.refresh();
  followed.refresh();
  check(asked.size() == requests, "a refresh waits for one under way");
  respond(files::Listing::Status::Listed, {{"one", false, 1, 1}});
  check(asked.size() == requests + 1 && asked.back().first == "/a",
        "refreshes asked for during another list the folder once more after it");
  respond(files::Listing::Status::Listed, {});
  check(asked.size() == requests + 1 && !followed.loading(), "and no more than once");
  followed.go("/missing");
  followed.refresh();
  respond(files::Listing::Status::NotFound);
  check(asked.back().first == "/a" && followed.loading(),
        "a navigation that fails is followed by the refresh that waited for it");
  respond(files::Listing::Status::Listed, {});
  followed.refresh();
  followed.go("/missing");
  respond(files::Listing::Status::NotFound);
  check(asked.back().first == "/a" && followed.loading(), "and by the refresh it overtook");
  respond(files::Listing::Status::Listed, {});

  // An outline: a folder opened shows its contents beneath it, listed through the owner, and stays
  // open through a refresh; closing it moves a selection within it to the folder.
  std::vector<std::string> outlined;
  files::Browser outline(
      {.load = [&](std::string path, uint64_t request) { asked.emplace_back(path, request); },
       .opened = {},
       .selected = {},
       .shown = {},
       .outline = true,
       .outlined = [&] { outlined = outline.opened(); }});
  auto list = [&](files::Listing::Status status, std::vector<files::Entry> listed = {}) {
    auto [path, request] = asked.back();
    outline.listed(request, {status, std::move(listed)});
    return path;
  };
  outline.go("/Home");
  list(files::Listing::Status::Listed, entries);
  outline.disclose("/Home/Alpha", true);
  check(asked.back().first == "/Home/Alpha" && outline.shown()[0].open &&
            outlined == std::vector<std::string>{"/Home/Alpha"},
        "opening a folder in the outline lists it");
  list(files::Listing::Status::Listed, {{"inner", true, 0, 1}, {"b.txt", false, 1, 1}});
  check(outline.shown().size() == 8 && outline.shown()[1].name == "inner" &&
            outline.shown()[1].depth == 1 && outline.shown()[1].path == "/Home/Alpha/inner" &&
            outline.shown()[2].name == "b.txt" && outline.shown()[3].name == "zed",
        "an opened folder's contents follow it, sorted, a level down");
  ui::Tree outlineTree;
  ui::Lifetime outlineOwner;
  outlineTree.update(outline.view("browser", outlineOwner));
  outlineTree.layout(400, 300, 0);
  outlineTree.focusOn(outlineTree.find("files")->id);
  outline.selectPath("/Home/Alpha/b.txt");
  outlineTree.update(outline.view("browser", outlineOwner));
  outlineTree.key(ui::Key::Left);
  auto selectedPath = [&] { return outline.selection() ? outline.selection()->path : "none"; };
  check(selectedPath() == "/Home/Alpha", "Left moves out to the folder");
  outline.selectPath("/Home/Alpha/b.txt");
  outline.refresh();
  check(asked[asked.size() - 2].first == "/Home" && asked.back().first == "/Home/Alpha",
        "a refresh lists the folder shown and each folder opened in it");
  auto home = asked[asked.size() - 2], alpha = asked.back();
  outline.listed(home.second, {files::Listing::Status::Listed, entries});
  check(outline.shown().size() == 8 && selectedPath() == "/Home/Alpha/b.txt",
        "a refresh keeps folders open and the selection within them");
  outline.listed(alpha.second, {files::Listing::Status::Listed, {{"b.txt", false, 1, 1}}});
  check(outline.shown().size() == 7 && selectedPath() == "/Home/Alpha/b.txt",
        "a folder listed again shows its new contents");
  outline.disclose("/Home/Alpha", false);
  check(outline.shown().size() == 6 && selectedPath() == "/Home/Alpha" && outlined.empty(),
        "closing a folder moves a selection within it to the folder");
  outline.disclose("/Home/Alpha", true);
  list(files::Listing::Status::Listed, {{"inner", true, 0, 1}});
  outline.disclose("/Home/Alpha/inner", true);
  check(outline.opened().size() == 2, "a folder within an opened one opens too");
  outline.refresh("/Home/Alpha/inner");
  list(files::Listing::Status::NotFound);
  auto counted = outline.status();
  check(outline.opened() == std::vector<std::string>{"/Home/Alpha"} && outlined.size() == 1 &&
            counted.ends_with(" items"),
        "an opened folder that is gone closes");
  outline.disclose("/Home/Alpha/inner", true);
  list(files::Listing::Status::Failed);
  check(outline.opened() == std::vector<std::string>{"/Home/Alpha"} &&
            outline.status() == "/Home/Alpha/inner could not be read.",
        "an opened folder that cannot be read closes and says so");
  outline.disclose("/Home/Alpha/inner", true);
  list(files::Listing::Status::Listed, {});
  check(outline.opened().size() == 2 && outline.status() == counted,
        "the folder read when opened again clears what was said");
  outline.select("zed");
  outline.open();
  list(files::Listing::Status::Listed, {});
  check(outline.folder() == "/Home/zed" && outline.opened().empty() && outlined.empty(),
        "showing another folder closes those opened in the last");
  check(!browser.shown().empty() && browser.shown()[0].depth == 0,
        "a browser that is not an outline has no depth");

  // Pasting: names that are taken, paths within folders, and what the clipboard holds.
  check(files::pasteName("a.txt", false, 0) == "a.txt" &&
            files::pasteName("a.txt", false, 1) == "a copy.txt" &&
            files::pasteName("a.tar.gz", false, 2) == "a.tar copy 2.gz" &&
            files::pasteName(".profile", false, 1) == ".profile copy" &&
            files::pasteName("v1.2", true, 1) == "v1.2 copy",
        "a pasted name that is taken tries copy names, keeping the extension");
  check(files::within("/Home/A/b", "/home/a") && files::within("/Home", "/Home") &&
            files::within("/x", "/") && !files::within("/Home/Ab", "/Home/A") &&
            !files::within("/Home", "/Home/A"),
        "within compares components ignoring case");
  auto items = files::clipboardItems({true, {"/Home/a b", "/Home/c"}});
  check(items.size() == 2 && items[0].format == files::kClipboardFiles &&
            items[0].data == std::string("cut\0/Home/a b\0/Home/c", 21) &&
            items[1].format == "text/plain" && items[1].data == "/Home/a b\n/Home/c",
        "cut files go on the clipboard as files and as their paths' text");
  auto parsed = files::parseClipboard(items[0].data);
  check(parsed && parsed->cut && parsed->paths == std::vector<std::string>{"/Home/a b", "/Home/c"},
        "the clipboard's files read back");
  check(!files::parseClipboard("") && !files::parseClipboard("copy") &&
            !files::parseClipboard(std::string("move\0/a", 7)),
        "clipboard data naming no files reads as none");

  // Dragging and dropping files: what a row carries, where a drop lands, and what one from this
  // window refuses.
  using desktop::window::kDragCopy;
  using desktop::window::kDragLink;
  using desktop::window::kDragMove;
  using desktop::window::kDragNone;
  auto carried = files::dragItems({"/Home/a b%.txt"});
  check(carried.size() == 3 && carried[0].format == files::kClipboardFiles &&
            carried[0].data == std::string("copy\0/Home/a b%.txt", 19) &&
            carried[1].format == files::kUriList &&
            carried[1].data == "file:///Home/a%20b%25.txt\r\n" &&
            carried[2].format == "text/plain" && carried[2].data == "/Home/a b%.txt",
        "dragged files are carried as files, as file: URIs and as their paths");
  std::vector<std::pair<files::FileList, std::string>> drops;
  files::Browser carrier(
      {.load = [&](std::string path, uint64_t request) { asked.emplace_back(path, request); },
       .outline = true,
       .drag = true,
       .dropped = [&](files::FileList files,
                      std::string folder) { drops.emplace_back(std::move(files), folder); }});
  auto carry = [&](std::vector<files::Entry> listed) {
    auto [path, request] = asked.back();
    carrier.listed(request, {files::Listing::Status::Listed, std::move(listed)});
  };
  carrier.go("/Home");
  carry(entries);
  carrier.disclose("/Home/Alpha", true);
  carry({{"inner", true, 0, 1}, {"b.txt", false, 1, 1}});
  // Alpha, inner, b.txt, zed, .hidden, alpha.txt, beta.txt, Gamma.txt.
  check(carrier.landing(0).folder == "/Home/Alpha" && carrier.landing(0).row == 0 &&
            carrier.landing(2).folder == "/Home/Alpha" && carrier.landing(2).row == 0 &&
            carrier.landing(5).folder == "/Home" && !carrier.landing(5).row &&
            carrier.landing(std::nullopt).folder == "/Home" && !carrier.landing(std::nullopt).row,
        "a drop goes into a folder, into the folder holding a file, or into the folder shown");
  ui::DragOffer offer{{std::string(files::kClipboardFiles), "text/plain"}, kDragCopy | kDragMove};
  check(carrier.dropping(3, offer).action == kDragMove && carrier.dropping(3, offer).row == 3,
        "files are moved where a move is offered, drawn on the folder they go into");
  offer.actions = kDragCopy;
  check(carrier.dropping(3, offer).action == kDragCopy, "and copied where only a copy is");
  offer.actions = kDragLink;
  ui::DragOffer text{{"text/plain"}, kDragCopy | kDragMove};
  check(carrier.dropping(3, offer).action == kDragNone &&
            carrier.dropping(3, text).action == kDragNone,
        "a link, or a drag of something other than files, is not dropped");
  auto own = files::dragItems({"/Home/Alpha"});
  offer = {offer.formats, kDragCopy | kDragMove, &own};
  check(carrier.dropping(0, offer).action == kDragNone &&
            carrier.dropping(1, offer).action == kDragNone &&
            carrier.dropping(std::nullopt, offer).action == kDragNone &&
            carrier.dropping(3, offer).action == kDragMove,
        "a folder dragged here is refused on itself, within itself and where it already is");
  offer.actions = kDragCopy;
  check(carrier.dropping(std::nullopt, offer).action == kDragCopy,
        "but may be copied beside itself");
  carrier.drop(3, kDragMove, files::dragItems({"/Home/Alpha", "/Home/zed", "/Home/beta.txt"}));
  check(drops.size() == 1 && drops[0].second == "/Home/zed" && drops[0].first.cut &&
            drops[0].first.paths == std::vector<std::string>{"/Home/Alpha", "/Home/beta.txt"},
        "a drop moves the files into the folder, leaving out one dropped on itself");
  carrier.drop(std::nullopt, kDragMove, files::dragItems({"/Home/beta.txt"}));
  check(drops.size() == 1, "a move into the folder a file is already in does nothing");
  carrier.drop(std::nullopt, kDragCopy, files::dragItems({"/Home/beta.txt"}));
  check(drops.size() == 2 && !drops[1].first.cut && drops[1].second == "/Home",
        "a copy there is made");
  ui::Tree carrierTree;
  ui::Lifetime carrierOwner;
  carrierTree.update(carrier.view("browser", carrierOwner));
  carrierTree.layout(400, 300, 0);

  // Entries on their way out leave the one in the next row selected.
  int told = 0;
  files::Browser leaving(
      {.load = [&](std::string path, uint64_t request) { asked.emplace_back(path, request); },
       .selected = [&] { ++told; },
       .outline = true,
       .multiple = true});
  auto give = [&](std::vector<files::Entry> listed) {
    leaving.listed(asked.back().second, {files::Listing::Status::Listed, std::move(listed)});
  };
  auto now = [&] {
    std::string result;
    for (const auto *item : leaving.selectedItems()) {
      result += item->name + (item == leaving.selection() ? "*" : "") + ",";
    }
    return result;
  };
  leaving.go("/Home");
  give(entries);
  leaving.disclose("/Home/Alpha", true);
  give({{"inner", true, 0, 1}, {"b.txt", false, 1, 1}});
  // Alpha, inner, b.txt, zed, .hidden, alpha.txt, beta.txt, Gamma.txt.
  told = 0;
  leaving.selectPath("/Home/beta.txt");
  leaving.leave({"/Home/alpha.txt"});
  check(now() == "beta.txt*," && told == 0, "one not selected changes nothing");
  leaving.leave({"/Home/beta.txt"});
  check(now() == "Gamma.txt*," && told == 1, "the next row is selected, and its owner hears");
  leaving.leave({"/Home/Gamma.txt"});
  check(now() == "beta.txt*,", "or the one before the last");
  leaving.selectPath("/Home/Alpha");
  leaving.leave({"/Home/Alpha"});
  check(now() == "zed*,", "a folder takes what it holds with it");
  leaving.selectPaths({"/Home/Alpha/inner", "/Home/zed", "/Home/alpha.txt"}, "/Home/zed");
  leaving.leave({"/Home/Alpha/inner", "/Home/zed"});
  check(now() == "alpha.txt*,", "others selected stay so");
  leaving.selectPaths({"/Home/Alpha/inner", "/Home/alpha.txt"}, "/Home/Alpha/inner");
  leaving.leave({"/Home/Alpha/inner", "/Home/alpha.txt"});
  check(now() == "beta.txt*,", "and several leave the one after the last of them");
  leaving.viewAs(files::View::Columns);
  leaving.selectPath("/Home/beta.txt");
  leaving.leave({"/Home/beta.txt"});
  check(now() == "Gamma.txt*,", "in columns too");
  leaving.selectPaths({"/Home/Alpha", "/Home/zed", "/Home/.hidden", "/Home/alpha.txt",
                       "/Home/beta.txt", "/Home/Gamma.txt"});
  leaving.leave(leaving.selectedPaths());
  check(now().empty(), "and nothing is selected once everything goes");
  auto zed = ui::TableGeometry::of(*carrierTree.find("files")).row(3);
  carrierTree.press(zed.x + 40, zed.y + 9);
  carrierTree.hover(zed.x + 60, zed.y + 9);
  auto out = carrierTree.takeDrag();
  check(out && out->label == "zed" && out->icon == ui::Icon::Folder &&
            out->actions == (kDragCopy | kDragMove | kDragLink) &&
            out->items[0].data == std::string("copy\0/Home/zed", 14),
        "a row dragged out of the table carries its entry");

  // Several entries selected: kept by path as their folders are listed again, given to what acts
  // on them without what is within a selected folder, and dragged together.
  files::Browser many(
      {.load = [&](std::string path, uint64_t request) { asked.emplace_back(path, request); },
       .outline = true,
       .multiple = true,
       .drag = true});
  auto listMany = [&](std::vector<files::Entry> listed) {
    auto [path, request] = asked.back();
    many.listed(request, {files::Listing::Status::Listed, std::move(listed)});
  };
  many.go("/Home");
  listMany(entries);
  many.disclose("/Home/Alpha", true);
  listMany({{"inner", true, 0, 1}, {"b.txt", false, 1, 1}});
  many.selectPaths({"/Home/Alpha", "/Home/Alpha/b.txt", "/Home/beta.txt"}, "/Home/beta.txt");
  check(many.selection() && many.selection()->path == "/Home/beta.txt" &&
            many.selectedItems().size() == 3 &&
            many.selectedPaths() == std::vector<std::string>{"/Home/Alpha", "/Home/beta.txt"},
        "what is within a selected folder goes with it");
  check(many.status().find("3 selected") != std::string::npos,
        "the status line counts what is selected");
  many.refresh("/Home");
  listMany(entries);
  check(many.selectedItems().size() == 3 && many.selection()->path == "/Home/beta.txt",
        "listing the folder again keeps what is selected");
  ui::Tree insideTree;
  ui::Lifetime insideOwner;
  insideTree.update(many.view("browser", insideOwner));
  insideTree.layout(400, 300, 0);
  // Alpha, inner, b.txt, zed, .hidden, alpha.txt, beta.txt, Gamma.txt.
  many.selectPaths({"/Home/Alpha", "/Home/Alpha/b.txt"}, "/Home/Alpha");
  insideTree.update(many.view("browser", insideOwner));
  auto inside = ui::TableGeometry::of(*insideTree.find("files")).row(2);
  insideTree.press(inside.x + 40, inside.y + 9);
  insideTree.hover(inside.x + 60, inside.y + 9);
  auto within = insideTree.takeDrag();
  check(within && within->label == "Alpha" && within->files.size() == 1 &&
            within->files[0].path == "/Home/Alpha",
        "dragging an entry within a folder also selected drags the folder");
  insideTree.dragEnded();
  many.selectPaths({"/Home/Alpha", "/Home/Alpha/b.txt", "/Home/beta.txt"}, "/Home/beta.txt");
  many.disclose("/Home/Alpha", false);
  check(many.selectedItems().size() == 2 && many.selection()->path == "/Home/beta.txt",
        "hiding a folder's contents leaves out what was selected among them");
  ui::Tree manyTree;
  ui::Lifetime manyOwner;
  manyTree.update(many.view("browser", manyOwner));
  manyTree.layout(400, 300, 0);
  // Alpha, zed, .hidden, alpha.txt, beta.txt, Gamma.txt.
  auto beta = ui::TableGeometry::of(*manyTree.find("files")).row(4);
  manyTree.press(beta.x + 40, beta.y + 9);
  manyTree.hover(beta.x + 60, beta.y + 9);
  out = manyTree.takeDrag();
  check(out && out->label == "2 items" && out->files.size() == 2 &&
            out->items[0].data == std::string("copy\0/Home/Alpha\0/Home/beta.txt", 31),
        "a selected row dragged out carries every selected entry");
  manyTree.dragEnded();
  check(files::dragItems({"/Home/beta.txt"}, window::kMaximumClipboardBytes).size() == 1,
        "what does not fit beside the files is left out");
  check(
      files::clipboardItems({false, std::vector<std::string>(2000, "/Home/a rather long name.txt")})
              .size() == 2,
      "the paths' text is kept beside thousands of files, which fit a pageset");

  // The dialogs.
  std::vector<std::string> chosen;
  int canceled = 0;
  asked.clear();
  files::FileDialog dialog(
      {.load = [&](std::string path, uint64_t request) { asked.emplace_back(path, request); }});
  auto reply = [&](files::Listing::Status status, std::vector<files::Entry> listed = {}) {
    auto [path, request] = asked.back();
    dialog.browser().listed(request, {status, std::move(listed)});
    return path;
  };
  dialog.show({.mode = files::FileDialog::Mode::Open,
               .path = "/Pictures/missing.png",
               .filters = {pictures},
               .chosen = [&](std::string path) { chosen.push_back(path); },
               .canceled = [&] { ++canceled; }});
  check(reply(files::Listing::Status::NotFound) == "/Pictures/missing.png" &&
            reply(files::Listing::Status::Listed, entries) == "/Home",
        "a dialog whose path cannot be listed starts at home");
  check(dialog.browser().shown().size() == 2,
        "a filter shows folders and only the files it matches");
  ui::Tree dialogTree;
  check(dialogTree.update(dialog.popup().content), "the dialog declares");
  dialog.name("nothing.png");
  dialog.accept();
  check(chosen.empty() && !dialog.message().empty(), "Open refuses a name not in the folder");
  dialog.name("Alpha");
  dialog.accept();
  check(asked.back().first == "/Home/Alpha" && dialog.name().empty(),
        "a folder's name opens the folder");
  reply(files::Listing::Status::Listed, {{"photo.JPG", false, 1, 1}, {"notes", false, 1, 1}});
  dialog.browser().select("photo.JPG");
  dialog.browser().open();
  check(chosen == std::vector<std::string>{"/Home/Alpha/photo.JPG"} && !dialog.shown(),
        "opening a file chooses it and closes the dialog");

  // Its browser is an outline, where a name is taken in the folder holding the selection.
  dialog.show({.mode = files::FileDialog::Mode::Open,
               .path = "/Home",
               .chosen = [&](std::string path) { chosen.push_back(path); }});
  reply(files::Listing::Status::Listed, entries);
  dialog.browser().disclose("/Home/Alpha", true);
  reply(files::Listing::Status::Listed, {{"inner.txt", false, 1, 1}});
  check(dialog.browser().shown().size() == entries.size() + 1 && dialog.where() == "/Home",
        "a dialog's folders open beneath them");
  dialog.browser().selectPath("/Home/Alpha/inner.txt");
  dialog.name("beta.txt");
  dialog.accept();
  check(dialog.where() == "/Home/Alpha" && dialog.shown() &&
            dialog.message() == "beta.txt is not in Alpha.",
        "a name is not taken in the folder holding the selection");
  dialog.name("inner.txt");
  dialog.accept();
  check(chosen.back() == "/Home/Alpha/inner.txt" && !dialog.shown(),
        "a file in a folder opened beneath the one shown was not chosen there");

  // A secondary press on a file opens a menu whose first item chooses it, as double-clicking does.
  // Showing the dialog again closed the folder opened in it.
  dialog.show({.mode = files::FileDialog::Mode::Open,
               .path = "/Home",
               .chosen = [&](std::string path) { chosen.push_back(path); }});
  reply(files::Listing::Status::Listed, entries);
  ui::Tree menuTree;
  menuTree.update(dialog.popup().content);
  menuTree.layout(files::FileDialog::kWidth, files::FileDialog::kHeight, 0);
  // Alpha, zed, .hidden, alpha.txt, beta.txt, Gamma.txt.
  auto alphaRow = ui::TableGeometry::of(*menuTree.find("files")).row(3);
  check(dialog.browser().opened().empty() && menuTree.context(alphaRow.x + 40, alphaRow.y + 9) &&
            ui::names(menuTree.overlay(), "files") && dialog.browser().selection() &&
            dialog.browser().selection()->name == "alpha.txt",
        "a secondary press on a dialog's row selects it and opens a menu");
  menuTree.key(ui::Key::Down);
  menuTree.key(ui::Key::Enter);
  check(chosen.back() == "/Home/alpha.txt" && !dialog.shown(), "the menu's Open chose nothing");

  dialog.show({.mode = files::FileDialog::Mode::Save,
               .path = "/Home",
               .name = "beta.txt",
               .chosen = [&](std::string path) { chosen.push_back(path); },
               .canceled = [&] { ++canceled; }});
  reply(files::Listing::Status::Listed, entries);
  auto choices = chosen.size();
  dialog.accept();
  check(dialog.confirming() && dialog.shown() && chosen.size() == choices,
        "saving over a file asks first");
  check(dialogTree.update(dialog.popup().content) && dialog.popup().content.popups.size() == 1,
        "the question is a dialog of the dialog");
  dialog.replace();
  check(chosen.back() == "/Home/beta.txt" && !dialog.shown(),
        "agreeing replaces the file, the name the request gave and not one selected before");
  dialog.show({.mode = files::FileDialog::Mode::Save,
               .path = "/Home",
               .name = "new.txt",
               .chosen = [&](std::string path) { chosen.push_back(path); },
               .canceled = [&] { ++canceled; }});
  reply(files::Listing::Status::Listed, entries);
  dialog.accept();
  check(chosen.back() == "/Home/new.txt" && !dialog.confirming(), "a new name saves at once");
  dialog.show({.chosen = [&](std::string path) { chosen.push_back(path); },
               .canceled = [&] { ++canceled; }});
  dialog.cancel();
  check(canceled == 1 && !dialog.shown(), "Cancel closes without a choice");

  // Choose Folder: only folders shown; the folder shown chosen with no name, one named in it
  // otherwise, and going into a folder forgets the name; the request's check refuses.
  auto showFolders = [&] {
    dialog.show({.mode = files::FileDialog::Mode::Folder,
                 .path = "/Home",
                 .note = "Player will see everything in the folder you choose.",
                 .chosen = [&](std::string path) { chosen.push_back(path); },
                 .check =
                     [](const std::string &path) {
                       return files::FileDialog::Check{path == "/Home/zed" ? "Not that one." : ""};
                     }});
    reply(files::Listing::Status::Listed, entries);
  };
  showFolders();
  check(!files::Filter{"Folders", {}, true}.matches("x") && dialog.browser().shown().size() == 2 &&
            dialog.title() == "Choose Folder",
        "a Choose Folder dialog shows files, or is not named so");
  check(dialogTree.update(dialog.popup().content), "a Choose Folder dialog declares");
  dialog.accept();
  check(chosen.back() == "/Home" && !dialog.shown(), "Choose without a name chose another folder");
  showFolders();
  dialog.name("beta.txt");
  dialog.accept();
  check(dialog.shown() && !dialog.message().empty(), "a file's name was chosen as a folder");
  dialog.name("zed");
  dialog.accept();
  check(dialog.shown() && dialog.message() == "Not that one.", "a refused folder was chosen");
  dialog.name("Alpha");
  dialog.browser().select("Alpha");
  dialog.browser().open();
  reply(files::Listing::Status::Listed, {});
  check(asked.back().first == "/Home/Alpha" && dialog.name().empty(),
        "going into a folder kept the name chosen before");
  dialog.accept();
  check(chosen.back() == "/Home/Alpha" && !dialog.shown(), "the folder gone into was not chosen");
}

// The window previewing a browser's selection: Preview opening and closing it while the table has
// focus, each file asked to be decoded at the window's pixels and the answer shown, a picture with
// its size and format, text with its lines, and anything else as a page with its name and size, a
// folder or nothing selected likewise, the selection followed while it is open, superseded answers
// ignored and decoding, or playing, stopped when it is not wanted; and the window sized to what it
// shows, a picture a pixel to a device pixel and text whole, held to the screen. Decoding itself is
// the suite's usePreviews.
// The info window: what it asks for and says of one file, a folder, several entries and the folder
// shown, following the selection, and a checksum asked for, canceled and copied.
void informing() {
  namespace files = ui::files;
  std::vector<std::pair<std::vector<std::string>, uint64_t>> looks;
  std::vector<std::pair<std::string, uint64_t>> digests;
  std::vector<std::string> copied;
  int stops = 0;
  files::InfoWindow window(
      {.look = [&](std::vector<std::string> paths,
                   uint64_t request) { looks.emplace_back(std::move(paths), request); },
       .digest = [&](std::string path,
                     uint64_t request) { digests.emplace_back(std::move(path), request); },
       .stop = [&] { ++stops; },
       .copy = [&](std::string text) { copied.push_back(std::move(text)); }});
  std::pair<std::string, uint64_t> listing;
  files::Browser browser(
      {.load = [&](std::string path, uint64_t request) { listing = {std::move(path), request}; },
       .multiple = true});
  browser.go("/Pictures");
  std::vector<files::Entry> entries{{"photo.png", false, 5000, 1760000000, 5000, "PNG picture"},
                                    {"Album", true, 0, 0, 0, "Folder"}};
  browser.listed(listing.second, {files::Listing::Status::Listed, entries});

  ui::Lifetime owner;
  ui::Tree tree;
  tree.measure([](std::string_view text) { return static_cast<float>(text.size() * 7); });
  auto show = [&] {
    auto popup = window.popup(owner);
    check(popup.modeless && tree.update(popup.content), "the info window declares");
    ui::Room room{1600, 1000, 1, {8, 16}};
    room.tall = [&](float width) { return tree.tall(popup.content, width); };
    auto size = popup.fit(room);
    tree.layout(size.width, size.height);
  };
  auto says = [&](std::string_view key) {
    const auto *found = tree.find(key);
    return found ? found->element.label : std::string("(none)");
  };
  auto press = [&](std::string_view key) {
    const auto *found = tree.find(key);
    check(found, "the info window has the button");
    if (found) {
      found->element.action.invoke();
    }
    show();
  };

  // With nothing selected it is about the folder shown.
  auto command = window.command(browser);
  check(command.enabled && !command.checked.value_or(true), "Info opens the window");
  command.run();
  check(window.shown() && window.command(browser).checked.value_or(false) && looks.size() == 1 &&
            looks[0].first == std::vector<std::string>{"/Pictures"},
        "on the folder shown");
  show();
  check(says("name") == "Pictures" && says("type") == "Folder" && says("where-value") == "/" &&
            says("size-value").empty(),
        "whose size is not known at first");
  window.measured(looks[0].second, {.files = 1, .bytes = 2048});
  show();
  check(says("size-value") == "2.0 KB\u2026" && says("contents-value") == "1 file, 0 folders",
        "then as far as it was counted");
  window.measured(
      looks[0].second,
      {.files = 1200, .folders = 1, .bytes = 2048, .allocated = 1024, .unread = 2, .done = true});
  window.described(looks[0].second,
                   {.there = true, .folder = true, .mode = 0755, .writable = true});
  show();
  check(says("size-value") == "2.0 KB (2,048 bytes), 1.0 KB on disk" &&
            says("contents-value") == "1,200 files, 1 folder" &&
            says("unread") == "2 folders could not be read.",
        "and then whole");
  check(says("permissions-value") == "Read and write (rwxr-xr-x)" && !tree.find("modified") &&
            !tree.find("checksum"),
        "with what may be done with it, and no time where none is known");
  window.described(looks[0].second, {.there = true, .folder = true, .target = "/Home"});
  show();
  check(says("target-value") == "/Home" && !tree.find("size") && !tree.find("contents"),
        "and a link to a folder is not measured");

  // One file, whose checksum is only calculated when asked for.
  browser.select("photo.png");
  window.follow(browser);
  check(looks.size() == 2 && looks[1].first == std::vector<std::string>{"/Pictures/photo.png"},
        "it follows the selection");
  window.follow(browser);
  window.measured(looks[0].second, {.files = 9, .done = true});
  check(looks.size() == 2, "and not what stayed as it was");
  window.described(
      looks[1].second,
      {.there = true, .size = 5000, .allocated = 8192, .modified = 1760000000, .mode = 04555});
  show();
  check(says("type") == "PNG picture" && says("size-value") == "4.9 KB (5,000 bytes)" &&
            says("permissions-value") == "Read and run (r-sr-xr-x)" && !tree.find("contents") &&
            tree.find("modified"),
        "a file says its own size");
  press("checksum/calculate");
  check(digests.size() == 1 && digests[0].first == "/Pictures/photo.png",
        "a checksum is asked for");
  window.digested(digests[0].second, {.bytes = 2500});
  show();
  check(tree.find("checksum/far") && tree.find("checksum/cancel"), "and says how far it has come");
  auto before = stops;
  press("checksum/cancel");
  press("checksum/calculate");
  window.digested(digests[0].second, {.done = true});
  show();
  check(stops == before + 1 && tree.find("checksum/cancel"),
        "one canceled says nothing about the next");
  const std::string sum(64, 'a');
  window.digested(digests[1].second, {.bytes = 5000, .sha256 = sum, .done = true});
  show();
  check(says("checksum/digest") == sum, "the checksum shows");
  press("checksum/copy");
  check(copied == std::vector<std::string>{sum}, "and is copied");
  entries[0].modified += 10;
  browser.reload();
  browser.listed(listing.second, {files::Listing::Status::Listed, entries});
  window.follow(browser);
  show();
  check(looks.size() == 3 && !tree.find("checksum/digest"), "a file changed is looked at again");
  window.described(looks[2].second, {.target = "/gone"});
  show();
  check(says("target-value") == "/gone" && says("gone") == "What it links to is not there.",
        "a link that leads nowhere says so");

  // Several are counted together, the folders among them too.
  browser.reveal({"/Pictures/photo.png", "/Pictures/Album"});
  window.follow(browser);
  show();
  check(looks.size() == 4 && looks[3].first.size() == 2 && says("name") == "2 items" &&
            !tree.find("type") && says("where-value") == "/Pictures",
        "several are counted together");
  window.measured(looks[3].second,
                  {.files = 3, .folders = 1, .bytes = 1, .allocated = 4096, .done = true});
  show();
  check(says("contents-value") == "3 files, 2 folders" && says("size-value") == "1 byte" &&
            !tree.find("permissions"),
        "the folders selected among them");
  auto closing = stops;
  window.close();
  window.follow(browser);
  check(!window.shown() && stops == closing + 1 && looks.size() == 4,
        "closed, it asks for nothing");
}

void previewing() {
  namespace files = ui::files;
  struct Asked {
    std::string path;
    files::Decoding decoding;
    uint64_t request = 0;
  };
  std::vector<Asked> asked;
  int stopped = 0;
  std::vector<std::pair<uint64_t, files::Asking>> askings;
  files::PreviewWindow window(
      {.decode = [&](std::string path, files::Decoding decoding,
                     uint64_t request) { asked.push_back({std::move(path), decoding, request}); },
       .stop = [&] { ++stopped; },
       .ask = [&](uint64_t request,
                  files::Asking asking) { askings.emplace_back(request, asking); }});

  std::vector<std::pair<std::string, uint64_t>> listing;
  files::Browser browser(
      {.load = [&](std::string path, uint64_t request) { listing.emplace_back(path, request); }});
  browser.go("/Pictures");
  browser.listed(listing.back().second, {files::Listing::Status::Listed,
                                         {{"photo.png", false, 1536, 1760000000},
                                          {"notes.txt", false, 12, 0, 4096},
                                          {"Album", true, 0, 0}}});

  ui::Lifetime owner;
  // A screen with room for a window 1600 by 1000, at the unit scale.
  ui::Room room{1600, 1000, 1, {8, 16}};
  // What the window declares, laid out as its host would, at the size it asks for, or the size a
  // person gave it.
  auto declared = [&](ui::Tree &tree) {
    auto popup = window.popup(owner);
    auto size = popup.fit(room);
    if (room.resized) {
      size = room.given;
    }
    tree.update(std::move(popup.content));
    tree.scale(room.scale);
    tree.layout(size.width, size.height, 0);
    return popup;
  };
  auto sized = [&](float width, float height) {
    auto size = window.size(room);
    if (size.width != width || size.height != height) {
      std::fprintf(stderr, "  sized %g by %g, not %g by %g\n", size.width, size.height, width,
                   height);
    }
    return size.width == width && size.height == height;
  };
  auto text = [](const ui::Tree &tree, std::string_view key) {
    const auto *node = tree.find(key);
    return node ? node->element.label : std::string("(none)");
  };

  auto command = window.command(browser, true);
  check(command.chord.text() == "Space" && !command.enabled && command.checked == false,
        "Preview is on Space, and waits for a selection");
  browser.select("photo.png");
  command = window.command(browser, true);
  check(command.enabled && !window.command(browser, false).enabled,
        "with one, it is there while the table has focus");
  command.run();
  check(window.shown() && asked.size() == 1 && asked[0].path == "/Pictures/photo.png" &&
            asked[0].decoding.width == 0 && asked[0].decoding.height == 0 &&
            !asked[0].decoding.fill && !asked[0].decoding.settle,
        "it opens and asks for the selected file at as many pixels as the screen has");

  check(!window.ready(), "its window waits to open until it has something to show");

  SkBitmap pixels;
  pixels.allocN32Pixels(800, 400);
  pixels.eraseColor(SK_ColorRED);
  pixels.setImmutable();
  window.pane().decoded(asked[0].request,
                        {files::Preview::Status::Decoded, "PNG", 1600, 800, pixels.asImage()});
  check(window.ready(), "and then opens");
  ui::Tree tree;
  auto popup = declared(tree);
  check(popup.kind == ui::PopupKind::Dialog && popup.modeless && popup.title == "photo.png" &&
            popup.fit,
        "it is a modeless dialog named for the file, sized to what it shows");
  const auto *picture = tree.find("picture");
  check(picture && picture->bounds.width == 800 && picture->bounds.height == 400 &&
            sized(800, 400 + ui::kStatusBarHeight),
        "the picture is shown a pixel to a device pixel, the window as large as it");
  check(text(tree, "about") == "1,600 × 800 PNG, 1.5 KB",
        "and the status line gives its size, format and length");
  room.scale = 2;
  check(sized(400, 200 + ui::kStatusBarHeight), "on a display at twice the scale, half as large");
  room = {500, 300, 1, {8, 16}};
  check(sized(500, 250 + ui::kStatusBarHeight),
        "and on a smaller screen made smaller to fit, keeping its proportions");
  room = {1600, 1000, 1, {8, 16}};
  declared(tree);

  browser.select("notes.txt");
  window.follow(browser.selection());
  check(asked.size() == 2 && asked[1].path == "/Pictures/notes.txt" &&
            window.title() == "notes.txt",
        "it follows the selection");
  window.pane().decoded(asked[0].request,
                        {files::Preview::Status::Decoded, "PNG", 640, 320, pixels.asImage()});
  declared(tree);
  check(window.ready() && !tree.find("picture") && !tree.find("name") &&
            sized(800, 400 + ui::kStatusBarHeight),
        "an earlier answer is ignored, and the window shows nothing at its size meanwhile");
  window.pane().decoded(asked[1].request, {files::Preview::Status::Unknown});
  declared(tree);
  check(text(tree, "name") == "notes.txt" && text(tree, "kind") == "12 bytes" &&
            !tree.find("why") &&
            sized(files::PreviewWindow::kCardWidth, files::PreviewWindow::kCardHeight),
        "a file that is no picture and no text shows its page");

  ui::editor::Options plain;
  plain.statusLine = false;
  // Text is shown whole where it fits: two lines, the longer 23 columns, and the empty one after
  // the final newline, in an editor's frame.
  browser.go("/Pictures");
  browser.listed(listing.back().second, {files::Listing::Status::Listed,
                                         {{"photo.png", false, 1536, 1760000000},
                                          {"notes.txt", false, 40, 1, 4096},
                                          {"Album", true, 0, 0}}});
  browser.select("notes.txt");
  window.follow(browser.selection());
  window.pane().decoded(asked.back().request, {.status = files::Preview::Status::Decoded,
                                               .format = "Text",
                                               .text = "First line\nsecond, which is longer\n"});
  declared(tree);
  const auto *shown = tree.find("text");
  check(shown && ui::editor::Editor::options(*shown).readOnly &&
            text(tree, "about") == "Text, 2 lines, 40 bytes" &&
            sized(std::ceil(ui::editor::room(23, 3, 3, plain, room.cell).width + 1),
                  ui::editor::room(23, 3, 3, plain, room.cell).height + ui::kStatusBarHeight),
        "text is shown to read, with its lines and length");
  std::string wide;
  for (int line = 0; line < 30; ++line) {
    wide += std::string(150, 'x') + "\n";
  }
  auto across = ui::editor::room(150, 1, 31, plain, room.cell).width;
  auto down = ui::editor::room(150, 31, 31, plain, room.cell).height;
  browser.go("/Pictures");
  browser.listed(listing.back().second, {files::Listing::Status::Listed,
                                         {{"photo.png", false, 1536, 1760000000},
                                          {"notes.txt", false, 4530, 2, 8192},
                                          {"Album", true, 0, 0}}});
  browser.select("notes.txt");
  window.follow(browser.selection());
  window.pane().decoded(
      asked.back().request,
      {.status = files::Preview::Status::Decoded, .format = "Text", .text = wide, .partial = true});
  declared(tree);
  check(text(tree, "about") == "Text, the first 30 lines of 4.4 KB" &&
            sized(std::ceil(across + 1), down + ui::kStatusBarHeight),
        "longer text is shown whole where the screen has room, and says when it is only the start");
  room.width = 600;
  room.height = 300;
  check(sized(600, 300), "and is held to the screen, to scroll and wrap, where it has none");
  room = {1600, 1000, 1, {8, 16}};

  // An animation's frames are shown in its first's place as they come, until another file is.
  browser.select("photo.png");
  window.follow(browser.selection());
  auto animation = asked.back().request;
  SkBitmap first, second;
  first.allocN32Pixels(80, 40);
  first.eraseColor(SK_ColorRED);
  first.setImmutable();
  second.allocN32Pixels(80, 40);
  second.eraseColor(SK_ColorBLUE);
  second.setImmutable();
  window.pane().decoded(animation, {.status = files::Preview::Status::Decoded,
                                    .format = "GIF",
                                    .width = 80,
                                    .height = 40,
                                    .image = first.asImage(),
                                    .kind = files::Preview::Kind::Animation});
  declared(tree);
  check(text(tree, "about") == "80 × 40 GIF, animated, 1.5 KB", "an animation says it is one");
  auto secondFrame = second.asImage();
  window.pane().frame(animation, secondFrame);
  check(window.pane().preview().image == secondFrame && sized(80, 40 + ui::kStatusBarHeight),
        "and shows each frame in place of the last, at the same size");
  browser.select("notes.txt");
  window.follow(browser.selection());
  window.pane().frame(animation, first.asImage());
  check(!window.pane().preview().image, "a frame of a file no longer shown is ignored");

  // A document shows a page at a time, with buttons asking for the one before it and after it.
  browser.select("photo.png");
  window.follow(browser.selection());
  auto document = asked.back().request;
  window.pane().decoded(document, {.status = files::Preview::Status::Decoded,
                                   .format = "PDF",
                                   .width = 612,
                                   .height = 792,
                                   .image = first.asImage(),
                                   .kind = files::Preview::Kind::Document,
                                   .pages = 3});
  declared(tree);
  check(text(tree, "about") == "Page 1 of 3, PDF, 1.5 KB" && tree.find("next") &&
            !tree.find("previous")->element.enabled && tree.find("next")->element.enabled,
        "a document says which of its pages it shows, and can go only forward from the first");
  window.pane().turn(1);
  window.pane().turn(1);
  declared(tree);
  check(askings.size() == 2 && askings[1].first == document &&
            askings[1].second.kind == files::Asking::Kind::Page && askings[1].second.page == 2 &&
            text(tree, "about") == "Page 3 of 3, PDF, 1.5 KB" &&
            !tree.find("next")->element.enabled,
        "the next page is asked for, from the one asked for last");
  window.pane().paged(document, 1, second.asImage());
  check(window.pane().preview().page == 0, "a page asked for before the last is not shown");
  auto third = second.asImage();
  window.pane().paged(document, 2, third);
  check(window.pane().preview().page == 2 && window.pane().preview().image == third,
        "the last one asked for is");
  window.pane().turn(1);
  check(askings.size() == 2, "and there is none after the last");
  browser.select("notes.txt");
  window.follow(browser.selection());

  // A recording shows what its tags say, a button playing and pausing it, and where it has got to.
  browser.select("photo.png");
  window.follow(browser.selection());
  auto recording = asked.back().request;
  window.pane().decoded(recording, {.status = files::Preview::Status::Decoded,
                                    .format = "MP3",
                                    .kind = files::Preview::Kind::Sound,
                                    .title = "A Song",
                                    .artist = "Someone",
                                    .album = "Somewhere",
                                    .length = 245000});
  window.pane().played(recording, {.position = 65000, .playing = true});
  declared(tree);
  check(text(tree, "name") == "A Song" && text(tree, "by") == "Someone — Somewhere" &&
            text(tree, "about") == "MP3, 4:05, 1.5 KB" && text(tree, "time") == "1:05 / 4:05" &&
            text(tree, "play") == "Pause" && tree.find("position"),
        "a recording shows its tags, its length, where it has got to and a button pausing it");
  auto asks = askings.size();
  window.pane().playOrPause();
  declared(tree);
  check(askings.size() == asks + 1 && askings.back().second.kind == files::Asking::Kind::Pause &&
            text(tree, "play") == "Play",
        "which asks for it to pause, and then offers to play it");
  window.pane().played(recording, {.unavailable = true});
  declared(tree);
  window.pane().played(recording, {.position = 0});
  declared(tree);
  check(text(tree, "why") == "There is no sound output to play it on." && !tree.find("play"),
        "one that cannot play says why, until it plays");
  browser.select("notes.txt");
  window.follow(browser.selection());

  // An archive lists its entries in a table, under its format and how many there are.
  browser.select("photo.png");
  window.follow(browser.selection());
  window.pane().decoded(asked.back().request,
                        {.status = files::Preview::Status::Decoded,
                         .format = "tar archive, gzip",
                         .partial = true,
                         .kind = files::Preview::Kind::Listing,
                         .entries = {{"docs/", true, std::nullopt, 1700000000},
                                     {"docs/readme.txt", false, 2048, 1700000000}}});
  declared(tree);
  check(text(tree, "about") == "tar archive, gzip, the first 2 items, 1.5 KB" &&
            tree.find("entries") && sized(560, 26 + 3 * 18 + ui::kStatusBarHeight),
        "an archive lists its entries, and says when they are only the first");
  browser.select("notes.txt");
  window.follow(browser.selection());

  // A document shows the picture it carries under its title and kind, or, carrying none, its kind.
  browser.select("photo.png");
  window.follow(browser.selection());
  window.pane().decoded(asked.back().request, {.status = files::Preview::Status::Decoded,
                                               .format = "Word document",
                                               .width = 80,
                                               .height = 40,
                                               .image = first.asImage(),
                                               .kind = files::Preview::Kind::Carried,
                                               .title = "Report"});
  declared(tree);
  check(text(tree, "about") == "Report, Word document, 1.5 KB",
        "a document's picture is named by its title and kind");
  browser.select("notes.txt");
  window.follow(browser.selection());
  window.pane().decoded(asked.back().request,
                        {.status = files::Preview::Status::Unknown, .format = "Excel workbook"});
  declared(tree);
  check(text(tree, "kind") == "Excel workbook, 4.4 KB", "one carrying none says what it is");

  auto count = asked.size();
  window.follow(browser.selection());
  check(asked.size() == count, "the same file, unchanged, is not asked for again");

  browser.select("photo.png");
  window.follow(browser.selection());
  window.pane().decoded(asked.back().request,
                        {files::Preview::Status::TooLarge, "PNG", 90000, 90000});
  declared(tree);
  check(text(tree, "why") == "This picture is too large to preview.",
        "a picture that could not be decoded says why");

  browser.select("Album");
  window.follow(browser.selection());
  window.follow(nullptr);
  auto before = stopped;
  browser.select("notes.txt");
  window.follow(browser.selection());
  browser.select("Album");
  window.follow(browser.selection());
  declared(tree);
  check(stopped == before + 1 && asked.back().path == "/Pictures/notes.txt" &&
            text(tree, "kind") == "Folder",
        "a folder is shown without decoding, stopping the decode it replaces");
  window.follow(nullptr);
  declared(tree);
  check(window.title() == "Preview" && text(tree, "nothing") == "Nothing is selected.",
        "and nothing selected says so");

  browser.select("notes.txt");
  window.follow(browser.selection());
  files::Preview played;
  played.status = files::Preview::Status::Decoded;
  played.kind = files::Preview::Kind::Sound;
  played.format = "WAV";
  window.pane().decoded(asked.back().request, std::move(played));
  command = window.command(browser, false);
  check(command.enabled && command.checked == true, "while it is open, Preview closes it");
  before = stopped;
  command.run();
  check(!window.shown() && !window.pane().item(), "and closes it");
  check(stopped == before + 1, "stopping the helper kept for what it showed, which may be playing");

  // Once a person resizes it, files are decoded for the size they gave it, and what is shown again
  // where that would show it better, once they stop.
  browser.select("photo.png");
  window.show(browser.selection());
  window.pane().decoded(asked.back().request,
                        {files::Preview::Status::Decoded, "PNG", 1600, 800, pixels.asImage()});
  declared(tree);
  count = asked.size();
  room.resized = true;
  room.given = {1200, 600 + ui::kStatusBarHeight};
  declared(tree);
  check(asked.size() == count + 1 && asked.back().path == "/Pictures/photo.png" &&
            asked.back().decoding.width == 1200 && asked.back().decoding.height == 600 &&
            asked.back().decoding.fill && asked.back().decoding.settle,
        "made larger than the picture was decoded, it asks for it again at that size");
  check(window.pane().preview().image && window.pane().preview().image->width() == 800 &&
            tree.find("picture"),
        "showing what it has meanwhile");
  room.given = {1400, 700 + ui::kStatusBarHeight};
  declared(tree);
  auto settled = asked.back().request;
  check(asked.size() == count + 2 && !window.pane().wants(asked[count].request) &&
            window.pane().wants(settled),
        "each step of a resize supersedes the last");
  SkBitmap larger;
  larger.allocN32Pixels(1400, 700);
  larger.eraseColor(SK_ColorRED);
  larger.setImmutable();
  window.pane().decoded(settled,
                        {files::Preview::Status::Decoded, "PNG", 1600, 800, larger.asImage()});
  room.given = {1000, 500 + ui::kStatusBarHeight};
  declared(tree);
  check(window.pane().preview().image->width() == 1400 && asked.size() == count + 2,
        "made smaller, a picture is not decoded again");
  room.given = {2000, 1000 + ui::kStatusBarHeight};
  declared(tree);
  check(asked.size() == count + 3, "made larger still, it is");
  window.pane().decoded(asked.back().request,
                        {files::Preview::Status::Decoded, "PNG", 1600, 800, pixels.asImage()});
  declared(tree);
  check(asked.size() == count + 3, "but never past its own size");

  browser.select("notes.txt");
  window.follow(browser.selection());
  browser.select("photo.png");
  window.follow(browser.selection());
  check(asked.back().decoding.width == 2000 && asked.back().decoding.height == 1000 &&
            asked.back().decoding.fill && !asked.back().decoding.settle,
        "another file is decoded for the size given, at once");

  // A document's page is drawn again at each size, staying on its page.
  auto paged = asked.back().request;
  SkBitmap page;
  page.allocN32Pixels(1000, 1000);
  page.eraseColor(SK_ColorWHITE);
  page.setImmutable();
  window.pane().decoded(paged, {.status = files::Preview::Status::Decoded,
                                .format = "PDF",
                                .width = 612,
                                .height = 612,
                                .image = page.asImage(),
                                .scalable = true,
                                .kind = files::Preview::Kind::Document,
                                .pages = 3});
  window.pane().turn(1);
  window.pane().paged(paged, 1, page.asImage());
  count = asked.size();
  room.given = {800, 800 + ui::kStatusBarHeight};
  declared(tree);
  check(asked.size() == count + 1 && asked.back().decoding.page == 1 &&
            asked.back().decoding.width == 800 && asked.back().decoding.fill,
        "a page made smaller is drawn again at that size, on the page shown");
  auto turnings = askings.size();
  window.pane().turn(1);
  check(askings.size() == turnings && asked.size() == count + 2 &&
            asked.back().decoding.page == 2 && !asked.back().decoding.settle,
        "a page turned to meanwhile is the one drawn again");
  window.pane().decoded(asked.back().request, {.status = files::Preview::Status::Failed});
  check(window.pane().preview().image && window.pane().preview().page == 1,
        "and if that fails, what was shown stays");

  window.close();
  room = {1600, 1000, 1, {8, 16}};
  window.show(browser.selection());
  check(asked.back().decoding.width == 0 && !asked.back().decoding.fill,
        "closed and opened again, it decodes for the screen once more");
  window.close();

  files::PreviewWindow without({});
  without.show(browser.selection());
  check(!without.available() && !without.shown() && !without.command(browser, true).enabled,
        "a window no one decodes for never opens");
}

// A pane shown as a viewer shows it, at the size its window gives it: each file decoded for the
// pane's pixels but for its status line, or all of them when bare, and decoded again as either
// changes; and a film sought through as its slider does.
void previewPaneGiven() {
  namespace files = ui::files;
  std::vector<std::pair<files::Decoding, uint64_t>> asked;
  std::vector<files::Asking> askings;
  files::PreviewPane pane(
      {.decode = [&](std::string, files::Decoding decoding,
                     uint64_t request) { asked.emplace_back(decoding, request); },
       .ask = [&](uint64_t, files::Asking asking) { askings.push_back(asking); }});
  pane.give({800, 600 + ui::kStatusBarHeight}, 2, 0);
  files::Item photo;
  photo.name = "photo.png";
  photo.path = "/Pictures/photo.png";
  pane.show(&photo);
  check(asked.size() == 1 && asked[0].first.width == 1600 && asked[0].first.height == 1200 &&
            asked[0].first.fill && !asked[0].first.settle,
        "a pane given a size decodes for its pixels but for the status line");
  // A tall picture, which the pane's height limits.
  SkBitmap pixels;
  pixels.allocN32Pixels(600, 1200);
  pixels.eraseColor(SK_ColorRED);
  pixels.setImmutable();
  pane.decoded(asked[0].second,
               {files::Preview::Status::Decoded, "PNG", 1600, 3200, pixels.asImage()});
  ui::Lifetime owner;
  ui::Tree tree;
  auto lay = [&](float width, float height) {
    tree.update(pane.view(owner));
    tree.scale(2);
    tree.layout(width, height, 0);
  };
  lay(800, 600 + ui::kStatusBarHeight);
  const auto *picture = tree.find("picture");
  check(picture && picture->bounds.width == 800 && picture->bounds.height == 600 &&
            tree.find("about"),
        "and shows the picture filling the room above its status line");
  pane.bare(true);
  lay(800, 600 + ui::kStatusBarHeight);
  check(!tree.find("about") && asked.size() == 2 && asked[1].first.height == 1244 &&
            asked[1].first.settle,
        "bare, it has no status line, and decodes for the room it leaves");
  pane.give({1000, 700}, 2, 0);
  check(asked.size() == 3 && asked[2].first.width == 2000 && asked[2].first.height == 1400 &&
            pane.wants(asked[2].second) && !pane.wants(asked[1].second),
        "given another size, it decodes for that, superseding the decode before");

  files::Item film;
  film.name = "film.mp4";
  film.path = "/Videos/film.mp4";
  pane.show(&film);
  pane.decoded(asked.back().second, {.status = files::Preview::Status::Decoded,
                                     .format = "MP4, H.264",
                                     .width = 1600,
                                     .height = 800,
                                     .image = pixels.asImage(),
                                     .kind = files::Preview::Kind::Video,
                                     .length = 60000});
  pane.seek(90000);
  check(askings.size() == 1 && askings[0].kind == files::Asking::Kind::Seek &&
            askings[0].position == 60000,
        "a film is sought through, no further than its end");
  check(pane.playOrPause() && askings.back().kind == files::Asking::Kind::Play &&
            pane.playback().playing,
        "and played");
  // Its surface goes in whichever window lays the pane out, as the preview window's own host does
  // rather than its owner's: the layout placing the picture reports it there.
  auto surface = std::make_shared<ui::Embedded>();
  pane.embed(asked.back().second, surface);
  lay(800, 600);
  check(tree.embedded().size() == 1 && tree.embedded()[0] == surface && surface->arranged &&
            surface->area.height == 2 * surface->area.width && surface->area.width > 0,
        "a film's surface is reported by the layout placing its picture, where it is in pixels");
  // Its first picture is drawn until the helper says a picture shows on the surface, and is then
  // left transparent for the surface beneath the window to show through.
  auto faces = ui::Faces::open(kFamily, 12, 240);
  check(faces != nullptr, "the pane's faces opened");
  auto middle = [&]() -> std::optional<uint32_t> {
    std::vector<uint32_t> drawn(size_t(1600) * 1200);
    auto target = drawing::wrapRaster({drawn.data(), 1600, 1200, 1600 * 4, true});
    if (!faces || !target ||
        !ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), ui::Colors{})) {
      return std::nullopt;
    }
    auto x = static_cast<uint32_t>(surface->area.x) + surface->area.width / 2;
    auto y = static_cast<uint32_t>(surface->area.y) + surface->area.height / 2;
    return drawn[size_t(y) * 1600 + x];
  };
  check(middle() == 0xffff0000u, "a film's first picture is drawn until its surface shows one");
  pane.played(asked.back().second, {.playing = true, .showing = true});
  lay(800, 600);
  check(surface->showing && middle() == 0u,
        "and is then left transparent for the surface to show through");
  // Its controls lie over the foot of its picture, and hide once it has played three seconds with
  // the pointer still, coming back as the pointer moves over it or it pauses.
  auto request = asked.back().second;
  const auto *room = tree.find("room");
  const auto *play = tree.find("play");
  check(room && play && play->bounds.y > room->bounds.y + room->bounds.height / 2 &&
            play->bounds.y + play->bounds.height <= room->bounds.y + room->bounds.height &&
            tree.find("hud"),
        "a film's controls lie over the foot of its picture, on a HUD panel");
  pane.played(request, {.position = 2000, .playing = true, .showing = true});
  lay(800, 600);
  check(!pane.resting() && tree.find("play"),
        "and stay while it has played less than three seconds since it was played");
  pane.played(request, {.position = 3500, .playing = true, .showing = true});
  lay(800, 600);
  check(pane.resting() && !tree.find("play") && tree.find("picture"),
        "but hide once it has, leaving the film");
  room = tree.find("room");
  (void)tree.hover(room->bounds.x + 10, room->bounds.y + 10);
  check(!pane.resting() && tree.cursor() == ui::kHiddenCursor,
        "the pointer moving over it brings them back, as the layers drawn hiding it are replaced");
  lay(800, 600);
  check(tree.find("play") && tree.cursor() != ui::kHiddenCursor, "with the cursor");
  pane.played(request, {.position = 7000, .playing = true, .showing = true});
  lay(800, 600);
  check(pane.resting(), "they hide again with the pointer still");
  check(pane.playOrPause() && !pane.resting(), "and pausing brings them back");
  pane.played(request, {.position = 7000, .playing = false, .showing = true});
  lay(800, 600);
  check(tree.find("play"), "for as long as it is paused");
  // Without one, it does not play, and says so where its controls were.
  pane.embed(asked.back().second, nullptr);
  pane.played(asked.back().second, {.unavailable = true});
  lay(800, 600);
  check(tree.embedded().empty() && tree.find("why") && !tree.find("play") && !pane.playOrPause(),
        "a film with no surface to show it on cannot be played");
  pane.show(&photo);
  check(!pane.playOrPause(), "a picture does not play");
  pane.clear();
  pane.show(&photo);
  check(!asked.back().first.fill && asked.back().first.width == 0,
        "cleared, it forgets the size it was given");
}

// A pane whose owner lays a recording's and a film's controls on a HUD of its own, as the Viewer
// does: it shows none of its own, gives them to its owner, and says how tall its status line is.
void previewPaneOwned() {
  namespace files = ui::files;
  std::vector<uint64_t> asked;
  std::vector<files::Asking> askings;
  files::PreviewPane pane(
      {.decode = [&](std::string, files::Decoding, uint64_t request) { asked.push_back(request); },
       .ask = [&](uint64_t, files::Asking asking) { askings.push_back(asking); },
       .controls = false});
  pane.give({800, 600}, 1, 0);
  ui::Lifetime owner;
  ui::Tree tree;
  auto lay = [&] {
    tree.update(pane.view(owner));
    tree.layout(800, 600, 0);
  };
  files::Item film;
  film.name = "film.mp4";
  film.path = "/Videos/film.mp4";
  pane.show(&film);
  check(!pane.plays() && pane.foot() == 0, "a file still decoding neither plays nor has a foot");
  SkBitmap pixels;
  pixels.allocN32Pixels(160, 90);
  pixels.eraseColor(SK_ColorRED);
  pixels.setImmutable();
  pane.decoded(asked.back(), {.status = files::Preview::Status::Decoded,
                              .width = 1600,
                              .height = 900,
                              .image = pixels.asImage(),
                              .kind = files::Preview::Kind::Video,
                              .length = 60000});
  lay();
  check(tree.find("picture") && !tree.find("play") && !tree.find("hud") &&
            pane.foot() == ui::kStatusBarHeight,
        "a film shows none of its own controls, over its status line");
  auto controls = pane.controls(owner);
  check(pane.plays() && controls.size() == 5 && controls[0].label == "Play" &&
            controls[3].label == "Mute" && controls[4].label == "Volume",
        "and gives them to its owner, its button a symbol named for what it does, ending with "
        "its volume");
  pane.bare(true);
  check(pane.foot() == 0, "bare, it has no foot");
  pane.bare(false);
  files::Item song;
  song.name = "song.flac";
  song.path = "/Music/song.flac";
  pane.show(&song);
  pane.decoded(asked.back(), {.status = files::Preview::Status::Decoded,
                              .format = "FLAC",
                              .kind = files::Preview::Kind::Sound,
                              .length = 1000});
  lay();
  check(tree.find("name") && !tree.find("play") && pane.plays(),
        "a recording's card leaves its controls out too");

  // The media keys: what it says of itself to them, and what each does.
  using window::MediaKey;
  using window::MediaPlayback;
  check(!pane.media(), "a recording that has yet to start leaves what was said before");
  pane.played(asked.back(), {.position = 400, .playing = true});
  check(pane.media() == MediaPlayback::kPlaying, "and then plays");
  askings.clear();
  check(pane.press(MediaKey::kPlayPause) && pane.media() == MediaPlayback::kPaused &&
            askings.size() == 1 && askings[0].kind == files::Asking::Kind::Pause,
        "Play/Pause pauses it");
  check(pane.press(MediaKey::kPlayPause) && askings.back().kind == files::Asking::Kind::Play,
        "and plays it again");
  askings.clear();
  check(pane.press(MediaKey::kStop) && pane.media() == MediaPlayback::kPaused &&
            pane.playback().position == 0 && askings.size() == 2 &&
            askings[0].kind == files::Asking::Kind::Pause &&
            askings[1].kind == files::Asking::Kind::Seek && askings[1].position == 0,
        "Stop pauses it at its start");
  check(!pane.press(MediaKey::kNext), "there is no next here");

  // How loud it plays lasts from one file to the next, and a change reaches what plays now; the
  // owner hears of a person's change, not of its own.
  int leveled = 0;
  files::PreviewPane loud(
      {.decode = [&](std::string, files::Decoding, uint64_t request) { asked.push_back(request); },
       .ask = [&](uint64_t, files::Asking asking) { askings.push_back(asking); },
       .controls = false,
       .leveled = [&] { ++leveled; }});
  loud.level(50, false);
  loud.show(&song);
  loud.decoded(asked.back(), {.status = files::Preview::Status::Decoded,
                              .format = "FLAC",
                              .kind = files::Preview::Kind::Sound,
                              .length = 1000});
  check(loud.audible() == 50 && leveled == 0, "an owner sets how loud it plays without hearing so");
  askings.clear();
  check(loud.mute(true) && loud.audible() == 0 && loud.volume() == 50 && leveled == 1 &&
            askings.size() == 1 && askings[0].kind == files::Asking::Kind::Volume &&
            askings[0].volume == 0,
        "muting keeps the volume and silences what plays");
  check(loud.setVolume(70) && !loud.muted() && loud.audible() == 70 && leveled == 2 &&
            askings.back().volume == 70,
        "setting the volume unmutes");
  files::Item next;
  next.name = "next.flac";
  next.path = "/Music/next.flac";
  loud.show(&next);
  check(loud.volume() == 70, "the volume lasts to the next file");
  files::Item odd;
  odd.name = "notes.bin";
  odd.path = "/Music/notes.bin";
  pane.show(&odd);
  check(!pane.media(), "a file still decoding leaves what was said before");
  pane.decoded(asked.back(), {.status = files::Preview::Status::Unknown});
  check(!pane.plays() && pane.foot() == 0, "a card neither plays nor has a status line");
  check(pane.media() == MediaPlayback::kNone && !pane.press(MediaKey::kPlayPause),
        "and has nothing for the media keys");
}

// Layers lay their children over one another, each over all of its room, the last pointed at
// first; they hear the pointer move over anything in them and, idle, hide the cursor over them. A
// HUD panel in them draws in the HUD palette over what is beneath, and drawing only what changes
// in it matches drawing everything.
void layersAndHud() {
  ui::Lifetime owner;
  int moves = 0, pressed = 0;
  bool idle = false, panel = true;
  auto view = [&] {
    auto screen = ui::column("screen", {ui::button("under", "Under", {owner.token(), [] {}})});
    std::vector<ui::Element> layered{std::move(screen)};
    if (panel) {
      auto above = ui::column("above", {});
      above.height = ui::fill();
      auto controls = ui::hud(
          "panel",
          {ui::row("controls", {ui::button("over", "Over", {owner.token(), [&] { ++pressed; }})})},
          {.inset = 6});
      layered.push_back(ui::column("over", {std::move(above), std::move(controls)}, {.gap = 0}));
    }
    auto stage = ui::layers(
        "stage", std::move(layered),
        {.backdrop = 0x000000, .moved = {owner.token(), [&] { ++moves; }}, .idle = idle});
    stage.height = ui::fill();
    return ui::column("root", {std::move(stage)});
  };
  ui::Tree tree;
  tree.update(view());
  tree.layout(240, 160, 0);
  const auto *stage = tree.find("stage");
  const auto *screen = tree.find("screen");
  const auto *over = tree.find("over");
  check(stage && screen && over && screen->bounds.width == stage->bounds.width &&
            screen->bounds.height == stage->bounds.height &&
            over->bounds.height == stage->bounds.height,
        "each layer has all of the layers' room");
  auto button = tree.find("panel/controls/over");
  auto under = tree.find("screen/under");
  check(button && under, "the layers' controls are laid out");
  if (!button || !under) {
    return;
  }
  auto [bx, by] = std::pair{button->bounds.x + 4, button->bounds.y + 4};
  auto [ux, uy] = std::pair{under->bounds.x + 4, under->bounds.y + 4};
  check(tree.at(bx, by) == tree.find("panel/controls/over") &&
            tree.at(ux, uy) == tree.find("screen/under"),
        "the last layer is pointed at first, and the one beneath where it has nothing");
  tree.press(bx, by);
  tree.release(bx, by);
  check(pressed == 1, "a control in the top layer takes presses");
  (void)tree.hover(ux, uy);
  auto before = moves;
  check(!tree.hover(ux + 1, uy) && moves == before + 1,
        "the pointer moving over anything in the layers runs their action, and changes nothing");
  check(tree.cursor() != ui::kHiddenCursor, "the cursor shows over layers that are not idle");
  idle = true;
  panel = false;
  tree.update(view());
  tree.layout(240, 160, 0);
  check(tree.hover(ux + 2, uy) && tree.cursor() == ui::kHiddenCursor,
        "idle, the pointer moving over them is a change, and the cursor is hidden there");
  idle = false;
  panel = true;
  tree.update(view());
  tree.layout(240, 160, 0);

  // At the unit scale the panel's rule and face fall on whole pixels.
  auto faces = ui::Faces::open(kFamily, 14, 120);
  check(bool(faces), "layers' faces opened");
  if (!faces) {
    return;
  }
  ui::Colors scheme;
  tree.measure([&](std::string_view value) { return faces->measure(value); });
  tree.layout(240, 160, 0);
  const auto *hud = tree.find("over/panel");
  std::vector<uint32_t> pixels(size_t(240) * 160);
  auto target = drawing::wrapRaster({pixels.data(), 240, 160, 240 * 4});
  check(hud && target && ui::paint(*target->getCanvas(), tree, *faces, controlPictures(), scheme),
        "layers painted");
  if (!hud || !target) {
    return;
  }
  auto at = [&](float x, float y) {
    return pixels[size_t(std::lround(y)) * 240 + size_t(std::lround(x))] & 0xffffff;
  };
  auto hudColors = ui::hudColors(scheme, ui::HudSurface::Panel);
  auto blended = [&](int shift) {
    return ((hudColors.face >> shift & 0xff) * hudColors.faceOpacity + 127) / 255;
  };
  auto face = at(hud->bounds.x + 3, hud->bounds.y + hud->bounds.height / 2);
  auto near = [&](int shift) {
    return std::abs(int(face >> shift & 0xff) - int(blended(shift))) <= 2;
  };
  check(near(16) && near(8) && near(0),
        "a HUD panel's face covers what is beneath it at a panel's opacity");
  check(at(hud->bounds.x, hud->bounds.y + hud->bounds.height / 2) == scheme.hud.rule,
        "inside a rule of the HUD's");

  // Hovering and pressing the panel's flat button, which only its palette draws differently.
  constexpr uint32_t scale = 150;
  auto pw = window::pixelsFor(240, scale), ph = window::pixelsFor(160, scale);
  auto scaled = ui::Faces::open(kFamily, 14, scale);
  if (!scaled) {
    return;
  }
  tree.measure([&](std::string_view value) { return scaled->measure(value); });
  tree.layout(240, 160, 0);
  std::vector<uint32_t> stored(size_t(pw) * ph), expected(size_t(pw) * ph);
  ui::Damage damage;
  bool same = true;
  auto present = [&] {
    auto changed = damage.changed(tree, *scaled, controlPictures(), scheme, pw, ph);
    {
      auto into = drawing::wrapRaster({stored.data(), pw, ph, pw * 4});
      into->getCanvas()->clipRegion(changed);
      ui::paint(*into->getCanvas(), tree, *scaled, controlPictures(), scheme);
    }
    {
      auto into = drawing::wrapRaster({expected.data(), pw, ph, pw * 4});
      ui::paint(*into->getCanvas(), tree, *scaled, controlPictures(), scheme);
    }
    same = same && stored == expected;
    damage.presented(changed);
  };
  present();
  button = tree.find("panel/controls/over");
  tree.hover(button->bounds.x + 4, button->bounds.y + 4);
  present();
  tree.press(button->bounds.x + 4, button->bounds.y + 4);
  present();
  tree.release(button->bounds.x + 4, button->bounds.y + 4);
  present();
  tree.unhover();
  present();
  check(same, "drawing what changed in a HUD panel matches drawing everything");
}

// The Display page's picture of the displays: dragging one reports where it was let go, in logical
// units, and a press that does not move, or one beside the displays, reports nothing.
void displayArrangement() {
  std::vector<ShownDisplay> displays(2);
  displays[0] = {0, "eDP", "panel", "", true, true, 0, 0, 1536, 864, 150, 1920, 1080};
  displays[1] = {1, "DP-1", "dell", "DELL U2515H", false, true, 1536,
                 0, 2560,   1440,   120,           2560,  1440};
  std::vector<std::tuple<uint32_t, int32_t, int32_t>> placed;
  ui::Tree tree;
  tree.update(arrangement("arrangement", displays, [&](uint32_t identifier, int32_t x, int32_t y) {
    placed.emplace_back(identifier, x, y);
  }));
  tree.layout(640, ArrangementControl::kHeight, 0);
  const auto *node = tree.find("arrangement");
  if (!node) {
    check(false, "the arrangement is laid out");
    return;
  }
  auto fit = ArrangementFit::of(displays, node->bounds);
  auto panel = fit.rect(displays[0]);
  auto monitor = fit.rect(displays[1]);
  check(fit.factor > 0 && panel.x + panel.width == monitor.x && panel.y == monitor.y,
        "the displays are drawn where they sit, side by side");
  check(monitor.x + monitor.width <= node->bounds.width - ArrangementFit::kMargin + 1 &&
            panel.x >= ArrangementFit::kMargin - 1,
        "the displays fit inside the margin");
  check(displays[0].title() == "Built-in display" && displays[1].title() == "DELL U2515H",
        "a display is named by its EDID, or as the built-in display");

  auto cx = monitor.x + monitor.width / 2;
  auto cy = monitor.y + monitor.height / 2;
  click(tree, cx, cy);
  check(placed.empty(), "a press on a display that does not move places nothing");
  click(tree, 2, 2);
  check(placed.empty(), "a press beside the displays places nothing");

  // Dragged to the left of the panel, by the panel's width and the monitor's.
  auto by = -(panel.width + monitor.width);
  tree.press(cx, cy);
  tree.hover(cx + by, cy);
  tree.release(cx + by, cy);
  if (placed.size() != 1) {
    check(false, "a display dragged and let go is placed");
  } else {
    auto [identifier, x, y] = placed[0];
    check(identifier == 1 && std::abs(x - (1536 - 1536 - 2560)) <= 16 && y == 0,
          "it is placed where it was let go, in logical units");
  }
}

int tests(const char *output) {
  displayArrangement();
  tables();
  tiles();
  closingRows();
  browserDeletes();
  columnsControl();
  pathFields();
  unscrolledTables();
  tableOutlines();
  tableTips();
  splitters();
  tableDrags();
  tablePlaces();
  sidebar();
  editingNames();
  trashView();
  tableSelections();
  finding();
  searching();
  renaming();
  informing();
  browsing();
  browserViews();
  notices();
  previewing();
  previewPaneGiven();
  previewPaneOwned();
  {
    ui::State<std::string> value("WWWW");
    ui::Tree tree;
    auto field = ui::field("password", "Password", value.bind(), {.compact = true, .secret = true});
    tree.update(std::move(field));
    tree.measure([](std::string_view text) {
      float width = 0;
      for (char c : text) {
        width += c == '*' ? 6 : 20;
      }
      return width;
    });
    tree.layout(80, 30, 4);
    click(tree, 20, 12);
    check(ui::TextField::caret(*tree.find("password")) == 2,
          "secret caret hit testing measures mask glyphs");
    tree.selectAll();
    auto target = tree.textTarget();
    check(target && target->selected.empty(), "secret selections expose no clipboard text");
    check(tree.edit(*target, ui::Tree::Edit::Paste, "new password") &&
              value.get() == "new password",
          "secret fields accept replacement text for paste");

    // An asterisk per character a person sees, however many bytes it takes.
    value.set("e\xcc\x81\xc3\xa9");
    tree.update(ui::field("password", "Password", value.bind(), {.compact = true, .secret = true}));
    check(tree.semantics("password")->value == "**", "a secret field masks each character once");
  }
  {
    // An item whose icon opens a menu, as Wi-Fi's does: the icon is on the bar only once the item
    // is shown, and the menu shows its entries' marks, details and disabled rows.
    shell::Model model;
    shell::Item item("bar.wireless");
    bar::State state;
    state.icon.picture = bar::Picture::Wireless;
    state.icon.value = 1;
    state.name = "Wi-Fi";
    state.tooltip = "Connected to Home";
    state.popup = bar::Popup::Menus;
    auto connected = bar::Entry::action("home", "Home", true, bar::Mark::Radio, "WPA2, -45 dBm");
    connected.stays = true;
    state.menus = {{"networks",
                    {bar::Entry::action("toggle", "Turn Wi-Fi Off"), bar::Entry::separator("gap"),
                     connected, bar::Entry::action("future", "Future", false),
                     bar::Entry::opening("saved", "Saved Networks\u2026", "saved/list")}},
                   {"saved/list", {bar::Entry::note("empty", "No saved networks")}}};
    check(!item.receive(state), "an item's first report shows no notice");
    bool opened = false;
    auto barView = [&] {
      std::vector<ui::Element> icons;
      if (item.shown()) {
        icons.push_back(shell::itemIcon(item, {model.lifetime.token(), [&] { opened = true; }}));
      }
      return model.view(std::move(icons));
    };
    ui::Tree tree;
    tree.update(barView());
    check(!tree.find("bar.wireless"), "an item that is not shown has no icon");
    state.shown = true;
    item.receive(state);
    tree.update(barView());
    tree.layout(1280, 28, 3);
    auto icon = tree.find("bar.wireless");
    check(icon && click(tree, icon->bounds.x + 2, icon->bounds.y + 2) && opened,
          "an item's icon opens its popup");
    check(icon && icon->element.tooltip == "Connected to Home", "an item's tooltip is its own");

    // A meter's icon is its picture with a graph of its readings, which its tooltip reads out.
    {
      bar::State meter;
      meter.shown = true;
      meter.name = "Processor use";
      meter.tooltip = "Processors: 25% in use";
      meter.icon.picture = bar::Picture::Processor;
      meter.icon.graphed = true;
      meter.icon.history = {0.25f, 0.25f};
      meter.popup = bar::Popup::Menus;
      meter.menus = {{"processor", {bar::Entry::note("use", "In use")}}};
      shell::Item graphed("bar.processor");
      graphed.receive(meter);
      ui::Tree meters;
      meters.update(ui::row("bar", {shell::itemIcon(graphed, {model.lifetime.token(), [] {}})}));
      meters.layout(200, 28, 3);
      const auto *drawn = meters.find("bar.processor");
      auto read = meters.semantics("bar.processor");
      check(drawn && drawn->bounds.width == ui::kGraphIconWidth && read &&
                read->value == "Processors: 25% in use",
            "a meter is drawn as a graph icon, which reads as its tooltip");
    }

    std::vector<std::string> chosen;
    auto menu =
        shell::menuView(item.state.menus.front(), model.lifetime.token(),
                        [&](const bar::Entry &entry) { chosen.push_back(entry.identifier); }, {});
    auto measure = [](std::string_view text) { return 8.0f * static_cast<float>(text.size()); };
    auto [width, height] = shell::menuSize(item.state.menus.front(), menu, measure, 0);
    tree.update(std::move(menu));
    tree.layout(width, height);
    check(tree.semantics("home")->checked == ui::Checked::On &&
              !tree.find("future")->element.enabled && tree.find("toggle")->element.enabled,
          "a menu marks its entries and disables those the item disabled");
    auto home = tree.find("home")->bounds;
    check(click(tree, home.x + 4, home.y + 4) && chosen == std::vector<std::string>{"home"},
          "choosing an entry names it");
    check(tree.find("saved_list") == nullptr && tree.find("saved") != nullptr,
          "a slash in what an item names cannot make a path");
    item.state.menus.front().rows = 16;
    std::tie(width, height) = shell::menuSize(
        item.state.menus.front(),
        shell::menuView(item.state.menus.front(), model.lifetime.token(), {}, {}), measure, 0);
    check(height == std::min(shell::kMenuHeight,
                             2 * ui::MenuMetrics::kInset + 16 * ui::MenuMetrics::kRow),
          "a menu that grows opens with the room it asks for, up to the most a menu takes");
  }
  {
    // An application's item cannot pass for the system's: its picture is never the bar's own, its
    // menus are headed by its name, its first menu ends with Hide from the Bar, entries it names
    // as the Shell's are dropped, and it shows no notice.
    bar::State state;
    state.shown = true;
    state.name = "Tailscale";
    state.icon.picture = bar::Picture::Wireless;
    state.icon.set = "Controls.icons";
    state.icon.name = "connected";
    state.icon.graphed = true;
    state.icon.side = 1;
    state.icon.pixels = {0, 0, 0xff, 0xff};
    state.popup = bar::Popup::Menus;
    state.notice = {0.5f, "Connected"};
    state.status = {window::StatusState::kCritical, "Sign in", std::nullopt};
    state.announced = 3;
    state.menus = {{"main",
                    {bar::Entry::note("state", "Connected"),
                     bar::Entry::copying("address", "100.64.0.1", "100.64.0.1"),
                     bar::Entry::action("#shell:hide", "Impostor"),
                     bar::Entry::linking("admin", "Admin Console", "https://example.com/admin")}},
                   {"devices", {bar::Entry::note("none", "No devices")}}};
    auto shown = shell::forApplication(state, "tailscale");
    const auto &main = shown.menus.front().entries;
    const auto &devices = shown.menus.back().entries;
    check(shown.icon.picture == bar::Picture::None && shown.icon.set.empty() &&
              !shown.icon.graphed && shown.icon.name == "connected" && shown.icon.side == 1 &&
              shown.icon.pixels == state.icon.pixels,
          "an application's item keeps only its own picture, or the name of one");
    check(shown.notice == bar::Notice{} && shown.announced == 0,
          "an application's item shows no notice");
    check(main.size() == 6 && main.front().label == "tailscale" && !main.front().enabled &&
              main[1].identifier == "state" && main[2].kind == bar::Entry::Kind::Copy &&
              main[3].kind == bar::Entry::Kind::Link &&
              main[4].kind == bar::Entry::Kind::Separator &&
              main.back().identifier == shell::kHideEntry,
          "an application's first menu is headed by its name and ends with Hide from the Bar");
    check(devices.size() == 2 && devices.front().label == "tailscale" &&
              devices.back().identifier == "none",
          "an application's other menus are headed by its name alone");

    shell::Item item("app:_User_Apps_tailscale_tailscale");
    item.application = "/User/Apps/tailscale/tailscale";
    item.receive(shown);
    ui::Tree tree;
    tree.update(ui::row("bar", {shell::itemIcon(item, {})}));
    tree.layout(200, 28, 3);
    check(tree.find("app:_User_Apps_tailscale_tailscale") != nullptr &&
              item.named() == "/User/Apps/tailscale/tailscale",
          "an application's item is drawn with a picture and named by its application");

    // Its status interrupts only for a program given that, and one a person lets.
    check(shell::statusOf(item, true).state == window::StatusState::kWaiting &&
              shell::statusOf(item, true).line == "Sign in",
          "a time-critical status of a program that may not interrupt waits");
    item.interrupts = true;
    check(shell::statusOf(item, true).state == window::StatusState::kCritical &&
              shell::statusOf(item, false).state == window::StatusState::kWaiting,
          "a person can stop a program interrupting");
    auto icon = shell::itemIcon(item, {}, nullptr, "Sign in");
    check(icon.tooltip.starts_with("Sign in\n"), "an item's tooltip starts with its status");
    shown.status.line = "Sign\nin";
    item.receive(shown);
    check(shell::statusOf(item, true) == window::Status{},
          "a status that breaks the rules is not shown");
  }
  {
    // A dialog an item gave, as Wi-Fi's Other Network: a name, a check box that disables the
    // password, and the password, which must be 8 to 64 bytes.
    ui::Lifetime owner;
    shell::FormState form;
    auto password = bar::Field::textField("password", "Password", 8, 64, true);
    password.unless = "open";
    form.reset("bar.wireless", {"other",
                                "Connect to Wi-Fi",
                                {bar::Field::textField("name", "Network name", 1, 32),
                                 bar::Field::checkBox("open", "Open network", false), password},
                                "Connect",
                                "Connecting\u2026",
                                {}});
    unsigned submitted = 0;
    auto view = [&] {
      return shell::formView(form, owner.token(), [&] { ++submitted; }, [] {}, [] {});
    };
    auto measure = [](std::string_view text) { return 8.0f * static_cast<float>(text.size()); };
    auto height = shell::formHeight(view(), measure, 0);
    ui::Tree tree;
    tree.measure(measure);
    tree.update(view());
    tree.layout(shell::kFormWidth, height, shell::kPadding);
    auto buttons = tree.find("buttons")->bounds;
    check(buttons.y + buttons.height <= height - shell::kPadding + 1,
          "a dialog is as tall as its fields and buttons");
    check(tree.semantics("password")->secret, "a secret field is masked");
    check(!form.valid(), "a required field that is empty keeps the dialog from submitting");
    form.texts.at("name")->set("Hidden");
    form.texts.at("password")->set("short");
    check(!form.valid(), "a field shorter than it needs keeps the dialog from submitting");
    form.texts.at("password")->set("long enough");
    check(form.valid(), "fields within their lengths can submit");
    form.checks.at("open")->set(true);
    form.texts.at("password")->set("");
    tree.update(view());
    check(form.valid() && !tree.find("password")->element.enabled,
          "a check box disables the field that depends on it");
    auto values = form.values();
    check(values.size() == 3 && values[2].text.empty() && !values[1].isText && values[1].check,
          "a submission gives each field's value, and nothing in a disabled one");
    tree.key(ui::Key::Tab);
    check(tree.key(ui::Key::Enter) && submitted == 1, "Enter in the dialog submits it");
    form.busy = true;
    tree.update(view());
    check(!form.valid() && !tree.find("name")->element.enabled &&
              tree.find("status")->element.label == "Connecting\u2026",
          "a dialog being answered says so and takes no input");
    form.clear();
    check(form.texts.at("name")->get().empty(), "closing a dialog empties its fields");
  }
  {
    ui::State<std::string> value("");
    ui::Tree tree;
    check(tree.update(ui::field("app", "App name", value.bind(), {.compact = true})),
          "compact field declaration");
    tree.layout(320, 36, 4);
    check(tree.root().bounds.x == 4 && tree.root().bounds.height == 28,
          "compact field fits the bar");
    check(tree.press(12, 12) && tree.text("Terminal"), "compact field receives launcher input");
    tree.key(ui::Key::Left);
    tree.key(ui::Key::Backspace);
    check(value.get() == "Terminl", "compact field retains native editing");
    tree.update(ui::field("app", "App name", value.bind(), {.compact = true}));
    check(tree.root().bounds.x == 4 && ui::names(tree.focus(), "app"),
          "updates preserve padding and focus");
  }
  {
    shell::Model model;
    bool opened = false;
    model.launcher = [&] { opened = true; };
    ui::Tree tree;
    tree.update(model.view());

    // The whole bar, which is the whole screen: the launcher's icon on the left and the status
    // icons and the clock against the right edge, with the spacer between them taking what is left.
    // The bar is the 29-unit panel less its rule, with 3 around its 22-unit controls.
    constexpr float kBarWidth = 1280;
    tree.measure([](std::string_view text) { return 8.0f * static_cast<float>(text.size()); });
    tree.layout(kBarWidth, 28, 3);

    // Pressing the launcher's icon opens the launcher, so the icon is an element that can be
    // hit-tested rather than something painted beside the tree.
    auto launcher = tree.find("launcher");
    check(launcher && launcher->bounds.x < 10 && launcher->bounds.height == 22,
          "the launcher's icon is first on the bar");
    check(tree.hover(launcher->bounds.x + 2, launcher->bounds.y + 2) &&
              ui::names(tree.hovered(), "launcher"),
          "the pointer raises the launcher's icon");
    check(click(tree, launcher->bounds.x + 2, launcher->bounds.y + 2) && opened,
          "clicking the launcher's icon opens the launcher");
    tree.update(ui::row("wide", {ui::button("long", "Restore defaults", {})}));
    tree.layout(kBarWidth, 28, 3);
    check(tree.find("long")->bounds.width == 16 * 8 + 16,
          "a longer label makes a button its width plus 8 either side");
    tree.update(model.view());
    tree.layout(kBarWidth, 28, 3);

    // The right-hand group is against the right edge, which is the spacer's doing and not an
    // alignment property: a row shares what is left among the children whose width is zero.
    auto clock = tree.find("clock");
    check(clock && (clock->bounds.x + clock->bounds.width >= kBarWidth - 5),
          "the clock sits against the right edge");
    check(tree.find("power") == nullptr, "the power menu is the launcher's now");
    check(tree.find("gap")->bounds.width > 0, "the spacer takes the width left over");

    // A camera beside the bar: what was at the left ends before it, and the rest, still at the
    // right edge, starts after it. It is given without the bar's padding.
    constexpr float kCameraLeft = 500, kCameraWidth = 200;
    tree.update(model.view({}, 0, true, {kCameraLeft - 3, kCameraWidth}));
    tree.layout(kBarWidth, 37, 3);
    auto before = tree.find("before-camera")->bounds;
    auto after = tree.find("after-camera")->bounds;
    clock = tree.find("clock");
    check(before.x + before.width <= kCameraLeft && after.x >= kCameraLeft + kCameraWidth,
          "the bar leaves the camera's place empty");
    check(tree.find("launcher")->bounds.x < 10 &&
              clock->bounds.x + clock->bounds.width >= kBarWidth - 5,
          "a bar beside a camera keeps its parts at both edges");
    tree.update(model.view());
    tree.layout(kBarWidth, 28, 3);

    // Items at the right, in the order system.panel.items gives, then by name, before the clock.
    std::vector<std::unique_ptr<shell::Item>> items;
    for (const char *service : {"bar.volume", "bar.battery", "bar.another", "bar.brightness"}) {
      auto item = std::make_unique<shell::Item>(service);
      bar::State state;
      state.shown = true;
      state.name = service;
      state.tooltip = std::string(service) + " tooltip";
      state.icon.picture = bar::Picture::Volume;
      state.popup =
          std::string_view(service) == "bar.battery" ? bar::Popup::None : bar::Popup::Level;
      item->receive(std::move(state));
      items.push_back(std::move(item));
    }
    auto ordered = shell::ordered(items, {"bar.battery", "bar.brightness", "bar.volume"});
    check(ordered.size() == 4 && ordered[0]->service == "bar.battery" &&
              ordered[1]->service == "bar.brightness" && ordered[2]->service == "bar.volume" &&
              ordered[3]->service == "bar.another",
          "items are in the order the setting gives, then by name");
    std::vector<ui::Element> icons;
    for (auto *item : ordered) {
      icons.push_back(shell::itemIcon(*item, {model.lifetime.token(), [] {}}));
    }
    tree.update(model.view(std::move(icons)));
    tree.layout(kBarWidth, 28, 3);
    for (const auto *id : {"bar.battery", "bar.brightness", "bar.volume", "clock"}) {
      auto *node = tree.find(id);
      auto tip = tree.tipAt(node->bounds.x + 2, node->bounds.y + 2);
      check(!node->element.tooltip.empty() && tip && tip->target == node->id && !tip->inPlace,
            "status tooltips include passive icons and labels in hit testing");
    }
    check(tree.find("bar.battery")->bounds.x < tree.find("bar.brightness")->bounds.x &&
              tree.find("bar.brightness")->bounds.x < tree.find("bar.volume")->bounds.x &&
              tree.find("bar.another")->bounds.x < tree.find("clock")->bounds.x,
          "the right-hand group runs through the items in order, then the clock");
    auto brightness = tree.find("bar.brightness")->bounds;
    tree.press(brightness.x + 2, brightness.y + 2);
    check(!tree.tipAt(brightness.x + 2, brightness.y + 2),
          "a held control suppresses tooltip hit testing");
    tree.cancel();
    check(!tree.find("bar.battery")->element.action.valid(),
          "an item that is a reading has an icon nothing presses");
  }
  {
    // The windows' statuses, most urgent first and then newest: the bar's mark stands for those
    // that cannot be seen and those waiting for a person, a workspace's button for those in it that
    // cannot be seen, and the status key goes through them all.
    using window::StatusState;
    auto reported = [](uint32_t id, StatusState state, uint32_t workspace, bool shown,
                       uint64_t since) {
      shell::Reported each;
      each.window = id;
      each.title = "Window " + std::to_string(id);
      each.workspace = workspace;
      each.shown = shown;
      each.since = since;
      each.status.state = state;
      each.status.line = "line " + std::to_string(id);
      return each;
    };
    shell::Model model;
    model.workspaces = {{1, "Main", 2, 0, true}, {2, "Other", 2, 0, false}};
    model.statuses = {reported(1, StatusState::kWorking, 2, false, 10),
                      reported(2, StatusState::kNew, 2, false, 20),
                      reported(3, StatusState::kNew, 2, false, 30),
                      reported(4, StatusState::kWaiting, 1, true, 5)};
    shell::rankStatuses(model.statuses);
    check(model.statuses[0].window == 4 && model.statuses[1].window == 3 &&
              model.statuses[2].window == 2 && model.statuses[3].window == 1,
          "statuses are listed by urgency and then newest first");
    auto bar = shell::summarize(model.statuses);
    check(bar.state == StatusState::kWaiting && bar.waiting == 1,
          "a window waiting for a person counts on the bar even where it can be seen");
    check(shell::summarize(model.statuses, 2).state == StatusState::kNew &&
              shell::summarize(model.statuses, 1).state == StatusState::kNone,
          "a workspace's button marks only windows that cannot be seen");
    check(shell::nextStatus(model.statuses, 0)->window == 4 &&
              shell::nextStatus(model.statuses, 4)->window == 3 &&
              shell::nextStatus(model.statuses, 1)->window == 4,
          "the status key goes to the most urgent window and then to the next");

    // A bar item's has its mark on the item, so it counts on the bar only when it waits for a
    // person, and the status key goes through it from its open menu.
    auto withItem = model.statuses;
    shell::Reported item;
    item.item = "bar.crashreporter";
    item.shown = true;
    item.since = 40;
    item.status = {StatusState::kFailed, "Files quit unexpectedly", std::nullopt};
    withItem.push_back(item);
    shell::rankStatuses(withItem);
    check(withItem[1].item == "bar.crashreporter" &&
              shell::nextStatus(withItem, 4)->item == "bar.crashreporter" &&
              shell::nextStatus(withItem, 4, "bar.crashreporter")->window == 3,
          "the status key goes through items' statuses too");
    check(shell::summarize({item}).state == StatusState::kNone,
          "an item that failed is marked on its own icon alone");

    unsigned opened = 0;
    uint32_t chosen = 0;
    model.showStatuses = [&] { ++opened; };
    model.showStatus = [&](const shell::Reported &each) { chosen = each.window; };
    ui::Tree tree;
    auto measure = [](std::string_view text) { return 8.0f * static_cast<float>(text.size()); };
    tree.measure(measure);
    tree.update(model.view());
    tree.layout(1280, 28, 3);
    const auto *mark = tree.find("statuses");
    const auto *marked = tree.find("workspace-2");
    const auto *plain = tree.find("workspace-1");
    check(mark && marked && plain && mark->bounds.x > plain->bounds.x, "the bar shows a mark");
    if (!mark || !marked || !plain) {
      return 1;
    }
    check(marked->bounds.width - plain->bounds.width == 16 + 8,
          "a workspace's mark takes room after its name");
    click(tree, mark->bounds.x + 4, mark->bounds.y + 4);
    check(opened == 1, "pressing the mark opens the list");

    ui::Tree list;
    list.measure(measure);
    list.update(model.statusesView());
    auto [width, height] = shell::statusListSize(model.statuses, measure, 0);
    list.layout(width, height, shell::kPadding);
    const auto *row = list.find("status-3");
    check(row && click(list, row->bounds.x + 4, row->bounds.y + 4), "the list has its rows");
    check(chosen == 3, "choosing a row goes to its window");

    for (auto &each : model.statuses) {
      each.shown = true;
    }
    std::erase_if(model.statuses, [](const auto &each) { return each.window == 4; });
    tree.update(model.view());
    check(!tree.find("statuses"), "with nothing to report, the bar shows no mark");
  }
  {
    // The toast: the time-critical statuses, newest first, one for each program and three at most,
    // each with its buttons, and only its kind over the lock screen.
    using window::StatusKind;
    using window::StatusState;
    std::vector<shell::Reported> statuses;
    auto call = [&](uint32_t id, const char *application, uint64_t since) {
      shell::Reported each;
      each.window = id;
      each.application = application;
      each.since = since;
      each.status = {StatusState::kCritical,
                     "Dana is calling",
                     std::nullopt,
                     StatusKind::kCall,
                     {{"decline", "Decline"}, {"answer", "Answer"}}};
      statuses.push_back(each);
    };
    call(1, "Phone", 10);
    call(2, "Phone", 50);
    call(3, "Clock", 20);
    call(4, "Mail", 30);
    call(5, "Chat", 40);
    shell::Reported waiting;
    waiting.window = 6;
    waiting.status = {StatusState::kWaiting, "Ready?", std::nullopt};
    statuses.push_back(waiting);
    shell::rankStatuses(statuses);
    auto shown = shell::toastsOf(statuses);
    check(shown.size() == 3 && shown[0].window == 2 && shown[1].window == 5 && shown[2].window == 4,
          "a toast has the newest of each program, up to three");

    std::vector<shell::Toast> toasts{{shown[0], "Phone", nullptr, {}},
                                     {shown[1], "Chat", nullptr, {}}};
    ui::Lifetime owner;
    std::vector<std::string> done;
    shell::ToastHooks hooks{
        owner.token(), [&](const shell::Reported &each) { done.push_back("show " + each.key()); },
        [&](const shell::Reported &each, const std::string &action) {
          done.push_back(action + " " + each.key());
        },
        [&](const shell::Reported &each) { done.push_back("dismiss " + each.key()); }};
    auto measure = [](std::string_view text) { return 8.0f * static_cast<float>(text.size()); };
    auto laid = [&](ui::Tree &tree, ui::Element content) {
      auto height = shell::toastsHeight(content, measure, 0);
      tree.measure(measure);
      tree.update(content);
      tree.layout(shell::kToastWidth, height, shell::kPadding);
      return height;
    };
    auto press = [&](ui::Tree &tree, const char *id) {
      const auto *node = tree.find(id);
      return node && click(tree, node->bounds.x + 4, node->bounds.y + 4);
    };
    ui::Tree tree;
    auto height = laid(tree, shell::toastsView(toasts, false, hooks, measure));
    check(press(tree, "status-2/head/text") && press(tree, "status-2/buttons/action-answer") &&
              press(tree, "status-5/head/close"),
          "a toast's text, buttons and cross can be pressed");
    check(done == std::vector<std::string>{"show status-2", "answer status-2", "dismiss status-5"},
          "each does what it says to its own status");
    const auto *last = tree.find("status-5/buttons/action-answer");
    check(last && last->bounds.y + last->bounds.height + shell::kPadding == height &&
              last->bounds.x + last->bounds.width == shell::kToastWidth - shell::kPadding,
          "the toast is as tall as what it holds, with its buttons at the right");
    check(shell::toastAt(toasts, last->id) == &toasts[1] && !shell::toastAt(toasts, "toasts"),
          "the toast a control is in is known");

    const auto *starts = tree.find(shell::firstControl(toasts));
    check(starts && starts->element.label == "Decline",
          "the keyboard starts on the newest one's first button");

    auto arrangement = shell::arrangementOf(toasts);
    toasts[0].reported.status.line = "Dana is calling, 5 seconds";
    check(shell::arrangementOf(toasts) == arrangement, "a new line moves nothing");
    toasts[0].reported.status.actions[0].title = "Accept";
    check(shell::arrangementOf(toasts) != arrangement, "a new button does");

    // Buttons too wide to stand side by side each have a row.
    toasts.resize(1);
    toasts[0].reported.status.actions = {{"one", "Remind me in ten minutes"},
                                         {"two", "Remind me in an hour"}};
    ui::Tree wide;
    laid(wide, shell::toastsView(toasts, false, hooks, measure));
    const auto *one = wide.find("action-one");
    const auto *two = wide.find("action-two");
    check(one && two && two->bounds.y > one->bounds.y && two->bounds.x == one->bounds.x,
          "wide buttons are one to a row");

    // A long line takes two rows and no more.
    toasts[0].reported.status.actions.clear();
    ui::Tree brief, lengthy;
    toasts[0].reported.status.line = "Short";
    auto shortest = laid(brief, shell::toastsView(toasts, false, hooks, measure));
    toasts[0].reported.status.line = std::string(20, 'a') + " " + std::string(30, 'b') + " " +
                                     std::string(30, 'c') + " " + std::string(30, 'd');
    check(laid(lengthy, shell::toastsView(toasts, false, hooks, measure)) == shortest + 18,
          "a long line takes a second row");

    done.clear();
    ui::Tree locked;
    laid(locked, shell::toastsView(toasts, true, hooks, measure));
    const auto *text = locked.find("status-2/head/text");
    check(text && text->element.label == "Phone: Incoming call" && !locked.find("close") &&
              !locked.find("action-one"),
          "a locked display shows the program and the kind alone");
    press(locked, "status-2/head/text");
    check(press(locked, "status-2/buttons/dismiss") &&
              done == std::vector<std::string>{"dismiss status-2"},
          "and only dismisses");
  }
  {
    // A button for each workspace before the launcher, and the current window after it. Pressing
    // another workspace shows it, pressing the one shown opens its menu, and pressing the current
    // window asks for its menu.
    shell::Model model;
    model.workspaces = {
        {1, "Main", 2, 0, true}, {2, "Other", 0, 0, false}, {3, "Elsewhere", 0, 1, true}};
    model.shownWorkspace = 1;
    model.current = {7, "A window", "Terminal", nullptr};
    uint32_t shown = 0;
    unsigned menus = 0, windowMenus = 0;
    uint32_t menuOf = 0;
    model.showWorkspace = [&](uint32_t identifier) { shown = identifier; };
    model.workspaceMenu = [&](uint32_t identifier) {
      ++menus;
      menuOf = identifier;
    };
    model.currentMenu = [&] { ++windowMenus; };
    ui::Tree tree;
    tree.measure([](std::string_view text) { return 8.0f * static_cast<float>(text.size()); });
    tree.update(model.view());
    tree.layout(1280, 28, 3);
    const auto *main = tree.find("workspace-1");
    const auto *other = tree.find("workspace-2");
    const auto *launcher = tree.find("launcher");
    const auto *current = tree.find("current");
    check(main && other && launcher && current && main->bounds.x < other->bounds.x &&
              other->bounds.x < launcher->bounds.x && launcher->bounds.x < current->bounds.x,
          "the workspaces come before the launcher, and the current window after it");
    check(main && main->bounds.width == 4 * 8 + 16, "a workspace's button is its name's width");
    check(current && current->bounds.width == 16 + 3 * 2 + 6 + 8 * 8,
          "the current window's button is its icon and title");
    if (main && other && current) {
      auto middle = [](const ui::Node *node) {
        return std::pair{node->bounds.x + node->bounds.width / 2,
                         node->bounds.y + node->bounds.height / 2};
      };
      auto [x, y] = middle(other);
      check(click(tree, x, y) && shown == 2 && menus == 0, "pressing a workspace shows it");
      std::tie(x, y) = middle(tree.find("workspace-1"));
      check(click(tree, x, y) && menus == 1 && menuOf == 1 && shown == 2,
            "pressing the workspace shown opens its menu");
      std::tie(x, y) = middle(tree.find("current"));
      check(click(tree, x, y) && windowMenus == 1, "pressing the current window asks for its menu");
    }
    check(other && other->element.tooltip == "Other\nNo windows\nSuper+2",
          "a workspace's tooltip says how many windows it holds and its key");
    check(!tree.find("workspace-3"), "a workspace on another output is on that output's bar");

    // Where a dragged window can be dropped to send it to a workspace: the whole height of the
    // panel along each button, from the bar's left edge, the two meeting between their buttons.
    auto targets = model.workspaceTargets(tree, 29);
    main = tree.find("workspace-1");
    other = tree.find("workspace-2");
    if (targets.size() != 2 || !main || !other) {
      check(false, "each workspace's button is a target");
    } else {
      auto meeting = (main->bounds.x + main->bounds.width + other->bounds.x) / 2;
      check(targets[0].workspace == 1 && targets[1].workspace == 2, "the targets name workspaces");
      check(targets[0].area.x == 0 && targets[0].area.y == 0 && targets[0].area.height == 29 &&
                targets[1].area.height == 29,
            "the targets reach the bar's left edge and run the panel's height");
      check(targets[0].area.x + targets[0].area.width == meeting && targets[1].area.x == meeting,
            "neighboring targets meet between their buttons");
      check(targets[1].area.x + targets[1].area.width == other->bounds.x + other->bounds.width,
            "the last target ends with its button");
    }
    // Dragged a few units, a workspace's button drags its workspace out instead of acting, and the
    // buttons of another output's bar take it there; its own bar's leave it be.
    if (const auto *button = tree.find("workspace-2")) {
      auto x = button->bounds.x + button->bounds.width / 2;
      auto y = button->bounds.y + button->bounds.height / 2;
      auto before = shown;
      tree.press(x, y);
      tree.hover(x + ui::Tree::kDragThreshold, y);
      auto out = tree.takeDrag();
      check(out && out->items.size() == 1 &&
                out->items[0].format == shell::controls::kWorkspaceFormat &&
                out->items[0].data == "2" && out->actions == window::kDragMove &&
                out->label == "Other",
            "dragging a workspace's button drags out its workspace, labeled with its name");
      ui::DragOffer offer{
          {std::string(shell::controls::kWorkspaceFormat)}, window::kDragMove, tree.dragging()};
      bool changed = false;
      check(tree.dragOver(x, y, offer, changed) == window::kDragNone,
            "a workspace is not taken by its own bar");
      tree.dragLeave();
      tree.dragEnded();
      check(shown == before, "a press that became a drag does not show its workspace");

      std::vector<std::pair<uint32_t, uint32_t>> moved;
      model.moveWorkspace = [&](uint32_t workspace, uint32_t output) {
        moved.emplace_back(workspace, output);
      };
      ui::Tree other;
      other.measure([](std::string_view text) { return 8.0f * static_cast<float>(text.size()); });
      other.update(model.view({}, 1));
      other.layout(1280, 28, 3);
      if (const auto *there = other.find("workspace-3")) {
        auto tx = there->bounds.x + there->bounds.width / 2;
        auto ty = there->bounds.y + there->bounds.height / 2;
        offer.own = nullptr;
        changed = false;
        check(other.dragOver(tx, ty, offer, changed) == window::kDragMove && changed,
              "another output's bar takes a workspace dragged onto its button");
        other.drop(tx, ty, window::kDragMove,
                   {{std::string(shell::controls::kWorkspaceFormat), "2"}});
        check(moved.size() == 1 && moved[0] == std::pair<uint32_t, uint32_t>{2, 1},
              "a workspace dropped on another output's bar is moved to that output");
        offer.formats = {"text/plain"};
        check(other.dragOver(tx, ty, offer, changed) == window::kDragNone,
              "a bar takes nothing but a workspace");
        other.dragLeave();
      } else {
        check(false, "the other output's bar has its workspace's button");
      }
      model.moveWorkspace = {};
    }

    model.current = {};
    tree.update(model.view());
    check(tree.find("current") == nullptr, "no current window means no button for one");
  }
  {
    // A level's slider, as volume's, with Mute below it. While the Shell's own changes are being
    // sent, what the item reports does not move the controls.
    ui::Lifetime owner;
    shell::Item item("bar.volume");
    bar::State state;
    state.shown = true;
    state.popup = bar::Popup::Level;
    state.level = {"Volume", 50, 0, 100, 1, 10, "%", {{"mute", "Mute", false, true}}};
    item.receive(state);
    int moves = 0;
    std::vector<std::string> toggled;
    auto measure = [](std::string_view text) { return 8.0f * static_cast<float>(text.size()); };
    auto [width, height] = shell::levelSize(item.state.level, measure, 0);
    check(width >= 8 * 4 + 22 + 2 * shell::kPadding && height == shell::kLevelHeight + 22,
          "a level's surface fits its value and each toggle");
    ui::Tree tree;
    tree.measure(measure);
    tree.update(shell::levelView(
        item, owner.token(), [&] { ++moves; },
        [&](const std::string &toggle) { toggled.push_back(toggle); }, [] {}, measure));
    tree.layout(width, height, shell::kPadding);
    check(tree.find("value")->element.label == "50%", "a level writes its value with its unit");
    tree.key(ui::Key::Tab);
    check(ui::names(tree.focus(), "level"), "the slider takes focus first");
    tree.key(ui::Key::Up);
    tree.key(ui::Key::PageUp);
    check(item.level.get() == 61 && moves == 2, "the slider moves by the level's step and page");
    auto mute = tree.find("mute")->bounds;
    check(click(tree, mute.x + 4, mute.y + 4) && toggled == std::vector<std::string>{"mute"} &&
              item.toggle("mute").get(),
          "a toggle changes and names itself");
    item.sending = true;
    item.touched.insert("mute");
    state.level.value = 30;
    state.level.toggles.front().on = false;
    item.receive(state);
    check(item.level.get() == 61 && item.toggle("mute").get(),
          "a report heard while changes are sent leaves the controls alone");
    item.sending = false;
    item.touched.clear();
    state.announced = 1;
    check(item.receive(state) && item.level.get() == 30 && !item.toggle("mute").get(),
          "after sending, a report moves the controls, and an announcement shows the notice");

    // With choices, as volume's outputs, in a surface no wider than its longest row needs.
    state.level.choicesName = "Outputs";
    state.level.choices = {{"a", "One"}, {"b", "Two"}};
    state.level.chosen = "a";
    item.receive(state);
    std::tie(width, height) = shell::levelSize(item.state.level, measure, 0);
    tree.update(shell::levelView(item, owner.token(), {}, {}, {}, measure));
    tree.layout(width, height, shell::kPadding);
    check(tree.find("choices")->bounds.width >= measure("Outputs"),
          "the choices' heading has room for its text");
    for (const auto &choice : state.level.choices) {
      check(tree.find(choice.identifier)->bounds.width >= measure(choice.label) + 22,
            "each choice has room for its label");
    }
  }
  {
    ui::Lifetime owner;
    ui::State<bool> ticked(false);
    ui::Tree tree;
    auto view = [&](bool available) {
      return ui::row("bar", {ui::button("go", "Go", {owner.token(), [] {}}, available),
                             ui::checkbox("tick", "Tick", ticked.bind())});
    };
    tree.update(view(true));
    tree.layout(400, 40, 4);
    auto go = tree.find("go")->bounds;
    auto tick = tree.find("tick")->bounds;
    check(tree.hover(go.x + 2, go.y + 2) && ui::names(tree.hovered(), "go"),
          "the pointer raises a button");
    check(!tree.hover(go.x + 3, go.y + 3), "a report inside the same control repaints nothing");
    check(tree.hover(tick.x + 2, tick.y + 2) && ui::names(tree.hovered(), "tick"),
          "crossing to the next control moves the hover");
    check(tree.unhover() && tree.hovered().empty(), "leaving the window drops the hover");
    check(!tree.unhover(), "and there is nothing left to drop");
    tree.hover(go.x + 2, go.y + 2);
    tree.focusWindow(false);
    check(ui::names(tree.hovered(), "go"), "hover outlives the window's keyboard focus");
    tree.update(view(false));
    check(tree.hovered().empty(), "a disabled control cannot stay raised");
  }
  {
    // Controls act on release, over the control that was pressed.
    ui::Lifetime owner;
    ui::State<bool> ticked(false);
    int went = 0;
    ui::Tree tree;
    auto view = [&](bool available) {
      return ui::row("bar", {ui::button("go", "Go", {owner.token(), [&] { ++went; }}, available),
                             ui::checkbox("tick", "Tick", ticked.bind())});
    };
    tree.update(view(true));
    tree.layout(400, 40, 4);
    auto go = tree.find("go")->bounds;
    auto tick = tree.find("tick")->bounds;

    check(tree.press(go.x + 2, go.y + 2) && went == 0, "a press alone does nothing");
    check(ui::names(tree.pressed(), "go") && ui::names(tree.hovered(), "go") &&
              ui::names(tree.focus(), "go"),
          "a press holds, points at and focuses its control");
    check(tree.release(go.x + 3, go.y + 3) && went == 1, "the release over it acts");
    check(tree.pressed().empty() && ui::names(tree.hovered(), "go"),
          "and leaves it pointed at but no longer held");

    tree.press(go.x + 2, go.y + 2);
    check(tree.hover(tick.x + 2, tick.y + 2) && tree.hovered().empty(),
          "dragged off, the held button looks released and nothing else lights up");
    check(ui::names(tree.pressed(), "go"), "while the press is still held");
    check(tree.hover(go.x + 2, go.y + 2) && ui::names(tree.hovered(), "go"),
          "dragged back, it is pressed again");
    tree.hover(tick.x + 2, tick.y + 2);
    check(tree.release(tick.x + 2, tick.y + 2) && went == 1 && !ticked.get(),
          "released elsewhere, neither the pressed control nor the one under it acts");
    check(ui::names(tree.hovered(), "tick"), "and hover follows the pointer again");

    check(click(tree, tick.x + 2, tick.y + 2) && ticked.get(), "a checkbox toggles on release");

    tree.press(go.x + 2, go.y + 2);
    check(tree.unhover() && tree.pressed().empty(), "leaving the window drops the press");
    check(!tree.release(go.x + 2, go.y + 2) && went == 1, "so a later release does nothing");

    tree.press(go.x + 2, go.y + 2);
    check(tree.cancel() && !tree.cancel(), "a press can be cancelled once");
    check(!tree.release(go.x + 2, go.y + 2) && went == 1, "and a cancelled press does not act");

    tree.press(go.x + 2, go.y + 2);
    tree.update(view(false));
    check(tree.pressed().empty(), "disabling the held control drops the press");
    check(!tree.release(go.x + 2, go.y + 2) && went == 1, "and it does not act");
    tree.update(view(true));

    ui::State<std::string> text("");
    ui::Tree fields;
    fields.update(ui::field("name", "Name", text.bind(), {.compact = true}));
    fields.layout(200, 40, 4);
    check(fields.press(12, 12) && ui::names(fields.focus(), "name") && fields.pressed().empty(),
          "a text field takes focus on the press and holds nothing");
  }
  {
    // Space holds the focused control and acts on its release, as in Windows; Enter acts at once.
    ui::Lifetime owner;
    ui::State<bool> ticked(false);
    int went = 0;
    ui::Tree tree;
    tree.update(ui::row("bar", {ui::button("go", "Go", {owner.token(), [&] { ++went; }}),
                                ui::checkbox("tick", "Tick", ticked.bind())}));
    tree.layout(400, 40, 4);
    tree.key(ui::Key::Tab);
    check(ui::names(tree.focus(), "go"), "Tab reaches the button");

    check(tree.key(ui::Key::Space) && went == 0, "pressing Space does not act");
    check(tree.held(tree.find("go")->id) && tree.hovered().empty(),
          "it holds the button, drawn pressed with no pointer over it");
    check(tree.keyUp(ui::Key::Space) && went == 1 && !tree.held(tree.find("go")->id),
          "releasing Space acts and lets go");
    check(!tree.keyUp(ui::Key::Space) && went == 1, "a second release does nothing");

    check(tree.key(ui::Key::Enter) && went == 2, "Enter acts on the press");

    tree.key(ui::Key::Space);
    tree.key(ui::Key::Tab);
    check(ui::names(tree.focus(), "tick") && tree.pressed().empty(), "another key drops the hold");
    check(!tree.keyUp(ui::Key::Space) && went == 2 && !ticked.get(),
          "so Space's release acts on nothing");

    tree.key(ui::Key::Space);
    auto go = tree.find("go")->bounds;
    tree.hover(go.x + 2, go.y + 2);
    tree.unhover();
    check(tree.held(tree.find("tick")->id), "the pointer leaving does not drop a Space hold");
    check(tree.keyUp(ui::Key::Space) && ticked.get(), "and the checkbox toggles on the release");

    tree.key(ui::Key::Space);
    check(tree.press(go.x + 2, go.y + 2) && ui::names(tree.pressed(), "go"),
          "a pointer press takes over from a Space hold");
    check(!tree.keyUp(ui::Key::Space), "so Space's release no longer acts");
    check(tree.release(go.x + 2, go.y + 2) && went == 3 && ticked.get(),
          "and the pointer's release does");

    tree.key(ui::Key::Space);
    check(tree.cancel() && !tree.keyUp(ui::Key::Space) && went == 3,
          "losing focus or input drops a Space hold");
  }
  {
    // Enter presses the focused push button, or else the default one, as in Windows.
    ui::Lifetime owner;
    ui::State<std::string> text("");
    ui::State<bool> ticked(false);
    int cancelled = 0, accepted = 0;
    ui::Tree tree;
    auto view = [&](bool ready) {
      return ui::column(
          "dialog",
          {ui::field("name", "Name", text.bind()), ui::checkbox("tick", "Tick", ticked.bind()),
           ui::button("cancel", "Cancel", {owner.token(), [&] { ++cancelled; }}),
           ui::defaultButton("ok", "OK", {owner.token(), [&] { ++accepted; }}, ready)});
    };
    tree.update(view(true));
    tree.layout(300, 200);

    check(ui::names(tree.entered(), "ok"), "with nothing focused, Enter would press the default");
    check(tree.key(ui::Key::Enter) && accepted == 1, "and does");
    tree.key(ui::Key::Tab);
    check(ui::names(tree.focus(), "name") && ui::names(tree.entered(), "ok"),
          "a text field leaves Enter to it");
    check(tree.key(ui::Key::Enter) && accepted == 2, "so Enter in a field presses the default");
    tree.key(ui::Key::Tab);
    check(tree.key(ui::Key::Enter) && accepted == 3 && !ticked.get(),
          "a check box does too, rather than toggling");
    tree.key(ui::Key::Tab);
    check(ui::names(tree.focus(), "cancel") && ui::names(tree.entered(), "cancel"),
          "a focused push button takes Enter, and the default rule with it");
    check(tree.key(ui::Key::Enter) && cancelled == 1 && accepted == 3, "and Enter presses it");
    check(!tree.key(ui::Key::Enter, false, true) && cancelled == 1, "a repeat presses nothing");

    // Focus stays on Cancel, and Tab passes over the disabled default back to the field.
    tree.update(view(false));
    tree.key(ui::Key::Tab);
    check(ui::names(tree.focus(), "name") && tree.entered().empty(),
          "a disabled default takes nothing");
    check(!tree.key(ui::Key::Enter), "so Enter is left to the caller");

    tree.update(ui::row("two", {ui::defaultButton("first", "First", {owner.token(), [] {}}),
                                ui::defaultButton("second", "Second", {owner.token(), [] {}})}));
    check(ui::names(tree.entered(), "first"), "of two defaults, the first declared wins");
  }
  {
    // A combo box, operated from the keyboard and dismissed without choosing.
    ui::Lifetime owner;
    ui::State<std::string> value("Two");
    int changes = 0;
    std::vector<std::string> numbers{"One", "Two", "Three", "Four", "Five", "Six", "Seven"};
    ui::Tree tree;
    auto view = [&] {
      return ui::column(
          "root", {ui::comboBox("pick", numbers, value.bind(), {owner.token(), [&] { ++changes; }}),
                   ui::button("other", "Other", {owner.token(), [] {}})});
    };
    tree.update(view());
    tree.measure([](std::string_view text) { return 8.0f * static_cast<float>(text.size()); });
    tree.layout(300, 400);
    check(tree.find("pick")->bounds.width == 72 && tree.find("pick")->bounds.height == 22,
          "a combo box is as wide as its widest choice needs, at least 72, and 22 tall");

    tree.key(ui::Key::Tab);
    check(tree.key(ui::Key::Down) && value.get() == "Three" && changes == 1,
          "Down on a closed box chooses the next choice at once");
    check(tree.key(ui::Key::Home) && value.get() == "One" && tree.key(ui::Key::End) &&
              value.get() == "Seven" && changes == 3,
          "Home and End choose the first and last");
    check(!tree.key(ui::Key::Down) && changes == 3, "Down past the last does nothing");

    check(tree.key(ui::Key::Space) && ui::names(ui::ComboBox::opened(tree), "pick") &&
              ui::ComboBox::highlighted(tree) == 6,
          "Space opens the list on the current choice");
    tree.update(view());
    check(ui::names(ui::ComboBox::opened(tree), "pick"),
          "an update that keeps the box keeps its list open");
    check(tree.key(ui::Key::Up) && tree.key(ui::Key::Up) && ui::ComboBox::highlighted(tree) == 4 &&
              value.get() == "Seven",
          "the arrows move the highlight without choosing");
    check(tree.key(ui::Key::Enter) && value.get() == "Five" && ui::ComboBox::opened(tree).empty() &&
              changes == 4,
          "Enter chooses the highlighted row and closes the list");

    tree.key(ui::Key::Space);
    tree.key(ui::Key::Home);
    check(tree.key(ui::Key::Escape) && ui::ComboBox::opened(tree).empty() && value.get() == "Five",
          "Escape closes the list without choosing");
    tree.key(ui::Key::Space);
    check(tree.key(ui::Key::Enter) && changes == 4, "choosing the current choice changes nothing");

    // The list covers the button below the box, so the press lands beside it instead.
    auto other = tree.find("other")->bounds;
    tree.key(ui::Key::Space);
    check(tree.press(250, other.y + 2) && ui::ComboBox::opened(tree).empty() &&
              tree.pressed().empty(),
          "a press outside the list only closes it");
    // The open list covers the button, so neither it nor anything beside the list hovers.
    tree.hover(other.x + 2, other.y + 2);
    check(ui::names(tree.hovered(), "other"), "the button hovers while the list is closed");
    tree.key(ui::Key::Space);
    check(tree.hovered().empty(), "opening the list drops the hover it covers");
    tree.hover(250, other.y + 2);
    check(tree.hovered().empty(), "and nothing outside the list hovers while it is open");
    auto box = tree.find("pick")->bounds;
    check(tree.hover(box.x + 2, box.y + 2) && ui::names(tree.hovered(), "pick"),
          "but its own box still does");
    check(tree.cancel() && ui::ComboBox::opened(tree).empty(),
          "losing focus or input closes the list");
    check(tree.hover(other.x + 2, other.y + 2) && ui::names(tree.hovered(), "other"),
          "and hover follows the pointer again once it closes");

    // A window too short for every row shows as many as fit and scrolls to the highlight.
    tree.layout(300, 8 + 22 + 2 + 3 * 18 + 8);
    tree.key(ui::Key::Space);
    auto shown = ui::ComboBox::list(tree);
    check(shown.count == 3 && shown.first <= 4 && 4 < shown.first + shown.count,
          "a short window lists as many rows as fit, including the current one");
    tree.key(ui::Key::End);
    shown = ui::ComboBox::list(tree);
    check(shown.first == 4, "and scrolls to keep the highlight in view");

    // The rows that do not fit are reached with a scroll bar inside the list's rule.
    check(shown.bar.shown &&
              shown.bar.bar.x + shown.bar.bar.width == shown.list.x + shown.list.width - 1,
          "a list with more choices than rows has a scroll bar inside its rule");
    check(shown.row(0).x + shown.row(0).width == shown.bar.bar.x, "and its rows stop at the bar");
    auto up = shown.bar.up;
    check(tree.press(up.x + 2, up.y + 2) && ui::ComboBox::list(tree).first == 3 &&
              ui::ComboBox::barPart(tree) == ui::ScrollPart::Up,
          "its up arrow scrolls a row and is held");
    check(tree.release(up.x + 2, up.y + 2) && ui::names(ui::ComboBox::opened(tree), "pick") &&
              value.get() == "Five" && ui::ComboBox::highlighted(tree) == 6,
          "and releasing it neither chooses nor closes");
    check(tree.hover(up.x + 2, up.y + 2) && ui::ComboBox::barPointed(tree),
          "the pointer on the list's bar marks it pointed at");

    shown = ui::ComboBox::list(tree);
    float grab = shown.bar.thumb.y + 1;
    check(tree.press(shown.bar.thumb.x + 2, grab) &&
              ui::ComboBox::barPart(tree) == ui::ScrollPart::Thumb,
          "a press takes hold of the list's thumb");
    tree.update(view());
    tree.hover(shown.bar.thumb.x + 2, grab - 100);
    check(ui::ComboBox::list(tree).first == 0,
          "dragging it scrolls the rows, a whole row at a time");
    tree.release(shown.bar.thumb.x + 2, grab - 100);
    check(ui::names(ui::ComboBox::opened(tree), "pick"), "and the list stays open");

    shown = ui::ComboBox::list(tree);
    auto below = shown.bar.thumb.y + shown.bar.thumb.height + 1;
    check(below < shown.bar.down.y && tree.press(shown.bar.bar.x + 2, below) &&
              ui::ComboBox::list(tree).first == 2,
          "a press in the channel below the thumb scrolls a page");
    tree.key(ui::Key::Escape);
    check(tree.captured().empty() && ui::ComboBox::barPart(tree) == ui::ScrollPart::None &&
              !ui::ComboBox::barPointed(tree),
          "closing the list lets go of its bar");

    tree.layout(300, 400);
    tree.key(ui::Key::Space);
    check(!ui::ComboBox::list(tree).bar.shown, "a list whose rows all fit has no bar");
    tree.key(ui::Key::Escape);

    ui::Tree empty;
    empty.update(ui::comboBox("none", {}, value.bind()));
    check(!empty.key(ui::Key::Tab), "a combo box with no choices cannot be focused");
  }
  {
    // Labelled rows put a label and its control on one line, and the labels of the rows in a grid
    // share one width, so their controls line up.
    ui::State<std::string> a(""), b("");
    ui::State<bool> c(false);
    ui::Tree tree;
    tree.update(
        ui::grid("form", {ui::labelled("short", ui::label("short-label", "Name"),
                                       {ui::field("a", "", a.bind(), {.compact = true})}),
                          ui::labelled("long", ui::label("long-label", "A much longer label"),
                                       {ui::field("b", "", b.bind(), {.compact = true})}),
                          ui::labelled("tick-row", ui::label("tick-label", ""),
                                       {ui::checkbox("tick", "Tick", c.bind())}),
                          ui::label("heading", "A heading is not aligned")}));
    tree.measure([](std::string_view text) { return 8.0f * static_cast<float>(text.size()); });
    tree.layout(400, 300);
    auto first = tree.find("a")->bounds, second = tree.find("b")->bounds;
    check(first.y == tree.find("short-label")->bounds.y, "a label and its control share a line");
    check(tree.find("short-label")->bounds.width == 19 * 8 + 4 && first.x == second.x &&
              tree.find("tick")->bounds.x == first.x,
          "every label in a grid is as wide as the widest, so the controls line up");
    check(first.x + first.width == 400 - 8, "a field takes the rest of its line");
    check(tree.find("heading")->bounds.width == 400 - 16, "a heading spans the grid");
    tree.measure({});
    tree.layout(400, 300);
    check(tree.find("short-label")->bounds.width == (400.0f - 16) * 2 / 5,
          "with no text measure the label column is two fifths of the row");
  }
  {
    // A scroll bar: its arrows move a row, the channel a page, and the thumb drags, including
    // across the view rebuilds an application makes after each input.
    std::vector<ui::Element> rows;
    for (int index = 0; index < 40; ++index) {
      rows.push_back(ui::label("row" + std::to_string(index), "Row"));
    }
    auto view = [&] { return ui::scroll("list", rows, 200); };
    ui::Tree tree;
    tree.update(view());
    tree.layout(300, 216);
    auto held = [&] { return ui::ScrollRegion::held(tree, *tree.find("list")); };
    auto sunk = [&] { return ui::ScrollRegion::sunk(tree, *tree.find("list")); };
    auto bar = ui::ScrollBar::of(*tree.find("list"));
    check(bar.shown && bar.bar.width == 15 && bar.thumb.width == 13 && bar.thumb.height >= 8,
          "overflowing content has a 15-unit bar with a thumb inset one unit");

    check(tree.press(bar.down.x + 2, bar.down.y + 2) &&
              ui::ScrollRegion::offset(*tree.find("list")) == 18 && held() == ui::ScrollPart::Down,
          "the down arrow moves a row and is held");
    check(tree.repeating() && sunk() && tree.repeat() &&
              ui::ScrollRegion::offset(*tree.find("list")) == 36,
          "a held arrow repeats");
    tree.update(view());
    check(tree.repeating(), "an update keeps the arrow held");
    check(tree.hover(bar.channel.x + 2, bar.channel.y + 30) && !sunk() && !tree.repeat() &&
              ui::ScrollRegion::offset(*tree.find("list")) == 36,
          "off the arrow, it rises and pauses");
    check(tree.hover(bar.down.x + 2, bar.down.y + 2) && tree.repeat() &&
              ui::ScrollRegion::offset(*tree.find("list")) == 54,
          "and back on it, carries on");
    check(tree.release(bar.down.x + 2, bar.down.y + 2) && tree.captured().empty() &&
              !tree.repeating(),
          "and lets go on release");
    tree.press(bar.up.x + 2, bar.up.y + 2);
    while (tree.repeat()) {
    }
    check(ui::ScrollRegion::offset(*tree.find("list")) == 0 && tree.repeating(),
          "repeating stops moving at the end, while still held");
    tree.release(bar.up.x + 2, bar.up.y + 2);
    tree.press(bar.down.x + 2, bar.down.y + 2);
    tree.release(bar.down.x + 2, bar.down.y + 2);

    bar = ui::ScrollBar::of(*tree.find("list"));
    float grab = bar.thumb.y + 2;
    check(tree.press(bar.thumb.x + 2, grab) && held() == ui::ScrollPart::Thumb,
          "a press on the thumb takes hold of it");
    tree.update(view());
    check(held() == ui::ScrollPart::Thumb, "an update keeps the drag");
    check(tree.hover(bar.thumb.x + 2, grab + 40) &&
              ui::ScrollRegion::offset(*tree.find("list")) > 18,
          "and moving the pointer drags the content");
    tree.release(bar.thumb.x + 2, grab + 40);

    tree.hover(bar.bar.x + 2, bar.channel.y + bar.channel.height / 2);
    check(ui::names(tree.hovered(), "list"), "the pointer anywhere on the bar marks it pointed at");
    check(tree.unhover() && tree.hovered().empty(), "and leaving the window clears it");

    bar = ui::ScrollBar::of(*tree.find("list"));
    float bottom = bar.channel.y + bar.channel.height - 2;
    float before = ui::ScrollRegion::offset(*tree.find("list"));
    check(tree.press(bar.channel.x + 2, bottom) &&
              ui::ScrollRegion::offset(*tree.find("list")) > before &&
              held() == ui::ScrollPart::PageDown && tree.repeating(),
          "a press in the channel moves a page and is held");
    tree.hover(bar.channel.x + 2, bar.channel.y + 1);
    before = ui::ScrollRegion::offset(*tree.find("list"));
    check(!tree.repeat() && ui::ScrollRegion::offset(*tree.find("list")) == before,
          "with the pointer above the thumb, a channel press held below it pauses");
    tree.hover(bar.channel.x + 2, bottom);
    int pages = 0;
    while (tree.repeat() && pages < 100) {
      ++pages;
    }
    auto moved = ui::ScrollBar::of(*tree.find("list"));
    check(pages > 0 && pages < 100 && moved.thumb.y + moved.thumb.height > bottom,
          "and back below it, pages until the thumb reaches the pointer");
    check(tree.release(bar.channel.x + 2, bottom) && !tree.repeating(), "releasing lets go");
  }
  {
    // A node is named by the path of keys from the root, so a key only has to tell siblings apart,
    // and an element with none takes its role and its place among unkeyed siblings of that role.
    ui::State<std::string> first("one"), second("two");
    ui::State<bool> greeting(false);
    auto group = [](std::string key, ui::State<std::string> &value) {
      return ui::row(
          std::move(key),
          {ui::label({}, "Name"), ui::field("value", "Value", value.bind(), {.compact = true})});
    };
    auto view = [&] {
      std::vector<ui::Element> children;
      if (greeting.get()) {
        children.push_back(ui::label({}, "Hello"));
      }
      children.push_back(group("first", first));
      children.push_back(group("second", second));
      children.push_back(ui::field({}, "Note", first.bind(), {.compact = true}));
      return ui::column({}, std::move(children));
    };
    ui::Tree tree;
    check(tree.update(view()), "the same keys can be used in different places");
    tree.layout(300, 200);
    check(tree.root().id == "#column0" && tree.find("#column0/second/value") &&
              tree.find("second/value") && tree.find("#column0/first/#label0") &&
              tree.find("#field0"),
          "paths join keys, made ones included, and find matches a path's end");
    check(tree.find("value") == tree.find("first/value"),
          "a key several nodes end with finds the first in declaration order");
    tree.act("second/value", ui::Act::Focus);
    tree.key(ui::Key::Home);
    greeting.set(true);
    tree.update(view());
    check(tree.focus() == "#column0/second/value" &&
              ui::TextField::caret(*tree.find("second/value")) == 0,
          "an unkeyed sibling of another role coming and going keeps the rest");
    tree.act("#field0", ui::Act::Focus);
    greeting.set(false);
    tree.update(view());
    check(tree.focus() == "#column0/#field0", "made keys count only the siblings of their role");
    check(!tree.update(ui::column("root", {ui::label("same", "A"), ui::label("same", "B")})) &&
              !tree.update(ui::column("root", {ui::label("a/b", "A")})) &&
              !tree.update(ui::column("root", {ui::label("#label0", "A")})),
          "keys are unique among siblings, have no slash and are not made ones");
  }
  {
    // A list makes only the rows it shows, and those input is on, keyed by index.
    ui::Lifetime owner;
    size_t count = 1000, built = 0;
    std::vector<int> pressed(count, 0);
    auto view = [&] {
      return ui::column("root",
                        {ui::list(
                            "list", count, 20,
                            [&](size_t index) {
                              ++built;
                              return ui::button({}, "Row " + std::to_string(index),
                                                {owner.token(), [&, index] { ++pressed[index]; }});
                            },
                            180)});
    };
    ui::Tree tree;
    tree.update(view());
    tree.layout(300, 200);
    auto rows = [&] { return tree.find("list")->children.size(); };
    check(rows() == 9 && built == 9 && tree.find("list/8") && !tree.find("list/9"),
          "a list makes only the rows in view, keyed by index");
    check(tree.semantics("list")->value == "1000 rows" &&
              tree.semantics("list")->maximum == 1000 * 20 - 180,
          "it reports how many rows it has and how far it scrolls");
    tree.layout(300, 200);
    check(built == 9, "laying out again makes no rows while the same ones show");
    tree.key(ui::Key::Tab);
    check(tree.focus() == "root/list/0/#button0" || tree.focus() == "root/list/0",
          "Tab reaches the first row");
    for (int presses = 0; presses < 12; ++presses) {
      tree.key(ui::Key::Down);
    }
    check(ui::names(tree.focus(), "list/12") && tree.find("list/12") &&
              ui::ScrollRegion::offset(*tree.find("list")) == 13 * 20 - 180,
          "Down moves focus through the rows, scrolling the next into view");
    tree.key(ui::Key::End);
    check(ui::names(tree.focus(), "list/999") && rows() <= 10,
          "End reaches the last row, making only the rows then in view");
    tree.key(ui::Key::Enter);
    check(pressed[999] == 1, "the row's button works");
    auto box = tree.find("list")->bounds;
    tree.wheel(box.x + 4, box.y + 4, -100000);
    check(tree.find("list/0") && tree.find("list/999") && ui::names(tree.focus(), "list/999"),
          "a focused row scrolled out of view is kept");
    tree.update(view());
    check(ui::names(tree.focus(), "list/999"), "a rebuild keeps focus on a row out of view");
    count = 5;
    tree.update(view());
    check(tree.focus().empty() && rows() == 5, "focus on a row the list no longer has goes");
  }
  {
    // What an accessibility provider sees of a tree, and what it can ask of it.
    ui::Lifetime owner;
    ui::State<bool> ticked(true);
    ui::State<float> level(5);
    ui::State<std::string> chosen("One"), secret("abc");
    int pressed = 0;
    auto view = [&] {
      auto name = ui::field("secret", "Password", secret.bind(), {.compact = true, .secret = true});
      auto ok = ui::defaultButton("ok", "OK", {owner.token(), [&] { ++pressed; }});
      ok.tooltip = "Saves it";
      return ui::column("root", {ui::label("heading", "Heading"),
                                 ui::checkbox("tick", "Tick", ticked.bind()),
                                 ui::slider("level", "Level", level.bind(), 0, 10, 1, 5),
                                 ui::comboBox("pick", {"One", "Two"}, chosen.bind()),
                                 std::move(name), std::move(ok)});
    };
    ui::Tree tree;
    tree.update(view());
    tree.layout(300, 300);
    auto all = tree.accessible();
    check(all.id == "root" && all.semantics.role == ui::Role::Column && all.children.size() == 6 &&
              all.children[0].semantics.name == "Heading" && !all.children[0].semantics.focusable,
          "the accessible tree follows the declaration, with each node's role and name");
    check(tree.semantics("tick")->checked == ui::Checked::On &&
              tree.semantics("level")->current == 5 && tree.semantics("level")->maximum == 10 &&
              tree.semantics("level")->value == "5" && tree.semantics("pick")->value == "One" &&
              tree.semantics("pick")->options.size() == 2,
          "values and states come from the bindings");
    check(tree.semantics("secret")->secret && tree.semantics("secret")->value == "***",
          "a secret field's value stays masked");
    check(tree.semantics("ok")->isDefault && tree.semantics("ok")->description == "Saves it",
          "the default button says so, and a tooltip describes it");
    check(!tree.act("heading", ui::Act::Focus) && tree.act("level", ui::Act::Focus) &&
              ui::names(tree.focus(), "level") && tree.semantics("level")->focused,
          "Focus moves focus to what can take it");
    check(tree.act("level", ui::Act::Increment) && level.get() == 6 &&
              tree.act("level", ui::Act::Decrement) && level.get() == 5,
          "a slider moves a step either way");
    check(tree.act("pick", ui::Act::Expand) && tree.semantics("pick")->expanded &&
              tree.act("pick", ui::Act::Collapse) && !tree.semantics("pick")->expanded &&
              chosen.get() == "One",
          "a combo box's list opens and closes without choosing");
    check(tree.act("ok", ui::Act::Activate) && pressed == 1 &&
              !tree.act("heading", ui::Act::Activate),
          "Activate presses a button, and does nothing to a label");
  }
  {
    // Scrolling is the region's own: its bar takes presses without moving focus, the keys a focused
    // control has no use for go on to it, and the wheel passes over what does not take it.
    ui::Lifetime owner;
    ui::State<std::string> text("");
    ui::State<float> level(0);
    std::vector<ui::Element> rows;
    rows.push_back(ui::field("name", "Name", text.bind(), {.compact = true}));
    auto off = ui::slider("off", "Off", level.bind(), 0, 10, 1, 1);
    off.enabled = false;
    rows.push_back(std::move(off));
    for (int index = 0; index < 40; ++index) {
      rows.push_back(ui::button("row" + std::to_string(index), "Row", {owner.token(), [] {}}));
    }
    ui::Tree tree;
    tree.update(ui::scroll("list", rows, 200));
    tree.layout(300, 216);
    auto offset = [&] { return ui::ScrollRegion::offset(*tree.find("list")); };
    tree.key(ui::Key::Tab);
    check(ui::names(tree.focus(), "name") && tree.key(ui::Key::Down) && offset() == 18,
          "Down in a field scrolls the region around it");
    check(tree.key(ui::Key::Up) && offset() == 0 && tree.key(ui::Key::Up) && offset() == 0,
          "and the region takes Up at its end too");
    auto bar = ui::ScrollBar::of(*tree.find("list"));
    tree.press(bar.down.x + 2, bar.down.y + 2);
    tree.release(bar.down.x + 2, bar.down.y + 2);
    check(ui::names(tree.focus(), "name") && offset() == 18,
          "a press on the bar leaves focus where it was");
    auto slider = tree.find("off")->bounds;
    check(tree.wheel(slider.x + 4, slider.y + 4, 40) && offset() == 58 && level.get() == 0,
          "the wheel over a disabled slider scrolls the region");
  }
  {
    // So does the wheel over an enabled slider, which only one declared to take it steps.
    ui::Lifetime owner;
    ui::State<float> level(5);
    auto view = [&](ui::SliderWheel wheel) {
      std::vector<ui::Element> rows;
      rows.push_back(ui::slider("level", "Level", level.bind(), 0, 10, 1, 1, {},
                                ui::Orientation::Horizontal, wheel));
      for (int index = 0; index < 40; ++index) {
        rows.push_back(ui::button("row" + std::to_string(index), "Row", {owner.token(), [] {}}));
      }
      return ui::scroll("list", std::move(rows), 200);
    };
    ui::Tree tree;
    tree.update(view(ui::SliderWheel::Ignore));
    tree.layout(300, 216);
    auto offset = [&] { return ui::ScrollRegion::offset(*tree.find("list")); };
    auto slider = tree.find("level")->bounds;
    check(tree.wheel(slider.x + 4, slider.y + 4, 40) && offset() == 40 && level.get() == 5,
          "the wheel over a slider scrolls the region and leaves the slider alone");
    tree.wheel(slider.x + 4, 100, -40);
    tree.update(view(ui::SliderWheel::Step));
    tree.layout(300, 216);
    slider = tree.find("level")->bounds;
    check(offset() == 0 && tree.wheel(slider.x + 4, slider.y + 4, 40) && offset() == 0 &&
              level.get() == 4,
          "and one declared to take it moves a step a detent instead");
  }
  {
    // A slider from 0 to 100 in whole steps, operated by keys, pointer and, as it is declared to
    // take it, the wheel.
    ui::Lifetime owner;
    ui::State<float> value(50);
    int changes = 0;
    ui::Tree tree;
    auto view = [&] {
      auto slider = ui::slider("level", "Level", value.bind(), 0, 100, 1, 10,
                               {owner.token(), [&] { ++changes; }}, ui::Orientation::Vertical,
                               ui::SliderWheel::Step);
      slider.height = 111;
      return ui::column("root", {std::move(slider)});
    };
    tree.update(view());
    tree.layout(40, 200);
    auto node = tree.find("level");
    check(node && node->bounds.height == 111, "a slider is as tall as it declares");
    auto bar = ui::Trackbar::of(*node);
    check(bar.travel == 100 && bar.thumb.y == node->bounds.y + 50 &&
              bar.thumb.width == ui::Trackbar::kThumbWidth,
          "its thumb sits halfway down its travel at half its range");
    check(bar.thumb.x + bar.thumb.width / 2 == bar.channel.x + bar.channel.width / 2 + 0.5f ||
              bar.thumb.x + bar.thumb.width / 2 == bar.channel.x + bar.channel.width / 2 - 0.5f,
          "and is centred on the channel to the unit");

    tree.key(ui::Key::Tab);
    check(ui::names(tree.focus(), "level"), "Tab reaches a slider");
    check(tree.key(ui::Key::Up) && value.get() == 51 && changes == 1, "Up moves a step up");
    check(tree.key(ui::Key::PageDown) && value.get() == 41, "Page Down moves a page down");
    check(tree.key(ui::Key::End) && value.get() == 100, "End goes to the maximum");
    check(!tree.key(ui::Key::Up) && value.get() == 100 && changes == 3,
          "Up at the maximum changes nothing and runs nothing");
    check(tree.key(ui::Key::Home) && value.get() == 0, "Home goes to the minimum");
    check(!tree.key(ui::Key::Space) && tree.pressed().empty(), "Space does not hold a slider");

    // A press beside the thumb jumps it there, and the drag carries on from the middle.
    auto top = node->bounds.y;
    check(tree.press(20, top + 5.5f) && value.get() == 100 && ui::names(tree.captured(), "level"),
          "a press at the top jumps the thumb to the maximum and holds it");
    check(tree.hover(20, top + 5.5f + 25) && value.get() == 75, "dragging down lowers it");
    check(tree.hover(300, top + 1000) && value.get() == 0,
          "a drag past the end, anywhere across, stops at the minimum");
    check(tree.release(300, top + 1000) && tree.pressed().empty() && value.get() == 0,
          "releasing lets go without changing it");
    tree.hover(20, top + 5.5f + 50);
    check(value.get() == 0, "and the thumb no longer follows the pointer");

    // Taking hold of the thumb itself keeps the point it was taken by under the pointer.
    bar = ui::Trackbar::of(*tree.find("level"));
    check(tree.press(20, bar.thumb.y + 1) && value.get() == 0,
          "a press on the thumb moves nothing");
    tree.hover(20, bar.thumb.y + 1 - 30);
    check(value.get() == 30, "and a drag moves it by as far as the pointer went");
    tree.release(20, bar.thumb.y + 1 - 30);

    check(tree.wheel(20, top + 20, -40) && value.get() == 31, "the wheel away moves a step up");
    check(tree.wheel(20, top + 20, 40) && value.get() == 30, "and toward, a step down");

    // A touchpad scrolls by fractions of a detent, which add up to a step.
    check(!tree.wheel(20, top + 20, -15) && !tree.wheel(20, top + 20, -15) && value.get() == 30,
          "fractions of a detent move nothing yet");
    check(tree.wheel(20, top + 20, -15) && value.get() == 31, "until they make a whole one");
    check(!tree.wheel(20, top + 20, 10) && value.get() == 31,
          "and what is left counts toward the next");
    tree.wheel(20, top + 20, 35);
    check(value.get() == 30, "in either direction");

    value.set(33.4f);
    tree.update(view());
    check(tree.key(ui::Key::Up) && value.get() == 34, "a value between steps moves to whole steps");

    // The value is the application's, so a changed binding moves the thumb.
    value.set(100);
    tree.update(view());
    check(ui::Trackbar::of(*tree.find("level")).thumb.y == tree.find("level")->bounds.y,
          "a thumb at the maximum is at the top");
  }
  editing();
  finishing();
  horizontalSliders();
  sliderForm();
  mapForm();
  zoneForm();
  titledChoicesForm();
  fileForm();
  choices();
  menus();
  popupLists();
  colorPicker();
  controls();
  savingEdits();
  pages();
  replacingPages();
  fixedFooter();
  formLayout();
  spinBoxes();
  listBoxes();
  richForm();
  lengths();
  textGrowth();
  flows();
  cursors();
  appearance();
  check(ui::Faces::open(kFamily, 12, 120) != nullptr, "the text fixtures' family is installed");
  icons();
  batteryAlignment();
  tabControls();
  graphsAndMeters();
  images();
  outlines();
  hudOutline();
  schemeKnobs();
  layersAndHud();
  choicePainting();
  secretPainting();
  popupPainting();
  colorPainting(output);
  damage();
  tablePainting(output);
  browserPainting(output);
  raster(output);
  std::printf("Declarative controls: %d failures\n", failures);
  return failures != 0;
}
} // namespace desktop::settings
int main(int argc, char **argv) { return desktop::settings::tests(argc > 1 ? argv[1] : nullptr); }
