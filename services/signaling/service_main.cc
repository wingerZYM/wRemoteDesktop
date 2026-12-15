#include "remote_desktop/services/signaling/service_platform.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <optional>
#include <string_view>

#include "base/base64.h"
#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/environment.h"
#include "base/logging.h"
#if __has_include("base/logging/logging_settings.h")
#include "base/logging/logging_settings.h"
#endif
#include "base/time/time.h"
#include "net/base/ip_address.h"
#include "net/base/ip_endpoint.h"
#include "net/base/url_util.h"
#include "base/files/important_file_writer.h"
#include "base/path_service.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "net/cert/x509_certificate.h"
#include "remote_desktop/services/signaling/signaling.h"
#include "remote_desktop/shared/runtime.h"

namespace remote_desktop {
namespace {
std::optional<Identity> ServerIdentity(const base::FilePath& path,
                                       const std::vector<std::string>& addresses) {
  std::string packed;
  if (base::PathExists(path)) {
    if (!ReadPrivateState(path, packed))
      return {};
    auto split = packed.find('\n');
    std::string der;
    if (split == packed.npos ||
        !base::Base64Decode(std::string_view(packed).substr(0, split), &der))
      return {};
    return LoadIdentity(std::move(der), base::as_byte_span(packed).subspan(split + 1));
  }

  std::vector<uint8_t> key;
  auto id = CreateIdentity(addresses, key);
  if (!id)
    return {};
  packed = base::Base64Encode(id->der) + "\n";
  packed.append(reinterpret_cast<const char*>(key.data()), key.size());
  return WritePrivateState(path, packed) ? std::move(id) : std::nullopt;
}

// Use the same host/port syntax as remoting::protocol::IceConfig. Restrict
// schemes and query options to the transports the clients actually implement.
bool ParseTurnUrls(std::string_view list, TurnConfig& turn) {
  for (auto url : base::SplitStringPiece(list, ",", base::TRIM_WHITESPACE,
                                         base::SPLIT_WANT_ALL)) {
    auto parts = base::SplitStringOnce(url, ':');
    if (!parts)
      return false;
    auto [scheme, authority] = *parts;
    const bool stun = scheme == "stun";
    if (!stun && scheme != "turn" && scheme != "turns")
      return false;
    const auto query = authority.find('?');
    if (query != authority.npos) {
      const auto option = authority.substr(query);
      if (stun || (option != "?transport=tcp" &&
                   !(scheme == "turn" && option == "?transport=udp")))
        return false;
      authority = authority.substr(0, query);
    }
    std::string host;
    int port;
    if (!net::ParseHostAndPort(authority, &host, &port) || port == 0)
      return false;
    auto ip = net::IPAddress::FromIPLiteral(host);
    if (ip) {
      // IPAddressMatchesPrefix also handles IPv4-mapped IPv6 addresses.
      const bool multicast = net::IPAddressMatchesPrefix(
          *ip, net::IPAddress(224, 0, 0, 0), 4) ||
          (ip->IsIPv6() && ip->bytes()[0] == 0xff);
      if (ip->IsZero() || multicast)
        return false;
    }
    if ((!ip || ip->IsIPv4()) && !IsValidServiceHost(host))
      return false;
    auto& urls = stun ? turn.stun_urls : turn.relay_urls;
    if (std::ranges::find(urls, url) == urls.end())
      urls.emplace_back(url);
  }
  return !turn.relay_urls.empty();
}

// The private server settings file is separate from the public client profile
// written to the state directory. Its values are literal text, never shell input.
class ServiceConfig {
 public:
  bool Load(const base::CommandLine& cmd) {
    if (!cmd.HasSwitch("config"))
      return true;
    path = cmd.GetSwitchValuePath("config");
    std::string contents;
    if (!path.IsAbsolute() ||
        !base::ReadFileToStringWithMaxSize(path, &contents, 64 * 1024)) {
      std::fprintf(stderr, "Cannot read the specified absolute signaling config path.\n");
      return false;
    }
    constexpr std::string_view keys[] = {
        "LOG_FILE", "LOG_LEVEL", "MAX_ROOMS", "MAX_WORKERS",
        "OPENS_PER_MINUTE", "CLAIM_MISSES_PER_MINUTE", "TURN_SECRET", "TURN_MAX_RATE_KBPS",
        "ALLOW_GUEST_HOSTS", "GUEST_OPENS_PER_MINUTE", "MAX_GUEST_ROOMS_PER_SOURCE"};
    for (auto line : base::SplitStringPiece(contents, "\n", base::TRIM_WHITESPACE,
                                            base::SPLIT_WANT_NONEMPTY)) {
      if (line.starts_with('#'))
        continue;
      auto eq = line.find('=');
      auto key = base::TrimWhitespaceASCII(line.substr(0, eq), base::TRIM_ALL);
      if (eq == line.npos || std::ranges::find(keys, key) == std::end(keys) ||
          !values_.emplace(key, base::TrimWhitespaceASCII(line.substr(eq + 1),
                                                          base::TRIM_ALL)).second) {
        std::fprintf(stderr, "Invalid or duplicate signaling config entry.\n");
        return false;
      }
    }
    return true;
  }

