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
#else
#define SERVICE_NAME         "kill-fuck-dpi"
#define SERVICE_DISPLAY_NAME "KILL F#CK DPI Service"
#endif

static std::atomic<bool> g_running(false);
#ifdef _WIN32
static HANDLE g_divert_handle = INVALID_HANDLE_VALUE;
static std::thread g_worker_thread;
static std::mutex s_handle_mutex;
static std::atomic<DWORD> g_worker_error{0};
static std::atomic<bool> g_ready{false};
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
    dcfg.drop_quic = cfg.drop_quic && cfg.ProcessUdp();
    dcfg.discord_voice_fake = cfg.discord_voice_fake && cfg.ProcessUdp();
    dcfg.use_hostlists = cfg.use_hostlists;
    dcfg.listed_only = cfg.listed_only;
    return dcfg;
}

void stop_divert();

#ifdef _WIN32

// The packet loop owns the handle. Other threads only wake a blocking receive.
void stop_divert() {
    {
        std::lock_guard<std::mutex> lock(s_handle_mutex);
        g_running = false;
        g_ready = false;
        if (g_divert_handle != INVALID_HANDLE_VALUE)
            WinDivertShutdown(g_divert_handle, WINDIVERT_SHUTDOWN_RECV);
    }
    if (g_worker_thread.joinable()) g_worker_thread.join();
}

bool is_divert_running() { return g_ready.load(); }
DWORD divert_error() { return g_worker_error.load(); }

static BOOL WINAPI console_handler(DWORD signal) {
    if (signal == CTRL_C_EVENT || signal == CTRL_BREAK_EVENT || signal == CTRL_CLOSE_EVENT) {
        std::cout << "\n[!] Завершение работы KILL F#CK DPI и выгрузка перехватчика...\n";
        stop_divert();
        return TRUE;
    }
    return FALSE;
}

