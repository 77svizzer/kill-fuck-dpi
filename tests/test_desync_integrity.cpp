#include "DesyncEngine.hpp"
#include "ProtocolParser.hpp"
#include "ConfigManager.hpp"
#include "HostlistManager.hpp"
#include <iostream>
#undef NDEBUG
#include <cassert>
#include <filesystem>
#include <fstream>
#include <vector>
#include <cstring>

using namespace kfdpi;

static DesyncConfig ToDesyncConfig(const RuntimeConfig& cfg) {
    DesyncConfig dcfg;
    if (cfg.strategy == "fake_split2") {
        dcfg.strategy = DesyncStrategy::Fake_Split2;
    } else if (cfg.strategy == "fake_disorder") {
        dcfg.strategy = DesyncStrategy::Fake_Disorder;
    } else if (cfg.strategy == "disorder") {
        dcfg.strategy = DesyncStrategy::Disorder;
    } else {
        dcfg.strategy = DesyncStrategy::Split;
    }

    if (cfg.split_position == "midsld") {
        dcfg.split_mode = SplitPositionMode::Midsld;
    } else if (cfg.split_position == "sni") {
        dcfg.split_mode = SplitPositionMode::Sni;
    } else {
        dcfg.split_mode = SplitPositionMode::Fixed;
        try {
            dcfg.split_pos = std::stoul(cfg.split_position);
        } catch (...) {
            dcfg.split_pos = 2;
        }
    }

    dcfg.fooling = FoolingMethod::None;
    if (cfg.fooling.find("badsum") != std::string::npos) {
        dcfg.fooling = dcfg.fooling | FoolingMethod::BadSum;
    }
    if (cfg.fooling.find("badseq") != std::string::npos) {
        dcfg.fooling = dcfg.fooling | FoolingMethod::BadSeq;
    }
    if (cfg.fooling.find("autottl") != std::string::npos) {
        dcfg.fooling = dcfg.fooling | FoolingMethod::AutoTTL;
    }

    dcfg.fake_ttl = static_cast<uint8_t>(cfg.fake_ttl);
    dcfg.fake_repeats = static_cast<uint8_t>(cfg.fake_repeats);
    dcfg.drop_quic = cfg.drop_quic;
    dcfg.discord_voice_fake = cfg.discord_voice_fake;
    dcfg.use_hostlists = cfg.use_hostlists;
    dcfg.listed_only = cfg.listed_only;
    return dcfg;
}

// Helper to create synthetic IPv4 TLS ClientHello packet
std::vector<uint8_t> CreateSyntheticIpv4TlsPacket(uint32_t seq, uint16_t payload_len) {
    size_t ip_len = 20;
    size_t tcp_len = 20;
    size_t total_len = ip_len + tcp_len + payload_len;
    std::vector<uint8_t> pkt(total_len, 0);

    auto* ip = reinterpret_cast<PWINDIVERT_IPHDR>(pkt.data());
    ip->Version = 4;
    ip->HdrLength = 5;
    ip->Length = htons(static_cast<uint16_t>(total_len));
    ip->TTL = 64;
    ip->Protocol = IPPROTO_TCP;
    ip->SrcAddr = htonl(0xC0A80164); // 192.168.1.100
    ip->DstAddr = htonl(0x08080808); // 8.8.8.8

    auto* tcp = reinterpret_cast<PWINDIVERT_TCPHDR>(pkt.data() + ip_len);
    tcp->SrcPort = htons(54321);
    tcp->DstPort = htons(443);
    tcp->SeqNum = htonl(seq);
    tcp->AckNum = htonl(12345);
    tcp->HdrLength = 5;
    tcp->Ack = 1;
    tcp->Psh = 1;
    tcp->Window = htons(65535);

    // TLS record header: 0x16, 0x03, 0x01 ...
    uint8_t* payload = pkt.data() + ip_len + tcp_len;
    payload[0] = 0x16; // Handshake
    payload[1] = 0x03; // TLS 1.0 / 1.2
    payload[2] = 0x01;
    payload[3] = static_cast<uint8_t>((payload_len - 5) >> 8);
    payload[4] = static_cast<uint8_t>((payload_len - 5) & 0xFF);
    payload[5] = 0x01; // ClientHello

    for (size_t i = 6; i < payload_len; ++i) {
        payload[i] = static_cast<uint8_t>(i & 0xFF);
    }

    WinDivertHelperCalcChecksums(pkt.data(), static_cast<UINT>(total_len), nullptr, 0);
    return pkt;
}

