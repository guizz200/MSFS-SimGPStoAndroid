/********************************************************************
 * MSFS-SimConnect 电脑端 - 本机 IPv4 网卡枚举
 *
 * 用途：给「本机 IP 选择」下拉框提供候选，并选出默认项。
 * 要点（SDS v3 §2）：
 *  - 候选 = GetAdaptersAddresses(AF_INET, SKIP_ANYCAST|SKIP_MULTICAST|SKIP_DNS_SERVER)
 *    中 OperStatus==Up、非软件回环、非 APIPA(169.254/16)、地址非空的 IPv4 单播地址；
 *    不按网关过滤（API 不提供，多网卡下也不可靠）。
 *  - 虚拟网卡只看 alias/desc 关键字（TUN/VPN 会抢默认路由），仅标记不隐藏。
 *  - 默认项：优先用默认路由源地址；若它落在虚拟网卡上则回退到第一个非虚拟
 *    候选并置 isFallback（UI 显示「默认(回退)」）。
 *  - 排序：isDefault 降序 → isVirtual 升序 → ifIndex 升序。
 ********************************************************************/

#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#pragma comment(lib, "Iphlpapi.lib")

#include "netif.h"

namespace {

// 虚拟网卡关键字：alias 或 desc 转小写后包含任一关键字即视为虚拟
const char* const kVirtualKeywords[] = {
    "vethernet", "hyper-v", "wsl", "wintun", "tap", "tun",
    "vmware", "virtualbox", "vpn", "tailscale", "zerotier"
};

// 只折叠 ASCII 大写字母：网卡描述是英文，关键字也只含 ASCII
std::string ToLowerAscii(const std::string& s)
{
    std::string r = s;
    for (char& c : r) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return r;
}

bool ContainsVirtualKeyword(const std::string& lowerText)
{
    for (const char* kw : kVirtualKeywords) {
        if (lowerText.find(kw) != std::string::npos) return true;
    }
    return false;
}

bool IsVirtualAdapter(const std::string& alias, const std::string& desc)
{
    return ContainsVirtualKeyword(ToLowerAscii(alias)) ||
           ContainsVirtualKeyword(ToLowerAscii(desc));
}

// 宽字符 → 系统 ANSI 代码页（CP_ACP）窄字符串。
// 本项目界面走 SetWindowTextA / TextOutA 等 ANSI API，源文件是 UTF-8+BOM
// （窄字面量按执行字符集转成 ACP），这里保持一致以免友好名（如「以太网」）乱码。
std::string NarrowAnsi(const wchar_t* w)
{
    if (w == nullptr || *w == L'\0') return std::string();
    const int n = WideCharToMultiByte(CP_ACP, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return std::string();
    std::string out(static_cast<size_t>(n), '\0');
    if (WideCharToMultiByte(CP_ACP, 0, w, -1, out.data(), n, nullptr, nullptr) <= 0) {
        return std::string();
    }
    out.resize(static_cast<size_t>(n - 1));
    return out;
}

std::string Ipv4ToString(const SOCKADDR_IN& sin)
{
    char buf[INET_ADDRSTRLEN] = { 0 };
    if (inet_ntop(AF_INET, &sin.sin_addr, buf, sizeof(buf)) == nullptr) {
        return std::string();
    }
    return std::string(buf);
}

bool IsApipa(uint32_t hostOrder)
{
    return (hostOrder & 0xFFFF0000u) == 0xA9FE0000u;   // 169.254.0.0/16
}

struct RawRecord {
    NetAdapterInfo info;
    bool isCandidate = false;
};

// 枚举所有带 IPv4 地址的适配器（candidate 标记是否通过 §2.1 过滤）
std::vector<RawRecord> CollectRecords()
{
    std::vector<RawRecord> out;

    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG size = 16 * 1024;
    std::vector<BYTE> buf;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 3; ++attempt) {
        buf.resize(size);
        rc = GetAdaptersAddresses(AF_INET, flags, nullptr,
                                  reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &size);
        if (rc != ERROR_BUFFER_OVERFLOW) break;
    }
    if (rc != NO_ERROR) return out;

    for (const IP_ADAPTER_ADDRESSES* a = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buf.data());
         a != nullptr; a = a->Next) {
        const std::string alias = NarrowAnsi(a->FriendlyName);
        const std::string desc = NarrowAnsi(a->Description);
        const bool isVirtual = IsVirtualAdapter(alias, desc);
        const bool isUp = (a->OperStatus == IfOperStatusUp);
        const bool isLoopback = (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK);

        for (const IP_ADAPTER_UNICAST_ADDRESS* u = a->FirstUnicastAddress;
             u != nullptr; u = u->Next) {
            if (u->Address.lpSockaddr == nullptr) continue;
            if (u->Address.lpSockaddr->sa_family != AF_INET) continue;

            const SOCKADDR_IN* sin = reinterpret_cast<const SOCKADDR_IN*>(u->Address.lpSockaddr);
            const std::string ip = Ipv4ToString(*sin);
            if (ip.empty()) continue;

            const uint32_t host = ntohl(sin->sin_addr.s_addr);

            RawRecord r;
            r.info.ip = ip;
            r.info.alias = alias;
            r.info.desc = desc;
            r.info.isVirtual = isVirtual;
            r.info.ifIndex = a->IfIndex;
            r.isCandidate = isUp && !isLoopback && host != 0 && !IsApipa(host);
            out.push_back(r);
        }
    }
    return out;
}

