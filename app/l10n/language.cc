#include "remote_desktop/app/l10n/language.h"

#include <array>
#include <atomic>
#include <iterator>
#include <optional>
#include <vector>

#include "base/base_paths.h"
#include "base/compiler_specific.h"
#include "base/files/file_util.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/synchronization/lock.h"
#include "base/time/time.h"
#include "build/build_config.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include "base/base_paths_win.h"
#include "base/strings/string_split.h"
#elif BUILDFLAG(IS_MAC)
#include <CoreFoundation/CoreFoundation.h>

#include "base/apple/scoped_cftyperef.h"
#include "base/base_paths_mac.h"
#else
#include <glib.h>
#endif

namespace remote_desktop::l10n {
namespace {
struct Translation {
  const char* zh;
  const char* en;
};
constexpr auto kCatalog = std::to_array<Translation>({
#define WRD_MESSAGE(id, zh, en) {zh, en},
#include "remote_desktop/app/l10n/messages.inc"
#undef WRD_MESSAGE
});

constexpr size_t Count(std::string_view text, std::string_view part) {
  size_t n = 0;
  for (size_t i; (i = text.find(part)) != text.npos; ++n) {
    text.remove_prefix(i + part.size());
  }
  return n;
}
constexpr bool SupportedArguments(std::string_view text) {
  while (true) {
    const auto pos = text.find_first_of("{%}");
    if (pos == text.npos) {
      return true;
    }
    text.remove_prefix(pos);
    if (text.starts_with("{0}")) {
      text.remove_prefix(3);
    } else if (text.starts_with("%@")) {
      text.remove_prefix(2);
    } else {
      return false;
    }
  }
}

constexpr bool ValidCatalog() {
  for (size_t i = 1; i < std::size(kCatalog); ++i) {
    auto [zh, en] = kCatalog[i];
    if (!*zh || !*en || !SupportedArguments(zh) || !SupportedArguments(en)) {
      return false;
    }
    for (auto marker : {"{0}", "%@"}) {
      if (Count(zh, marker) != Count(en, marker)) {
        return false;
      }
    }
  }
  return true;
}
static_assert(ValidCatalog(),
              "Missing translation or inconsistent message arguments");

std::optional<Language> Match(std::string_view tag) {
  const auto lang = tag.substr(0, tag.find_first_of("-_.@"));
  if (base::EqualsCaseInsensitiveASCII(lang, "zh")) {
    return Language::kChinese;
  }
  if (base::EqualsCaseInsensitiveASCII(lang, "en")) {
    return Language::kEnglish;
  }
  return std::nullopt;
}

Language SystemLanguage() {
#if BUILDFLAG(IS_WIN)
  ULONG count = 0, size = 0;
  if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &size) &&
      size) {
    std::wstring names(size, L'\0');
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, names.data(),
                                    &size)) {
      for (auto tag : base::SplitStringPiece(names, std::wstring_view(L"\0", 1),
                                             base::KEEP_WHITESPACE,
                                             base::SPLIT_WANT_NONEMPTY)) {
        if (auto match = Match(base::WideToUTF8(tag))) {
          return *match;
        }
      }
    }
  }
#elif BUILDFLAG(IS_MAC)
  base::apple::ScopedCFTypeRef<CFArrayRef> languages(
      CFLocaleCopyPreferredLanguages());
  for (CFIndex i = 0; languages && i < CFArrayGetCount(languages.get()); ++i) {
    char tag[128];
    auto* lang =
        static_cast<CFStringRef>(CFArrayGetValueAtIndex(languages.get(), i));
    if (CFStringGetCString(lang, tag, sizeof(tag), kCFStringEncodingUTF8)) {
      if (auto match = Match(tag)) {
        return *match;
      }
    }
  }
#else
  // GLib owns this null-terminated array for the lifetime of the thread.
  for (const gchar* const* langs = g_get_language_names(); *langs;
       UNSAFE_BUFFERS(++langs)) {
    if (auto match = Match(*langs)) {
      return *match;
    }
  }
