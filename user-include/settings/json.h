#pragma once

#include "schema.h"
#include <desktop/export.h>
#include <string>
#include <string_view>

namespace desktop::settings {

Export bool parseJson(std::string_view text, Value &into, Diagnostic &error);
Export bool formatJson(const Value &value, std::string &into, Diagnostic &error,
                       bool pretty = true);

} // namespace desktop::settings
