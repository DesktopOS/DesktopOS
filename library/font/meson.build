#############################################################
#   Desktop Font Library
#
#   Text, from the bytes of a font file to coverage in somebody's buffer. Its
#   headers are in user-include/font.
#
#   A library rather than a service. What a service would share is one glyph
#   cache for the machine, and the expensive thing is not the cache: it is the
#   font file, and a read-only mapping of a file on the sealed system volume
#   already shares its page frames with every process that maps it. What is left
#   is a few hundred rasterized glyphs, tens of kilobytes, against a round trip
#   for every miss. services/windows.md also says pixels cross no channel, and
#   glyphs handed back over one would be the exception that makes it untrue.
#
#   It cannot live in libwindow.so, which is the other object a drawing program
#   links: the Compositor serves that interface rather than calling it, and the
#   Compositor is one of the two callers here.
#
#   Two archives, which is the split library/capnp makes and the program loop in
#   the top-level meson.build makes for a port: upstream's sources are compiled
#   without first_party_warning_flags, so a submodule bump cannot fail the build
#   over a warning nobody here can fix.
#############################################################

freetype_flags = user_flags + user_include + freetype_include + freetype_defines + freetype_warning_flags

# Upstream's. -Wall -Werror is deliberately not in this list; see the header.
freetype_library = static_library(
  'freetype',
  freetype_sources,
  # ftmodule.h is written by a target of its own and cannot be compiled against
  # before it exists. src/base/ftinit.c is the one that reads it.
  sources: [freetype_ftmodule_h],
  c_args: freetype_flags,
  pic: true,
)
