#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "MatchRoute.hpp"
#include "GuiManager.hpp"
#include <vector>
#include <optional>
#include <atomic>
#include <thread>
#include "windivert.h"

namespace kfdpi {
bool ParseMatchHost(const std::wstring& text, std::wstring& host, unsigned* port) {
    host.clear();
    if (port) *port = 0;
    unsigned number = 0;
    auto begin = text.find_first_not_of(L" \t\r\n");
    if (begin == std::wstring::npos) return false;
    auto s = text.substr(begin, text.find_last_not_of(L" \t\r\n") - begin + 1);
    if (s.compare(0, 8, L"connect ") == 0) s.erase(0, 8);
    auto colon = s.find(L':');
    if (colon != std::wstring::npos) {
        auto digits = s.substr(colon + 1);
        if (digits.empty() || digits.size() > 5 || digits.find_first_not_of(L"0123456789") != std::wstring::npos)
            return false;
        number = std::stoul(digits);
        if (number < 1 || number > 65535) return false;
        s.resize(colon);
    }
    IN_ADDR address{};
    if (s.find_first_not_of(L"0123456789.") != std::wstring::npos ||
        InetPtonW(AF_INET, s.c_str(), &address) != 1) return false;
    const auto& b = address.S_un.S_un_b;
    const auto a = b.s_b1, d = b.s_b2, e = b.s_b3;
    if (!a || a == 10 || a == 127 || a >= 224 || (a == 169 && d == 254) ||
        (a == 172 && d >= 16 && d <= 31) || (a == 100 && d >= 64 && d <= 127) ||
        (a == 192 && (d == 168 || (d == 0 && (e == 0 || e == 2)))) ||
        (a == 198 && (d == 18 || d == 19 || (d == 51 && e == 100))) ||
        (a == 203 && d == 0 && e == 113)) return false;
    host = s;
    if (port) *port = number;
    return true;
}

std::string MatchFilter(const std::wstring& endpoint) {
    std::wstring host;
    unsigned port;
    if (!ParseMatchHost(endpoint, host, &port) || !port) return {};
    std::string ip;
    for (auto digit : host) ip.push_back(static_cast<char>(digit)); // validated ASCII
    const auto p = std::to_string(port);
    return "ip and udp and ((outbound and ip.DstAddr == " + ip + " and udp.DstPort == " + p +
        ") or (inbound and ip.SrcAddr == " + ip + " and udp.SrcPort == " + p + "))";
}

namespace {
constexpr ULONG lifetime = 7200;
struct Gateway {
    NET_LUID luid;
    SOCKADDR_INET next;
    std::wstring label;
};
struct Match {
    MIB_IPFORWARD_ROW2 row;
    std::wstring endpoint;
    ULONGLONG created;
};
std::optional<Match> active;

std::vector<Gateway> Gateways() {
    std::vector<Gateway> result;
    PMIB_IPFORWARD_TABLE2 table{};
    if (GetIpForwardTable2(AF_INET, &table) != NO_ERROR) return result;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        auto& route = table->Table[i];
        if (route.DestinationPrefix.PrefixLength || !route.NextHop.Ipv4.sin_addr.s_addr) continue;
        MIB_IF_ROW2 adapter{};
        adapter.InterfaceLuid = route.InterfaceLuid;
        if (GetIfEntry2(&adapter) != NO_ERROR || adapter.OperStatus != IfOperStatusUp ||
            !adapter.InterfaceAndOperStatusFlags.HardwareInterface ||
            (adapter.Type != IF_TYPE_ETHERNET_CSMACD && adapter.Type != IF_TYPE_IEEE80211)) continue;
        result.push_back({route.InterfaceLuid, route.NextHop, adapter.Alias});
    }
    FreeMibTable(table);
    return result;
}

SOCKADDR_INET Destination(const std::wstring& host) {
    SOCKADDR_INET ip{};
    ip.si_family = AF_INET;
    InetPtonW(AF_INET, host.c_str(), &ip.Ipv4.sin_addr);
    return ip;
}

bool BestRoute(const std::wstring& host, MIB_IPFORWARD_ROW2& best) {
    auto dest = Destination(host);
    SOCKADDR_INET source{};
    return GetBestRoute2(nullptr, 0, nullptr, &dest, 0, &best, &source) == NO_ERROR;
}

// Never replace an existing host route. On removal check the exact key,
// metric, protocol, finite lifetime and creation time before deleting.
DWORD CheckOwnership() {
    if (!active) return ERROR_NOT_FOUND;
    auto found = active->row;
    const auto status = GetIpForwardEntry2(&found);
    if (status == ERROR_NOT_FOUND || status == ERROR_FILE_NOT_FOUND) {
        active.reset();
        return ERROR_NOT_FOUND;
    }
    if (status != NO_ERROR) return status;
    const auto elapsed = (GetTickCount64() - active->created) / 1000;
    if (found.Protocol != active->row.Protocol || found.Metric != active->row.Metric ||
        found.Immortal || found.ValidLifetime > lifetime || found.Age + 5ULL < elapsed) {
        active.reset();
        return ERROR_NOT_FOUND;
    }
    return NO_ERROR;
}

class UdpTest {
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::thread worker;
    std::atomic<unsigned> sent{}, received{};
    std::atomic<DWORD> error{};
    ULONGLONG until{};
public:
    ~UdpTest() { Stop(); }
    bool Running() const { return handle != INVALID_HANDLE_VALUE; }
    void Stop() {
        if (!Running()) return;
        WinDivertShutdown(handle, WINDIVERT_SHUTDOWN_RECV);
        if (worker.joinable()) worker.join();
        WinDivertClose(handle);
        handle = INVALID_HANDLE_VALUE;
    }
    void Start(HWND w) {
        wchar_t raw[128]{};
        GetDlgItemTextW(w, 111, raw, 128);
        auto filter = MatchFilter(raw);
        if (filter.empty()) {
            SetDlgItemTextW(w, 118, L"Для проверки UDP нужен IPv4 с портом из комнаты матча. Уберите пароль и другие команды.");
            return;
        }
        handle = WinDivertOpen(filter.c_str(), WINDIVERT_LAYER_NETWORK, 100,
            WINDIVERT_FLAG_SNIFF | WINDIVERT_FLAG_RECV_ONLY | WINDIVERT_FLAG_NO_INSTALL);
        if (!Running()) {
            SetDlgItemTextW(w, 118, (L"Не удалось начать тест. Включите обход в главном окне. Код " +
                                     std::to_wstring(GetLastError())).c_str());
            return;
        }
        sent = 0;
        received = 0;
        error = 0;
        until = GetTickCount64() + 30000;
        try {
            worker = std::thread([this] {
                WINDIVERT_ADDRESS addr{};
                // Only direction is used. Even the shortest IPv4 header is 20 bytes.
                unsigned char header[20]{};
                for (;;) {
                    if (!WinDivertRecv(handle, header, sizeof(header), nullptr, &addr)) {
                        const auto code = GetLastError();
                        if (code != ERROR_INSUFFICIENT_BUFFER) {
                            if (code != ERROR_NO_DATA) error = code;
                            break;
                        }
                    }
                    if (addr.Outbound) ++sent; else ++received;
                }
            });
        } catch (...) {
            Stop();
            SetDlgItemTextW(w, 118, L"Не удалось запустить проверку.");
            return;
        }
        if (!SetTimer(w, 1, 250, nullptr)) {
            Stop();
            SetDlgItemTextW(w, 118, L"Не удалось запустить таймер проверки.");
            return;
        }
        SetDlgItemTextW(w, 117, L"Завершить проверку");
        for (int id : {111,112,114,115,116}) EnableWindow(GetDlgItem(w, id), FALSE);
    }
    bool Update(HWND w, bool finish) {
        if (!Running()) return false;
        const auto now = GetTickCount64();
        finish = finish || now >= until || error != 0;
        if (finish) {
            Stop();
            KillTimer(w, 1);
            SetDlgItemTextW(w, 117, L"Повторить тест");
            EnableWindow(GetDlgItem(w, 112), TRUE);
            EnableWindow(GetDlgItem(w, 114), TRUE);
        }
        std::wstring result = L"UDP   Отправлено " + std::to_wstring(sent.load()) +
            L"    Получено " + std::to_wstring(received.load()) + L"\r\n";
        if (error) result += L"Ошибка чтения. Повторите тест.";
        else if (!finish) result += L"Повторите вход в CS2. Осталось " + std::to_wstring((until-now+999)/1000) + L" с.";
        else if (!sent) result += L"Нет исходящих. Проверьте адрес, порт и повторите вход.";
        else if (!received) result += L"Нет ответа с этого адреса. Сравните с другой сетью.";
        else result += L"Есть обмен с сервером. Вход в матч не подтверждён.";
        SetDlgItemTextW(w, 118, result.c_str());
        return finish;
    }
};

struct Dialog {
    std::vector<Gateway> adapters;
    std::wstring checked;
    void (*click)(bool);
    UdpTest test;
    void Inspect(HWND w) {
        wchar_t raw[128]{};
        GetDlgItemTextW(w, 111, raw, 128);
        CheckOwnership();
        EnableWindow(GetDlgItem(w, 115), FALSE);
        EnableWindow(GetDlgItem(w, 116), active.has_value());
        EnableWindow(GetDlgItem(w, 111), !active);
        if (!ParseMatchHost(raw, checked)) {
            SetDlgItemTextW(w, 113, L"Нужен публичный IPv4 или IPv4:порт. Без пароля и других команд.");
            return;
        }
        MIB_IPFORWARD_ROW2 best{};
        if (!BestRoute(checked, best)) {
            SetDlgItemTextW(w, 113, L"Windows не нашла маршрут. Проверьте подключение к сети.");
            return;
        }
        MIB_IF_ROW2 adapter{};
        adapter.InterfaceLuid = best.InterfaceLuid;
        std::wstring path = L"Путь Windows — ";
        path += GetIfEntry2(&adapter) == NO_ERROR ? adapter.Alias : L"неизвестный адаптер";
        path += L". ";
        auto selection = SendDlgItemMessageW(w, 114, CB_GETCURSEL, 0, 0);
        if (active) path += best.InterfaceLuid.Value == active->row.InterfaceLuid.Value ?
            L"Маршрут включён. Повторите вход в матч." : L"Маршрут не используется. Уберите его.";
        else if (selection < 0) path += L"Нет доступного Ethernet или Wi-Fi со шлюзом.";
        else if (best.DestinationPrefix.PrefixLength == 32)
            path += L"Для IP уже есть отдельный маршрут. Он сохранён.";
        else if (best.InterfaceLuid.Value == adapters.at(selection).luid.Value)
            path += adapters.size() > 1 ? L"Уже используется. Выберите другую сеть для сравнения." :
                L"Для сравнения подключите USB-модем и откройте окно заново.";
        else {
            path += L"Можно выбрать другой путь к этому IP.";
            EnableWindow(GetDlgItem(w, 115), TRUE);
        }
        SetDlgItemTextW(w, 113, path.c_str());
    }
    void Apply(HWND w) {
        Inspect(w);
        if (active || !IsWindowEnabled(GetDlgItem(w, 115))) return;
        const auto& choice = adapters.at(SendDlgItemMessageW(w, 114, CB_GETCURSEL, 0, 0));
        auto question = L"Направить весь трафик к " + checked + L" через " + choice.label +
            L" вне VPN? Сервер увидит внешний IP этого подключения.";
        if (MessageBoxW(w, question.c_str(), L"FACEIT", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES)
            return;
        bool valid = false;
        for (const auto& a : Gateways())
            if (a.luid.Value == choice.luid.Value && a.next.Ipv4.sin_addr.s_addr == choice.next.Ipv4.sin_addr.s_addr)
                valid = true;
        if (!valid) {
            SetDlgItemTextW(w, 113, L"Подключение изменилось. Откройте окно заново.");
            return;
        }
        MIB_IPFORWARD_ROW2 row{};
        InitializeIpForwardEntry(&row);
        row.InterfaceLuid = choice.luid;
        row.DestinationPrefix.Prefix = Destination(checked);
        row.DestinationPrefix.PrefixLength = 32;
        row.SitePrefixLength = 32;
        row.NextHop = choice.next;
        row.Metric = 7;
        row.Protocol = MIB_IPPROTO_NETMGMT;
        row.ValidLifetime = row.PreferredLifetime = lifetime;
        row.Immortal = FALSE;
        auto status = CreateIpForwardEntry2(&row);
        if (status != NO_ERROR) {
            SetDlgItemTextW(w, 113, (L"Windows не создала маршрут. Код " + std::to_wstring(status)).c_str());
            return;
        }
        wchar_t raw[128]{};
        GetDlgItemTextW(w, 111, raw, 128);
        active = Match{row, raw, GetTickCount64()};
        Inspect(w);
    }
};

INT_PTR CALLBACK RouteProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    auto d = reinterpret_cast<Dialog*>(GetWindowLongPtrW(w, DWLP_USER));
    if (msg == WM_INITDIALOG) {
        d = reinterpret_cast<Dialog*>(lp);
        SetWindowLongPtrW(w, DWLP_USER, lp);
        GuiManager::Instance().StyleMatchWindow(w);
        SendDlgItemMessageW(w, 111, EM_SETLIMITTEXT, 100, 0);
        for (const auto& a : d->adapters)
            SendDlgItemMessageW(w, 114, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(a.label.c_str()));
        SendDlgItemMessageW(w, 114, CB_SETCURSEL, 0, 0);
        EnableWindow(GetDlgItem(w, 115), FALSE);
        EnableWindow(GetDlgItem(w, 116), active.has_value());
        if (active) {
            SetDlgItemTextW(w, 111, active->endpoint.c_str());
            d->Inspect(w);
        }
        return TRUE;
    }
    if (d && msg == WM_TIMER && wp == 1) {
        if (d->test.Update(w, false)) d->Inspect(w);
        return TRUE;
    }
    if (msg == WM_PARENTNOTIFY && LOWORD(wp) == WM_LBUTTONDOWN)
        SendMessageW(w, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
    if (!d || msg != WM_COMMAND) return FALSE;
    auto id = LOWORD(wp);
    if (id == 111 && HIWORD(wp) == EN_CHANGE) {
        EnableWindow(GetDlgItem(w, 115), FALSE);
        SetDlgItemTextW(w, 118, L"Введите IP:порт. Начните тест, затем повторите вход в CS2. Тест только считает пакеты, без записи содержимого.");
        SetDlgItemTextW(w, 113, L"Нажмите «Проверить путь», чтобы узнать текущий адаптер.");
        return TRUE;
    }
    if (id == 114 && HIWORD(wp) == CBN_SELCHANGE) { d->Inspect(w); return TRUE; }
    if (HIWORD(wp) != BN_CLICKED) return FALSE;
    if (d->test.Running() && id != 117 && id != IDCANCEL) return TRUE;
    if (d->click) d->click(id == 116);
    switch (id) {
        case IDCANCEL: EndDialog(w, 0); break;
        case 112: d->Inspect(w); break;
        case 115: d->Apply(w); break;
        case 116: if (ReleaseMatchRoute(w)) d->Inspect(w); break;
        case 117:
            if (d->test.Running()) {
                d->test.Update(w, true);
                d->Inspect(w);
            } else {
                d->test.Start(w);
                d->test.Update(w, false);
            }
            break;
        default: return FALSE;
    }
    return TRUE;
}
} // namespace

bool HasMatchRoute() {
    return active.has_value() && CheckOwnership() != ERROR_NOT_FOUND;
}
bool ReleaseMatchRoute(HWND owner) {
    auto status = CheckOwnership();
    if (status == NO_ERROR) status = DeleteIpForwardEntry2(&active->row);
    if (status == NO_ERROR || status == ERROR_NOT_FOUND || status == ERROR_FILE_NOT_FOUND) {
        active.reset();
        return true;
    }
    MessageBoxW(owner, L"Не удалось убрать маршрут. Повторите попытку или перезагрузите Windows.",
                L"FACEIT", MB_ICONWARNING);
    return false;
}
void ShowMatchRoute(HWND owner, void (*click)(bool)) {
    CheckOwnership();
    Dialog state{Gateways(), {}, click, {}};
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(110), owner, RouteProc,
                        reinterpret_cast<LPARAM>(&state)) == -1)
        MessageBoxW(owner, L"Не удалось открыть окно маршрута.", L"FACEIT", MB_ICONWARNING);
}
} // namespace kfdpi
