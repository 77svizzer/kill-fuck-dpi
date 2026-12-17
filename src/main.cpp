#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comctl32.lib")
#include "windivert.h"
#include "GuiManager.hpp"
#else
#include <csignal>
#include <cstring>
#include <filesystem>
#include <unistd.h>
#include <linux/netfilter.h>
#include "LinuxPacketDriver.hpp"
#endif

#include <iostream>
#include <atomic>
#include <mutex>
#include <vector>
#include <chrono>
#include <thread>

#include "ConfigManager.hpp"
#include "ProtocolParser.hpp"
#include "DesyncEngine.hpp"
#include "HostlistManager.hpp"
#include "ServiceController.hpp"

#ifdef _WIN32
#define SERVICE_NAME         "KillFuckDPI"
#define SERVICE_DISPLAY_NAME "KILL F#CK DPI Service"
#define WM_DIVERT_FAILED     (WM_USER + 101)  // Ошибка открытия WinDivert в воркере -> окно GUI
#else
#define SERVICE_NAME         "kill-fuck-dpi"
#define SERVICE_DISPLAY_NAME "KILL F#CK DPI Service"
#endif

static std::atomic<bool> g_running(false);
#ifdef _WIN32
static std::atomic<HANDLE> g_divert_handle{INVALID_HANDLE_VALUE};
static std::thread g_worker_thread;
static std::mutex s_worker_mutex;
static thread_local bool t_is_worker_thread = false;
#else
static kfdpi::LinuxPacketDriver* g_linux_driver = nullptr;
static std::mutex s_linux_driver_mutex;
#endif

// Глобальная статистика пакетов
std::atomic<uint64_t> g_stat_tls(0);
std::atomic<uint64_t> g_stat_fake(0);
std::atomic<uint64_t> g_stat_quic(0);
std::atomic<uint64_t> g_stat_discord_voice(0);

static kfdpi::DesyncConfig BuildDesyncConfig(const kfdpi::RuntimeConfig& cfg) {
    kfdpi::DesyncConfig dcfg;

    if (cfg.strategy == "fake_split2") {
        dcfg.strategy = kfdpi::DesyncStrategy::Fake_Split2;
    } else if (cfg.strategy == "fake_disorder") {
        dcfg.strategy = kfdpi::DesyncStrategy::Fake_Disorder;
    } else if (cfg.strategy == "disorder") {
        dcfg.strategy = kfdpi::DesyncStrategy::Disorder;
    } else {
        dcfg.strategy = kfdpi::DesyncStrategy::Split;
    }

    if (cfg.split_position == "midsld") {
        dcfg.split_mode = kfdpi::SplitPositionMode::Midsld;
    } else if (cfg.split_position == "sni") {
        dcfg.split_mode = kfdpi::SplitPositionMode::Sni;
    } else {
        dcfg.split_mode = kfdpi::SplitPositionMode::Fixed;
        try {
            dcfg.split_pos = std::stoul(cfg.split_position);
        } catch (...) {
            dcfg.split_pos = 2;
        }
    }

    dcfg.fooling = kfdpi::FoolingMethod::None;
    if (cfg.fooling.find("badsum") != std::string::npos) {
        dcfg.fooling = dcfg.fooling | kfdpi::FoolingMethod::BadSum;
    }
    if (cfg.fooling.find("badseq") != std::string::npos) {
        dcfg.fooling = dcfg.fooling | kfdpi::FoolingMethod::BadSeq;
    }
    if (cfg.fooling.find("autottl") != std::string::npos) {
        dcfg.fooling = dcfg.fooling | kfdpi::FoolingMethod::AutoTTL;
    }

    dcfg.fake_ttl = static_cast<uint8_t>(cfg.fake_ttl);
    dcfg.fake_repeats = static_cast<uint8_t>(cfg.fake_repeats);
    dcfg.drop_quic = cfg.drop_quic;
    dcfg.discord_voice_fake = cfg.discord_voice_fake;
    dcfg.use_hostlists = cfg.use_hostlists;
    return dcfg;
}

