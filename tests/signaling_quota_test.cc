#include <string>

#include "base/time/time.h"
#include "remote_desktop/services/signaling/admission.h"
#include "testing/gtest/include/gtest/gtest.h"

TEST(SignalingQuotaTest, ExpiryAndEviction) {
  remote_desktop::SourceQuota quota;
  const auto start = base::TimeTicks() + base::Hours(1);
  quota.Charge("oldest", start);
  const auto later = start + base::Seconds(10);
  for (unsigned i = 1; i < 4096; ++i) {
    quota.Charge(std::to_string(i), later);
  }

  ASSERT_TRUE(quota.Exhausted("oldest", 1, later));
  ASSERT_TRUE(!quota.Exhausted("new", 1, later));
  ASSERT_TRUE(quota.Exhausted("oldest", 1, later));  // Probing does not evict.
  quota.Charge("4095", later);
  ASSERT_TRUE(quota.Exhausted("4095", 2, later));
  quota.Charge("new", later);
  ASSERT_TRUE(!quota.Exhausted("oldest", 1, later));
  ASSERT_TRUE(quota.Exhausted("1", 1, later));
  ASSERT_TRUE(quota.Exhausted("new", 1, later));

  const auto end = later + base::Minutes(1);
  quota.Charge("fresh", end - base::Seconds(1));
  quota.Charge("new", end);
  ASSERT_TRUE(!quota.Exhausted("4095", 1, end));
  ASSERT_TRUE(quota.Exhausted("fresh", 1, end));
  ASSERT_TRUE(quota.Exhausted("new", 1, end));
  ASSERT_TRUE(!quota.Exhausted("new", 2, end));
}
