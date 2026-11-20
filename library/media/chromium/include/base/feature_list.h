// Chromium's features, which it turns on and off at run time, as fixed answers: each is on or off
// as Chromium has it by default.
#pragma once

namespace base {
enum FeatureState { FEATURE_DISABLED_BY_DEFAULT, FEATURE_ENABLED_BY_DEFAULT };

struct Feature {
  constexpr Feature(FeatureState state) : default_state(state) {}
  constexpr Feature(const char *, FeatureState state) : default_state(state) {}
  FeatureState default_state;
};

class FeatureList {
public:
  static bool IsEnabled(const Feature &feature) {
    return feature.default_state == FEATURE_ENABLED_BY_DEFAULT;
  }
};
} // namespace base

#define BASE_DECLARE_FEATURE(name) extern const ::base::Feature name
#define BASE_FEATURE(name, ...) BASE_FEATURE_INTERNAL(name, __VA_ARGS__)
#define BASE_FEATURE_INTERNAL(name, ...) constexpr ::base::Feature name(__VA_ARGS__)
