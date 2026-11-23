@0xf8b955aef6fcea60;

using Rpc = import "/base/rpc/desktop.capnp";

# How showing a file went.
enum PreviewStatus {
  # What the file holds is in the pageset the answer carries.
  decoded @0;

  # The file is not there, or not a plain file it can read.
  missing @1;

  # It holds nothing the helper shows: no picture in a format it decodes, and no text.
  unknown @2;

  # It is too large to show: more pixels than the helper holds at once, or a file larger than it
  # reads.
  tooLarge @3;

  # It would not decode.
  failed @4;

  # It is a document that cannot be read without a password.
  locked @5;
}

# What a file is shown as.
enum PreviewKind {
  # One picture.
  picture @0;

  # Pictures shown one after another, each for its duration: an animated GIF, WebP or AVIF. The
  # answer to `open` carries the first, and `nextFrame` gives the rest.
  animation @1;

  # Text, as UTF-8.
  text @2;

  # A font, shown as a picture of a specimen of it.
  font @3;

  # A document of pages, each drawn as a picture: a PDF. The answer to `open` carries the first, and
  # `page` draws any of them.
  document @4;

  # A recording, which the helper plays itself: `play`, `pause`, `seek` and `playback`. The answer to
  # `open` carries the picture it holds, if it holds one.
  sound @5;

  # An archive, shown as what it holds. The answer to `open` carries a line for each entry, as UTF-8
  # text: its type ("d" for a folder, "l" for a link, "f" for anything else), its size in bytes, when
  # it was last modified in seconds since 1970, and its path, separated by tabs, either number empty
  # when the archive does not say.
  listing @6;

  # The picture a document or a book carries of itself, a thumbnail or a cover, which stands for it:
  # a word processor's, spreadsheet's or presentation program's document (Office Open XML,
  # OpenDocument or iWork), an EPUB book, or a comic book's first page.
  carried @7;

  # A film, which the helper plays itself, as a recording: `play`, `pause`, `seek` and `playback`.
  # The answer to `open` carries its first picture, and the helper draws the rest on the surface
  # `present` gives it, each once it is due, or at once after a seek.
  video @8;
}

# A color space with sRGB's curve: its primaries' and white point's CIE 1931 xy chromaticities.
struct PreviewPrimaries {
  redX @0 :Float32;
  redY @1 :Float32;
  greenX @2 :Float32;
  greenY @3 :Float32;
  blueX @4 :Float32;
  blueY @5 :Float32;
  whiteX @6 :Float32;
  whiteY @7 :Float32;
}

# The layout of pixels in the pageset an answer carries: `width` by `height` of them, upright, each
# 32 bits premultiplied in the system's order (Skia's N32), with `rowBytes` from one row to the
# next. They are in the space `primaries` names, or sRGB where it is not set.
struct PreviewPixels {
  width @0 :UInt32;
  height @1 :UInt32;
  rowBytes @2 :UInt32;
  primaries @3 :PreviewPrimaries;
}

# What Previewer, the helper that shows what a file holds, serves on its startup channel for as long
# as a preview shows the one file it was started to read, so that the program showing the preview
# parses none of it. The program ends the helper when the preview moves on. See
# library/ui/files.md#previews.
interface Preview {
  # Reads the file at `path`, an absolute path the helper sees, and answers what it holds, with the
  # first of it in `contents`: a picture's pixels, an animation's first frame, or the start of the
  # text. Pixels are no more than `width` by `height`, a larger picture made smaller to fit, keeping
  # its proportions. `scale` is how many pixels the preview shows to a logical unit, which says how
  # finely to draw what has no size in pixels of its own: at its own size at that scale, or with
  # `fill`, as large as fits `width` by `height`, as for a window a person has made that size. A
  # document draws page `page` first, or its last for a page it does not have. A picture's and an
  # animation's pixels, here and in later frames, are converted into the space `primaries` names,
  # as the window showing them draws in, from the one the file names, keeping colors outside sRGB
  # that the space holds; without `primaries`, and for what else a file holds, they are sRGB. Their
  # PreviewPixels say which. Called once, first.
  open @0 (path :Text, width :UInt32, height :UInt32, scale :Float32, fill :Bool,
           page :UInt32, primaries :PreviewPrimaries) -> (
    status :PreviewStatus,
    kind :PreviewKind,

    # The format, as a person names it: "PNG", "JPEG", "GIF", "WebP", "AVIF", "BMP", "WBMP" or
    # "ICO", "SVG", "Text", "TrueType font", "OpenType font" or "font collection", "PDF", or "WAV",
    # "AIFF", "FLAC", "MP3", "Ogg Vorbis" or "Opus", or an archive's, such as "ZIP archive" or
    # "tar archive, gzip". Empty when it is not known.
    format :Text,

    # What the file calls what it holds: a font's family and style, or a document's or recording's
    # title.
    title :Text,

    # A recording's artist and album, as its tags give them.
    artist :Text,
    album :Text,

    # How long a recording plays, in milliseconds, or 0 when it does not say.
    length :UInt64,

    # The picture's own size, upright, in pixels, or a document's first page's, in points.
    width :UInt32,
    height :UInt32,

    # A picture's pixels, an animation's first frame's, a document's first page's, or a recording's
    # cover's, when the answer carries pages.
    pixels :PreviewPixels,

    # How many pages a document has.
    pages :UInt32,

    # How many entries a listing gives.
    entries :UInt32,

    # How long an animation's first frame shows, in milliseconds.
    duration :UInt32,

    # For text, the number of bytes at the start of the pages: UTF-8, its line endings made
    # newlines, with no byte order mark, or a listing's lines. `partial` says the file holds more
    # than this, of which this is the start.
    text :UInt32,
    partial :Bool,

    contents :UInt32 $Rpc.handle(pageset),

    # It has no size in pixels of its own, so it draws as sharply at any size: an SVG, a font's
    # specimen or a document's page.
    scalable :Bool,

    # Which of a document's pages the pixels are, counting from zero.
    page :UInt32);

