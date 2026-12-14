#include "remote_desktop/services/signaling/signaling.h"

#include "remote_desktop/services/signaling/listener_socket.h"

#include "remote_desktop/shared/runtime.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include "base/logging.h"
#include "base/base64.h"
#include "crypto/hmac.h"
#include "net/base/ip_address.h"
#include <mutex>
#include <thread>
#include "base/memory/raw_ptr.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/time/time.h"
#include "remoting/base/protobuf_http_client_messages.pb.h"
#include "remoting/proto/ftl/v1/ftl_messages.pb.h"
#include "remoting/proto/remoting/v1/network_traversal_messages.pb.h"
#include "remoting/proto/remoting/v1/remote_support_host_messages.pb.h"

namespace remote_desktop {

TurnConfig::TurnConfig() = default;
TurnConfig::TurnConfig(TurnConfig&&) = default;
TurnConfig& TurnConfig::operator=(TurnConfig&&) = default;
TurnConfig::~TurnConfig() = default;

namespace {
namespace ftl = remoting::ftl;
namespace api = remoting::apis::v1;
constexpr size_t kMaxBody = 512 * 1024;
constexpr size_t kMaxHeader = 16 * 1024;
constexpr size_t kShortRequestWorkers = 2;
struct Peer {
  std::string name, token, registration, ticket;
  bool receiving = false;
  std::deque<std::string> inbox;
  bool received_ice_policy = false;
};
struct Request {
  std::string path, authorization, data;
  std::optional<std::string> proxy_source;
};
struct Room {
  Peer host{kHost, Token(32), {}, {}, false, {}};
  Peer viewer{kViewer, Token(16), {}, {}, false, {}};
  std::string turn_id = Token(12);  // Log correlation only, never a bearer token.
  std::string guest_source;  // Canonical socket/proxy IP; empty for a granted Host.
  api::HostInfo info;
  base::TimeTicks expires;
  base::TimeTicks lease_until;  // Null for legacy direct-TLS registrations.
  bool looked_up = false, exchange = false;
  std::string code_hash;
  bool published = false, claimed = false;
  std::atomic_bool revoked{false};
};
// Only known protocol endpoints may appear in logs. Unknown URLs can contain tokens.
std::string_view LogEndpoint(std::string_view path) {
  constexpr std::string_view routes[] = {
      "/assist/open-lease",
      "/assist/open",
      "/assist/probe",
      "/assist/claim",
      "/assist/renew",
      "/assist/end",
      "/assist/publish",
      "/assist/ice-policy",
      "/v1/registration:signingaia",
      "/v1/remotesupport:getManagedChromeOsHost",
      "/v1/remotesupport:registersupporthost",
      "/v1/networktraversal:geticeconfig",
      "/v1/messages:receive",
      "/v1/messages:batchAckMessages",
      "/v1/message:send",
  };
  return std::ranges::find(routes, path) != std::end(routes) ? path : "unknown";
}
struct Reply {
  int code;
  std::string body;
  raw_ptr<Peer> stream = nullptr;
  std::shared_ptr<Room> room{};
  bool lease = false;
};
Reply Error(int code) {
  return {code, {}};
}
Reply Ok(const google::protobuf::MessageLite& msg) {
  return {200, msg.SerializeAsString()};
}
struct Transport {
  net::SocketDescriptor socket;
  bssl::UniquePtr<SSL> tls;
  int Read(char* data, int size) {
    return tls ? SSL_read(tls.get(), data, size) : listener::Read(socket, data, size);
  }
  int Write(const char* data, int size) {
    return tls ? SSL_write(tls.get(), data, size) : listener::Write(socket, data, size);
  }
};
bool Write(Transport& transport, std::string_view data) {
  while (!data.empty()) {
    int n = transport.Write(data.data(), static_cast<int>(data.size()));
    if (n <= 0)
      return false;
    data.remove_prefix(n);
  }
  return true;
}
int ReadRequest(Transport& transport, Request& req) {
  auto deadline = base::TimeTicks::Now() + base::Seconds(15);
  std::string bytes;
  char block[4096];
  size_t split;
  while ((split = bytes.find("\r\n\r\n")) == std::string::npos) {
    if (bytes.size() >= kMaxHeader || base::TimeTicks::Now() >= deadline)
      return 400;
    int n = transport.Read(block, sizeof(block));
    if (n <= 0)
      return 0;
    bytes.append(block, n);
  }
  if (split > kMaxHeader)
    return 400;
  auto lines = base::SplitStringPieceUsingSubstr(
      std::string_view(bytes).substr(0, split), "\r\n", base::KEEP_WHITESPACE,
      base::SPLIT_WANT_ALL);
  auto first = base::SplitStringPiece(lines.front(), " ", base::KEEP_WHITESPACE,
                                      base::SPLIT_WANT_ALL);
  if (first.size() != 3 || first[0] != "POST" || first[2] != "HTTP/1.1")
    return 400;
  req.path = first[1];
  std::optional<size_t> length;
  bool saw_authorization = false;
  for (auto line : base::span(lines).subspan<1>()) {
    auto col = line.find(':');
    if (col == std::string_view::npos)
      return 400;
    auto name = base::ToLowerASCII(line.substr(0, col));
    auto value =
        base::TrimWhitespaceASCII(line.substr(col + 1), base::TRIM_ALL);
    if (name == "content-length") {
      size_t n;
      if (length || !base::StringToSizeT(value, &n) || n > kMaxBody)
        return 413;
      length = n;
    } else if (name == "authorization") {
      if (saw_authorization)
        return 400;
      saw_authorization = true;
      req.authorization = value;
    } else if (name == "x-real-ip") {
      if (req.proxy_source.has_value())
        return 400;
      req.proxy_source.emplace(value);
    } else if (name == "transfer-encoding")
      return 400;
  }
  // HTTP/1.1 requests without a length or transfer coding have an empty body.
  const size_t body_size = length.value_or(0);
  req.data = bytes.substr(split + 4);
  if (req.data.size() > body_size)
    return 400;
  while (req.data.size() < body_size) {
    if (base::TimeTicks::Now() >= deadline)
      return 408;
    int n = transport.Read(
        block,
        static_cast<int>(std::min(sizeof(block), body_size - req.data.size())));
    if (n <= 0)
      return 0;
    req.data.append(block, n);
  }
  return 200;
}
std::string Pong() {
  ftl::ReceiveMessagesResponse response;
  response.mutable_pong();
  return response.SerializeAsString();
}
}  // namespace

struct SignalingServer::State {
  bssl::UniquePtr<SSL_CTX> ctx;
  net::SocketDescriptor listener = net::kInvalidSocket;
  int port = 0;
  TurnConfig turn;
  std::vector<std::shared_ptr<Room>> rooms;
  AdmissionPolicy admission;
  SourceQuota opens, claim_misses, guest_opens;
  size_t checking_grants = 0;
  struct Totals {
    uint64_t opened = 0;
    uint64_t claimed = 0;
    uint64_t denied_403 = 0;
    uint64_t limited_429 = 0;
    uint64_t capacity_503 = 0;
  };
  Totals totals;                 // Protected by mutex.
  uint64_t dropped_workers = 0;  // Owned by the accept thread.
  std::atomic_bool stopping{false};
  // Bound warning volume independently for each type of public ingress error.
  std::atomic<int64_t> next_denial{0}, next_limit{0}, next_capacity{0};
  static void WarnOncePerMinute(std::atomic<int64_t>& next, const char* event) {
    const int64_t now = base::TimeTicks::Now().since_origin().InMicroseconds();
    int64_t allowed = next.load(std::memory_order_relaxed);
    if (now >= allowed &&
        next.compare_exchange_strong(allowed, now + base::Minutes(1).InMicroseconds(),
                                     std::memory_order_relaxed)) {
      LOG(WARNING) << event;
    }
  }
  std::mutex mutex;
  std::condition_variable wake;
  struct Worker {
    net::SocketDescriptor socket;
    std::thread thread;
    std::atomic_bool done{false};
  };
  std::vector<std::unique_ptr<Worker>> workers;  // Owned by the accept thread.
  std::thread accept_thread;
  ~State() {
    stopping = true;
    wake.notify_all();
    if (accept_thread.joinable())
      accept_thread.join();
    if (listener != net::kInvalidSocket)
      listener::Close(listener);
  }

