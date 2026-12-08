#include "remote_desktop/app/l10n/language.h"
#include "base/path_service.h"
#include "base/base_paths_win.h"
#include <array>
#include <cstdio>
#include <memory>
#include <utility>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/files/file_util.h"
#include "base/files/file_enumerator.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/numerics/safe_conversions.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/timer/timer.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/host/session_files.h"
#include "remote_desktop/shared/upload.pb.h"
#include "remote_desktop/shared/upload.h"
#include "remote_desktop/shared/win/conversation_panel.h"
#include "remoting/base/compound_buffer.h"

namespace {
using namespace remote_desktop;
void Until(auto predicate) {
  const auto deadline = base::TimeTicks::Now() + base::Seconds(10);
  while (!predicate()) {
    CHECK_LT(base::TimeTicks::Now(), deadline);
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
  Pipe(std::shared_ptr<Link> link, int side) : link_(std::move(link)), side_(side) {}
  ~Pipe() override { link_->endpoints[side_] = nullptr; }
  void Start(EventHandler* handler) override {
    link_->endpoints[side_] = handler;
    handler->OnMessagePipeOpen();
  }
  void Send(google::protobuf::MessageLite* message, base::OnceClosure done) override {
    auto& packet = *static_cast<UploadPacket*>(message);
    link_->payload_bytes += packet.file().data().data().size();
    link_->receipts += packet.file().has_success();
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce([](std::shared_ptr<Link> link, int dest, std::string bytes) {
          if (auto* endpoint = link->endpoints[dest]) {
            auto buffer = std::make_unique<remoting::CompoundBuffer>();
            buffer->AppendCopyOf(bytes.data(), base::checked_cast<int>(bytes.size()));
            buffer->Lock();
            endpoint->OnMessageReceived(std::move(buffer));
          }
        }, link_, 1 - side_, packet.SerializeAsString()));
    if (done)
      std::move(done).Run();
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
  void Show(bool, std::string name, uint64_t size, Picked picked,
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
    if (bytes && prompt_->disconnect)
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, std::move(prompt_->disconnect));
  }
 private:
  raw_ptr<Prompt> prompt_;
};
auto Dialogs(Prompt& prompt) {
  return base::BindRepeating([](Prompt* p) -> std::unique_ptr<UploadDialog> {
    return std::make_unique<Dialog>(p);
  }, &prompt);
}
enum class Case { kSuccess, kEmpty, kReject, kCancel, kWithdraw, kDisconnect,
                  kDisconnectDuringWrite, kCollision, kEarlyData };
void Test(Case test, bool from_host) {
  base::ScopedTempDir dir;
  CHECK(dir.CreateUniqueTempDir());
  const auto source = dir.GetPath().Append(L"资料.bin");
  const auto dest = dir.GetPath().Append(L"接收.bin");
  std::string bytes(test == Case::kEmpty ? 0 : 3 * kUploadChunk + 7, 'x');
  for (size_t i = 0; i < bytes.size(); ++i)
    bytes[i] = static_cast<char>(i);
  CHECK(base::WriteFile(source, bytes));
  Prompt sender_ui, receiver_ui;
  bool paused = false;
  auto pause = base::BindRepeating([](bool* p, bool b) { *p = b; }, &paused);
  Upload viewer(!from_host, {}, Dialogs(from_host ? receiver_ui : sender_ui));
  auto link = std::make_shared<Link>();
  int opens = 0;
  HostSessionFiles::OpenChannel open;
  if (from_host) {
    open = base::BindRepeating([](std::shared_ptr<Link> transport, int* count)
                                  -> std::unique_ptr<UploadPipe> {
      ++*count;
      return std::make_unique<Pipe>(transport, 0);
    }, link, &opens);
  }
  HostSessionFiles host(pause, std::move(open), Dialogs(from_host ? sender_ui : receiver_ui));
  if (from_host) {
    viewer.Attach(std::make_unique<Pipe>(link, 1));
    HostSessionFiles::SendFromHostWindow();
    HostSessionFiles::SendFromHostWindow();
    CHECK_EQ(opens, 1);
    CHECK(paused);
  } else {
    HostSessionFiles::SendFromHostWindow();
    host.Receive(kUploadCapability, std::make_unique<Pipe>(link, 1));
    viewer.Attach(std::make_unique<Pipe>(link, 0));
  }
  Until([&] { return !!sender_ui.selected; });
  std::move(sender_ui.selected).Run(source);
  Until([&] { return !!receiver_ui.selected; });
  CHECK_EQ(paused, !from_host);
  CHECK(receiver_ui.name == "资料.bin" && receiver_ui.size == bytes.size());
  CHECK_EQ(link->payload_bytes, 0u);
  CHECK(!base::PathExists(dest));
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
    buffer->AppendCopyOf(serialized.data(), base::checked_cast<int>(serialized.size()));
    buffer->Lock();
    link->endpoints[1]->OnMessageReceived(std::move(buffer));
  } else {
    receiver_ui.stop_after_chunk = test == Case::kCancel;
    if (test == Case::kDisconnectDuringWrite) {
      receiver_ui.disconnect = base::BindOnce([](std::shared_ptr<Link> link) {
        link->endpoints[1]->OnMessagePipeClosed();
        link->endpoints[0]->OnMessagePipeClosed();
      }, link);
    }
    if (test == Case::kCollision)
      CHECK(base::WriteFile(dest, "original"));
    std::move(receiver_ui.selected).Run(dest);
  }
  Until([&] { return !viewer.active() && !receiver_ui.cancel && !sender_ui.cancel; });
  CHECK(!paused);
  base::ThreadPoolInstance::Get()->FlushForTesting();
  std::string saved;
  if (test == Case::kSuccess || test == Case::kEmpty) {
    CHECK(base::ReadFileToString(dest, &saved) && saved == bytes);
    CHECK_EQ(link->receipts, 1u);
    CHECK_EQ(sender_ui.progress, bytes.size());
    CHECK_EQ(receiver_ui.progress, bytes.size());
  } else if (test == Case::kCollision) {
    CHECK(base::ReadFileToString(dest, &saved) && saved == "original");
    CHECK_EQ(link->receipts, 0u);
  } else {
    CHECK(!base::PathExists(dest));
    CHECK_EQ(link->receipts, 0u);
    if (test != Case::kCancel && test != Case::kDisconnectDuringWrite)
      CHECK_EQ(link->payload_bytes, 0u);
  }
  base::FileEnumerator parts(dir.GetPath(), false, base::FileEnumerator::FILES, L"*.part");
  CHECK(parts.Next().empty());
  if (from_host && test == Case::kReject) {
    // Retry on the same negotiated peer and Viewer after declining the first
    // offer. Only the per-file channel is reopened.
    viewer.Attach(std::make_unique<Pipe>(link, 1));
    HostSessionFiles::SendFromHostWindow();
    CHECK_EQ(opens, 2);
    Until([&] { return !!sender_ui.selected; });
    std::move(sender_ui.selected).Run(source);
    Until([&] { return !!receiver_ui.selected; });
    CHECK_EQ(link->payload_bytes, 0u);
    std::move(receiver_ui.selected).Run(dest);
    Until([&] { return !viewer.active() && !sender_ui.cancel; });
    CHECK_EQ(link->receipts, 1u);
    CHECK(base::ReadFileToString(dest, &saved) && saved == bytes);
  }
}
// Exercise the real controls in a hidden window on this thread. No input is
// sent to another window or to the operating system's file picker.
RECT CheckActionFits(HWND button, const wchar_t* caption, HWND body) {
  CHECK(button);
  wchar_t text[64];
  const int count = GetWindowTextW(button, text, 64);
  CHECK(std::wstring_view(text, count) == caption);
  HDC dc = GetDC(button);
  auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(button, WM_GETFONT, 0, 0)));
  SIZE ink{};
  CHECK(GetTextExtentPoint32W(dc, text, count, &ink));
  SelectObject(dc, old);
  ReleaseDC(button, dc);
  RECT bounds{}, content{};
  GetWindowRect(button, &bounds);
  GetWindowRect(body, &content);
  CHECK_GE(bounds.right - bounds.left, ink.cx + MulDiv(16, GetDpiForWindow(button), 96));
  CHECK_LE(bounds.right, content.right + 1);
  return bounds;
}

