#include "editor_test.h"

// The vi keys, typed as vi's documentation writes them.
namespace desktop::ui::editor::test {
namespace {
Options vi() {
  Options options;
  options.keys = Keys::Vi;
  return options;
}

void modes() {
  Fixture f("hello world", vi());
  check(f.mode().empty() && f.caret() == 0, "vi starts in normal mode");
  f.keys("ix<Esc>");
  check(f.text() == "xhello world" && f.caret() == 0, "i inserts before the cursor");
  f.keys("ay<Esc>");
  check(f.text() == "xyhello world" && f.caret() == 1, "a appends after it");
  f.keys("A!<Esc>");
  check(f.text() == "xyhello world!" && f.caret() == 13, "A appends at the end of the line");
  f.keys("I> <Esc>");
  check(f.text() == "> xyhello world!", "I inserts at the first non-blank");
  f.keys("onext<Esc>");
  check(f.text() == "> xyhello world!\nnext" && f.place().first == 2, "o opens a line below");
  f.keys("Oabove<Esc>");
  check(f.text() == "> xyhello world!\nabove\nnext", "O opens a line above");
  f.keys("i");
  check(f.mode() == "-- INSERT --", "the status line names insert mode");
  f.keys("<Esc>v");
  check(f.mode() == "-- VISUAL --", "and visual mode");
  f.keys("<Esc>");
  check(f.mode().empty(), "Escape leaves visual mode");
  f.keys("3ix<Esc>");
  check(f.text() == "> xyhello world!\naboxxxve\nnext", "a count repeats what is inserted");
}

void motions() {
  Fixture f("one two.three  four\n\nfive (six [seven]) eight", vi());
  f.keys("w");
  check(f.caret() == 4, "w goes to the next word");
  f.keys("w");
  check(f.caret() == 7, "punctuation is a word of its own");
  f.keys("W");
  check(f.caret() == 15, "W goes past punctuation");
  f.keys("b");
  check(f.caret() == 8, "b goes back to a word's start");
  f.keys("e");
  check(f.caret() == 12, "e goes to a word's end");
  f.keys("0");
  check(f.caret() == 0, "0 goes to the start of the line");
  f.keys("$");
  check(f.caret() == 18, "$ goes to the last character");
  f.keys("j");
  check(f.caret() == 20, "j goes down onto an empty line");
  f.keys("j");
  check(f.caret() == 44, "and keeps to the end of the line after $");
  f.keys("^fs");
  check(f.caret() == 27, "f finds a character on the line");
  f.keys(";");
  check(f.caret() == 32, "; finds it again");
  f.keys(",");
  check(f.caret() == 27, ", finds it back");
  f.keys("0tz");
  check(f.caret() == 21, "a failed search leaves the cursor");
  f.keys("t]");
  check(f.caret() == 36, "t stops before the character");
  f.keys("%");
  check(f.caret() == 31, "% goes to the matching bracket");
  f.keys("gg");
  check(f.caret() == 0, "gg goes to the first line");
  f.keys("G");
  check(f.place().first == 3, "G goes to the last line");
  f.keys("2G");
  check(f.place().first == 2, "a count with G goes to that line");
  f.keys("gg}");
  check(f.caret() == 20, "} goes to the next empty line");
  f.keys("3l");
  check(f.caret() == 20, "l does not leave an empty line");
  f.keys("gg2w");
  check(f.caret() == 7, "a count repeats a motion");
  f.keys("gg<M-Right>");
  check(f.caret() == 4 && f.mode().empty(), "Alt+Right goes a word, as Shift+Right does");
  f.keys("i<M-Right><M-Left>");
  check(f.caret() == 4 && f.mode() == "-- INSERT --", "and stays in insert mode");

  Fixture words("one two three four", vi());
  words.keys("wi<M-Del>");
  check(words.text() == "one  three four" && words.mode() == "-- INSERT --",
        "Alt+Delete in insert mode deletes to the end of a word");
  words.keys("<M-BS>");
  check(words.text() == " three four" && words.mode() == "-- INSERT --",
        "and Alt+Backspace to the start of one, as C-w does");
}

void operators() {
  Fixture f("one two three\nfour five\nsix", vi());
  f.keys("dw");
  check(f.text() == "two three\nfour five\nsix", "dw deletes a word and the space after");
  f.keys("cwTWO<Esc>");
  check(f.text() == "TWO three\nfour five\nsix", "cw changes to the end of the word");
  f.keys("$dw");
  check(f.text() == "TWO thre\nfour five\nsix", "dw on a line's last word leaves its newline");
  f.keys("dd");
  check(f.text() == "four five\nsix" && f.caret() == 0, "dd deletes the line");
  check(f.clipboardKeep == window::ClipboardKeep::kCurrent,
        "a deletion reaches the clipboard without joining its history");
  f.keys("p");
  check(f.text() == "four five\nTWO thre\nsix" && f.place().first == 2, "p puts lines below");
  f.keys("yyP");
  check(f.text() == "four five\nTWO thre\nTWO thre\nsix", "yy and P copy a line above");
  check(f.clipboardKeep == window::ClipboardKeep::kHistory, "a yank joins the clipboard's history");
  f.keys("2dd");
  check(f.text() == "four five\nsix", "a count deletes lines");
  f.keys("ggD");
  check(f.text() == "\nsix", "D deletes to the end of the line");
  f.keys("u");
  check(f.text() == "four five\nsix", "u undoes");
  f.keys("<C-r>");
  check(f.text() == "\nsix", "Control+R redoes");
  f.keys("u0x");
  check(f.text() == "our five\nsix", "x deletes a character");
  f.keys("$X");
  check(f.text() == "our fie\nsix", "X deletes the character before");
  f.keys("J");
  check(f.text() == "our fie six", "J joins lines with a space");
  f.keys("0~~");
  check(f.text() == "OUr fie six", "~ switches case and moves on");
  f.keys("rx");
  check(f.text() == "OUx fie six", "r replaces the character");
  f.keys("wgUiw");
  check(f.text() == "OUx FIE six", "gUiw capitalizes a word");
  f.keys(">>");
  check(f.text() == "    OUx FIE six", "> indents a line");
  f.keys("<<");
  check(f.text() == "OUx FIE six", "< outdents it");
  f.keys("wciwfoo<Esc>");
  check(f.text() == "OUx foo six", "ciw changes the word under the cursor");
  f.keys("0d2w");
  check(f.text() == "six", "counts after an operator multiply");

  Fixture objects("call(a, (b), \"c d\") x\n\npara one\npara two\n\nlast", vi());
  objects.keys("f,di(");
  check(objects.text().starts_with("call() x"), "di( empties the brackets around the cursor");
  objects.keys("u0f\"di\"");
  check(objects.text().starts_with("call(a, (b), \"\") x"), "di\" empties a quoted string");
  objects.keys("u0fbda(");
  check(objects.text().starts_with("call(a, , \"c d\") x"), "da( takes the brackets too");
  objects.keys("u3jdap");
  check(objects.text() == "call(a, (b), \"c d\") x\n\nlast", "dap deletes a paragraph");
  objects.keys("u0ggdt,");
  check(objects.text().starts_with(", (b)"), "dt deletes up to a character");
}

void visual() {
  Fixture f("one two three\nfour five\nsix", vi());
  f.keys("wvwd");
  check(f.text() == "one hree\nfour five\nsix", "v selects to and including the cursor");
  f.keys("u0Vjd");
  check(f.text() == "six", "V selects whole lines");
  f.keys("u<C-v>jlld");
  check(f.text() == " two three\nr five\nsix", "Control+V selects a block");
  f.keys("u");
  f.keys("gg<C-v>jIx <Esc>");
  check(f.text() == "x one two three\nx four five\nsix", "a block's insert goes onto each line");
  f.keys("ggVjy");
  check(f.clipboard == "x one two three\nx four five\n", "a visual yank reaches the clipboard");
  f.keys("Gp");
  check(f.text() == "x one two three\nx four five\nsix\nx one two three\nx four five",
        "and puts as lines");
  f.keys("ggwviwU");
  check(f.text().starts_with("x ONE"), "U capitalizes what is selected");
  f.keys("gv");
  check(f.mode() == "-- VISUAL --", "gv selects again");
  f.keys("<Esc>");
}

void repeating() {
  Fixture f("a b c d e f", vi());
  f.keys("dw.");
  check(f.text() == "c d e f", ". repeats a deletion");
  f.keys("2.");
  check(f.text() == "e f", "with a count of its own");
  f.keys("ciwX<Esc>w.");
  check(f.text() == "X X", "and repeats a change with what was typed");
  f.keys("A;<Esc>0.");
  check(f.text() == "X X;;", "and an append");

  Fixture macro("1\n2\n3\n4", vi());
  macro.keys("qaA!<Esc>jq");
  check(macro.mode().empty(), "q stops recording");
  macro.keys("@a@@");
  check(macro.text() == "1!\n2!\n3!\n4", "@a plays a macro and @@ plays it again");
  macro.keys("<C-a>");
  check(macro.text() == "1!\n2!\n3!\n5", "Control+A adds one to a number");
  macro.keys("5<C-x>");
  check(macro.text() == "1!\n2!\n3!\n0", "Control+X subtracts");
}

void registers() {
  Fixture f("one\ntwo\nthree", vi());
  f.keys("\"ayyj\"byy");
  f.keys("G\"ap\"bp");
  check(f.text() == "one\ntwo\nthree\none\ntwo", "named registers hold what was yanked");
  f.keys("gg\"Ayy");
  f.keys("G\"ap");
  check(f.text() == "one\ntwo\nthree\none\ntwo\none\none", "a capital name appends");
  f.keys("ggyy\"_dd");
  check(f.clipboard == "one\n", "the black hole register leaves the clipboard alone");
  f.clipboard = "from elsewhere";
  f.keys("P");
  check(f.text().starts_with("from elsewheretwo"), "p puts what another program copied");
  f.keys("u");
  f.clipboard = "a line\n";
  f.keys("P");
  check(f.text().starts_with("a line\ntwo"), "and text ending with a newline as lines");
}

void marks() {
  Fixture f("one\ntwo\nthree\nfour", vi());
  f.keys("jlmaG");
  f.keys("'a");
  check(f.caret() == 4, "' goes to a mark's line");
  f.keys("G`a");
  check(f.caret() == 5, "` goes to the mark itself");
  f.keys("``");
  check(f.place().first == 4, "`` goes back to before the jump");
}

void searching() {
  Fixture f("alpha beta\ngamma beta\nalpha", vi());
  f.keys("/beta<CR>");
  check(f.caret() == 6, "/ finds a pattern");
  f.keys("n");
  check(f.caret() == 17, "n finds the next match");
  f.keys("N");
  check(f.caret() == 6, "N finds the one before");
  f.keys("gg*");
  check(f.caret() == 22, "* finds the word under the cursor");
  f.keys("#");
  check(f.caret() == 0, "# finds it back");
  f.keys("/\\(gam\\|bet\\)a<CR>");
  check(f.caret() == 6, "vi's alternation and groups work");
  f.keys("/zzz<CR>");
  check(f.status() == "E486: Pattern not found: zzz", "a missing pattern says so");
}

void commands() {
  Fixture f("one\ntwo one\nthree", vi());
  f.keys(":3<CR>");
  check(f.place().first == 3, ":3 goes to line 3");
  f.keys(":%s/one/1/g<CR>");
  check(f.text() == "1\ntwo 1\nthree", ":s substitutes");
  f.keys("u:2s/\\(t\\)wo/\\1oo/<CR>");
  check(f.text() == "one\ntoo one\nthree", "with vi's groups");
  f.keys(":g/one/d<CR>");
  check(f.text() == "three", ":g deletes each line matching");
  f.keys("u");
  check(f.text() == "one\ntoo one\nthree", "and undoes as one change");
  f.keys(":q<CR>");
  check(f.status().starts_with("E37") && f.requests.empty(), ":q refuses to drop changes");
  f.keys(":q!<CR>");
  check(f.requests.size() == 1 && f.requests[0].kind == Request::Kind::Close && f.requests[0].force,
        ":q! closes without saving");
  f.keys(":w<CR>:wq<CR>:w other.txt<CR>");
  check(f.requests.size() == 4 && f.requests[1].kind == Request::Kind::Save &&
            !f.requests[1].close && f.requests[2].kind == Request::Kind::Save &&
            f.requests[2].close && f.requests[3].kind == Request::Kind::SaveAs &&
            f.requests[3].path == "other.txt",
        ":w saves, :wq saves and closes, and :w with a name saves there");
  f.keys(":set nu ts=4 et<CR>");
  auto set = Editor::options(f.node());
  check(set.numbers && set.tabWidth == 4 && set.expandTabs, ":set changes options");
  f.keys(":set bogus<CR>");
  check(f.status() == "E518: Unknown option: bogus", "and says which it does not know");
  f.keys(":sort<CR>");
  check(f.text() == "one\nthree\ntoo one", ":sort sorts the lines");
  f.keys(":frob<CR>");
  check(f.status() == "E492: Not an editor command: frob", "an unknown command says so");
}

void replacing() {
  Fixture f("abcdef", vi());
  f.keys("lRxy<BS><BS>z<Esc>");
  check(f.text() == "azcdef", "R overwrites, and Backspace brings back what it replaced");
  f.keys("0yiwP");
  check(f.text() == "azcdefazcdef", "yiw yanks a word");
}
} // namespace

void vi() {
  modes();
  motions();
  operators();
  visual();
  repeating();
  registers();
  marks();
  searching();
  commands();
  replacing();
}
} // namespace desktop::ui::editor::test