  // Called under mutex. Each active stream and lease also owns its room.
  void Revoke(const std::shared_ptr<Room>& room, const char* reason) {
    if (room->revoked.exchange(true))
      return;
    LOG(INFO) << "ROOM_CLOSED session=" << room->turn_id << " reason=" << reason;
    // Keep counting long-lived sockets until their workers drop the room.
    wake.notify_all();
  }

  void ExpireRooms(base::TimeTicks now) {
    std::erase_if(rooms, [&](const auto& room) {
      if (!room->revoked && !room->lease_until.is_null() &&
          (now >= room->lease_until || (!room->exchange && now >= room->expires))) {
        Revoke(room, "expired");
      }
      return room->revoked && room.use_count() == 1;
    });
  }

  // Called under mutex. Stream and legacy lease workers retain their room
  // during shutdown, so revoked rooms count until their sockets drain too.
  size_t ReservedRoomWorkers() const {
    size_t slots = 0;
    for (const auto& room : rooms)
      slots += room->lease_until.is_null() ? 3 : 2;
    return slots;
  }

  Reply Open(const Request& req, const std::string& source, bool explicit_lease) {
    if (!req.data.empty())
      return Error(400);
    const bool guest = admission.allow_guests && req.authorization.empty();
    {
      std::lock_guard guard(mutex);
      auto now = base::TimeTicks::Now();
      if (opens.Exhausted(source, admission.opens_per_minute, now))
        return Error(429);
      opens.Charge(source, now);
      if (guest) {
        if (guest_opens.Exhausted(source, admission.guest_opens_per_minute, now))
          return Error(429);
        guest_opens.Charge(source, now);
      }
      ExpireRooms(now);
      if (ReservedRoomWorkers() + checking_grants + 1 + kShortRequestWorkers > admission.max_workers)
        return Error(503);
      ++checking_grants;
    }
    // Grant files can change while the service runs. Disk I/O must not hold
    // the lock needed by existing rooms to renew, signal or disconnect.
    const bool authorized = admission.Authorizes(req.authorization);
    std::lock_guard guard(mutex);
    --checking_grants;
    if (!authorized)
      return Error(403);
    auto now = base::TimeTicks::Now();
    ExpireRooms(now);
    // Check and reserve under the same lock so concurrent requests cannot
    // exceed this quota. The global budget also counts draining streams.
    if (guest && std::ranges::count_if(rooms, [&](const auto& room) {
          return !room->revoked && room->guest_source == source;
        }) >= admission.max_guest_rooms_per_source) {
      return Error(429);
    }
    // Budget two receive streams per room and the socket held by a legacy
    // registration. Leave at least two workers available for short requests.
    const size_t slots = explicit_lease ? 2 : 3;
    if (rooms.size() >= admission.max_rooms ||
        ReservedRoomWorkers() + checking_grants + slots + kShortRequestWorkers > admission.max_workers)
      return Error(503);
    auto room = std::make_shared<Room>();
    if (guest)
      room->guest_source = source;
    room->expires = now + base::Seconds(kSupportCodeLifetimeSeconds);
    if (explicit_lease)
      room->lease_until = now + base::Seconds(kHostLeaseSeconds);
    rooms.push_back(room);
    ++totals.opened;
    LOG(INFO) << "ROOM_OPENED session=" << room->turn_id;
    return {200, room->host.token, nullptr, room, !explicit_lease};
  }

