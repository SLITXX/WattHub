#pragma once

#include "Models.h"

#include <functional>
#include <string>
#include <vector>

namespace MyFinderBattery
{
    struct AppSettings
    {
        bool MultiTray{ false };
        std::vector<std::wstring> TrayDeviceIds;
        std::vector<std::wstring> DeviceOrder;
        std::wstring TrayIconStyle{ L"number" };
        std::wstring TraySource{ L"mouse" };
        std::wstring TrayDeviceId;
        // default = 全宽胶囊；compact = 两列短胶囊
        std::wstring PanelLayout{ L"compact" };
        // wavy = 波浪电量环（M3E CircularWavyProgressIndicator）；
        // circle = 圆形电量条（普通圆形进度）
        std::wstring ProgressStyle{ L"wavy" };
        // 空 = 跟随系统强调色；#RRGGBB = 自定义主题色种子。
        std::wstring CustomAccent;
        // 空 = 跟随系统深浅色；dark / light = 手动固定。
        std::wstring ThemeMode;
        // 低电量 Windows 通知；阈值 5–50，默认 20。
        bool NotifyLowEnabled{ true };
        int NotifyThreshold{ 20 };
        // 可选充电状态通知，默认关闭。
        bool NotifyCharging{ false };
        bool NotifyCharged{ false };
    };

    class SettingsStore
    {
    public:
        static SettingsStore& Instance();

        AppSettings const& Get() const { return m_settings; }
        void Set(AppSettings const& settings);
        void SetOnChanged(std::function<void()> handler);
        bool IsTrayDeviceEnabled(std::wstring const& deviceId) const;
        std::vector<Models::DeviceInfo> Ordered(std::vector<Models::DeviceInfo> const& devices) const;
        static std::wstring DataDirectory();

    private:
        SettingsStore();
        void Load();
        void Save() const;
        static std::wstring FilePath();

        AppSettings m_settings;
        std::function<void()> m_onChanged;
    };
}
