/********************************************************************
 * MSFS-SimConnect 电脑端 - 配置持久化实现（SDS v3 第 3 节）
 * 2026-11-27 新增
 *
 * 落盘格式（与 SDS 一致）：
 *   [net]
 *   ip=172.16.100.233
 *   port=36666
 *   [ui]
 *   interval_ms=50
 *   public_mode=0
 *
 * 说明：
 *  - 只读写上面 4 个键，文件里其它内容原样保留；
 *  - 本模块不依赖 netif.*，可独立编译/单测（SDS 第 9 节 T2a 依赖为“无”），
 *    因此这里自带一份与 netif.h IsValidIPv4 同规则的校验实现（见下）。
 ********************************************************************/

#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>

#include <string>

#include "config.h"

namespace {

constexpr int kDefaultPort = 36666;
constexpr int kDefaultIntervalMs = 50;
constexpr int kMinPort = 1;
constexpr int kMaxPort = 65535;
constexpr int kMinIntervalMs = 5;
constexpr int kMaxIntervalMs = 5000;

constexpr wchar_t kSectionNet[] = L"net";
constexpr wchar_t kSectionUi[] = L"ui";
constexpr wchar_t kKeyIp[] = L"ip";
constexpr wchar_t kKeyPort[] = L"port";
constexpr wchar_t kKeyInterval[] = L"interval_ms";
constexpr wchar_t kKeyPublic[] = L"public_mode";

constexpr wchar_t kAppDirName[] = L"MSFS-SimConnect";
constexpr wchar_t kFileName[] = L"config.ini";
constexpr wchar_t kFallbackDir[] = L".";   // LOCALAPPDATA 不可用时的退路

// UTF-8 <-> UTF-16：ini 内容为 ASCII，但路径可能含中文，故统一用 W 版 API + UTF-8 转换
std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(static_cast<size_t>(n), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n) != n)
        return std::wstring();
    return w;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr) != n)
        return std::string();
    return s;
}

// 去掉 ini 值两侧的 ASCII 空白（profile API 已裁一部分，这里防御 CR/制表符等）
std::string TrimAscii(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

// 与 netif.h 的 IsValidIPv4 规则保持一致（SDS 2.4 节）：
// 严格点分十进制四段；拒绝 0.0.0.0、127.0.0.0/8、169.254.0.0/16、224.0.0.0/4、
// 255.255.255.255；与 inet_pton(AF_INET) 一样拒绝前导 0 与多于 3 位。
// 纯字符串实现，不引入 ws2_32 依赖，便于 config 模块独立单测。
bool IsValidIPv4Address(const std::string& s) {
    if (s.empty()) return false;
    unsigned parts[4] = { 0, 0, 0, 0 };
    size_t i = 0;
    for (int p = 0; p < 4; ++p) {
        const size_t start = i;
        unsigned v = 0;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            if (i - start >= 3) return false;   // 单段超过 3 位
            v = v * 10u + static_cast<unsigned>(s[i] - '0');
            ++i;
        }
        const size_t len = i - start;
        if (len == 0) return false;
        if (len > 1 && s[start] == '0') return false;   // 前导 0
        if (v > 255u) return false;
        parts[p] = v;
        if (p < 3) {
            if (i >= s.size() || s[i] != '.') return false;
            ++i;
        }
    }
    if (i != s.size()) return false;
    if (parts[0] == 0 && parts[1] == 0 && parts[2] == 0 && parts[3] == 0) return false;  // 0.0.0.0
    if (parts[0] == 127) return false;                                                   // 127/8
    if (parts[0] == 169 && parts[1] == 254) return false;                                // 169.254/16
    if (parts[0] >= 224 && parts[0] <= 239) return false;                                // 224/4
    if (parts[0] == 255 && parts[1] == 255 && parts[2] == 255 && parts[3] == 255) return false;
    return true;
}

int ClampPort(int port) {
    return (port >= kMinPort && port <= kMaxPort) ? port : kDefaultPort;
}

int ClampIntervalMs(int ms) {
    return (ms >= kMinIntervalMs && ms <= kMaxIntervalMs) ? ms : kDefaultIntervalMs;
}

} // namespace

