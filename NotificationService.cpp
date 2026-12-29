#include "pch.h"
#include "NotificationService.h"

#include "TrayIcon.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

#include <winrt/Microsoft.Windows.AppNotifications.Builder.h>

namespace MyFinderBattery
{
    using namespace winrt::Microsoft::Windows::AppNotifications;
    using namespace winrt::Microsoft::Windows::AppNotifications::Builder;

    namespace
    {
        constexpr int kLowRecover = 5;
        // 只做 60 秒去抖：5 分钟窗口会把“拔下再插上”的正常操作吞掉，
        // 表现为充电提示有时不出现。
        constexpr uint64_t kChargingQuietMs = 60 * 1000;
        // 充电状态在两种数据源之间抖动时，只有持续断开 2 分钟才算新一次充电，
        // 避免有线键盘反复弹“正在充电”。
        constexpr uint64_t kChargingOffQuietMs = 120 * 1000;

        std::wstring DisplayName(Models::DeviceInfo const& device)
        {
            return device.Name.empty() ? L"设备" : device.Name;
        }

        void LogNotificationFailure(std::wstring const& text)
        {
            try
            {
                wchar_t temp[MAX_PATH]{};
                GetTempPathW(MAX_PATH, temp);
                std::ofstream stream(std::wstring(temp) + L"mfb-notify.log",
                    std::ios::app | std::ios::binary);
                auto line = "[" + std::to_string(GetTickCount64()) + "] " +
                    winrt::to_string(text) + "\n";
                stream.write(line.data(), static_cast<std::streamsize>(line.size()));
            }
            catch (...)
            {
            }
        }
    }

    NotificationService& NotificationService::Instance()
    {
        static NotificationService service;
        return service;
    }

    bool NotificationService::Initialize(std::function<void(std::wstring)> onActivated)
    {
        m_onActivated = std::move(onActivated);
        try
        {
            if (!AppNotificationManager::IsSupported())
            {
                return false;
            }
            auto manager = AppNotificationManager::Default();
            m_toastToken = manager.NotificationInvoked(
                [this](auto const&, AppNotificationActivatedEventArgs const& args)
                {
                    std::wstring deviceId;
                    try
                    {
                        auto values = args.Arguments();
                        if (values.HasKey(L"device"))
                        {
                            deviceId = std::wstring(values.Lookup(L"device"));
                        }
                    }
                    catch (...)
                    {
                    }
                    if (m_onActivated)
                    {
                        m_onActivated(std::move(deviceId));
                    }
                });
            try
            {
                wchar_t path[MAX_PATH]{};
                GetModuleFileNameW(nullptr, path, MAX_PATH);
                auto icon = (std::filesystem::path(path).parent_path() /
                    L"Assets" / L"app-icon.ico").wstring();
                if (GetFileAttributesW(icon.c_str()) != INVALID_FILE_ATTRIBUTES)
                {
                    manager.Register(L"Watt Hub",
                        winrt::Windows::Foundation::Uri{ winrt::hstring(icon) });
                }
                else
                {
                    manager.Register();
                }
            }
            catch (...)
            {
                manager.Register();
            }
            m_toastReady = true;
            return true;
        }
        catch (winrt::hresult_error const& error)
        {
            LogNotificationFailure(L"initialize: " + std::to_wstring(error.code()) + L" " +
                std::wstring(error.message()));
            m_toastReady = false;
            return false;
        }
        catch (...)
        {
            LogNotificationFailure(L"initialize: unknown error");
            m_toastReady = false;
            return false;
        }
    }

    void NotificationService::Shutdown()
    {
        if (!m_toastReady)
        {
            return;
        }
        try
        {
            auto manager = AppNotificationManager::Default();
            manager.NotificationInvoked(m_toastToken);
            manager.Unregister();
        }
        catch (...)
        {
        }
        m_toastReady = false;
    }

    void NotificationService::SetTray(TrayIcon* tray)
    {
        m_tray = tray;
    }

    void NotificationService::Post(std::wstring const& title, std::wstring const& body,
        std::wstring const& tag, std::wstring const& deviceId)
    {
        if (m_toastReady)
        {
            try
            {
                auto builder = AppNotificationBuilder()
                    .AddArgument(L"action", L"battery");
                if (!deviceId.empty())
                {
                    builder = builder.AddArgument(L"device", winrt::hstring(deviceId));
                }
                auto notification = builder
                    .AddText(winrt::hstring(title))
                    .AddText(winrt::hstring(body))
                    .BuildNotification();
                notification.Tag(winrt::hstring(tag));
                notification.Group(L"battery");
                AppNotificationManager::Default().Show(notification);
                LogNotificationFailure(L"post: " + title + L" | " + body +
                    L" | tag=" + tag);
                return;
            }
            catch (winrt::hresult_error const& error)
            {
                LogNotificationFailure(L"show: " + std::to_wstring(error.code()) + L" " +
                    std::wstring(error.message()));
                // 管理员启动或系统通知被禁用时，退回托盘气泡。
                m_toastReady = false;
            }
            catch (...)
            {
                LogNotificationFailure(L"show: unknown error");
                m_toastReady = false;
            }
        }
        if (m_tray != nullptr)
        {
            m_tray->ShowBalloon(title, body);
            LogNotificationFailure(L"balloon: " + title + L" | " + body);
        }
    }

