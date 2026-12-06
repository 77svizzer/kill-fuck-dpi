#include "GuiManager.hpp"
#include "ServiceController.hpp"
#include "ConfigManager.hpp"
#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <atomic>
#include <vector>
#include <sstream>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dwmapi.lib")

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

#define WM_TRAYICON     (WM_USER + 100)
#define WM_DIVERT_FAILED (WM_USER + 101)

#define ID_BTN_TOGGLE   1001
#define ID_BTN_SERVICE  1002
#define ID_BTN_CONFIG   1003
#define ID_BTN_VERIFY   1004
#define ID_COMBO_PRESET 1005

#define ID_TRAY_RESTORE 2001
#define ID_TRAY_TOGGLE  2002
#define ID_TRAY_EXIT    2003

// Внешние объявления из main.cpp
extern void start_divert_worker();
extern void stop_divert();
extern bool is_divert_running();

namespace kfdpi {

namespace {
// Нейтральная современная тёмная палитра (obsidian/slate, без фиолетового и неона)
constexpr COLORREF COL_BG           = RGB(13, 15, 19);
constexpr COLORREF COL_HEADER       = RGB(17, 20, 26);
constexpr COLORREF COL_CARD         = RGB(21, 24, 32);
constexpr COLORREF COL_TILE         = RGB(26, 30, 40);
constexpr COLORREF COL_BORDER       = RGB(32, 37, 49);
constexpr COLORREF COL_BORDER_SOFT  = RGB(42, 48, 63);

constexpr COLORREF COL_TEXT_MAIN    = RGB(243, 244, 246);
constexpr COLORREF COL_TEXT_SEC     = RGB(156, 163, 175);
constexpr COLORREF COL_TEXT_MUTED   = RGB(107, 114, 128);

constexpr COLORREF COL_OK           = RGB(46, 158, 91);
constexpr COLORREF COL_OK_BG        = RGB(18, 38, 27);
constexpr COLORREF COL_ERR          = RGB(201, 74, 74);
constexpr COLORREF COL_ERR_BG       = RGB(38, 21, 23);

constexpr COLORREF COL_BTN_RED      = RGB(168, 48, 48);
constexpr COLORREF COL_BTN_RED_PR   = RGB(140, 38, 38);
constexpr COLORREF COL_BTN_GRN      = RGB(36, 122, 72);
constexpr COLORREF COL_BTN_GRN_PR   = RGB(28, 98, 58);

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
    if (hbr_card_) DeleteObject(hbr_card_);
    if (hpen_border_) DeleteObject(hpen_border_);
}

int GuiManager::Run(HINSTANCE hInstance, int nCmdShow) {
    INITCOMMONCONTROLSEX icex = { sizeof(icex), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icex);

    const wchar_t CLASS_NAME[] = L"KillFuckDpiGuiWindow";

    hbr_bg_      = CreateSolidBrush(COL_BG);
    hbr_card_    = CreateSolidBrush(COL_CARD);
    hpen_border_ = CreatePen(PS_SOLID, 1, COL_BORDER);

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
        WS_POPUP | WS_VISIBLE | WS_MINIMIZEBOX | WS_SYSMENU,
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

    // Чистая типографика Segoe UI
    hfont_header_ = CreateFontW(14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    hfont_title_  = CreateFontW(20, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    hfont_sub_    = CreateFontW(12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    hfont_bold_   = CreateFontW(14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    hfont_body_   = CreateFontW(13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    hfont_small_  = CreateFontW(11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

    // Выбор стратегии
    hwnd_combo_preset_ = CreateWindowExW(
        0, L"COMBOBOX", L"",
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
        24, 196, kWinWidth - 48, 160,
        hwnd_main_, (HMENU)ID_COMBO_PRESET, hInstance, NULL
    );
    SendMessageW(hwnd_combo_preset_, WM_SETFONT, (WPARAM)hfont_body_, TRUE);
    SendMessageW(hwnd_combo_preset_, CB_ADDSTRING, 0, (LPARAM)L"Fake + Multidisorder (1, midsld) + BadSeq - Рекомендуется");
    SendMessageW(hwnd_combo_preset_, CB_ADDSTRING, 0, (LPARAM)L"Fake + Split2 + BadSeq - Совместимый режим");
    SendMessageW(hwnd_combo_preset_, CB_ADDSTRING, 0, (LPARAM)L"Disorder (Reverse Split 2b) - без фейков");

    int initial_preset = 0;
    const auto current_cfg = ConfigManager::Instance().Get();
    if (current_cfg.strategy == "fake_split2") {
        initial_preset = 1;
    } else if (current_cfg.strategy == "disorder") {
        initial_preset = 2;
    }
    SendMessageW(hwnd_combo_preset_, CB_SETCURSEL, initial_preset, 0);

    // Главная кнопка
    hwnd_btn_toggle_ = CreateWindowExW(
        0, L"BUTTON", L"Остановить обход DPI",
        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
        24, 240, kWinWidth - 48, 44,
        hwnd_main_, (HMENU)ID_BTN_TOGGLE, hInstance, NULL
    );

    // Три вспомогательные кнопки
    int btn_w = (kWinWidth - 48 - 20) / 3; // 164px
    hwnd_btn_verify_ = CreateWindowExW(
        0, L"BUTTON", L"Проверить сеть",
        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
        24, 296, btn_w, 38,
        hwnd_main_, (HMENU)ID_BTN_VERIFY, hInstance, NULL
    );

    hwnd_btn_service_ = CreateWindowExW(
        0, L"BUTTON", L"Сброс драйвера",
        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
        24 + btn_w + 10, 296, btn_w, 38,
        hwnd_main_, (HMENU)ID_BTN_SERVICE, hInstance, NULL
    );

    hwnd_btn_config_ = CreateWindowExW(
        0, L"BUTTON", L"Настройки (config)",
        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
        24 + (btn_w + 10) * 2, 296, btn_w, 38,
        hwnd_main_, (HMENU)ID_BTN_CONFIG, hInstance, NULL
    );

    CreateTrayIcon(hwnd_main_);
    ShowWindow(hwnd_main_, nCmdShow);
    UpdateWindow(hwnd_main_);

    // Автоматический старт обхода при запуске приложения
    start_divert_worker();
    SetBypassState(true);

    MSG msg = {};
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    RemoveTrayIcon();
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
    wcsncpy_s(nid_.szTip, sizeof(nid_.szTip) / sizeof(WCHAR), L"KILL F#CK DPI - Активен", _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &nid_);
}

void GuiManager::RemoveTrayIcon() {
    if (nid_.cbSize) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        memset(&nid_, 0, sizeof(nid_));
    }
}

void GuiManager::UpdateStatusText() {
    if (nid_.cbSize) {
        wcsncpy_s(nid_.szTip, sizeof(nid_.szTip) / sizeof(WCHAR),
            bypass_active_ ? L"KILL F#CK DPI - Активен" : L"KILL F#CK DPI - Остановлен",
            _TRUNCATE);
        nid_.uFlags = NIF_TIP;
        Shell_NotifyIconW(NIM_MODIFY, &nid_);
    }
    if (hwnd_main_) {
        InvalidateRect(hwnd_main_, NULL, FALSE);
    }
}

void GuiManager::SetBypassState(bool active) {
    bypass_active_ = active;
    UpdateStatusText();
}

void GuiManager::ShowContextMenu(HWND hWnd) {
    POINT pt;
    GetCursorPos(&pt);
    HMENU hMenu = CreatePopupMenu();
    InsertMenuW(hMenu, 0, MF_BYPOSITION | MF_STRING, ID_TRAY_RESTORE, L"Открыть панель");
    InsertMenuW(hMenu, 1, MF_BYPOSITION | MF_STRING, ID_TRAY_TOGGLE, bypass_active_ ? L"Остановить обход" : L"Запустить обход");
    InsertMenuW(hMenu, 2, MF_BYPOSITION | MF_SEPARATOR, 0, NULL);
    InsertMenuW(hMenu, 3, MF_BYPOSITION | MF_STRING, ID_TRAY_EXIT, L"Выход");

    SetForegroundWindow(hWnd);
    TrackPopupMenu(hMenu, TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hWnd, NULL);
    PostMessageW(hWnd, WM_NULL, 0, 0);
    DestroyMenu(hMenu);
}

void GuiManager::DrawOwnerButton(LPDRAWITEMSTRUCT pDIS, const wchar_t* text, bool is_primary, bool is_danger) {
    HDC hdc = pDIS->hDC;
    RECT rc = pDIS->rcItem;
    bool is_pressed = (pDIS->itemState & ODS_SELECTED) != 0;

    COLORREF bg_color;
    COLORREF text_color = COL_TEXT_MAIN;
    COLORREF border_color;

    if (is_primary) {
        if (bypass_active_) {
            bg_color = is_pressed ? COL_BTN_RED_PR : COL_BTN_RED;
            border_color = RGB(192, 68, 68);
        } else {
            bg_color = is_pressed ? COL_BTN_GRN_PR : COL_BTN_GRN;
            border_color = RGB(52, 152, 92);
        }
    } else if (is_danger) {
        bg_color = is_pressed ? RGB(42, 26, 29) : RGB(31, 22, 25);
        border_color = RGB(68, 42, 46);
        text_color = RGB(229, 178, 178);
    } else {
        bg_color = is_pressed ? RGB(34, 39, 51) : COL_TILE;
        border_color = COL_BORDER_SOFT;
        text_color = RGB(214, 219, 228);
    }

    // Заливаем фон родителя под углами кнопки, чтобы не было белых артефактов
    HBRUSH hbr_parent = CreateSolidBrush(COL_BG);
    FillRect(hdc, &rc, hbr_parent);
    DeleteObject(hbr_parent);

    FillRoundRect(hdc, rc, 8, bg_color, border_color);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, text_color);
    SelectObject(hdc, is_primary ? hfont_bold_ : hfont_body_);
    DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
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

    // Акцентная метка-индикатор слева в шапке
    RECT rc_mark = { 20, 15, 24, 29 };
    HBRUSH hbr_mark = CreateSolidBrush(bypass_active_ ? COL_OK : COL_ERR);
    FillRect(mem_dc, &rc_mark, hbr_mark);
    DeleteObject(hbr_mark);

    SetBkMode(mem_dc, TRANSPARENT);
    SetTextColor(mem_dc, COL_TEXT_MAIN);
    HFONT old_font = (HFONT)SelectObject(mem_dc, hfont_header_);
    TextOutW(mem_dc, 32, 14, L"KILL F#CK DPI", 13);

    SetTextColor(mem_dc, COL_TEXT_MUTED);
    SelectObject(mem_dc, hfont_small_);
    TextOutW(mem_dc, 142, 16, L"C++17  /  WinDivert 2.2", 23);

    // Кнопка Свернуть [-]
    RECT rc_min = { width - kBtnWinWidth * 2, 1, width - kBtnWinWidth, kHeaderHeight };
    if (hovered_caption_btn_ == 1) {
        HBRUSH hbr_hov = CreateSolidBrush(RGB(32, 37, 48));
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

    // 3. Карточка статуса (24, 60, width - 24, 158)
    RECT rc_status = { 24, 60, width - 24, 158 };
    FillRoundRect(mem_dc, rc_status, 10, COL_CARD, COL_BORDER);

    // Пилюля статуса (слева вверху карточки)
    RECT rc_pill = { 40, 74, 166, 98 };
    FillRoundRect(mem_dc, rc_pill, 12,
        bypass_active_ ? COL_OK_BG : COL_ERR_BG,
        bypass_active_ ? RGB(36, 92, 58) : RGB(96, 40, 42));

    HBRUSH hbr_dot = CreateSolidBrush(bypass_active_ ? COL_OK : COL_ERR);
    HPEN hpen_dot = CreatePen(PS_SOLID, 1, bypass_active_ ? COL_OK : COL_ERR);
    HGDIOBJ dot_old_br = SelectObject(mem_dc, hbr_dot);
    HGDIOBJ dot_old_pen = SelectObject(mem_dc, hpen_dot);
    Ellipse(mem_dc, 50, 82, 58, 90);
    SelectObject(mem_dc, dot_old_br);
    SelectObject(mem_dc, dot_old_pen);
    DeleteObject(hbr_dot);
    DeleteObject(hpen_dot);

    SetTextColor(mem_dc, bypass_active_ ? RGB(92, 208, 138) : RGB(224, 114, 114));
    SelectObject(mem_dc, hfont_sub_);
    TextOutW(mem_dc, 64, 79, bypass_active_ ? L"ОБХОД АКТИВЕН" : L"ОСТАНОВЛЕН", bypass_active_ ? 13 : 10);

    SetTextColor(mem_dc, COL_TEXT_MAIN);
    SelectObject(mem_dc, hfont_bold_);
    TextOutW(mem_dc, 180, 78, L"Десинхронизация ТСПУ и защита соединений", 41);

    SetTextColor(mem_dc, COL_TEXT_SEC);
    SelectObject(mem_dc, hfont_body_);
    TextOutW(mem_dc, 40, 110, L"YouTube 4K  •  Discord Voice & Media  •  Заблокированные домены", 63);
    SetTextColor(mem_dc, COL_TEXT_MUTED);
    TextOutW(mem_dc, 40, 130, L"Игровые порты CS2 / FACEIT / Xplay (27000-27100): прямой пропуск 0 ms", 69);

    // 4. Подпись над селектором стратегии
    SetTextColor(mem_dc, COL_TEXT_MUTED);
    SelectObject(mem_dc, hfont_small_);
    TextOutW(mem_dc, 24, 178, L"СТРАТЕГИЯ ДЕСИНХРОНИЗАЦИИ", 25);

    // 5. Нижний колонтитул
    SetTextColor(mem_dc, COL_TEXT_MUTED);
    SelectObject(mem_dc, hfont_small_);
    TextOutW(mem_dc, 24, 350, L"При закрытии окна драйвер WinDivert автоматически выгружается из ядра.", 70);

    SelectObject(mem_dc, old_font);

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
                ShowWindow(hWnd, SW_MINIMIZE);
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

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hWnd, &ps);
            gui.PaintWindow(hWnd, hdc, kWinWidth, kWinHeight);
            EndPaint(hWnd, &ps);
            return 0;
        }

        case WM_DRAWITEM: {
            LPDRAWITEMSTRUCT pDIS = (LPDRAWITEMSTRUCT)lParam;
            if (pDIS->CtlID == ID_BTN_TOGGLE) {
                gui.DrawOwnerButton(pDIS, gui.bypass_active_ ? L"Остановить обход DPI" : L"Включить обход DPI", true);
                return TRUE;
            } else if (pDIS->CtlID == ID_BTN_VERIFY) {
                gui.DrawOwnerButton(pDIS, L"Проверить сеть", false);
                return TRUE;
            } else if (pDIS->CtlID == ID_BTN_SERVICE) {
                gui.DrawOwnerButton(pDIS, L"Сброс драйвера", false, true);
                return TRUE;
            } else if (pDIS->CtlID == ID_BTN_CONFIG) {
                gui.DrawOwnerButton(pDIS, L"Настройки (config)", false);
                return TRUE;
            }
            break;
        }

        case WM_COMMAND: {
            int wmId = LOWORD(wParam);
            int code = HIWORD(wParam);

            if (wmId == ID_COMBO_PRESET && code == CBN_SELCHANGE) {
                int sel = (int)SendMessageW(gui.hwnd_combo_preset_, CB_GETCURSEL, 0, 0);
                std::string strat = "fake_disorder";
                std::string fooling = "badseq";
                if (sel == 0) {
                    strat = "fake_disorder";
                    fooling = "badseq";
                } else if (sel == 1) {
                    strat = "fake_split2";
                    fooling = "badseq";
                } else if (sel == 2) {
                    strat = "disorder";
                    fooling = "badseq";
                }

                kfdpi::ConfigManager::Instance().SetPreset(strat, fooling);

                if (gui.bypass_active_) {
                    stop_divert();
                    start_divert_worker();
                    gui.SetBypassState(true);
                }
            } else if (wmId == ID_BTN_TOGGLE || wmId == ID_TRAY_TOGGLE) {
                if (gui.bypass_active_) {
                    stop_divert();
                    gui.SetBypassState(false);
                } else {
                    start_divert_worker();
                    gui.SetBypassState(true);
                }
                InvalidateRect(gui.hwnd_btn_toggle_, NULL, TRUE);
            } else if (wmId == ID_BTN_VERIFY) {
                ShellExecuteW(NULL, L"open", L"powershell.exe", L"-NoProfile -ExecutionPolicy Bypass -File verify.ps1", NULL, SW_NORMAL);
            } else if (wmId == ID_BTN_SERVICE) {
                stop_divert();
                ServiceController::ForceUnloadWinDivertKernelDriver();
                gui.SetBypassState(false);
                InvalidateRect(gui.hwnd_btn_toggle_, NULL, TRUE);
                MessageBoxW(hWnd, L"Драйвер WinDivert успешно выгружен из ядра Windows.\nСетевой стек работает в штатном режиме.", L"Сброс выполнен", MB_OK | MB_ICONINFORMATION);
            } else if (wmId == ID_BTN_CONFIG) {
                ShellExecuteW(NULL, L"open", L"notepad.exe", L"config.ini", NULL, SW_NORMAL);
            } else if (wmId == ID_TRAY_RESTORE) {
                ShowWindow(hWnd, SW_SHOW);
                ShowWindow(hWnd, SW_RESTORE);
                SetForegroundWindow(hWnd);
            } else if (wmId == ID_TRAY_EXIT) {
                PostMessageW(hWnd, WM_CLOSE, 0, 0);
            }
            break;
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

        case WM_DIVERT_FAILED: {
            DWORD err = static_cast<DWORD>(wParam);
            gui.SetBypassState(false);
            InvalidateRect(gui.hwnd_btn_toggle_, NULL, TRUE);

            const bool is_admin = ServiceController::IsAdmin();
            wchar_t sys_err[256] = L"";
            FormatMessageW(
                FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                NULL, err, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                sys_err, 255, NULL
            );

            const wchar_t* hint = nullptr;
            if (!is_admin) {
                hint = L"Запустите программу от имени администратора.";
            } else if (err == ERROR_FILE_NOT_FOUND) {
                hint = L"Не найдены WinDivert.dll или WinDivert64.sys рядом с dpi_bypass.exe.";
            } else if (err == 433) {
                hint = L"Драйвер WinDivert уже занят другим процессом (например, zapret / winws.exe).\nЗакройте сторонний обход DPI, нажмите \"Сброс драйвера\" и включите снова.";
            } else if (err == 577 || err == 654 || err == 1275) {
                hint = L"Драйвер WinDivert заблокирован антивирусом, целостностью памяти (HVCI) или старой версией.\nНажмите \"Сброс драйвера\" и попробуйте снова.";
            } else if (err == ERROR_SERVICE_DISABLED || err == ERROR_SERVICE_MARKED_FOR_DELETE || err == ERROR_SERVICE_ALREADY_RUNNING) {
                hint = L"Служба WinDivert занята или не завершила выгрузку.\nНажмите \"Сброс драйвера\" и включите обход повторно.";
            } else if (err == ERROR_INVALID_PARAMETER) {
                hint = L"Фильтр WinDivert не принят: проверьте target_ports в config.ini.";
            } else {
                hint = L"Права администратора есть, но Windows/антивирус заблокировал запуск WinDivert64.sys.\nПроверьте антивирус (Windows Defender) и нажмите \"Сброс драйвера\".";
            }

            wchar_t msg[768];
            swprintf_s(msg, L"Не удалось запустить WinDivert (код %lu: %s)\n\n%s", err, sys_err, hint);
            MessageBoxW(hWnd, msg, L"Обход DPI не запущен", MB_OK | MB_ICONERROR);
            break;
        }

        case WM_CLOSE:
            stop_divert();
            DestroyWindow(hWnd);
            return 0;

        case WM_DESTROY:
            stop_divert();
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(hWnd, message, wParam, lParam);
    }
    return 0;
}

} // namespace kfdpi
