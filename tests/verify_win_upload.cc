#include <windows.h>

#include <commctrl.h>

#include <array>
#include <cstdio>
#include <memory>
#include <utility>

#include "base/at_exit.h"
#include "base/base_paths_win.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/numerics/safe_conversions.h"
#include "base/path_service.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/timer/timer.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/host/session_files.h"
#include "remote_desktop/shared/upload.h"
#include "remote_desktop/shared/upload.pb.h"
#include "remote_desktop/shared/win/conversation_panel.h"
#include "remoting/base/compound_buffer.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
using namespace remote_desktop;
void Until(auto predicate) {
  const auto deadline = base::TimeTicks::Now() + base::Seconds(10);
  while (!predicate()) {
    ASSERT_LT(base::TimeTicks::Now(), deadline);
    base::RunLoop loop;
    base::OneShotTimer tick;
    tick.Start(FROM_HERE, base::Milliseconds(1), loop.QuitClosure());
    loop.Run();
  }
}
struct Link {
  std::array<UploadPipe::EventHandler*, 2> endpoints{};
  uint64_t payload_bytes = 0;
  unsigned receipts = 0;
};
class Pipe final : public UploadPipe {
 public:
  Pipe(std::shared_ptr<Link> link, int side)
      : link_(std::move(link)), side_(side) {}
  ~Pipe() override { link_->endpoints[side_] = nullptr; }
  void Start(EventHandler* handler) override {
    link_->endpoints[side_] = handler;
    handler->OnMessagePipeOpen();
  }
  void Send(google::protobuf::MessageLite* message,
            base::OnceClosure done) override {
    auto& packet = *static_cast<UploadPacket*>(message);
    link_->payload_bytes += packet.file().data().data().size();
    link_->receipts += packet.file().has_success();
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](std::shared_ptr<Link> link, int dest, std::string bytes) {
              if (auto* endpoint = link->endpoints[dest]) {
                auto buffer = std::make_unique<remoting::CompoundBuffer>();
                buffer->AppendCopyOf(bytes.data(),
                                     base::checked_cast<int>(bytes.size()));
                buffer->Lock();
                endpoint->OnMessageReceived(std::move(buffer));
              }
            },
            link_, 1 - side_, packet.SerializeAsString()));
    if (done) {
      std::move(done).Run();
    }
  }

 private:
  std::shared_ptr<Link> link_;
  int side_;
};
struct Prompt {
  UploadDialog::Picked selected;
  base::OnceClosure cancel;
  std::string name;
  uint64_t size = 0, progress = 0;
  bool stop_after_chunk = false;
  base::OnceClosure disconnect;
};
class Dialog final : public UploadDialog {
 public:
  explicit Dialog(Prompt* prompt) : prompt_(prompt) {}
  ~Dialog() override {
    prompt_->selected.Reset();
    prompt_->cancel.Reset();
  }
  void Show(bool,
            std::string name,
            uint64_t size,
            Picked picked,
            base::OnceClosure cancel) override {
    prompt_->name = std::move(name);
    prompt_->size = size;
    prompt_->selected = std::move(picked);
    prompt_->cancel = std::move(cancel);
  }
  void Progress(uint64_t bytes, uint64_t) override {
    prompt_->progress = bytes;
    if (bytes && prompt_->stop_after_chunk && prompt_->cancel) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, std::move(prompt_->cancel));
    }
    if (bytes && prompt_->disconnect) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, std::move(prompt_->disconnect));
    }
  }

 private:
  raw_ptr<Prompt> prompt_;
};
auto Dialogs(Prompt& prompt) {
  return base::BindRepeating(
      [](Prompt* p) -> std::unique_ptr<UploadDialog> {
        return std::make_unique<Dialog>(p);
      },
      &prompt);
}
enum class Case {
  kSuccess,
  kEmpty,
  kReject,
  kCancel,
  kWithdraw,
  kDisconnect,
  kDisconnectDuringWrite,
  kCollision,
  kEarlyData
};
void CheckTransfer(Case test, bool from_host) {
  base::ScopedTempDir dir;
  ASSERT_TRUE(dir.CreateUniqueTempDir());
  const auto source = dir.GetPath().Append(L"资料.bin");
  const auto dest = dir.GetPath().Append(L"接收.bin");
  std::string bytes(test == Case::kEmpty ? 0 : 3 * kUploadChunk + 7, 'x');
  for (size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<char>(i);
  }
  EXPECT_TRUE(base::WriteFile(source, bytes));
  Prompt sender_ui, receiver_ui;
  bool paused = false;
  auto pause = base::BindRepeating([](bool* p, bool b) { *p = b; }, &paused);
  Upload viewer(!from_host, {}, Dialogs(from_host ? receiver_ui : sender_ui));
  auto link = std::make_shared<Link>();
  int opens = 0;
  HostSessionFiles::OpenChannel open;
  if (from_host) {
    open = base::BindRepeating(
        [](std::shared_ptr<Link> transport,
           int* count) -> std::unique_ptr<UploadPipe> {
          ++*count;
          return std::make_unique<Pipe>(transport, 0);
        },
        link, &opens);
  }
  HostSessionFiles host(pause, std::move(open),
                        Dialogs(from_host ? sender_ui : receiver_ui));
  if (from_host) {
    viewer.Attach(std::make_unique<Pipe>(link, 1));
    HostSessionFiles::SendFromHostWindow();
    HostSessionFiles::SendFromHostWindow();
    EXPECT_EQ(opens, 1);
    EXPECT_TRUE(paused);
  } else {
    HostSessionFiles::SendFromHostWindow();
    host.Receive(kUploadCapability, std::make_unique<Pipe>(link, 1));
    viewer.Attach(std::make_unique<Pipe>(link, 0));
  }
  Until([&] { return !!sender_ui.selected; });
  std::move(sender_ui.selected).Run(source);
  Until([&] { return !!receiver_ui.selected; });
  EXPECT_EQ(paused, !from_host);
  EXPECT_TRUE(receiver_ui.name == "资料.bin" &&
              receiver_ui.size == bytes.size());
  EXPECT_EQ(link->payload_bytes, 0u);
  EXPECT_TRUE(!base::PathExists(dest));
  if (test == Case::kReject) {
    std::move(receiver_ui.cancel).Run();
  } else if (test == Case::kWithdraw) {
    std::move(sender_ui.cancel).Run();
  } else if (test == Case::kDisconnect) {
    link->endpoints[1]->OnMessagePipeClosed();
    link->endpoints[0]->OnMessagePipeClosed();
  } else if (test == Case::kEarlyData) {
    UploadPacket packet;
    packet.mutable_file()->mutable_data()->set_data("illegal");
    auto buffer = std::make_unique<remoting::CompoundBuffer>();
    const std::string serialized = packet.SerializeAsString();
    buffer->AppendCopyOf(serialized.data(),
                         base::checked_cast<int>(serialized.size()));
    buffer->Lock();
    link->endpoints[1]->OnMessageReceived(std::move(buffer));
  } else {
    receiver_ui.stop_after_chunk = test == Case::kCancel;
    if (test == Case::kDisconnectDuringWrite) {
      receiver_ui.disconnect = base::BindOnce(
          [](std::shared_ptr<Link> link) {
            link->endpoints[1]->OnMessagePipeClosed();
            link->endpoints[0]->OnMessagePipeClosed();
          },
          link);
    }
    if (test == Case::kCollision) {
      EXPECT_TRUE(base::WriteFile(dest, "original"));
    }
    std::move(receiver_ui.selected).Run(dest);
  }
  Until([&] {
    return !viewer.active() && !receiver_ui.cancel && !sender_ui.cancel;
  });
  EXPECT_TRUE(!paused);
  base::ThreadPoolInstance::Get()->FlushForTesting();
  std::string saved;
  if (test == Case::kSuccess || test == Case::kEmpty) {
    EXPECT_TRUE(base::ReadFileToString(dest, &saved) && saved == bytes);
    EXPECT_EQ(link->receipts, 1u);
    EXPECT_EQ(sender_ui.progress, bytes.size());
    EXPECT_EQ(receiver_ui.progress, bytes.size());
  } else if (test == Case::kCollision) {
    EXPECT_TRUE(base::ReadFileToString(dest, &saved) && saved == "original");
    EXPECT_EQ(link->receipts, 0u);
  } else {
    EXPECT_TRUE(!base::PathExists(dest));
    EXPECT_EQ(link->receipts, 0u);
    if (test != Case::kCancel && test != Case::kDisconnectDuringWrite) {
      EXPECT_EQ(link->payload_bytes, 0u);
    }
  }
  base::FileEnumerator parts(dir.GetPath(), false, base::FileEnumerator::FILES,
                             L"*.part");
  EXPECT_TRUE(parts.Next().empty());
  if (from_host && test == Case::kReject) {
    // Retry on the same negotiated peer and Viewer after declining the first
    // offer. Only the per-file channel is reopened.
    viewer.Attach(std::make_unique<Pipe>(link, 1));
    HostSessionFiles::SendFromHostWindow();
    EXPECT_EQ(opens, 2);
    Until([&] { return !!sender_ui.selected; });
    std::move(sender_ui.selected).Run(source);
    Until([&] { return !!receiver_ui.selected; });
    EXPECT_EQ(link->payload_bytes, 0u);
    std::move(receiver_ui.selected).Run(dest);
    Until([&] { return !viewer.active() && !sender_ui.cancel; });
    EXPECT_EQ(link->receipts, 1u);
    EXPECT_TRUE(base::ReadFileToString(dest, &saved) && saved == bytes);
  }
}
// Exercise the real controls on this thread. No input is
// sent to another window or to the operating system's file picker.
RECT CheckActionFits(HWND button, const wchar_t* caption, HWND body) {
  EXPECT_TRUE(button);
  wchar_t text[64];
  const int count = GetWindowTextW(button, text, 64);
  EXPECT_TRUE(std::wstring_view(text, count) == caption);
  HDC dc = GetDC(button);
  auto old = SelectObject(
      dc, reinterpret_cast<HFONT>(SendMessageW(button, WM_GETFONT, 0, 0)));
  SIZE ink{};
  EXPECT_TRUE(GetTextExtentPoint32W(dc, text, count, &ink));
  SelectObject(dc, old);
  ReleaseDC(button, dc);
  RECT bounds{}, content{};
  GetWindowRect(button, &bounds);
  GetWindowRect(body, &content);
  EXPECT_GE(bounds.right - bounds.left,
            ink.cx + MulDiv(16, GetDpiForWindow(button), 96));
  EXPECT_LE(bounds.right, content.right + 1);
  return bounds;
}