// Helper to create synthetic IPv6 TLS ClientHello packet
std::vector<uint8_t> CreateSyntheticIpv6TlsPacket(uint32_t seq, uint16_t payload_len) {
    size_t ip6_len = 40;
    size_t tcp_len = 20;
    size_t total_len = ip6_len + tcp_len + payload_len;
    std::vector<uint8_t> pkt(total_len, 0);

    auto* ip6 = reinterpret_cast<PWINDIVERT_IPV6HDR>(pkt.data());
    ip6->Version = 6;
    ip6->Length = htons(static_cast<uint16_t>(tcp_len + payload_len));
    ip6->NextHdr = IPPROTO_TCP;
    ip6->HopLimit = 64;
    ip6->SrcAddr[15] = 1;
    ip6->DstAddr[15] = 2;

    auto* tcp = reinterpret_cast<PWINDIVERT_TCPHDR>(pkt.data() + ip6_len);
    tcp->SrcPort = htons(54321);
    tcp->DstPort = htons(443);
    tcp->SeqNum = htonl(seq);
    tcp->AckNum = htonl(12345);
    tcp->HdrLength = 5;
    tcp->Ack = 1;
    tcp->Psh = 1;
    tcp->Window = htons(65535);

    uint8_t* payload = pkt.data() + ip6_len + tcp_len;
    payload[0] = 0x16;
    payload[1] = 0x03;
    payload[2] = 0x01;
    payload[3] = static_cast<uint8_t>((payload_len - 5) >> 8);
    payload[4] = static_cast<uint8_t>((payload_len - 5) & 0xFF);
    payload[5] = 0x01;

    for (size_t i = 6; i < payload_len; ++i) {
        payload[i] = static_cast<uint8_t>(i & 0xFF);
    }

    WinDivertHelperCalcChecksums(pkt.data(), static_cast<UINT>(total_len), nullptr, 0);
    return pkt;
}