void stop_divert();

#ifdef _WIN32

static LONG WINAPI CrashHandler(EXCEPTION_POINTERS*) {
    stop_divert();
    return EXCEPTION_CONTINUE_SEARCH;
}

void stop_divert() {
    g_running = false;
    HANDLE handle = g_divert_handle.exchange(INVALID_HANDLE_VALUE);
    // Сначала останавливаем приём: зависший WinDivertRecv в воркере должен вернуться с ошибкой
    if (handle != INVALID_HANDLE_VALUE) {
        WinDivertShutdown(handle, WINDIVERT_SHUTDOWN_BOTH);
    }
    // Только внешний поток (не сам воркер) выполняет блокирующий join
    if (!t_is_worker_thread && std::this_thread::get_id() != g_worker_thread.get_id()) {
        std::lock_guard<std::mutex> lock(s_worker_mutex);
        if (g_worker_thread.joinable() && std::this_thread::get_id() != g_worker_thread.get_id()) {
            g_worker_thread.join();
        }
    }
    // Закрываем хэндл только после выхода воркера из WinDivertRecv
    if (handle != INVALID_HANDLE_VALUE) {
        WinDivertClose(handle);
    }
    // Полная выгрузка драйвера WinDivert из ядра Windows,
    // чтобы интернет никогда не ломался при закрытии или перезагрузке
    kfdpi::ServiceController::ForceUnloadWinDivertKernelDriver();
}

bool is_divert_running() {
    return g_running.load() && (g_divert_handle.load() != INVALID_HANDLE_VALUE);
}

static BOOL WINAPI console_handler(DWORD signal) {
    if (signal == CTRL_C_EVENT || signal == CTRL_BREAK_EVENT || signal == CTRL_CLOSE_EVENT) {
        std::cout << "\n[!] Завершение работы KILL F#CK DPI и выгрузка перехватчика...\n";
        stop_divert();
        return TRUE;
    }
    return FALSE;
}

