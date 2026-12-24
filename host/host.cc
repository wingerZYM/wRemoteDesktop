#include "remote_desktop/host/host.h"

#include <thread>

#include "base/base_paths.h"
#include "base/command_line.h"
#include "remote_desktop/app/settings/preferences.h"
#include "base/environment.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/path_service.h"
#include "base/run_loop.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "remote_desktop/host/host_context.h"
#include "remote_desktop/host/host_platform.h"
#include "remote_desktop/host/session_files.h"
#if BUILDFLAG(IS_WIN)
#include "remote_desktop/host/win/host_window.h"
#include "remote_desktop/shared/win/conversation_panel.h"
#elif BUILDFLAG(IS_LINUX)
#include "remote_desktop/host/linux/conversation_window.h"
#include "remote_desktop/host/linux/host_platform.h"
#else
#include "remote_desktop/host/mac/host_platform.h"
#endif
#include "mojo/core/embedder/embedder.h"
#include "net/base/network_change_notifier.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/tls.h"
#include "remoting/base/auto_thread_task_runner.h"
#include "remoting/base/host_settings.h"
#include "remoting/host/it2me/it2me_native_messaging_host.h"
#include "remoting/host/policy_watcher.h"

namespace remote_desktop {
namespace {
// A grant is bound to the full operator-supplied profile (including the
// trust mode and pin). Never forward it to a different signaling override.
std::optional<std::string> ReadHostGrant(const Invitation& profile) {
  auto configured = base::Environment::Create()->GetVar("WRD_HOST_GRANT_FILE");
  base::FilePath path;
  if (configured) {
    path = base::FilePath::FromUTF8Unsafe(*configured);
    if (!path.IsAbsolute()) {
      return std::nullopt;
    }
  } else {
    if (!base::PathService::Get(base::DIR_HOME, &path)) {
      return std::nullopt;
    }
    path = path.AppendASCII(".wrd-host-grant");
  }
  base::File file(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!file.IsValid()) {
    if (!configured &&
        file.error_details() == base::File::FILE_ERROR_NOT_FOUND) {
      return std::string();
    }
    return std::nullopt;
  }
  auto stream = base::ScopedFILE(base::FileToFILE(std::move(file), "rb"));
  std::string data;
  if (!stream ||
      !base::ReadStreamToStringWithMaxSize(stream.get(), 1024, &data)) {
    return std::nullopt;
  }
  auto lines = base::SplitStringPiece(data, "\n", base::TRIM_WHITESPACE,
                                      base::SPLIT_WANT_NONEMPTY);
  if (lines.size() != 2 || lines[0] != profile.ServiceProfile() ||
      !IsHostGrant(lines[1])) {
    return std::nullopt;
  }
  return std::string(lines[1]);
}

void EndRegistration(const Invitation& profile, const std::string& token) {
  std::string_view error;
  if (auto connection = ConnectService(profile, error)) {
    std::string response;
    if (connection->Post("/assist/end", token, {}, response) == 200) {
      Status("REVOKED");
    }
  }
}

void RenewRegistration(const Invitation& profile,
                       const std::string& token,
                       base::TimeTicks last_success,
                       base::WaitableEvent& stop,
                       base::RepeatingClosure quit) {
  while (!stop.TimedWait(base::Seconds(kHostRenewSeconds))) {
    auto started = base::TimeTicks::Now();
    std::string_view error;
    auto connection = ConnectService(profile, error);
    std::string response;
    int status =
        connection ? connection->Post("/assist/renew", token, {}, response) : 0;
    if (status == 200) {
      last_success = started;
    }
    if (status == 401 || status == 403 ||
        base::TimeTicks::Now() - last_success >=
            base::Seconds(kHostLeaseSeconds)) {
      quit.Run();
      return;
    }
  }
}

class Session final : public extensions::NativeMessageHost::Client {
 public:
  Session(Invitation invite, std::string token, base::RepeatingClosure quit)
      : invite_(std::move(invite)),
        token_(std::move(token)),
        quit_(std::move(quit)) {}
  void PostMessageFromNativeHost(const std::string& message) override {
    auto m = base::JSONReader::ReadDict(message, base::JSON_PARSE_RFC);
    if (!m) {
      return;
    }
    const auto* type = m->FindString("type");
    if (!type) {
      return;
    }
    if (*type == "error" || *type == "policyError") {
      CloseChannel("");
      return;
    }
    const auto* state = m->FindString("state");
    if (*type != "hostStateChanged" || !state) {
      return;
    }
    if (*state == "RECEIVED_ACCESS_CODE") {
      if (ready_) {
        // Upstream reuses its access code after a peer leaves before approval.
        // Our service has already consumed it. Finish this one-code session.
        Status("DISCONNECTED");
        quit_.Run();
        return;
      }
      const auto* code = m->FindString("accessCode");
      if (!code) {
        CloseChannel("");
        return;
      }
      std::string_view error;
      auto connection = ConnectService(invite_, error);
      std::string response;
      if (!IsSupportCode(*code) || !connection ||
          connection->Post("/assist/publish", token_, *code, response) != 200) {
        CloseChannel("");
        return;
      }
      Status("READY " + *code);
      ready_ = true;
    } else if (*state == "CONNECTING" || *state == "CONNECTED") {
      Status(*state);
    } else if (*state == "DISCONNECTED") {
      Status("DISCONNECTED");
      quit_.Run();
    }
  }
  void CloseChannel(const std::string&) override {
    failed_ = true;
    Status("HOST_ERROR");
    quit_.Run();
  }
  bool ok() const { return ready_ && !failed_; }