std::wstring ConfigPath() {
    std::wstring dir;
    // 先取长度再取内容，避免 260 字符缓冲截断（LOCALAPPDATA 可能很长）
    const DWORD need = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (need > 0) {
        std::wstring buf(static_cast<size_t>(need), L'\0');
        const DWORD got = GetEnvironmentVariableW(L"LOCALAPPDATA", buf.data(), need);
        if (got > 0 && got < need) {
            buf.resize(static_cast<size_t>(got));
            dir = buf;
        }
    }
    if (dir.empty()) dir = kFallbackDir;   // 环境变量异常时退回当前目录，仍保证函数可用
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    if (dir.empty()) dir = kFallbackDir;

    std::wstring path = dir;
    path += L'\\';
    path += kAppDirName;
    path += L'\\';
    path += kFileName;
    return path;
}

AppConfig LoadConfig() {
    AppConfig cfg;   // 默认值：ip 空 / 36666 / 50 / false
    try {
        const std::wstring path = ConfigPath();

        wchar_t ipBuf[256] = {};
        GetPrivateProfileStringW(kSectionNet, kKeyIp, L"", ipBuf, static_cast<DWORD>(_countof(ipBuf)), path.c_str());
        const std::string ip = TrimAscii(WideToUtf8(ipBuf));
        cfg.ip = IsValidIPv4Address(ip) ? ip : std::string();

        const UINT rawPort = GetPrivateProfileIntW(kSectionNet, kKeyPort, kDefaultPort, path.c_str());
        cfg.port = (rawPort >= static_cast<UINT>(kMinPort) && rawPort <= static_cast<UINT>(kMaxPort))
                       ? static_cast<int>(rawPort)
                       : kDefaultPort;

        const UINT rawInterval = GetPrivateProfileIntW(kSectionUi, kKeyInterval, kDefaultIntervalMs, path.c_str());
        cfg.intervalMs = (rawInterval >= static_cast<UINT>(kMinIntervalMs) && rawInterval <= static_cast<UINT>(kMaxIntervalMs))
                             ? static_cast<int>(rawInterval)
                             : kDefaultIntervalMs;

        cfg.publicMode = GetPrivateProfileIntW(kSectionUi, kKeyPublic, 0, path.c_str()) != 0;
    } catch (...) {
        return AppConfig{};   // 兜底：任何异常都回默认值
    }
    return cfg;
}

bool SaveConfig(const AppConfig& cfg) {
    try {
        const std::wstring path = ConfigPath();

        // 目录与 PCP nonce 目录一致：%LOCALAPPDATA%\MSFS-SimConnect
        const size_t slash = path.find_last_of(L'\\');
        if (slash != std::wstring::npos && slash > 0) {
            const std::wstring dir = path.substr(0, slash);
            // 已存在时返回 FALSE 且 GetLastError()==ERROR_ALREADY_EXISTS，属正常情况
            CreateDirectoryW(dir.c_str(), nullptr);
        }

        // 落盘前统一钳位，保证“写进去的”与“读回来的”一致（Save->Load 幂等）
        const int port = ClampPort(cfg.port);
        const int intervalMs = ClampIntervalMs(cfg.intervalMs);
        const std::string ip = IsValidIPv4Address(cfg.ip) ? cfg.ip : std::string();
        const std::wstring wIp = Utf8ToWide(ip);

        bool ok = true;
        ok = (WritePrivateProfileStringW(kSectionNet, kKeyIp, wIp.c_str(), path.c_str()) != 0) && ok;
        ok = (WritePrivateProfileStringW(kSectionNet, kKeyPort, std::to_wstring(port).c_str(), path.c_str()) != 0) && ok;
        ok = (WritePrivateProfileStringW(kSectionUi, kKeyInterval, std::to_wstring(intervalMs).c_str(), path.c_str()) != 0) && ok;
        ok = (WritePrivateProfileStringW(kSectionUi, kKeyPublic, cfg.publicMode ? L"1" : L"0", path.c_str()) != 0) && ok;
        return ok;
    } catch (...) {
        return false;
    }
}
