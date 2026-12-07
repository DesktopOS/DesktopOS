// The features of Chromium's ui/gfx that its tests name.
#pragma once
#include <base/feature_list.h>

namespace features {
inline constexpr base::Feature kHdrAgtm(base::FEATURE_DISABLED_BY_DEFAULT);
inline constexpr base::Feature kHdrAgtmParseOldSyntax(base::FEATURE_DISABLED_BY_DEFAULT);
} // namespace features