static void packet_loop(bool is_service) {
    g_running = true;
    const auto& cfg = kfdpi::ConfigManager::Instance().Get();
    std::string filter = kfdpi::ConfigManager::Instance().BuildFilter();

    // Загрузка списков хостов
    kfdpi::HostlistManager::Instance().LoadLists(cfg.lists_dir);

    DWORD last_err = 0;
    HANDLE open_handle = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 4; ++attempt) {
        open_handle = WinDivertOpen(filter.c_str(), WINDIVERT_LAYER_NETWORK, 0, 0);
        if (open_handle != INVALID_HANDLE_VALUE) {
            break;
        }
        last_err = GetLastError();
        if (last_err == ERROR_SERVICE_DISABLED ||
            last_err == ERROR_SERVICE_MARKED_FOR_DELETE ||
            last_err == ERROR_SERVICE_ALREADY_RUNNING ||
            last_err == ERROR_SERVICE_DOES_NOT_EXIST) {
            kfdpi::ServiceController::ForceUnloadWinDivertKernelDriver();
            Sleep(250);
            continue;
        }
        break;
    }

    g_divert_handle = open_handle;
    if (g_divert_handle == INVALID_HANDLE_VALUE) {
        DWORD err = last_err;
        g_running = false;
        if (!is_service) {
            std::cerr << "[ОШИБКА] Не удалось инициализировать WinDivert (Код: " << err << ")\n";
            if (err == ERROR_FILE_NOT_FOUND) {
                std::cerr << "-> Файлы WinDivert64.sys или WinDivert.dll отсутствуют рядом с exe!\n";
            }
        }
        // В GUI окно узнаёт об ошибке и не показывает обход как активный (в консоли окна нет)
        if (HWND gui_hwnd = FindWindowW(L"KillFuckDpiGuiWindow", NULL)) {
            PostMessageW(gui_hwnd, WM_DIVERT_FAILED, static_cast<WPARAM>(err), 0);
        }
        return;
    }

    WinDivertSetParam(g_divert_handle, WINDIVERT_PARAM_QUEUE_LENGTH, 8192);
    WinDivertSetParam(g_divert_handle, WINDIVERT_PARAM_QUEUE_TIME, 2000);
    WinDivertSetParam(g_divert_handle, WINDIVERT_PARAM_QUEUE_SIZE, 16 * 1024 * 1024);

    kfdpi::DesyncConfig dcfg = BuildDesyncConfig(cfg);

    kfdpi::DesyncEngine engine(dcfg);

    if (!is_service) {
        std::cout << "===================================================================\n";
        std::cout << "        KILL F#CK DPI - Модульное ядро (C++17 Engine v1.5)         \n";
        std::cout << "===================================================================\n";
        std::cout << " [*] Стратегия: " << cfg.strategy << " (midsld SNI split + " << cfg.fooling << ")\n";
        std::cout << " [*] YouTube 4K: QUIC Drop + Fake TLS ClientHello (ВКЛ)\n";
        std::cout << " [*] Discord: Чат (TLS SNI) + Голосовые каналы (UDP 50000-65535 Fake STUN)\n";
        std::cout << " [*] Списки хостов: Google: " << kfdpi::HostlistManager::Instance().GetGoogleCount()
                  << " | General: " << kfdpi::HostlistManager::Instance().GetGeneralCount()
                  << " | Gaming: " << kfdpi::HostlistManager::Instance().GetGamingCount()
                  << " | Exclude: " << kfdpi::HostlistManager::Instance().GetExcludeCount() << "\n";
        std::cout << " [*] Игровой трафик (CS2 / FACEIT / Xplay UDP): Аппаратный NDIS Bypass (0ms)\n";
        std::cout << "-------------------------------------------------------------------\n";
        std::cout << " [i] Работает в фоне. Для остановки нажмите Ctrl + C.\n";
        std::cout << "===================================================================\n\n";
    }

    std::vector<uint8_t> packet_buf(WINDIVERT_MTU_MAX);
    WINDIVERT_ADDRESS addr;
    UINT packet_len = 0;
    std::vector<kfdpi::PacketFragment> fragments;
    auto last_stats_print = std::chrono::steady_clock::now();

    while (g_running) {
        if (!WinDivertRecv(g_divert_handle, packet_buf.data(), static_cast<UINT>(packet_buf.size()), &packet_len, &addr)) {
            if (!g_running) break;
            DWORD err = GetLastError();
            if (err == ERROR_INVALID_HANDLE || err == ERROR_OPERATION_ABORTED) break;
            continue;
        }

        kfdpi::ParsedPacket parsed;
        if (!kfdpi::ProtocolParser::Parse(packet_buf.data(), packet_len, parsed)) {
            WinDivertSend(g_divert_handle, packet_buf.data(), packet_len, nullptr, &addr);
            continue;
        }

        bool send_allowed = engine.Process(packet_buf.data(), packet_len, addr, parsed, fragments);

        if (!send_allowed) {
            g_stat_quic++;
            continue;
        }

        if (parsed.is_discord_voice) {
            g_stat_discord_voice++;
        }

        if (fragments.size() > 1 && parsed.l7 == kfdpi::L7Protocol::TLS_ClientHello) {
            g_stat_tls++;
        }

        for (const auto& frag : fragments) {
            if (frag.is_fake) {
                g_stat_fake++;
            }
            WinDivertSend(g_divert_handle, const_cast<uint8_t*>(frag.buffer.data()), static_cast<UINT>(frag.buffer.size()), nullptr, const_cast<WINDIVERT_ADDRESS*>(&frag.address));
        }

        if (!is_service) {
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_stats_print).count() >= 1000) {
                last_stats_print = now;
                std::cout << "\r[*] Статус: TLS: " << g_stat_tls
                          << " | Fake: " << g_stat_fake
                          << " | QUIC: " << g_stat_quic
                          << " | Discord Voice: " << g_stat_discord_voice << "   " << std::flush;
            }
        }
    }

    stop_divert();
}

