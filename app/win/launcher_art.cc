#include <objidl.h>

#include <algorithm>

#include "remote_desktop/app/win/launcher_view.h"

// The SDK's GDI+ headers use unqualified min/max even with NOMINMAX.
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

#include "remote_desktop/app/win/app_ids.h"

namespace remote_desktop {
namespace {
using Gdiplus::Color;
using Gdiplus::Graphics;
using Gdiplus::GraphicsPath;
using Gdiplus::Pen;
using Gdiplus::SolidBrush;

struct Palette {
  COLORREF paper = RGB(255, 255, 255);
  COLORREF canvas = RGB(247, 248, 252);
  COLORREF ink = RGB(24, 32, 56);
  COLORREF muted = RGB(83, 96, 120);
  COLORREF line = RGB(220, 225, 235);
  COLORREF blue = RGB(48, 85, 184);
  COLORREF solid = RGB(45, 80, 179);
  COLORREF wash = RGB(237, 241, 255);
  COLORREF mint = RGB(229, 244, 240);
  COLORREF teal = RGB(36, 119, 106);
  COLORREF pink = RGB(255, 240, 242);
  COLORREF red = RGB(162, 46, 66);
  COLORREF inverse = RGB(255, 255, 255);
  COLORREF disabled = RGB(135, 145, 163);
  bool contrast = false;