// §2.3：选出默认项、标记 isFallback、按排序规则整理后返回候选列表
std::vector<NetAdapterInfo> SelectAndSort()
{
    const std::vector<RawRecord> raw = CollectRecords();

    std::vector<NetAdapterInfo> candidates;
    std::map<std::string, bool> virtualByIp;   // 所有适配器地址 → 是否虚拟
    for (const RawRecord& r : raw) {
        virtualByIp[r.info.ip] = r.info.isVirtual;
        if (r.isCandidate) candidates.push_back(r.info);
    }

    const std::string bestSource = GetDefaultRouteIPv4();

    const auto findIp = [&candidates](const std::string& ip) -> int {
        for (size_t i = 0; i < candidates.size(); ++i) {
            if (candidates[i].ip == ip) return static_cast<int>(i);
        }
        return -1;
    };
    const auto firstNonVirtual = [&candidates]() -> int {
        for (size_t i = 0; i < candidates.size(); ++i) {
            if (!candidates[i].isVirtual) return static_cast<int>(i);
        }
        return -1;
    };

    int chosen = -1;
    bool fallback = false;

    if (!bestSource.empty()) {
        const int di = findIp(bestSource);
        if (di >= 0) {
            // 默认路由落在候选上：真实网卡直接用，虚拟网卡（TUN/VPN 抢路由）触发回退
            if (candidates[di].isVirtual) fallback = true;
            else chosen = di;
        } else {
            // 来源地址不在候选里（像是非 Up 或 APIPA 适配器）——仍按它是否虚拟决定回退
            const auto v = virtualByIp.find(bestSource);
            if (v != virtualByIp.end() && v->second) fallback = true;
        }
    }

    if (fallback || chosen < 0) {
        // 两种情况都取「首个非虚拟候选，全虚拟则首个」：
        //  - fallback：默认路由被虚拟网卡抢走（保留 isFallback 标记）；
        //  - chosen < 0：没有默认路由信息，或来源地址不在候选里。
        chosen = firstNonVirtual();
        if (chosen < 0 && !candidates.empty()) chosen = 0;
    }

    if (chosen >= 0) {
        candidates[static_cast<size_t>(chosen)].isDefault = true;
        candidates[static_cast<size_t>(chosen)].isFallback = fallback;
    }

    std::stable_sort(candidates.begin(), candidates.end(),
        [](const NetAdapterInfo& a, const NetAdapterInfo& b) {
            if (a.isDefault != b.isDefault) return a.isDefault;          // 默认项最前
            if (a.isVirtual != b.isVirtual) return !a.isVirtual;         // 真实网卡在前
            return a.ifIndex < b.ifIndex;
        });

    return candidates;
}

} // namespace

std::vector<NetAdapterInfo> EnumerateIPv4()
{
    return SelectAndSort();
}

std::string GetDefaultRouteIPv4()
{
    SOCKADDR_INET dest = {};
    dest.si_family = AF_INET;
    dest.Ipv4.sin_family = AF_INET;
    dest.Ipv4.sin_addr.s_addr = htonl(INADDR_ANY);   // 0.0.0.0，即默认路由

    MIB_IPFORWARD_ROW2 route = {};
    SOCKADDR_INET source = {};
    const DWORD rc = GetBestRoute2(nullptr, 0, nullptr, &dest, 0, &route, &source);
    if (rc != NO_ERROR) return std::string();
    if (source.si_family != AF_INET) return std::string();
    if (source.Ipv4.sin_addr.s_addr == 0) return std::string();   // 0.0.0.0 视为失败

    return Ipv4ToString(source.Ipv4);
}

std::string PickDefaultIPv4()
{
    const std::vector<NetAdapterInfo> list = SelectAndSort();
    if (list.empty()) return std::string();
    return list.front().ip;
}

bool IsValidIPv4(const std::string& s)
{
    if (s.empty()) return false;

    IN_ADDR addr = {};
    if (inet_pton(AF_INET, s.c_str(), &addr) != 1) return false;

    const uint32_t host = ntohl(addr.s_addr);
    if (host == 0u) return false;                              // 0.0.0.0
    if ((host >> 24) == 127u) return false;                    // 127.0.0.0/8
    if ((host & 0xFFFF0000u) == 0xA9FE0000u) return false;     // 169.254.0.0/16
    if ((host >> 28) == 0xEu) return false;                    // 224.0.0.0/4
    if (host == 0xFFFFFFFFu) return false;                     // 255.255.255.255
    return true;
}
