#pragma once

#include "schema.h"
#include <desktop/export.h>
#include <string>
#include <string_view>

namespace desktop::settings {

Export bool parseJson(std::string_view text, Value &into, Diagnostic &error);

// The dialect of settings files: JSON that may also hold // and /* */ comments and trailing commas,
// so a person editing one can annotate it, and null, which removes a map entry from the layers
// below (see Value). formatJson writes plain JSON, so a file a program rewrites keeps its values
// but not its comments.
Export bool parseSettingsJson(std::string_view text, Value &into, Diagnostic &error);

// Pretty output is the form settings files are written in: an object member to a line, indented by
// two spaces, with an array of scalars kept on one line and a final newline. Otherwise compact.
Export bool formatJson(const Value &value, std::string &into, Diagnostic &error,
                       bool pretty = true);

} // namespace desktop::settings
