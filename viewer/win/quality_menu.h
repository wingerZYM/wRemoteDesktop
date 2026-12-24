#pragma once
#include <windows.h>

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/shared/video_feedback.h"

namespace remote_desktop {
// The window owns the menu bar. Insert the quality selector immediately
// after Displays and Tools, only while the active route supports it.
class QualityMenu {
 public:
  Quality selected() const { return quality_; }
  void Choose(int index) { if (index >= 0 && index <= 3) Handle(kFirst + index); }
  bool Handle(UINT id) {
    if (!menu_ || id < kFirst || id > kFirst + 3) {
      return false;
    }
    quality_ = static_cast<Quality>(id - kFirst);
    CheckMenuRadioItem(menu_, kFirst, kFirst + 3, id, MF_BYCOMMAND);
    return true;
  }
  void Refresh(HWND window, bool available, bool language_changed = false) {
    using l10n::Id;
    using l10n::Wide;
    if (!language_changed && available == (menu_ != nullptr)) {
      return;
    }
    auto bar = GetMenu(window);
    if (menu_) {
      DeleteMenu(bar, 2, MF_BYPOSITION);
      menu_ = nullptr;
    }
    if (!available) {
      quality_ = Quality::kAuto;
    } else {
      auto menu = CreatePopupMenu();
      if (!menu) {
        return;
      }
      UINT i = kFirst;
      for (auto id : {Id::kQualityAuto, Id::kQualitySmooth, Id::kQualityDetail,
                      Id::kQualityNative}) {
        if (!AppendMenuW(menu, MF_STRING, i++, Wide(id))) {
          DestroyMenu(menu);
          return;
        }
      }
      CheckMenuRadioItem(menu, kFirst, kFirst + 3,
                         kFirst + static_cast<UINT>(quality_), MF_BYCOMMAND);
      if (!InsertMenuW(bar, 2, MF_BYPOSITION | MF_POPUP,
                       reinterpret_cast<UINT_PTR>(menu),
                       Wide(Id::kVideoQuality))) {
        DestroyMenu(menu);
        return;
      }
      menu_ = menu;
    }
    DrawMenuBar(window);
  }

 private:
  static constexpr UINT kFirst = 730;
  Quality quality_ = Quality::kAuto;
  HMENU menu_ = nullptr;
};
}  // namespace remote_desktop