  # The animation's next frame, after the one last given, in new pages, at the size `open` gave the
  # first at; after the last frame, the first again, for as many times as the animation repeats.
  # `last` says no frame follows this one. Answers `failed` for a file that is not an animation,
  # a film included, whose pictures go to the surface `present` gives.
  nextFrame @1 () -> (
    status :PreviewStatus,
    pixels :PreviewPixels,
    duration :UInt32,
    last :Bool,
    contents :UInt32 $Rpc.handle(pageset));

  # The document's page `index`, counting from zero, drawn as `open` drew the first: on white, at
  # the scale it gave, or filling the size it gave, and no larger than that size. Answers `failed` for a page the document does
  # not have, or a file that is not a document.
  page @2 (index :UInt32) -> (
    status :PreviewStatus,
    pixels :PreviewPixels,
    contents :UInt32 $Rpc.handle(pageset));

  # Plays the recording from where it is, or from the start once it has played to the end, through
  # the audio service. `played` is false when it cannot: there is no audio output, or the file is no
  # recording.
  play @3 () -> (played :Bool);

  # Stops playing, where it is. What the audio service already holds, a few hundredths of a second,
  # still plays.
  pause @4 () -> ();

  # Goes to `position` milliseconds from the start, playing on from there if it was playing.
  seek @5 (position :UInt64) -> ();

  # Where playing has got to: answered once something has changed since `since`, the generation an
  # earlier answer gave, or at once for 0. As it plays, a change is a quarter of a second more played;
  # playing, pausing, seeking and reaching the end are changes too. For a film, `showing` says the
  # surface `present` gave shows a picture: the compositor has answered a commit of one to it, so
  # the window showing the film can leave its own first picture out there and the surface beneath
  # shows instead. A later surface, or the surface going, makes it false again until a picture is
  # shown on the next.
  playback @6 (since :UInt64) -> (generation :UInt64, position :UInt64, playing :Bool, ended :Bool,
                                  showing :Bool);

  # Shows a film's pictures on `surface`, a channel to a surface embedded in the window showing it
  # (Window.embed in services/compositor/window.capnp): each, once it is due, is drawn and
  # committed to it, for the compositor to scale to the surface's area; one decoded on the GPU at
  # the surface's size, or the film's where that is smaller, and one decoded on the processor at
  # its own. The picture `open` gave is not shown on it. A later surface,
  # as when the film's picture moves to another window, takes the place of the one before. Until a
  # surface is given, and once it goes, no picture is shown. `presenting` is false for a file that
  # is not a film, or a surface the helper cannot draw into.
  present @7 (surface :UInt32 $Rpc.handle(channel)) -> (presenting :Bool);

  # How loud a recording, or a film's sound, plays from now on: `percent` of the way up the
  # decibel scale the master volume is on (services/audio.md#master-volume), 0 silent and 100 as it
  # was recorded, which is how loud it plays until this says otherwise. What the audio service
  # already holds plays as it was.
  volume @8 (percent :Float32) -> ();
}