void CheckActionsCentered(HWND body, const RECT& first, const RECT& last) {
  RECT text{};
  ASSERT_TRUE(GetWindowRect(body, &text));
  // The file icon occupies the first 27 DIPs of the card's content area.
  const int left = text.left - MulDiv(27, GetDpiForWindow(body), 96);
  EXPECT_NEAR(first.left - left, text.right - last.right, 1);
}

// Exercise a panel which is still visible but covered by another window.
// Use relative z-order so the test never needs to activate the application.
void CheckCoveredPanel(HWND window, ConversationPanel& panel) {
  HWND cover = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 0, 0,
                               520, 560, nullptr, nullptr, nullptr, nullptr);
  ASSERT_TRUE(cover);
  EXPECT_TRUE(
      SetWindowPos(cover, HWND_TOP, 0, 0, 0, 0,
                   SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW));
  auto above = [](HWND upper, HWND lower) {
    for (HWND h = GetWindow(lower, GW_HWNDPREV); h;
         h = GetWindow(h, GW_HWNDPREV)) {
      if (h == upper) {
        return true;
      }
    }
    return false;
  };
  EXPECT_TRUE(above(cover, window));
  const auto unread = panel.unread();
  Conversation::Get().Incoming(3, "还有一个文件");
  panel.Refresh(true);
  EXPECT_TRUE(above(window, cover));
  EXPECT_TRUE(!(GetWindowLongW(window, GWL_EXSTYLE) & WS_EX_TOPMOST));
  EXPECT_TRUE(GetForegroundWindow() != window);
  EXPECT_EQ(panel.unread(), unread + 1);
  DestroyWindow(cover);
}

