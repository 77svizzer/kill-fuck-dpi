#pragma once

#include <windows.h>
#include <shellapi.h>
#include <string>
#include <array>

namespace kfdpi {

class GuiManager {
public:
    static GuiManager& Instance() {
        static GuiManager inst;
        return inst;
    }

    int Run(HINSTANCE hInstance, int nCmdShow);
    void StyleMatchWindow(HWND dialog);

private:
    GuiManager() = default;
    ~GuiManager();

    static LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);
    void CreateTrayIcon(HWND hWnd);
    void RemoveTrayIcon();
    void ShowContextMenu(HWND hWnd);
    enum class State { Stopped, Starting, Running, Failed };
    void SetState(State state, DWORD error = 0);
    void Apply(int command);
    void Toggle();
    void DrawOwnerButton(LPDRAWITEMSTRUCT item);
    struct Motion {
        ULONGLONG down{}, up{}, switched{};
        bool hover{};
    };
    std::array<Motion, 15> motions_{};
    std::array<Motion, 5> matchMotions_{};
    bool sound_{true};
    bool loginStart_{}, autoEnable_{true};
    bool dark_{false};
    double themeMix_{}, themeFrom_{};
    ULONGLONG themeStart_{};
    void AnimateTheme();
    static LRESULT CALLBACK ButtonProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static double PressAmount(const Motion& motion, ULONGLONG now);
    void PaintWindow(HWND hWnd, HDC hdc, int width, int height);

    static constexpr int kWinWidth = 600;
    static constexpr int kWinHeight = 620;
    static constexpr int kHeaderHeight = 44;
    static constexpr int kBtnWinWidth = 46;

    HWND hwnd_main_{NULL};
    HWND hwnd_btn_toggle_{NULL};

    HANDLE font_resources_[2]{};
    HFONT hfont_header_{NULL};
    HFONT hfont_title_{NULL};
    HFONT hfont_sub_{NULL};
    HFONT hfont_bold_{NULL};
    HFONT hfont_body_{NULL};
    HFONT hfont_small_{NULL};

    HBRUSH hbr_bg_{NULL};

    NOTIFYICONDATAW nid_{};
    State state_{State::Stopped};
    DWORD error_{0};
    ULONGLONG started_{0};
    bool Busy() const { return state_ == State::Running || state_ == State::Starting; }
    int hovered_caption_btn_{0}; // 0 = none, 1 = minimize, 2 = close
    bool tracking_mouse_{false};
};

} // namespace kfdpi
