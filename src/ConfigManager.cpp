#include "ConfigManager.hpp"
#include <charconv>
#include <filesystem>
#include <cctype>
#include <fstream>
#include <sstream>
#include <algorithm>

namespace kfdpi {

static inline std::string trim_str(const std::string& s) {
    size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    size_t last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, (last - first + 1));
}

static inline std::string to_lower_str(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

static bool parse_integer(const std::string& value, int& result, int maximum) {
    auto end = value.data() + value.size();
    auto parsed = std::from_chars(value.data(), end, result);
    return parsed.ec == std::errc{} && parsed.ptr == end && result > 0 && result <= maximum;
}

static bool parse_switch(const std::string& value, bool& result) {
    if (value == "true" || value == "1" || value == "yes") result = true;
    else if (value == "false" || value == "0" || value == "no") result = false;
    else return false;
    return true;
}

bool ConfigManager::Load(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    RuntimeConfig next;
    next.config_file = path;
    std::ifstream file(path);
    if (!file.is_open()) return false;

    std::string line;
    while (std::getline(file, line)) {
        if (line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);
        auto comment = line.find_first_of("#;");
        if (comment != std::string::npos) line.erase(comment);
        line = trim_str(line);
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key = to_lower_str(trim_str(line.substr(0, eq)));
        std::string val = trim_str(line.substr(eq + 1));
        std::string val_lower = to_lower_str(val);

        if (key == "strategy") {
            if (val_lower != "fake_disorder" && val_lower != "fake_split2" &&
                val_lower != "disorder" && val_lower != "split2") return false;
            next.strategy = val_lower;
        } else if (key == "split_position") {
            int offset;
            if (val_lower != "midsld" && val_lower != "sni" && !parse_integer(val, offset, 65535))
                return false;
            next.split_position = val_lower;
        } else if (key == "fooling") {
            next.fooling = val_lower;
        } else if (key == "fake_ttl") {
            if (!parse_integer(val, next.fake_ttl, 255)) return false;
        } else if (key == "fake_repeats") {
            if (!parse_integer(val, next.fake_repeats, 20)) return false;
        } else if (key == "drop_quic") {
            if (!parse_switch(val_lower, next.drop_quic)) return false;
        } else if (key == "discord_voice_fake") {
            if (!parse_switch(val_lower, next.discord_voice_fake)) return false;
        } else if (key == "use_hostlists") {
            if (!parse_switch(val_lower, next.use_hostlists)) return false;
        } else if (key == "listed_only") {
            if (!parse_switch(val_lower, next.listed_only)) return false;
        } else if (key == "faceit_mode") {
            if (!parse_switch(val_lower, next.faceit_mode)) return false;
        } else if (key == "lists_dir") {
            next.lists_dir = val;
        } else if (key == "nfqueue_num") {
            try {
                int q = std::stoi(val);
                if (q >= 0 && q <= 65535) next.nfqueue_num = static_cast<uint16_t>(q);
            } catch (...) {}
        } else if (key == "fwmark") {
            try {
                unsigned long m = std::stoul(val, nullptr, 0);
                if (m != 0) next.fwmark = static_cast<uint32_t>(m);
            } catch (...) {}
        } else if (key == "target_ports") {
            std::stringstream ss(val);
            std::string port_str;
            std::vector<uint16_t> ports;
            while (std::getline(ss, port_str, ',')) {
                int p;
                if (!parse_integer(trim_str(port_str), p, 65535)) return false;
                ports.push_back(static_cast<uint16_t>(p));
            }
            if (ports.empty() || val.back() == ',') return false;
            next.target_ports = std::move(ports);
        }
    }
    if (file.bad()) return false;
    config_ = std::move(next);
    return true;
}

RuntimeConfig ConfigManager::Get() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

bool ConfigManager::SetPreset(const std::string& strategy, const std::string& fooling, bool persist_to_disk) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto next = config_;
    next.strategy = strategy;
    next.fooling = fooling;
    if (persist_to_disk && !Save(next)) return false;
    config_ = std::move(next);
    return true;
}

