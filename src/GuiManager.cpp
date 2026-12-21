#include "GuiManager.hpp"
#include "ConfigManager.hpp"
#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <cmath>
#include <objidl.h>
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dwmapi.lib")

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

#define WM_TRAYICON     (WM_USER + 100)
#define ID_BTN_TOGGLE   1001
#define ID_BTN_RELOAD   1002
#define ID_BTN_CONFIG   1003
#define ID_BTN_VERIFY   1004
#define ID_SCOPE        1005
#define ID_STRATEGY     1010

#define ID_TRAY_RESTORE 2001
#define ID_TRAY_TOGGLE  2002
#define ID_TRAY_EXIT    2003

// Внешние объявления из main.cpp
extern void start_divert_worker();
extern void stop_divert();
extern bool is_divert_running();
extern DWORD divert_error();
extern std::atomic<uint64_t> g_stat_tls, g_stat_quic, g_stat_discord_voice;

namespace kfdpi {

namespace {
constexpr COLORREF COL_BG = RGB(243, 244, 249);
constexpr COLORREF COL_HEADER = COL_BG;
constexpr COLORREF COL_CARD = RGB(255, 255, 255);
constexpr COLORREF COL_BORDER = RGB(221, 224, 232);
constexpr COLORREF COL_TEXT_MAIN = RGB(29, 30, 36);
constexpr COLORREF COL_TEXT_SEC = RGB(97, 101, 114);
constexpr COLORREF COL_ACCENT = RGB(0, 104, 221);
constexpr COLORREF COL_SELECTED = RGB(228, 231, 239);
constexpr COLORREF COL_BTN_RED = RGB(210, 56, 55);
constexpr UINT_PTR MOTION_TIMER = 2;

struct Strategy {
    const char* value;
    const wchar_t* name;
    const wchar_t* detail;
};
constexpr Strategy strategies[] = {
    {"fake_disorder", L"Fake + Disorder", L"Сначала имитация TLS, затем сегменты в обратном порядке."},
    {"fake_split2", L"Fake + Split", L"Сначала имитация TLS, затем два сегмента по порядку."},
    {"disorder", L"Disorder", L"Два сегмента в обратном порядке без имитации TLS."},
    {"split2", L"Split", L"Два сегмента по порядку без имитации TLS."}
};

void Label(HDC dc, HFONT font, COLORREF color, RECT bounds, const wchar_t* text, UINT align = DT_LEFT) {
    auto old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, &bounds, align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, old);
}

void FillRoundRect(HDC hdc, const RECT& rc, int radius, COLORREF fill, COLORREF border) {
    using namespace Gdiplus;
    if (radius <= 1) {
        auto brush = CreateSolidBrush(fill);
        FillRect(hdc, &rc, brush);
        DeleteObject(brush);
        return;
    }
    Graphics g(hdc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    GraphicsPath path;
    int x = rc.right - radius - 1, y = rc.bottom - radius - 1;
    path.AddArc(rc.left, rc.top, radius, radius, 180, 90);
    path.AddArc(x, rc.top, radius, radius, 270, 90);
    path.AddArc(x, y, radius, radius, 0, 90);
    path.AddArc(rc.left, y, radius, radius, 90, 90);
    path.CloseFigure();
    SolidBrush brush(Color(GetRValue(fill), GetGValue(fill), GetBValue(fill)));
    Pen pen(Color(GetRValue(border), GetGValue(border), GetBValue(border)));
    g.FillPath(&brush, &path);
    g.DrawPath(&pen, &path);
}

int HitTestCaptionButton(int x, int y, int win_width, int header_height, int btn_width) {
    if (y < 0 || y >= header_height) return 0;
    if (x >= win_width - btn_width && x < win_width) return 2; // Close
    if (x >= win_width - btn_width * 2 && x < win_width - btn_width) return 1; // Minimize
    return 0;
}
} // namespace

GuiManager::~GuiManager() {
    if (hfont_header_) DeleteObject(hfont_header_);
    if (hfont_title_) DeleteObject(hfont_title_);
    if (hfont_sub_) DeleteObject(hfont_sub_);
    if (hfont_bold_) DeleteObject(hfont_bold_);
    if (hfont_body_) DeleteObject(hfont_body_);
    if (hfont_small_) DeleteObject(hfont_small_);
    if (hbr_bg_) DeleteObject(hbr_bg_);
}

int GuiManager::Run(HINSTANCE hInstance, int nCmdShow) {
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return 1;
    INITCOMMONCONTROLSEX icex = { sizeof(icex), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icex);

    const wchar_t CLASS_NAME[] = L"KillFuckDpiGuiWindow";

    hbr_bg_      = CreateSolidBrush(COL_BG);
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = CLASS_NAME;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = hbr_bg_;

    RegisterClassExW(&wc);

    int screen_w = GetSystemMetrics(SM_CXSCREEN);
    int screen_h = GetSystemMetrics(SM_CYSCREEN);
    int x = (screen_w - kWinWidth) / 2;
    int y = (screen_h - kWinHeight) / 2;

    // Безрамочное окно с возможностью сворачивания и плавного перетаскивания
    hwnd_main_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        CLASS_NAME,
        L"KILL F#CK DPI",
        WS_POPUP | WS_CLIPCHILDREN | WS_MINIMIZEBOX | WS_SYSMENU,
        x, y, kWinWidth, kWinHeight,
        NULL, NULL, hInstance, this
    );

