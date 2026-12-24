#include "remote_desktop/app/settings/preferences.h"
#include "testing/gtest/include/gtest/gtest.h"

#include "base/command_line.h"
#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"

TEST(PreferencesTest, MigrationConflictsAndSharingLock) {
  using namespace remote_desktop::prefs;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(tmp.CreateUniqueTempDir());
  auto dir = tmp.GetPath();
  const auto old = dir.AppendASCII("language");
  ASSERT_TRUE(Read(dir).values == Values());
  ASSERT_TRUE(base::WriteFile(old, "zh-CN"));
  const auto start = Read(dir).values;
  ASSERT_TRUE(start[kLanguage] == 1);
  auto a = start, b = start;
  a[kLanguage] = 2;
  a[kReminder] = 2;
  b[kClipboard] = 1;
  b[kFiles] = 0;
  ASSERT_TRUE(Save(start, a, dir) == Result::kOk);
  ASSERT_TRUE(Save(start, b, dir) == Result::kOk);
  auto final = Read(dir).values;
  ASSERT_TRUE(final[kLanguage] == 2 && final[kReminder] == 2);
  ASSERT_TRUE(final.send_text() && !final.receive_text() && !final[kFiles]);
  b[kReminder] = 0;
  ASSERT_TRUE(Save(start, b, dir) == Result::kConflict);
  ASSERT_TRUE(Read(dir).values == final);
  {
    auto lock = LockForSharing(dir);
    ASSERT_TRUE(lock.IsValid());
    ASSERT_TRUE(Save(final, start, dir) == Result::kBusy);
  }
  ASSERT_TRUE(Save(final, start, dir) == Result::kOk);
}

TEST(PreferencesTest, CorruptOrUnknownSettingsFailClosed) {
  using namespace remote_desktop::prefs;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(tmp.CreateUniqueTempDir());
  const auto& dir = tmp.GetPath();
  const auto file = dir.AppendASCII("settings.json");
  Values start;
  auto a = start;
  a[kLanguage] = 2;
  for (const char* raw :
       {"{", R"({"schemaVersion":1,"host":{"reminderMinutes":0}})",
        R"({"schemaVersion":1,"host":{"adaptiveVideo":"on"}})",
        R"({"schemaVersion":2})"}) {
    ASSERT_TRUE(base::WriteFile(file, raw));
    auto bad = Read(dir);
    ASSERT_TRUE(bad.result != Result::kOk);
    ASSERT_TRUE(!bad.values.send_text() && !bad.values.receive_text() &&
                !bad.values[kFiles]);
    ASSERT_TRUE(Save(start, a, dir) == bad.result);
  }
}

TEST(PreferencesTest, AdaptivePolicyRequiresExplicitSwitch) {
  using namespace remote_desktop::prefs;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(tmp.CreateUniqueTempDir());
  const auto& dir = tmp.GetPath();
  const auto file = dir.AppendASCII("settings.json");
  Values start;
  auto a = start;
  base::CommandLine args(base::CommandLine::NO_PROGRAM);
  ApplyVideo(start, true, args);
  ASSERT_TRUE(args.GetSwitches().empty());
  // A stored experiment from another build must not opt this one in.
  ASSERT_TRUE(base::WriteFile(
      file, R"({"schemaVersion":1,"host":{"adaptiveVideo":true}})"));
  const auto imported = Read(dir);
  ASSERT_TRUE(imported.result == Result::kOk && imported.values[kAdaptive]);
  for (bool host : {true, false}) {
    base::CommandLine defaults(base::CommandLine::NO_PROGRAM);
    ApplyVideo(imported.values, host, defaults);
    ASSERT_TRUE(defaults.GetSwitches().empty());
  }
  for (const char* mode : {"off", "observe", "on"}) {
    base::CommandLine explicit_mode(base::CommandLine::NO_PROGRAM);
    explicit_mode.AppendSwitchASCII("wrd-adaptive-video", mode);
    explicit_mode.AppendSwitch("wrd-video-feedback");
    ASSERT_TRUE(Overridden(explicit_mode, kAdaptive));
    ApplyVideo(imported.values, true, explicit_mode);
    ASSERT_TRUE(explicit_mode.GetSwitchValueASCII("wrd-adaptive-video") ==
                mode);
    ASSERT_TRUE(!explicit_mode.HasSwitch("wrd-video-quality"));
    ASSERT_TRUE(!explicit_mode.HasSwitch("wrd-video-fps"));
    ASSERT_TRUE(!explicit_mode.HasSwitch("wrd-video-resolution"));
  }
  a[kReceiveLimit] = 2;
  ApplyVideo(a, false, args);
  ASSERT_TRUE(args.GetSwitchValueASCII("wrd-video-receive-bps") == "5000000");
}

TEST(PreferencesTest, ReminderIntervalsAndDefault) {
  using namespace remote_desktop::prefs;
  ASSERT_TRUE(ReminderMinutes(0) == 15 && ReminderMinutes(1) == 30 &&
              ReminderMinutes(2) == 60 && ReminderMinutes(99) == 30);
}