  std::optional<std::string> Get(base::cstring_view key, base::cstring_view legacy = "") const {
    auto it = values_.find(key.c_str());
    if (it != values_.end())
      return it->second;
    if (auto value = env_->GetVar(key))
      return value;
    return legacy.empty() ? std::nullopt : env_->GetVar(legacy);
  }

  base::FilePath path;

 private:
  std::map<std::string, std::string> values_;
  std::unique_ptr<base::Environment> env_ = base::Environment::Create();
};

bool InitializeServiceLogging(const ServiceConfig& config) {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  const auto level = cmd->HasSwitch("log-level")
                         ? cmd->GetSwitchValueASCII("log-level")
                         : config.Get("LOG_LEVEL", "WRD_SIGNALING_LOG_LEVEL").value_or("info");
  int severity = logging::LOGGING_INFO;
  if (level == "debug") {
    severity = logging::LOGGING_VERBOSE;
  } else if (level == "warning") {
    severity = logging::LOGGING_WARNING;
  } else if (level == "error") {
    severity = logging::LOGGING_ERROR;
  } else if (level != "info") {
    std::fprintf(stderr, "Expected signaling log level: debug, info, warning or error.\n");
    return false;
  }

  logging::LoggingSettings settings;
  settings.logging_dest = logging::LOG_TO_STDERR;
  const auto env_file = config.Get("LOG_FILE", "WRD_SIGNALING_LOG_FILE");
  if (cmd->HasSwitch("log-file") || env_file) {
    const auto path = cmd->HasSwitch("log-file")
                          ? cmd->GetSwitchValuePath("log-file")
                          : base::FilePath::FromUTF8Unsafe(*env_file);
    if (!path.IsAbsolute()) {
      std::fprintf(stderr, "Expected an absolute signaling log file path.\n");
      return false;
    }
    settings.logging_dest = logging::LOG_TO_FILE;
#if BUILDFLAG(IS_WIN)
    // Pass the handle so a failure cannot silently redirect to debug.log.
    base::File file(path, base::File::FLAG_OPEN_ALWAYS | base::File::FLAG_APPEND);
    if (!file.IsValid()) {
      std::fprintf(stderr, "Cannot open the configured signaling log file.\n");
      return false;
    }
    settings.log_file = file.TakePlatformFile();
#else
    settings.log_file_path = path.value();
#endif
  }
  if (!logging::InitLogging(settings)) {
    std::fprintf(stderr, "Cannot initialize the configured signaling log.\n");
    return false;
  }
  logging::SetMinLogLevel(severity);
  return true;
}

int Run(const ServiceConfig& config) {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  auto dir = cmd->GetSwitchValuePath("state-dir");
  if (dir.empty()) {
    base::FilePath exe;
    if (!base::PathService::Get(base::FILE_EXE, &exe))
      return 1;
    dir = exe.DirName();
  }
  const auto profile_path = dir.AppendASCII("signaling.conf");
  if (!config.path.empty() && base::PathExists(profile_path)) {
    const auto settings = base::MakeAbsoluteFilePath(config.path);
    const auto profile = base::MakeAbsoluteFilePath(profile_path);
#if BUILDFLAG(IS_WIN)
    const bool same = base::FilePath::CompareEqualIgnoreCase(settings.value(), profile.value());
#else
    const bool same = settings == profile;
#endif
    if (same) {
      LOG(ERROR) << "Store private server settings outside the generated client profile path.";
      return 1;
    }
  }
  const bool http = cmd->HasSwitch("http-loopback");
  const auto bind_text = cmd->HasSwitch("listen-address")
                             ? cmd->GetSwitchValueASCII("listen-address") : (http ? "127.0.0.1" : "0.0.0.0");
  auto bind_ip = net::IPAddress::FromIPLiteral(bind_text);
  if (!bind_ip || !bind_ip->IsIPv4() || bind_ip->ToString() != bind_text) {
    LOG(ERROR) << "--listen-address expects a dotted-decimal IPv4 address.";
    return 1;
  }
  if (http && (!bind_ip->IsLoopback() || !cmd->HasSwitch("advertise-host"))) {
    LOG(ERROR) << "--http-loopback requires a loopback bind and --advertise-host.";
    return 1;
  }
  if (cmd->HasSwitch("listen-port") && cmd->HasSwitch("port")) {
    LOG(ERROR) << "Specify either --listen-port or its legacy alias --port.";
    return 1;
  }
  int port = 45873;
  const char* port_switch = cmd->HasSwitch("listen-port") ? "listen-port" : "port";
  if (cmd->HasSwitch(port_switch) &&
      (!base::StringToInt(cmd->GetSwitchValueASCII(port_switch), &port) || port < 0 || port > 65535)) {
    LOG(ERROR) << "Invalid listening port.";
    return 1;
  }
  int published_port = 0;
  if (cmd->HasSwitch("advertise-port") &&
      (!base::StringToInt(cmd->GetSwitchValueASCII("advertise-port"), &published_port) ||
       published_port < 1 || published_port > 65535)) {
    LOG(ERROR) << "--advertise-port expects a port from 1 to 65535.";
    return 1;
  }
  const bool explicit_host = cmd->HasSwitch("advertise-host");
  std::vector<std::string> addresses;
  if (explicit_host) {
    auto name = cmd->GetSwitchValueASCII("advertise-host");
    if (!IsValidServiceHost(name)) {
      LOG(ERROR) << "--advertise-host expects a DNS hostname or IPv4 address.";
      return 1;
    }
    addresses.push_back(std::move(name));
  } else if (!bind_ip->IsZero()) {
    if (!IsValidServiceHost(bind_text))
      return 1;
    addresses.push_back(bind_text);
  } else {
    addresses = LocalAddresses();
  }
  base::File lock = LockStateDirectory(dir);
  if (!lock.IsValid()) {
    LOG(ERROR) << "Cannot lock state directory. Check permissions and other instances.";
    return 1;
  }
  std::optional<Identity> id;
  if (!http) {
    auto certificate_names = addresses;
    if (!explicit_host && bind_ip->IsZero() &&
        std::ranges::find(certificate_names, "127.0.0.1") == certificate_names.end())
      certificate_names.emplace_back("127.0.0.1");
    id = ServerIdentity(dir.AppendASCII("signaling.identity"), certificate_names);
    if (!id) {
      LOG(ERROR) << "Cannot load or save the server identity for the service account.";
      return 1;
    }
    auto cert = net::X509Certificate::CreateFromBytes(base::as_byte_span(id->der));
    if (!cert || cert->valid_start() > base::Time::Now() || cert->HasExpired()) {
      LOG(ERROR) << "Certificate expired or unreadable. Rotate identity and redistribute signaling.conf.";
      return 1;
    }
    std::erase_if(addresses, [&](const auto& host) { return !cert->VerifyNameMatch(host); });
    if (addresses.empty()) {
      LOG(ERROR) << "Identity does not cover the advertised host. Use a new state directory or restore the configured name.";
      return 1;
    }
  }
  AdmissionPolicy admission;
  if (cmd->HasSwitch("guest-hosts") && cmd->HasSwitch("allow-anonymous-hosts")) {
    LOG(ERROR) << "Choose --guest-hosts or legacy --allow-anonymous-hosts, not both.";
    return 1;
  }
  const auto guests = cmd->HasSwitch("guest-hosts")
                          ? cmd->GetSwitchValueASCII("guest-hosts")
                          : config.Get("ALLOW_GUEST_HOSTS").value_or("false");
  if (guests != "true" && guests != "false") {
    LOG(ERROR) << "ALLOW_GUEST_HOSTS / --guest-hosts must be true or false.";
    return 1;
  }
  admission.allow_guests = guests == "true" || cmd->HasSwitch("allow-anonymous-hosts");
  if (cmd->HasSwitch("allow-anonymous-hosts") && cmd->HasSwitch("host-grants-dir")) {
    LOG(ERROR) << "Choose either anonymous hosts or a host grants directory.";
    return 1;
  }
  if (!cmd->HasSwitch("allow-anonymous-hosts")) {
    admission.grants = cmd->HasSwitch("host-grants-dir")
                           ? cmd->GetSwitchValuePath("host-grants-dir")
                           : dir.AppendASCII("host-grants");
    if (admission.grants.empty())
      return 1;
  }
  if (cmd->HasSwitch("trusted-proxy-ip")) {
    auto proxy = net::IPAddress::FromIPLiteral(cmd->GetSwitchValueASCII("trusted-proxy-ip"));
    if (!http || !proxy || !proxy->IsIPv4() || !proxy->IsLoopback()) {
      LOG(ERROR) << "--trusted-proxy-ip requires an HTTP loopback proxy.";
      return 1;
    }
    admission.trusted_proxy = proxy->ToString();
  }
  auto limit = [&](const char* name, base::cstring_view key, unsigned& value, unsigned maximum) {
    auto text = cmd->HasSwitch(name) ? std::make_optional(cmd->GetSwitchValueASCII(name))
                                     : config.Get(key);
    if (!text)
      return true;
    return base::StringToUint(*text, &value) &&
           value > 0 && value <= maximum;
  };
  if (!limit("max-rooms", "MAX_ROOMS", admission.max_rooms, 65535) ||
      !limit("max-workers", "MAX_WORKERS", admission.max_workers, 4096) || admission.max_workers < 5 ||
      !limit("opens-per-minute", "OPENS_PER_MINUTE", admission.opens_per_minute, 1000000) ||
      !limit("claim-misses-per-minute", "CLAIM_MISSES_PER_MINUTE", admission.misses_per_minute, 1000000) ||
      !limit("guest-opens-per-minute", "GUEST_OPENS_PER_MINUTE", admission.guest_opens_per_minute, 1000000) ||
      !limit("max-guest-rooms-per-source", "MAX_GUEST_ROOMS_PER_SOURCE", admission.max_guest_rooms_per_source, 65535)) {
    LOG(ERROR) << "Invalid signaling capacity or rate limit.";
    return 1;
  }
  TurnConfig turn;
  turn.relay_only = cmd->HasSwitch("relay-only");
  if (!limit("turn-max-rate-kbps", "TURN_MAX_RATE_KBPS", turn.max_rate_kbps, 100000)) {
    LOG(ERROR) << "Expected --turn-max-rate-kbps in [1, 100000].";
    return 1;
  }
  if (cmd->HasSwitch("turn-endpoint")) {
    if (cmd->HasSwitch("turn-urls")) {
      LOG(ERROR) << "Choose either --turn-urls or --turn-endpoint.";
      return 1;
    }
    const auto endpoint = cmd->GetSwitchValueASCII("turn-endpoint");
    auto colon = endpoint.find(':');
    auto ip = net::IPAddress::FromIPLiteral(endpoint.substr(0, colon));
    unsigned turn_port = 0;
    if (!ip || !ip->IsIPv4() || ip->IsZero() || colon == std::string::npos ||
        !base::StringToUint(endpoint.substr(colon + 1), &turn_port) ||
        turn_port == 0 || turn_port > 65535) {
      LOG(ERROR) << "Expected --turn-endpoint=IPv4:port.";
      return 1;
    }
    turn.stun_urls.push_back("stun:" + endpoint);
    turn.relay_urls.push_back("turn:" + endpoint + "?transport=udp");
  } else if (cmd->HasSwitch("turn-urls") &&
             !ParseTurnUrls(cmd->GetSwitchValueASCII("turn-urls"), turn)) {
    LOG(ERROR) << "Invalid --turn-urls list; expected at least one TURN URI.";
    return 1;
  }
  if (!turn.relay_urls.empty()) {
    turn.secret = config.Get("TURN_SECRET", "RD_TURN_SECRET").value_or("");
    if (turn.secret.size() < 32) {
      LOG(ERROR) << "TURN_SECRET needs at least 32 characters.";
      return 1;
    }
  } else if (turn.relay_only) {
    LOG(ERROR) << "--relay-only requires --turn-urls or --turn-endpoint.";
    return 1;
  }
  VLOG(1) << "SIGNALING_LIMITS max_rooms=" << admission.max_rooms
          << " max_workers=" << admission.max_workers
          << " opens_per_minute=" << admission.opens_per_minute
          << " claim_misses_per_minute=" << admission.misses_per_minute
          << " allow_guest_hosts=" << admission.allow_guests
          << " guest_opens_per_minute=" << admission.guest_opens_per_minute
          << " max_guest_rooms_per_source=" << admission.max_guest_rooms_per_source;
  auto server = SignalingServer::Start(id ? id->tls.get() : nullptr, net::IPEndPoint(*bind_ip, port),
                                       std::move(turn), std::move(admission));
  if (!server) {
    LOG(ERROR) << "Cannot listen on the configured TCP port.";
    return 1;
  }
  Invitation profile{addresses, published_port ? published_port : server->port(), id ? id->pin : std::string(), {}, {},
                     http ? ServerTrust::kPublicPki : ServerTrust::kPinned};
  if (!base::ImportantFileWriter::WriteFileAtomically(profile_path,
                                                       profile.ServiceProfile() + "\n")) {
    LOG(ERROR) << "Cannot write the signaling service profile.";
    return 1;
  }
  LOG(INFO) << "SIGNALING_STARTED version=" WRD_PRODUCT_VERSION
            << " port=" << server->port();
  std::printf("READY TCP %d. Copy signaling.conf to the Host and Viewer directories. "
              WRD_PROGRAM_NAME " " WRD_PRODUCT_VERSION "\n", server->port());
  std::fflush(stdout);
  WaitForStop();
  server.reset();
  LOG(INFO) << "SIGNALING_STOPPED";
  return 0;
}
}  // namespace

int RunSignalingService() {
  ServiceConfig config;
  if (!config.Load(*base::CommandLine::ForCurrentProcess()) || !InitializeServiceLogging(config))
    return 1;
  base::SingleThreadTaskExecutor io(base::MessagePumpType::IO);
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("Signaling");
  int result = Run(config);
  base::ThreadPoolInstance::Get()->Shutdown();
  return result;
}
}  // namespace remote_desktop
