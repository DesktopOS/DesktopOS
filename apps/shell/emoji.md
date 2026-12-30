# Emoji picker

Super+Ctrl+Space opens the emoji picker, which types what is chosen into the window in use, wherever
that window takes typing. It is a [HUD surface](../../services/windows.md#hud-surfaces) in the
[launcher](launcher.md)'s colors: a search field, a button for each group, the emoji in a grid that
scrolls, and the name of the one selected or under the pointer.

It opens below the window's [caret](../../services/windows.md#the-caret), or above it where there is
more room there, and stays in place as typing moves the caret. Where the window says of no caret in
view, it opens where the launcher does.

## Behavior

It opens at the emoji used lately, at most two lines of them, newest first, and then every group in
Unicode's order. Typing searches at any time: the search field always has the keyboard, and the grid
shows what matches every word typed, in any order and case. An emoji is found by its name or by
other words for it, so "tada" finds the party popper and "+1" a thumb up, and hyphens, underscores
and colons divide words, so ":thumbs_up:" does too. Names with accents are found without them. What
matches is ordered by:

1. the words are the whole name;
2. each is a word of the name;
3. each is at least another word it is found by;
4. each at least begins a word of the name;
5. each at least begins another word;

then by how lately it was used, then in Unicode's order.

| Key | Effect |
|---|---|
| Arrows, Ctrl+P, Ctrl+N | Move the selection; Up and Down keep to a column |
| Page Up, Page Down | Move it by what is shown |
| Tab, Shift+Tab | The next or previous group |
| Enter | Type the selected emoji and close |
| Shift+Enter | Type it and stay open |
| Escape | Clear the field, or with an empty one, close |
| Super+Ctrl+Space | Close |

A click types an emoji and leaves the picker open for another. What is shown stays where it is as
emoji are typed: those used lately are in their new order the next time it opens or something is
searched for. A press anywhere else closes it, and so does the window it types into going or leaving
the screen.

The wheel or a touchpad over the grid scrolls it by the distance moved, as it does a
[scroll region](../../library/ui/README.md#interaction).

The hand at the end of the groups' buttons is the skin tone, which each click changes to the next.
Emoji that take one are shown and typed in it. One of several people takes the same tone for each.

The tone and the emoji used lately are kept in `/User/State/Shell/Emoji.json`
([program state](../../library/settings.md#program-state)), the emoji without a tone.

## Typing what is chosen

The Shell calls `Compositor.insertText`, which needs `windows:insert`, and the window hears a `text`
event ([inserted text](../../services/windows.md#inserted-text)), so the clipboard is left alone. A
program that does not take the event ignores it. The picker only borrows the window's keyboard, so
the window is typed into while the picker is open.

## The table

[emoji_table.h](emoji_table.h) holds each emoji with its name, words and form with a tone. It is
written by [emoji-table.py](../../tools/emoji-table.py) and checked in. The order, groups and names
are Unicode's
[emoji-test.txt](https://www.unicode.org/Public/17.0.0/emoji/emoji-test.txt), and the words are the
English annotations of CLDR 48, from
[cldr-json](https://github.com/unicode-org/cldr-json/tree/48.0.0/cldr-json) at tag `48.0.0`:
`cldr-annotations-full/annotations/en/annotations.json` and
`cldr-annotations-derived-full/annotationsDerived/en/annotations.json`. Emoji newer than the pinned
[ICU](../../ports/icu/README.md)'s Unicode version are left out, though the
[emoji font](../../fonts/README.md) may draw them. After moving ICU to another Unicode version, download
the files for it and run:

```sh
tools/emoji-table.py emoji-test.txt annotations.json derived-annotations.json apps/shell/emoji_table.h
```

## Code

[emoji.h](emoji.h) reads the table and holds the search, the grid's lines, the selection and what
was used, which `emoji picker` tests on the build machine. [picker.h](picker.h) is the
surface. The table is read the first time the picker opens.

## Limitations

- Names and words are English, whatever the [language](../../library/locale.md) is.
- An emoji of several people cannot be given a different tone for each.
- It opens where the launcher does over a program that says nothing of its caret, as Linux's X11
  programs do not.
- The [Terminal](../../services/terminal.md) draws an emoji joined from several, or with a skin tone,
  as its parts.
