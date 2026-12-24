#pragma once

#include <array>
#include <future>
#include <string>

#include "remote_desktop/shared/diagnostics.h"

namespace remote_desktop::support {
enum class Page { kAbout, kLicenses, kConnection, kDiagnostics };
enum class Command {
  kConnection = 800,
  kDiagnostics,
  kHelp,
  kFeedback,
  kAbout,
  kExit,
  kPreferences
};
std::string PageTitle(Page page);
std::string AboutVersion();
std::string AboutPlatform();
struct ConnectionFact {
  std::string label, value, detail;
};
struct ConnectionView {
  ConnectionView();
  ~ConnectionView();
  ConnectionView(const ConnectionView&);
  ConnectionView& operator=(const ConnectionView&);
  ConnectionView(ConnectionView&&) noexcept;
  ConnectionView& operator=(ConnectionView&&) noexcept;
  std::string state, duration, note;
  std::array<ConnectionFact, 4> network;
  std::array<ConnectionFact, 5> video;
};
ConnectionView PresentConnection(const diagnostics::Snapshot& snapshot);
std::string LicenseHeading(int selected);
std::string ConnectionText(const diagnostics::Snapshot& snapshot);
std::string NoticeText(int selected);
diagnostics::Bundle LicenseBundle();
const char* ProjectUrl();
const char* HelpUrl();
const char* FeedbackUrl();
const char* ReleasesUrl();

// The UI prepares and previews a frozen bundle before starting disk work.
class ExportJob {
 public:
  ExportJob(diagnostics::Bundle bundle, base::FilePath destination);
  ~ExportJob();
  bool ready() const;
  bool result();

 private:
  std::future<bool> result_;
};
}  // namespace remote_desktop::support
