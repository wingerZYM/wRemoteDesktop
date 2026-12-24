#include "remote_desktop/app/settings/editor.h"

#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/no_destructor.h"
#include "build/build_config.h"
#include "remote_desktop/shared/invitation.h"
#include "remote_desktop/shared/service_profile_path.h"

namespace remote_desktop::prefs {
namespace {
using l10n::Tr;
std::function<Actions()>& Provider() {
  // One owner per launcher or viewer process. UI thread only.
  static base::NoDestructor<std::function<Actions()>> provider;
  return *provider;
}
Actions Current() {
  return Provider() ? Provider()() : Actions{};
}
Id ServiceSource() {
  if (base::CommandLine::InitializedForCurrentProcess()) {
    const auto& command = *base::CommandLine::ForCurrentProcess();
    if (command.HasSwitch(kSignalingServerSwitch)) {
      return Id::kPrefServiceArg;
    }
    if (command.HasSwitch(kSignalingConfigSwitch)) {
      return Id::kPrefConfig;
    }
  }
  auto path = ServiceSidecar();
  if (path.empty()) {
    return Id::kPrefFailed;
  }
  return base::PathExists(path) || base::IsLink(path) ? Id::kPrefSidecar
                                                      : Id::kPrefDefault;
}
const char* Error(Result value) {
  switch (value) {
    case Result::kConflict:
      return Tr(Id::kPrefConflict);
    case Result::kBusy:
      return Tr(Id::kPrefLocked);
    case Result::kInvalid:
    case Result::kNewer:
      return Tr(Id::kPrefInvalid);
    default:
      return Tr(Id::kPrefFailed);
  }
}
}  // namespace

Row::Row(Id label,
         std::vector<std::string> options,
         int value,
         Field key,
         bool available)
    : title(label),
      choices(std::move(options)),
      selected(value),
      field(key),
      enabled(available) {}
Row::Row(const Row&) = default;
Row::Row(Row&&) noexcept = default;
Row& Row::operator=(const Row&) = default;
Row& Row::operator=(Row&&) noexcept = default;
Row::~Row() = default;
Live::Live(Row value, std::function<void(int)> callback)
    : row(std::move(value)), apply(std::move(callback)) {}
Live::Live(Live&&) noexcept = default;
Live::~Live() = default;
void SetActions(std::function<Actions()> provider) {
  Provider() = std::move(provider);
}

Live FocusAction(Id title,
                 bool enabled,
                 bool checked,
                 std::function<void()> focus) {
  return {{title, {}, checked ? 1 : 0, kCount, enabled},
          [focus = std::move(focus)](int) { focus(); }};
}

Editor::Editor()
    : original_(Read()), draft_(original_.values), status_(original_.result) {
  CheckWritable();
}
Editor::~Editor() = default;
bool Editor::CheckWritable() {
  bool before = writable_;
  writable_ = original_.result == Result::kOk && CanWrite();
  if (!writable_ && original_.result == Result::kOk) {
    status_ = Result::kBusy;
  }
  if (writable_ && status_ == Result::kBusy) {
    status_ = Result::kOk;
  }
  return before != writable_;
}
bool Editor::SaveDraft() {
  if (!dirty()) {
    return true;
  }
  status_ = Save(original_.values, draft_);
  if (status_ != Result::kOk) {
    return false;
  }
  l10n::ReloadLanguageForPrompt();
  return true;
}
std::vector<Row> Editor::Rows() const {
  std::vector<Row> rows;
  auto add = [&](Field field, Id title, std::vector<std::string> choices) {
    const bool forced = SetByCommandLine(field);
    if (field == kAdaptive && !kAdaptiveAvailable && !forced) {
      rows.emplace_back(title,
                        std::vector<std::string>{Tr(Id::kPrefUnavailable)}, 0,
                        field, false);
      return;
    }
    if (forced) {
      choices = {Tr(Id::kPrefOverride)};
    }
    rows.push_back({title, std::move(choices), forced ? 0 : draft_[field],
                    field, writable_ && !forced});
  };
  const auto toggle =
      std::vector<std::string>{Tr(Id::kPrefOff), Tr(Id::kPrefOn)};
  switch (page) {
    case 0:
      add(kLanguage, Id::kLanguage, {Tr(Id::kSystem), "简体中文", "English"});
      add(kReminder, Id::kPrefReminder,
          {Tr(Id::kPrefEvery15), Tr(Id::kPrefEvery30), Tr(Id::kPrefEvery60),
           Tr(Id::kPrefUnlimited)});
      add(kChat, Id::kPrefChat, {Tr(Id::kPrefUnread), Tr(Id::kPrefOpen)});
      add(kPlayback, Id::kPrefAudio, toggle);
      break;
    case 1:
      add(kCodec, Id::kPrefCodec,
          {Tr(Id::kQualityAuto), Tr(Id::kPrefH264), Tr(Id::kPrefAV1),
           Tr(Id::kPrefVP9)});
      add(kReceiveLimit, Id::kPrefLimit,
          {Tr(Id::kQualityAuto), "2 Mbit/s", "5 Mbit/s", "10 Mbit/s",
           "20 Mbit/s"});
      add(kAdaptive, Id::kPrefAdaptive, toggle);
#if BUILDFLAG(IS_WIN)
      add(kRenderer, Id::kPrefRenderer,
          {Tr(Id::kQualityAuto), "Direct2D", "GDI"});
#elif BUILDFLAG(IS_MAC)
      add(kViewport, Id::kPrefScale,
          {Tr(Id::kPrefByRoute), Tr(Id::kPrefAutoFit), Tr(Id::kPrefFit),
           Tr(Id::kQualityNative)});
#endif
      break;
    case 2:
      add(kClipboard, Id::kPrefClipboard,
          {Tr(Id::kPrefBoth), Tr(Id::kPrefSend), Tr(Id::kPrefReceive),
           Tr(Id::kPrefOff)});
      add(kFiles, Id::kPrefFiles, toggle);
      rows.push_back(
          {Id::kPrefService, {Tr(ServiceSource())}, 0, kCount, false});
      break;
    case kLivePage:
      for (auto& action : Current()) {
        rows.push_back(std::move(action.row));
      }
      break;
  }
  return rows;
}
void Editor::Choose(const Row& row, int index) {
  if (!row.enabled || index < 0 ||
      (!row.choices.empty() &&
       static_cast<size_t>(index) >= row.choices.size())) {
    return;
  }
  if (row.field != kCount) {
    if (page != kLivePage && writable_) {
      draft_[row.field] = index;
    }
    return;
  }
  if (page == kLivePage) {
    for (auto& action : Current()) {
      if (action.row == row) {
        action.apply(index);
        return;
      }
    }
  }
}
std::string Editor::Hint() const {
  if (page == kLivePage) {
    return Tr(Current().empty() ? Id::kPrefInactive : Id::kPrefLiveHint);
  }
  if (status_ != Result::kOk) {
    return Error(status_);
  }
  if (page == 1) {
    return Tr(Id::kPrefVideoHint);
  }
  if (page == 2) {
    return Tr(Id::kPrefPrivacyHint);
  }
  const Id note = draft_[kReminder] == kUnlimitedReminder
                      ? Id::kPrefUnlimitedNote
                      : draft_[kReminder] == 2 ? Id::kPrefReminderLong
                                               : Id::kPrefReminderNote;
  return std::string(Tr(note)) + "\n" + Tr(Id::kPrefHint);
}
}  // namespace remote_desktop::prefs