  Palette() {
    HIGHCONTRASTW mode{sizeof(mode)};
    contrast =
        SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(mode), &mode, 0) &&
        (mode.dwFlags & HCF_HIGHCONTRASTON);
    if (contrast) {
      paper = wash = canvas = mint = pink = GetSysColor(COLOR_WINDOW);
      ink = muted = line = blue = red = teal = GetSysColor(COLOR_WINDOWTEXT);
      solid = GetSysColor(COLOR_HIGHLIGHT);
      inverse = GetSysColor(COLOR_HIGHLIGHTTEXT);
      disabled = GetSysColor(COLOR_GRAYTEXT);
    }
  }
};

Color Ink(COLORREF c, BYTE alpha = 255) {
  return Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

// All illustration coordinates are in 96-DPI units. Text and interactive
// controls still use native Windows metrics and keyboard handling.
class Art {
 public:
  Art(HDC dc, float scale) : g(dc) {
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.ScaleTransform(scale, scale);
  }

  void Box(float x,
           float y,
           float w,
           float h,
           float radius,
           COLORREF fill,
           COLORREF border = CLR_INVALID,
           float stroke = 1) {
    GraphicsPath path;
    const float d = radius * 2;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
    if (fill != CLR_INVALID) {
      SolidBrush brush(Ink(fill));
      g.FillPath(&brush, &path);
    }
    if (border != CLR_INVALID) {
      Pen pen(Ink(border), stroke);
      g.DrawPath(&pen, &path);
    }
  }

  void Line(float x,
            float y,
            float end_x,
            float end_y,
            COLORREF color,
            float thickness = 1.5f) {
    Pen pen(Ink(color), thickness);
    pen.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound,
                   Gdiplus::DashCapRound);
    g.DrawLine(&pen, x, y, end_x, end_y);
  }

  void Dot(float x, float y, float radius, COLORREF color, BYTE alpha = 255) {
    SolidBrush brush(Ink(color, alpha));
    g.FillEllipse(&brush, x - radius, y - radius, 2 * radius, 2 * radius);
  }

  void Key(float x, float y, COLORREF color) {
    Pen pen(Ink(color), 1.4f);
    g.DrawEllipse(&pen, x + 7, y + 1, 7.5f, 7.5f);
    Line(x + 8, y + 8, x + 2, y + 14, color);
    Line(x + 2, y + 14, x + 1, y + 12, color);
    Line(x + 5, y + 11, x + 4, y + 10, color);
  }

  void Shield(float x, float y, COLORREF color) {
    GraphicsPath shape;
    shape.AddLine(x + 2, y + 4, x + 8, y + 1);
    shape.AddLine(x + 8, y + 1, x + 14, y + 4);
    shape.AddBezier(x + 14, y + 4, x + 14, y + 10, x + 13, y + 12, x + 8,
                    y + 15);
    shape.AddBezier(x + 8, y + 15, x + 3, y + 12, x + 2, y + 10, x + 2, y + 4);
    Pen pen(Ink(color), 1.45f);
    g.DrawPath(&pen, &shape);
    Line(x + 5, y + 8, x + 7.5f, y + 10.5f, color);
    Line(x + 7.5f, y + 10.5f, x + 11, y + 6.5f, color);
  }

  void Monitor(float x, float y, COLORREF color) {
    Box(x, y, 16, 11, 2, CLR_INVALID, color, 1.5f);
    Line(x + 8, y + 11, x + 8, y + 15, color);
    Line(x + 4, y + 15, x + 12, y + 15, color);
  }

  void Device(float x, float y, COLORREF color, bool host, const Palette& p) {
    const auto shade = host ? RGB(213, 222, 247) : RGB(199, 226, 220);
    if (!p.contrast) {
      Box(x + 4, y + 4, 78, 46, 5, shade);
    }
    Box(x + 1, y + 1, 76, 44, 4, p.paper, color, 2);
    for (int offset : {11, 18}) {
      Line(x + 12, y + offset, x + 35, y + offset,
           p.contrast ? p.ink
           : host     ? RGB(166, 185, 230)
                      : RGB(163, 204, 194),
           3);
    }
    Line(x + 39, y + 46, x + 39, y + 52, color, 2.5f);
    Line(x + 27, y + 52, x + 50, y + 52, color, 2);
    Box(x + 62, y + 23, 27, 27, 6, p.paper, color, 2);
    if (host) {
      Shield(x + 67.5f, y + 28.5f, color);
    } else {
      const Gdiplus::PointF cursor[] = {{x + 69, y + 30},
                                        {x + 74, y + 44},
                                        {x + 76, y + 38},
                                        {x + 82, y + 35},
                                        {x + 69, y + 30}};
      Pen pen(Ink(color), 1.7f);
      pen.SetLineJoin(Gdiplus::LineJoinRound);
      g.DrawLines(&pen, cursor, ARRAYSIZE(cursor));
      Line(x + 76, y + 38, x + 81, y + 43, color, 1.7f);
    }
  }

  void Card(int left, int top, bool host, const Palette& p) {
    const auto color = host ? p.blue : p.teal;
    const auto tint = host ? p.wash : p.mint;
    Box(left + .5f, top + .5f, 365, 320, 12, p.paper, p.line);
    Box(left + 1, top + 1, 364, 107, 11, tint);
    SolidBrush wash(Ink(tint));
    g.FillRectangle(&wash, left + 1, top + 91, 364, 17);
    if (!p.contrast) {
      for (int y = 7; y < 106; y += 11) {
        for (int x = 9; x < 364; x += 11) {
          const int alpha = std::min(45, std::min(x, 365 - x) / 3);
          Dot(left + x, top + y, .85f, color, static_cast<BYTE>(alpha));
        }
      }
    }
    const int middle = top + 55;
    if (host) {
      Device(left + 84, middle - 23, color, true, p);
      Box(left + 211.5f, middle - 15.5f, 70, 31, 6, p.paper, color);
      Key(left + 221, middle - 8, color);
      for (int i = 0; i < 4; ++i) {
        Dot(left + 244 + i * 8, middle, 2, color);
      }
    } else {
      Box(left + 90, middle - 17, 55, 34, 4, p.paper, color, 2);
      Line(left + 87, middle + 20, left + 148, middle + 20, color, 4);
      Line(left + 113, middle + 5, left + 122, middle - 4, color);
      Line(left + 115, middle - 4, left + 122, middle - 4, color);
      Line(left + 122, middle - 4, left + 122, middle + 3, color);
      Device(left + 197, middle - 23, color, false, p);
    }
    const int start = host ? 167 : 151;
    for (int i = 0; i < 10; ++i) {
      Dot(left + start + i * 4, middle, 1, color, 155);
    }
  }

  Graphics g;
};

void DrawLabel(HDC dc,
               HFONT font,
               COLORREF color,
               const wchar_t* text,
               RECT r) {
  SelectObject(dc, font);
  SetTextColor(dc, color);
  SetBkMode(dc, TRANSPARENT);
  DrawTextW(dc, text, -1, &r,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}
}  // namespace

LauncherView::LauncherView() {
  Gdiplus::GdiplusStartupInput input;
  Gdiplus::GdiplusStartup(&graphics_token_, &input, nullptr);
}

LauncherView::~LauncherView() {
  if (menu_) {
    DestroyMenu(menu_);
  }
  if (graphics_token_) {
    Gdiplus::GdiplusShutdown(graphics_token_);
  }
}

void LauncherView::Paint(HDC dc) const {
  const Palette p;
  const int saved = SaveDC(dc);
  const int height = Height();
  const int footer = height - kFooter;
  const bool home = page_ == Page::kHome;
  const bool live = page_ == Page::kSharing || page_ == Page::kHelping;
  {
    Art art(dc, dpi_ / 96.f);
    art.g.Clear(Ink(p.paper));
    SolidBrush canvas(Ink(p.canvas));
    art.g.FillRectangle(&canvas, 0, kHeader, kWidth, footer - kHeader);
    art.Line(0, kHeader - .5f, kWidth, kHeader - .5f, p.line, 1);
    art.Line(0, footer - .5f, kWidth, footer - .5f, p.line, 1);
    art.Box(.5f, .5f, kWidth - 1, height - 1, 12, CLR_INVALID, p.line);
    art.Box(25, 14, 30, 30, 9, p.solid);
    art.Box(30.5f, 21.5f, 14, 10, 1.5f, CLR_INVALID, p.inverse, 1.3f);
    art.Box(35.5f, 26.5f, 14, 10, 1.5f, p.solid, p.inverse, 1.3f);
    art.Dot(state_left_ - 11, 29, 3.5f,
            live   ? p.teal
            : home ? p.muted
                   : p.blue);
    art.Shield(25, footer + 20, p.muted);
    if (home) {
      const int offset = height - kHeight;
      if (ShowNotice()) {
        art.Box(25, 74, 750, 46, 5, p.wash);
        art.Line(26, 76, 26, 118, p.blue, 3);
      }
      art.Card(25, 82 + offset, true, p);
      art.Card(409, 82 + offset, false, p);
      art.Key(47, 303 + offset, p.blue);
      const bool focus = GetFocus() == GetDlgItem(window_, IDC_INVITATION);
      const bool invalid =
          status_ == l10n::Id::kInvalidTwelveDigits && !input_focused_;
      art.Box(431.5f, 290.5f + offset, 321, 41, 8, p.canvas,
              invalid ? p.red
              : focus ? p.blue
                      : p.line,
              focus ? 2 : 1);
    } else {
      art.Box(25.5f, 82.5f, 749, footer - 108, 12, p.paper, p.line);
      art.Monitor(51, 107, is_host_ ? p.blue : p.teal);
      if (page_ == Page::kCode) {
        art.Box(50, 219, 699, 80, 12, p.wash);
        art.Dot(54, 332, 3.5f, p.blue);
      } else if (live) {
        art.Box(50.5f, 235.5f, 699, 67, 8, p.canvas, p.line);
        art.Line(52, 242, 52, 296, p.teal, 3);
      } else {
        art.Box(50, 141, 40, 40, 10, p.wash);
        art.Monitor(62, 153, p.blue);
      }
    }
  }
  SetTextCharacterExtra(dc, -Px(1));
  DrawLabel(dc, brand_.get(), p.blue, L"w", {Px(64), 0, Px(95), Px(kHeader)});
  SIZE prefix{};
  GetTextExtentPoint32W(dc, L"w", 1, &prefix);
  DrawLabel(dc, brand_.get(), p.ink, L"RemoteDesktop",
            {Px(64) + prefix.cx, 0, Px(300), Px(kHeader)});
  RestoreDC(dc, saved);
}

HBRUSH LauncherView::ControlColor(HDC dc, HWND control) const {
  const Palette p;
  const int id = GetDlgCtrlID(control);
  COLORREF bg = p.paper;
  COLORREF fg = p.muted;
  if (id == IDC_INVITATION) {
    bg = is_host_ ? p.wash : p.canvas;
    fg = is_host_ ? p.blue : p.ink;
  } else if (id == IDC_ROLE_LABEL) {
    fg = is_host_ ? p.blue : p.teal;
  } else if (id == IDC_HOST_TITLE || id == IDC_VIEWER_TITLE ||
             id == IDC_SESSION_TITLE) {
    fg = p.ink;
  } else if (id == IDC_STATUS && page_ == Page::kHome) {
    bg = ShowNotice() ? p.wash : p.paper;
    fg = status_ == l10n::Id::kInvalidTwelveDigits ? p.red : p.ink;
  } else if (id == IDC_SHARE_AUDIO && page_ == Page::kSharing) {
    bg = p.canvas;
  }
  SetTextColor(dc, IsWindowEnabled(control) ? fg : p.disabled);
  SetBkColor(dc, bg);
  SetDCBrushColor(dc, bg);
  return static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
}

bool LauncherView::DrawButton(const DRAWITEMSTRUCT& item) const {
  if (item.CtlType != ODT_BUTTON) {
    return false;
  }
  const Palette p;
  const int id = item.CtlID;
  const bool disabled = item.itemState & ODS_DISABLED;
  const bool pressed = item.itemState & ODS_SELECTED;
  const bool header =
      id == IDC_SETTINGS || id == IDC_MINIMIZE || id == IDC_CLOSE_HOST;
  const bool primary = id == IDC_PRIMARY;
  const bool connect = primary && page_ == Page::kHome;
  const bool danger = (primary && page_ == Page::kHelping) ||
                      (id == IDC_ROLE_BACK && page_ == Page::kSharing);
  const bool filled = id == IDC_GENERATE || connect;
  const bool tool = id == IDC_RENEW || id == IDC_OPTIONS ||
                    id == IDC_CONNECTION_INFO ||
                    (id == IDC_ROLE_BACK && page_ == Page::kCode);
  const bool icon = filled || id == IDC_CONNECTION_INFO || danger ||
                    (primary && page_ == Page::kCode);
  const bool plain = header || id == IDC_OPTIONS;
  COLORREF fg = disabled ? p.disabled
                : danger ? p.red
                : plain  ? p.muted
                         : p.ink;
  COLORREF bg = danger ? p.pink : p.paper;
  COLORREF edge = p.line;
  if (danger && !p.contrast) {
    edge = RGB(228, 182, 192);
  }
  if (filled && !disabled) {
    bg = connect && !p.contrast ? p.teal : p.solid;
    fg = p.inverse;
    edge = bg;
  }
  if (pressed) {
    bg = p.contrast ? p.solid : filled ? RGB(30, 62, 138) : p.wash;
    if (p.contrast) {
      fg = p.inverse;
    }
  }
  HDC dc = item.hDC;
  const int saved = SaveDC(dc);
  const float scale = dpi_ / 96.f;
  const float w = item.rcItem.right / scale;
  const float h = item.rcItem.bottom / scale;
  wchar_t text[256]{};
  GetWindowTextW(item.hwndItem, text, ARRAYSIZE(text));
  HFONT font = tool ? hint_.get() : label_.get();
  SelectObject(dc, font);
  SIZE size{};
  GetTextExtentPoint32W(dc, text, lstrlenW(text), &size);
  const int content = size.cx + (icon ? Px(24) : 0);
  const int left = id == IDC_OPTIONS ? 0 : (item.rcItem.right - content) / 2;
  {
    Art art(dc, scale);
    const bool in_bar =
        (page_ == Page::kSharing &&
         (id == IDC_SEND_FILE || id == IDC_ROLE_BACK)) ||
        (page_ == Page::kHelping &&
         (id == IDC_SHOW_DESKTOP || id == IDC_VIEWER_CHAT || primary));
    art.g.Clear(Ink(primary && is_host_ ? p.wash
                    : in_bar            ? p.canvas
                                        : p.paper));
    if (!plain || pressed) {
      art.Box(.5f, .5f, w - 1, h - 1, tool ? 6 : 8, bg, edge);
    }
    const float x = w / 2, y = h / 2;
    if (id == IDC_SETTINGS) {
      for (int offset : {-6, 0, 6}) {
        art.Dot(x + offset, y, 1.65f, fg);
      }
    } else if (id == IDC_MINIMIZE) {
      art.Line(x - 5, y, x + 5, y, fg);
    } else if (id == IDC_CLOSE_HOST) {
      art.Line(x - 4.5f, y - 4.5f, x + 4.5f, y + 4.5f, fg);
      art.Line(x - 4.5f, y + 4.5f, x + 4.5f, y - 4.5f, fg);
    } else if (icon) {
      const float start = left / scale;
      if (id == IDC_GENERATE) {
        art.Key(start, y - 8, fg);
      } else if (connect) {
        const float a = start + size.cx / scale + 9;
        art.Line(a, y, a + 12, y, fg);
        art.Line(a + 7, y - 5, a + 12, y, fg);
        art.Line(a + 7, y + 5, a + 12, y, fg);
      } else if (id == IDC_CONNECTION_INFO) {
        Pen pen(Ink(fg), 1.3f);
        art.g.DrawEllipse(&pen, start + 1, y - 7, 14.f, 14.f);
        art.Dot(start + 8, y - 3, 1, fg);
        art.Line(start + 8, y, start + 8, y + 3, fg);
      } else if (danger) {
        art.Box(start + 2, y - 6, 12, 12, 2, CLR_INVALID, fg, 1.5f);
      } else {
        art.Box(start + 1, y - 7, 10, 10, 2, p.paper, fg, 1.4f);
        art.Box(start + 5, y - 3, 10, 10, 2, p.paper, fg, 1.4f);
      }
    }
  }
  if (!header) {
    RECT r = item.rcItem;
    r.left = left + (icon && !connect ? Px(24) : 0);
    DrawLabel(dc, font, fg, text, r);
  }
  if ((item.itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS &&
      !(SendMessageW(window_, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
    RECT r = item.rcItem;
    InflateRect(&r, -Px(4), -Px(4));
    DrawFocusRect(dc, &r);
  }
  RestoreDC(dc, saved);
  return true;
}
}  // namespace remote_desktop