// Inspect the actual read-only edit surface. WM_GETTEXT still succeeds when
// old card pixels are missing, and WM_PRINT would paint fresh content.
void CheckCardInk(HWND body) {
  RECT r{};
  EXPECT_TRUE(GetClientRect(body, &r));
  RECT viewport{}, bounds{};
  GetWindowRect(GetParent(body), &viewport);
  GetWindowRect(body, &bounds);
  EXPECT_GE(bounds.top, viewport.top);
  EXPECT_LE(bounds.bottom, viewport.bottom);
  const int lines = static_cast<int>(SendMessageW(body, EM_GETLINECOUNT, 0, 0));
  EXPECT_GE(lines, 3);
  HDC dc = GetDC(body);
  HDC copy = CreateCompatibleDC(dc);
  HBITMAP bitmap = CreateCompatibleBitmap(dc, r.right, r.bottom);
  auto old = SelectObject(copy, bitmap);
  EXPECT_TRUE(BitBlt(copy, 0, 0, r.right, r.bottom, dc, 0, 0, SRCCOPY));
  ReleaseDC(body, dc);
  const auto background = GetPixel(copy, 0, 0);
  EXPECT_NE(background, CLR_INVALID);
  const int height = (r.bottom - 2) / lines;
  for (int line = 0; line < lines; ++line) {
    int ink = 0;
    for (int y = line * height + 2; y < (line + 1) * height - 2; ++y) {
      for (int x = 0; x < r.right; ++x) {
        if (GetPixel(copy, x, y) != background) {
          ++ink;
        }
      }
    }
    EXPECT_GT(ink, 5) << "Blank file card line " << line;
  }
  SelectObject(copy, old);
  DeleteObject(bitmap);
  DeleteDC(copy);
}

