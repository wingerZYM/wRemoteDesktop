#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/time/time.h"

namespace remote_desktop::diagnostics {

// This is an allowlisted event store, not a collector of Chromium debug logs.
// Never pass invitations, SDP, file names, clipboard or chat text into it.
struct Event {
  double unix_ms;
  std::string name;
};
struct Snapshot {
  Snapshot();
  ~Snapshot();
  Snapshot(const Snapshot&);
  Snapshot& operator=(const Snapshot&);
  Snapshot(Snapshot&&) noexcept;
  Snapshot& operator=(Snapshot&&) noexcept;
  bool host = false;
  bool has_session = false;
  bool ended = false;
  double started_ms = 0;
  double captured_ms = 0;
  std::map<std::string, std::string> fields;
  std::vector<Event> events;
};
struct Bundle {
  Bundle();
  ~Bundle();
  Bundle(const Bundle&);
  Bundle& operator=(const Bundle&);
  Bundle(Bundle&&) noexcept;
  Bundle& operator=(Bundle&&) noexcept;
  std::map<std::string, std::string> files;
  std::string Preview() const;
};

void SetRole(bool host);
void Begin(bool host);
void End(bool success);
void Observe(std::string_view status);
// IPC snapshots contain only metrics. Lifecycle events still use the existing
// launcher pipe, scoped to its attempt, and cannot be overwritten by a peer.
bool Import(std::string_view line);
std::string WireSnapshot();
std::string PeerSnapshot();
bool ImportPeer(std::string_view message);
Snapshot Read();
void ReceivedFrame(int width, int height);
void PaintedFrame(std::string_view renderer, uint64_t serial);
void EncodedFrame(size_t bytes, int width, int height);
void VideoTiming(int bytes, double rtt_ms, double capture_ms, double encode_ms);

// All files are constructed from one frozen snapshot. No raw log or arbitrary
// file inclusion exists. SaveZip replaces its destination only after success.
Bundle MakeBundle(const Snapshot&, bool include_session, bool include_events);
bool SaveZip(const Bundle&, const base::FilePath& destination);
std::string VersionInfo(bool host);

}  // namespace remote_desktop::diagnostics
