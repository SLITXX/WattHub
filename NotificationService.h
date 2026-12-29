#pragma once

#include "Models.h"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_set>

#include <winrt/Microsoft.Windows.AppNotifications.h>

namespace MyFinderBattery
{
    class TrayIcon;

    class NotificationService
    {
    public:
        static NotificationService& Instance();

        bool Initialize(std::function<void(std::wstring)> onActivated);
        void Shutdown();
        void SetTray(TrayIcon* tray);
        // 只对本次真实测量做边沿判断；缓存快照不触发，也不会改变状态。
        void Evaluate(Models::DeviceInfo const& device, int threshold, bool lowEnabled,
            bool chargingNotify, bool chargedNotify, std::wstring const& estimateText);
        // 完整快照里已经消失的设备：清掉边沿状态，下次重新出现时还能再提醒。
        void RetainDevices(std::unordered_set<std::wstring> const& deviceIds);
        void Reset();

    private:
        void Post(std::wstring const& title, std::wstring const& body,
            std::wstring const& tag, std::wstring const& deviceId);

        TrayIcon* m_tray{ nullptr };
        bool m_toastReady{ false };
        winrt::event_token m_toastToken{};
        std::function<void(std::wstring)> m_onActivated;
        std::map<std::wstring, bool> m_wasLow;
        std::map<std::wstring, bool> m_wasCharging;
        std::map<std::wstring, uint64_t> m_lastChargingAt;
        std::map<std::wstring, uint64_t> m_chargingOffSince;
        std::map<std::wstring, bool> m_chargedNotified;
        std::map<std::wstring, uint64_t> m_lastSeenAt;
        std::set<std::wstring> m_chargingSeeded;
    };
}
