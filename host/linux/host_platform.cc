#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/host/linux/host_platform.h"

#include <gtk/gtk.h>
#include <gdk/gdkwayland.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(WRD_LINUX_HARDWARE_ENCODING)
#include "remote_desktop/host/codec/encoder.h"
#endif

#include "base/files/scoped_file.h"
#include "base/no_destructor.h"
#include "base/posix/eintr_wrapper.h"

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/linux_util.h"
#include "base/timer/timer.h"
#include "remote_desktop/host/consent_dialog.h"
#include "remote_desktop/host/linux/sharing_ui.h"
#include "remote_desktop/host/linux/wayland_portal.h"
#include "remote_desktop/host/host_platform.h"
#include "remote_desktop/shared/linux/local_action.h"
#include "remote_desktop/shared/runtime.h"
#include "remoting/host/it2me/it2me_host.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/events/platform/x11/x11_event_source.h"
#include "ui/gfx/x/connection.h"
#include "ui/gfx/x/xlib_support.h"

// Xlib defines macros such as Status and None. Include it after Chromium headers.
#include <gdk/gdkx.h>
#undef Status

namespace remote_desktop {
namespace {

bool wayland_host = false;

class LinuxShareDialog final : public ConsentDialog {
 public:
  LinuxShareDialog(ReportConsent report, WaitForConsentReceipt wait)
      : ConsentDialog(std::move(wait)), report_(std::move(report)) {}
  ~LinuxShareDialog() override { Dismiss(); }

  void Show(const std::string&, ResultCallback callback) override {
    callback_ = std::move(callback);
    dialog_ = CreateSharingPrompt(IsWaylandHost());
    g_signal_connect(
        dialog_, "response",
        G_CALLBACK(+[](GtkDialog*, gint response, LinuxShareDialog* self) {
          if (response == GTK_RESPONSE_ACCEPT) {
            auto* field = g_object_get_data(G_OBJECT(self->dialog_), "wrd-reminder");
            self->choice_ = gtk_combo_box_get_active(GTK_COMBO_BOX(field));
          }
          if (response == GTK_RESPONSE_ACCEPT && IsWaylandHost()) {
            gtk_widget_hide(self->dialog_);
            self->portal_ = std::make_unique<WaylandPortal>();
            self->portal_->Start(base::BindOnce(&LinuxShareDialog::Finish,
                                                base::Unretained(self)));
            return;
          }
          self->Finish(response == GTK_RESPONSE_ACCEPT
                           ? ConsentStatus::kAccepted
                           : ConsentStatus::kDeclined);
        }),
        this);
    gtk_widget_show_all(dialog_);
    gtk_window_present(GTK_WINDOW(dialog_));
    timer_.Start(FROM_HERE, base::Minutes(1),
                 base::BindOnce(&LinuxShareDialog::Finish, base::Unretained(this),
                                ConsentStatus::kTimeout));
    Report(ConsentStatus::kWaiting);
  }

