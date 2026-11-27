/********************************************************************
 * MSFS-SimConnect 电脑端 - 配置持久化（SDS v3 第 3 节）
 * 文件：%LOCALAPPDATA%\MSFS-SimConnect\config.ini
 *
 * 约定：
 *  - 全部使用 W 版 INI API，避免 A/W 混用；
 *  - ip 为空表示“自动选择本机 IP”；
 *  - LoadConfig 不抛异常：文件缺失/损坏/越界值一律回落默认值。
 ********************************************************************/
#pragma once

#include <string>

struct AppConfig {
    std::string ip;        // 空 = 自动
    int  port = 36666;
    int  intervalMs = 50;
    bool publicMode = false;
};

// %LOCALAPPDATA%\MSFS-SimConnect\config.ini（只计算路径，不创建目录/文件）
std::wstring ConfigPath();

// 读取配置；文件缺失、损坏或值越界时返回默认值，不抛异常。
AppConfig LoadConfig();

// 写入配置；必要时创建目录。全部写入成功返回 true。
bool SaveConfig(const AppConfig&);