  Reply Dispatch(const Request& req, std::string source) {
    if (!admission.trusted_proxy.empty()) {
      if (source != admission.trusted_proxy || !req.proxy_source)
        return Error(400);
      auto ip = net::IPAddress::FromIPLiteral(*req.proxy_source);
      if (!ip)
        return Error(400);
      if (ip->IsIPv4MappedIPv6())
        *ip = net::ConvertIPv4MappedIPv6ToIPv4(*ip);
      source = ip->ToString();
    }
    if (req.path == "/assist/open-lease" || (ctx && req.path == "/assist/open"))
      return Open(req, source, req.path == "/assist/open-lease");
    std::lock_guard guard(mutex);
    auto now = base::TimeTicks::Now();
    ExpireRooms(now);
    if (req.path == "/assist/probe" && req.data.empty() && req.authorization.empty())
      return {200, "RD"};
    if (req.path == "/assist/claim") {
      if (claim_misses.Exhausted(source, admission.misses_per_minute, now))
        return Error(429);
      if (IsSupportCode(req.data)) {
        auto hash = Fingerprint(req.data);
        for (const auto& room : rooms) {
          if (!room->revoked && !room->claimed && now < room->expires &&
              EqualSecret(hash, room->code_hash)) {
            room->claimed = true;
            ++totals.claimed;
            LOG(INFO) << "ROOM_CLAIMED session=" << room->turn_id;
            room->code_hash.clear();
            return {200, room->viewer.token};
          }
        }
      }
      claim_misses.Charge(source, now);
      return Error(404);
    }
    for (const auto& room : rooms) {
      if (room->revoked)
        continue;
      bool host = EqualSecret(req.authorization, "Bearer " + room->host.token);
      if (host || (room->claimed && EqualSecret(req.authorization, "Bearer " + room->viewer.token))) {
        if (req.path == "/assist/renew") {
          if (!host || room->lease_until.is_null() || !req.data.empty())
            return Error(403);
          room->lease_until = now + base::Seconds(kHostLeaseSeconds);
          return {200, {}};
        }
        if (host && req.path == "/assist/end") {
          auto keep = room;
          Revoke(keep, "ended");
          return {200, {}};
        }
        if (host && req.path == "/assist/publish") {
          if (room->published || now >= room->expires ||
              !IsSupportCode(req.data) || room->info.host_id().size() != 7 ||
              !req.data.starts_with(room->info.host_id()))
            return Error(409);
          room->code_hash = Fingerprint(req.data);
          room->published = true;
          return {200, {}};
        }
        auto reply = NativeRequest(req, *room, host);
        if (reply.stream)
          reply.room = room;
        return reply;
      }
    }
    return Error(401);
  }

