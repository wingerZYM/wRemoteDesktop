// The evidence reader authenticates the records. Keep the verdict here so each
// checklist slot is independently discoverable in GTest's XML report.
#include <algorithm>
#include <array>
#include <cstdint>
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

// Each phase contains one matched pair, with all observations in local order.
// Viewer ICE and FIRST_FRAME share a clock. Only cross-clock comparisons need
// the sum of both error bounds. A zero during takeover is diagnostic evidence.
struct Playback {
  int startup = 0;
  int changes = 0;
  int zeros = 0;
  int before = 0;
  int after = 0;
  int takeover_ms = 0;
  int positive_ms = 0;

  std::string_view Evaluate(const base::Value& input) {
    if (!input.is_dict()) {
      return "invalid input";
    }
    const auto& row = input.GetDict();
    const int64_t first = row.FindInt("first").value_or(-1);
    const int64_t error = row.FindInt("error").value_or(-1);
    const int64_t loss = row.FindInt("loss").value_or(-1);
    const auto* phases = row.FindList("phases");
    if (!phases || first < 0 || error < 0 ||
        (loss >= 0 && loss <= first + error)) {
      return "missing first frame or uncertain timing";
    }
    int64_t host = -1, viewer = -1;
    bool relay = false;
    size_t initial = 0;
    for (const auto& value : *phases) {
      if (!value.is_dict()) {
        return "missing ICE pair";
      }
      const auto& pair = value.GetDict();
      const int64_t h = pair.FindInt("host").value_or(-1);
      const int64_t v = pair.FindInt("viewer").value_or(-1);
      auto route = pair.FindBool("relay");
      if (!route || h < 0 || v < 0 ||
          (host >= 0 && (h <= host || v <= viewer || h <= viewer + error ||
                         v <= host + error))) {
        return "uncertain ICE order";
      }
      // Millisecond truncation may tie a Viewer selection and FIRST_FRAME.
      const auto before_frame = pair.FindBool("viewer_before");
      if (v == first && !before_frame.has_value()) {
        return "unknown Viewer event order";
      }
      const bool precedes = v == first ? *before_frame : v < first;
      if (h + error < first && precedes) {
        if (host >= 0 && *route != relay) {
          ++startup;
        }
        ++initial;
      } else if (h - error > first && !precedes) {
        if (!initial || (loss >= 0 && std::min(h, v) <= loss + error)) {
          return "missing initial playback or premature change";
        }
        if (*route != relay) {
          ++changes;
        }
      } else {
        return "ICE straddles first frame";
      }
      host = h;
      viewer = v;
      relay = *route;
    }
    if (!initial || changes != 1 || phases->size() != initial + 1) {
      return "expected one in-session transition";
    }
    if (loss >= 0 && !relay) {
      return "expected direct to TURN after UDP loss";
    }
    if (loss >= 0) {
      takeover_ms = std::max(host, viewer) - loss;
    }

    int64_t epoch = 0;
    for (bool post : {false, true}) {
      const auto& phase = (*phases)[initial - 1 + post].GetDict();
      const auto* samples = phase.FindList("samples");
      const auto* paints = phase.FindList("paints");
      if (!samples || !paints) {
        return "missing samples";
      }
      const int64_t h = *phase.FindInt("host");
      const int64_t v = *phase.FindInt("viewer");
      const int64_t until = loss >= 0 ? loss : std::min(host, viewer);
      int64_t start = -1;
      int64_t previous = h;
      for (const auto& sample : *samples) {
        if (!sample.is_list() || sample.GetList().size() != 2 ||
            !sample.GetList()[0].is_int() || !sample.GetList()[1].is_int()) {
          return "invalid Host sample";
        }
        const int64_t at = sample.GetList()[0].GetInt();
        const int64_t next = sample.GetList()[1].GetInt();
        if (at <= previous || (!post && at >= host) || next <= 0 ||
            (epoch && next != epoch + (post && previous == h))) {
          return "discontinuous Host route";
        }
        epoch = next;
        previous = at;
        if (start < 0 && at > std::max(h, v) + error) {
          start = at;
        }
      }
      if (start < 0) {
        return "no confirmed Host sample";
      }
      previous = v;
      for (const auto& paint : *paints) {
        if (!paint.is_list() || paint.GetList().size() != 2 ||
            !paint.GetList()[0].is_int() || !paint.GetList()[1].is_bool()) {
          return "invalid Viewer sample";
        }
        const int64_t at = paint.GetList()[0].GetInt();
        const bool positive = paint.GetList()[1].GetBool();
        if (at <= previous || (!post && at >= viewer)) {
          return "unordered Viewer samples";
        }
        previous = at;
        if (at < first) {
          continue;
        }
        if (!positive) {
          ++zeros;
        }
        if (post && loss >= 0 && !positive_ms && positive &&
            at > std::max(h, v) + error) {
          positive_ms = at - loss;
        }
        if ((!post && at + error >= until) || at <= start + 5000 + error) {
          continue;
        }
        if (!positive) {
          return "zero receive or paint outside transition";
        }
        ++(post ? after : before);
      }
    }
    return before && after ? "" : "missing sustained playback";
  }
};

