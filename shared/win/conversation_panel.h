#pragma once

#include <windows.h>
#include <map>
#include "base/functional/callback.h"
#include "remote_desktop/shared/conversation.h"

namespace remote_desktop {
class ConversationPanel {
 public:
  ConversationPanel();
  ~ConversationPanel();
  bool Create(HWND owner, base::RepeatingClosure send_file);
  void Toggle();
  void Refresh(bool can_send_file);
  bool visible() const { return hwnd_ && IsWindowVisible(hwnd_); }
  uint64_t unread() const { return view_.notices - seen_; }

 private:
  static LRESULT CALLBACK Proc(HWND, UINT, WPARAM, LPARAM);
  static LRESULT CALLBACK
      ControlProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
  LRESULT Handle(UINT, WPARAM, LPARAM);
  bool Controls();
  void UpdateFonts(UINT dpi);
  void Hide();
  void Reveal(bool activate);
  struct Row {
    Row();
    ~Row();
    HWND body = nullptr, accept = nullptr, cancel = nullptr;
    RECT bubble{}, caption{}, date{};
    int natural_width = -1, wrap_width = -1, body_height = 0;
    std::wstring text, metadata, day;
    uint64_t file_id = 0;
    int progress_percent = 0;
    int accept_width = 0, cancel_width = 0;
    bool outgoing = false, stack_actions = false;
    Conversation::FilePhase phase = Conversation::FilePhase::kPending;
  };
  void RenderHistory(const Conversation::View& next);
  void LayoutHistory();
  void PositionRows();
  void ScrollTo(int position);
  void InvalidateHistory();
  void PaintHistory();
  static LRESULT CALLBACK
      HistoryProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
  void Send();
  void Editing(bool focused);
  std::map<uint64_t, Row> rows_;
  int scroll_y_ = 0, max_scroll_ = 0;
  HFONT font_ = nullptr, caption_font_ = nullptr;
  HWND owner_ = nullptr;
  HWND hwnd_ = nullptr, history_ = nullptr, edit_ = nullptr;
  bool host_ = false, physical_ = false, composing_ = false, editing_ = false;
  uint64_t seen_ = 0;
  Conversation::View view_;
  base::RepeatingClosure send_file_;
};
}  // namespace remote_desktop
