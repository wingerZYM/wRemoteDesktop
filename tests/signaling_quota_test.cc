#include <string>

#include "base/check.h"
#include "base/time/time.h"
#include "remote_desktop/services/signaling/admission.h"

int main() {
  remote_desktop::SourceQuota quota;
  const auto start = base::TimeTicks() + base::Hours(1);
  quota.Charge("oldest", start);
  const auto later = start + base::Seconds(10);
  for (unsigned i = 1; i < 4096; ++i)
    quota.Charge(std::to_string(i), later);

  CHECK(quota.Exhausted("oldest", 1, later));
  CHECK(!quota.Exhausted("new", 1, later));
  CHECK(quota.Exhausted("oldest", 1, later));  // Probing does not evict.
  quota.Charge("4095", later);
  CHECK(quota.Exhausted("4095", 2, later));
  quota.Charge("new", later);
  CHECK(!quota.Exhausted("oldest", 1, later));
  CHECK(quota.Exhausted("1", 1, later));
  CHECK(quota.Exhausted("new", 1, later));

  const auto end = later + base::Minutes(1);
  quota.Charge("fresh", end - base::Seconds(1));
  quota.Charge("new", end);
  CHECK(!quota.Exhausted("4095", 1, end));
  CHECK(quota.Exhausted("fresh", 1, end));
  CHECK(quota.Exhausted("new", 1, end));
  CHECK(!quota.Exhausted("new", 2, end));
  return 0;
}