 private:
  Invitation invite_;
  std::string token_;
  base::RepeatingClosure quit_;
  bool ready_ = false, failed_ = false;
};
}  // namespace
int RunHost() {
  prefs::InitializeSession(true);
  diagnostics::Begin(true);
  remoting::HostSettings::Initialize();
  InitializeHostPlatform();
  mojo::core::Init();
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("wRDHost");
#if BUILDFLAG(IS_MAC)
  base::SingleThreadTaskExecutor ui(
      HasMacDesktop() ? base::MessagePumpType::UI : base::MessagePumpType::IO);
#else
  base::SingleThreadTaskExecutor ui(base::MessagePumpType::UI);
#endif
  std::unique_ptr<net::NetworkChangeNotifier> notifier(
      net::NetworkChangeNotifier::CreateIfNeeded());
  auto profile = ReadServiceProfile();
  if (!profile) {
    Status("CONFIG_ERROR");
    return 1;
  }
  std::string_view error;
  auto lease = ConnectService(*profile, error);
  if (!lease) {
    Status(error);
    return 1;
  }
  auto grant = ReadHostGrant(*profile);
  if (!grant) {
    Status("ADMISSION_DENIED");
    return 1;
  }
  std::string host_token;
  auto opened_at = base::TimeTicks::Now();
  int status = lease->Post("/assist/open-lease", *grant, {}, host_token);
  const bool explicit_lease = status == 200;
  if (!explicit_lease && grant->empty() &&
      profile->trust == ServerTrust::kPinned &&
      (status == 401 || status == 404)) {
    // A pre-renewal direct TLS server binds the registration to this socket.
    lease = ConnectService(*profile, error);
    status = lease ? lease->Post("/assist/open", {}, {}, host_token) : 0;
  }
  if (status != 200 || host_token.size() != 43) {
    if (status == 401 || status == 403) {
      Status("ADMISSION_DENIED");
    } else if (status == 429) {
      Status("RATE_LIMIT");
    } else if (status == 503) {
      Status("CAPACITY_FULL");
    } else {
      Status("HOST_ERROR");
    }
    return 1;
  }
  base::ScopedClosureRunner revoke(
      base::BindOnce(&EndRegistration, *profile, host_token));
  auto endpoint = lease->endpoint;
  auto der = lease->der;
  if (explicit_lease) {
    lease.reset();
  }
  if (!LoadSessionIcePolicy(*profile, host_token)) {
    Status("HOST_ERROR");
    return 1;
  }
  base::RunLoop drained;
  base::RepeatingTimer diagnostics_timer;
  diagnostics_timer.Start(FROM_HERE, base::Seconds(1), base::BindRepeating([] {
                            auto line = diagnostics::WireSnapshot();
                            if (!line.empty()) {
                              Status(line);
                            }
                          }));
  auto upstream = remoting::ChromotingHostContext::Create(
      base::MakeRefCounted<remoting::AutoThreadTaskRunner>(
          ui.task_runner(), drained.QuitClosure()));
  if (!upstream) {
    return 1;
  }
  auto context = WithSignalingContext(std::move(upstream), std::move(der),
                                      std::move(endpoint));
  auto policy = remoting::PolicyWatcher::CreateWithTaskRunner(
      context->file_task_runner(), context->management_service());
#if BUILDFLAG(IS_LINUX)
  LinuxHostEventSources events(context->input_task_runner());
#endif
  auto network_runner = context->network_task_runner()->task_runner();
#if BUILDFLAG(IS_WIN)
  auto dialogs = base::BindRepeating(&MakeUploadDialog);
#elif BUILDFLAG(IS_LINUX)
  LinuxConversationWindow panel(network_runner);
  auto dialogs = panel.Dialogs(ui.task_runner());
#else
  auto dialogs =
      base::BindRepeating(&MakeMacHostUploadDialog, ui.task_runner());
#endif
  network_runner->PostTask(
      FROM_HERE, base::BindOnce(&HostSessionFiles::Configure,
                                context->input_task_runner()->task_runner(),
                                std::move(dialogs)));
  base::RunLoop loop;
  Session session(*profile, host_token, loop.QuitClosure());
  auto host = std::make_unique<remoting::It2MeNativeMessagingHost>(
      false, std::move(policy), std::move(context), CreateHostFactory());
  base::WaitableEvent stop_renewing;
  std::thread renewer;
  if (explicit_lease) {
    renewer = std::thread(RenewRegistration, std::cref(*profile),
                          std::cref(host_token), opened_at,
                          std::ref(stop_renewing), loop.QuitClosure());
  }
  host->Start(&session);
  auto connect = base::Value::Dict()
                     .Set("id", "connect")
                     .Set("type", "connect")
                     .Set("userName", kHost)
                     .Set("authorizedHelper", kViewer)
                     .Set("signalingAccessToken", host_token)
                     .Set("apiAccessToken", host_token);
  host->OnMessage(base::WriteJson(connect).value());
  base::RepeatingTimer stop;
#if BUILDFLAG(IS_WIN)
  ConversationPanel panel;
  const bool panel_ready = panel.Create(
      nullptr, base::BindRepeating(
                   [](scoped_refptr<base::SequencedTaskRunner> runner) {
                     runner->PostTask(
                         FROM_HERE,
                         base::BindOnce(&HostSessionFiles::SendFromHostWindow));
                   },
                   network_runner));
  stop.Start(FROM_HERE, base::Milliseconds(150),
             base::BindRepeating(
                 [](ConversationPanel* panel, base::RunLoop* loop,
                    scoped_refptr<base::SequencedTaskRunner> network) {
                   if (!PollHostWindow(network.get(), *panel)) {
                     loop->Quit();
                   }
                 },
                 base::Unretained(&panel), &loop, network_runner));
#elif BUILDFLAG(IS_LINUX)
  const bool panel_ready = true;
  stop.Start(FROM_HERE, base::Milliseconds(150),
             base::BindRepeating(
                 [](LinuxConversationWindow* panel, base::RunLoop* loop) {
                   if (StopRequested()) {
                     loop->Quit();
                   } else {
                     panel->Poll();
                   }
                 },
                 base::Unretained(&panel), &loop));
#else
  const bool panel_ready = true;
  StartMacHostWindowTimer(stop, network_runner, loop.QuitClosure());
#endif
  if (panel_ready) {
    loop.Run();
  } else {
    Status("HOST_ERROR");
  }
  stop.Stop();
  stop_renewing.Signal();
  host.reset();
#if BUILDFLAG(IS_LINUX)
  events.Stop();
#endif
  if (renewer.joinable()) {
    renewer.join();
  }
  // It2Me posts its final stanzas, then destroys its signaling objects on
  // their own sequence. Keep the registration valid until that work finishes.
  drained.Run();
  revoke.RunAndReset();
  lease.reset();
  base::ThreadPoolInstance::Get()->Shutdown();
  return panel_ready && session.ok() ? 0 : 1;
}
}  // namespace remote_desktop
