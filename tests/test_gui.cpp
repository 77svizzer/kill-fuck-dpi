#include "GuiManager.hpp"
#include "ConfigManager.hpp"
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
    SendMessageW(window, WM_PRINT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_CHILDREN);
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
    assert(running && starts == 1);
    const int normal = Capture(window);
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
        SendMessageW(toggle, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 20));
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

int main() {
    namespace fs = std::filesystem;
    const auto cwd = fs::current_path();
    const auto dir = cwd / ("gui-test-" + std::to_string(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 1;
    fs::current_path(dir);
    std::ofstream("config.ini") << "[General]\nstrategy = fake_disorder\n";
    SetTimer(nullptr, 0, 100, [](HWND, UINT, UINT_PTR id, DWORD) {
        KillTimer(nullptr, id);
        EnumThreadWindows(GetCurrentThreadId(), Exercise, 0);
    });
    int result = kfdpi::GuiManager::Instance().Run(GetModuleHandleW(nullptr), SW_HIDE);
    assert(!running && starts == 6);
    fs::current_path(cwd);
    fs::remove(dir / "config.ini");
    fs::remove(dir / "appearance.ini");
    fs::remove(dir);
    return result;
}
