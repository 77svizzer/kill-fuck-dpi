#pragma once

#include <string>
#include <vector>
#include <cstdint>
#include <mutex>

namespace kfdpi {

struct RuntimeConfig {
    std::string strategy{"fake_disorder"}; // fake_disorder (рекомендуется), fake_split2, disorder, split2
    std::string split_position{"midsld"};  // midsld (рекомендуется), sni, либо число байт (напр. 2)
    std::string fooling{"badseq"};         // badseq (рекомендуется), autottl, badseq,autottl, badsum, none
    int fake_ttl{4};                       // TTL для фейковых пакетов при включенном autottl
    int fake_repeats{6};                   // Количество фейковых пакетов для обмана ТСПУ
    bool drop_quic{true};                  // Сброс исходящего QUIC на UDP 443
    bool discord_voice_fake{true};         // Обход голосовых каналов Discord UDP 50000-65535
    bool use_hostlists{true};              // Использование списков из папки lists/
    bool listed_only{false};               // Только TCP с распознанным доменом из списков
    bool faceit_mode{false};
    bool ProcessUdp() const { return !listed_only && !faceit_mode; }
    std::string lists_dir{"lists"};        // Путь к папке списков
    std::vector<uint16_t> target_ports{80, 443, 2053, 2083, 2087, 2096, 8443};
    std::string config_file{"config.ini"};
    uint16_t nfqueue_num{200};             // Номер очереди NFQUEUE для Linux
    uint32_t fwmark{0x40000000};           // Метка пакетов для исключения петли в Linux netfilter
};

class ConfigManager {
public:
    static ConfigManager& Instance() {
        static ConfigManager inst;
        return inst;
    }

    bool Load(const std::string& path);
    RuntimeConfig Get() const;
    bool SetPreset(const std::string& strategy, const std::string& fooling, bool persist_to_disk = true);
    bool SetListedOnly(bool enabled);
    bool SetFaceitMode(bool enabled);
    std::string BuildFilter() const;

private:
    ConfigManager() = default;
    bool Save(const RuntimeConfig& next, const std::string& switch_key = {});
    mutable std::mutex mutex_;
    RuntimeConfig config_;
};

} // namespace kfdpi
