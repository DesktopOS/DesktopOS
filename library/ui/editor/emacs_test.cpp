#include "editor_test.h"

// The Emacs keys, written as Emacs writes them: C-x is <C-x> and M-f is <M-f>.
namespace desktop::ui::editor::test {
namespace {
Options emacs() {
  Options options;
  options.keys = Keys::Emacs;
  return options;
}

void moving() {
  Fixture f("one two three\nfour five\nsix", emacs());
  f.keys("<C-f><C-f>");
  check(f.caret() == 2, "C-f moves forward");
  f.keys("<C-b>");
  check(f.caret() == 1, "C-b moves back");
  f.keys("<M-f>");
  check(f.caret() == 3, "M-f goes to the end of the word");
  f.keys("<M-f>");
  check(f.caret() == 7, "and the next");
  f.keys("<M-b>");
  check(f.caret() == 4, "M-b goes to a word's start");
  f.keys("<C-e>");
  check(f.caret() == 13, "C-e goes to the end of the line");
  f.keys("<C-a>");
  check(f.caret() == 0, "C-a goes to its start");
  f.keys("<C-n>");
  check(f.place().first == 2, "C-n goes to the next line");
  f.keys("<C-p>");
  check(f.place().first == 1, "C-p goes back");
  f.keys("<M->>");
  check(f.caret() == f.text().size(), "M-> goes to the end");
  f.keys("<M-<>");
  check(f.caret() == 0, "M-< goes to the start");
  f.keys("<C-u>3<C-f>");
  check(f.caret() == 3, "C-u with digits gives a count");
  f.keys("<C-u><C-f>");
  check(f.caret() == 7, "C-u alone is four");
  f.keys("<M-2><C-b>");
  check(f.caret() == 5, "M- with a digit is a count too");
  f.keys("<M-<><M-Right><M-Right><M-Left>");
  check(f.caret() == 4, "M-<right> and M-<left> go by a word");
  f.keys("<M-g>g3<CR>");
  check(f.place().first == 3, "M-g g goes to a line");
}

void killing() {
  Fixture word("one two", emacs());
  word.keys("<M-Del>");
  check(word.text() == " two" && word.clipboard == "one", "M-<delete> kills a word, as M-d does");

  Fixture f("one two three\nfour five\nsix", emacs());
  f.keys("<C-k>");
  check(f.text() == "\nfour five\nsix" && f.clipboard == "one two three" &&
            f.clipboardKeep == window::ClipboardKeep::kHistory,
        "C-k kills the rest of the line, onto the clipboard and its history");
  f.keys("<C-k>");
  check(f.text() == "four five\nsix" && f.clipboard == "one two three\n" &&
            f.clipboardKeep == window::ClipboardKeep::kAmend,
        "and again the newline, joining the kill and amending the history");
  f.keys("<C-y>");
  check(f.text() == "one two three\nfour five\nsix", "C-y yanks it back");
  f.keys("<M-d>");
  check(f.text() == "one two three\n five\nsix", "M-d kills a word");
  f.keys("<C-y><M-y>");
  check(f.text() == "one two three\none two three\n five\nsix",
        "M-y replaces the yank with the kill before it");
  f.keys("<C-p><C-a><C-SPC><C-n><C-w>");
  check(f.text() == "one two three\n five\nsix", "C-w kills the region");
  f.keys("<C-x>h<M-w>");
  check(f.clipboard == f.text() && f.selected().empty(), "M-w copies the region and ends it");
  f.clipboard = "elsewhere";
  f.keys("<M-<><C-y>");
  check(f.text().starts_with("elsewhere"), "C-y yanks what another program copied");
  f.keys("<C-/>");
  check(f.text() == "one two three\n five\nsix", "C-/ undoes");
  f.keys("<C-a><M-DEL>");
  check(f.text() == "one two three\n five\nsix", "M-DEL at the start does nothing");
  f.keys("<C-e><M-DEL>");
  check(f.text() == "one two \n five\nsix", "M-DEL kills the word before");
}

void editing() {
  Fixture f("abc def\n  ghi", emacs());
  f.keys("<C-f><C-t>");
  check(f.text() == "bac def\n  ghi", "C-t transposes characters");
  f.keys("<C-a><M-f><M-t>");
  check(f.text() == "def bac\n  ghi", "M-t transposes words");
  f.keys("<C-a><M-u>");
  check(f.text() == "DEF bac\n  ghi", "M-u capitalizes a word");
  f.keys("<M-c>");
  check(f.text() == "DEF Bac\n  ghi", "M-c capitalizes its first letter");
  f.keys("<C-n><M-m>");
  check(f.caret() == 10, "M-m goes to the indentation");
  f.keys("<M-^>");
  check(f.text() == "DEF Bac ghi", "M-^ joins the line to the one before");
  f.keys("<C-a><C-o>");
  check(f.text() == "\nDEF Bac ghi" && f.caret() == 0, "C-o opens a line");
  f.keys("<C-d>x");
  check(f.text() == "xDEF Bac ghi", "C-d deletes forward");
  f.keys("<C-q><Tab>");
  check(f.text() == "x\tDEF Bac ghi", "C-q inserts the next key itself");
  f.keys("<C-e>   <M-\\>");
  check(f.text() == "x\tDEF Bac ghi", "M-\\ deletes white space around point");
  f.keys("<M-z>B");
  check(f.text() == "x\tDEF Bac ghi", "M-z with nothing ahead fails");
  f.keys("<C-a><M-z>B");
  check(f.text() == "ac ghi", "M-z kills up to and through a character");
}

void searching() {
  Fixture f("alpha beta\ngamma Beta\nbeta", emacs());
  f.keys("<C-s>beta");
  check(f.selected() == "beta" && f.status() == "I-search: beta", "C-s searches as it is typed");
  f.keys("<C-s>");
  check(f.selection().first() == 17, "and C-s again finds the next, ignoring case");
  f.keys("<CR>");
  check(f.caret() == 21 && f.selected().empty(), "RET ends it at the match");
  f.keys("<C-r>alpha<CR>");
  check(f.caret() == 0, "C-r searches back");
  f.keys("<C-s>zz");
  check(f.status() == "Failing I-search: zz", "a failing search says so");
  f.keys("<C-g><C-g>");
  check(f.caret() == 0 && f.status() == "Quit", "C-g leaves it where it began");

  f.keys("<M-%>beta<CR>BETA<CR>yn!");
  check(f.text() == "alpha BETA\ngamma Beta\nBETA", "M-% asks at each match");
  check(f.status() == "Replaced 2 occurrences", "and says how many it replaced");
  f.keys("<C-/>");
  check(f.text() == "alpha beta\ngamma Beta\nbeta", "and is one undo step");

  f.keys("<M-x>goto<Tab>");
  check(f.status() == "M-x goto-line", "Tab completes a command's name");
  f.keys("<CR>2<CR>");
  check(f.place().first == 2, "and M-x runs it");
}

void files() {
  Fixture f("text", emacs());
  f.keys("<C-x><C-s><C-x><C-w>out.txt<CR><C-x><C-c>");
  check(f.requests.size() == 3 && f.requests[0].kind == Request::Kind::Save &&
            f.requests[1].kind == Request::Kind::SaveAs && f.requests[1].path == "out.txt" &&
            f.requests[2].kind == Request::Kind::Close,
        "C-x C-s saves, C-x C-w writes elsewhere and C-x C-c closes");
  f.keys("<C-x>");
  check(f.mode() == "C-x-", "a prefix shows while it waits");
  f.keys("<C-g>");
  check(f.mode().empty(), "C-g clears it");
  f.keys("<C-x><D-f>ex");
  check(f.requests.size() == 3 && f.status() == "I-search: ex" && f.mode().empty(),
        "Super+F searches, whatever prefix waits");
}

void typing() {
  Fixture f("", emacs());
  f.keys("hello world");
  f.keys("<C-/>");
  check(f.text().empty(), "typing a few words undoes at once");
  f.keys("abc<C-SPC><C-a>X");
  check(f.text() == "X", "typing replaces an active region");
  f.keys("<C-a><S-Right><S-Right>");
  check(f.selected() == "X", "Shift with a motion selects");
  f.keys("<C-e>");
  check(f.selected().empty(), "and a motion without it ends that");
}
} // namespace

void emacs() {
  moving();
  killing();
  editing();
  searching();
  files();
  typing();
}
} // namespace desktop::ui::editor::test
