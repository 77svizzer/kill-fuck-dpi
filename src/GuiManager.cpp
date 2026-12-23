#include "GuiManager.hpp"
#include "ConfigManager.hpp"
#include "MatchRoute.hpp"
#include <mmsystem.h>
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
#define ID_THEME        1006
#define ID_LOGIN        1007
#define ID_AUTO_ENABLE  1008
#define ID_SOUND        1009
#define ID_FACEIT       1014
#define ID_MATCH        1015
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
constexpr COLORREF WHITE = RGB(255,255,255);
struct Palette {
    COLORREF bg, card, border, text, secondary, blue, track, hover, knob;
};
constexpr Palette day{WHITE, RGB(239,246,255), RGB(208,226,250), RGB(12,48,103),
    RGB(60,94,147), RGB(0,93,224), RGB(225,237,254), RGB(212,231,255), RGB(151,183,226)};
constexpr Palette night{RGB(9,18,37), RGB(17,34,63), RGB(39,65,106), RGB(222,237,255),
    RGB(158,188,231), RGB(73,153,255), RGB(23,44,80), RGB(32,59,101), RGB(65,92,134)};
Palette colors = day;

COLORREF Mix(COLORREF a, COLORREF b, double t) {
    auto channel = [t](int x, int y) { return std::lround(x + (y - x) * t); };
    return RGB(channel(GetRValue(a), GetRValue(b)), channel(GetGValue(a), GetGValue(b)),
               channel(GetBValue(a), GetBValue(b)));
}

void UpdateColors(double t) {
    colors = {Mix(day.bg, night.bg, t), Mix(day.card, night.card, t),
              Mix(day.border, night.border, t), Mix(day.text, night.text, t),
              Mix(day.secondary, night.secondary, t), Mix(day.blue, night.blue, t),
              Mix(day.track, night.track, t), Mix(day.hover, night.hover, t),
              Mix(day.knob, night.knob, t)};
}
void ClickSound(bool downTone = false) {
    PlaySoundW(MAKEINTRESOURCEW(downTone ? 105 : 104), GetModuleHandleW(nullptr),
               SND_RESOURCE | SND_ASYNC | SND_NODEFAULT);
}
constexpr auto appearance = L".\\appearance.ini";
constexpr auto loginKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr auto loginName = L"KillFuckDpi";

std::wstring LoginCommand() {
    wchar_t path[MAX_PATH]{};
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!length || length + 8 >= MAX_PATH) return {};
    return std::wstring(L"\"") + path + L"\" --gui";
}

bool StartsAtLogin() {
    wchar_t saved[MAX_PATH]{};
    DWORD size = sizeof(saved);
    return RegGetValueW(HKEY_CURRENT_USER, loginKey, loginName, RRF_RT_REG_SZ,
                        nullptr, saved, &size) == ERROR_SUCCESS &&
           saved[0] && _wcsicmp(saved, LoginCommand().c_str()) == 0;
}

bool SetLoginStart(bool enable) {
    if (!enable) {
        if (!StartsAtLogin()) return true;
        return RegDeleteKeyValueW(HKEY_CURRENT_USER, loginKey, loginName) == ERROR_SUCCESS;
    }
    const auto command = LoginCommand();
    return !command.empty() && RegSetKeyValueW(HKEY_CURRENT_USER, loginKey, loginName, REG_SZ,
        command.c_str(), static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}
constexpr UINT_PTR THEME_TIMER = 3;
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
    for (auto handle : font_resources_)
        if (handle) RemoveFontMemResourceEx(handle);
    if (hbr_bg_) DeleteObject(hbr_bg_);
}

