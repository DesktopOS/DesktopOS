# Clipboard history and the clipboard's security

Built from a proposal accepted on 2026-11-29 with every recommendation under
[Decisions](#decisions). The contract is in [windows.md](windows.md): who gets the focus as a window
opens ([Input](windows.md#input), [Activation](windows.md#activation)), what the clipboard holds and
how copies travel ([Clipboard](windows.md#clipboard)), and the history
([Clipboard history](windows.md#clipboard-history)); the launcher's menu is in
[launcher.md](../apps/shell/launcher.md#the-clipboard-menu). This file keeps why it is so: the
threats it answers, how other systems answer them, what was chosen and what was left.

## Threats and what answers them

| Threat | What answers it |
|---|---|
| A program in the background reads or replaces what another copied | The clipboard is the program's with the focus, and a new window takes the focus only for a program a person is using: the desktop's, the focused program's, one it launched, or one just opened through the Open service at the request of a program in use ([Input](windows.md#input)). The suite's `useDeclaredUse` checks that a program launched beside the one with the focus cannot read it |
| A program pulls the screen to itself by asking the Open service to open it | `Compositor.allowActivation` names the program that asked, and allows nothing unless a person is using it ([Activation](windows.md#activation)) |
| A copied password stays readable, or lives on in the history | A write marked `secret` joins no history, shows as nothing in it, and is cleared when the session locks; `expires` clears a copy later without the writer needing the focus |
| The history shows what was copied to someone watching the screen | The Clipboard menu is kept out of the launcher's search from other levels and shows nothing of a secret |
| A program reads every copy at once | The history needs `windows:clipboard`, which only the Shell declares and no bundle may |
| A file list used again later moves files its writer may no longer change | It is checked again as it is used, and loses the file list once the writer may no longer offer it or has ended ([Clipboard history](windows.md#clipboard-history)) |
| A writer changes its bytes after the compositor checked them | The compositor copies a pageset's bytes before checking them, and takes only a pageset it cannot fault or stall on ([Clipboard](windows.md#clipboard)) |
| A reader keeps the compositor's memory | A large read is a new pageset of the reader's own, charged to it |
| A format name forges a log line or doubles as another | Names must be lower-case MIME types without parameters |
| A copy's summary exploits a decoder in the compositor or the Shell | Nothing is decoded: an image's size comes from its header alone |

## Who can read the clipboard

| System | Who reads, and when |
|---|---|
| X11 | Any client, at any time |
| Windows | Any process on the desktop, at any time |
| macOS 15 | Any app, at any time. macOS 26 adds an alert for a read that no paste-related action began (`NSPasteboard.accessBehavior`), first previewed in 15.4 ([MacRumors](https://www.macrumors.com/2025/05/12/apple-mac-apps-clipboard-change/), [Michael Tsai](https://mjtsai.com/blog/2025/05/12/pasteboard-privacy-preview-in-macos-15-4)); developers report it off unless turned on |
| Wayland | The client with keyboard focus, offered the selection as it gains focus; GNOME and KDE limit focus taking to clients holding an activation token (`xdg-activation`), and a clipboard manager is a privileged client (`ext-data-control-v1`, [wayland.app](https://wayland.app/protocols/ext-data-control-v1)) |
| DesktopOS | The focused program, with focus given on opening only to a program a person is using: Wayland's model, with the Loader's launch lineage in place of tokens |

## Clipboard history elsewhere

| | Windows 11 | macOS 26 | DesktopOS |
|---|---|---|---|
| Where | Win+V | Spotlight's clipboard view | The launcher's Clipboard menu, Super+Shift+V |
| How much | 25 entries, 4 MB each; text, HTML and bitmaps ([Microsoft](https://support.microsoft.com/help/4028529/windows-10-clipboard)) | Kept 30 minutes, 8 hours or 7 days since 26.1, or off, with a Clear button ([MacRumors](https://www.macrumors.com/2025/11/04/more-spotlight-clipboard-settings-macos-26-1/)) | 25 entries, 16 MB each, 64 MB together, any formats |
| Kept across restarts | Pinned entries | — | Pinned entries |
| Keeping secrets out | The writer adds `ExcludeClipboardContentFromMonitorProcessing` or `CanIncludeInClipboardHistory` formats ([clipboard formats](https://learn.microsoft.com/en-us/windows/win32/dataxchg/clipboard-formats)); Chromium's Incognito does | The nspasteboard.org Concealed and Transient types, by convention | `keep`, `expires`; Chromium marks passwords and Incognito copies |
| Who reads it | The system | The system | The Shell, with `windows:clipboard` |

On Linux, history is a clipboard manager's: Klipper on KDE, extensions on GNOME, reading every
change through `ext-data-control-v1`.

## Decisions

The person's, on 2026-11-29:

1. A window that opens without the focus is a tab behind the one its stack shows, tinted to ask for
   attention, rather than shown without the focus.
2. A program the focused program launched takes the focus as it opens; there are no activation
   tokens for launching programs to pass on. Lineage counts whenever the launching program has the
   focus, without asking for recent input to it, since the suite's and a script's windows have none.
3. The bounds: 64 MB a copy in 16 formats, 32 KB in a message, 25 entries of at most 16 MB and
   64 MB together, 25 pinned in 64 MB.
4. Choosing an entry pastes it, as Win+V does.
5. Super+Shift+V opens the menu, which follows Apps.
6. A switch turns the history off, on by default (`system.clipboard`).
7. A secret is cleared when the session locks, beside any expiry its writer gives.

## Considered and not built

- **Lazy formats** (X11 and Wayland selections, Windows' delayed rendering, macOS promises): a paste
  would wait on the writer, and fail once it ended, and the history needs the bytes anyway. With
  64 MB held whole, the cases they serve are rare.
- **A paste gesture for reads**, as macOS 26 asks for: only Super+V and the Clipboard menu's paste
  are the system's own gestures; Ctrl+V is a key a program interprets (the Terminal's shell takes it
  as quoted insert), so the compositor cannot tell a paste from a snoop, and asking on every other
  read would ask on every Ctrl+V. The focus rule closes the gap there was.
- **Image previews**: decoding untrusted images in the compositor or the Shell, both trusted with
  much more than the image, is not done. The Previewer could draw them, given bytes rather than a
  path.
- **Sharing the compositor's pages with readers**, rather than copying: a reader could keep an
  entry's memory alive after it leaves the history.
- **A selection clipboard** (middle-click paste) and syncing between machines.

## Limitations

- What stays out of the history is what each writer marks. Chromium, in the Ports checkout, writes
  its password manager's copies as secrets and an Incognito window's copies from its pages, omnibox
  and bookmarks as current, but those from its other fields, such as the find bar, as ordinary
  copies.
- A copy or a paste waits for the one before it, so one made while 64 MB is being copied is answered
  only after that. Frames go on being drawn; see [Work beside
  composition](windows.md#work-beside-composition).
- A file list loses its files when used again after the program that copied it ended, the Files
  application's included, since the Open service answers for running programs alone; a pinned file
  list pastes only as text after a restart.
- The history keeps no drags, and a copy's summary shows no picture of an image.
