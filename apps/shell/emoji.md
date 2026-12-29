# Emoji picker

Super+Ctrl+Space, or **Emoji** in the [launcher](launcher.md), opens the emoji picker, which types
what is chosen into the window it opened over, wherever that window takes typing. It is a
[HUD surface](../../services/windows.md#hud-surfaces) where the launcher opens, in its colors: a
search field, a button for each group, the emoji in a grid that scrolls, and the name of the one
selected or under the pointer.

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
| Shift+Enter | Gather it, to be typed with what is chosen next |
| Backspace with an empty field | Let go of the last one gathered |
| Escape | Clear the field, or with an empty one, close and type nothing |
| Super+Ctrl+Space | Close and type nothing |

A click chooses an emoji as Enter does, and with Shift gathers it. While some are gathered, the
picker says what Enter types: those, and the one selected, unless that was the last one gathered and
the selection has not moved since. A press anywhere else closes it.

The hand at the end of the groups' buttons is the skin tone, which each click changes to the next.
Emoji that take one are shown and typed in it. One of several people takes the same tone for each.

The tone and the emoji used lately are kept in `/User/State/Shell/Emoji.json`
([program state](../../library/settings.md#program-state)), the emoji without a tone.

## Typing what is chosen

The picker closes, and the Shell calls `Compositor.insertText`, which needs `windows:insert`. The
window hears a `text` event once it has the focus again
([inserted text](../../services/windows.md#inserted-text)), so the clipboard is left alone. A program
that does not take the event ignores it.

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
was gathered and used, which `emoji picker` tests on the build machine. [picker.h](picker.h) is the
surface. The table is read the first time the picker opens.

## Limitations

- Names and words are English, whatever the [language](../../library/locale.md) is.
- An emoji of several people cannot be given a different tone for each.
- It opens where the launcher does rather than at the caret, which windows do not report.
- The [Terminal](../../services/terminal.md) draws an emoji joined from several, or with a skin tone,
  as its parts.
