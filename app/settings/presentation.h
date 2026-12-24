#pragma once

#include "remote_desktop/app/settings/editor.h"

namespace remote_desktop::prefs {
inline bool IsToggle(const Row& row) {
  if (row.field == kAdaptive && row.choices.size() == 1) {
    return row.choices.front() == l10n::Tr(Id::kPrefUnavailable);
  }
  return row.choices.size() == 2 &&
         (row.field == kFiles || row.field == kPlayback ||
          row.field == kAdaptive);
}

inline Id Detail(const Row& row) {
  switch (row.title) {
    case Id::kLanguage:
      return Id::kPrefLanguageNote;
    case Id::kPrefReminder:
      return std::array{Id::kPrefTimeout15, Id::kPrefTimeout30,
                        Id::kPrefTimeout60}
          .at(row.selected);
    case Id::kPrefChat:
      return Id::kPrefChatNote;
    case Id::kPrefAudio:
      return Id::kPrefPlaybackNote;
    case Id::kPrefCodec:
      return Id::kPrefCodecNote;
    case Id::kPrefLimit:
      return Id::kPrefLimitNote;
    case Id::kPrefAdaptive:
      return kAdaptiveAvailable ? Id::kPrefVideoHint : Id::kPrefAdaptiveNote;
#if defined(__APPLE__)
    case Id::kPrefScale:
      return Id::kPrefScaleNote;
#endif
    case Id::kPrefRenderer:
      return Id::kPrefRendererNote;
    case Id::kPrefClipboard:
      return std::array{Id::kPrefClipBothNote, Id::kPrefClipSendNote,
                        Id::kPrefClipReceiveNote, Id::kPrefClipOffNote}
          .at(row.selected);
    case Id::kPrefFiles:
      return row.selected ? Id::kPrefFilesNote : Id::kPrefNoFilesNote;
    case Id::kPrefShareTitle:
      return Id::kPrefShareNote;
    case Id::kShareSystemAudio:
      return Id::kPrefSessionAudio;
    case Id::kTogether:
      return Id::kPrefSessionTogether;
    case Id::kDisplay:
      return Id::kPrefSessionDisplay;
    case Id::kVideoQuality:
      return Id::kPrefSessionQuality;
    default:
      return Id::kEmpty;
  }
}

inline Id DisplayTitle(const Row& row) {
  return row.title == Id::kLanguage ? Id::kPrefInterface : row.title;
}

// Only add non-editable explanatory rows and localize the reminder choices.
// Live actions are compared by value in Editor::Choose, so keep them intact.
inline std::vector<Row> DisplayRows(const Editor& editor) {
  auto result = editor.Rows();
  if (editor.page == 0) {
    for (auto& row : result) {
      if (row.field == kReminder && row.choices.size() == 3) {
        row.choices = {l10n::Tr(Id::kPrefEvery15), l10n::Tr(Id::kPrefEvery30),
                       l10n::Tr(Id::kPrefEvery60)};
      }
    }
  }
  if (editor.page == 2) {
    result.back().title = Id::kPrefSignal;
    result.emplace(result.begin() + 2, Id::kPrefShareTitle,
                   std::vector<std::string>{l10n::Tr(Id::kPrefAlwaysAsk)}, 0,
                   kCount, false);
  }
  if (editor.page == kLivePage && result.empty()) {
    for (auto title : {Id::kShareSystemAudio, Id::kTogether, Id::kDisplay,
                       Id::kVideoQuality}) {
      result.emplace_back(
          title, std::vector<std::string>{l10n::Tr(Id::kPrefNotConnected)}, 0,
          kCount, false);
    }
  }
  return result;
}
}  // namespace remote_desktop::prefs