  Reply NativeRequest(const Request& req, Room& room, bool from_host) {
    auto& host = room.host;
    auto& viewer = room.viewer;
    auto& info = room.info;
    auto& expires = room.expires;
    auto& looked_up = room.looked_up;
    auto& exchange = room.exchange;
    Peer* sender = from_host ? &host : &viewer;
    Peer& peer = *sender;
    Peer& dest = sender == &host ? viewer : host;
    if (req.path == "/assist/ice-policy" && req.data.empty()) {
      peer.received_ice_policy = true;
      return {200, turn.relay_only ? "relay" : "all"};
    }
    if (req.path == "/v1/registration:signingaia") {
      ftl::SignInGaiaRequest in;
      if (!in.ParseFromString(req.data))
        return Error(400);
      if (peer.registration.empty()) {
        peer.registration = Token(16);
        peer.ticket = base::RandBytesAsString(32);
      }
      ftl::SignInGaiaResponse out;
      out.set_registration_id(peer.registration);
      out.mutable_auth_token()->set_payload(peer.ticket);
      out.mutable_auth_token()->set_expires_in(3600000000LL);
      return Ok(out);
    }
    if (req.path == "/v1/remotesupport:getManagedChromeOsHost" &&
        sender == &viewer) {
      api::GetManagedChromeOsHostRequest in;
      if (!in.ParseFromString(req.data))
        return Error(400);
      if (info.host_id().empty() || in.support_id() != info.host_id() ||
          base::TimeTicks::Now() >= expires)
        return Error(404);
      looked_up = true;
      api::GetManagedChromeOsHostResponse out;
      *out.mutable_chrome_os_host() = info;
      return Ok(out);
    }
    if (peer.registration.empty())
      return Error(403);
    if (req.path == "/v1/remotesupport:registersupporthost" &&
        sender == &host) {
      api::RegisterSupportHostRequest in;
      std::string address = peer.name + "/chromoting_ftl_" + peer.registration;
      if (!in.ParseFromString(req.data) || in.tachyon_id() != address ||
          in.public_key().empty() ||
          (!in.authorized_helper().empty() &&
           in.authorized_helper() != kViewer))
        return Error(400);
      if (!info.host_id().empty())
        return Error(409);
      std::string id;
      do {
        id = base::NumberToString(1000000 + base::RandGenerator(9000000));
      } while (std::ranges::any_of(rooms, [&](const auto& r) { return r->info.host_id() == id; }));
      info.set_host_id(id);
      info.set_public_key(in.public_key());
      info.set_ftl_id(address);
      info.set_host_version(in.host_version());
      info.set_status(api::HostInfo::ONLINE);
      expires = base::TimeTicks::Now() + base::Seconds(kSupportCodeLifetimeSeconds);
      looked_up = exchange = false;
      api::RegisterSupportHostResponse out;
      out.set_support_id(info.host_id());
      out.set_support_id_lifetime_seconds(kSupportCodeLifetimeSeconds);
      return Ok(out);
    }
    if (req.path == "/v1/networktraversal:geticeconfig") {
      api::GetIceConfigRequest in;
      if (!in.ParseFromString(req.data))
        return Error(400);
      if (!turn.relay_urls.empty() && !room.claimed)
        return Error(403);
      api::GetIceConfigResponse out;
      out.mutable_lifetime_duration()->set_seconds(base::Minutes(5).InSeconds());
      if (!turn.relay_urls.empty()) {
        if (!turn.stun_urls.empty()) {
          auto* stun = out.add_servers();
          for (const auto& url : turn.stun_urls)
            stun->add_urls(url);
        }
        auto* relay = out.add_servers();
        relay->set_max_rate_kbps(turn.max_rate_kbps);
        for (const auto& url : turn.relay_urls)
          relay->add_urls(url);
        // coturn TURN REST credentials use expiry:identity and Base64(HMAC-SHA1).
        const auto expiry = (base::Time::Now() + base::Hours(1) - base::Time::UnixEpoch()).InSeconds();
        const char* role = from_host ? "host" : "viewer";
        const auto user = base::NumberToString(expiry) + ":" +
                          room.turn_id + "-" + role;
        relay->set_username(user);
        relay->set_credential(base::Base64Encode(crypto::hmac::SignSha1(
            base::as_byte_span(turn.secret), base::as_byte_span(user))));
        LOG(INFO) << "TURN_ISSUED session=" << room.turn_id << " role=" << role;
      }
      return Ok(out);
    }
    if (req.path == "/v1/messages:receive") {
      ftl::ReceiveMessagesRequest in;
      if (!in.ParseFromString(req.data))
        return Error(400);
      if (!EqualSecret(in.header().auth_token_payload(), peer.ticket))
        return Error(403);
      if (peer.receiving)
        return Error(409);
      peer.receiving = true;
      return {200, {}, sender};
    }
    if (req.path == "/v1/messages:batchAckMessages") {
      ftl::BatchAckMessagesRequest in;
      if (!in.ParseFromString(req.data))
        return Error(400);
      if (!EqualSecret(in.header().auth_token_payload(), peer.ticket))
        return Error(403);
      ftl::BatchAckMessagesResponse out;
      out.mutable_header();
      return Ok(out);
    }
    if (req.path == "/v1/message:send") {
      if (turn.relay_only && (!host.received_ice_policy || !viewer.received_ice_policy))
        return Error(409);
      ftl::InboxSendRequest in;
      if (!in.ParseFromString(req.data))
        return Error(400);
      if (!EqualSecret(in.header().auth_token_payload(), peer.ticket))
        return Error(403);
      if (dest.registration.empty() || in.dest_id().id() != dest.name ||
          in.dest_registration_ids_size() != 1 ||
          in.dest_registration_ids(0) != dest.registration)
        return Error(404);
      if (info.host_id().empty() ||
          in.message().message_type() !=
              ftl::InboxMessage::CHROMOTING_MESSAGE ||
          in.message().message_id().empty())
        return Error(400);
      if (!exchange && (sender != &viewer || !looked_up ||
                        base::TimeTicks::Now() >= expires))
        return Error(403);
      if (dest.inbox.size() >= 64)
        return Error(429);
      ftl::ReceiveMessagesResponse envelope;
      auto* msg = envelope.mutable_inbox_message();
      *msg = in.message();
      msg->mutable_sender_id()->set_type(ftl::IdType::EMAIL);
      msg->mutable_sender_id()->set_id(peer.name);
      msg->mutable_sender_id()->set_app("CRD");
      msg->set_sender_registration_id(peer.registration);
      *msg->mutable_receiver_id() = in.dest_id();
      dest.inbox.push_back(envelope.SerializeAsString());
      exchange = true;
      wake.notify_all();
      ftl::InboxSendResponse out;
      out.mutable_header();
      return Ok(out);
    }
    return Error(404);
  }

