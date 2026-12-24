#pragma once
#include "build/build_config.h"
#include "remote_desktop/app/support/support.h"
#if BUILDFLAG(IS_WIN)
#include <windows.h>
namespace remote_desktop::support {
void ShowWinSettings(HWND owner);
bool DispatchWinSettingsMessage(MSG* message);
void AppendWinMenu(HMENU menu);
void RefreshWinMenu(HMENU menu);
bool HandleWinCommand(HWND owner, unsigned command);
void CloseWinWindows(HWND owner);
}  // namespace remote_desktop::support
#elif BUILDFLAG(IS_LINUX)
#include <gtk/gtk.h>
namespace remote_desktop::support {
void ShowGtkSettings(GtkWindow* owner);
void AppendGtkMenu(GtkMenuShell* menu, GtkWindow* owner);
GtkWidget* GtkMenu(GtkWindow* owner);
void ShowGtkWindow(GtkWindow* owner, Page page);
}  // namespace remote_desktop::support
#elif BUILDFLAG(IS_MAC)
#ifdef __OBJC__
#import <AppKit/AppKit.h>
namespace remote_desktop::support {
void InstallMacMenus(NSMenu* menu);
void ShowMacSettings();
void ShowMacWindow(Page page);
}  // namespace remote_desktop::support
#endif
#endif