// Reproduce a themed button asking the parent to paint behind its edges.
void CheckButtonBackground(HWND history, HWND button) {
  RECT r{};
  EXPECT_TRUE(GetWindowRect(button, &r));
  MapWindowPoints(nullptr, history, reinterpret_cast<POINT*>(&r), 2);
  const int width = r.right - r.left;
  const int height = r.bottom - r.top;
  HDC screen = GetDC(history);
  HDC dc = CreateCompatibleDC(screen);
  HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
  auto old = SelectObject(dc, bitmap);
  EXPECT_TRUE(PatBlt(dc, 0, 0, width, height, BLACKNESS));
  SetPixel(dc, 0, 0, RGB(255, 0, 255));
  SetViewportOrgEx(dc, -r.left, -r.top, nullptr);
  SendMessageW(history, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc),
               PRF_CLIENT);
  SetViewportOrgEx(dc, 0, 0, nullptr);
  COLORREF background = GetPixel(dc, width / 2, height / 2);
  EXPECT_NE(background, CLR_INVALID);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      EXPECT_EQ(GetPixel(dc, x, y), background);
    }
  }
  SelectObject(dc, old);
  DeleteObject(bitmap);
  DeleteDC(dc);
  ReleaseDC(history, screen);
}

void CheckHistoryScrolling(HWND history, HWND card) {
  RECT bounds{}, client{};
  EXPECT_TRUE(GetWindowRect(history, &bounds));
  EXPECT_TRUE(GetClientRect(history, &client));
  POINT edge{client.right, client.bottom / 2};
  EXPECT_TRUE(ClientToScreen(history, &edge));
  EXPECT_LT(edge.x, bounds.right);
  const auto blank = MAKELPARAM(bounds.left + 2, edge.y);
  const auto bar = MAKELPARAM((edge.x + bounds.right) / 2, edge.y);
  EXPECT_EQ(SendMessageW(history, WM_NCHITTEST, 0, blank), HTCLIENT);
  EXPECT_EQ(SendMessageW(history, WM_NCHITTEST, 0, bar), HTVSCROLL);

  // As the rows move, the same pointer can cross text and empty space.
  const int bottom = GetScrollPos(history, SB_VERT);
  EXPECT_GT(bottom, 0);

  // Hit testing alone does not guarantee that the control starts tracking
  // scrollbar clicks. Release the button in the native tracking loop.
  SCROLLBARINFO info{sizeof(info)};
  EXPECT_TRUE(GetScrollBarInfo(history, OBJID_VSCROLL, &info));
  EXPECT_GT(info.dxyLineButton, 0);
  const auto up = MAKELPARAM((edge.x + bounds.right) / 2,
                             info.rcScrollBar.top + info.dxyLineButton / 2);
  EXPECT_TRUE(PostMessageW(history, WM_LBUTTONUP, 0, 0));
  SendMessageW(history, WM_NCLBUTTONDOWN, HTVSCROLL, up);
  EXPECT_LT(GetScrollPos(history, SB_VERT), bottom);
  SendMessageW(history, WM_VSCROLL, SB_BOTTOM, 0);

  for (HWND target : {card, history}) {
    SendMessageW(target, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), blank);
    EXPECT_LT(GetScrollPos(history, SB_VERT), bottom);
    SendMessageW(history, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), blank);
    EXPECT_EQ(GetScrollPos(history, SB_VERT), bottom);
  }
}

