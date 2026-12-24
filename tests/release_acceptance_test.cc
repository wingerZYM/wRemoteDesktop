// The evidence reader authenticates the records. Keep the verdict here so each
// checklist slot is independently discoverable in GTest's XML report.
#include <algorithm>
#include <array>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "base/compiler_specific.h"
#include "base/json/json_reader.h"
#include "base/values.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
struct Slot {
  int passed = 0;
  int failed = 0;
  int blocked = 0;
  int reverse_missing = 0;
  int targets = 1;
  int approved = 0;

  std::string_view Verdict() const {
    if (blocked)
      return "blocked";
    if (failed)
      return "failed";
    if (passed && !reverse_missing)
      return "passed";
    return approved == targets ? "deferred" : "pending";
  }
};

TEST(ReleasePolicy, FailureSurvivesRetryAndDeferral) {
  Slot s{.passed = 1, .failed = 1, .approved = 1};
  EXPECT_EQ(s.Verdict(), "failed");
  s.blocked = 1;
  EXPECT_EQ(s.Verdict(), "blocked");
}

TEST(ReleasePolicy, ReverseAndAllAffectedPackagesAreRequired) {
  Slot s{.passed = 1, .reverse_missing = 1, .targets = 2, .approved = 1};
  EXPECT_EQ(s.Verdict(), "pending");
  s.approved++;
  EXPECT_EQ(s.Verdict(), "deferred");
  s.reverse_missing = 0;
  EXPECT_EQ(s.Verdict(), "passed");
  EXPECT_EQ(Slot().Verdict(), "pending");
}

// Current baselines A/B, corresponding rollbacks a/b. Isolated calls and
// unknown environments never establish a complete real signaling group.
class Directions {
 public:
  bool Add(std::string source, int group, const std::string& pair) {
    if ((source != "field" && source != "assisted") || group < 0 ||
        std::ranges::find(required_, pair) == required_.end())
      return false;
    if (group != 0)
      groups_[{source, group}].insert(pair);
    return true;
  }
  bool Complete() const {
    return std::ranges::any_of(groups_, [](const auto& group) {
      return group.second.size() == required_.size();
    });
  }

 private:
  static constexpr std::array<std::string_view, 8> required_ = {
      "AA", "AB", "BA", "BB", "Aa", "aA", "Bb", "bB"};
  std::map<std::pair<std::string, int>, std::set<std::string>> groups_;
};

TEST(ReleasePolicy, NeverPoolSourcesGroupsOrUnknownEnvironments) {
  Directions d;
  for (auto pair : {"AA", "AB", "BA", "BB", "Aa", "aA", "Bb"}) {
    ASSERT_TRUE(d.Add("field", 1, pair));
  }
  EXPECT_FALSE(d.Add("isolated", 1, "bB"));
  EXPECT_FALSE(d.Add("field", 1, "aB"));
  ASSERT_TRUE(d.Add("field", 0, "bB"));
  ASSERT_TRUE(d.Add("field", 2, "bB"));
  ASSERT_TRUE(d.Add("assisted", 1, "bB"));
  ASSERT_TRUE(d.Add("field", 1, "Bb"));
  EXPECT_FALSE(d.Complete());
  ASSERT_TRUE(d.Add("field", 1, "bB"));
  EXPECT_TRUE(d.Complete());
}

class Acceptance : public testing::Test {
 public:
  explicit Acceptance(Slot slot) : slot_(slot) {}
  void TestBody() override {
    const auto state = slot_.Verdict();
    RecordProperty("verdict", std::string(state));
    RecordProperty("missing_reverse", slot_.reverse_missing);
    RecordProperty("targets", slot_.targets);
    RecordProperty("approved", slot_.approved);
    if (state == "pending" || state == "deferred") {
      GTEST_SKIP() << state;
    }
    EXPECT_EQ(state, "passed");
  }

 private:
  const Slot slot_;
};

class Interop : public testing::Test {
 public:
  explicit Interop(bool complete) : complete_(complete) {}
  void TestBody() override {
    RecordProperty("verdict", complete_ ? "passed" : "pending");
    if (!complete_)
      GTEST_SKIP() << "No complete group of eight directions";
  }

 private:
  const bool complete_;
};

// Independent of R3. A failed sender update or an incomplete switch must
// remain visible even when the corresponding field slot is still pending.
class Network : public testing::Test {
 public:
  Network(std::string name, base::Value row)
      : name_(std::move(name)), row_(std::move(row)) {}

