// Chromium's FRIEND_TEST_ALL_PREFIXES, which makes a GoogleTest test a class's friend.
#pragma once
#include <gtest/gtest_prod.h>

#define FRIEND_TEST_ALL_PREFIXES(test_case_name, test_name)                                        \
  FRIEND_TEST(test_case_name, test_name);                                                          \
  FRIEND_TEST(test_case_name, DISABLED_##test_name)