static void packet_loop(bool is_service) {
    const auto cfg = kfdpi::ConfigManager::Instance().Get();
    const auto filter = kfdpi::ConfigManager::Instance().BuildFilter();
    auto fail = [&](DWORD error) {
        g_ready = false;
        if (!g_running.exchange(false)) return;
        g_worker_error = error;
        if (!is_service) std::cerr << "[Ошибка] Код " << error << "\n";
    };
    if (!kfdpi::HostlistManager::Instance().LoadLists(cfg.lists_dir) && cfg.listed_only) {
        if (!is_service) std::cerr << "Нет доменов в списках: " << cfg.lists_dir << "\n";
        fail(ERROR_NO_DATA);
        return;
    }
    if (!g_running) return;
    HANDLE handle = WinDivertOpen(filter.c_str(), WINDIVERT_LAYER_NETWORK, 0, 0);
    if (handle == INVALID_HANDLE_VALUE) {
        fail(GetLastError());
        return;
    }
    WinDivertSetParam(handle, WINDIVERT_PARAM_QUEUE_LENGTH, 8192);
    WinDivertSetParam(handle, WINDIVERT_PARAM_QUEUE_TIME, 2000);
    WinDivertSetParam(handle, WINDIVERT_PARAM_QUEUE_SIZE, 16 * 1024 * 1024);
    {
        std::lock_guard<std::mutex> lock(s_handle_mutex);
        if (!g_running) {
            WinDivertClose(handle);
            return;
        }
        g_divert_handle = handle;
        g_ready = true;
    }

    kfdpi::DesyncConfig dcfg = BuildDesyncConfig(cfg);

    kfdpi::DesyncEngine engine(dcfg);

    if (!is_service) {
        std::cout << "===================================================================\n";
        std::cout << "        KILL F#CK DPI - Модульное ядро (C++17 Engine v2.0.1)         \n";
        std::cout << "===================================================================\n";
        std::cout << " [*] Стратегия: " << cfg.strategy << " / " << cfg.split_position
                  << " / " << cfg.fooling << "\n";
        std::cout << " [*] Только по спискам: " << cfg.listed_only
                  << " | FACEIT: " << cfg.faceit_mode
                  << " | QUIC drop: " << (cfg.drop_quic && cfg.ProcessUdp())
                  << " | Voice UDP: " << (cfg.discord_voice_fake && cfg.ProcessUdp()) << "\n";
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

    DWORD io_error = 0;
    unsigned failed_sends = 0;
    auto send_packet = [&](const void* data, UINT size, const WINDIVERT_ADDRESS& address, bool optional) {
        if (WinDivertSend(handle, data, size, nullptr, &address)) {
            if (!optional) failed_sends = 0;
            return true;
        }
        const DWORD error = GetLastError();
        // A single unreachable destination need not mean the driver failed.
        if (!optional && (error == ERROR_INVALID_HANDLE || ++failed_sends >= 8))
            io_error = error ? error : ERROR_WRITE_FAULT;
        return false;
    };
    while (g_running && !io_error) {
        if (!WinDivertRecv(handle, packet_buf.data(), static_cast<UINT>(packet_buf.size()), &packet_len, &addr)) {
            const DWORD error = GetLastError();
            if (error == ERROR_INSUFFICIENT_BUFFER) continue;
            io_error = error;
            break;
        }

        kfdpi::ParsedPacket parsed;
        if (!kfdpi::ProtocolParser::Parse(packet_buf.data(), packet_len, parsed) ||
            (parsed.transport == kfdpi::TransportProtocol::TCP &&
             parsed.l7 == kfdpi::L7Protocol::Unknown)) {
            send_packet(packet_buf.data(), packet_len, addr, false);
            continue;
        }

        bool send_allowed = engine.Process(packet_buf.data(), packet_len, addr, parsed, fragments);

        if (!send_allowed || (parsed.dst_port == 443 && parsed.transport == kfdpi::TransportProtocol::UDP &&
            !fragments.empty() && !fragments.front().address.Outbound)) ++g_stat_quic;
        if (!send_allowed) continue;

        if (parsed.is_discord_voice) {
            g_stat_discord_voice++;
        }

        if (fragments.size() > 1 && parsed.l7 == kfdpi::L7Protocol::TLS_ClientHello) {
            g_stat_tls++;
        }

        for (const auto& frag : fragments) {
            const bool sent = send_packet(frag.buffer.data(), static_cast<UINT>(frag.buffer.size()), frag.address, frag.is_fake);
            if (sent && frag.is_fake) g_stat_fake++;
            if (io_error) break;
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

    {
        std::lock_guard<std::mutex> lock(s_handle_mutex);
        g_ready = false;
        g_divert_handle = INVALID_HANDLE_VALUE;
        WinDivertClose(handle);
    }
    if (io_error) fail(io_error);
}

void start_divert_worker() {
    stop_divert();
    g_worker_error = 0;
    g_stat_tls = g_stat_fake = g_stat_quic = g_stat_discord_voice = 0;
    g_running = true;
    g_worker_thread = std::thread(packet_loop, true);
}

int main(int argc, char* argv[]) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    char exe_path[MAX_PATH];
    if (GetModuleFileNameA(NULL, exe_path, MAX_PATH)) {
        char* last_slash = strrchr(exe_path, '\\');
        if (last_slash) {
            *last_slash = '\0';
            SetCurrentDirectoryA(exe_path);
        }
    }

    const bool config_ok = kfdpi::ConfigManager::Instance().Load("config.ini");
    bool force_console = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--check") {
            const auto cfg = kfdpi::ConfigManager::Instance().Get();
            const auto filter = kfdpi::ConfigManager::Instance().BuildFilter();
            const char* reason = nullptr;
            UINT pos = 0;
            bool ok = config_ok;
            if (!config_ok) std::cerr << "Проверьте config.ini.\n";
            if (!kfdpi::HostlistManager::Instance().LoadLists(cfg.lists_dir) && cfg.listed_only) {
                std::cerr << "Нет доменов в списках: " << cfg.lists_dir << "\n";
                ok = false;
            }
            if (!WinDivertHelperCompileFilter(filter.c_str(), WINDIVERT_LAYER_NETWORK, nullptr, 0, &reason, &pos)) {
                std::cerr << "Ошибка фильтра (" << pos << "): " << (reason ? reason : "?") << "\n";
                ok = false;
            }
            const DWORD attrs = GetFileAttributesW(L"WinDivert64.sys");
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                std::cerr << "Не найден WinDivert64.sys.\n";
                ok = false;
            }
            if (ok) std::cout << "OK — настройки и фильтр проверены без запуска драйвера.\n";
            return ok ? 0 : 1;
        } else if (arg == "--service") {
            if (!config_ok) return 1;
            g_running = true;
            return kfdpi::ServiceController::RunAsService(SERVICE_NAME, []() {
                packet_loop(true);
            }, []() {
                stop_divert();
            });
        } else if (arg == "--console") {
            force_console = true;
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
            std::cout << "KILL F#CK DPI - Модульная C++ утилита обхода ТСПУ (версия 2.0.1)\n\n";
            std::cout << "Опции запуска:\n";
            std::cout << "  --gui             Запуск графической панели управления (по умолчанию при даблклике)\n";
            std::cout << "  --check           Проверка настроек без запуска драйвера\n";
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
        if (!config_ok) {
            std::cerr << "Проверьте config.ini.\n";
            return 1;
        }
        g_running = true;
        SetConsoleCtrlHandler(console_handler, TRUE);
        packet_loop(false);
        return g_worker_error ? 1 : 0;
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
    auto cfg = kfdpi::ConfigManager::Instance().Get();
    if (!kfdpi::HostlistManager::Instance().LoadLists(cfg.lists_dir) && cfg.listed_only) {
        std::cerr << "Нет доменов в списках: " << cfg.lists_dir << "\n";
        return 1;
    }
    if (!cfg.ProcessUdp()) cfg.drop_quic = cfg.discord_voice_fake = false;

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
        std::cout << "        KILL F#CK DPI - Linux Engine (C++17 NFQUEUE v2.0.1)          \n";
        std::cout << "===================================================================\n";
        std::cout << " [*] Стратегия: " << cfg.strategy << " / " << cfg.split_position
                  << " / " << cfg.fooling << "\n";
        std::cout << " [*] Только по спискам: " << cfg.listed_only
                  << " | FACEIT: " << cfg.faceit_mode
                  << " | QUIC drop: " << (cfg.drop_quic && cfg.ProcessUdp())
                  << " | Voice UDP: " << (cfg.discord_voice_fake && cfg.ProcessUdp()) << "\n";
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

    const bool config_ok = kfdpi::ConfigManager::Instance().Load("config.ini");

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
            std::cout << "KILL F#CK DPI - Модульная C++ утилита обхода ТСПУ для Linux (версия 2.0.1)\n\n";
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

    if (!config_ok) {
        std::cerr << "Проверьте config.ini.\n";
        return 1;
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
