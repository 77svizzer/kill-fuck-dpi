#pragma once

#ifndef _WIN32

#include <cstdint>
#include <cstddef>
#include <functional>
#include <atomic>
#include "ConfigManager.hpp"

namespace kfdpi {

class LinuxPacketDriver {
public:
    using PacketCallback = std::function<bool(uint32_t pkt_id, uint8_t* data, size_t len)>;

    LinuxPacketDriver() = default;
    ~LinuxPacketDriver();

    LinuxPacketDriver(const LinuxPacketDriver&) = delete;
    LinuxPacketDriver& operator=(const LinuxPacketDriver&) = delete;

    // Настройка nftables / iptables правил (если manage_fw == true)
    bool SetupFirewall(const RuntimeConfig& cfg);
    static void CleanupFirewall();

    // Открытие NFQUEUE и raw сокетов
    bool Open(uint16_t queue_num, uint32_t fwmark);
    void Close();

    // Основной цикл чтения пакетов из NFQUEUE
    void RunLoop(std::atomic<bool>& running, const PacketCallback& cb);

    // Вынесение вердикта ядру (NF_ACCEPT / NF_DROP)
    bool SetVerdict(uint32_t pkt_id, uint32_t verdict);

    // Отправка модифицированного/фейкового пакета через raw socket (с SO_MARK)
    bool SendRawPacket(const uint8_t* data, size_t len);

private:
    bool SendConfigCommand(uint8_t cmd, uint16_t af, uint16_t queue_num);
    bool SendConfigParams(uint16_t queue_num, bool with_fail_open);
    bool WaitNetlinkAck();

    int nl_fd_{-1};
    int raw_v4_fd_{-1};
    int raw_v6_fd_{-1};
    uint16_t queue_num_{200};
    uint32_t fwmark_{0x40000000};
    uint32_t nl_seq_{1};
    bool fw_managed_{false};
};

} // namespace kfdpi

#endif // !_WIN32