void start_divert_worker() {
    stop_divert();
    std::lock_guard<std::mutex> lock(s_worker_mutex);
    if (g_worker_thread.joinable() && std::this_thread::get_id() != g_worker_thread.get_id()) {
        g_worker_thread.join();
    }
    g_worker_thread = std::thread([]() {
        t_is_worker_thread = true;
        packet_loop(true);
    });
}

int main(int argc, char* argv[]) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    SetUnhandledExceptionFilter(CrashHandler);
    atexit(stop_divert);

    char exe_path[MAX_PATH];
    if (GetModuleFileNameA(NULL, exe_path, MAX_PATH)) {
        char* last_slash = strrchr(exe_path, '\\');
        if (last_slash) {
            *last_slash = '\0';
            SetCurrentDirectoryA(exe_path);
        }
    }

    // Предварительная очистка любых зависших драйверов от прошлых запусков
    kfdpi::ServiceController::ForceUnloadWinDivertKernelDriver();

    kfdpi::ConfigManager::Instance().Load("config.ini");
    kfdpi::HostlistManager::Instance().LoadLists(kfdpi::ConfigManager::Instance().Get().lists_dir);

    bool force_console = false;
    bool force_gui = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--service") {
            return kfdpi::ServiceController::RunAsService(SERVICE_NAME, []() {
                packet_loop(true);
            }, []() {
                stop_divert();
            });
        } else if (arg == "--console") {
            force_console = true;
        } else if (arg == "--gui") {
            force_gui = true;
        } else if (arg == "--install") {
            if (!kfdpi::ServiceController::IsAdmin()) {
                if (kfdpi::ServiceController::Elevate(argc, argv)) return 0;
                std::cerr << "[ОШИБКА] Требуются права Администратора!\n";
                return 1;
            }
            char current_exe[MAX_PATH];
            GetModuleFileNameA(NULL, current_exe, MAX_PATH);
            kfdpi::ServiceController::Uninstall(SERVICE_NAME);
            if (kfdpi::ServiceController::Install(SERVICE_NAME, SERVICE_DISPLAY_NAME, current_exe)) {
                std::cout << "[OK] Служба KILL F#CK DPI успешно установлена.\n";
                kfdpi::ServiceController::Start(SERVICE_NAME);
                return 0;
            }
            std::cerr << "[ОШИБКА] Не удалось создать службу.\n";
            return 1;
        } else if (arg == "--uninstall") {
            if (!kfdpi::ServiceController::IsAdmin()) {
                if (kfdpi::ServiceController::Elevate(argc, argv)) return 0;
                std::cerr << "[ОШИБКА] Требуются права Администратора!\n";
                return 1;
            }
            if (kfdpi::ServiceController::Uninstall(SERVICE_NAME)) {
                std::cout << "[OK] Служба успешно остановлена и удалена.\n";
                return 0;
            }
            std::cerr << "[ОШИБКА] Не удалось удалить службу.\n";
            return 1;
        } else if (arg == "--start") {
            return kfdpi::ServiceController::Start(SERVICE_NAME) ? 0 : 1;
        } else if (arg == "--stop") {
            return kfdpi::ServiceController::Stop(SERVICE_NAME) ? 0 : 1;
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "KILL F#CK DPI - Модульная C++ утилита обхода ТСПУ (версия 1.5)\n\n";
            std::cout << "Опции запуска:\n";
            std::cout << "  --gui             Запуск графической панели управления (по умолчанию при даблклике)\n";
            std::cout << "  --console         Запуск в интерактивном окне консоли с логом пакетов\n";
            std::cout << "  --install         Установить службу Windows (ручной запуск)\n";
            std::cout << "  --uninstall       Остановить и удалить службу\n";
            std::cout << "  --start           Запустить службу\n";
            std::cout << "  --stop            Остановить службу\n";
            return 0;
        }
    }

    if (!kfdpi::ServiceController::IsAdmin()) {
        if (kfdpi::ServiceController::Elevate(argc, argv)) {
            return 0;
        }
        std::cerr << "[КРИТИЧЕСКАЯ ОШИБКА] Требуются права Администратора для WinDivert!\n";
        system("pause");
        return 1;
    }

    if (force_console) {
        SetConsoleCtrlHandler(console_handler, TRUE);
        packet_loop(false);
        return 0;
    }

    // Защита от одновременного запуска нескольких экземпляров GUI
    HANDLE hMutex = CreateMutexW(NULL, FALSE, L"Global\\KillFuckDpi_SingleInstance");
    DWORD mutexErr = GetLastError();
    if ((hMutex != NULL && mutexErr == ERROR_ALREADY_EXISTS) || (hMutex == NULL && mutexErr == ERROR_ACCESS_DENIED)) {
        HWND existing_hwnd = FindWindowW(L"KillFuckDpiGuiWindow", NULL);
        if (existing_hwnd) {
            ShowWindow(existing_hwnd, SW_SHOW);
            ShowWindow(existing_hwnd, SW_RESTORE);
            SetForegroundWindow(existing_hwnd);
        }
        if (hMutex) {
            CloseHandle(hMutex);
        }
        return 0;
    }

    // По умолчанию скрываем консольное окно и запускаем аккуратный Win32 Unicode GUI с треем
    HWND hConsole = GetConsoleWindow();
    if (hConsole) {
        ShowWindow(hConsole, SW_HIDE);
    }
    HINSTANCE hInst = GetModuleHandle(NULL);
    int res = kfdpi::GuiManager::Instance().Run(hInst, SW_NORMAL);
    if (hMutex) {
        CloseHandle(hMutex);
    }
    return res;
}

