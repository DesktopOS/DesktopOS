#pragma once

#include <desktop/export.h>
#include <string>
#include <string_view>
#include <vector>

// Key paths name a value by the members leading to it, separated by dots: system.display.scale. A
// member name that a bare component cannot spell -- one holding a dot, a double quote, a bracket, a
// backslash or white space, or an empty one -- is written in double quotes, inside which \" and \\
// stand for a quote and a backslash, as jq writes them: apps.terminal.profiles."my.host".font. Any
// component may be quoted, so "system".display is system.display; the canonical spelling quotes
// only what has to be. A change notification adds [index] for an array element. See
// library/settings.md.
namespace desktop::settings::path {

// The member names a path is made of. False for an empty component, a stray quote or bracket, or an
// unterminated quote. An empty path has none.
Export bool split(std::string_view path, std::vector<std::string> &into);

// A member name as it is spelled in a path, quoted only if it has to be.
Export std::string component(std::string_view name);

// A path with one more member below it. An empty path gives the member alone.
Export std::string join(std::string_view path, std::string_view name);
Export std::string join(const std::vector<std::string> &names);

// The canonical spelling of a path. False if it does not split.
Export bool canonical(std::string_view path, std::string &into);

} // namespace desktop::settings::path