  void Serve(net::SocketDescriptor socket, const std::string& source) {
    Transport transport{socket, {}};
    if (!listener::SetTimeouts(socket))
      return;
    if (ctx) {
      transport.tls.reset(SSL_new(ctx.get()));
      if (!transport.tls || !listener::AttachClient(transport.tls.get(), socket) ||
          SSL_accept(transport.tls.get()) != 1)
        return;
    }
    const auto start = base::TimeTicks::Now();
    Request request;
    int read = ReadRequest(transport, request);
    if (!read)
      return;
    Reply reply = read == 200 ? Dispatch(request, source) : Error(read);
    VLOG(1) << "SIGNALING_REQUEST endpoint=" << LogEndpoint(request.path)
            << " status=" << reply.code << " request_bytes=" << request.data.size()
            << " response_bytes=" << reply.body.size() << " stream=" << bool(reply.stream)
            << " read_dispatch_ms=" << (base::TimeTicks::Now() - start).InMilliseconds();
    if (reply.code == 403 && (request.path == "/assist/open" ||
                              request.path == "/assist/open-lease")) {
      WarnOncePerMinute(next_denial, "HOST_ADMISSION_DENIED");
      std::lock_guard guard(mutex);
      ++totals.denied_403;
    } else if (reply.code == 429) {
      WarnOncePerMinute(next_limit, "REQUEST_RATE_LIMITED");
      std::lock_guard guard(mutex);
      ++totals.limited_429;
    } else if (reply.code == 503) {
      WarnOncePerMinute(next_capacity, "CAPACITY_REACHED");
      std::lock_guard guard(mutex);
      ++totals.capacity_503;
    }
    if (!reply.stream) {
      std::string header = base::StringPrintf(
          "HTTP/1.1 %d %s\r\nConnection: %s\r\nContent-Type: "
          "application/x-protobuf\r\nContent-Length: %zu\r\n\r\n",
          reply.code, reply.code == 200 ? "OK" : "Error", reply.lease ? "keep-alive" : "close", reply.body.size());
      bool sent = Write(transport, header) && Write(transport, reply.body);
      if (reply.lease) {
        sent = sent && listener::EnableLeaseKeepAlive(socket);
        while (sent && !stopping && !reply.room->revoked &&
               listener::WaitForRead(socket, 200) == 0) {
          std::lock_guard guard(mutex);
          if (!reply.room->exchange && base::TimeTicks::Now() >= reply.room->expires)
            break;
        }
        std::lock_guard guard(mutex);
        Revoke(reply.room, "lease_closed");
      }
      if (transport.tls)
        SSL_shutdown(transport.tls.get());
      return;
    }
    Peer& peer = *reply.stream;
    reply.stream = nullptr;  // reply.room owns both peers until this worker exits.
    bool open =
        Write(transport,
              "HTTP/1.1 200 OK\r\nContent-Type: "
              "application/x-protobuf\r\nTransfer-Encoding: chunked\r\n\r\n");
    std::string message = Pong();
    while (open && !stopping && !reply.room->revoked) {
      remoting::protobufhttpclient::StreamBody frame;
      frame.add_messages(std::move(message));
      auto bytes = frame.SerializeAsString();
      open = Write(transport, base::StringPrintf("%zx\r\n", bytes.size()) +
                                  bytes + "\r\n");
      if (!open)
        break;
      std::unique_lock lock(mutex);
      wake.wait_for(lock, std::chrono::seconds(4),
                    [&] { return stopping || reply.room->revoked || !peer.inbox.empty(); });
      if (peer.inbox.empty())
        message = Pong();
      else {
        message = std::move(peer.inbox.front());
        peer.inbox.pop_front();
      }
    }
    if (open)
      Write(transport, "0\r\n\r\n");
    std::lock_guard guard(mutex);
    peer.receiving = false;
  }

