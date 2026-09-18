#pragma once

#include "schema.h"
#include <desktop/export.h>
#include <string>
#include <string_view>

namespace desktop::settings {

Export bool parseToml(std::string_view text, Value &into, Diagnostic &error);
Export bool formatToml(const Value &value, std::string &into, Diagnostic &error);

} // namespace desktop::settings
