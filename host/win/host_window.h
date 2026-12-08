#pragma once

#include "base/task/sequenced_task_runner.h"

namespace remote_desktop {
class ConversationPanel;
// Reads one local parent-window command. Closing the private pipe ends the
// session as before. File paths and payloads never traverse this pipe.
bool PollHostWindow(base::SequencedTaskRunner* network,
                    ConversationPanel& panel);
}  // namespace remote_desktop