    void NotificationService::Evaluate(Models::DeviceInfo const& device, int threshold,
        bool lowEnabled, bool chargingNotify, bool chargedNotify,
        std::wstring const& estimateText)
    {
        if (device.Id.empty())
        {
            return;
        }
        uint64_t now = GetTickCount64();
        m_lastSeenAt[device.Id] = now;
        if (device.Percent < 0 || !device.Online)
        {
            return;
        }
        bool current = device.Fresh || device.MeasurementState == L"current";
        if (!current || device.SourceQuality == L"cached")
        {
            return;
        }

        int cap = std::clamp(device.Percent, 0, 100);
        bool charging = device.ChargingKnown && device.Charging;
        auto name = DisplayName(device);
        std::wstring suffix = device.Id.size() > 12
            ? device.Id.substr(device.Id.size() - 12) : device.Id;

        if (lowEnabled)
        {
            int level = std::clamp(threshold, 5, 50);
            bool low = cap <= level && !charging;
            if (low && !m_wasLow[device.Id])
            {
                std::wstring body = name + L" 剩余 " + std::to_wstring(cap);
                if (!estimateText.empty())
                {
                    body += L"，预计还能用 " + estimateText;
                }
                body += L"。";
                Post(L"电量偏低", body, L"low-" + suffix, device.Id);
                m_wasLow[device.Id] = true;
            }
            else if (!low && (charging || cap >= level + kLowRecover))
            {
                // 读数在阈值附近来回抖动时不重复提醒；充电或明显回升才重新武装。
                m_wasLow[device.Id] = false;
            }
        }
        else
        {
            m_wasLow[device.Id] = false;
        }

        // 进程启动后第一次看到某设备时只记录当前状态，不发充电/充满提示：
        // 应用重启或安装更新后，正在充电的设备不该再弹一次。
        if (m_chargingSeeded.find(device.Id) == m_chargingSeeded.end())
        {
            m_chargingSeeded.insert(device.Id);
            m_wasCharging[device.Id] = charging;
            m_chargedNotified[device.Id] = charging && cap >= 100;
            if (!charging)
            {
                m_chargingOffSince[device.Id] = now;
            }
        }

        auto chargingState = m_wasCharging.find(device.Id);
        bool wasCharging = chargingState != m_wasCharging.end() && chargingState->second;
        if (charging != wasCharging)
        {
            LogNotificationFailure(L"charging " + name +
                (charging ? L" -> 1" : L" -> 0") +
                L" cap=" + std::to_wstring(cap) + L" id=" + suffix);
        }
        if (charging)
        {
            if (!wasCharging)
            {
                // 只有持续没充电超过 2 分钟才视为新一次充电；
                // 有线键盘在“有线/接收器”两个数据源之间抖动时不会反复弹。
                bool sustainedOff = true;
                auto off = m_chargingOffSince.find(device.Id);
                if (off != m_chargingOffSince.end() && now - off->second < kChargingOffQuietMs)
                {
                    sustainedOff = false;
                }
                if (sustainedOff)
                {
                    m_chargedNotified[device.Id] = false;
                    // 插上时已经满电：只发“已充满”，不再叠一条“正在充电”。
                    if (cap < 100 && chargingNotify &&
                        now - m_lastChargingAt[device.Id] >= kChargingQuietMs)
                    {
                        m_lastChargingAt[device.Id] = now;
                        Post(L"正在充电",
                            name + L" 已接上电源，当前 " + std::to_wstring(cap) + L"。",
                            L"charge-" + suffix, device.Id);
                    }
                }
            }
            m_wasCharging[device.Id] = true;

            // 一直挂在充电器上也会在到达 100 时发一次“已充满”。
            if (chargedNotify && cap >= 100 && !m_chargedNotified[device.Id])
            {
                m_chargedNotified[device.Id] = true;
                Post(L"已充满", name + L" 已充满，当前 " + std::to_wstring(cap) + L"。",
                    L"full-" + suffix, device.Id);
            }
        }
        else
        {
            if (wasCharging)
            {
                m_chargingOffSince[device.Id] = now;
                // 拔掉时电量已经很高，但充电期间没读到 100：补一次充满提示。
                if (chargedNotify && cap >= 95 && !m_chargedNotified[device.Id])
                {
                    m_chargedNotified[device.Id] = true;
                    Post(L"已充满", name + L" 已充满，当前 " + std::to_wstring(cap) + L"。",
                        L"full-" + suffix, device.Id);
                }
            }
            m_wasCharging[device.Id] = false;
        }
    }

    void NotificationService::RetainDevices(
        std::unordered_set<std::wstring> const& deviceIds)
    {
        constexpr uint64_t kAbsentGraceMs = 10 * 60 * 1000;
        uint64_t now = GetTickCount64();
        auto stale = [&](std::wstring const& id)
        {
            auto seen = m_lastSeenAt.find(id);
            return seen == m_lastSeenAt.end() || now - seen->second > kAbsentGraceMs;
        };
        auto prune = [&](auto& values)
        {
            for (auto it = values.begin(); it != values.end();)
            {
                if (deviceIds.find(it->first) == deviceIds.end() && stale(it->first))
                {
                    it = values.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        };
        // 低电状态可以按缺失重置；充电会话不能按“设备暂时不在快照里”重置，
        // 否则轮询/部分快照一抖动就再来一条“正在充电”。充电会话只由一次
        // 真实的 charging=false 样本结束（并需持续 2 分钟）。
        prune(m_wasLow);
        for (auto it = m_lastSeenAt.begin(); it != m_lastSeenAt.end();)
        {
            if (deviceIds.find(it->first) == deviceIds.end() && stale(it->first))
            {
                it = m_lastSeenAt.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    void NotificationService::Reset()
    {
        m_wasLow.clear();
        m_wasCharging.clear();
        m_lastChargingAt.clear();
        m_chargingOffSince.clear();
        m_chargedNotified.clear();
        m_lastSeenAt.clear();
        m_chargingSeeded.clear();
    }
}
