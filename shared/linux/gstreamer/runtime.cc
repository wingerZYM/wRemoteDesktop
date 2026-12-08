#include "remote_desktop/shared/linux/gstreamer/runtime.h"

#include <gst/gst.h>

#include "remote_desktop/shared/linux/gstreamer/gst_stubs.h"

namespace remote_desktop {
namespace {
// The Chromium POSIX stubs load the optional libraries once. Encoder and
// decoder calls use their SDK types, with the ABI boundary confined to the
// stubs.
bool InitializeGStreamer() {
  using namespace remote_desktop_shared_linux_gstreamer;
  static const bool ready = InitializeStubs({
                                {kModuleGstcore, {"libgstreamer-1.0.so.0"}},
                                {kModuleGstvideo, {"libgstvideo-1.0.so.0"}},
                                {kModuleGstapp, {"libgstapp-1.0.so.0"}},
                            }) &&
                            gst_init_check(nullptr, nullptr, nullptr);
  return ready;
}

}  // namespace
bool HasGStreamerElement(const char* factory, const char* plugin) {
  if (!InitializeGStreamer()) {
    return false;
  }
  auto* element = gst_element_factory_find(factory);
  if (!element) {
    return false;
  }
  bool matches = g_strcmp0(gst_plugin_feature_get_plugin_name(
                               reinterpret_cast<GstPluginFeature*>(element)),
                           plugin) == 0;
  g_object_unref(element);
  return matches;
}
}  // namespace remote_desktop
