// Only for the isolated Linux 159 test client. No production target includes it.
#pragma once

#include <atomic>
#include <charconv>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace remote_desktop::av1_trial {

using Fields = std::map<std::string, std::string>;

inline bool Eligible(const Fields& fields) {
  auto get = [&](const char* key) -> std::string_view {
    auto it = fields.find(key);
    if (it == fields.end()) {
      return {};
    }
    return it->second;
  };
  const auto cap = get("limit_bps");
  if (cap.empty() || cap != get("sender_limit_bps")) {
    return false;
  }
  unsigned limit = 0;
  const char* end = std::to_address(cap.end());
  const auto result = std::from_chars(cap.data(), end, limit);
  return result.ec == std::errc{} && result.ptr == end && limit > 0 &&
         limit <= 2000000 && get("limit_ok") == "1" &&
         get("sender_ok") == "1" && get("sender_count") == "1" &&
         get("sender_failures") == "0" && get("streams") == "1" &&
         get("route") == "relay" && get("transport") == "tcp" &&
         get("encoder_codec") == "AV1" && get("encoder_backend") == "libaom";
}

// A short lease from the last complete one-second Host sample. Clear it
// synchronously when the encoder or route changes, or a new write begins.
class RepeatTrial {
 public:
  void Reset() { until_ms_.store(0); }

  bool Sample(bool enabled, const Fields& fields, int64_t now_ms) {
    const bool active = enabled && Eligible(fields);
    until_ms_.store(active ? now_ms + 1500 : 0);
    return active;
  }

  bool Extend(int64_t now_ms) {
    if (now_ms >= until_ms_.load()) {
      return false;
    }
    ++extensions_;
    return true;
  }

  int extensions() const { return extensions_.load(); }

 private:
  std::atomic<int64_t> until_ms_{0};
  std::atomic<int> extensions_{0};
};

inline constinit RepeatTrial trial;

}  // namespace remote_desktop::av1_trial