bool ConfigManager::SetListedOnly(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto next = config_;
    next.listed_only = enabled;
    if (!Save(next, "listed_only")) return false;
    config_ = std::move(next);
    return true;
}

bool ConfigManager::SetFaceitMode(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto next = config_;
    next.faceit_mode = enabled;
    if (!Save(next, "faceit_mode")) return false;
    config_ = std::move(next);
    return true;
}

// Write a complete sibling file before replacing the original. Called under mutex_.
bool ConfigManager::Save(const RuntimeConfig& next, const std::string& switch_key) {
    const bool switch_only = !switch_key.empty();
    const bool enabled = switch_key == "faceit_mode" ? next.faceit_mode : next.listed_only;
    std::ifstream in(next.config_file);
    if (!in) return false;
    std::ostringstream data;
    bool strategy = false, fooling = false, scope = false;
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq != std::string::npos) {
            auto key = to_lower_str(trim_str(line.substr(0, eq)));
            if (key.compare(0, 3, "\xEF\xBB\xBF") == 0) key.erase(0, 3);
            std::string value;
            if (switch_only && key == switch_key) {
                value = enabled ? "true" : "false";
                scope = true;
            } else if (!switch_only && key == "strategy") {
                value = next.strategy;
                strategy = true;
            } else if (!switch_only && key == "fooling") {
                value = next.fooling;
                fooling = true;
            }
            if (!value.empty()) {
                auto comment = line.find_first_of("#;", eq);
                line = line.substr(0, eq + 1) + " " + value +
                    (comment == std::string::npos ? "" : " " + line.substr(comment));
            }
        }
        data << line << '\n';
    }
    if (in.bad()) return false;
    in.close();
    if (switch_only) {
        if (!scope) data << switch_key << " = " << (enabled ? "true" : "false") << '\n';
    } else {
        if (!strategy) data << "strategy = " << next.strategy << '\n';
        if (!fooling) data << "fooling = " << next.fooling << '\n';
    }
    namespace fs = std::filesystem;
    const auto temp = next.config_file + ".tmp";
    std::error_code ec;
    if (fs::exists(temp, ec) || ec) return false;
    std::ofstream out(temp);
    if (!out) return false;
    out << data.str();
    out.close();
    if (out) {
        fs::rename(temp, next.config_file, ec);
        if (!ec) return true;
    }
    fs::remove(temp, ec);
    return false;
}

std::string ConfigManager::BuildFilter() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::ostringstream ss;
    ss << "outbound and !loopback and (";

    // 1. TCP целевые порты (80, 443) с полезной нагрузкой
    ss << "(tcp and (";
    for (size_t i = 0; i < config_.target_ports.size(); ++i) {
        if (i > 0) ss << " or ";
        ss << "tcp.DstPort == " << config_.target_ports[i];
    }
    ss << ") and tcp.PayloadLength > 0)";

    // 2. UDP 443 (QUIC drop)
    if (config_.ProcessUdp() && config_.drop_quic) {
        ss << " or (udp and udp.DstPort == 443)";
    }

    // 3. UDP 19294-19344 и 50000-65535 (Discord Voice / STUN)
    if (config_.ProcessUdp() && config_.discord_voice_fake) {
        ss << " or (udp and ((udp.DstPort >= 19294 and udp.DstPort <= 19344) or (udp.DstPort >= 50000 and udp.DstPort <= 65535)) and udp.PayloadLength > 0)";
    }

    // 4. Закрываем общее условие фильтрации.
    // Игровой трафик (CS2, FACEIT, Xplay: UDP 27000-27100) аппаратно изолирован в ядре (не попадает в порты выше).
    ss << ")";

    return ss.str();
}

} // namespace kfdpi
