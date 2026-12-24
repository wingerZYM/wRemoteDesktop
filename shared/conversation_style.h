#pragma once

#include <iterator>
#include <string_view>

#include "remote_desktop/shared/conversation.h"

namespace remote_desktop {

struct ConversationColors {
  uint32_t foreground;
  uint32_t background;
};

inline ConversationColors BubbleColors(bool outgoing, bool dark) {
  if (outgoing)
    return dark ? ConversationColors{0xe3f6ee, 0x25413b}
                : ConversationColors{0x173c36, 0xe2f3ef};
  return dark ? ConversationColors{0xedf4f2, 0x32413f}
              : ConversationColors{0x142e30, 0xffffff};
}

// History is append-only except for eviction at the 128-entry limit. An
// active file can survive eviction even when messages after it are removed.
// Match native rows by sequence so receipts, progress and unrelated messages
// never replace the controls for a file the user is interacting with.
template <class Remove, class Update>
void SyncConversationRows(const Conversation::View& previous,
                          const Conversation::View& current,
                          Remove remove,
                          Update update) {
  auto old = previous.entries.begin();
  std::string_view previous_date;
  for (const auto& entry : current.entries) {
    while (old != previous.entries.end() && old->sequence < entry.sequence)
      remove((old++)->sequence);
    const bool added =
        old == previous.entries.end() || old->sequence != entry.sequence;
    const bool file = entry.kind == Conversation::Kind::kFile;
    const bool active = file && entry.id == current.file_id;
    const bool accept = active && current.can_accept;
    const bool cancel = active && current.can_cancel;
    const bool day = entry.date != previous_date;
    bool changed = added;
    if (!added) {
      const bool was_active = file && old->id == previous.file_id;
      const bool had_day =
          old == previous.entries.begin() || std::prev(old)->date != entry.date;
      changed = previous.language != current.language ||
                old->size != entry.size || old->text != entry.text ||
                old->status != entry.status ||
                old->can_reveal != entry.can_reveal ||
                old->file_phase != entry.file_phase ||
                old->progress_percent != entry.progress_percent || day != had_day ||
                (day && previous.today != current.today) ||
                accept != (was_active && previous.can_accept) ||
                cancel != (was_active && previous.can_cancel);
      ++old;
    }
    if (changed)
      update(entry, added, day, accept, cancel);
    previous_date = entry.date;
  }
  while (old != previous.entries.end())
    remove((old++)->sequence);
}
}  // namespace remote_desktop