#else // Linux

void stop_divert() {
    g_running = false;
    std::lock_guard<std::mutex> lock(s_linux_driver_mutex);
    if (g_linux_driver) {
        g_linux_driver->Close();
    } else {
        kfdpi::LinuxPacketDriver::CleanupFirewall();
    }
}

static void linux_signal_handler(int) {
    g_running = false;
}

static int run_linux_packet_loop(bool is_service, bool manage_fw) {
    const auto cfg = kfdpi::ConfigManager::Instance().Get();
    kfdpi::HostlistManager::Instance().LoadLists(cfg.lists_dir);

    kfdpi::LinuxPacketDriver driver;
    {
        std::lock_guard<std::mutex> lock(s_linux_driver_mutex);
        g_linux_driver = &driver;
    }

    if (manage_fw) {
        if (!driver.SetupFirewall(cfg)) {
            std::cerr << "[ОШИБКА] Не удалось настроить правила nftables/iptables.\n"
                      << "-> Убедитесь, что установлен nft или iptables и программа запущена от root (sudo).\n";
            std::lock_guard<std::mutex> lock(s_linux_driver_mutex);
            g_linux_driver = nullptr;
            return 1;
        }
    }

    if (!driver.Open(cfg.nfqueue_num, cfg.fwmark)) {
        std::cerr << "[ОШИБКА] Не удалось открыть NFQUEUE (queue=" << cfg.nfqueue_num
                  << ") или raw-сокеты (errno=" << errno << ": " << std::strerror(errno) << ").\n"
                  << "-> Запустите с правами root (sudo) или с CAP_NET_ADMIN + CAP_NET_RAW.\n";
        driver.Close();
        std::lock_guard<std::mutex> lock(s_linux_driver_mutex);
        g_linux_driver = nullptr;
        return 1;
    }

    kfdpi::DesyncEngine engine(BuildDesyncConfig(cfg));

    if (!is_service) {
        std::cout << "===================================================================\n";
        std::cout << "        KILL F#CK DPI - Linux Engine (C++17 NFQUEUE v1.5)          \n";
        std::cout << "===================================================================\n";
        std::cout << " [*] Стратегия: " << cfg.strategy << " (midsld SNI split + " << cfg.fooling << ")\n";
        std::cout << " [*] YouTube 4K: QUIC Drop + Fake TLS ClientHello (ВКЛ)\n";
        std::cout << " [*] Discord: Чат (TLS SNI) + Голосовые каналы (UDP 50000-65535 Fake STUN)\n";
        std::cout << " [*] Списки хостов: Google: " << kfdpi::HostlistManager::Instance().GetGoogleCount()
                  << " | General: " << kfdpi::HostlistManager::Instance().GetGeneralCount()
                  << " | Gaming: " << kfdpi::HostlistManager::Instance().GetGamingCount()
                  << " | Exclude: " << kfdpi::HostlistManager::Instance().GetExcludeCount() << "\n";
        std::cout << " [*] NFQUEUE: " << cfg.nfqueue_num << " | FWMark: 0x" << std::hex << cfg.fwmark << std::dec
                  << " | Firewall: " << (manage_fw ? "AUTO (nft/iptables)" : "MANUAL (--no-fw)") << "\n";
        std::cout << "-------------------------------------------------------------------\n";
        std::cout << " [i] Работает в фоне. Для остановки нажмите Ctrl + C.\n";
        std::cout << "===================================================================\n\n";
    }

    g_running = true;
    std::vector<kfdpi::PacketFragment> fragments;
    auto last_stats_print = std::chrono::steady_clock::now();

    driver.RunLoop(g_running, [&](uint32_t pkt_id, uint8_t* raw_packet, size_t packet_len) -> bool {
        kfdpi::ParsedPacket parsed;
        if (!kfdpi::ProtocolParser::Parse(raw_packet, packet_len, parsed)) {
            driver.SetVerdict(pkt_id, NF_ACCEPT);
            return true;
        }

        // Быстрый путь: не-ClientHello и не-HTTP TCP пакеты пропускаем без копирования
        if (parsed.transport == kfdpi::TransportProtocol::TCP &&
            parsed.l7 != kfdpi::L7Protocol::TLS_ClientHello &&
            parsed.l7 != kfdpi::L7Protocol::HTTP_Request) {
            driver.SetVerdict(pkt_id, NF_ACCEPT);
            return true;
        }

        kfdpi::net::PacketAddress addr{};
        addr.Outbound = 1;
        addr.IPv6 = (parsed.ip_ver == kfdpi::IpVersion::IPv6) ? 1 : 0;

        bool send_allowed = engine.Process(raw_packet, packet_len, addr, parsed, fragments);

        // На Linux NF_DROP на OUTPUT сразу возвращает -EPERM локальному сокету (мгновенный fallback QUIC -> TCP)
        if (!send_allowed || (fragments.size() == 1 && fragments[0].address.Outbound == 0)) {
            driver.SetVerdict(pkt_id, NF_DROP);
            g_stat_quic++;
            return true;
        }

        // Если пакет не модифицирован (DirectBypass / обычный голосовой RTP), пропускаем оригинальный skb ядром
        if (fragments.size() == 1 && !fragments[0].is_fake && fragments[0].buffer.size() == packet_len) {
            driver.SetVerdict(pkt_id, NF_ACCEPT);
            return true;
        }

        driver.SetVerdict(pkt_id, NF_DROP);

        if (parsed.is_discord_voice) {
            g_stat_discord_voice++;
        }
        if (fragments.size() > 1 && parsed.l7 == kfdpi::L7Protocol::TLS_ClientHello) {
            g_stat_tls++;
        }

        for (const auto& frag : fragments) {
            if (frag.address.Outbound == 0) continue;
            if (frag.is_fake) {
                g_stat_fake++;
            }
            driver.SendRawPacket(frag.buffer.data(), frag.buffer.size());
        }

        if (!is_service) {
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_stats_print).count() >= 1000) {
                last_stats_print = now;
                std::cout << "\r[*] Статус: TLS: " << g_stat_tls
                          << " | Fake: " << g_stat_fake
                          << " | QUIC: " << g_stat_quic
                          << " | Discord Voice: " << g_stat_discord_voice << "   " << std::flush;
            }
        }
        return true;
    });

    if (!is_service) {
        std::cout << "\n[!] Завершение работы KILL F#CK DPI и очистка правил netfilter...\n";
    }

    driver.Close();
    {
        std::lock_guard<std::mutex> lock(s_linux_driver_mutex);
        g_linux_driver = nullptr;
    }
    return 0;
}

