/********************************************************************
 * MSFS-SimGPStoAndroid 电脑端 - UPnP 端口映射封装
 * 基于 miniupnpc（BSD 协议，见 ThirdParty/miniupnpc/LICENSE）
 ********************************************************************/

#include "upnp_mapping.h"

#include <windows.h>

#include <miniupnpc.h>
#include <upnpcommands.h>
#include <upnperrors.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "Iphlpapi.lib") // minissdpc 使用 GetAdaptersAddresses/GetBestInterfaceEx

extern HWND hMainWnd;
// 注意：+3 是 PCP（WM_APP_PCP_UPDATE），UPnP 必须另用 +4，否则消息会被当成 PCP 处理
#define WM_APP_UPNP_UPDATE (WM_APP + 4)

namespace {

std::atomic<bool> g_running{ false };
std::atomic<bool> g_ok{ false };

std::mutex g_mutex;      // 保护 g_localIp / g_port / g_urls / g_igdData / g_mapped*（网络 I/O 期间会被长时间持有）
std::mutex g_statusMx;   // 只保护 g_status：UI 读状态不受网络 I/O 阻塞
std::mutex g_waitMx;  // 仅用于 g_cv 等待，和 g_mutex 分开，保证 join 时不持业务锁
std::condition_variable g_cv;
std::thread g_worker; // 由 UpnpStop 负责 join，因此不能 detach

std::string g_status;
std::string g_localIp; // 由 UpnpStart 写入；UpnpAttempt 在锁内拷局部副本后使用
int g_port = 36666;

UPNPUrls g_urls = {};
IGDdatas g_igdData = {};
bool g_mapped = false;
std::vector<std::string> g_mappedProtos;

// 写状态：独立小锁，锁序固定为 g_mutex -> g_statusMx，不会与 UI 读锁互等
void SetStatus(const std::string& s) {
    std::lock_guard<std::mutex> lk(g_statusMx);
    g_status = s;
}

void ClearStatus() {
    std::lock_guard<std::mutex> lk(g_statusMx);
    g_status.clear();
}

void NotifyUi() {
    if (hMainWnd) PostMessageW(hMainWnd, WM_APP_UPNP_UPDATE, 0, 0);
}

// 尝试建立一次映射。全程持 g_mutex，与 UpnpStop 的删映射/清理互斥；
// 因此 UpnpStop 的 join 必须放在取 g_mutex 之前，否则死锁。
bool UpnpAttempt() {
    std::lock_guard<std::mutex> lock(g_mutex);

    // 锁内取快照：之后所有映射调用都用这份端口/地址，不会被中途改掉
    const std::string portStr = std::to_string(g_port);
    const std::string localIp = g_localIp;

    // 若已有映射，先删除旧映射再重建
    if (g_mapped) {
        for (const auto& proto : g_mappedProtos) {
            UPNP_DeletePortMapping(g_urls.controlURL, g_igdData.first.servicetype,
                portStr.c_str(), proto.c_str(), NULL);
        }
        g_mappedProtos.clear();
        g_mapped = false;
        FreeUPNPUrls(&g_urls);
        g_urls = UPNPUrls();
        g_igdData = IGDdatas();
    }

    UPNPUrls urls = {};
    IGDdatas data = {};
    // 用上网网卡的 IPv4 地址强制 SSDP 从正确网卡发出（多网卡机器默认发现会选错接口）
    const std::string mcastIf = localIp;
    int err = 0;
    UPNPDev* devlist = upnpDiscover(2000,
        mcastIf.empty() ? NULL : mcastIf.c_str(), NULL, 0, 0, 2, &err);
    int index = UPNP_GetValidIGD(devlist, &urls, &data, NULL, 0, NULL, 0);
    if (devlist) freeUPNPDevlist(devlist);
    if (index != 1 && index != 2) {
        // 指定网卡发现失败时，兜底默认发现
        UPNPUrls urls2 = {};
        IGDdatas data2 = {};
        int idx2 = UPNP_GetValidIGD(NULL, &urls2, &data2, NULL, 0, NULL, 0);
        if (idx2 == 1 || idx2 == 2) {
            FreeUPNPUrls(&urls);   // 丢弃指定网卡的半成品，避免泄漏
            urls = urls2;
            data = data2;
            index = idx2;
        }
        else {
            FreeUPNPUrls(&urls2);
        }
    }
    if (index == 1 || index == 2) {
        bool anyOk = false;
        std::string failInfo;
        for (const char* proto : { "UDP" }) {   // 只映射 UDP（手机端仅用 UDP）
            int r = UPNP_AddPortMapping(urls.controlURL, data.first.servicetype,
                portStr.c_str(),
                portStr.c_str(),
                localIp.c_str(),
                "MSFS-SimConnect",
                proto,
                NULL,
                NULL);
            if (r == UPNPCOMMAND_SUCCESS) {
                g_mappedProtos.push_back(proto);
                anyOk = true;
            } else if (failInfo.empty()) {
                failInfo = strupnperror(r);
            }
        }
        if (anyOk) {
            g_urls = urls;
            g_igdData = data;
            g_mapped = true;
            g_ok = true;
            SetStatus("UPnP(IPv4)已映射" + portStr + "(UDP)");
            NotifyUi();
            return true;
        }
        SetStatus("UPnP 映射失败: " + failInfo);
        NotifyUi();
        FreeUPNPUrls(&urls);
    }
    else {
        FreeUPNPUrls(&urls);
        SetStatus("未发现支持 UPnP 的路由器");
        NotifyUi();
    }
    g_ok = false;
    return false;
}

} // namespace

