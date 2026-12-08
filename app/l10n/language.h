#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace remote_desktop::l10n {

enum class Id {
#define WRD_MESSAGE(id, zh, en) k##id,
#include "remote_desktop/app/l10n/messages.inc"
#undef WRD_MESSAGE
};

enum class Language { kSystem, kChinese, kEnglish };
Language Preference();
Language EffectiveLanguage();
// Call from a window's UI pump. All processes of this user share the same
// small preference file. Disk and system locale checks are rate-limited.
void RefreshLanguage();
void ReloadLanguageForPrompt();
bool SetLanguage(Language preference);
const char* Tr(Id id);
#ifdef _WIN32
const wchar_t* Wide(Id id);
#endif

struct Message {
  Message() = default;
  Message(Id id, std::string argument = {})
      : id(id), argument(std::move(argument)) {}
  Id id = Id::kEmpty;
  std::string argument;
  bool operator==(const Message&) const = default;
  std::string Render() const;
};

Id ByteCountUnit(uint64_t total);
std::string IncomingFileLabel(const std::string& name, uint64_t size);
std::string DisplayLabel(unsigned number, bool primary);
std::string WindowTitle(Id title);

}  // namespace remote_desktop::l10n
