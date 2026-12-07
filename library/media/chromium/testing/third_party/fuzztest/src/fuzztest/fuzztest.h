// FuzzTest, as far as Chromium's tests use it: FUZZ_TEST() makes a test that runs the function once
// with each of its seeds, and makes up no inputs.
#pragma once
#include <cstddef>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

namespace fuzztest {
// What inputs a function takes, which only making them up would use.
struct Domain {
  Domain WithMinSize(size_t) const { return {}; }
  Domain WithMaxSize(size_t) const { return {}; }
};
template <typename T> Domain Arbitrary() { return {}; }
inline Domain VectorOf(Domain) { return {}; }

template <typename... A> class Registration {
public:
  using Seeds = std::vector<std::tuple<std::decay_t<A>...>>;

  Registration(const char *suite, const char *name, const char *file, int line,
               void (*function)(A...)) {
    class Seeded : public testing::Test {
    public:
      Seeded(std::shared_ptr<std::function<Seeds()>> seeds, void (*function)(A...))
          : seeds_(std::move(seeds)), function_(function) {}
      void TestBody() override {
        auto seeds = *seeds_ ? (*seeds_)() : Seeds();
        EXPECT_FALSE(seeds.empty());
        for (const auto &seed : seeds) {
          std::apply(function_, seed);
        }
      }

    private:
      std::shared_ptr<std::function<Seeds()>> seeds_;
      void (*function_)(A...);
    };
    testing::RegisterTest(
        suite, name, nullptr, nullptr, file, line,
        [seeds = seeds_, function]() -> testing::Test * { return new Seeded(seeds, function); });
  }
  Registration WithDomains(Domain) const { return *this; }
  Registration WithSeeds(std::function<Seeds()> seeds) const {
    *seeds_ = std::move(seeds);
    return *this;
  }

private:
  std::shared_ptr<std::function<Seeds()>> seeds_ = std::make_shared<std::function<Seeds()>>();
};
} // namespace fuzztest

#define FUZZ_TEST(suite, function)                                                                 \
  [[maybe_unused]] static const auto suite##_##function##_registration =                           \
      ::fuzztest::Registration(#suite, #function, __FILE__, __LINE__, function)