void CheckHistoryRepaint(ConversationPanel& panel,
                         HWND history,
                         HWND received,
                         HWND sent) {
  auto& model = Conversation::Get();
  auto id =
      model.StartFile(false, "下一个文件.bin", 67108899,
                      base::BindRepeating([] {}), base::BindRepeating([] {}));
  panel.Refresh(true);
  SendMessageW(history, WM_VSCROLL, SB_BOTTOM, 0);
  auto flush = [&] {
    // Flush pending updates without invalidating any new regions.
    EXPECT_TRUE(RedrawWindow(history, nullptr, nullptr,
                             RDW_UPDATENOW | RDW_ALLCHILDREN));
  };
  flush();
  for (HWND body : {received, sent}) {
    CheckCardInk(body);
    // Simulate a lost backing surface without changing the text or selection.
    RECT r{};
    GetClientRect(body, &r);
    HDC dc = GetDC(body);
    FillRect(dc, &r, GetSysColorBrush(COLOR_WINDOW));
    ReleaseDC(body, dc);
  }
  model.FileStatus(id, l10n::Id::kTransferCanceled,
                   Conversation::FilePhase::kCanceled);
  panel.Refresh(true);
  flush();
  CheckCardInk(received);
  CheckCardInk(sent);
  SendMessageW(history, WM_VSCROLL, SB_TOP, 0);
  flush();
  SendMessageW(history, WM_VSCROLL, SB_BOTTOM, 0);
  flush();
  CheckCardInk(received);
  CheckCardInk(sent);
}

void CheckBackgroundActivation(HWND window, ConversationPanel& panel) {
  EXPECT_NE(GetForegroundWindow(), window);
  bool paused = false;
  HostInputPause input(base::BindRepeating(
      [](bool* state, bool value) { *state = value; }, &paused));
  auto& model = Conversation::Get();
  model.SetFocusHandler(
      base::BindRepeating(&HostInputPause::Editing, base::Unretained(&input)));
  // Deliver a stale activation while minimized so DefWindowProc cannot
  // actually give the panel focus. Restore it in the background.
  for (bool file_pending : {false, true}) {
    input.File(file_pending);
    ShowWindow(window, SW_SHOWMINNOACTIVE);
    SendMessageW(window, WM_ACTIVATE, MAKEWPARAM(WA_ACTIVE, TRUE), 0);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    EXPECT_NE(GetActiveWindow(), window);
    EXPECT_TRUE(paused);
    panel.Refresh(true);
    EXPECT_EQ(paused, file_pending);
    input.File(false);
    EXPECT_TRUE(!paused);
  }
  model.SetFocusHandler({});
}