int GuiManager::Run(HINSTANCE hInstance, int nCmdShow) {
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return 1;
    INITCOMMONCONTROLSEX icex = { sizeof(icex), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icex);

    const wchar_t CLASS_NAME[] = L"KillFuckDpiGuiWindow";

    dark_ = GetPrivateProfileIntW(L"Panel", L"Dark", 0, appearance) != 0;
    loginStart_ = StartsAtLogin();
    autoEnable_ = GetPrivateProfileIntW(L"Panel", L"AutoEnable", 1, appearance) != 0;
    sound_ = GetPrivateProfileIntW(L"Panel", L"Sound", 1, appearance) != 0;
    themeMix_ = dark_ ? 1.0 : 0.0;
    UpdateColors(themeMix_);
    hbr_bg_ = CreateSolidBrush(colors.bg);
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(101));
    wc.hIconSm = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(101), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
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
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd_main_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner)))) {
        MARGINS shadow{1, 1, 1, 1};
        DwmExtendFrameIntoClientArea(hwnd_main_, &shadow);
    } else {
        HRGN region = CreateRoundRectRgn(0, 0, kWinWidth + 1, kWinHeight + 1, 36, 36);
        if (region && !SetWindowRgn(hwnd_main_, region, TRUE)) DeleteObject(region);
    }

    for (int i = 0; i < 2; ++i) {
        HRSRC res = FindResourceW(hInstance, MAKEINTRESOURCEW(102 + i), MAKEINTRESOURCEW(10));
        if (!res) continue;
        auto data = LockResource(LoadResource(hInstance, res));
        DWORD count = 0;
        if (data) font_resources_[i] = AddFontMemResourceEx(data, SizeofResource(hInstance, res), nullptr, &count);
    }
    const wchar_t* family = font_resources_[0] && font_resources_[1] ? L"Manrope" : L"Segoe UI";
    auto font = [family](int size, int weight) {
        return CreateFontW(-size, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, family);
    };
    hfont_header_ = font(15, FW_BOLD);
    hfont_title_ = font(26, FW_BOLD);
    hfont_sub_ = font(22, FW_BOLD);
    hfont_bold_ = font(14, FW_BOLD);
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
    button(ID_SCOPE, L"Только по спискам", 24, 368, 270, 68);
    button(ID_FACEIT, L"FACEIT / CS2", 306, 368, 270, 68);
    button(ID_LOGIN, L"Автозагрузка", 24, 448, 270, 68);
    button(ID_AUTO_ENABLE, L"Автовключение", 306, 448, 270, 68);
    button(ID_BTN_CONFIG, L"Настройки", 24, 536, 129, 40);
    button(ID_BTN_RELOAD, L"Перечитать", 165, 536, 129, 40);
    button(ID_BTN_VERIFY, L"Проверить сеть", 306, 536, 129, 40);
    button(ID_MATCH, L"Сервер FACEIT", 447, 536, 129, 40);
    button(ID_SOUND, L"Звук", 208, 4, 117, 36);

    button(ID_THEME, L"Тёмная тема", 334, 4, 160, 36);
    CreateTrayIcon(hwnd_main_);
    SetTimer(hwnd_main_, 1, 500, NULL);
    if (autoEnable_) Toggle();
    else SetState(State::Stopped);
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
    nid_.hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(hWnd, GCLP_HICONSM));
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
    } else if (command == ID_FACEIT) {
        ok = manager.SetFaceitMode(!current.faceit_mode);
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
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK)
        SendMessageW(GetParent(button), WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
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
        if (now >= motion.switched + 180 &&
            (!motion.down || (!motion.up && now >= motion.down + 85))) KillTimer(button, MOTION_TIMER);
        InvalidateRect(button, nullptr, FALSE);
        return 0;
    } else if (msg == WM_NCDESTROY) {
        KillTimer(button, MOTION_TIMER);
        RemoveWindowSubclass(button, ButtonProc, subclass);
    }
    return DefSubclassProc(button, msg, key, data);
}