#endif
  return Language::kEnglish;
}

base::FilePath SettingsFile() {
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
  return dir.AppendASCII("wRD").AppendASCII("language");
}

struct Settings {
  Settings() { Load(); }
  void Load() {
    std::string value;
    if (!file.empty() && !base::ReadFileToStringWithMaxSize(file, &value, 16)) {
      value.clear();
    }
    base::TrimWhitespaceASCII(value, base::TRIM_ALL, &value);
    preference = value == "zh-CN"   ? Language::kChinese
                 : value == "en-US" ? Language::kEnglish
                                    : Language::kSystem;
    effective =
        preference == Language::kSystem ? SystemLanguage() : preference.load();
    next = base::TimeTicks::Now() + base::Seconds(1);
  }
  const base::FilePath file = SettingsFile();
  base::Lock lock;
  std::atomic<Language> preference{Language::kSystem};
  std::atomic<Language> effective{Language::kEnglish};
  base::TimeTicks next;
};
Settings& Get() {
  static base::NoDestructor<Settings> settings;
  return *settings;
}
}  // namespace

Language Preference() {
  return Get().preference;
}
Language EffectiveLanguage() {
  return Get().effective;
}

void RefreshLanguage() {
  auto& s = Get();
  base::AutoLock guard(s.lock);
  if (base::TimeTicks::Now() >= s.next) {
    s.Load();
  }
}

void ReloadLanguageForPrompt() {
  auto& s = Get();
  base::AutoLock guard(s.lock);
  s.Load();
}

bool SetLanguage(Language choice) {
  auto& s = Get();
  base::AutoLock guard(s.lock);
  base::FilePath tmp;
  if (s.file.empty() || !base::CreateDirectory(s.file.DirName()) ||
      !base::CreateTemporaryFileInDir(s.file.DirName(), &tmp)) {
    return false;
  }
  const char* tag = choice == Language::kChinese   ? "zh-CN"
                    : choice == Language::kEnglish ? "en-US"
                                                   : "system";
  if (!base::WriteFile(tmp, tag) || !base::ReplaceFile(tmp, s.file, nullptr)) {
    base::DeleteFile(tmp);
    return false;
  }
  s.Load();
  return true;
}

const char* Tr(Id id) {
  const auto& row = kCatalog[static_cast<size_t>(id)];
  return EffectiveLanguage() == Language::kChinese ? row.zh : row.en;
}

#if BUILDFLAG(IS_WIN)
const wchar_t* Wide(Id id) {
  static constexpr auto strings = std::to_array<std::array<const wchar_t*, 2>>({
#define WRD_MESSAGE(key, zh, en) {L##zh, L##en},
#include "remote_desktop/app/l10n/messages.inc"
#undef WRD_MESSAGE
  });
  return strings[static_cast<size_t>(id)]
                [EffectiveLanguage() == Language::kEnglish];
}
#endif

std::string Message::Render() const {
  std::string result = Tr(id);
  if (auto pos = result.find("{0}"); pos != result.npos) {
    result.replace(pos, 3, argument);
  }
  return result;
}

std::string WindowTitle(Id title) {
  return std::string(Tr(title)) + WRD_DISPLAY_VERSION;
}

Id ByteCountUnit(uint64_t total) {
  return total == 1 ? Id::kOneByte : Id::kByteCount;
}

std::string IncomingFileLabel(const std::string& name, uint64_t size) {
  const std::string count =
      Message{ByteCountUnit(size), std::to_string(size)}.Render();
  return Message{Id::kOfferFile, name + " (" + count + ")"}.Render();
}

std::string DisplayLabel(unsigned number, bool primary) {
  auto label = Message{Id::kDisplayNumber, std::to_string(number)}.Render();
  if (primary) {
    label += Tr(Id::kPrimary);
  }
  return label;
}
}  // namespace remote_desktop::l10n