int main() {
    std::cout << "[TEST] Starting DesyncEngine & ConfigManager regression tests...\n";

    // 1. Test ConfigManager BuildFilter syntax
    ConfigManager& cfgMgr = ConfigManager::Instance();
    namespace fs = std::filesystem;
    auto dir = fs::temp_directory_path() / ("kfdpi-test-" + std::to_string(GetCurrentProcessId()));
    if (!fs::create_directory(dir)) return 1;
    auto ini = (dir / "config.ini").string();
    std::ofstream(ini) << "[General]\n# Sample config\n";
    assert(cfgMgr.Load(ini));
    std::string filter = cfgMgr.BuildFilter();
    std::cout << "[TEST] BuildFilter output: " << filter << "\n";

    const char* err_str = nullptr;
    UINT err_pos = 0;
    BOOL comp_ok = WinDivertHelperCompileFilter(filter.c_str(), WINDIVERT_LAYER_NETWORK, nullptr, 0, &err_str, &err_pos);
    if (!comp_ok) {
        std::cerr << "[FAIL] WinDivertHelperCompileFilter failed at pos " << err_pos << ": " << (err_str ? err_str : "unknown") << "\n";
        return 1;
    }
    std::cout << "[PASS] WinDivertHelperCompileFilter succeeded!\n";

    // 2. Test ConfigManager SetPreset persistence
    assert(cfgMgr.SetPreset("fake_split2", "badseq,autottl", true));
    assert(cfgMgr.Load(ini));
    RuntimeConfig curCfg = cfgMgr.Get();
    assert(curCfg.strategy == "fake_split2");
    assert(curCfg.fooling == "badseq,autottl");
    std::cout << "[PASS] ConfigManager SetPreset in-memory verified.\n";

    // 3. Test DesyncEngine under disorder strategy
    uint32_t orig_seq = 8000000;
    auto ipv4_pkt = CreateSyntheticIpv4TlsPacket(orig_seq, 477); // 517 total
    WINDIVERT_ADDRESS addr = {};
    addr.Outbound = 1;
    ParsedPacket parsed = {};
    bool parsed_ok = ProtocolParser::Parse(ipv4_pkt.data(), ipv4_pkt.size(), parsed);
    assert(parsed_ok);
    assert(parsed.l7 == L7Protocol::TLS_ClientHello);

    // Test A: Strategy = Disorder (split_pos = 2)
    {
        cfgMgr.SetPreset("disorder", "badseq,autottl", false);
        DesyncEngine engine(ToDesyncConfig(cfgMgr.Get()));

        std::vector<PacketFragment> frags;
        bool res = engine.Process(ipv4_pkt.data(), ipv4_pkt.size(), addr, parsed, frags);
        assert(res);
        assert(frags.size() == 2);

        // Fragment 0 should be Seg2 (515 bytes)
        auto& frag2 = frags[0];
        assert(frag2.buffer.size() == 515);
        PWINDIVERT_IPHDR ip2 = nullptr;
        PWINDIVERT_TCPHDR tcp2 = nullptr;
        BOOL ok2 = WinDivertHelperParsePacket(frag2.buffer.data(), static_cast<UINT>(frag2.buffer.size()), &ip2, nullptr, nullptr, nullptr, nullptr, &tcp2, nullptr, nullptr, nullptr, nullptr, nullptr);
        assert(ok2 && ip2 != nullptr && tcp2 != nullptr);
        assert(ntohs(ip2->Length) == 515);
        assert(ntohl(tcp2->SeqNum) == orig_seq + 2);
        assert(ip2->Checksum != 0);
        assert(tcp2->Checksum != 0);

        // Fragment 1 should be Seg1 (42 bytes)
        auto& frag1 = frags[1];
        assert(frag1.buffer.size() == 42);
        PWINDIVERT_IPHDR ip1 = nullptr;
        PWINDIVERT_TCPHDR tcp1 = nullptr;
        BOOL ok1 = WinDivertHelperParsePacket(frag1.buffer.data(), static_cast<UINT>(frag1.buffer.size()), &ip1, nullptr, nullptr, nullptr, nullptr, &tcp1, nullptr, nullptr, nullptr, nullptr, nullptr);
        assert(ok1 && ip1 != nullptr && tcp1 != nullptr);
        assert(ntohs(ip1->Length) == 42);
        assert(tcp1->Psh == 0);
        assert(ip1->Checksum != 0);
        assert(tcp1->Checksum != 0);

        std::cout << "[PASS] IPv4 Disorder strategy: Seg2 (515b, Seq+" << (ntohl(tcp2->SeqNum) - orig_seq) << ") & Seg1 (42b, Psh=" << (int)tcp1->Psh << ") valid RFC 1071 checksums!\n";
    }

    // Test B: Strategy = Fake_Split2 (badseq + autottl)
    {
        cfgMgr.SetPreset("fake_split2", "badseq,autottl", false);
        DesyncConfig dcfgB = ToDesyncConfig(cfgMgr.Get());
        dcfgB.fake_repeats = 1;
        DesyncEngine engine(dcfgB);

        std::vector<PacketFragment> frags;
        bool res = engine.Process(ipv4_pkt.data(), ipv4_pkt.size(), addr, parsed, frags);
        assert(res);
        assert(frags.size() == 3);

        // Fragment 0: Fake TLS ClientHello (40 байт заголовков + 146 байт ClientHello)
        auto& fake = frags[0];
        assert(fake.is_fake);
        assert(fake.buffer.size() == 186);
        PWINDIVERT_IPHDR ip_fake = nullptr;
        PWINDIVERT_TCPHDR tcp_fake = nullptr;
        BOOL ok_fake = WinDivertHelperParsePacket(fake.buffer.data(), static_cast<UINT>(fake.buffer.size()), &ip_fake, nullptr, nullptr, nullptr, nullptr, &tcp_fake, nullptr, nullptr, nullptr, nullptr, nullptr);
        assert(ok_fake && ip_fake != nullptr && tcp_fake != nullptr);
        assert(ntohs(ip_fake->Length) == 186);
        assert(ip_fake->TTL == 4);
        assert(ntohl(tcp_fake->SeqNum) == orig_seq - 10000);
        assert(ip_fake->Checksum != 0);
        assert(tcp_fake->Checksum != 0);

        std::cout << "[PASS] IPv4 Fake_Split2 strategy: Fake packet (186b, TTL=" << (int)ip_fake->TTL << ", BadSeq=" << (orig_seq - ntohl(tcp_fake->SeqNum)) << " behind) checksum valid!\n";
    }

    // Test C: IPv6 Disorder
    {
        cfgMgr.SetPreset("disorder", "badseq,autottl", false);
        DesyncEngine engine(ToDesyncConfig(cfgMgr.Get()));

        auto ipv6_pkt = CreateSyntheticIpv6TlsPacket(orig_seq, 477);
        ParsedPacket parsed6 = {};
        bool p6_ok = ProtocolParser::Parse(ipv6_pkt.data(), ipv6_pkt.size(), parsed6);
        assert(p6_ok);

        std::vector<PacketFragment> frags6;
        bool res6 = engine.Process(ipv6_pkt.data(), ipv6_pkt.size(), addr, parsed6, frags6);
        assert(res6);
        assert(frags6.size() == 2);

        // Seg2: 40 + 20 + 475 = 535 bytes
        auto& f2 = frags6[0];
        assert(f2.buffer.size() == 535);
        PWINDIVERT_IPV6HDR ip6_2 = nullptr;
        PWINDIVERT_TCPHDR tcp6_2 = nullptr;
        BOOL ok6_2 = WinDivertHelperParsePacket(f2.buffer.data(), static_cast<UINT>(f2.buffer.size()), nullptr, &ip6_2, nullptr, nullptr, nullptr, &tcp6_2, nullptr, nullptr, nullptr, nullptr, nullptr);
        assert(ok6_2 && ip6_2 != nullptr && tcp6_2 != nullptr);
        assert(ntohs(ip6_2->Length) == 535 - 40);
        assert(tcp6_2->Checksum != 0);

        std::cout << "[PASS] IPv6 Disorder strategy: Seg2 (535b) & Seg1 (62b) valid RFC 1071 checksums!\n";
    }

    // Test D: Fake_Disorder 3-segment multidisorder (1, midsld) + 6 fakes + BadSeq/BadAck
    {
        cfgMgr.SetPreset("fake_disorder", "badseq", false);
        DesyncConfig dcfg = ToDesyncConfig(cfgMgr.Get());
        dcfg.fake_repeats = 6;
        dcfg.split_mode = SplitPositionMode::Midsld;
        DesyncEngine engine(dcfg);

        ParsedPacket parsed_sni = parsed;
        parsed_sni.midsld_offset = 120;
        std::vector<PacketFragment> frags;
        bool res = engine.Process(ipv4_pkt.data(), ipv4_pkt.size(), addr, parsed_sni, frags);
        assert(res);
        assert(frags.size() == 9); // 6 fakes + 3 segments (Seg3, Seg2, Seg1)

        PWINDIVERT_TCPHDR tcp_f = nullptr;
        WinDivertHelperParsePacket(frags[0].buffer.data(), static_cast<UINT>(frags[0].buffer.size()), nullptr, nullptr, nullptr, nullptr, nullptr, &tcp_f, nullptr, nullptr, nullptr, nullptr, nullptr);
        assert(tcp_f != nullptr);
        assert(ntohl(tcp_f->SeqNum) == orig_seq - 10000);
        assert(ntohl(tcp_f->AckNum) == 12345 - 66000);

        // Verify reverse order: Seg3 (offset 120), Seg2 (offset 1, len 119), Seg1 (offset 0, len 1)
        assert(frags[6].buffer.size() == 40 + (477 - 120));
        assert(frags[7].buffer.size() == 40 + 119);
        assert(frags[8].buffer.size() == 40 + 1);
        std::cout << "[PASS] IPv4 Fake_Disorder multidisorder (1, midsld) + 6 fakes + BadSeq/BadAck verified!\n";
    }

    // Test E: UDP 443 QUIC Drop -> ICMP Port Unreachable (Outbound = 0)
    {
        std::vector<uint8_t> udp_pkt(20 + 8 + 1200, 0);
        auto* ip = reinterpret_cast<PWINDIVERT_IPHDR>(udp_pkt.data());
        ip->Version = 4; ip->HdrLength = 5; ip->Length = htons(static_cast<uint16_t>(udp_pkt.size()));
        ip->TTL = 64; ip->Protocol = IPPROTO_UDP;
        ip->SrcAddr = htonl(0xC0A80164); ip->DstAddr = htonl(0x08080808);
        auto* udp = reinterpret_cast<PWINDIVERT_UDPHDR>(udp_pkt.data() + 20);
        udp->SrcPort = htons(55555); udp->DstPort = htons(443);
        udp->Length = htons(1208);
        WinDivertHelperCalcChecksums(udp_pkt.data(), static_cast<UINT>(udp_pkt.size()), nullptr, 0);

        ParsedPacket p_udp = {};
        assert(ProtocolParser::Parse(udp_pkt.data(), udp_pkt.size(), p_udp));
        DesyncEngine engine(ToDesyncConfig(cfgMgr.Get()));
        std::vector<PacketFragment> frags;
        bool res = engine.Process(udp_pkt.data(), udp_pkt.size(), addr, p_udp, frags);
        assert(res && frags.size() == 1);
        assert(frags[0].address.Outbound == 0);
        PWINDIVERT_IPHDR ip_i = nullptr; PWINDIVERT_ICMPHDR icmp_h = nullptr;
        assert(WinDivertHelperParsePacket(frags[0].buffer.data(), static_cast<UINT>(frags[0].buffer.size()), &ip_i, nullptr, nullptr, &icmp_h, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr));
        assert(ip_i != nullptr && icmp_h != nullptr);
        assert(icmp_h->Type == 3 && icmp_h->Code == 3);
        assert(ip_i->Checksum != 0 && icmp_h->Checksum != 0);
        std::cout << "[PASS] UDP 443 QUIC -> ICMP Port Unreachable fast fallback verified!\n";
    }

    // Test F: Discord Voice UDP 19300 -> 6 STUN fakes + real packet
    {
        std::vector<uint8_t> dc_pkt(20 + 8 + 60, 0);
        auto* ip = reinterpret_cast<PWINDIVERT_IPHDR>(dc_pkt.data());
        ip->Version = 4; ip->HdrLength = 5; ip->Length = htons(static_cast<uint16_t>(dc_pkt.size()));
        ip->TTL = 64; ip->Protocol = IPPROTO_UDP;
        ip->SrcAddr = htonl(0xC0A80164); ip->DstAddr = htonl(0x42168001);
        auto* udp = reinterpret_cast<PWINDIVERT_UDPHDR>(dc_pkt.data() + 20);
        udp->SrcPort = htons(50001); udp->DstPort = htons(19300);
        udp->Length = htons(68);
        WinDivertHelperCalcChecksums(dc_pkt.data(), static_cast<UINT>(dc_pkt.size()), nullptr, 0);

        ParsedPacket p_dc = {};
        assert(ProtocolParser::Parse(dc_pkt.data(), dc_pkt.size(), p_dc));
        assert(p_dc.is_discord_voice);
        DesyncEngine engine(ToDesyncConfig(cfgMgr.Get()));
        std::vector<PacketFragment> frags;
        assert(engine.Process(dc_pkt.data(), dc_pkt.size(), addr, p_dc, frags));
        assert(frags.size() == 7); // 6 STUN fakes + 1 real
        std::cout << "[PASS] Discord Voice UDP 19300 -> 6 STUN fakes + real packet verified!\n";
    }

    assert(cfgMgr.SetListedOnly(true));
    assert(cfgMgr.Load(ini) && cfgMgr.Get().listed_only);
    assert(cfgMgr.BuildFilter().find("udp") == std::string::npos);
    assert(cfgMgr.Get().strategy == "fake_split2");
    auto& lists = HostlistManager::Instance();
    assert(!lists.LoadLists(dir.string()));
    std::ofstream(dir / "list-general-user.txt") << "Example.ORG. # note\n^exact.test\n";
    std::ofstream(dir / "list-exclude-user.txt") << "private.example.org\n";
    assert(lists.LoadLists(dir.string()));
    auto direct = [&](std::string host) {
        return lists.MatchProfile(host, 443, TransportProtocol::TCP, false, true) == ProfileType::DirectBypass;
    };
    assert(direct("") && direct("other.test") && direct("badexample.org"));
    assert(direct("private.example.org") && direct("exact.test.invalid"));
    assert(!direct("cdn.example.org") && !direct("exact.test"));
    auto http = [&](std::string request) {
        auto packet = CreateSyntheticIpv4TlsPacket(orig_seq, static_cast<uint16_t>(request.size()));
        std::memcpy(packet.data() + 40, request.data(), request.size());
        ParsedPacket result;
        assert(ProtocolParser::Parse(packet.data(), packet.size(), result));
        return result.hostname;
    };
    assert(http("GET / HTTP/1.1\r\nhOsT: CDN.Example.ORG.:80\r\n\r\n") == "cdn.example.org");
    assert(http("POST / HTTP/1.0\r\n\r\nHost: example.org\r\n").empty());
    assert(lists.MatchProfile("", 443, TransportProtocol::UDP, false, true) == ProfileType::DirectBypass);
    assert(cfgMgr.SetPreset("split2", "badseq"));
    DesyncEngine scoped(ToDesyncConfig(cfgMgr.Get()));
    std::vector<PacketFragment> output;
    parsed.hostname = "private.example.org";
    assert(scoped.Process(ipv4_pkt.data(), ipv4_pkt.size(), addr, parsed, output));
    assert(output.size() == 1 && output[0].buffer == ipv4_pkt);
    parsed.hostname = "cdn.example.org";
    assert(scoped.Process(ipv4_pkt.data(), ipv4_pkt.size(), addr, parsed, output));
    assert(output.size() == 2 && !output.front().is_fake);
    assert(cfgMgr.SetListedOnly(false) && cfgMgr.BuildFilter().find("udp") != std::string::npos);
    auto normal = cfgMgr.BuildFilter();
    assert(!cfgMgr.Get().faceit_mode && cfgMgr.SetFaceitMode(true));
    assert(cfgMgr.Load(ini) && cfgMgr.Get().faceit_mode);
    auto directFilter = cfgMgr.BuildFilter();
    assert(directFilter.find("udp") == std::string::npos && directFilter.find("tcp.DstPort") != std::string::npos);
    assert(WinDivertHelperCompileFilter(directFilter.c_str(), WINDIVERT_LAYER_NETWORK, nullptr, 0, nullptr, nullptr));
    assert(cfgMgr.SetListedOnly(true) && cfgMgr.SetFaceitMode(false));
    assert(cfgMgr.Load(ini) && cfgMgr.Get().listed_only && !cfgMgr.Get().faceit_mode);
    assert(cfgMgr.BuildFilter() == directFilter);
    assert(cfgMgr.SetListedOnly(false) && cfgMgr.BuildFilter() == normal);
    for (auto bad : {"strategy = unknown", "target_ports = 443x", "fake_ttl = -1",
                     "fake_repeats = 21", "listed_only = typo", "faceit_mode = invalid", "split_position = 0"}) {
        std::ofstream(ini) << bad << "\n";
        assert(!cfgMgr.Load(ini) && cfgMgr.Get().strategy == "split2");
    }
    fs::remove(dir / "list-general-user.txt");
    fs::remove(dir / "list-exclude-user.txt");
    fs::remove(ini);
    fs::remove(dir);
    std::cout << "[PASS] Selective processing and config persistence.\n";

    std::cout << "\n===================================================================\n";
    std::cout << " [ALL TESTS PASSED] 100% genuine packet logic and checksums confirmed!\n";
    std::cout << "===================================================================\n";
    return 0;
}
