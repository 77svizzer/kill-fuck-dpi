#include "GuiManager.hpp"
#include "ConfigManager.hpp"
#include "MatchRoute.hpp"
#include "windivert.h"
#include <atomic>
#include <filesystem>
#include <fstream>
#undef NDEBUG
#include <cassert>

// Exercise the real window on its UI thread without opening a network driver.
std::atomic<uint64_t> g_stat_tls{1248}, g_stat_quic{36}, g_stat_discord_voice{215};
static bool running = false;
static DWORD error = 0;
static int starts = 0;
static bool manual = false;
void start_divert_worker() { running = true; ++starts; }
void stop_divert() { running = false; }
bool is_divert_running() { return running; }
DWORD divert_error() { return error; }

static int Capture(HWND window, const char* path = "../panel.bmp") {
    RECT rect{};
    GetClientRect(window, &rect);
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO info{};
    auto& hdr = info.bmiHeader;
    hdr.biSize = sizeof(hdr);
    hdr.biWidth = rect.right;
    hdr.biHeight = rect.bottom;
    hdr.biPlanes = 1;
    hdr.biBitCount = 32;
    void* pixels = nullptr;
    auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    assert(bitmap);
    auto old = SelectObject(dc, bitmap);
    SendMessageW(window, WM_PRINT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_CHILDREN | PRF_ERASEBKGND);
    GdiFlush();
    BITMAPFILEHEADER file{};
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof(file) + sizeof(hdr);
    file.bfSize = file.bfOffBits + rect.right * rect.bottom * 4;
    int blueWidth = 0;
    for (int x = 410; x < 554; ++x) {
        COLORREF color = GetPixel(dc, x, 96);
        if (GetBValue(color) > GetRValue(color) + 60) ++blueWidth;
    }
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<char*>(&file), sizeof(file));
    out.write(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    out.write(static_cast<char*>(pixels), file.bfSize - file.bfOffBits);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    return blueWidth;
}

static BOOL CALLBACK CheckMatchDialog(HWND dialog, LPARAM) {
    if (!GetDlgItem(dialog, 111)) return TRUE;
    auto enabled = [=](int id) { return IsWindowEnabled(GetDlgItem(dialog, id)); };
    auto click = [=](int id) { SendMessageW(GetDlgItem(dialog,id), BM_CLICK, 0, 0); };
    assert(!enabled(115) && !enabled(116));
    SetDlgItemTextW(dialog, 111, L"127.0.0.1:27015");
    click(112);
    assert(!enabled(115));
    SetDlgItemTextW(dialog, 111, L"1.1.1.1");
    click(112); // only a local OS routing-table lookup
    Capture(dialog, "../server.bmp");
    click(117); // no port, so no driver
    wchar_t result[256]{};
    GetDlgItemTextW(dialog, 118, result, 256);
    assert(wcsstr(result, L"с портом"));
    SetDlgItemTextW(dialog,111,L"");
    assert(!enabled(115));
    PostMessageW(dialog, WM_CLOSE, 0, 0);
    return FALSE;
}