  void LogStats() {
    size_t count, active;
    Totals snapshot;
    {
      std::lock_guard guard(mutex);
      count = rooms.size();
      active = std::ranges::count_if(
          rooms, [](const auto& room) { return !room->revoked.load(); });
      snapshot = totals;
    }
    LOG(INFO) << "SIGNALING_STATS rooms=" << count << " active_rooms=" << active
              << " max_rooms=" << admission.max_rooms
              << " workers=" << workers.size()
              << " max_workers=" << admission.max_workers
              << " opened=" << snapshot.opened
              << " claimed=" << snapshot.claimed
              << " denied_403=" << snapshot.denied_403
              << " limited_429=" << snapshot.limited_429
              << " capacity_503=" << snapshot.capacity_503
              << " dropped_workers=" << dropped_workers;
  }

  void Accept() {
    auto next_stats = base::TimeTicks::Now() + base::Minutes(1);
    while (!stopping) {
      {
        std::lock_guard guard(mutex);
        ExpireRooms(base::TimeTicks::Now());
      }
      std::erase_if(workers, [](auto& w) {
        if (!w->done.load())
          return false;
        w->thread.join();
        listener::Close(w->socket);
        return true;
      });
      const auto now = base::TimeTicks::Now();
      if (now >= next_stats) {
        LogStats();
        next_stats = now + base::Minutes(1);
      }
      if (listener::WaitForRead(listener, 150) <= 0)
        continue;
      std::string source;
      net::SocketDescriptor sock = listener::Accept(listener, source);
      if (sock == net::kInvalidSocket)
        continue;
      if (workers.size() >= admission.max_workers) {
        ++dropped_workers;
        WarnOncePerMinute(next_capacity, "CAPACITY_REACHED");
        listener::Close(sock);
        continue;
      }
      auto worker = std::make_unique<Worker>();
      worker->socket = sock;
      worker->thread = std::thread([this, w = worker.get(), source = std::move(source)] {
        Serve(w->socket, source);
        listener::Shutdown(w->socket);
        w->done = true;
      });
      workers.push_back(std::move(worker));
    }
    for (auto& w : workers)
      listener::Shutdown(w->socket);
    for (auto& w : workers) {
      w->thread.join();
      listener::Close(w->socket);
    }
    workers.clear();
    LogStats();
  }
};

SignalingServer::SignalingServer(std::unique_ptr<State> state)
    : state_(std::move(state)) {}
SignalingServer::~SignalingServer() = default;
std::unique_ptr<SignalingServer> SignalingServer::Start(SSL_CTX* tls, const net::IPEndPoint& endpoint, TurnConfig turn, AdmissionPolicy admission) {
  auto s = std::make_unique<State>();
  s->turn = std::move(turn);
  s->admission = std::move(admission);
  if (tls)
    s->ctx = bssl::UpRef(tls);
  s->listener = listener::Listen(endpoint, s->port);
  if (s->listener == net::kInvalidSocket)
    return nullptr;
  s->accept_thread = std::thread(&State::Accept, s.get());
  return std::unique_ptr<SignalingServer>(new SignalingServer(std::move(s)));
}
int SignalingServer::port() const {
  return state_->port;
}
}  // namespace remote_desktop
