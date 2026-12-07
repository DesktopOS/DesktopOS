// Chromium's ScopedFeatureList, which its tests turn features on with. Features are fixed here
// (base/feature_list.h), so it turns on none.
#pragma once
#include <base/feature_list.h>
#include <functional>
#include <vector>

namespace base::test {
class ScopedFeatureList {
public:
  using Features = std::vector<std::reference_wrapper<const Feature>>;
  void InitWithFeatures(const Features &, const Features &) {}
};
} // namespace base::test
