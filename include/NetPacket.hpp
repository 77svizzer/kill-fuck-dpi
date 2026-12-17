#pragma once

#include <cstdint>
#include <cstddef>
#include <cstring>

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "windivert.h"

namespace kfdpi::net {

using IpHdr = WINDIVERT_IPHDR;
using PIpHdr = PWINDIVERT_IPHDR;
using Ipv6Hdr = WINDIVERT_IPV6HDR;
using PIpv6Hdr = PWINDIVERT_IPV6HDR;
using TcpHdr = WINDIVERT_TCPHDR;
using PTcpHdr = PWINDIVERT_TCPHDR;
using UdpHdr = WINDIVERT_UDPHDR;
using PUdpHdr = PWINDIVERT_UDPHDR;
using IcmpHdr = WINDIVERT_ICMPHDR;
using PIcmpHdr = PWINDIVERT_ICMPHDR;
using Icmpv6Hdr = WINDIVERT_ICMPV6HDR;
using PIcmpv6Hdr = PWINDIVERT_ICMPV6HDR;
using PacketAddress = WINDIVERT_ADDRESS;

constexpr size_t kMtuMax = WINDIVERT_MTU_MAX;
constexpr uint64_t kNoIpChecksum = WINDIVERT_HELPER_NO_IP_CHECKSUM;
constexpr uint64_t kNoIcmpChecksum = WINDIVERT_HELPER_NO_ICMP_CHECKSUM;
constexpr uint64_t kNoIcmpv6Checksum = WINDIVERT_HELPER_NO_ICMPV6_CHECKSUM;
constexpr uint64_t kNoTcpChecksum = WINDIVERT_HELPER_NO_TCP_CHECKSUM;
constexpr uint64_t kNoUdpChecksum = WINDIVERT_HELPER_NO_UDP_CHECKSUM;

inline bool ParsePacket(
    const void* packet,
    size_t packet_len,
    PIpHdr* pp_ip_hdr,
    PIpv6Hdr* pp_ipv6_hdr,
    uint8_t* p_protocol,
    PIcmpHdr* pp_icmp_hdr,
    PIcmpv6Hdr* pp_icmpv6_hdr,
    PTcpHdr* pp_tcp_hdr,
    PUdpHdr* pp_udp_hdr,
    void** pp_data,
    size_t* p_data_len
) {
    UINT data_len_u = 0;
    BOOL ok = WinDivertHelperParsePacket(
        packet,
        static_cast<UINT>(packet_len),
        pp_ip_hdr,
        pp_ipv6_hdr,
        p_protocol,
        pp_icmp_hdr,
        pp_icmpv6_hdr,
        pp_tcp_hdr,
        pp_udp_hdr,
        pp_data,
        p_data_len ? &data_len_u : nullptr,
        nullptr,
        nullptr
    );
    if (p_data_len) {
        *p_data_len = static_cast<size_t>(data_len_u);
    }
    return ok == TRUE;
}

inline bool CalcChecksums(
    void* packet,
    size_t packet_len,
    PacketAddress* addr,
    uint64_t flags
) {
    return WinDivertHelperCalcChecksums(
        packet,
        static_cast<UINT>(packet_len),
        addr,
        flags
    ) == TRUE;
}

} // namespace kfdpi::net

#else // Linux / POSIX

#include <arpa/inet.h>
#include <netinet/in.h>
#include <algorithm>

