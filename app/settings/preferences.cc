#include "remote_desktop/app/settings/preferences.h"

#include <algorithm>
#include <atomic>
#include <string>
#include <utility>

#include "base/command_line.h"
#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/strings/string_util.h"
#include "base/values.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_WIN)
#include "base/base_paths_win.h"
#else
#include <sys/file.h>
#if BUILDFLAG(IS_MAC)
#include "base/base_paths_mac.h"
#else
#include <glib.h>
#endif
#endif

namespace remote_desktop::prefs {
namespace {
constexpr int kSchema = 1;
constexpr std::array<int, kUnlimitedReminder> kMinutes{15, 30, 60};
// Old clients ignore this key and default to 30 minutes if no interval is set.
constexpr char kUnlimitedKey[] = "host.unlimitedSharing";
// A new string in codecPreference would invalidate the whole file on downgrade.
// Write only this key when VP9 is preferred. Older readers default to Auto.
constexpr char kVp9Key[] = "viewer.preferVp9";
constexpr std::array<int, 5> kRates{0, 2000000, 5000000, 10000000, 20000000};
constexpr std::array<const char*, 3> kRenderers{"auto", "d2d", "gdi"};
constexpr std::array<const char*, 4> kViewports{"default", "auto", "fit",
                                                "native"};
constexpr std::array<const char*, kCount> kKeys{"language",
                                                "host.reminderMinutes",
                                                "chat.openOnMessage",
                                                "viewer.playAudio",
                                                "viewer.codecPreference",
                                                "viewer.receiveLimitBps",
                                                "host.adaptiveVideo",
                                                "viewer.winRenderer",
                                                "host.macViewport",
                                                "privacy.textClipboard",
                                                "privacy.fileTransfer"};
std::atomic<int> approved_minutes{30};
// Capture explicit switches before any preferences are added in a child.
std::array<bool, kCount> explicit_switches;
bool session_initialized = false;

base::Value Encode(Field key, int choice) {
  switch (key) {
    case kLanguage:
      return base::Value(std::array{"system", "zh-CN", "en-US"}.at(choice));
    case kReminder:
      return base::Value(kMinutes.at(choice));
    case kCodec:
      return base::Value(std::array{"auto", "h264", "av1"}.at(choice));
    case kReceiveLimit:
      return choice ? base::Value(kRates.at(choice)) : base::Value();
    case kRenderer:
      return base::Value(kRenderers.at(choice));
    case kViewport:
      return base::Value(kViewports.at(choice));
    case kClipboard:
      return base::Value(
          std::array{"both", "send", "receive", "off"}.at(choice));
    default:
      return base::Value(choice != 0);
  }
}
constexpr std::array<int, kCount> kOptions{
    3, kUnlimitedReminder + 1, 2, 2, kPreferVP9 + 1, 5, 2, 3, 4, 4, 2};

Snapshot Unavailable(Result reason) {
  Snapshot s;
  s.result = reason;
  s.values[kClipboard] = 3;
  s.values[kFiles] = 0;
  return s;
}

base::File Lock(const base::FilePath& dir, bool sharing) {
  if (dir.empty() || !base::CreateDirectory(dir)) {
    return {};
  }
  base::File lock(dir.AppendASCII("settings.lock"),
                  base::File::FLAG_OPEN_ALWAYS | base::File::FLAG_READ |
                      base::File::FLAG_WRITE);
  if (!lock.IsValid()) {
    return {};
  }
#if BUILDFLAG(IS_WIN)
  if (lock.Lock(sharing ? base::File::LockMode::kShared
                        : base::File::LockMode::kExclusive) !=
      base::File::FILE_OK) {
    return {};
  }
#else
  // fcntl locks would be released by other handles in this process.
  if (flock(lock.GetPlatformFile(), (sharing ? LOCK_SH : LOCK_EX) | LOCK_NB) !=
      0) {
    return {};
  }
#endif
  return lock;
}
}  // namespace

base::FilePath Directory() {
  base::FilePath dir;
#if BUILDFLAG(IS_WIN)
  if (!base::PathService::Get(base::DIR_LOCAL_APP_DATA, &dir)) {
    return {};
  }
#elif BUILDFLAG(IS_MAC)
  if (!base::PathService::Get(base::DIR_APP_DATA, &dir)) {
    return {};
  }
#else
  dir = base::FilePath(g_get_user_config_dir());
#endif
  return dir.AppendASCII("wRD");
}

Snapshot Read(const base::FilePath& dir) {
  Snapshot result;
  if (dir.empty()) {
    return Unavailable(Result::kIo);
  }
  auto path = dir.AppendASCII("settings.json");
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(path, &raw, 16384)) {
    base::File probe(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
    if (probe.error_details() != base::File::FILE_ERROR_NOT_FOUND ||
        base::IsLink(path)) {
      return Unavailable(Result::kIo);
    }
    if (base::ReadFileToStringWithMaxSize(dir.AppendASCII("language"), &raw,
                                          16)) {
      base::TrimWhitespaceASCII(raw, base::TRIM_ALL, &raw);
      result.values[kLanguage] = raw == "zh-CN" ? 1 : raw == "en-US" ? 2 : 0;
    }
    return result;
  }
  auto data = base::JSONReader::ReadDict(raw, base::JSON_PARSE_RFC);
  if (!data) {
    return Unavailable(Result::kInvalid);
  }
  const int version = data->FindInt("schemaVersion").value_or(0);
  if (version != kSchema) {
    return Unavailable(version > kSchema ? Result::kNewer : Result::kInvalid);
  }
  for (const auto* section : {"host", "viewer", "privacy", "chat"}) {
    if (data->contains(section) && !data->FindDict(section)) {
      return Unavailable(Result::kInvalid);
    }
  }
  for (size_t i = 0; i < kCount; i++) {
    auto key = static_cast<Field>(i);
    const auto* value = data->FindByDottedPath(kKeys.at(i));
    if (!value) {
      continue;
    }
    // New choices have separate opt-in keys outside the original enums.
    const int count = kOptions.at(i) - (key == kReminder || key == kCodec);
    int n = 0;
    while (n < count && Encode(key, n) != *value) {
      ++n;
    }
    if (n == count) {
      return Unavailable(Result::kInvalid);
    }
    result.values[key] = n;
  }
  for (auto key : {kReminder, kCodec}) {
    const auto* opt_in = data->FindByDottedPath(
        key == kReminder ? kUnlimitedKey : kVp9Key);
    if (!opt_in)
      continue;
    if (!opt_in->is_bool())
      return Unavailable(Result::kInvalid);
    if (opt_in->GetBool()) {
      if (data->FindByDottedPath(kKeys.at(key)))
        return Unavailable(Result::kInvalid);
      result.values[key] = key == kReminder ? kUnlimitedReminder : kPreferVP9;
    }
  }
  return result;
}

Result Save(const Values& original,
            const Values& draft,
            const base::FilePath& dir) {
  auto guard = Lock(dir, false);
  if (!guard.IsValid()) {
    return Result::kBusy;
  }
  auto disk = Read(dir);
  if (disk.result != Result::kOk) {
    return disk.result;
  }
  base::DictValue data;
  data.Set("schemaVersion", kSchema);
  for (size_t i = 0; i < kCount; i++) {
    auto key = static_cast<Field>(i);
    if (draft[key] < 0 || draft[key] >= kOptions.at(i)) {
      return Result::kInvalid;
    }
    const bool changed = original[key] != draft[key];
    if (changed && original[key] != disk.values[key] &&
        disk.values[key] != draft[key]) {
      return Result::kConflict;
    }
    const int choice = changed ? draft[key] : disk.values[key];
    if (key == kReminder && choice == kUnlimitedReminder) {
      data.SetByDottedPath(kUnlimitedKey, true);
    } else if (key == kCodec && choice == kPreferVP9) {
      data.SetByDottedPath(kVp9Key, true);
    } else {
      data.SetByDottedPath(kKeys.at(i), Encode(key, choice));
    }
  }
  std::string json;
  base::FilePath tmp;
  if (!base::JSONWriter::Write(data, &json) ||
      !base::CreateTemporaryFileInDir(dir, &tmp)) {
    return Result::kIo;
  }
  if (!base::WriteFile(tmp, json) ||
      !base::ReplaceFile(tmp, dir.AppendASCII("settings.json"), nullptr)) {
    base::DeleteFile(tmp);
    return Result::kIo;
  }
  return Result::kOk;
}

base::File LockForSharing(const base::FilePath& dir) {
  return Lock(dir, true);
}
bool CanWrite() {
  return Lock(Directory(), false).IsValid();
}

bool Overridden(const base::CommandLine& args, Field field) {
  switch (field) {
    case kCodec:
      return args.HasSwitch("viewer-video-codec");
    case kReceiveLimit:
      return args.HasSwitch("wrd-video-receive-bps");
    case kRenderer:
      return args.HasSwitch("viewer-renderer");
    case kViewport:
      return args.HasSwitch("wrd-viewport-scale");
    case kAdaptive:
      for (const auto& [name, value] : args.GetSwitches()) {
        if (name == "wrd-adaptive-video" || (name.starts_with("wrd-video-") &&
                                             name != "wrd-video-receive-bps")) {
          return true;
        }
      }
      return false;
    default:
      return false;
  }
}
void ApplyVideo(const Values& values, bool host, base::CommandLine& args) {
  if (host) {
    if (kAdaptiveAvailable && values[kAdaptive] &&
        !Overridden(args, kAdaptive)) {
      args.AppendSwitchASCII("wrd-adaptive-video", "on");
    }
#if BUILDFLAG(IS_MAC)
    if (values[kViewport] && !Overridden(args, kViewport)) {
      args.AppendSwitchASCII("wrd-viewport-scale",
                             kViewports.at(values[kViewport]));
    }
#endif
  } else {
    if (values[kReceiveLimit] && !Overridden(args, kReceiveLimit)) {
      args.AppendSwitchASCII("wrd-video-receive-bps",
                             std::to_string(kRates.at(values[kReceiveLimit])));
    }
#if BUILDFLAG(IS_WIN)
    if (values[kRenderer] && !Overridden(args, kRenderer)) {
      args.AppendSwitchASCII("viewer-renderer",
                             kRenderers.at(values[kRenderer]));
    }
#endif
  }
}

const Values& Session() {
  static const Values values = Read().values;
  return values;
}
bool SetByCommandLine(Field field) {
  return session_initialized
             ? explicit_switches.at(field)
             : base::CommandLine::InitializedForCurrentProcess() &&
                   Overridden(*base::CommandLine::ForCurrentProcess(), field);
}
void InitializeSession(bool host) {
  auto& command = *base::CommandLine::ForCurrentProcess();
  for (size_t i = 0; i < kCount; ++i) {
    explicit_switches.at(i) = Overridden(command, static_cast<Field>(i));
  }
  session_initialized = true;
  ApplyVideo(Session(), host, command);
}
int ReminderMinutes(int choice) {
  if (choice == kUnlimitedReminder)
    return 0;
  return choice >= 0 && choice < kUnlimitedReminder ? kMinutes.at(choice) : 30;
}
bool ApproveSharing(int choice) {
  // One Host per session child. The OS releases the read lock on child exit.
  static base::NoDestructor<base::File> guard;
  if (!guard->IsValid()) {
    *guard = LockForSharing();
  }
  if (!guard->IsValid()) {
    return false;
  }
  approved_minutes.store(ReminderMinutes(choice));
  return true;
}
int ApprovedMinutes() {
  return approved_minutes.load();
}
}  // namespace remote_desktop::prefs