void CheckConversationPanel(bool host) {
  HWND owner = host ? nullptr
                    : CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 20, 20,
                                    nullptr, nullptr, nullptr, nullptr);
  EXPECT_TRUE(host || owner);
  ConversationPanel panel;
  EXPECT_TRUE(panel.Create(owner, base::BindRepeating([] {})));
  HWND window = nullptr;
  EnumThreadWindows(
      GetCurrentThreadId(),
      [](HWND h, LPARAM out) -> BOOL {
        wchar_t name[64];
        int length = GetClassNameW(h, name, 64);
        if (std::wstring_view(name, length) != L"wRDConversation") {
          return TRUE;
        }
        *reinterpret_cast<HWND*>(out) = h;
        return FALSE;
      },
      reinterpret_cast<LPARAM>(&window));
  ASSERT_TRUE(window);
  SetWindowPos(window, nullptr, 0, 0, 520, 560, SWP_NOACTIVATE | SWP_NOZORDER);
  auto& model = Conversation::Get();
  model.SetSender(base::BindRepeating([](std::string) {}));
  const std::string text = host ? "来自协助方" : "来自被协助方";
  EXPECT_TRUE(!panel.visible());
  model.Incoming(1, text);
  panel.Refresh(true);
  EXPECT_TRUE(panel.visible() && GetForegroundWindow() != window);
  CheckCoveredPanel(window, panel);
  if (host) {
    CheckBackgroundActivation(window, panel);
  }
  SendMessageW(window, WM_CLOSE, 0, 0);
  EXPECT_TRUE(model.Send("已看到"));
  panel.Refresh(true);
  EXPECT_TRUE(!panel.visible());
  bool picked = false;
  auto accept = base::BindRepeating([](bool* p) { *p = true; }, &picked);
  auto id = model.StartFile(false, "运行日志.txt", 24, accept,
                            base::BindRepeating([] {}));
  panel.Refresh(true);
  EXPECT_TRUE(panel.visible() && !picked);
  ShowWindow(window, SW_SHOWMINNOACTIVE);
  EXPECT_TRUE(IsIconic(window));
  model.Incoming(2, "再来一条");
  panel.Refresh(true);
  EXPECT_TRUE(panel.visible() && !IsIconic(window));
  HWND history = GetDlgItem(window, 2311);
  auto body = [&](std::wstring_view expected) -> HWND {
    for (HWND child = nullptr;
         (child = FindWindowExW(history, child, L"EDIT", nullptr));) {
      wchar_t text[128];
      int length = GetWindowTextW(child, text, 128);
      if (std::wstring_view(text, length) == expected) {
        return child;
      }
    }
    return nullptr;
  };
  HWND incoming = body(host ? L"来自协助方" : L"来自被协助方");
  HWND outgoing = body(L"已看到");
  HWND card = body(L"运行日志.txt\r\n24 字节\r\n等待接收");
  HWND receive = GetDlgItem(history, 2314);
  LOGFONTW original{}, enlarged{};
  auto read_font = [&](LOGFONTW* metrics) {
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(card, WM_GETFONT, 0, 0));
    EXPECT_EQ(GetObjectW(font, sizeof(*metrics), metrics),
              static_cast<int>(sizeof(*metrics)));
  };
  read_font(&original);
  RECT bounds{};
  GetWindowRect(window, &bounds);
  UINT dpi = GetDpiForWindow(window);
  SendMessageW(window, WM_DPICHANGED, MAKELONG(dpi * 2, dpi * 2),
               reinterpret_cast<LPARAM>(&bounds));
  read_font(&enlarged);
  EXPECT_GT(std::abs(enlarged.lfHeight), std::abs(original.lfHeight));
  SendMessageW(window, WM_DPICHANGED, MAKELONG(dpi, dpi),
               reinterpret_cast<LPARAM>(&bounds));
  EXPECT_TRUE(incoming && outgoing && card && receive);
  CheckButtonBackground(history, receive);
  RECT left{}, right{};
  GetWindowRect(incoming, &left);
  GetWindowRect(outgoing, &right);
  EXPECT_TRUE(left.left < right.left);
  EXPECT_TRUE(l10n::SetLanguage(l10n::Language::kEnglish));
  panel.Refresh(true);
  auto save_bounds = CheckActionFits(receive, L"Save as…", card);
  auto decline_bounds =
      CheckActionFits(GetDlgItem(history, 2315), L"Decline", card);
  EXPECT_LT(save_bounds.right, decline_bounds.left);
  CheckActionsCentered(card, save_bounds, decline_bounds);

  RECT history_bounds{};
  ASSERT_TRUE(GetWindowRect(history, &history_bounds));
  const int height = history_bounds.bottom - history_bounds.top;
  ASSERT_TRUE(MoveWindow(history, 0, 0, MulDiv(200, dpi, 96), height, TRUE));
  save_bounds = CheckActionFits(receive, L"Save as…", card);
  decline_bounds = CheckActionFits(GetDlgItem(history, 2315), L"Decline", card);
  EXPECT_LT(save_bounds.bottom, decline_bounds.top);
  CheckActionsCentered(card, save_bounds, save_bounds);
  CheckActionsCentered(card, decline_bounds, decline_bounds);
  ASSERT_TRUE(MoveWindow(history, 0, 0, history_bounds.right - history_bounds.left,
                         height, TRUE));
  EXPECT_TRUE(l10n::SetLanguage(l10n::Language::kChinese));
  panel.Refresh(true);
  SendMessageW(receive, BM_CLICK, 0, 0);
  EXPECT_EQ(picked, !host);
  SendMessageW(window, WM_CLOSE, 0, 0);
  model.FileProgress(id, 12, 24, 1024);
  panel.Refresh(true);
  EXPECT_TRUE(!panel.visible());
  EXPECT_TRUE(body(L"运行日志.txt\r\n传输中 50% · 1.0 KiB/s\r\n12 B / 24 B") == card);
  EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kEnglish));
  panel.Refresh(true);
  EXPECT_TRUE(body(L"运行日志.txt\r\nTransferring 50% · 1.0 KiB/s\r\n12 B / 24 B") == card);
  if (!host) {
    const auto cancel =
        CheckActionFits(GetDlgItem(history, 2315), L"Cancel transfer", card);
    CheckActionsCentered(card, cancel, cancel);
  }
  EXPECT_TRUE(body(L"已看到") == outgoing);
  EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kChinese));
  model.FileStatus(id, remote_desktop::l10n::Id::kSavingFile,
                   Conversation::FilePhase::kSaving);
  panel.Refresh(true);
  EXPECT_TRUE(body(L"运行日志.txt\r\n24 字节\r\n正在保存…") == card);
  EXPECT_TRUE(!GetDlgItem(history, 2314) && !GetDlgItem(history, 2315));
  base::ScopedTempDir saved;
  ASSERT_TRUE(saved.CreateUniqueTempDir());
  auto path = saved.GetPath().AppendASCII("renamed.txt");
  ASSERT_TRUE(base::WriteFile(path, "test"));
  model.FileStatus(id, remote_desktop::l10n::Id::kSaved,
                   Conversation::FilePhase::kSaved, 0, path);
  panel.Refresh(true);
  EXPECT_EQ(body(L"renamed.txt\r\n24 字节\r\n已保存"), card);
  EXPECT_TRUE(!GetDlgItem(history, 2314) && !GetDlgItem(history, 2315));
  HWND reveal = GetDlgItem(history, 2316);
  ASSERT_TRUE(reveal);
  const auto reveal_bounds = CheckActionFits(reveal, L"在文件夹中显示", card);
  CheckActionsCentered(card, reveal_bounds, reveal_bounds);
  ASSERT_TRUE(base::DeleteFile(path));
  SendMessageW(reveal, BM_CLICK, 0, 0);
  panel.Refresh(true);
  EXPECT_EQ(GetDlgItem(history, 2316), reveal);
  model.RevealFile(id, [](const base::FilePath&) {
    ADD_FAILURE();
    return false;
  });
  panel.Refresh(true);
  EXPECT_FALSE(GetDlgItem(history, 2316));
  wchar_t missing[128];
  ASSERT_GT(GetWindowTextW(card, missing, std::size(missing)), 0);
  EXPECT_STREQ(missing, L"renamed.txt\r\n24 字节\r\n已保存，文件可能已移动或删除");
  EXPECT_TRUE(l10n::SetLanguage(l10n::Language::kEnglish));
  auto transfer = model.StartFile(true, {}, 0, {}, base::BindRepeating([] {}));
  model.FileName(transfer, "a", 1);
  panel.Refresh(true);
  HWND short_body = body(L"a\r\n1 byte\r\nWaiting for the recipient");
  ASSERT_TRUE(short_body);
  auto check_cancel = [&] {
    const auto cancel = CheckActionFits(GetDlgItem(history, 2315),
                                        L"Cancel transfer", short_body);
    CheckActionsCentered(short_body, cancel, cancel);
  };
  check_cancel();
  SendMessageW(window, WM_DPICHANGED, MAKELONG(dpi * 2, dpi * 2),
               reinterpret_cast<LPARAM>(&bounds));
  check_cancel();
  model.FileStatus(transfer, l10n::Id::kTransferCanceled,
                   Conversation::FilePhase::kCanceled);
  EXPECT_TRUE(l10n::SetLanguage(l10n::Language::kChinese));
  SendMessageW(window, WM_DPICHANGED, MAKELONG(dpi, dpi),
               reinterpret_cast<LPARAM>(&bounds));
  panel.Refresh(true);
  SetWindowPos(window, nullptr, 0, 0, MulDiv(520, dpi, 96),
               MulDiv(600, dpi, 96),
               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  // A saved incoming file and a canceled outgoing file precede the active row.
  auto received = model.StartFile(false, "接收文件-3.bin", 67108883, {}, {});
  panel.Refresh(true);
  HWND saved_card = body(L"接收文件-3.bin\r\n67108883 字节\r\n等待接收");
  ASSERT_TRUE(saved_card);
  model.FileStatus(received, l10n::Id::kSaved, Conversation::FilePhase::kSaved);
  auto sent = model.StartFile(true, {}, 0, {}, {});
  model.FileName(sent, "发送文件-4.bin", 67108899);
  panel.Refresh(true);
  HWND sent_card = body(L"发送文件-4.bin\r\n67108899 字节\r\n等待对方接收");
  ASSERT_TRUE(sent_card);
  model.FileStatus(sent, l10n::Id::kTransferCanceled,
                   Conversation::FilePhase::kCanceled);
  CheckHistoryRepaint(panel, history, saved_card, sent_card);
  CheckHistoryScrolling(history, sent_card);
  model.SetSender({});
  std::fprintf(stderr,
               "PASS Windows conversation reveal, input, geometry and file "
               "card repaint\n");
  if (owner) {
    DestroyWindow(owner);
  }
}
void CheckFilePromptLanguage(const base::FilePath& profile, bool wait_visible) {
  std::fprintf(stderr, "Checking file picker cancellation (wait_visible=%d)\n",
               wait_visible);
  const auto pref = profile.AppendASCII("wRD").AppendASCII("settings.json");
  EXPECT_TRUE(l10n::SetLanguage(l10n::Language::kChinese));
  EXPECT_TRUE(
      base::WriteFile(pref, R"({"schemaVersion":1,"language":"en-US"})"));
  auto dialog = MakeUploadDialog();
  dialog->Show(false, "a.txt", 1,
               base::BindOnce([](base::FilePath) { EXPECT_TRUE(false); }),
               base::BindOnce([] { EXPECT_TRUE(false); }));
  HWND owner = nullptr;
  Until([&] {
    owner = FindWindowW(L"wRDFileUpload", L"wRD · Receive file");
    DWORD pid = 0;
    return owner && GetWindowThreadProcessId(owner, &pid) &&
           pid == GetCurrentProcessId();
  });
  EXPECT_TRUE(
      base::WriteFile(pref, R"({"schemaVersion":1,"language":"zh-CN"})"));
  EXPECT_TRUE(PostMessageW(owner, WM_COMMAND, IDOK, 0));
  HWND chooser = nullptr;
  Until([&] {
    chooser = FindWindowW(L"#32770", L"接收文件 · 请选择一个新文件名");
    return chooser && GetWindow(chooser, GW_OWNER) == owner &&
           (!wait_visible || IsWindowVisible(chooser));
  });
  dialog.reset();
  EXPECT_TRUE(!IsWindow(chooser));
  EXPECT_TRUE(!IsWindow(owner));
  base::RunLoop().RunUntilIdle();
  std::fprintf(stderr, "PASS Windows file picker language and cancellation\n");
}

