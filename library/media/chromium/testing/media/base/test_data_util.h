// Where Chromium's tests find their test data: the copy of Chromium's in external/chromium, which
// the build names in TEST_DATA.
#pragma once
#include <base/files/file_path.h>
#include <string_view>

namespace media {
inline base::FilePath GetTestDataFilePath(std::string_view name) {
  return base::FilePath(TEST_DATA).Append(name);
}
} // namespace media
