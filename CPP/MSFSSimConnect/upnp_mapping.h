/********************************************************************
 * MSFS-SimGPStoAndroid 电脑端 - UPnP 端口映射封装
 * 基于 miniupnpc（BSD 协议，见 ThirdParty/miniupnpc/LICENSE）
 ********************************************************************/

#pragma once

#include <string>

// 启动 UPnP 端口映射（后台线程，失败时每 30 秒重试一次）。
// 允许重复调用：内部先按「当前记录的端口」停掉旧映射与旧线程，再用新参数重建，立即生效。
// localIpv4 为空时 SSDP 走系统默认网卡。
void UpnpStart(const std::string& localIpv4, int port);

// 停止后台线程并删除已建立的映射。
// oldPort 必须传「当前映射实际使用的端口」：调用方通常先备份旧端口再调用本函数。
// 若改用新端口删除，旧映射会残留在路由器上。
void UpnpStop(int oldPort);

bool UpnpIsOk();
std::string UpnpStatusText();
