// Chromium's DoNothing: a callback of any signature that does nothing.
#pragma once
#include <base/functional/callback.h>

namespace base {
struct DoNothing {
  template <typename... A> void operator()(A &&...) const {}
};
} // namespace base
