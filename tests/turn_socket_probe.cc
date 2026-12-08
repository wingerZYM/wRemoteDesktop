// Exercise the actual remoting TURN stream and certificate verifier without a
// desktop session. Only public STUN Binding data is sent to the fixture.
#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/timer/timer.h"
#include "remoting/protocol/stream_packet_socket.h"
#include "third_party/webrtc/rtc_base/network/received_packet.h"

int main(int argc, char** argv) {
  base::AtExitManager at_exit;
  base::CommandLine::Init(argc, argv);
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  int port = 0;
  webrtc::IPAddress ip;
  if (!webrtc::IPFromString(cmd->GetSwitchValueASCII("ip"), &ip) ||
      !base::StringToInt(cmd->GetSwitchValueASCII("port"), &port) ||
      port <= 0 || port > 65535) {
    return 2;
  }
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("turn_probe");
  base::SingleThreadTaskExecutor io(base::MessagePumpType::IO);
  base::RunLoop loop;
  remoting::protocol::StreamPacketSocket stream;
  webrtc::SocketAddress remote(cmd->GetSwitchValueASCII("name"), port);
  remote.SetResolvedIP(ip);
  webrtc::PacketSocketTcpOptions options;
  options.opts = webrtc::PacketSocketFactory::OPT_STUN;
  if (cmd->HasSwitch("tls")) {
    options.opts |= webrtc::PacketSocketFactory::OPT_TLS;
  }
  std::array<uint8_t, 20> request = {
      0, 1, 0, 0, 0x21, 0x12, 0xa4, 0x42, 9, 1, 4, 0, 3, 5, 7, 7, 2, 4, 8, 6};
  bool sent = false;
  int replies = 0;
  bool invalid = false;
  bool closed = false;
  stream.SubscribeCloseEvent(&loop, [&](auto*, int) {
    closed = true;
    loop.Quit();
  });
  stream.RegisterReceivedPacketCallback(
      [&](auto*, const webrtc::ReceivedIpPacket& packet) {
        const auto data = packet.payload();
        if (data.size() < request.size() || data[0] != 1 || data[1] != 1 ||
            !std::ranges::equal(base::span(request).subspan<4>(),
                                base::span(data).subspan<4, 16>())) {
          invalid = true;
          loop.Quit();
          return;
        }
        if (++replies == 3) {
          loop.Quit();
          return;
        }
        // Send the next transaction after the first read has completed.
        ++request.back();
        sent = false;
      });
  if (!stream.InitClientTcp(webrtc::SocketAddress("0.0.0.0", 0), remote,
                            options)) {
    return 2;
  }
  base::RepeatingTimer send;
  send.Start(
      FROM_HERE, base::Milliseconds(10),
      base::BindRepeating(
          [](remoting::protocol::StreamPacketSocket* stream,
             const std::array<uint8_t, 20>* request, bool* sent,
             base::RunLoop* loop) {
            if (!*sent && stream->GetState() ==
                              webrtc::AsyncPacketSocket::STATE_CONNECTED) {
              *sent = stream->Send(request->data(), request->size(), {}) ==
                      static_cast<int>(request->size());
              if (!*sent) {
                loop->Quit();
              }
            }
          },
          base::Unretained(&stream), &request, &sent, base::Unretained(&loop)));
  base::OneShotTimer timer;
  timer.Start(FROM_HERE, base::Seconds(8), loop.QuitClosure());
  loop.Run();
  stream.Close();
  if (cmd->HasSwitch("expect-rejection")) {
    if (!closed || sent || replies || invalid) {
      return 1;
    }
    std::puts("PASS rejected connection before sending any TURN data");
  } else {
    if (!sent || replies != 3 || invalid) {
      return 1;
    }
    std::puts("PASS three distinct STUN replies over production TURN stream");
  }
  return 0;
}
