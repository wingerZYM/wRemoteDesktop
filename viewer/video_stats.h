#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "base/memory/weak_ptr.h"
#include "remoting/protocol/client_video_stats_dispatcher.h"
#include "remoting/protocol/video_stats_stub.h"

namespace remote_desktop {

// The Host opens one stats channel for the connection. Media sinks, in
// contrast, are replaced whenever the Viewer changes displays.
class ViewerVideoStats final
    : public remoting::protocol::VideoStatsStub,
      public remoting::protocol::ChannelDispatcherBase::EventHandler {
 public:
  ViewerVideoStats();
  ~ViewerVideoStats() override;

  void Open(const std::string& label,
            std::unique_ptr<remoting::protocol::MessagePipe> pipe);
  void Select(const std::string& label, std::optional<int64_t> screen);
  void Bind(base::WeakPtr<remoting::protocol::VideoStatsStub> sink);
  bool is_connected() const;
  void Close();

 private:
  void OnChannelInitialized(
      remoting::protocol::ChannelDispatcherBase*) override {}
  void OnChannelClosed(remoting::protocol::ChannelDispatcherBase*) override {}
  void OnVideoFrameStats(
      uint32_t frame_id,
      const remoting::protocol::HostFrameStats& stats) override;

  std::string channel_;
  std::string stream_;
  std::optional<int64_t> screen_;
  base::WeakPtr<remoting::protocol::VideoStatsStub> sink_;
  std::unique_ptr<remoting::protocol::ClientVideoStatsDispatcher> dispatcher_;
};

}  // namespace remote_desktop
