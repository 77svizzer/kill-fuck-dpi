#ifndef _WIN32

#include "LinuxPacketDriver.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <linux/netfilter.h>
#include <linux/netfilter/nfnetlink.h>
#include <linux/netfilter/nfnetlink_queue.h>
#include <linux/netlink.h>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

#ifndef NETLINK_NO_ENOBUFS
#define NETLINK_NO_ENOBUFS 5
#endif

#ifndef IPV6_HDRINCL
#define IPV6_HDRINCL 36
#endif

#ifndef NFQA_CFG_F_FAIL_OPEN
#define NFQA_CFG_F_FAIL_OPEN (1 << 0)
#endif

namespace kfdpi {

namespace {

bool HasCommand(const char* cmd) {
    std::string check = std::string("command -v ") + cmd + " >/dev/null 2>&1";
    return std::system(check.c_str()) == 0;
}

bool RunNftScript(const std::string& script) {
    FILE* pipe = popen("nft -f - 2>/dev/null", "w");
    if (!pipe) return false;
    fwrite(script.data(), 1, script.size(), pipe);
    int rc = pclose(pipe);
    return rc == 0;
}

std::string JoinPortsNft(const std::vector<uint16_t>& ports) {
    std::ostringstream ss;
    for (size_t i = 0; i < ports.size(); ++i) {
        if (i > 0) ss << ", ";
        ss << ports[i];
    }
    return ss.str();
}

std::string JoinPortsIpt(const std::vector<uint16_t>& ports) {
    std::ostringstream ss;
    for (size_t i = 0; i < ports.size(); ++i) {
        if (i > 0) ss << ",";
        ss << ports[i];
    }
    return ss.str();
}

bool SetupIptablesForBinary(const char* bin, const RuntimeConfig& cfg, bool use_connbytes) {
    auto run = [&](const std::string& args) -> bool {
        std::string cmd = std::string(bin) + " " + args + " >/dev/null 2>&1";
        return std::system(cmd.c_str()) == 0;
    };

    // Очистка старой цепочки
    run("-t mangle -D OUTPUT -j KILL_FUCK_DPI");
    run("-t mangle -F KILL_FUCK_DPI");
    run("-t mangle -X KILL_FUCK_DPI");

    if (!run("-t mangle -N KILL_FUCK_DPI")) {
        return false;
    }

    char mark_buf[32];
    std::snprintf(mark_buf, sizeof(mark_buf), "0x%x/0x%x", cfg.fwmark, cfg.fwmark);

    bool ok = true;
    ok &= run("-t mangle -A KILL_FUCK_DPI -o lo -j RETURN");
    ok &= run(std::string("-t mangle -A KILL_FUCK_DPI -m mark --mark ") + mark_buf + " -j RETURN");
    ok &= run("-t mangle -A KILL_FUCK_DPI -p udp --dport 27000:27100 -j RETURN");
    ok &= run("-t mangle -A KILL_FUCK_DPI -p udp --sport 27000:27100 -j RETURN");

    if (!cfg.target_ports.empty()) {
        std::string ports = JoinPortsIpt(cfg.target_ports);
        std::ostringstream tcp_rule;
        tcp_rule << "-t mangle -A KILL_FUCK_DPI -p tcp -m multiport --dports " << ports;
        if (use_connbytes) {
            tcp_rule << " -m connbytes --connbytes 1:15 --connbytes-dir original --connbytes-mode packets";
        }
        tcp_rule << " -j NFQUEUE --queue-num " << cfg.nfqueue_num << " --queue-bypass";
        ok &= run(tcp_rule.str());
    }

    if (cfg.drop_quic) {
        std::ostringstream quic_rule;
        quic_rule << "-t mangle -A KILL_FUCK_DPI -p udp --dport 443 -j NFQUEUE --queue-num "
                  << cfg.nfqueue_num << " --queue-bypass";
        ok &= run(quic_rule.str());
    }

    if (cfg.discord_voice_fake) {
        std::ostringstream v1, v2;
        v1 << "-t mangle -A KILL_FUCK_DPI -p udp --dport 19294:19344 -j NFQUEUE --queue-num "
           << cfg.nfqueue_num << " --queue-bypass";
        v2 << "-t mangle -A KILL_FUCK_DPI -p udp --dport 50000:65535 -j NFQUEUE --queue-num "
           << cfg.nfqueue_num << " --queue-bypass";
        ok &= run(v1.str());
        ok &= run(v2.str());
    }

    ok &= run("-t mangle -I OUTPUT 1 -j KILL_FUCK_DPI");
    if (!ok) {
        run("-t mangle -D OUTPUT -j KILL_FUCK_DPI");
        run("-t mangle -F KILL_FUCK_DPI");
        run("-t mangle -X KILL_FUCK_DPI");
    }
    return ok;
}

void CleanupIptablesBinary(const char* bin) {
    std::string d1 = std::string(bin) + " -t mangle -D OUTPUT -j KILL_FUCK_DPI >/dev/null 2>&1";
    std::string d2 = std::string(bin) + " -t mangle -F KILL_FUCK_DPI >/dev/null 2>&1";
    std::string d3 = std::string(bin) + " -t mangle -X KILL_FUCK_DPI >/dev/null 2>&1";
    (void)std::system(d1.c_str());
    (void)std::system(d2.c_str());
    (void)std::system(d3.c_str());
}

} // namespace

LinuxPacketDriver::~LinuxPacketDriver() {
    Close();
}

void LinuxPacketDriver::CleanupFirewall() {
    if (HasCommand("nft")) {
        (void)std::system("nft delete table inet kill_fuck_dpi >/dev/null 2>&1");
    }
    if (HasCommand("iptables")) {
        CleanupIptablesBinary("iptables");
    }
    if (HasCommand("ip6tables")) {
        CleanupIptablesBinary("ip6tables");
    }
}

bool LinuxPacketDriver::SetupFirewall(const RuntimeConfig& cfg) {
    CleanupFirewall();

    if (HasCommand("nft")) {
        auto build_nft = [&](bool use_ct) -> std::string {
            std::ostringstream ss;
            ss << "table inet kill_fuck_dpi {\n"
               << "    chain output {\n"
               << "        type filter hook output priority mangle; policy accept;\n"
               << "        oifname \"lo\" return\n"
               << "        meta mark & 0x" << std::hex << cfg.fwmark << std::dec << " != 0 return\n"
               << "        udp dport 27000-27100 return\n"
               << "        udp sport 27000-27100 return\n";

            if (!cfg.target_ports.empty()) {
                ss << "        tcp dport { " << JoinPortsNft(cfg.target_ports) << " } ";
                if (use_ct) {
                    ss << "ct original packets <= 15 ";
                } else {
                    ss << "tcp flags & (syn | fin | rst) == 0 ";
                }
                ss << "queue num " << cfg.nfqueue_num << " bypass\n";
            }

            if (cfg.drop_quic) {
                ss << "        udp dport 443 queue num " << cfg.nfqueue_num << " bypass\n";
            }

            if (cfg.discord_voice_fake) {
                ss << "        udp dport { 19294-19344, 50000-65535 } queue num " << cfg.nfqueue_num << " bypass\n";
            }

            ss << "    }\n"
               << "}\n";
            return ss.str();
        };

        if (RunNftScript(build_nft(true)) || RunNftScript(build_nft(false))) {
            fw_managed_ = true;
            return true;
        }
    }

    if (HasCommand("iptables")) {
        bool v4_ok = SetupIptablesForBinary("iptables", cfg, true) ||
                     SetupIptablesForBinary("iptables", cfg, false);
        if (v4_ok) {
            if (HasCommand("ip6tables")) {
                if (!SetupIptablesForBinary("ip6tables", cfg, true)) {
                    (void)SetupIptablesForBinary("ip6tables", cfg, false);
                }
            }
            fw_managed_ = true;
            return true;
        }
    }

    return false;
}

bool LinuxPacketDriver::SendConfigCommand(uint8_t cmd, uint16_t af, uint16_t queue_num) {
    alignas(4) uint8_t buf[128]{};
    auto* nlh = reinterpret_cast<struct nlmsghdr*>(buf);
    nlh->nlmsg_type = static_cast<uint16_t>((NFNL_SUBSYS_QUEUE << 8) | NFQNL_MSG_CONFIG);
    nlh->nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
    nlh->nlmsg_seq = nl_seq_++;
    nlh->nlmsg_pid = 0;

    auto* nfg = reinterpret_cast<struct nfgenmsg*>(buf + NLMSG_HDRLEN);
    nfg->nfgen_family = static_cast<uint8_t>(af);
    nfg->version = NFNETLINK_V0;
    nfg->res_id = htons(queue_num);

    size_t offset = NLMSG_HDRLEN + NLMSG_ALIGN(sizeof(struct nfgenmsg));
    auto* nla = reinterpret_cast<struct nlattr*>(buf + offset);
    nla->nla_type = NFQA_CFG_CMD;
    nla->nla_len = static_cast<uint16_t>(NLA_HDRLEN + sizeof(struct nfqnl_msg_config_cmd));

    auto* cfg_cmd = reinterpret_cast<struct nfqnl_msg_config_cmd*>(buf + offset + NLA_HDRLEN);
    cfg_cmd->command = cmd;
    cfg_cmd->pf = htons(af);

    nlh->nlmsg_len = static_cast<uint32_t>(offset + NLA_ALIGN(nla->nla_len));

    if (send(nl_fd_, buf, nlh->nlmsg_len, 0) < 0) {
        return false;
    }
    return WaitNetlinkAck();
}

bool LinuxPacketDriver::SendConfigParams(uint16_t queue_num, bool with_fail_open) {
    alignas(4) uint8_t buf[256]{};
    auto* nlh = reinterpret_cast<struct nlmsghdr*>(buf);
    nlh->nlmsg_type = static_cast<uint16_t>((NFNL_SUBSYS_QUEUE << 8) | NFQNL_MSG_CONFIG);
    nlh->nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
    nlh->nlmsg_seq = nl_seq_++;
    nlh->nlmsg_pid = 0;

    auto* nfg = reinterpret_cast<struct nfgenmsg*>(buf + NLMSG_HDRLEN);
    nfg->nfgen_family = AF_UNSPEC;
    nfg->version = NFNETLINK_V0;
    nfg->res_id = htons(queue_num);

    size_t offset = NLMSG_HDRLEN + NLMSG_ALIGN(sizeof(struct nfgenmsg));

    // NFQA_CFG_PARAMS
    {
        auto* nla = reinterpret_cast<struct nlattr*>(buf + offset);
        nla->nla_type = NFQA_CFG_PARAMS;
        nla->nla_len = static_cast<uint16_t>(NLA_HDRLEN + sizeof(struct nfqnl_msg_config_params));
        auto* params = reinterpret_cast<struct nfqnl_msg_config_params*>(buf + offset + NLA_HDRLEN);
        params->copy_range = htonl(0xFFFF);
        params->copy_mode = NFQNL_COPY_PACKET;
        offset += NLA_ALIGN(nla->nla_len);
    }

    // NFQA_CFG_QUEUE_MAXLEN
    {
        auto* nla = reinterpret_cast<struct nlattr*>(buf + offset);
        nla->nla_type = NFQA_CFG_QUEUE_MAXLEN;
        nla->nla_len = static_cast<uint16_t>(NLA_HDRLEN + sizeof(uint32_t));
        uint32_t qlen = htonl(4096);
        std::memcpy(buf + offset + NLA_HDRLEN, &qlen, sizeof(qlen));
        offset += NLA_ALIGN(nla->nla_len);
    }

    // NFQA_CFG_FLAGS + NFQA_CFG_MASK (fail-open)
    if (with_fail_open) {
        uint32_t flags = htonl(NFQA_CFG_F_FAIL_OPEN);
        {
            auto* nla = reinterpret_cast<struct nlattr*>(buf + offset);
            nla->nla_type = NFQA_CFG_FLAGS;
            nla->nla_len = static_cast<uint16_t>(NLA_HDRLEN + sizeof(uint32_t));
            std::memcpy(buf + offset + NLA_HDRLEN, &flags, sizeof(flags));
            offset += NLA_ALIGN(nla->nla_len);
        }
        {
            auto* nla = reinterpret_cast<struct nlattr*>(buf + offset);
            nla->nla_type = NFQA_CFG_MASK;
            nla->nla_len = static_cast<uint16_t>(NLA_HDRLEN + sizeof(uint32_t));
            std::memcpy(buf + offset + NLA_HDRLEN, &flags, sizeof(flags));
            offset += NLA_ALIGN(nla->nla_len);
        }
    }

    nlh->nlmsg_len = static_cast<uint32_t>(offset);
    if (send(nl_fd_, buf, nlh->nlmsg_len, 0) < 0) {
        return false;
    }
    return WaitNetlinkAck();
}

bool LinuxPacketDriver::WaitNetlinkAck() {
    uint8_t buf[512]{};
    ssize_t len = recv(nl_fd_, buf, sizeof(buf), 0);
    if (len < static_cast<ssize_t>(sizeof(struct nlmsghdr))) {
        return false;
    }
    auto* nlh = reinterpret_cast<struct nlmsghdr*>(buf);
    if (nlh->nlmsg_type == NLMSG_ERROR) {
        auto* err = reinterpret_cast<struct nlmsgerr*>(NLMSG_DATA(nlh));
        if (err->error != 0) {
            errno = -err->error;
            return false;
        }
        return true;
    }
    return true;
}

bool LinuxPacketDriver::Open(uint16_t queue_num, uint32_t fwmark) {
    Close();
    queue_num_ = queue_num;
    fwmark_ = fwmark;

    nl_fd_ = socket(AF_NETLINK, SOCK_RAW, NETLINK_NETFILTER);
    if (nl_fd_ < 0) {
        return false;
    }

    int rcvbuf = 4 * 1024 * 1024;
    if (setsockopt(nl_fd_, SOL_SOCKET, SO_RCVBUFFORCE, &rcvbuf, sizeof(rcvbuf)) < 0) {
        setsockopt(nl_fd_, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
    }
    int one = 1;
    setsockopt(nl_fd_, SOL_NETLINK, NETLINK_NO_ENOBUFS, &one, sizeof(one));

    struct sockaddr_nl sa{};
    sa.nl_family = AF_NETLINK;
    if (bind(nl_fd_, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa)) < 0) {
        Close();
        return false;
    }

    // Игнорируем ошибку PF_UNBIND/PF_BIND на современных ядрах >= 3.8
    (void)SendConfigCommand(NFQNL_CFG_CMD_PF_UNBIND, AF_INET, 0);
    (void)SendConfigCommand(NFQNL_CFG_CMD_PF_BIND, AF_INET, 0);
    (void)SendConfigCommand(NFQNL_CFG_CMD_PF_UNBIND, AF_INET6, 0);
    (void)SendConfigCommand(NFQNL_CFG_CMD_PF_BIND, AF_INET6, 0);

    if (!SendConfigCommand(NFQNL_CFG_CMD_BIND, AF_UNSPEC, queue_num_)) {
        Close();
        return false;
    }

    if (!SendConfigParams(queue_num_, true)) {
        if (!SendConfigParams(queue_num_, false)) {
            Close();
            return false;
        }
    }

    // IPv4 raw socket
    raw_v4_fd_ = socket(AF_INET, SOCK_RAW, IPPROTO_RAW);
    if (raw_v4_fd_ < 0) {
        Close();
        return false;
    }
    setsockopt(raw_v4_fd_, IPPROTO_IP, IP_HDRINCL, &one, sizeof(one));
#ifdef SO_MARK
    setsockopt(raw_v4_fd_, SOL_SOCKET, SO_MARK, &fwmark_, sizeof(fwmark_));
#endif
#ifdef IP_MTU_DISCOVER
    int pmtu = IP_PMTUDISC_DONT;
    setsockopt(raw_v4_fd_, IPPROTO_IP, IP_MTU_DISCOVER, &pmtu, sizeof(pmtu));
#endif
    int sndbuf = 1024 * 1024;
    setsockopt(raw_v4_fd_, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

    // IPv6 raw socket (не критично, если IPv6 отключён в ядре)
    raw_v6_fd_ = socket(AF_INET6, SOCK_RAW, IPPROTO_RAW);
    if (raw_v6_fd_ >= 0) {
        setsockopt(raw_v6_fd_, IPPROTO_IPV6, IPV6_HDRINCL, &one, sizeof(one));
#ifdef SO_MARK
        setsockopt(raw_v6_fd_, SOL_SOCKET, SO_MARK, &fwmark_, sizeof(fwmark_));
#endif
#ifdef IPV6_MTU_DISCOVER
        int pmtu6 = IPV6_PMTUDISC_DONT;
        setsockopt(raw_v6_fd_, IPPROTO_IPV6, IPV6_MTU_DISCOVER, &pmtu6, sizeof(pmtu6));
#endif
        setsockopt(raw_v6_fd_, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
    }

    return true;
}

void LinuxPacketDriver::Close() {
    if (nl_fd_ >= 0) {
        close(nl_fd_);
        nl_fd_ = -1;
    }
    if (raw_v4_fd_ >= 0) {
        close(raw_v4_fd_);
        raw_v4_fd_ = -1;
    }
    if (raw_v6_fd_ >= 0) {
        close(raw_v6_fd_);
        raw_v6_fd_ = -1;
    }
    if (fw_managed_) {
        CleanupFirewall();
        fw_managed_ = false;
    }
}

bool LinuxPacketDriver::SetVerdict(uint32_t pkt_id, uint32_t verdict) {
    if (nl_fd_ < 0) return false;

    alignas(4) uint8_t buf[128]{};
    auto* nlh = reinterpret_cast<struct nlmsghdr*>(buf);
    nlh->nlmsg_type = static_cast<uint16_t>((NFNL_SUBSYS_QUEUE << 8) | NFQNL_MSG_VERDICT);
    nlh->nlmsg_flags = NLM_F_REQUEST;
    nlh->nlmsg_seq = nl_seq_++;
    nlh->nlmsg_pid = 0;

    auto* nfg = reinterpret_cast<struct nfgenmsg*>(buf + NLMSG_HDRLEN);
    nfg->nfgen_family = AF_UNSPEC;
    nfg->version = NFNETLINK_V0;
    nfg->res_id = htons(queue_num_);

    size_t offset = NLMSG_HDRLEN + NLMSG_ALIGN(sizeof(struct nfgenmsg));
    auto* nla = reinterpret_cast<struct nlattr*>(buf + offset);
    nla->nla_type = NFQA_VERDICT_HDR;
    nla->nla_len = static_cast<uint16_t>(NLA_HDRLEN + sizeof(struct nfqnl_msg_verdict_hdr));

    auto* vh = reinterpret_cast<struct nfqnl_msg_verdict_hdr*>(buf + offset + NLA_HDRLEN);
    vh->verdict = htonl(verdict);
    vh->id = pkt_id; // pkt_id уже в big-endian из NFQA_PACKET_HDR

    nlh->nlmsg_len = static_cast<uint32_t>(offset + NLA_ALIGN(nla->nla_len));
    return send(nl_fd_, buf, nlh->nlmsg_len, 0) >= 0;
}

bool LinuxPacketDriver::SendRawPacket(const uint8_t* data, size_t len) {
    if (!data || len < 20) return false;

    uint8_t version = (data[0] >> 4) & 0x0F;
    if (version == 4) {
        if (raw_v4_fd_ < 0) return false;
        struct sockaddr_in sin{};
        sin.sin_family = AF_INET;
        std::memcpy(&sin.sin_addr.s_addr, data + 16, 4);
        return sendto(raw_v4_fd_, data, len, 0, reinterpret_cast<struct sockaddr*>(&sin), sizeof(sin)) >= 0;
    } else if (version == 6 && len >= 40) {
        if (raw_v6_fd_ < 0) return false;
        struct sockaddr_in6 sin6{};
        sin6.sin6_family = AF_INET6;
        sin6.sin6_port = 0; // Должен быть 0 для AF_INET6 + IPPROTO_RAW
        std::memcpy(&sin6.sin6_addr, data + 24, 16);
        return sendto(raw_v6_fd_, data, len, 0, reinterpret_cast<struct sockaddr*>(&sin6), sizeof(sin6)) >= 0;
    }

    return false;
}

void LinuxPacketDriver::RunLoop(std::atomic<bool>& running, const PacketCallback& cb) {
    std::vector<uint8_t> buf(65536 + 4096);

    while (running.load()) {
        struct pollfd pfd{};
        pfd.fd = nl_fd_;
        pfd.events = POLLIN;

        int prc = poll(&pfd, 1, 250);
        if (prc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (prc == 0) continue;

        ssize_t len = recv(nl_fd_, buf.data(), buf.size(), 0);
        if (len < 0) {
            if (errno == EINTR || errno == ENOBUFS || errno == EAGAIN) continue;
            break;
        }

        auto* nlh = reinterpret_cast<struct nlmsghdr*>(buf.data());
        size_t rem = static_cast<size_t>(len);

        while (NLMSG_OK(nlh, rem)) {
            if (nlh->nlmsg_type == static_cast<uint16_t>((NFNL_SUBSYS_QUEUE << 8) | NFQNL_MSG_PACKET)) {
                size_t hdr_size = NLMSG_HDRLEN + NLMSG_ALIGN(sizeof(struct nfgenmsg));
                if (nlh->nlmsg_len >= hdr_size) {
                    auto* attr = reinterpret_cast<struct nlattr*>(reinterpret_cast<uint8_t*>(nlh) + hdr_size);
                    size_t attr_rem = nlh->nlmsg_len - hdr_size;

                    uint32_t pkt_id = 0;
                    bool has_id = false;
                    uint8_t* payload = nullptr;
                    size_t payload_len = 0;

                    while (attr_rem >= sizeof(struct nlattr) &&
                           attr->nla_len >= sizeof(struct nlattr) &&
                           attr->nla_len <= attr_rem) {
                        uint16_t type = attr->nla_type & NLA_TYPE_MASK;
                        uint8_t* val = reinterpret_cast<uint8_t*>(attr) + NLA_HDRLEN;
                        size_t val_len = attr->nla_len - NLA_HDRLEN;

                        if (type == NFQA_PACKET_HDR && val_len >= sizeof(struct nfqnl_msg_packet_hdr)) {
                            auto* ph = reinterpret_cast<struct nfqnl_msg_packet_hdr*>(val);
                            pkt_id = ph->packet_id;
                            has_id = true;
                        } else if (type == NFQA_PAYLOAD) {
                            payload = val;
                            payload_len = val_len;
                        }

                        size_t aligned = NLA_ALIGN(attr->nla_len);
                        if (aligned > attr_rem) break;
                        attr_rem -= aligned;
                        attr = reinterpret_cast<struct nlattr*>(reinterpret_cast<uint8_t*>(attr) + aligned);
                    }

                    if (has_id) {
                        if (payload && payload_len > 0) {
                            cb(pkt_id, payload, payload_len);
                        } else {
                            SetVerdict(pkt_id, NF_ACCEPT);
                        }
                    }
                }
            }
            nlh = NLMSG_NEXT(nlh, rem);
        }
    }
}

} // namespace kfdpi

#endif // !_WIN32