    if (!hwnd_main_) {
        Gdiplus::GdiplusShutdown(token);
        return 1;
    }

    // Нативное скругление углов Windows 11 + тень DWM
    DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_main_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    MARGINS shadow = { 1, 1, 1, 1 };
    DwmExtendFrameIntoClientArea(hwnd_main_, &shadow);

    // Мягкие скруглённые границы для Windows 10 и корректного клиппинга
    HRGN hRgn = CreateRoundRectRgn(0, 0, kWinWidth + 1, kWinHeight + 1, 36, 36);
    SetWindowRgn(hwnd_main_, hRgn, TRUE);

    auto font = [](int size, int weight) {
        return CreateFontW(-size, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    };
    hfont_header_ = font(15, FW_BOLD);
    hfont_title_ = font(28, FW_SEMIBOLD);
    hfont_sub_ = font(23, FW_SEMIBOLD);
    hfont_bold_ = font(15, FW_SEMIBOLD);
    hfont_body_ = font(14, FW_NORMAL);
    hfont_small_ = font(13, FW_NORMAL);

    size_t index = 0;
    auto button = [&](int id, const wchar_t* caption, int x, int y, int w, int h) {
        HWND child = CreateWindowExW(0, L"BUTTON", caption, WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
            x, y, w, h, hwnd_main_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInstance, NULL);
        SetWindowSubclass(child, ButtonProc, 1, reinterpret_cast<DWORD_PTR>(&motions_.at(index++)));
        return child;
    };
    hwnd_btn_toggle_ = button(ID_BTN_TOGGLE, L"Запустить", 410, 88, 144, 44);
    for (int i = 0; i < static_cast<int>(std::size(strategies)); ++i)
        button(ID_STRATEGY + i, strategies[i].name, 28 + i * 136, 278, 136, 38);
    button(ID_SCOPE, L"Только по спискам", 24, 368, 552, 68);
    button(ID_BTN_CONFIG, L"Настройки", 24, 456, 176, 40);
    button(ID_BTN_RELOAD, L"Обновить из файла", 212, 456, 176, 40);
    button(ID_BTN_VERIFY, L"Проверить сеть", 400, 456, 176, 40);

    CreateTrayIcon(hwnd_main_);
    SetTimer(hwnd_main_, 1, 500, NULL);
    Toggle();
    ShowWindow(hwnd_main_, nCmdShow);
    UpdateWindow(hwnd_main_);
    SendMessageW(hwnd_main_, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
    SetFocus(hwnd_btn_toggle_);
    MSG msg = {};
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd_main_, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    Gdiplus::GdiplusShutdown(token);
    return 0;
}

void GuiManager::CreateTrayIcon(HWND hWnd) {
    memset(&nid_, 0, sizeof(nid_));
    nid_.cbSize = sizeof(NOTIFYICONDATAW);
    nid_.hWnd = hWnd;
    nid_.uID = 1;
    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid_.uCallbackMessage = WM_TRAYICON;
    nid_.hIcon = LoadIconW(NULL, IDI_SHIELD);
    wcsncpy_s(nid_.szTip, sizeof(nid_.szTip) / sizeof(WCHAR), L"KILL F#CK DPI", _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &nid_);
}

void GuiManager::RemoveTrayIcon() {
    if (nid_.cbSize) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        memset(&nid_, 0, sizeof(nid_));
    }
}

void GuiManager::SetState(State state, DWORD error) {
    state_ = state;
    error_ = error;
    if (state == State::Running) started_ = GetTickCount64();
    const wchar_t* text = state == State::Running ? L"Активен" :
        state == State::Starting ? L"Запуск" : state == State::Failed ? L"Ошибка" : L"Остановлен";
    swprintf_s(nid_.szTip, L"KILL F#CK DPI • %s", text);
    nid_.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &nid_);
    SetWindowTextW(hwnd_btn_toggle_, Busy() ? L"Остановить" : L"Запустить");
    RedrawWindow(hwnd_main_, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void GuiManager::Toggle() {
    if (Busy()) {
        stop_divert();
        SetState(State::Stopped);
    } else {
        if (!ConfigManager::Instance().Load("config.ini")) {
            SetState(State::Failed, ERROR_BAD_CONFIGURATION);
            return;
        }
        start_divert_worker();
        SetState(State::Starting);
    }
}

void GuiManager::Apply(int command) {
    auto& manager = ConfigManager::Instance();
    const auto current = manager.Get();
    bool ok = false;
    if (command == ID_BTN_RELOAD) {
        ok = manager.Load("config.ini");
    } else if (command == ID_SCOPE) {
        ok = manager.SetListedOnly(!current.listed_only);
    } else {
        const auto& strategy = strategies[command - ID_STRATEGY];
        if (current.strategy == strategy.value) return;
        ok = manager.SetPreset(strategy.value, current.fooling);
    }
    if (!ok) {
        MessageBoxW(hwnd_main_, L"Проверьте содержимое config.ini и права доступа к папке приложения.",
            L"Не удалось применить настройки", MB_ICONWARNING);
        return;
    }
    if (Busy()) {
        start_divert_worker();
        SetState(State::Starting);
    } else {
        SetState(State::Stopped);
    }
}

void GuiManager::ShowContextMenu(HWND hWnd) {
    POINT pt;
    GetCursorPos(&pt);
    HMENU hMenu = CreatePopupMenu();
    InsertMenuW(hMenu, 0, MF_BYPOSITION | MF_STRING, ID_TRAY_RESTORE, L"Открыть панель");
    InsertMenuW(hMenu, 1, MF_BYPOSITION | MF_STRING, ID_TRAY_TOGGLE, Busy() ? L"Остановить обход" : L"Запустить обход");
    InsertMenuW(hMenu, 2, MF_BYPOSITION | MF_SEPARATOR, 0, NULL);
    InsertMenuW(hMenu, 3, MF_BYPOSITION | MF_STRING, ID_TRAY_EXIT, L"Выход");

    SetForegroundWindow(hWnd);
    TrackPopupMenu(hMenu, TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hWnd, NULL);
    PostMessageW(hWnd, WM_NULL, 0, 0);
    DestroyMenu(hMenu);
}

// A quick tap still completes the short inward movement before returning.
double GuiManager::PressAmount(const Motion& motion, ULONGLONG now) {
    if (!motion.down) return 0;
    if (now < motion.down + 85) {
        const double t = (now - motion.down) / 85.0;
        return t * (2 - t);
    }
    if (!motion.up) return 1;
    const auto release = (std::max)(motion.up, motion.down + 85);
    const double t = (std::min)(1.0, (now - release) / 200.0);
    return (1 - t) * (1 - t) * (1 - t);
}

LRESULT CALLBACK GuiManager::ButtonProc(HWND button, UINT msg, WPARAM key, LPARAM data,
                                       UINT_PTR subclass, DWORD_PTR ref) {
    auto& motion = *reinterpret_cast<Motion*>(ref);
    if (msg == WM_MOUSEMOVE && !motion.hover) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, button, 0};
        TrackMouseEvent(&track);
        motion.hover = true;
        InvalidateRect(button, nullptr, FALSE);
    } else if (msg == WM_MOUSELEAVE) {
        motion.hover = false;
        InvalidateRect(button, nullptr, FALSE);
    } else if (msg == WM_LBUTTONDOWN || (msg == WM_KEYDOWN && key == VK_SPACE && !(data & (1L << 30)))) {
        motion.down = GetTickCount64();
        motion.up = 0;
        SetTimer(button, MOTION_TIMER, 15, nullptr);
    } else if (msg == WM_LBUTTONUP || msg == WM_CAPTURECHANGED || msg == WM_CANCELMODE ||
               msg == WM_KILLFOCUS || (msg == WM_KEYUP && key == VK_SPACE)) {
        if (motion.down && !motion.up) {
            motion.up = GetTickCount64();
            SetTimer(button, MOTION_TIMER, 15, nullptr);
        }
    } else if (msg == WM_TIMER && key == MOTION_TIMER) {
        const auto now = GetTickCount64();
        if (motion.up && PressAmount(motion, now) == 0) motion.down = 0;
        if (!motion.down || (!motion.up && now >= motion.down + 85)) KillTimer(button, MOTION_TIMER);
        InvalidateRect(button, nullptr, FALSE);
        return 0;
    } else if (msg == WM_NCDESTROY) {
        KillTimer(button, MOTION_TIMER);
        RemoveWindowSubclass(button, ButtonProc, subclass);
    }
    return DefSubclassProc(button, msg, key, data);
}

