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

static void Capture(HWND window) {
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
    std::ofstream out("../panel.bmp", std::ios::binary);
    out.write(reinterpret_cast<char*>(&file), sizeof(file));
    out.write(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    out.write(static_cast<char*>(pixels), file.bfSize - file.bfOffBits);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
}

static BOOL CALLBACK Exercise(HWND window, LPARAM) {
    wchar_t name[80]{};
    GetClassNameW(window, name, 80);
    if (wcscmp(name, L"KillFuckDpiGuiWindow") != 0) return TRUE;
    auto click = [&](int id) {
        HWND button = GetDlgItem(window, id);
        assert(button);
        SendMessageW(button, BM_CLICK, 0, 0);
    };
    SendMessageW(window, WM_TIMER, 1, 0);
    assert(running && starts == 1);
    Capture(window);
    click(1013);
    assert(starts == 2 && kfdpi::ConfigManager::Instance().Get().strategy == "split2");
    click(1005);
    assert(starts == 3 && kfdpi::ConfigManager::Instance().Get().listed_only);
    click(1001);
    assert(!running);
    click(1002);
    assert(!running && starts == 3);
    click(1001);
    error = ERROR_ACCESS_DENIED;
    running = false;
    SendMessageW(window, WM_TIMER, 1, 0);
    error = 0;
    click(1001);
    assert(running && starts == 5);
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
    assert(!running && starts == 5);
    fs::current_path(cwd);
    fs::remove(dir / "config.ini");
    fs::remove(dir);
    return result;
}