namespace kfdpi::net {

#pragma pack(push, 1)

struct IpHdr {
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    uint8_t Version : 4;
    uint8_t HdrLength : 4;
#else
    uint8_t HdrLength : 4;
    uint8_t Version : 4;
#endif
    uint8_t TOS;
    uint16_t Length;
    uint16_t Id;
    uint16_t FragOff0;
    uint8_t TTL;
    uint8_t Protocol;
    uint16_t Checksum;
    uint32_t SrcAddr;
    uint32_t DstAddr;
};

struct Ipv6Hdr {
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    uint8_t Version : 4;
    uint8_t TrafficClass0 : 4;
    uint8_t TrafficClass1 : 4;
    uint8_t FlowLabel0 : 4;
#else
    uint8_t TrafficClass0 : 4;
    uint8_t Version : 4;
    uint8_t FlowLabel0 : 4;
    uint8_t TrafficClass1 : 4;
#endif
    uint16_t FlowLabel1;
    uint16_t Length;
    uint8_t NextHdr;
    uint8_t HopLimit;
    uint32_t SrcAddr[4];
    uint32_t DstAddr[4];
};

struct IcmpHdr {
    uint8_t Type;
    uint8_t Code;
    uint16_t Checksum;
    uint32_t Body;
};

struct Icmpv6Hdr {
    uint8_t Type;
    uint8_t Code;
    uint16_t Checksum;
    uint32_t Body;
};

struct TcpHdr {
    uint16_t SrcPort;
    uint16_t DstPort;
    uint32_t SeqNum;
    uint32_t AckNum;
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    uint16_t HdrLength : 4;
    uint16_t Reserved1 : 4;
    uint16_t Reserved2 : 2;
    uint16_t Urg : 1;
    uint16_t Ack : 1;
    uint16_t Psh : 1;
    uint16_t Rst : 1;
    uint16_t Syn : 1;
    uint16_t Fin : 1;
#else
    uint16_t Reserved1 : 4;
    uint16_t HdrLength : 4;
    uint16_t Fin : 1;
    uint16_t Syn : 1;
    uint16_t Rst : 1;
    uint16_t Psh : 1;
    uint16_t Ack : 1;
    uint16_t Urg : 1;
    uint16_t Reserved2 : 2;
#endif
    uint16_t Window;
    uint16_t Checksum;
    uint16_t UrgPtr;
};

struct UdpHdr {
    uint16_t SrcPort;
    uint16_t DstPort;
    uint16_t Length;
    uint16_t Checksum;
};

#pragma pack(pop)

static_assert(sizeof(IpHdr) == 20, "IpHdr must be 20 bytes");
static_assert(sizeof(Ipv6Hdr) == 40, "Ipv6Hdr must be 40 bytes");
static_assert(sizeof(IcmpHdr) == 8, "IcmpHdr must be 8 bytes");
static_assert(sizeof(Icmpv6Hdr) == 8, "Icmpv6Hdr must be 8 bytes");
static_assert(sizeof(TcpHdr) == 20, "TcpHdr must be 20 bytes");
static_assert(sizeof(UdpHdr) == 8, "UdpHdr must be 8 bytes");

using PIpHdr = IpHdr*;
using PIpv6Hdr = Ipv6Hdr*;
using PIcmpHdr = IcmpHdr*;
using PIcmpv6Hdr = Icmpv6Hdr*;
using PTcpHdr = TcpHdr*;
using PUdpHdr = UdpHdr*;

struct PacketAddress {
    int64_t Timestamp{0};
    uint32_t Outbound : 1;
    uint32_t Loopback : 1;
    uint32_t IPv6 : 1;
    uint32_t IPChecksum : 1;
    uint32_t TCPChecksum : 1;
    uint32_t UDPChecksum : 1;
    uint32_t Reserved : 26;
    uint32_t IfIdx{0};
};

constexpr size_t kMtuMax = 40 + 0xFFFF;
constexpr uint64_t kNoIpChecksum = 1;
constexpr uint64_t kNoIcmpChecksum = 2;
constexpr uint64_t kNoIcmpv6Checksum = 4;
constexpr uint64_t kNoTcpChecksum = 8;
constexpr uint64_t kNoUdpChecksum = 16;

namespace detail {

inline uint32_t ChecksumAddBytes(uint32_t sum, const uint8_t* data, size_t len) {
    while (len > 1) {
        uint16_t word = 0;
        std::memcpy(&word, data, 2);
        sum += word;
        data += 2;
        len -= 2;
    }
    if (len == 1) {
        uint16_t word = 0;
        std::memcpy(&word, data, 1);
        sum += word;
    }
    return sum;
}

inline uint16_t ChecksumFold(uint32_t sum) {
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return static_cast<uint16_t>(~sum);
}

inline uint32_t PseudoHeaderSumV4(uint32_t src_addr, uint32_t dst_addr, uint8_t proto, uint16_t l4_len) {
    uint32_t sum = 0;
    sum = ChecksumAddBytes(sum, reinterpret_cast<const uint8_t*>(&src_addr), 4);
    sum = ChecksumAddBytes(sum, reinterpret_cast<const uint8_t*>(&dst_addr), 4);
    uint16_t proto_be = htons(static_cast<uint16_t>(proto));
    uint16_t len_be = htons(l4_len);
    sum += proto_be;
    sum += len_be;
    return sum;
}

inline uint32_t PseudoHeaderSumV6(const uint32_t src_addr[4], const uint32_t dst_addr[4], uint8_t proto, uint32_t l4_len) {
    uint32_t sum = 0;
    sum = ChecksumAddBytes(sum, reinterpret_cast<const uint8_t*>(src_addr), 16);
    sum = ChecksumAddBytes(sum, reinterpret_cast<const uint8_t*>(dst_addr), 16);
    uint32_t len_be = htonl(l4_len);
    uint32_t proto_be = htonl(static_cast<uint32_t>(proto));
    sum = ChecksumAddBytes(sum, reinterpret_cast<const uint8_t*>(&len_be), 4);
    sum = ChecksumAddBytes(sum, reinterpret_cast<const uint8_t*>(&proto_be), 4);
    return sum;
}

} // namespace detail

inline bool ParsePacket(
    const void* packet,
    size_t packet_len,
    PIpHdr* pp_ip_hdr,
    PIpv6Hdr* pp_ipv6_hdr,
    uint8_t* p_protocol,
    PIcmpHdr* pp_icmp_hdr,
    PIcmpv6Hdr* pp_icmpv6_hdr,
    PTcpHdr* pp_tcp_hdr,
    PUdpHdr* pp_udp_hdr,
    void** pp_data,
    size_t* p_data_len
) {
    if (pp_ip_hdr) *pp_ip_hdr = nullptr;
    if (pp_ipv6_hdr) *pp_ipv6_hdr = nullptr;
    if (p_protocol) *p_protocol = 0;
    if (pp_icmp_hdr) *pp_icmp_hdr = nullptr;
    if (pp_icmpv6_hdr) *pp_icmpv6_hdr = nullptr;
    if (pp_tcp_hdr) *pp_tcp_hdr = nullptr;
    if (pp_udp_hdr) *pp_udp_hdr = nullptr;
    if (pp_data) *pp_data = nullptr;
    if (p_data_len) *p_data_len = 0;

    if (!packet || packet_len < sizeof(IpHdr)) {
        return false;
    }

    auto* buf = const_cast<uint8_t*>(static_cast<const uint8_t*>(packet));
    uint8_t version = (buf[0] >> 4) & 0x0F;

    size_t l3_end = 0;
    size_t l4_offset = 0;
    uint8_t proto = 0;
    bool fragmented = false;

    if (version == 4) {
        auto* ip = reinterpret_cast<PIpHdr>(buf);
        size_t ip_hdr_len = static_cast<size_t>(ip->HdrLength) * 4;
        uint16_t total_len = ntohs(ip->Length);
        if (ip_hdr_len < sizeof(IpHdr) || total_len < ip_hdr_len || total_len > packet_len) {
            return false;
        }
        if (pp_ip_hdr) *pp_ip_hdr = ip;
        l3_end = total_len;
        l4_offset = ip_hdr_len;
        proto = ip->Protocol;
        uint16_t frag = ntohs(ip->FragOff0);
        if ((frag & 0x1FFFu) != 0) {
            fragmented = true;
        }
    } else if (version == 6) {
        if (packet_len < sizeof(Ipv6Hdr)) {
            return false;
        }
        auto* ip6 = reinterpret_cast<PIpv6Hdr>(buf);
        uint16_t payload_len_v6 = ntohs(ip6->Length);
        if (sizeof(Ipv6Hdr) + static_cast<size_t>(payload_len_v6) > packet_len) {
            return false;
        }
        if (pp_ipv6_hdr) *pp_ipv6_hdr = ip6;
        l3_end = sizeof(Ipv6Hdr) + static_cast<size_t>(payload_len_v6);
        l4_offset = sizeof(Ipv6Hdr);
        proto = ip6->NextHdr;

        // Пропускаем стандартные IPv6 extension headers
        while (true) {
            if (proto == 0 || proto == 43 || proto == 60) { // Hop-by-Hop, Routing, DestOpts
                if (l4_offset + 8 > l3_end) return false;
                uint8_t next = buf[l4_offset];
                size_t ext_len = (static_cast<size_t>(buf[l4_offset + 1]) + 1) * 8;
                if (l4_offset + ext_len > l3_end) return false;
                proto = next;
                l4_offset += ext_len;
            } else if (proto == 44) { // Fragment
                if (l4_offset + 8 > l3_end) return false;
                uint8_t next = buf[l4_offset];
                uint16_t frag_off = (static_cast<uint16_t>(buf[l4_offset + 2]) << 8) | buf[l4_offset + 3];
                if ((frag_off & 0xFFF8u) != 0) {
                    fragmented = true;
                }
                proto = next;
                l4_offset += 8;
                if (fragmented) break;
            } else if (proto == 51) { // Authentication Header (AH)
                if (l4_offset + 8 > l3_end) return false;
                uint8_t next = buf[l4_offset];
                size_t ext_len = (static_cast<size_t>(buf[l4_offset + 1]) + 2) * 4;
                if (l4_offset + ext_len > l3_end) return false;
                proto = next;
                l4_offset += ext_len;
            } else {
                break;
            }
        }
    } else {
        return false;
    }

    if (p_protocol) *p_protocol = proto;
    if (fragmented) {
        if (pp_data && l4_offset < l3_end) {
            *pp_data = buf + l4_offset;
            if (p_data_len) *p_data_len = l3_end - l4_offset;
        }
        return true;
    }

    size_t payload_offset = l4_offset;
    if (proto == IPPROTO_TCP) {
        if (l4_offset + sizeof(TcpHdr) > l3_end) return false;
        auto* tcp = reinterpret_cast<PTcpHdr>(buf + l4_offset);
        size_t tcp_hdr_len = static_cast<size_t>(tcp->HdrLength) * 4;
        if (tcp_hdr_len < sizeof(TcpHdr) || l4_offset + tcp_hdr_len > l3_end) return false;
        if (pp_tcp_hdr) *pp_tcp_hdr = tcp;
        payload_offset = l4_offset + tcp_hdr_len;
    } else if (proto == IPPROTO_UDP) {
        if (l4_offset + sizeof(UdpHdr) > l3_end) return false;
        auto* udp = reinterpret_cast<PUdpHdr>(buf + l4_offset);
        if (pp_udp_hdr) *pp_udp_hdr = udp;
        payload_offset = l4_offset + sizeof(UdpHdr);
    } else if (proto == IPPROTO_ICMP) {
        if (l4_offset + 4 > l3_end) return false;
        if (l4_offset + sizeof(IcmpHdr) <= l3_end) {
            if (pp_icmp_hdr) *pp_icmp_hdr = reinterpret_cast<PIcmpHdr>(buf + l4_offset);
            payload_offset = l4_offset + sizeof(IcmpHdr);
        } else {
            payload_offset = l4_offset + 4;
        }
    } else if (proto == IPPROTO_ICMPV6) {
        if (l4_offset + 4 > l3_end) return false;
        if (l4_offset + sizeof(Icmpv6Hdr) <= l3_end) {
            if (pp_icmpv6_hdr) *pp_icmpv6_hdr = reinterpret_cast<PIcmpv6Hdr>(buf + l4_offset);
            payload_offset = l4_offset + sizeof(Icmpv6Hdr);
        } else {
            payload_offset = l4_offset + 4;
        }
    }

    if (payload_offset < l3_end) {
        if (pp_data) *pp_data = buf + payload_offset;
        if (p_data_len) *p_data_len = l3_end - payload_offset;
    }

    return true;
}

inline bool CalcChecksums(
    void* packet,
    size_t packet_len,
    PacketAddress* addr,
    uint64_t flags
) {
    PIpHdr ip = nullptr;
    PIpv6Hdr ip6 = nullptr;
    uint8_t proto = 0;
    PIcmpHdr icmp = nullptr;
    PIcmpv6Hdr icmp6 = nullptr;
    PTcpHdr tcp = nullptr;
    PUdpHdr udp = nullptr;

    if (!ParsePacket(packet, packet_len, &ip, &ip6, &proto, &icmp, &icmp6, &tcp, &udp, nullptr, nullptr)) {
        return false;
    }

    auto* buf = static_cast<uint8_t*>(packet);

    if (ip != nullptr && !(flags & kNoIpChecksum)) {
        size_t ip_len = static_cast<size_t>(ip->HdrLength) * 4;
        ip->Checksum = 0;
        ip->Checksum = detail::ChecksumFold(detail::ChecksumAddBytes(0, buf, ip_len));
        if (addr) addr->IPChecksum = 1;
    }

    size_t l4_offset = 0;
    size_t l3_end = 0;
    if (ip != nullptr) {
        l3_end = std::min(packet_len, static_cast<size_t>(ntohs(ip->Length)));
        if (tcp) l4_offset = static_cast<size_t>(reinterpret_cast<uint8_t*>(tcp) - buf);
        else if (udp) l4_offset = static_cast<size_t>(reinterpret_cast<uint8_t*>(udp) - buf);
        else if (icmp) l4_offset = static_cast<size_t>(reinterpret_cast<uint8_t*>(icmp) - buf);
    } else if (ip6 != nullptr) {
        l3_end = std::min(packet_len, sizeof(Ipv6Hdr) + static_cast<size_t>(ntohs(ip6->Length)));
        if (tcp) l4_offset = static_cast<size_t>(reinterpret_cast<uint8_t*>(tcp) - buf);
        else if (udp) l4_offset = static_cast<size_t>(reinterpret_cast<uint8_t*>(udp) - buf);
        else if (icmp6) l4_offset = static_cast<size_t>(reinterpret_cast<uint8_t*>(icmp6) - buf);
    }

    if (l4_offset >= l3_end) {
        return true;
    }
    size_t l4_len = l3_end - l4_offset;

    if (tcp != nullptr && !(flags & kNoTcpChecksum)) {
        tcp->Checksum = 0;
        uint32_t sum = 0;
        if (ip != nullptr) {
            sum = detail::PseudoHeaderSumV4(ip->SrcAddr, ip->DstAddr, IPPROTO_TCP, static_cast<uint16_t>(l4_len));
        } else if (ip6 != nullptr) {
            sum = detail::PseudoHeaderSumV6(ip6->SrcAddr, ip6->DstAddr, IPPROTO_TCP, static_cast<uint32_t>(l4_len));
        }
        sum = detail::ChecksumAddBytes(sum, buf + l4_offset, l4_len);
        tcp->Checksum = detail::ChecksumFold(sum);
        if (addr) addr->TCPChecksum = 1;
    }

    if (udp != nullptr && !(flags & kNoUdpChecksum)) {
        udp->Checksum = 0;
        uint32_t sum = 0;
        if (ip != nullptr) {
            sum = detail::PseudoHeaderSumV4(ip->SrcAddr, ip->DstAddr, IPPROTO_UDP, static_cast<uint16_t>(l4_len));
        } else if (ip6 != nullptr) {
            sum = detail::PseudoHeaderSumV6(ip6->SrcAddr, ip6->DstAddr, IPPROTO_UDP, static_cast<uint32_t>(l4_len));
        }
        sum = detail::ChecksumAddBytes(sum, buf + l4_offset, l4_len);
        uint16_t csum = detail::ChecksumFold(sum);
        if (csum == 0) csum = 0xFFFF;
        udp->Checksum = csum;
        if (addr) addr->UDPChecksum = 1;
    }

    if (icmp != nullptr && !(flags & kNoIcmpChecksum)) {
        icmp->Checksum = 0;
        icmp->Checksum = detail::ChecksumFold(detail::ChecksumAddBytes(0, buf + l4_offset, l4_len));
    }

    if (icmp6 != nullptr && ip6 != nullptr && !(flags & kNoIcmpv6Checksum)) {
        icmp6->Checksum = 0;
        uint32_t sum = detail::PseudoHeaderSumV6(ip6->SrcAddr, ip6->DstAddr, IPPROTO_ICMPV6, static_cast<uint32_t>(l4_len));
        sum = detail::ChecksumAddBytes(sum, buf + l4_offset, l4_len);
        icmp6->Checksum = detail::ChecksumFold(sum);
    }

    return true;
}

} // namespace kfdpi::net

#endif
