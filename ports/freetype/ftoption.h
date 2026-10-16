/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What FreeType is configured with
 *   FreeType port
 **********************************************************/
#pragma once

/* Reached through -DFT_CONFIG_OPTIONS_H, which is upstream's own hook for exactly this. It
 * includes the stock header and then switches off what this system does not have, rather than
 * being a copy of a thousand-line file that would drift a release at a time. Three options change;
 * everything else is upstream's default and stays that way when they change it.
 *
 * ports/freetype/modules.cfg is the other half of the configuration: this file says how a module
 * behaves, that one says which modules exist.
 */
#include <freetype/config/ftoption.h>

/* No compressed fonts. Every font here is a plain file on a volume that already compresses what it
 * stores, and this option is what makes sfnt reach for FT_Stream_OpenGzip to unpack a WOFF -- a
 * symbol that lives in the gzip module, which modules.cfg leaves out. The two go together: turning
 * one back on means turning the other back on with it.
 */
#undef FT_CONFIG_OPTION_USE_ZLIB

/* No resource forks. This is the Mac OS way of carrying a font inside a file's second stream, and
 * this system's file interface has one stream per file. FT_New_Face on a path would otherwise
 * spend a stat and two opens looking for a fork no volume format here can hold.
 */
#undef FT_CONFIG_OPTION_MAC_FONTS

/* No incremental faces. That interface is for a font whose glyphs arrive as they are asked for --
 * a PostScript interpreter being fed by a document -- and a face here is bytes that were all
 * present before it was opened.
 */
#undef FT_CONFIG_OPTION_INCREMENTAL

/* Deliberately left as upstream has them:
 *
 *   TT_CONFIG_OPTION_BYTECODE_INTERPRETER   on. The font's own hinting instructions, and the whole
 *                                           reason this port is FreeType rather than a rasterizer
 *                                           that only antialiases.
 *   TT_CONFIG_OPTION_SUBPIXEL_HINTING       on, which is interpreter v40: it obeys the instructions
 *                                           that move a stem onto the pixel grid vertically and
 *                                           ignores the ones that distort it horizontally. What
 *                                           every system shipping FreeType renders with.
 *   FT_CONFIG_OPTION_SUBPIXEL_RENDERING     off. LCD filtering needs the order the panel's red,
 *                                           green and blue subpixels are in, and virtio-gpu
 *                                           negotiates no EDID -- there is nothing to ask. The
 *                                           scanout format is B8G8R8X8 and coverage is grey.
 *   FT_CONFIG_OPTION_ERROR_STRINGS          off. An error is a number this tree logs; the table of
 *                                           names for them is several kilobytes of strings.
 */
