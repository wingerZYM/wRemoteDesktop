// Driven by verify_preferences_storage.py in a private XDG config directory.
// Each peer holds the real editor and its initial snapshot across save
// attempts.
#include <signal.h>

#include <iostream>
#include <string>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/command_line.h"
#include "base/files/file_util.h"
#include "remote_desktop/app/settings/editor.h"

namespace {
using namespace remote_desktop::prefs;

int Selected(const Editor& editor, Field field) {
  for (const auto& row : editor.Rows()) {
    if (row.field == field) {
      return row.selected;
    }
  }
  return -1;
}

void CheckRestricted(const Snapshot& snapshot) {
  CHECK(!snapshot.values.send_text() && !snapshot.values.receive_text());
  CHECK(!snapshot.values[kFiles]);
}
}  // namespace

int main(int argc, char** argv) {
  using namespace remote_desktop::prefs;
  using remote_desktop::l10n::Tr;
  base::AtExitManager at_exit;
  base::CommandLine::Init(argc, argv);
  base::FilePath root;
  CHECK(base::GetCurrentDirectory(&root));
  CHECK(root.AppendASCII("wRD") == Directory());
  CHECK(base::PathExists(root.AppendASCII("wrd-editor-fixture")));
  // The parent can temporarily set RLIMIT_FSIZE to force a short write.
  signal(SIGXFSZ, SIG_IGN);
  Editor editor;
  auto snapshot = Read();
  if (snapshot.result != Result::kOk) {
    CHECK(!editor.writable() && !editor.dirty());
    CheckRestricted(snapshot);
    std::cout << "restricted" << std::endl;
    return 0;
  }
  const auto& command = *base::CommandLine::ForCurrentProcess();
  const bool mute = command.HasSwitch("mute");
  const Field field = mute ? kPlayback : kReminder;
  const int choice = command.HasSwitch("long") ? 2 : 0;
  for (const auto& row : editor.Rows()) {
    if (row.field == field) {
      editor.Choose(row, choice);
    }
  }
  CHECK(editor.dirty() && Selected(editor, field) == choice);
  std::cout << "ready" << std::endl;
  std::string action;
  while (std::getline(std::cin, action)) {
    CHECK(action == "save");
    if (editor.SaveDraft()) {
      std::cout << "saved" << std::endl;
      return 0;
    }
    CHECK(editor.dirty() && Selected(editor, field) == choice);
    snapshot = Read();
    if (snapshot.result != Result::kOk) {
      CheckRestricted(snapshot);
    }
    const auto hint = editor.Hint();
    if (hint == Tr(Id::kPrefLocked)) {
      std::cout << "busy" << std::endl;
    } else if (hint == Tr(Id::kPrefConflict)) {
      std::cout << "conflict" << std::endl;
    } else if (hint == Tr(Id::kPrefInvalid)) {
      std::cout << "invalid" << std::endl;
    } else {
      CHECK(hint == Tr(Id::kPrefFailed));
      std::cout << "io" << std::endl;
    }
  }
}