base::Value PlaybackExample() {
  return std::move(*base::JSONReader::Read(R"({
    "first":120,"error":20,"loss":6000,"phases":[
      {"host":1,"viewer":2,"relay":true},
      {"host":90,"viewer":119,"relay":false,
       "samples":[[150,1]],"paints":[[5171,true]]},
      {"host":6200,"viewer":6100,"relay":true,
       "samples":[[6300,2]],"paints":[[6150,false],[11321,true]]}]})",
                                           base::JSON_PARSE_RFC));
}

TEST(PlaybackRoute, OnlyPostFrameTransitionCounts) {
  Playback result;
  EXPECT_EQ(result.Evaluate(PlaybackExample()), "");
  EXPECT_EQ(result.startup, 1);
  EXPECT_EQ(result.changes, 1);
  EXPECT_EQ(result.zeros, 1);
  EXPECT_EQ(result.before, 1);
  EXPECT_EQ(result.after, 1);
}

TEST(PlaybackRoute, LocalEventOrderBreaksTimestampTie) {
  auto value = PlaybackExample();
  auto& pair = (*value.GetDict().FindList("phases"))[1].GetDict();
  pair.Set("viewer", 120);
  pair.Set("viewer_before", true);
  EXPECT_EQ(Playback().Evaluate(value), "");
  pair.Set("viewer_before", false);
  EXPECT_NE(Playback().Evaluate(value), "");
}

TEST(PlaybackRoute, MissingOrAmbiguousBoundary) {
  auto value = PlaybackExample();
  auto& row = value.GetDict();
  for (int first : {100, 119, 6150, 6300}) {
    row.Set("first", first);
    row.Remove("loss");
    EXPECT_NE(Playback().Evaluate(value), "");
  }
  row.Remove("first");
  EXPECT_NE(Playback().Evaluate(value), "");
}

TEST(PlaybackRoute, ExtraSwitchIsNotFoldedIntoRecovery) {
  auto value = PlaybackExample();
  auto& phases = *value.GetDict().FindList("phases");
  auto extra = phases[1].Clone();
  extra.GetDict().Set("host", 12000);
  extra.GetDict().Set("viewer", 12100);
  phases.Append(std::move(extra));
  Playback result;
  EXPECT_NE(result.Evaluate(value), "");
  EXPECT_EQ(result.changes, 2);
}

TEST(PlaybackRoute, RejectStaleOrMissingMediaAndSkippedEpoch) {
  for (int i = 0; i < 4; ++i) {
    auto value = PlaybackExample();
    auto& phases = *value.GetDict().FindList("phases");
    auto& phase = phases[2].GetDict();
    auto& tick = (*phase.FindList("paints"))[1].GetList();
    if (i == 0) {
      tick[0] = base::Value(11320);  // Exactly five seconds plus uncertainty.
    }
    if (i == 1) {
      tick[1] = base::Value(false);
    }
    if (i == 2) {
      (*phase.FindList("samples"))[0].GetList()[1] = base::Value(3);
    }
    if (i == 3) {
      phases[1].GetDict().Remove("paints");
    }
    EXPECT_NE(Playback().Evaluate(value), "");
  }
}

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
    if (name_.starts_with("playback_")) {
      Playback result;
      auto reason = result.Evaluate(row_);
      if (const auto* digest = row.FindString("receipt")) {
        RecordProperty("receipt", *digest);
      }
      RecordProperty("startup_changes", result.startup);
      RecordProperty("session_changes", result.changes);
      RecordProperty("zero_samples", result.zeros);
      RecordProperty("fresh_before", result.before);
      RecordProperty("fresh_after", result.after);
      if (row.FindInt("loss")) {
        RecordProperty("takeover_ms", result.takeover_ms);
        RecordProperty("first_positive_ms", result.positive_ms);
      }
      EXPECT_TRUE(reason.empty()) << reason;
      return;
    }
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
  const std::string_view mode = argc == 2 ? UNSAFE_BUFFERS(argv[1]) : "";
  std::string extra;
  if (argc != 1 && !(mode == "--evidence" && RegisterEvidence()) &&
      !(mode == "--network" && RegisterNetwork() && !(std::cin >> extra) &&
        std::cin.eof())) {
    std::cerr << "Invalid or incomplete release evidence\n";
    return 1;
  }
  return RUN_ALL_TESTS();
}
