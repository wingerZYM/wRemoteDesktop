#pragma once

#include <array>
#include <cstddef>
#include <string_view>

#include "base/files/file_path.h"

namespace base {
class CommandLine;
class File;
}  // namespace base

namespace remote_desktop::prefs {

// Indices in the native choice controls. Only the stable wire values from
// preferences.cc are stored. Never put grants or peer identifiers here.
enum Field : size_t {
  kLanguage,
  kReminder,
  kChat,
  kPlayback,
  kCodec,
  kReceiveLimit,
  kAdaptive,
  kRenderer,
  kViewport,
  kClipboard,
  kFiles,
  kCount
};
// Keep the first three indices stable for the native preferences and tests.
enum CodecChoice { kCodecAuto, kPreferH264, kPreferAV1, kPreferVP9 };
enum class Result { kOk, kInvalid, kNewer, kBusy, kConflict, kIo };
struct Values {
  std::array<int, kCount> choices{0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 1};
  int& operator[](Field f) { return choices.at(f); }
  int operator[](Field f) const { return choices.at(f); }
  bool operator==(const Values&) const = default;
  bool send_text() const { return (*this)[kClipboard] <= 1; }
  bool receive_text() const {
    return (*this)[kClipboard] == 0 || (*this)[kClipboard] == 2;
  }
};
struct Snapshot {
  Values values;
  Result result = Result::kOk;
};

base::FilePath Directory();
Snapshot Read(const base::FilePath& dir = Directory());
Result Save(const Values& original,
            const Values& draft,
            const base::FilePath& dir = Directory());
base::File LockForSharing(const base::FilePath& dir = Directory());
bool CanWrite();
// Do not activate an imported opt-in before the adaptive rollout gates pass.
// Explicit test switches still take precedence.
inline constexpr bool kAdaptiveAvailable = false;
bool SetByCommandLine(Field field);
bool Overridden(const base::CommandLine& args, Field field);
void ApplyVideo(const Values& values, bool host, base::CommandLine& args);
// The launcher may edit preferences while a child is running. Freeze all
// session options once inside that child, independently of live UI language.
const Values& Session();
void InitializeSession(bool host);
// The fourth menu item disables periodic confirmation for an approved
// session. Zero minutes is an internal sentinel, never a persisted interval.
inline constexpr int kUnlimitedReminder = 3;
int ReminderMinutes(int choice);
bool ApproveSharing(int choice);
int ApprovedMinutes();

}  // namespace remote_desktop::prefs