void UpnpStart(const std::string& localIpv4, int port) {
    // 1) 先停旧的：删映射要用「旧端口」，而 g_port 马上要被改掉，所以先在锁内取快照
    int oldPort;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        oldPort = g_port;
    }
    UpnpStop(oldPort);

    // 2) 写入新参数（旧线程已 join 退出，此时没人并发读这些字段）
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_localIp = localIpv4;
        g_port = port;
        ClearStatus();
    }
    g_ok = false;

    // 3) 起新线程：先尝试一次，失败则每 30 秒重试（用条件变量等待，UpnpStop 可立即唤醒）
    // 防御：正常路径下 UpnpStop 已 join 过；若仍有残留线程，必须先置位再等，否则 join 会永久挂住
    if (g_worker.joinable()) {
        { std::lock_guard<std::mutex> lk(g_waitMx); g_running = false; }
        g_cv.notify_all();
        g_worker.join();
    }
    g_running = true;
    g_worker = std::thread([] {
        UpnpAttempt();
        while (g_running.load()) {
            std::unique_lock<std::mutex> lk(g_waitMx);
            g_cv.wait_for(lk, std::chrono::seconds(30), [] { return !g_running.load(); });
            lk.unlock();
            if (!g_running.load()) break;
            if (!g_ok.load()) UpnpAttempt();
        }
    });
}

void UpnpStop(int oldPort) {
    // 1) 让后台线程退出：置标志 + 唤醒 + join。此阶段绝不持有 g_mutex
    //    （UpnpAttempt 全程持 g_mutex，先取锁再 join 必然死锁）。
    //    置标志时短暂持有 g_waitMx，确保正在等待的线程不会错过这次通知。
    {
        std::lock_guard<std::mutex> lk(g_waitMx);
        g_running = false;
    }
    g_cv.notify_all();
    // 最坏阻塞 = 一次 upnpDiscover(2000) + 若干次映射调用，有界
    if (g_worker.joinable()) g_worker.join();

    // 2) 线程已退出，再取锁按「旧端口」删映射（不能用 g_port：调用方可能已经改过它）
    std::lock_guard<std::mutex> lk(g_mutex);
    const std::string portStr = std::to_string(oldPort);
    if (g_mapped) {
        for (const auto& proto : g_mappedProtos) {
            UPNP_DeletePortMapping(g_urls.controlURL, g_igdData.first.servicetype,
                portStr.c_str(), proto.c_str(), NULL);
        }
        g_mappedProtos.clear();
        g_mapped = false;
    }
    FreeUPNPUrls(&g_urls);
    g_urls = UPNPUrls();
    g_igdData = IGDdatas();
    g_ok = false;
    ClearStatus();
}

bool UpnpIsOk() {
    return g_ok.load();
}

std::string UpnpStatusText() {
    // 只锁状态小锁：即使后台正在 upnpDiscover(2s)，UI 也立即返回上一帧文案
    std::lock_guard<std::mutex> lock(g_statusMx);
    return g_status;
}