void CheckPanelPickerCancellation() {
  std::fprintf(stderr, "Checking conversation file picker cancellation\n");
  auto& model = Conversation::Get();
  model.SetSender(base::BindRepeating([](std::string) {}));
  auto dialog = MakeUploadDialog();
  dialog->Show(true, {}, 0,
               base::BindOnce([](base::FilePath) { EXPECT_TRUE(false); }),
               base::BindOnce([] { EXPECT_TRUE(false); }));
  HWND owner = nullptr;
  HWND chooser = nullptr;
  Until([&] {
    owner = FindWindowW(L"wRDFileUpload", L"wRD · 发送文件");
    DWORD pid = 0;
    if (!owner || !GetWindowThreadProcessId(owner, &pid) ||
        pid != GetCurrentProcessId()) {
      return false;
    }
    chooser = FindWindowW(L"#32770", L"选择要发送的单个文件");
    return chooser && GetWindow(chooser, GW_OWNER) == owner &&
           IsWindowVisible(chooser);
  });
  EXPECT_TRUE(!IsWindowVisible(owner));
  dialog.reset();
  EXPECT_TRUE(!IsWindow(chooser));
  EXPECT_TRUE(!IsWindow(owner));
  model.SetSender({});
  base::RunLoop().RunUntilIdle();
  std::fprintf(stderr, "PASS Windows conversation file picker cancellation\n");
}
}  // namespace