 private:
  void Dismiss() {
    portal_.reset();
    timer_.Stop();
    if (dialog_) {
      g_signal_handlers_disconnect_by_data(dialog_, this);
      gtk_widget_destroy(dialog_);
      dialog_ = nullptr;
    }
  }
  void Report(ConsentStatus status) {
    Status(ConsentCode(status));
    report_.Run(status);
  }
  void Finish(ConsentStatus status) {
    Dismiss();
    if (status == ConsentStatus::kAccepted && !prefs::ApproveSharing(choice_))
      status = ConsentStatus::kDialogFailed;
    Report(status);
    ReturnResult(std::move(callback_), status == ConsentStatus::kAccepted
                                           ? Result::OK
                                           : Result::CANCEL);
  }
  std::unique_ptr<WaylandPortal> portal_;
  ReportConsent report_;
  ResultCallback callback_;
  int choice_ = 1;
  GtkWidget* dialog_ = nullptr;
  base::OneShotTimer timer_;
};
}  // namespace

bool IsWaylandHost() {
  return wayland_host;
}

bool OpenLinuxHostDisplay() {
  const bool wayland = HostUsesWayland();
  if (!wayland)
    x11::InitXlib();
  gdk_set_allowed_backends(wayland ? "wayland" : "x11");
  if (!gtk_init_check(nullptr, nullptr))
    return false;
  wayland_host = GDK_IS_WAYLAND_DISPLAY(gdk_display_get_default());
  if (wayland_host)
    return true;
  auto* display = gdk_x11_display_get_xdisplay(gdk_display_get_default());
  int opcode, event, error;
  return !XQueryExtension(display, "XWAYLAND", &opcode, &event, &error) &&
         XQueryExtension(display, "XTEST", &opcode, &event, &error);
}

// A second wRD session on this X server could otherwise control the local
// confirmation dialog for a new request. X releases the selection on exit.
bool ClaimLinuxHostDisplay() {
  if (IsWaylandHost()) {
    // Keep the descriptor for the process lifetime and leave the file in
    // place, so simultaneous launches all take the lock on the same inode.
    static base::NoDestructor<base::ScopedFD> lease;
    const char* runtime = g_getenv("XDG_RUNTIME_DIR");
    if (!runtime || runtime[0] != '/')
      return false;
    base::ScopedFD dir(HANDLE_EINTR(open(
        runtime, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)));
    struct stat info{};
    if (!dir.is_valid() || fstat(dir.get(), &info) != 0 ||
        info.st_uid != geteuid() || (info.st_mode & 077) != 0) {
      return false;
    }
    base::ScopedFD fd(HANDLE_EINTR(openat(
        dir.get(), "wrd-wayland-host.lock",
        O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600)));
    if (!fd.is_valid() || fstat(fd.get(), &info) != 0 ||
        !S_ISREG(info.st_mode) || info.st_uid != geteuid() ||
        (info.st_mode & 077) != 0 || HANDLE_EINTR(flock(fd.get(), LOCK_EX | LOCK_NB)) != 0) {
      return false;
    }
    *lease = std::move(fd);
    return true;
  }
  auto* display = gdk_x11_display_get_xdisplay(gdk_display_get_default());
  const Atom selection = XInternAtom(display, "_WRD_HOST_SESSION", False);
  XGrabServer(display);
  bool available = XGetSelectionOwner(display, selection) == None;
  if (available) {
    Window owner = XCreateSimpleWindow(display, XDefaultRootWindow(display), 0,
                                       0, 1, 1, 0, 0, 0);
    XSetSelectionOwner(display, selection, owner, CurrentTime);
    available = XGetSelectionOwner(display, selection) == owner;
  }
  XUngrabServer(display);
  XFlush(display);
  return available;
}

void InitializeHostPlatform() {
#if defined(WRD_LINUX_HARDWARE_ENCODING)
  InitializeLinuxVea();
#endif
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
  static constexpr uint8_t strings[] = {
#embed "zh-CN.pak"
  };
#pragma clang diagnostic pop
  ui::ResourceBundle::InitSharedInstanceWithBuffer(strings, ui::k100Percent);
  base::GetLinuxDistro();
}

LinuxHostEventSources::LinuxHostEventSources(
    scoped_refptr<remoting::AutoThreadTaskRunner> input)
    : input_(std::move(input)) {
  if (IsWaylandHost())
    return;
  ui_ = std::make_unique<ui::X11EventSource>(x11::Connection::Get());
  input_->PostTask(FROM_HERE, base::BindOnce([] {
                     new ui::X11EventSource(x11::Connection::Get());
                   }));
}

void LinuxHostEventSources::Stop() {
  if (IsWaylandHost()) {
    input_.reset();
    return;
  }
  input_->PostTask(FROM_HERE, base::BindOnce([] {
                     delete ui::X11EventSource::GetInstance();
                   }));
  input_.reset();
}

LinuxHostEventSources::~LinuxHostEventSources() = default;

std::unique_ptr<remoting::It2MeHostFactory> CreateHostFactory() {
  return std::make_unique<remoting::It2MeHostFactory>();
}

std::unique_ptr<remoting::It2MeConfirmationDialog> CreateConsentDialog(
    ReportConsent report,
    WaitForConsentReceipt wait) {
  return std::make_unique<LinuxShareDialog>(std::move(report), std::move(wait));
}
}  // namespace remote_desktop

namespace remoting {
std::unique_ptr<It2MeConfirmationDialog>
It2MeConfirmationDialogFactory::Create() {
  return remote_desktop::CreateConsentDialog(base::DoNothing(), {});
}
}  // namespace remoting
