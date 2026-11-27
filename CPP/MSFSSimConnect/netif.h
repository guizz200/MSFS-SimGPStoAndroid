/********************************************************************
 * MSFS-SimConnect 电脑端 - 本机 IPv4 网卡枚举
 * 枚举可用于二维码 / UPnP 的本机 IPv4 地址，并选出「默认项」。
 * 接口见 SDS v3 §2；Iphlpapi.lib 的 pragma 在 netif.cpp 内，
 * 调用方无需自己写 #pragma comment(lib, ...)。
 ********************************************************************/

#pragma once

#include <string>
#include <vector>

struct NetAdapterInfo {
    std::string ip;          // 点分十进制
    std::string alias;       // 友好名
    std::string desc;        // 描述
    bool isVirtual = false;
    bool isDefault = false;  // 系统默认路由源地址
    bool isFallback = false; // 默认路由命中虚拟网卡后回退选中
    unsigned long ifIndex = 0;
};

// 枚举 IPv4 候选：已跳过非 Up / 回环 / APIPA / 空中地址，已判定虚拟网卡，
// 已选出默认项，并按「isDefault 降序 → isVirtual 升序 → ifIndex 升序」排序。
std::vector<NetAdapterInfo> EnumerateIPv4();

// 系统默认路由的源地址（GetBestRoute2 查 0.0.0.0），失败返回空串
std::string GetDefaultRouteIPv4();

// 默认项 IP（见 SDS §2.3）；无候选返回空串
std::string PickDefaultIPv4();

// 校验手填 IPv4：inet_pton 通过，且不是 0.0.0.0 / 127.0.0.0/8 /
// 169.254.0.0/16 / 224.0.0.0/4 / 255.255.255.255
bool IsValidIPv4(const std::string& s);
