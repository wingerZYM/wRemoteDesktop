#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace remoting::protocol {
class VideoLayout;
}

namespace remote_desktop {

struct ViewerDisplay {
  int64_t id;
  std::string stream;
  bool primary;
  bool operator==(const ViewerDisplay&) const = default;
};

class DisplaySelection {
 public:
  DisplaySelection();
  ~DisplaySelection();
  // Return true when the renderer must be rebound and old input released.
  bool Update(const remoting::protocol::VideoLayout& layout);
  bool Select(int64_t id);
  const std::vector<ViewerDisplay>& items() const { return items_; }
  std::optional<int64_t> selected() const { return selected_; }
  std::string stream() const;
  unsigned revision() const { return revision_; }

 private:
  std::vector<ViewerDisplay> items_;
  std::optional<int64_t> preferred_;
  std::optional<int64_t> selected_;
  unsigned revision_ = 0;
};

}  // namespace remote_desktop
