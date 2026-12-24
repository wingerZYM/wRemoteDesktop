#include "remote_desktop/viewer/viewer.h"

#include "base/command_line.h"
#include "remote_desktop/app/settings/preferences.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/timer/timer.h"
#include "mojo/core/embedder/embedder.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/network_context.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/signaling_url_loader.h"
#include "remote_desktop/shared/tls.h"
#include "remote_desktop/viewer/session_clipboard.h"
#include "remote_desktop/viewer/signaling_drain.h"
#include "remote_desktop/viewer/viewer_window.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/transitional_url_loader_factory_owner.h"
#include "viewer_client.h"

int remote_desktop::RunViewer(std::string invitation) {
  prefs::InitializeSession(false);
  diagnostics::Begin(false);
  invitation = NormalizeSupportCode(invitation);
  const bool by_code = IsSupportCode(invitation);
  auto parsed = by_code ? ReadServiceProfile() : Invitation::Parse(invitation);
  if (!parsed) {
    Status(by_code ? "CONFIG_ERROR" : "INVALID");
    return 2;
  }
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("wRDViewer");
  std::string_view error;
  auto connection = ConnectService(*parsed, error);
  if (!connection) {
    Status(error);
    return 2;
  }
  if (by_code) {
    int status =
        connection->Post("/assist/claim", {}, invitation, parsed->token);
    if (status != 200 || parsed->token.size() != 22) {
      Status(status == 404   ? "CODE_UNAVAILABLE"
             : status == 429 ? "RATE_LIMIT"
                             : "UNREACHABLE");
      return 2;
    }
    parsed->code = invitation;
  }
  if (!LoadSessionIcePolicy(*parsed, parsed->token)) {
    Status("UNREACHABLE");
    return 2;
  }
  auto endpoint = std::move(connection->endpoint);
  auto der = std::move(connection->der);
  connection.reset();
  auto* args = base::CommandLine::ForCurrentProcess();
  mojo::core::Init();
  base::SingleThreadTaskExecutor io(base::MessagePumpType::IO);
  auto context =
      base::MakeRefCounted<NetworkContext>(io.task_runner(), std::move(der));
  network::TransitionalURLLoaderFactoryOwner network(context, true);
  base::RunLoop loop;
  auto window =
      CreateViewerWindow(loop.QuitClosure(), args->HasSwitch("first-frame"));
  SignalingDrain outgoing;
  remoting::RemotingClient client(
      loop.QuitClosure(), window.get(),
      CreateSignalingUrlLoader(network.GetURLLoaderFactory(), endpoint));
  if (!window->Open(&client)) {
    return 2;
  }
  client.SetDisplayChangedCallback(base::BindRepeating(
      &ViewerWindow::OnDisplayChanged, base::Unretained(window.get())));
  std::unique_ptr<SessionClipboard> clipboard;
  if (!args->HasSwitch("first-frame")) {
    clipboard = std::make_unique<SessionClipboard>(client);
  }
  client.AddObserver(window.get());
  base::RepeatingTimer pump;
  base::RepeatingTimer diagnostics_timer;
  diagnostics_timer.Start(FROM_HERE, base::Seconds(1), base::BindRepeating([] {
                            auto line = diagnostics::WireSnapshot();
                            if (!line.empty()) {
                              Status(line);
                            }
                          }));
  pump.Start(FROM_HERE, base::Milliseconds(15),
             base::BindRepeating(
                 [](ViewerWindow* window, base::RunLoop* loop) {
                   if (StopRequested()) {
                     loop->Quit();
                   } else {
                     window->Pump();
                   }
                 },
                 window.get(), &loop));
  base::OneShotTimer timeout;
  if (args->HasSwitch("first-frame")) {
    timeout.Start(FROM_HERE, base::Seconds(90), loop.QuitClosure());
  }
  Status("REQUESTING");
  client.StartSession(parsed->code, {parsed->token, kViewer});
  loop.Run();
  pump.Stop();
  diagnostics_timer.Stop();
  Status(diagnostics::WireSnapshot());
  clipboard.reset();
  client.RemoveObserver(window.get());
  client.SetDisplayChangedCallback({});
  window->Detach();
  client.StopSession();
  outgoing.Wait();
  client.StopSignaling();
  return window->saw_frame() ? 0 : 1;
}