int main(int argc, char* argv[]) {
    std::signal(SIGINT, linux_signal_handler);
    std::signal(SIGTERM, linux_signal_handler);
    std::signal(SIGHUP, linux_signal_handler);
    std::signal(SIGQUIT, linux_signal_handler);
    std::atexit(stop_divert);

    std::error_code ec;
    auto exe_path = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && exe_path.has_parent_path()) {
        std::filesystem::current_path(exe_path.parent_path(), ec);
    }

    kfdpi::ConfigManager::Instance().Load("config.ini");
    kfdpi::HostlistManager::Instance().LoadLists(kfdpi::ConfigManager::Instance().Get().lists_dir);

    bool is_service = false;
    bool manage_fw = true;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--service") {
            is_service = true;
        } else if (arg == "--console") {
            is_service = false;
        } else if (arg == "--no-fw") {
            manage_fw = false;
        } else if (arg == "--gui") {
            std::cout << "[i] Графический интерфейс доступен только в Windows. Запуск в консольном режиме...\n";
        } else if (arg == "--install") {
            if (!kfdpi::ServiceController::IsAdmin()) {
                std::cerr << "[ОШИБКА] Требуются права root (sudo)!\n";
                return 1;
            }
            std::string bin_path = exe_path.empty() ? argv[0] : exe_path.string();
            kfdpi::ServiceController::Uninstall(SERVICE_NAME);
            if (kfdpi::ServiceController::Install(SERVICE_NAME, SERVICE_DISPLAY_NAME, bin_path)) {
                std::cout << "[OK] Служба systemd " << SERVICE_NAME << " успешно установлена.\n";
                kfdpi::ServiceController::Start(SERVICE_NAME);
                return 0;
            }
            std::cerr << "[ОШИБКА] Не удалось создать службу systemd.\n";
            return 1;
        } else if (arg == "--uninstall") {
            if (!kfdpi::ServiceController::IsAdmin()) {
                std::cerr << "[ОШИБКА] Требуются права root (sudo)!\n";
                return 1;
            }
            if (kfdpi::ServiceController::Uninstall(SERVICE_NAME)) {
                std::cout << "[OK] Служба systemd остановлена и удалена.\n";
                return 0;
            }
            std::cerr << "[ОШИБКА] Не удалось удалить службу systemd.\n";
            return 1;
        } else if (arg == "--start") {
            return kfdpi::ServiceController::Start(SERVICE_NAME) ? 0 : 1;
        } else if (arg == "--stop") {
            return kfdpi::ServiceController::Stop(SERVICE_NAME) ? 0 : 1;
        } else if (arg == "--cleanup") {
            kfdpi::LinuxPacketDriver::CleanupFirewall();
            std::cout << "[OK] Правила netfilter (nftables/iptables) очищены.\n";
            return 0;
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "KILL F#CK DPI - Модульная C++ утилита обхода ТСПУ для Linux (версия 1.5)\n\n";
            std::cout << "Опции запуска:\n";
            std::cout << "  --console         Запуск в консоли с логом пакетов (по умолчанию)\n";
            std::cout << "  --service         Запуск в режиме службы systemd\n";
            std::cout << "  --no-fw           Не настраивать nftables/iptables автоматически\n";
            std::cout << "  --cleanup         Очистить правила nftables/iptables и выйти\n";
            std::cout << "  --install         Установить службу systemd\n";
            std::cout << "  --uninstall       Остановить и удалить службу systemd\n";
            std::cout << "  --start           Запустить службу systemd\n";
            std::cout << "  --stop            Остановить службу systemd\n";
            return 0;
        }
    }

    if (is_service) {
        return kfdpi::ServiceController::RunAsService(SERVICE_NAME, [&]() {
            run_linux_packet_loop(true, manage_fw);
        }, []() {
            stop_divert();
        });
    }

    return run_linux_packet_loop(false, manage_fw);
}

#endif