void CheckConversationPanel(bool host) {
  HWND owner = host ? nullptr
                    : CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 20, 20,
                                    nullptr, nullptr, nullptr, nullptr);
  CHECK(host || owner);
  ConversationPanel panel;
  CHECK(panel.Create(owner, base::BindRepeating([] {})));
  HWND window = nullptr;
  EnumThreadWindows(
      GetCurrentThreadId(),
      [](HWND h, LPARAM out) -> BOOL {
        wchar_t name[64];
        int length = GetClassNameW(h, name, 64);
        if (std::wstring_view(name, length) != L"wRDConversation")
          return TRUE;
        *reinterpret_cast<HWND*>(out) = h;
        return FALSE;
      },
      reinterpret_cast<LPARAM>(&window));
  CHECK(window);
  SetWindowPos(window, nullptr, 0, 0, 520, 560, SWP_NOACTIVATE | SWP_NOZORDER);
  auto& model = Conversation::Get();
  model.SetSender(base::BindRepeating([](std::string) {}));
  const std::string text = host ? "来自协助方" : "来自被协助方";
  CHECK(!panel.visible());
  model.Incoming(1, text);
  panel.Refresh(true);
  CHECK(panel.visible() && GetForegroundWindow() != window);
  SendMessageW(window, WM_CLOSE, 0, 0);
  CHECK(model.Send("已看到"));
  panel.Refresh(true);
  CHECK(!panel.visible());
  bool picked = false;
  auto accept = base::BindRepeating([](bool* p) { *p = true; }, &picked);
  auto id = model.StartFile(false, "运行日志.txt", 24, accept,
                            base::BindRepeating([] {}));
  panel.Refresh(true);
  CHECK(panel.visible() && !picked);
  ShowWindow(window, SW_SHOWMINNOACTIVE);
  CHECK(IsIconic(window));
  model.Incoming(2, "再来一条");
  panel.Refresh(true);
  CHECK(panel.visible() && !IsIconic(window));
  HWND history = GetDlgItem(window, 2311);
  auto body = [&](std::wstring_view expected) -> HWND {
    for (HWND child = nullptr;
         (child = FindWindowExW(history, child, L"EDIT", nullptr));) {
      wchar_t text[128];
      int length = GetWindowTextW(child, text, 128);
      if (std::wstring_view(text, length) == expected)
        return child;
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
    CHECK_EQ(GetObjectW(font, sizeof(*metrics), metrics),
             static_cast<int>(sizeof(*metrics)));
  };
  read_font(&original);
  RECT bounds{};
  GetWindowRect(window, &bounds);
  UINT dpi = GetDpiForWindow(window);
  SendMessageW(window, WM_DPICHANGED, MAKELONG(dpi * 2, dpi * 2),
               reinterpret_cast<LPARAM>(&bounds));
  read_font(&enlarged);
  CHECK_GT(std::abs(enlarged.lfHeight), std::abs(original.lfHeight));
  SendMessageW(window, WM_DPICHANGED, MAKELONG(dpi, dpi),
               reinterpret_cast<LPARAM>(&bounds));
  CHECK(incoming && outgoing && card && receive);
  RECT left{}, right{};
  GetWindowRect(incoming, &left);
  GetWindowRect(outgoing, &right);
  CHECK(left.left < right.left);
  CHECK(l10n::SetLanguage(l10n::Language::kEnglish));
  panel.Refresh(true);
  auto save_bounds = CheckActionFits(receive, L"Save as…", card);
  auto decline_bounds = CheckActionFits(GetDlgItem(history, 2315), L"Decline", card);
  CHECK_LT(save_bounds.right, decline_bounds.left);
  CHECK(l10n::SetLanguage(l10n::Language::kChinese));
  panel.Refresh(true);
  SendMessageW(receive, BM_CLICK, 0, 0);
  CHECK_EQ(picked, !host);
  SendMessageW(window, WM_CLOSE, 0, 0);
  model.FileStatus(id, {remote_desktop::l10n::Id::kByteCount, "50%  12 / 24"},
                   Conversation::FilePhase::kTransferring);
  panel.Refresh(true);
  CHECK(!panel.visible());
  CHECK(body(L"运行日志.txt\r\n24 字节\r\n50%  12 / 24 字节") == card);
  CHECK(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kEnglish));
  panel.Refresh(true);
  CHECK(body(L"运行日志.txt\r\n24 bytes\r\n50%  12 / 24 bytes") == card);
  CHECK(body(L"已看到") == outgoing);
  CHECK(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kChinese));
  model.FileStatus(id, remote_desktop::l10n::Id::kSaved,
                   Conversation::FilePhase::kSaved);
  panel.Refresh(true);
  wchar_t saved[128];
  int length = GetWindowTextW(card, saved, 128);
  CHECK(std::wstring_view(saved, length) == L"运行日志.txt\r\n24 字节\r\n已保存");
  CHECK(!GetDlgItem(history, 2314) && !GetDlgItem(history, 2315));
  CHECK(l10n::SetLanguage(l10n::Language::kEnglish));
  auto transfer = model.StartFile(true, {}, 0, {}, base::BindRepeating([] {}));
  model.FileName(transfer, "a", 1);
  panel.Refresh(true);
  HWND short_body = body(L"a\r\n1 byte\r\nWaiting for the recipient");
  CHECK(short_body);
  CheckActionFits(GetDlgItem(history, 2315), L"Cancel transfer", short_body);
  SendMessageW(window, WM_DPICHANGED, MAKELONG(dpi * 2, dpi * 2), reinterpret_cast<LPARAM>(&bounds));
  CheckActionFits(GetDlgItem(history, 2315), L"Cancel transfer", short_body);
  model.FileStatus(transfer, l10n::Id::kTransferCanceled, Conversation::FilePhase::kCanceled);
  CHECK(l10n::SetLanguage(l10n::Language::kChinese));
  model.SetSender({});
  std::fprintf(stderr, "PASS Windows conversation input, geometry and file card\n");
  if (owner)
    DestroyWindow(owner);
}
void CheckFilePromptLanguage(const base::FilePath& profile) {
  const auto pref = profile.AppendASCII("wRD").AppendASCII("language");
  CHECK(l10n::SetLanguage(l10n::Language::kChinese));
  CHECK(base::WriteFile(pref, "en-US"));
  auto dialog = MakeUploadDialog();
  dialog->Show(false, "a.txt", 1, base::BindOnce([](base::FilePath) { CHECK(false); }),
               base::BindOnce([] {}));
  HWND owner = nullptr;
  Until([&] {
    owner = FindWindowW(L"wRDFileUpload", L"wRD · Receive file");
    DWORD pid = 0;
    return owner && GetWindowThreadProcessId(owner, &pid) && pid == GetCurrentProcessId();
  });
  CHECK(base::WriteFile(pref, "zh-CN"));
  PostMessageW(owner, WM_COMMAND, IDOK, 0);
  Until([&] {
    HWND chooser = FindWindowW(L"#32770", L"接收文件 · 请选择一个新文件名");
    return chooser && GetWindow(chooser, GW_OWNER) == owner;
  });
  // Destruction closes the picker without selecting any file.
}
}  // namespace

