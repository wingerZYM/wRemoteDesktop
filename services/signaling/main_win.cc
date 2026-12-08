#include <winsock2.h>
#include <windows.h>
#include <wincrypt.h>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "remote_desktop/services/signaling/service_platform.h"
#include "remote_desktop/shared/product_version.h"

namespace {
HANDLE stopped;
BOOL WINAPI OnStop(DWORD reason) {
  if (reason == CTRL_C_EVENT || reason == CTRL_BREAK_EVENT || reason == CTRL_CLOSE_EVENT) {
    SetEvent(stopped);
    return TRUE;
  }
  return FALSE;
}

}  // namespace

namespace remote_desktop {
base::File LockStateDirectory(const base::FilePath& dir) {
  return base::File(dir.AppendASCII("signaling.lock"), base::File::FLAG_OPEN_ALWAYS |
                    base::File::FLAG_WRITE | base::File::FLAG_WIN_EXCLUSIVE_WRITE);
}

bool ReadPrivateState(const base::FilePath& path, std::string& data) {
  std::string bytes;
  if (!base::ReadFileToStringWithMaxSize(path, &bytes, 16384))
    return false;
  DATA_BLOB in{static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE*>(bytes.data())};
  DATA_BLOB out{};
  if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
    return false;
  data.assign(reinterpret_cast<char*>(out.pbData), out.cbData);
  SecureZeroMemory(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return true;
}

bool WritePrivateState(const base::FilePath& path, std::string_view data) {
  DATA_BLOB in{static_cast<DWORD>(data.size()),
               reinterpret_cast<BYTE*>(const_cast<char*>(data.data()))};
  DATA_BLOB out{};
  if (!CryptProtectData(&in, L"Remote Desktop signaling", nullptr, nullptr, nullptr,
                        CRYPTPROTECT_UI_FORBIDDEN, &out))
    return false;
  bool saved = base::ImportantFileWriter::WriteFileAtomically(path,
      std::string_view(reinterpret_cast<const char*>(out.pbData), out.cbData));
  LocalFree(out.pbData);
  return saved;
}

void WaitForStop() {
  WaitForSingleObject(stopped, INFINITE);
}
}  // namespace remote_desktop

int main(int argc, char** argv) {
  if (remote_desktop::IsVersionQuery(argc, argv))
    return remote_desktop::PrintProductVersion();
  base::AtExitManager exit;
  base::CommandLine::Init(0, nullptr);
  WSADATA data{};
  if (WSAStartup(MAKEWORD(2, 2), &data))
    return 1;
  stopped = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  int result = stopped && SetConsoleCtrlHandler(OnStop, TRUE) ? remote_desktop::RunSignalingService() : 1;
  SetConsoleCtrlHandler(OnStop, FALSE);
  if (stopped)
    CloseHandle(stopped);
  WSACleanup();
  return result;
}
