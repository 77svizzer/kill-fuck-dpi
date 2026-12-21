#include "GuiManager.hpp"
#include "ConfigManager.hpp"
#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <atomic>
#include <cstdint>
#include <iterator>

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
constexpr COLORREF COL_BG = RGB(18, 18, 18);
constexpr COLORREF COL_HEADER = COL_BG;
constexpr COLORREF COL_CARD = RGB(27, 27, 27);
constexpr COLORREF COL_BORDER = RGB(55, 55, 55);
constexpr COLORREF COL_TEXT_MAIN = RGB(239, 239, 235);
constexpr COLORREF COL_TEXT_SEC = RGB(165, 165, 160);
constexpr COLORREF COL_ACCENT = RGB(171, 210, 162);
constexpr COLORREF COL_SELECTED = RGB(38, 38, 38);
constexpr COLORREF COL_BTN_RED = RGB(194, 61, 76);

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
    HBRUSH hbr = CreateSolidBrush(fill);
    HPEN hpen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ old_br = SelectObject(hdc, hbr);
    HGDIOBJ old_pen = SelectObject(hdc, hpen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(hbr);
    DeleteObject(hpen);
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

    if (!hwnd_main_) return 1;

    // Нативное скругление углов Windows 11 + тень DWM
    DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_main_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    MARGINS shadow = { 1, 1, 1, 1 };
    DwmExtendFrameIntoClientArea(hwnd_main_, &shadow);

    // Мягкие скруглённые границы для Windows 10 и корректного клиппинга
    HRGN hRgn = CreateRoundRectRgn(0, 0, kWinWidth + 1, kWinHeight + 1, 14, 14);
    SetWindowRgn(hwnd_main_, hRgn, TRUE);

    auto font = [](int size, int weight) {
        return CreateFontW(-size, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    };
    hfont_header_ = font(15, FW_BOLD);
    hfont_title_ = font(30, FW_NORMAL);
    hfont_sub_ = CreateFontW(-25, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Consolas");
    hfont_bold_ = font(15, FW_SEMIBOLD);
    hfont_body_ = font(14, FW_NORMAL);
    hfont_small_ = font(13, FW_NORMAL);

    auto button = [&](int id, const wchar_t* caption, int x, int y, int w, int h) {
        return CreateWindowExW(0, L"BUTTON", caption, WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
            x, y, w, h, hwnd_main_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInstance, NULL);
    };
    hwnd_btn_toggle_ = button(ID_BTN_TOGGLE, L"Запустить", 404, 94, 150, 44);
    for (int i = 0; i < static_cast<int>(std::size(strategies)); ++i)
        button(ID_STRATEGY + i, strategies[i].name, 24 + i * 140, 280, 132, 44);
    button(ID_SCOPE, L"Только по спискам", 24, 368, 552, 68);
    button(ID_BTN_CONFIG, L"Настройки", 24, 456, 176, 40);
    button(ID_BTN_RELOAD, L"Применить из файла", 212, 456, 176, 40);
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

void GuiManager::DrawOwnerButton(LPDRAWITEMSTRUCT item) {
    auto dc = item->hDC;
    RECT rc = item->rcItem;
    const auto id = item->CtlID;
    const auto cfg = ConfigManager::Instance().Get();
    const bool primary = id == ID_BTN_TOGGLE;
    const bool strategy = id >= ID_STRATEGY && id < ID_STRATEGY + std::size(strategies);
    const bool selected = strategy && cfg.strategy == strategies[id - ID_STRATEGY].value;
    const bool pressed = (item->itemState & ODS_SELECTED) != 0;
    COLORREF fill = selected ? COL_SELECTED : COL_CARD;
    COLORREF border = selected ? COL_ACCENT : COL_BORDER;
    COLORREF ink = selected ? COL_ACCENT : COL_TEXT_MAIN;
    if (primary) {
        fill = border = COL_TEXT_MAIN;
        ink = COL_BG;
    }
    if (pressed) {
        fill = RGB(65, 65, 65);
        ink = COL_TEXT_MAIN;
    }
    if (primary) {
        HBRUSH bg = CreateSolidBrush(COL_CARD);
        FillRect(dc, &rc, bg);
        DeleteObject(bg);
    } else FillRect(dc, &rc, hbr_bg_);
    FillRoundRect(dc, rc, 8, fill, border);
    if (selected) {
        FillRoundRect(dc, {12, rc.bottom - 3, rc.right - 12, rc.bottom - 1}, 1, COL_ACCENT, COL_ACCENT);
    }
    wchar_t caption[90]{};
    GetWindowTextW(item->hwndItem, caption, 90);
    if (id == ID_SCOPE) {
        Label(dc, hfont_bold_, COL_TEXT_MAIN, {18, 8, 460, 33}, caption);
        Label(dc, hfont_small_, COL_TEXT_SEC, {18, 32, 470, 56}, cfg.listed_only ?
            L"Только TCP для доменов из списков. UDP идёт напрямую." :
            L"Обработка по config.ini, включая сайты вне списков.");
        const int x = cfg.listed_only ? 509 : 489;
        auto track = cfg.listed_only ? COL_ACCENT : RGB(83, 83, 80);
        FillRoundRect(dc, {486, 22, 532, 47}, 25, track, track);
        FillRoundRect(dc, {x, 25, x + 20, 44}, 19, COL_BG, COL_BG);
    } else {
        Label(dc, primary ? hfont_bold_ : hfont_body_, ink, rc, caption, DT_CENTER);
    }
    if ((item->itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS &&
        !(SendMessageW(hwnd_main_, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        InflateRect(&rc, -5, -5);
        DrawFocusRect(dc, &rc);
    }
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
    RoundRect(mem_dc, 0, 0, width, height, 14, 14);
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

    for (int i = 0; i < 3; ++i) {
        int x = 24 + 6 * i;
        FillRoundRect(mem_dc, {x, 22 - i * 4, x + 4, 30}, 4, COL_ACCENT, COL_ACCENT);
    }
    Label(mem_dc, hfont_header_, COL_TEXT_MAIN, {50, 0, 192, 44}, L"KILL F#CK DPI");
    Label(mem_dc, hfont_small_, COL_TEXT_SEC, {200, 0, 450, 44}, L"Управление соединением");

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
    FillRoundRect(mem_dc, {24, 62, 576, 224}, 8, COL_CARD, COL_CARD);
    const bool running = state_ == State::Running;
    auto accent = running ? COL_ACCENT : state_ == State::Failed ? RGB(255, 139, 131) :
        state_ == State::Starting ? RGB(255, 203, 117) : COL_TEXT_SEC;
    auto title = running ? L"Обход активен" : state_ == State::Starting ? L"Запуск…" :
        state_ == State::Failed ? L"Ошибка обхода" : L"Обход остановлен";
    FillRoundRect(mem_dc, {46, 77, 52, 83}, 6, accent, accent);
    Label(mem_dc, hfont_small_, accent, {60, 68, 350, 91}, L"Текущий сеанс");
    Label(mem_dc, hfont_title_, COL_TEXT_MAIN, {44, 90, 400, 130}, title);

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
          {46, 130, 399, 152}, detail);
    FillRoundRect(mem_dc, {46, 163, 554, 164}, 1, COL_BORDER, COL_BORDER);

    auto metric = [&](int x, const wchar_t* name, uint64_t count) {
        Label(mem_dc, hfont_small_, COL_TEXT_SEC, {x, 169, x + 155, 187}, name);
        Label(mem_dc, hfont_sub_, COL_TEXT_MAIN, {x, 185, x + 155, 218}, std::to_wstring(count).c_str());
    };
    metric(46, L"Разделено ClientHello", g_stat_tls.load());
    metric(220, L"Отклонено UDP 443", g_stat_quic.load());
    metric(394, L"UDP на портах связи", g_stat_discord_voice.load());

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
                    RECT card{24, 62, 576, 224};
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