TEST(WindowsUploadTest, ConsentAndAtomicTransfer) {
  base::AtExitManager at_exit;
  base::ScopedTempDir profile;
  ASSERT_TRUE(profile.CreateUniqueTempDir());
  ASSERT_TRUE(
      base::PathService::Override(base::DIR_LOCAL_APP_DATA, profile.GetPath()));
  EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kChinese));
  EXPECT_TRUE(remote_desktop::InitializeSessionIcu());
  base::SingleThreadTaskExecutor tasks;
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("UploadTest");
  remote_desktop::HostSessionFiles::Configure(
      base::SingleThreadTaskRunner::GetCurrentDefault(), {});
  INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
  EXPECT_TRUE(InitCommonControlsEx(&controls));
  CheckFilePromptLanguage(profile.GetPath(), false);
  CheckFilePromptLanguage(profile.GetPath(), true);
  CheckConversationPanel(false);
  CheckConversationPanel(true);
  CheckPanelPickerCancellation();
  for (bool from_host : {false, true}) {
    for (auto test :
         {Case::kSuccess, Case::kEmpty, Case::kReject, Case::kCancel,
          Case::kWithdraw, Case::kDisconnect, Case::kDisconnectDuringWrite,
          Case::kCollision, Case::kEarlyData}) {
      SCOPED_TRACE(static_cast<int>(test));
      SCOPED_TRACE(from_host);
      CheckTransfer(test, from_host);
    }
  }
  for (const char* invalid : {"../test", "C:bad", "NUL", "a/b", "..", "a."}) {
    EXPECT_TRUE(!remote_desktop::ValidUploadName(invalid));
  }
  base::ThreadPoolInstance::Get()->Shutdown();
  std::puts(
      "PASS both directions: local selection, zero pre-consent bytes, "
      "progress, receipts, cancellation, disconnect and atomic save");
}
