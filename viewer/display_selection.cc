#include "remote_desktop/viewer/display_selection.h"

#include <algorithm>
#include <utility>

#include "remoting/proto/control.pb.h"

namespace remote_desktop {

DisplaySelection::DisplaySelection() = default;
DisplaySelection::~DisplaySelection() = default;

std::string DisplaySelection::stream() const {
  for (const auto& item : items_) {
    if (item.id == selected_)
      return item.stream;
  }
  return {};
}

bool DisplaySelection::Update(const remoting::protocol::VideoLayout& layout) {
  std::vector<ViewerDisplay> items;
  for (const auto& track : layout.video_track()) {
    if (!track.has_screen_id() || track.media_stream_id().empty() ||
        std::ranges::find(items, track.screen_id(), &ViewerDisplay::id) != items.end())
      continue;
    items.push_back({track.screen_id(), track.media_stream_id(),
                     layout.has_primary_screen_id() &&
                         layout.primary_screen_id() == track.screen_id()});
  }
  if (items == items_)
    return false;
  const auto old_id = selected_;
  const auto old_stream = stream();
  items_ = std::move(items);
  ++revision_;
  if (preferred_ && std::ranges::find(items_, *preferred_, &ViewerDisplay::id) == items_.end())
    preferred_.reset();
  selected_ = preferred_;
  if (!selected_ && !items_.empty()) {
    auto primary = std::ranges::find(items_, true, &ViewerDisplay::primary);
    selected_ = primary == items_.end() ? items_.front().id : primary->id;
  }
  return old_id != selected_ || old_stream != stream();
}

bool DisplaySelection::Select(int64_t id) {
  if (std::ranges::find(items_, id, &ViewerDisplay::id) == items_.end())
    return false;
  preferred_ = id;
  if (id == selected_)
    return false;
  selected_ = id;
  ++revision_;
  return true;
}

}  // namespace remote_desktop