static BOOL CALLBACK Exercise(HWND window, LPARAM) {
    wchar_t name[80]{};
    GetClassNameW(window, name, 80);
    if (wcscmp(name, L"KillFuckDpiGuiWindow") != 0) return TRUE;
    assert(GetClassLongPtrW(window, GCLP_HICONSM));
    assert(GetClassLongPtrW(window, GCLP_HICON));
    auto click = [&](int id) {
        HWND button = GetDlgItem(window, id);
        assert(button);
        SendMessageW(button, BM_CLICK, 0, 0);
    };
    SendMessageW(window, WM_TIMER, 1, 0);
    if (manual) {
        assert(!running && starts == 0);
        click(1008);
        assert(GetPrivateProfileIntW(L"Panel", L"AutoEnable", 0, L".\\appearance.ini") == 1);
        assert(!running && starts == 0);
        click(1001);
        assert(running && starts == 1);
        PostMessageW(window, WM_CLOSE, 0, 0);
        return FALSE;
    }
    assert(running && starts == 1);
    const int normal = Capture(window);
    click(1009);
    assert(GetPrivateProfileIntW(L"Panel", L"Sound", 1, L".\\appearance.ini") == 0);
    SetTimer(nullptr, 0, 100, [](HWND, UINT, UINT_PTR id, DWORD) {
        KillTimer(nullptr, id);
        EnumThreadWindows(GetCurrentThreadId(), CheckMatchDialog, 0);
    });
    click(1015);
    assert(!kfdpi::HasMatchRoute());
    click(1008);
    assert(GetPrivateProfileIntW(L"Panel", L"AutoEnable", 1, L".\\appearance.ini") == 0);
    click(1007);
    constexpr auto key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    wchar_t cmd[MAX_PATH]{};
    DWORD size = sizeof(cmd);
    assert(RegGetValueW(HKEY_CURRENT_USER, key, L"KillFuckDpi", RRF_RT_REG_SZ, nullptr, cmd, &size) == ERROR_SUCCESS);
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    assert(std::wstring(cmd) == std::wstring(L"\"") + path + L"\" --gui");
    click(1007);
    assert(RegGetValueW(HKEY_CURRENT_USER, key, L"KillFuckDpi", RRF_RT_REG_SZ, nullptr, cmd, &size) == ERROR_FILE_NOT_FOUND);
    click(1008);
    click(1006);
    Sleep(300);
    SendMessageW(window, WM_TIMER, 3, 0);
    Capture(window, "../dark.bmp");
    assert(GetPrivateProfileIntW(L"Panel", L"Dark", 0, L".\\appearance.ini") == 1);
    click(1006);
    Sleep(300);
    SendMessageW(window, WM_TIMER, 3, 0);
    assert(running && starts == 1);
    assert(GetPrivateProfileIntW(L"Panel", L"Dark", 1, L".\\appearance.ini") == 0);
    {
        auto toggle = GetDlgItem(window, 1001);
        SendMessageW(window, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0);
        SendMessageW(toggle, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 20));
        assert(SendMessageW(window, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
        Sleep(110);
        const int held = Capture(window, "../held.bmp");
        assert(held > 0 && held < normal);
        SendMessageW(toggle, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(-10, -10));
        SendMessageW(toggle, WM_LBUTTONUP, 0, MAKELPARAM(-10, -10));
        Sleep(240);
        assert(Capture(window, "../released.bmp") == normal);
        assert(running && starts == 1);
        SendMessageW(toggle, WM_KEYDOWN, VK_SPACE, 0);
        SendMessageW(toggle, WM_KEYUP, VK_SPACE, 0);
        Sleep(85);
        assert(Capture(window, "../tap.bmp") < normal);
        assert(!running);
        click(1001);
        assert(running && starts == 2);
    }
    click(1013);
    assert(starts == 3 && kfdpi::ConfigManager::Instance().Get().strategy == "split2");
    click(1005);
    assert(starts == 4 && kfdpi::ConfigManager::Instance().Get().listed_only);
    click(1001);
    assert(!running);
    click(1002);
    assert(!running && starts == 4);
    click(1014);
    assert(!running && starts == 4 && kfdpi::ConfigManager::Instance().Get().faceit_mode);
    click(1014);
    assert(!kfdpi::ConfigManager::Instance().Get().faceit_mode);
    click(1001);
    error = ERROR_ACCESS_DENIED;
    running = false;
    SendMessageW(window, WM_TIMER, 1, 0);
    error = 0;
    click(1001);
    assert(running && starts == 6);
    PostMessageW(window, WM_CLOSE, 0, 0);
    return FALSE;
}

int main(int argc, char**) {
    for (int id : {104,105}) {
        const auto wave = FindResourceW(nullptr, MAKEINTRESOURCEW(id), L"WAVE");
        assert(wave && SizeofResource(nullptr,wave) > 44);
    }
    for (auto bad : {L"127.0.0.1:27015", L"10.0.0.1:123", L"1.1.1.1:0", L"1.1.1.1:65536",
                     L"1.1.1.1", L"1.1.1.1:15; password x", L"224.0.0.1:99", L"badhost:23"})
        assert(kfdpi::MatchFilter(bad).empty());
    auto filter = kfdpi::MatchFilter(L" connect 1.1.1.1:27015 ");
    assert(filter.find("ip.DstAddr == 1.1.1.1") != std::string::npos);
    assert(filter.find("udp.SrcPort == 27015") != std::string::npos);
    assert(WinDivertHelperCompileFilter(filter.c_str(), WINDIVERT_LAYER_NETWORK, nullptr, 0, nullptr, nullptr));
    // A synthetic IPv4 UDP pair. No sockets or live packets are used here.
    unsigned char udp[] = {0x45,0,0,29, 0,0,0,0, 64,17,0,0, 10,0,0,1, 1,1,1,1,
                           0xc3,0x50, 0x69,0x87, 0,9,0,0, 1};
    WINDIVERT_ADDRESS direction{};
    direction.Outbound = 1;
    auto matches = [&]() { return WinDivertHelperEvalFilter(filter.c_str(), udp, sizeof(udp), &direction); };
    assert(matches());
    udp[23]++;
    assert(!matches());
    udp[23]--;
    for (int j = 0; j < 4; ++j) std::swap(udp[12+j],udp[16+j]);
    std::swap(udp[20],udp[22]);
    std::swap(udp[21],udp[23]);
    assert(!matches());
    direction.Outbound = 0;
    assert(matches());
    udp[15]++;
    assert(!matches());
    manual = argc > 1;
    // Redirect only this process's HKCU so clicks never change real startup entries.
    const auto testKey = L"Software\\KfdpiGuiTest-" + std::to_wstring(GetCurrentProcessId());
    HKEY sandbox{};
    DWORD disposition{};
    assert(RegCreateKeyExW(HKEY_CURRENT_USER, testKey.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS,
                          nullptr, &sandbox, &disposition) == ERROR_SUCCESS);
    assert(disposition == REG_CREATED_NEW_KEY);
    assert(RegOverridePredefKey(HKEY_CURRENT_USER, sandbox) == ERROR_SUCCESS);
    namespace fs = std::filesystem;
    const auto cwd = fs::current_path();
    const auto dir = cwd / ("gui-test-" + std::to_string(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 1;
    fs::current_path(dir);
    if (manual) std::ofstream("appearance.ini") << "[Panel]\nAutoEnable=0\n";
    std::ofstream("config.ini") << "[General]\nstrategy = fake_disorder\n";
    SetTimer(nullptr, 0, 100, [](HWND, UINT, UINT_PTR id, DWORD) {
        KillTimer(nullptr, id);
        EnumThreadWindows(GetCurrentThreadId(), Exercise, 0);
    });
    int result = kfdpi::GuiManager::Instance().Run(GetModuleHandleW(nullptr), SW_HIDE);
    assert(!running && starts == (manual ? 1 : 6));
    assert(RegOverridePredefKey(HKEY_CURRENT_USER, nullptr) == ERROR_SUCCESS);
    RegCloseKey(sandbox);
    assert(RegDeleteTreeW(HKEY_CURRENT_USER, testKey.c_str()) == ERROR_SUCCESS);
    fs::current_path(cwd);
    fs::remove(dir / "config.ini");
    fs::remove(dir / "appearance.ini");
    fs::remove(dir);
    return result;
}
