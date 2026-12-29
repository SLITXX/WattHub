#pragma once

#include "Models.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace MyFinderBattery
{
    struct BatteryPoint
    {
        int64_t TimeMs{ 0 };
        int Percent{ 0 };
        bool Charging{ false };
    };

    struct BatteryStats
    {
        bool HasRate{ false };
        double RatePerHour{ 0.0 };
        bool HasEstimate{ false };
        double HoursLeft{ 0.0 };
        bool HasLastCharged{ false };
        int64_t LastChargedMs{ 0 };
        int SampleCount{ 0 };
    };

    // 每设备的滚动电量历史。设备在线即记录，电量不变时每 20 分钟留一个心跳点，
    // 离线期间不写；保留 7 天、最多 640 点。
    class BatteryHistory
    {
    private:
        struct DeviceHistory
        {
            std::wstring Name;
            std::vector<BatteryPoint> Points;
        };

    public:
        static BatteryHistory& Instance();

        void Observe(Models::DeviceInfo const& device, int64_t nowMs);
        std::vector<BatteryPoint> Points(std::wstring const& deviceId, int64_t nowMs,
            int64_t windowMs) const;
        BatteryStats Stats(std::wstring const& deviceId, int currentPercent,
            int64_t nowMs) const;

        // 0 = 跟随全局阈值，5..50 = 设备自定义。
        int DeviceThreshold(std::wstring const& deviceId) const;
        void SetDeviceThreshold(std::wstring const& deviceId, int threshold);
        void Flush();

    private:
        BatteryHistory();
        void Load();
        void Save();
        std::string Serialize() const;
        void Prune(DeviceHistory& history, int64_t nowMs) const;
        static std::wstring FilePath();

        std::map<std::wstring, DeviceHistory> m_devices;
        std::map<std::wstring, int> m_thresholds;
        bool m_dirty{ false };
        uint64_t m_lastSaveTick{ 0 };
    };
}
