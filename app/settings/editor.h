#pragma once
#include <functional>
#include <string>
#include <vector>

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/settings/preferences.h"

namespace remote_desktop::prefs {
using l10n::Id;
inline constexpr std::array<Id, 4> kPages{Id::kGeneralPage, Id::kVideoPage,
                                          Id::kPrivacyPage, Id::kLivePage};
inline constexpr int kLivePage = 3;
struct Row {
  Row(Id title,
      std::vector<std::string> choices,
      int selected,
      Field field = kCount,
      bool enabled = true);
  Row(const Row&);
  Row(Row&&) noexcept;
  Row& operator=(const Row&);
  Row& operator=(Row&&) noexcept;
  ~Row();
  Id title;
  std::vector<std::string> choices;
  int selected;
  Field field = kCount;
  bool enabled = true;
  bool operator==(const Row&) const = default;
};

// A session action never writes to the preference file. Resolve the live
// controls again before invoking one, since a display or session can disappear.
struct Live {
  Live(Row row, std::function<void(int)> apply);
  Live(Live&&) noexcept;
  ~Live();
  Row row;
  std::function<void(int)> apply;
};
using Actions = std::vector<Live>;
void SetActions(std::function<Actions()> provider);
Live FocusAction(Id title,
                 bool enabled,
                 bool checked,
                 std::function<void()> focus);

template <class Client>
Actions Screens(Client* client) {
  Actions actions;
  if (!client) {
    return actions;
  }
  const auto& displays = client->displays();
  Row r{Id::kDisplay, {}, 0};
  int index = 0;
  for (const auto& item : displays.items()) {
    if (item.id == displays.selected()) {
      r.selected = index;
    }
    r.choices.push_back(l10n::DisplayLabel(++index, item.primary));
  }
  if (index) {
    actions.push_back({std::move(r), [client](int i) {
                         const auto& list = client->displays().items();
                         if (i >= 0 && static_cast<size_t>(i) < list.size()) {
                           client->SelectScreen(list.at(i).id);
                         }
                       }});
  }
  return actions;
}

class Editor {
 public:
  Editor();
  Editor(const Editor&) = delete;
  Editor& operator=(const Editor&) = delete;
  ~Editor();
  int page = 0;
  bool dirty() const { return draft_ != original_.values; }
  std::vector<Row> Rows() const;
  std::string Hint() const;
  bool CheckWritable();
  bool writable() const { return writable_; }
  bool SaveDraft();
  void Choose(const Row& row, int index);

 private:
  Snapshot original_;
  Values draft_;
  bool writable_ = false;
  Result status_ = Result::kOk;
};
}  // namespace remote_desktop::prefs
