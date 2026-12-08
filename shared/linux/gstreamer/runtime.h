#pragma once
namespace remote_desktop {
// Initialize the optional GStreamer runtime once and check the owning plugin.
bool HasGStreamerElement(const char* factory, const char* plugin);
}  // namespace remote_desktop