  void TestBody() override {
    const auto& row = row_.GetDict();
    if (name_ == "Missing")
      GTEST_SKIP() << "No reviewed network observations";
    if (name_.starts_with("switch_")) {
      if (const auto* reason = row.FindString("reason")) {
        RecordProperty("reason", *reason);
      }
      EXPECT_EQ(row.FindBool("eligible"), true)
          << "No verified same-call switch";
      return;
    }
    const auto* ice = row.FindDict("ice");
    ASSERT_TRUE(ice);
    const bool direct = name_.starts_with("net_");
    for (auto role : {"host", "viewer"}) {
      SCOPED_TRACE(role);
      const auto* pairs = ice->FindList(role);
      ASSERT_TRUE(pairs);
      if (direct) {
        ASSERT_FALSE(pairs->empty());
        for (const auto& pair : *pairs) {
          ASSERT_TRUE(pair.is_list());
          const auto& fields = pair.GetList();
          ASSERT_EQ(fields.size(), 3u);
          for (size_t i : {0u, 1u}) {
            ASSERT_TRUE(fields[i].is_string());
            const auto& kind = fields[i].GetString();
            EXPECT_TRUE(kind == "host" || kind == "srflx" || kind == "prflx");
          }
          EXPECT_EQ(fields[2], "udp");
        }
      } else {
        ASSERT_EQ(pairs->size(), 3u);
        EXPECT_EQ((*pairs)[0], "relay");
        EXPECT_EQ((*pairs)[1], "relay");
        EXPECT_EQ((*pairs)[2], name_.substr(name_.size() - 3));
      }
    }
    auto matches = [&](const char* key, std::string_view expected) {
      const auto* value = row.FindString(key);
      return value && *value == expected;
    };
    if (direct) {
      EXPECT_GE(row.FindInt("positive").value_or(0), 3);
      EXPECT_GT(row.FindInt("frames").value_or(0), 0);
      EXPECT_EQ(row.FindBool("sender_write_ok"), true);
    } else if (name_.starts_with("loss_")) {
      EXPECT_TRUE(matches("event", "disconnected"));
      const int ms = row.FindInt("elapsed_ms").value_or(0);
      EXPECT_GT(ms, 0);
      EXPECT_LT(ms, 120000);
    } else {
      EXPECT_TRUE(matches("event", "passed"));
      EXPECT_EQ(row.FindInt("first_limit"), 3200000);
      EXPECT_GT(row.FindInt("paint_samples").value_or(0), 0);
      EXPECT_GT(row.FindDouble("median_motion_fps").value_or(0), 0);
      EXPECT_TRUE(matches("codec", "AV1"));
      EXPECT_TRUE(matches("backend", "libaom"));
      if (name_.ends_with("_tls")) {
        EXPECT_EQ(row.FindBool("udp_blocked"), true);
        const auto* ports = row.FindDict("client_ports");
        ASSERT_TRUE(ports);
        EXPECT_EQ(ports->FindInt("host"), 443);
        EXPECT_EQ(ports->FindInt("viewer"), 443);
      }
    }
  }

 private:
  const std::string name_;
  const base::Value row_;
};

bool RegisterNetwork() {
  int count;
  if (!(std::cin >> count) || count < 1)
    return false;
  std::set<std::string> names;
  for (int i = 0; i < count; ++i) {
    std::string name, raw;
    if (!(std::cin >> name) || !std::getline(std::cin, raw) ||
        !names.insert(name).second)
      return false;
    auto row = base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
    if (!row || !row->is_dict())
      return false;
    testing::RegisterTest(
        "ReleaseNetwork", name.c_str(), nullptr, nullptr, __FILE__, __LINE__,
        [name, value = std::make_shared<base::Value>(std::move(*row))] {
          return new Network(name, value->Clone());
        });
  }
  return true;
}

bool RegisterEvidence() {
  int slots, calls;
  if (!(std::cin >> slots >> calls) || slots <= 0 || calls < 0)
    return false;
  std::set<std::string> seen;
  for (int i = 0; i < slots; ++i) {
    std::string name;
    Slot s;
    if (!(std::cin >> name >> s.passed >> s.failed >> s.blocked >>
          s.reverse_missing >> s.targets >> s.approved) ||
        !name.starts_with("Case_") || !seen.insert(name).second ||
        std::min({s.passed, s.failed, s.blocked, s.approved}) < 0 ||
        (s.reverse_missing != 0 && s.reverse_missing != 1) || s.targets <= 0 ||
        s.approved > s.targets)
      return false;
    testing::RegisterTest("ReleaseSlot", name.c_str(), nullptr, nullptr,
                          __FILE__, __LINE__,
                          [s] { return new Acceptance(s); });
  }
  Directions d;
  for (int i = 0; i < calls; ++i) {
    int group;
    std::string source, pair;
    if (!(std::cin >> source >> group >> pair) || !d.Add(source, group, pair))
      return false;
  }
  if (!RegisterNetwork())
    return false;
  std::string extra;
  if (std::cin >> extra || !std::cin.eof())
    return false;
  testing::RegisterTest("ReleaseInterop", "EightDirectionsInOneGroup", nullptr,
                        nullptr, __FILE__, __LINE__,
                        [ok = d.Complete()] { return new Interop(ok); });
  return true;
}
}  // namespace

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  if (argc != 1 &&
      (argc != 2 || std::string_view(UNSAFE_BUFFERS(argv[1])) != "--evidence" ||
       !RegisterEvidence())) {
    std::cerr << "Invalid or incomplete release evidence\n";
    return 1;
  }
  return RUN_ALL_TESTS();
}
