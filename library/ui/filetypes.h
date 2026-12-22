#pragma once
#include <applications/types.h>

namespace desktop::ui::files {
// The system's registry of file types (services/open.md#file-types), read once, the first time it
// is asked for, since the system volume is sealed. Empty if it could not be read, which is logged.
const applications::Types &fileTypes();
} // namespace desktop::ui::files