void GuiManager::DrawOwnerButton(LPDRAWITEMSTRUCT item) {
    DWORD_PTR ref{};
    if (!GetWindowSubclass(item->hwndItem, ButtonProc, 1, &ref)) return;
    const auto& motion = *reinterpret_cast<Motion*>(ref);
    auto dc = CreateCompatibleDC(item->hDC);
    RECT rc = item->rcItem;
    auto bitmap = CreateCompatibleBitmap(item->hDC, rc.right, rc.bottom);
    auto oldBitmap = SelectObject(dc, bitmap);
    const auto id = item->CtlID;
    const auto cfg = ConfigManager::Instance().Get();
    const bool primary = id == ID_BTN_TOGGLE;
    const bool strategy = id >= ID_STRATEGY && id < ID_STRATEGY + std::size(strategies);
    const bool selected = strategy && cfg.strategy == strategies[id - ID_STRATEGY].value;
    const bool pressed = (item->itemState & ODS_SELECTED) != 0;
    const auto background = primary ? COL_CARD : strategy ? COL_SELECTED : COL_BG;
    auto bg = CreateSolidBrush(background);
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    const auto amount = PressAmount(motion, GetTickCount64());
    const float scale = 1.f - static_cast<float>(amount) * (id == ID_SCOPE ? .025f : .08f);
    SetGraphicsMode(dc, GM_ADVANCED);
    XFORM xf{scale, 0, 0, scale, rc.right * (1-scale)/2, rc.bottom * (1-scale)/2};
    SetWorldTransform(dc, &xf);

    COLORREF fill = strategy && !selected ? COL_SELECTED : COL_CARD;
    COLORREF ink = primary ? COL_CARD : strategy && !selected ? COL_TEXT_SEC : COL_TEXT_MAIN;
    if (motion.hover) fill = RGB(235, 241, 252);
    if (pressed) fill = RGB(213, 227, 248);
    if (primary) fill = pressed ? RGB(0, 78, 182) : motion.hover ? RGB(0, 119, 239) : COL_ACCENT;
    if (selected) fill = COL_CARD;
    // GDI+ draws the silhouette in device pixels. Text follows the DC transform.
    RECT face = rc;
    InflateRect(&face, -static_cast<int>(std::round(xf.eDx)), -static_cast<int>(std::round(xf.eDy)));
    ModifyWorldTransform(dc, nullptr, MWT_IDENTITY);
    FillRoundRect(dc, face, strategy ? 18 : id == ID_SCOPE ? 30 : 24, fill,
                  primary || strategy ? fill : COL_BORDER);
    SetWorldTransform(dc, &xf);
    wchar_t caption[90]{};
    GetWindowTextW(item->hwndItem, caption, 90);
    if (id == ID_SCOPE) {
        Label(dc, hfont_bold_, COL_TEXT_MAIN, {18, 8, 460, 33}, caption);
        Label(dc, hfont_small_, COL_TEXT_SEC, {18, 32, 470, 56}, cfg.listed_only ?
            L"Только TCP для доменов из списков. UDP идёт напрямую." :
            L"Обработка по config.ini, включая сайты вне списков.");
        const int x = cfg.listed_only ? 509 : 489;
        auto track = cfg.listed_only ? RGB(45, 182, 91) : RGB(198, 201, 210);
        FillRoundRect(dc, {486, 22, 532, 47}, 25, track, track);
        FillRoundRect(dc, {x, 25, x + 20, 44}, 18, COL_CARD, COL_CARD);
    } else {
        Label(dc, primary || selected ? hfont_bold_ : hfont_body_, ink, rc, caption, DT_CENTER);
    }
    if ((item->itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS &&
        !(SendMessageW(hwnd_main_, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        InflateRect(&rc, -5, -5);
        DrawFocusRect(dc, &rc);
    }
    ModifyWorldTransform(dc, nullptr, MWT_IDENTITY);
    BitBlt(item->hDC, 0, 0, item->rcItem.right, item->rcItem.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
}

void GuiManager::PaintWindow(HWND hWnd, HDC hdc, int width, int height) {
    (void)hWnd;
    HDC mem_dc = CreateCompatibleDC(hdc);
    HBITMAP mem_bmp = CreateCompatibleBitmap(hdc, width, height);
    HGDIOBJ old_bmp = SelectObject(mem_dc, mem_bmp);

    // 1. Фон окна
    RECT rc_full = { 0, 0, width, height };
    HBRUSH hbr_bg = CreateSolidBrush(COL_BG);
    FillRect(mem_dc, &rc_full, hbr_bg);
    DeleteObject(hbr_bg);

    // Внешняя тонкая рамка по периметру
    HPEN hpen_outer = CreatePen(PS_SOLID, 1, COL_BORDER);
    HGDIOBJ old_pen = SelectObject(mem_dc, hpen_outer);
    HGDIOBJ old_br = SelectObject(mem_dc, GetStockObject(NULL_BRUSH));
    RoundRect(mem_dc, 0, 0, width, height, 36, 36);
    SelectObject(mem_dc, old_br);
    SelectObject(mem_dc, old_pen);
    DeleteObject(hpen_outer);

    // 2. Кастомная шапка (перетаскиваемая)
    RECT rc_header = { 1, 1, width - 1, kHeaderHeight };
    HBRUSH hbr_hdr = CreateSolidBrush(COL_HEADER);
    FillRect(mem_dc, &rc_header, hbr_hdr);
    DeleteObject(hbr_hdr);

    HPEN hpen_line = CreatePen(PS_SOLID, 1, COL_BORDER);
    old_pen = SelectObject(mem_dc, hpen_line);
    MoveToEx(mem_dc, 1, kHeaderHeight, NULL);
    LineTo(mem_dc, width - 1, kHeaderHeight);
    SelectObject(mem_dc, old_pen);
    DeleteObject(hpen_line);

    Label(mem_dc, hfont_header_, COL_TEXT_MAIN, {150, 0, 450, 44}, L"KILL F#CK DPI", DT_CENTER);
    // Кнопка Свернуть [-]
    RECT rc_min = { width - kBtnWinWidth * 2, 1, width - kBtnWinWidth, kHeaderHeight };
    if (hovered_caption_btn_ == 1) {
        HBRUSH hbr_hov = CreateSolidBrush(COL_SELECTED);
        FillRect(mem_dc, &rc_min, hbr_hov);
        DeleteObject(hbr_hov);
    }
    HPEN hpen_cap = CreatePen(PS_SOLID, 1, COL_TEXT_SEC);
    old_pen = SelectObject(mem_dc, hpen_cap);
    int min_cx = (rc_min.left + rc_min.right) / 2;
    int min_cy = (rc_min.top + rc_min.bottom) / 2;
    MoveToEx(mem_dc, min_cx - 6, min_cy, NULL);
    LineTo(mem_dc, min_cx + 6, min_cy);
    SelectObject(mem_dc, old_pen);
    DeleteObject(hpen_cap);

    // Кнопка Закрыть [X]
    RECT rc_close = { width - kBtnWinWidth, 1, width - 1, kHeaderHeight };
    if (hovered_caption_btn_ == 2) {
        HBRUSH hbr_cls = CreateSolidBrush(COL_BTN_RED);
        FillRect(mem_dc, &rc_close, hbr_cls);
        DeleteObject(hbr_cls);
    }
    HPEN hpen_cls = CreatePen(PS_SOLID, 1, hovered_caption_btn_ == 2 ? COL_TEXT_MAIN : COL_TEXT_SEC);
    old_pen = SelectObject(mem_dc, hpen_cls);
    int cls_cx = (rc_close.left + rc_close.right) / 2;
    int cls_cy = (rc_close.top + rc_close.bottom) / 2;
    MoveToEx(mem_dc, cls_cx - 5, cls_cy - 5, NULL);
    LineTo(mem_dc, cls_cx + 6, cls_cy + 6);
    MoveToEx(mem_dc, cls_cx + 5, cls_cy - 5, NULL);
    LineTo(mem_dc, cls_cx - 6, cls_cy + 6);
    SelectObject(mem_dc, old_pen);
    DeleteObject(hpen_cls);

    const auto cfg = ConfigManager::Instance().Get();
    FillRoundRect(mem_dc, {24, 62, 576, 230}, 36, COL_CARD, COL_BORDER);
    const bool running = state_ == State::Running;
    auto accent = running ? RGB(28, 172, 91) : state_ == State::Failed ? RGB(185, 43, 42) :
        state_ == State::Starting ? RGB(217, 143, 13) : COL_TEXT_SEC;
    auto title = running ? L"Обход активен" : state_ == State::Starting ? L"Запуск…" :
        state_ == State::Failed ? L"Ошибка обхода" : L"Обход остановлен";
    {
        Gdiplus::Graphics graphics(mem_dc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Pen stroke(Gdiplus::Color(GetRValue(accent), GetGValue(accent), GetBValue(accent)), 3.6f);
        stroke.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
        graphics.DrawArc(&stroke, 48, 91, 39, 39, -58.f, 296.f);
        graphics.DrawLine(&stroke, 67, 87, 67, 108);
    }
    Label(mem_dc, hfont_title_, COL_TEXT_MAIN, {106, 76, 407, 116}, title);

    wchar_t detail[120]{};
    if (running) {
        const auto secs = (GetTickCount64() - started_) / 1000;
        swprintf_s(detail, L"Время работы   %02llu:%02llu:%02llu", secs / 3600, secs / 60 % 60, secs % 60);
    } else if (state_ == State::Starting) {
        wcscpy_s(detail, L"Открываем WinDivert…");
    } else if (state_ == State::Stopped) {
        wcscpy_s(detail, L"Перехват трафика выключен");
    } else {
        auto hint = error_ == ERROR_NO_DATA ? L"В списках нет доменов" :
            error_ == ERROR_BAD_CONFIGURATION ? L"Проверьте config.ini" :
            error_ == ERROR_ACCESS_DENIED ? L"Нужны права администратора" :
            error_ == ERROR_FILE_NOT_FOUND ? L"Проверьте файлы WinDivert" :
            error_ == ERROR_INVALID_PARAMETER ? L"Проверьте target_ports" : L"Ошибка WinDivert";
        swprintf_s(detail, L"%s  ·  Код %lu", hint, error_);
    }
    Label(mem_dc, hfont_body_, state_ == State::Failed ? accent : COL_TEXT_SEC,
          {107, 114, 409, 142}, detail);
    FillRoundRect(mem_dc, {46, 155, 554, 156}, 1, COL_BORDER, COL_BORDER);

    auto metric = [&](int x, const wchar_t* name, uint64_t count) {
        Label(mem_dc, hfont_small_, COL_TEXT_SEC, {x, 169, x + 155, 187}, name);
        Label(mem_dc, hfont_sub_, COL_TEXT_MAIN, {x, 185, x + 155, 218}, std::to_wstring(count).c_str());
    };
    metric(46, L"Разделено ClientHello", g_stat_tls.load());
    metric(220, L"Отклонено UDP 443", g_stat_quic.load());
    metric(394, L"UDP на портах связи", g_stat_discord_voice.load());

    FillRoundRect(mem_dc, {24, 274, 576, 320}, 26, COL_SELECTED, COL_SELECTED);
    Label(mem_dc, hfont_bold_, COL_TEXT_MAIN, {24, 238, 210, 270}, L"Стратегия TCP");
    const auto info = L"Разделение: " + std::wstring(cfg.split_position.begin(), cfg.split_position.end());
    Label(mem_dc, hfont_small_, COL_TEXT_SEC, {220, 238, 576, 270}, info.c_str(), DT_RIGHT);
    for (const auto& strategy : strategies) {
        if (cfg.strategy == strategy.value)
            Label(mem_dc, hfont_body_, COL_TEXT_SEC, {25, 328, 576, 358}, strategy.detail);
    }
    Label(mem_dc, hfont_small_, COL_TEXT_SEC, {24, 500, 576, 536},
          L"Свернуть — оставить в трее. Закрыть — остановить обход.", DT_CENTER);

    BitBlt(hdc, 0, 0, width, height, mem_dc, 0, 0, SRCCOPY);

    SelectObject(mem_dc, old_bmp);
    DeleteObject(mem_bmp);
    DeleteDC(mem_dc);
}

LRESULT CALLBACK GuiManager::WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    GuiManager& gui = GuiManager::Instance();

    switch (message) {
        case WM_NCHITTEST: {
            POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ScreenToClient(hWnd, &pt);
            if (pt.y >= 0 && pt.y < kHeaderHeight) {
                int hit = HitTestCaptionButton(pt.x, pt.y, kWinWidth, kHeaderHeight, kBtnWinWidth);
                if (hit == 0) {
                    return HTCAPTION;
                }
                return HTCLIENT;
            }
            return HTCLIENT;
        }

        case WM_MOUSEMOVE: {
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            int hit = HitTestCaptionButton(x, y, kWinWidth, kHeaderHeight, kBtnWinWidth);
            if (hit != gui.hovered_caption_btn_) {
                gui.hovered_caption_btn_ = hit;
                RECT rc_hdr = { 0, 0, kWinWidth, kHeaderHeight };
                InvalidateRect(hWnd, &rc_hdr, FALSE);
            }
            if (!gui.tracking_mouse_) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hWnd, 0 };
                TrackMouseEvent(&tme);
                gui.tracking_mouse_ = true;
            }
            break;
        }

        case WM_MOUSELEAVE: {
            gui.tracking_mouse_ = false;
            if (gui.hovered_caption_btn_ != 0) {
                gui.hovered_caption_btn_ = 0;
                RECT rc_hdr = { 0, 0, kWinWidth, kHeaderHeight };
                InvalidateRect(hWnd, &rc_hdr, FALSE);
            }
            break;
        }

        case WM_LBUTTONDOWN: {
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            int hit = HitTestCaptionButton(x, y, kWinWidth, kHeaderHeight, kBtnWinWidth);
            if (hit == 1) {
                ShowWindow(hWnd, SW_HIDE);
                return 0;
            }
            if (hit == 2) {
                PostMessageW(hWnd, WM_CLOSE, 0, 0);
                return 0;
            }
            // Плавное перетаскивание окна при клике в шапке или на свободном фоне
            if (y < kHeaderHeight || y < 60) {
                ReleaseCapture();
                SendMessageW(hWnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
                return 0;
            }
            break;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_PRINTCLIENT:
            gui.PaintWindow(hWnd, reinterpret_cast<HDC>(wParam), kWinWidth, kWinHeight);
            return 0;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hWnd, &ps);
            gui.PaintWindow(hWnd, hdc, kWinWidth, kWinHeight);
            EndPaint(hWnd, &ps);
            return 0;
        }

        case WM_TIMER:
            if (gui.Busy()) {
                if (auto error = divert_error()) {
                    gui.SetState(State::Failed, error);
                } else if (is_divert_running() && gui.state_ == State::Starting) {
                    gui.SetState(State::Running);
                } else if (IsWindowVisible(hWnd)) {
                    RECT card{24, 62, 576, 230};
                    InvalidateRect(hWnd, &card, FALSE);
                }
            }
            return 0;

        case WM_DRAWITEM:
            gui.DrawOwnerButton(reinterpret_cast<LPDRAWITEMSTRUCT>(lParam));
            return TRUE;

        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            if (id == ID_BTN_RELOAD || id == ID_SCOPE ||
                (id >= ID_STRATEGY && id < ID_STRATEGY + static_cast<int>(std::size(strategies)))) {
                gui.Apply(id);
            } else if (id == ID_BTN_TOGGLE || id == ID_TRAY_TOGGLE) {
                gui.Toggle();
            } else if (id == ID_BTN_VERIFY || id == ID_BTN_CONFIG) {
                const bool verify = id == ID_BTN_VERIFY;
                auto result = ShellExecuteW(hWnd, L"open", verify ? L"powershell.exe" : L"notepad.exe",
                    verify ? L"-NoProfile -NoExit -ExecutionPolicy Bypass -File .\\verify.ps1" : L"config.ini", NULL, SW_NORMAL);
                if (reinterpret_cast<INT_PTR>(result) <= 32)
                    MessageBoxW(hWnd, L"Не удалось открыть файл.", L"KILL F#CK DPI", MB_ICONWARNING);
            } else if (id == ID_TRAY_RESTORE) {
                ShowWindow(hWnd, SW_RESTORE);
                SetForegroundWindow(hWnd);
            } else if (id == ID_TRAY_EXIT) {
                PostMessageW(hWnd, WM_CLOSE, 0, 0);
            }
            return 0;
        }

        case WM_TRAYICON:
            if (lParam == WM_LBUTTONUP) {
                ShowWindow(hWnd, SW_SHOW);
                ShowWindow(hWnd, SW_RESTORE);
                SetForegroundWindow(hWnd);
            } else if (lParam == WM_RBUTTONUP) {
                gui.ShowContextMenu(hWnd);
            }
            break;

        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0) == SC_MINIMIZE) {
                ShowWindow(hWnd, SW_HIDE);
                return 0;
            }
            return DefWindowProcW(hWnd, message, wParam, lParam);

        case WM_CLOSE:
            DestroyWindow(hWnd);
            return 0;

        case WM_DESTROY:
            KillTimer(hWnd, 1);
            gui.RemoveTrayIcon();
            stop_divert();
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(hWnd, message, wParam, lParam);
    }
    return 0;
}

} // namespace kfdpi
