@0xf8b955aef6fcea60;

# What a program asks Previewer, the helper that decodes a picture, or reads the text a file holds,
# so that the program parses none of it, as one message on the helper's startup channel. See
# library/ui/files.md#previews.
struct PreviewRequest {
  # The file, an absolute path the helper sees.
  path @0 :Text;

  # The most pixels across and down the picture may be given in. One larger is made smaller to
  # fit, keeping its proportions; a smaller one keeps its size.
  width @1 :UInt32;
  height @2 :UInt32;
}

# How the decoding went.
enum PreviewStatus {
  # The pixels, or the text, are in the pageset the answer carries.
  decoded @0;

  # The file is not there, or not a plain file it can read.
  missing @1;

  # It is neither a picture in any format the helper decodes nor text.
  unknown @2;

  # It is a picture too large to decode whole: more pixels than the helper holds at once, or a
  # file larger than it reads.
  tooLarge @3;

  # It is a picture that would not decode.
  failed @4;
}

# What Previewer answers on the same channel, carrying the pixels' or the text's pageset as its one
# handle when `status` is `decoded`.
struct PreviewAnswer {
  status @0 :PreviewStatus;

  # The format, as a person names it: "PNG", "JPEG", "WebP", "AVIF", "BMP", "WBMP" or "ICO", or
  # "Text" for text. Empty when it is not known.
  format @1 :Text;

  # The picture's own size, upright, in pixels.
  width @2 :UInt32;
  height @3 :UInt32;

  # The pixels: `pixelWidth` by `pixelHeight` of them, upright, each 32 bits premultiplied in the
  # system's order (Skia's N32), with `rowBytes` from one row to the next. No more than the width
  # and height asked for.
  pixelWidth @4 :UInt32;
  pixelHeight @5 :UInt32;
  rowBytes @6 :UInt32;

  # For text, the number of bytes at the start of the pages: UTF-8, its line endings made newlines,
  # with no byte order mark. Zero for a picture. `partial` says the file holds more than this, of
  # which this is the start.
  text @7 :UInt32;
  partial @8 :Bool;
}
