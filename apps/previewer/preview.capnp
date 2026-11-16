@0xf8b955aef6fcea60;

# What a program asks Previewer, the helper that decodes a picture so that the program decodes
# none of it, as one message on the helper's startup channel. See library/ui/files.md#previews.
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
  # The pixels are in the pageset the answer carries.
  decoded @0;

  # The file is not there, or not a plain file it can read.
  missing @1;

  # It is not a picture in any format the helper decodes.
  unknown @2;

  # It is a picture too large to decode whole: more pixels than the helper holds at once, or a
  # file larger than it reads.
  tooLarge @3;

  # It is a picture that would not decode.
  failed @4;
}

# What Previewer answers on the same channel, carrying the pixels' pageset as its one handle when
# `status` is `decoded`.
struct PreviewAnswer {
  status @0 :PreviewStatus;

  # The format, as a person names it: "PNG", "JPEG", "WebP", "AVIF", "BMP", "WBMP" or "ICO". Empty
  # when it is not known.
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
}