int main() {
  base::AtExitManager at_exit;
  base::ScopedTempDir profile;
  CHECK(profile.CreateUniqueTempDir());
  CHECK(base::PathService::Override(base::DIR_LOCAL_APP_DATA, profile.GetPath()));
  CHECK(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kChinese));
  CHECK(remote_desktop::InitializeSessionIcu());
  base::SingleThreadTaskExecutor tasks;
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("UploadTest");
  remote_desktop::HostSessionFiles::Configure(base::SingleThreadTaskRunner::GetCurrentDefault(), {});
  CheckFilePromptLanguage(profile.GetPath());
  CheckConversationPanel(false);
  CheckConversationPanel(true);
  for (bool from_host : {false, true}) {
    for (auto test : {Case::kSuccess, Case::kEmpty, Case::kReject, Case::kCancel,
                      Case::kWithdraw, Case::kDisconnect, Case::kDisconnectDuringWrite,
                      Case::kCollision, Case::kEarlyData})
      Test(test, from_host);
  }
  for (const char* invalid : {"../test", "C:bad", "NUL", "a/b", "..", "a."})
    CHECK(!remote_desktop::ValidUploadName(invalid));
  base::ThreadPoolInstance::Get()->Shutdown();
  std::puts("PASS both directions: local selection, zero pre-consent bytes, progress, receipts, cancellation, disconnect and atomic save");
}
