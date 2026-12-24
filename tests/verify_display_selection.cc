#include <cstdio>
#include "testing/gtest/include/gtest/gtest.h"

#include "remote_desktop/viewer/display_selection.h"
#include "remoting/proto/control.pb.h"
#include "remoting/proto/coordinates.pb.h"
#include "remoting/protocol/coordinate_converter.h"

TEST(DisplaySelectionTest, CoordinatesReplacementAndUnplug) {
  remote_desktop::DisplaySelection selection;
  remoting::protocol::VideoLayout layout;
  layout.add_video_track()->set_width(3840);  // Legacy whole-desktop geometry.
  auto* second = layout.add_video_track();
  constexpr int64_t kSecondary = 0x100000002LL;
  second->set_screen_id(kSecondary);
  second->set_media_stream_id("right");
  second->set_position_x(1920);
  second->set_position_y(0);
  second->set_width(1920);
  second->set_height(1080);
  auto* main = layout.add_video_track();
  main->set_screen_id(0);
  main->set_media_stream_id("left");
  main->set_position_x(0);
  main->set_position_y(0);
  main->set_width(1920);
  main->set_height(1080);
  layout.set_primary_screen_id(0);
  ASSERT_TRUE(selection.Update(layout));
  ASSERT_TRUE(selection.items().size() == 2 && selection.selected() == 0);
  ASSERT_TRUE(selection.stream() == "left");
  remoting::protocol::CoordinateConverter host;
  host.set_video_layout(layout);
  remoting::protocol::FractionalCoordinate center;
  center.set_x(0.5f);
  center.set_y(0.5f);
  center.set_screen_id(selection.selected().value());
  ASSERT_TRUE(host.ToGlobalAbsoluteCoordinate(center)->equals({960, 540}));
  ASSERT_TRUE(selection.Select(kSecondary) && selection.stream() == "right");
  center.set_screen_id(selection.selected().value());
  ASSERT_TRUE(host.ToGlobalAbsoluteCoordinate(center)->equals({2880, 540}));
  ASSERT_TRUE(!selection.Select(99) && selection.selected() == kSecondary);
  const auto revision = selection.revision();
  ASSERT_TRUE(!selection.Update(layout) && selection.revision() == revision);
  layout.mutable_video_track()->SwapElements(1, 2);
  ASSERT_TRUE(!selection.Update(layout) && selection.revision() != revision);
  ASSERT_TRUE(selection.selected() == kSecondary);
  layout.mutable_video_track(2)->set_media_stream_id("replacement");
  ASSERT_TRUE(selection.Update(layout) && selection.stream() == "replacement");
  layout.mutable_video_track()->RemoveLast();  // Selected monitor unplugged.
  ASSERT_TRUE(selection.Update(layout) && selection.selected() == 0);
  layout.Clear();
  ASSERT_TRUE(selection.Update(layout) && !selection.selected() &&
              selection.stream().empty());
  auto* only = layout.add_video_track();
  only->set_screen_id(7);
  only->set_media_stream_id("only");
  ASSERT_TRUE(selection.Update(layout) && selection.selected() == 7);
}