void GuiManager::AnimateTheme() {
    const double t = (std::min)(1.0, (GetTickCount64() - themeStart_) / 260.0);
    themeMix_ = themeFrom_ + ((dark_ ? 1.0 : 0.0) - themeFrom_) * t * t * (3 - 2 * t);
    UpdateColors(themeMix_);
    if (t >= 1.0) KillTimer(hwnd_main_, THEME_TIMER);
    RedrawWindow(hwnd_main_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void GuiManager::StyleMatchWindow(HWND dialog) {
    BOOL dark = dark_;
    DwmSetWindowAttribute(dialog, 20, &dark, sizeof(dark));
    SetWindowSubclass(dialog, [](HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) -> LRESULT {
        switch (msg) {
            case WM_DRAWITEM:
                Instance().DrawOwnerButton(reinterpret_cast<LPDRAWITEMSTRUCT>(lp));
                return TRUE;
            case WM_CTLCOLORDLG:
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLOREDIT:
            case WM_CTLCOLORLISTBOX: {
                auto dc = reinterpret_cast<HDC>(wp);
                auto bg = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX ? colors.card : colors.bg;
                SetTextColor(dc, colors.text);
                SetBkColor(dc, bg);
                SetDCBrushColor(dc, bg);
                return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
            }
        }
        return DefSubclassProc(w, msg, wp, lp);
    }, 1, 0);
    for (auto child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        auto id = GetDlgCtrlID(child);
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(
            id == 113 ? hfont_bold_ : hfont_body_), FALSE);
    }
    matchMotions_ = {};
    size_t i = 0;
    for (int id : {112, 115, 116, 117, IDCANCEL}) {
        auto button = GetDlgItem(dialog, id);
        SetWindowSubclass(button, ButtonProc, 1, reinterpret_cast<DWORD_PTR>(&matchMotions_.at(i++)));
        SendMessageW(button, BM_SETSTYLE, BS_OWNERDRAW, TRUE);
    }
    SendMessageW(dialog, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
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
    const bool primary = id == ID_BTN_TOGGLE || id == 117;
    const bool strategy = id >= ID_STRATEGY && id < ID_STRATEGY + std::size(strategies);
    const bool selected = strategy && cfg.strategy == strategies[id - ID_STRATEGY].value;
    const bool header = id == ID_THEME || id == ID_SOUND;
    const auto background = id == ID_BTN_TOGGLE ? colors.card : strategy ? colors.track : colors.bg;
    auto bg = CreateSolidBrush(background);
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    const auto amount = PressAmount(motion, GetTickCount64());
    const bool setting = id == ID_LOGIN || id == ID_AUTO_ENABLE || id == ID_SCOPE || id == ID_FACEIT;
    const float scale = 1.f - static_cast<float>(amount) * (setting ? .025f : .08f);
    SetGraphicsMode(dc, GM_ADVANCED);
    XFORM xf{scale, 0, 0, scale, rc.right * (1-scale)/2, rc.bottom * (1-scale)/2};
    SetWorldTransform(dc, &xf);

    COLORREF fill = strategy && !selected ? colors.track : colors.card;
    COLORREF ink = primary || selected ? WHITE : strategy ? colors.secondary : colors.text;
    if (motion.hover) fill = colors.hover;
    if (primary) fill = motion.hover ? RGB(0, 119, 239) : RGB(0, 99, 224);
    if (selected) fill = RGB(20, 107, 227);
    if (header) fill = colors.bg;
    if (item->itemState & ODS_DISABLED) {
        fill = colors.bg;
        ink = Mix(colors.secondary, colors.bg, .37);
    }
    // GDI+ draws the silhouette in device pixels. Text follows the DC transform.
    RECT face = rc;
    InflateRect(&face, -static_cast<int>(std::round(xf.eDx)), -static_cast<int>(std::round(xf.eDy)));
    ModifyWorldTransform(dc, nullptr, MWT_IDENTITY);
    FillRoundRect(dc, face, strategy ? 18 : setting ? 30 : 24, fill,
                  primary || strategy || header ? fill : colors.border);
    SetWorldTransform(dc, &xf);
    wchar_t caption[90]{};
    GetWindowTextW(item->hwndItem, caption, 90);
    if (id == ID_THEME) {
        Label(dc, hfont_body_, colors.text, {5, 0, 101, 36}, caption, DT_CENTER);
        const auto track = Mix(day.knob, RGB(28, 121, 250), themeMix_);
        const int x = 109 + static_cast<int>(std::round(20 * themeMix_));
        FillRoundRect(dc, {106, 6, 150, 30}, 23, track, track);
        FillRoundRect(dc, {x, 9, x + 18, 27}, 17, WHITE, WHITE);
    } else if (setting || id == ID_SOUND) {
        bool enabled = sound_;
        const wchar_t* subtitle = nullptr;
        switch (id) {
            case ID_LOGIN: enabled = loginStart_; subtitle = L"При входе в Windows"; break;
            case ID_AUTO_ENABLE: enabled = autoEnable_; subtitle = L"Обход при запуске"; break;
            case ID_SCOPE: enabled = cfg.listed_only; subtitle = L"Только сайты из списков"; break;
            case ID_FACEIT: enabled = cfg.faceit_mode; subtitle = L"UDP без обработки"; break;
        }
        if (subtitle) {
            Label(dc, hfont_bold_, colors.text, {18, 8, 201, 33}, caption);
            Label(dc, hfont_small_, colors.secondary, {18, 32, 201, 56}, subtitle);
        } else Label(dc, hfont_body_, colors.text, {3, 0, 60, 36}, caption, DT_CENTER);
        double t = (std::min)(1.0, (GetTickCount64() - motion.switched) / 180.0);
        t = t * t * (3 - 2 * t);
        if (!enabled) t = 1 - t;
        const auto track = Mix(colors.knob, RGB(28, 121, 250), t);
        const int left = header ? 62 : 206, y = header ? 6 : 22;
        const int x = left + 3 + static_cast<int>(std::round(20 * t));
        FillRoundRect(dc, {left,y,left+44,y+24}, 23, track, track);
        FillRoundRect(dc, {x,y+3,x+18,y+21}, 17, WHITE, WHITE);
    } else {
        Label(dc, primary || selected ? hfont_bold_ : hfont_body_, ink, rc, caption, DT_CENTER);
    }
    if ((item->itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS &&
        !(SendMessageW(GetParent(item->hwndItem), WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        const int cx = rc.right / 2;
        COLORREF mark = primary || selected ? WHITE : colors.blue;
        FillRoundRect(dc, {cx-10,rc.bottom-6,cx+10,rc.bottom-3}, 3, mark, mark);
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
    HBRUSH hbr_bg = CreateSolidBrush(colors.bg);
    FillRect(mem_dc, &rc_full, hbr_bg);
    DeleteObject(hbr_bg);

    // The compositor clips the outer corners. Keep the title bar on the same surface.
    HGDIOBJ old_pen;
    HPEN hpen_line = CreatePen(PS_SOLID, 1, colors.border);
    old_pen = SelectObject(mem_dc, hpen_line);
    MoveToEx(mem_dc, 1, kHeaderHeight, NULL);
    LineTo(mem_dc, width - 1, kHeaderHeight);
    SelectObject(mem_dc, old_pen);
    DeleteObject(hpen_line);

    auto logo = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101),
        IMAGE_ICON, 24, 24, LR_SHARED));
    DrawIconEx(mem_dc, 24, 10, logo, 24, 24, 0, nullptr, DI_NORMAL);
    Label(mem_dc, hfont_header_, colors.text, {56, 0, 300, 44}, L"KILL F#CK DPI");
    // Кнопка Свернуть [-]
    RECT rc_min = { width - kBtnWinWidth * 2, 1, width - kBtnWinWidth, kHeaderHeight };
    if (hovered_caption_btn_ == 1) {
        HBRUSH hbr_hov = CreateSolidBrush(colors.track);
        FillRect(mem_dc, &rc_min, hbr_hov);
        DeleteObject(hbr_hov);
    }
    HPEN hpen_cap = CreatePen(PS_SOLID, 1, colors.secondary);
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
        HBRUSH hbr_cls = CreateSolidBrush(colors.hover);
        FillRect(mem_dc, &rc_close, hbr_cls);
        DeleteObject(hbr_cls);
    }
    HPEN hpen_cls = CreatePen(PS_SOLID, 1, hovered_caption_btn_ == 2 ? colors.text : colors.secondary);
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
    FillRoundRect(mem_dc, {24, 62, 576, 230}, 36, colors.card, colors.border);
    const bool running = state_ == State::Running;
    auto accent = running ? colors.blue : state_ == State::Failed ? colors.text : colors.secondary;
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
    Label(mem_dc, hfont_title_, colors.text, {106, 76, 407, 116}, title);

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
    Label(mem_dc, hfont_body_, state_ == State::Failed ? accent : colors.secondary,
          {107, 114, 409, 142}, detail);
    FillRoundRect(mem_dc, {46, 155, 554, 156}, 1, colors.border, colors.border);

    auto metric = [&](int x, const wchar_t* name, uint64_t count) {
        Label(mem_dc, hfont_small_, colors.secondary, {x, 169, x + 155, 187}, name);
        Label(mem_dc, hfont_sub_, colors.text, {x, 185, x + 155, 218}, std::to_wstring(count).c_str());
    };
    metric(46, L"Разделено ClientHello", g_stat_tls.load());
    metric(220, L"Отклонено UDP 443", g_stat_quic.load());
    metric(394, L"UDP на портах связи", g_stat_discord_voice.load());

    FillRoundRect(mem_dc, {24, 274, 576, 320}, 26, colors.track, colors.track);
    Label(mem_dc, hfont_bold_, colors.text, {24, 238, 210, 270}, L"Стратегия TCP");
    const auto info = L"Разделение: " + std::wstring(cfg.split_position.begin(), cfg.split_position.end());
    Label(mem_dc, hfont_small_, colors.secondary, {220, 238, 576, 270}, info.c_str(), DT_RIGHT);
    for (const auto& strategy : strategies) {
        if (cfg.strategy == strategy.value)
            Label(mem_dc, hfont_body_, colors.secondary, {25, 328, 576, 358}, strategy.detail);
    }
    Label(mem_dc, hfont_small_, colors.secondary, {24, 580, 576, 616},
          HasMatchRoute() ? L"Маршрут FACEIT включён до выхода. Управление в «Сервер FACEIT»." :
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
            if (pt.x >= 208 && pt.x < 494 && pt.y >= 4 && pt.y < 40) return HTCLIENT;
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
            if (hit && gui.sound_) ClickSound(true);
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
            if (wParam == 4) {
                if (!HasMatchRoute()) {
                    KillTimer(hWnd, 4);
                    InvalidateRect(hWnd, nullptr, FALSE);
                }
                return 0;
            }
            if (wParam == THEME_TIMER) {
                gui.AnimateTheme();
                return 0;
            }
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
            if (lParam && HIWORD(wParam) == BN_CLICKED && gui.sound_ && id != ID_SOUND)
                ClickSound(id == ID_BTN_TOGGLE && gui.Busy());
            if (id == ID_MATCH) {
                ShowMatchRoute(hWnd, gui.sound_ ? ClickSound : nullptr);
                if (HasMatchRoute()) SetTimer(hWnd, 4, 15000, nullptr);
                InvalidateRect(hWnd, nullptr, FALSE);
                return 0;
            }
            if (id == ID_LOGIN || id == ID_AUTO_ENABLE || id == ID_SOUND || id == ID_SCOPE || id == ID_FACEIT) {
                if (id == ID_SCOPE || id == ID_FACEIT) {
                    gui.Apply(id);
                } else {
                    const bool login = id == ID_LOGIN;
                    bool& flag = login ? gui.loginStart_ : id == ID_SOUND ? gui.sound_ : gui.autoEnable_;
                    const bool saved = login ? SetLoginStart(!flag) :
                        WritePrivateProfileStringW(L"Panel", id == ID_SOUND ? L"Sound" : L"AutoEnable",
                                                   flag ? L"0" : L"1", appearance) != FALSE;
                    if (!saved) {
                        MessageBoxW(hWnd, login ? L"Не удалось изменить автозагрузку Windows." :
                            L"Не удалось сохранить настройку в appearance.ini.", L"KILL F#CK DPI", MB_ICONWARNING);
                        return 0;
                    }
                    flag = !flag;
                    if (id == ID_SOUND && flag) ClickSound();
                }
                HWND button = GetDlgItem(hWnd, id);
                DWORD_PTR ref = 0;
                if (GetWindowSubclass(button, ButtonProc, 1, &ref)) {
                    reinterpret_cast<Motion*>(ref)->switched = GetTickCount64();
                    SetTimer(button, MOTION_TIMER, 15, nullptr);
                }
                InvalidateRect(button, nullptr, FALSE);
            } else if (id == ID_THEME) {
                gui.dark_ = !gui.dark_;
                gui.themeFrom_ = gui.themeMix_;
                gui.themeStart_ = GetTickCount64();
                SetTimer(hWnd, THEME_TIMER, 15, nullptr);
                if (!WritePrivateProfileStringW(L"Panel", L"Dark", gui.dark_ ? L"1" : L"0", appearance))
                    MessageBoxW(hWnd, L"Не удалось сохранить тему в appearance.ini.", L"Тема", MB_ICONWARNING);
            } else if (id == ID_BTN_RELOAD ||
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
            if (!ReleaseMatchRoute(hWnd)) return 0;
            DestroyWindow(hWnd);
            return 0;

        case WM_DESTROY:
            KillTimer(hWnd, THEME_TIMER);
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
