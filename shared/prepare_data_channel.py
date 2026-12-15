"""Keep WebRTC channel events ordered across observer registration and Start."""
from pathlib import Path
import sys

source, output = map(Path, sys.argv[1:])
text = source.read_text(encoding="utf-8")


def replace_once(old, new):
    global text
    if text.count(old) != 1:
        raise ValueError("Review upstream WebrtcDataStreamAdapter: " + old)
    text = text.replace(old, new)


# M138 assumes a newly observed channel is still connecting. SCTP can already
# be open and deliver queued data synchronously from RegisterObserver without
# replaying the state change. M159 already reconciles the state here.
connecting = "  DCHECK_EQ(channel_->state(), webrtc::DataChannelInterface::kConnecting);"
if connecting in text:
    replace_once("  channel_->RegisterObserver(this);\n" + connecting,
                 """  channel_->RegisterObserver(this);
  OnStateChange();""")
elif "  channel_->RegisterObserver(this);\n  if (channel_->state() !=" not in text:
    raise ValueError("Review upstream WebRTC observer registration")

# The observer and the initial state check may both see kOpen. Only the
# first transition may schedule an open, which must precede queued messages.
replace_once("      DCHECK(state_ == State::CONNECTING);", """      if (state_ != State::CONNECTING)
        break;""")

# A channel can also close while its owner is negotiating capabilities.
# Defer notification until a handler exists, even if the task queue drains.
replace_once("""    case webrtc::DataChannelInterface::kConnecting:
    case webrtc::DataChannelInterface::kClosed:""",
             "    case webrtc::DataChannelInterface::kConnecting:")
replace_once("    case webrtc::DataChannelInterface::kClosing:", """    case webrtc::DataChannelInterface::kClosing:
    case webrtc::DataChannelInterface::kClosed:""")
replace_once("        pending_open_callback_.Reset();", """        pending_open_callback_.Reset();
        if (!event_handler_)
          break;""")
replace_once("  event_handler_ = event_handler;", """  event_handler_ = event_handler;
  if (state_ == State::CLOSED) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&WebrtcDataStreamAdapter::InvokeClosedEvent,
                                  weak_ptr_factory_.GetWeakPtr()));
    return;
  }""")
output.write_text(text, encoding="utf-8")
