#pragma once

#include <settings/schema.h>
#include <string>
#include <string_view>

// Whole-file reads and writes for settings and state files, through the OS calls rather than
// streams. Internal to the library.
namespace desktop::settings::files {

// A file's text. An absent file, or an empty path, is not an error: it sets `missing` and answers
// true with no text.
bool read(const std::string &path, std::string &text, bool &missing, Diagnostic &error);

// Replaces a file in one request: the text goes to a temporary file beside it, which is synced and
// renamed over the old one, so a reader finds the old file or the new one and never part of either.
// Makes the directories the path names.
bool write(const std::string &path, std::string_view text, Diagnostic &error);

} // namespace desktop::settings::files
