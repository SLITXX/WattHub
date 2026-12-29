#include "pch.h"
#include "BatteryHistory.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

using namespace winrt::Windows::Data::Json;

namespace MyFinderBattery
{
    namespace
    {
        constexpr int64_t kDayMs = 24 * 60 * 60 * 1000;
        constexpr int64_t kHistoryAgeMs = 7 * kDayMs;
        constexpr int64_t kHeartbeatMs = 20 * 60 * 1000;
        constexpr int64_t kMaxGapMs = 72 * 60 * 60 * 1000;
        // 20 分钟心跳约 72 点/天；640 点足够铺满 7 天，旧值 300 只够约 4 天。
        constexpr size_t kMaxPoints = 640;
        constexpr uint64_t kSaveDebounceTick = 30 * 1000;
        constexpr int kWobble = 15;

        std::wstring DataDirectory()
        {
            wchar_t buffer[MAX_PATH]{};
            DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
            std::filesystem::path base = length > 0
                ? std::filesystem::path(std::wstring(buffer, length))
                : std::filesystem::path(L".");
            return (base / L"Programs" / L"MyFinderBatteryWinUI").wstring();
        }

        int JsonInt(JsonArray const& array, uint32_t index, int fallback)
        {
            if (index >= array.Size())
            {
                return fallback;
            }
            auto value = array.GetAt(index);
            return value.ValueType() == JsonValueType::Number
                ? static_cast<int>(value.GetNumber())
                : fallback;
        }

        int64_t JsonInt64(JsonArray const& array, uint32_t index, int64_t fallback)
        {
            if (index >= array.Size())
            {
                return fallback;
            }
            auto value = array.GetAt(index);
            return value.ValueType() == JsonValueType::Number
                ? static_cast<int64_t>(value.GetNumber())
                : fallback;
        }

        bool JsonBool(JsonArray const& array, uint32_t index, bool fallback)
        {
            if (index >= array.Size())
            {
                return fallback;
            }
            auto value = array.GetAt(index);
            return value.ValueType() == JsonValueType::Boolean
                ? value.GetBoolean()
                : fallback;
        }

        // 历史文件只在后台线程落盘：步进器/阈值每次点击都同步写 7 天数据会
        // 卡住 UI；这里用“最新内容覆盖 + 代际防旧写”保证最终写入最新快照。
        std::mutex g_historyQueueMutex;
        std::mutex g_historyFileMutex;
        std::string g_historyPendingContent;
        std::wstring g_historyPendingPath;
        bool g_historyWriterRunning{ false };
        std::atomic<uint64_t> g_historyGeneration{ 0 };
        uint64_t g_historyWrittenGeneration{ 0 };

        void WriteHistoryAtomically(std::wstring const& path, std::string const& content,
            uint64_t generation)
        {
            std::lock_guard<std::mutex> fileLock(g_historyFileMutex);
            if (generation < g_historyWrittenGeneration)
            {
                // 旧代际的后台写不能覆盖刚写入的新内容。
                return;
            }
            try
            {
                auto temp = path + L".tmp" + std::to_wstring(generation);
                {
                    std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
                    if (!stream)
                    {
                        return;
                    }
                    stream.write(content.data(), static_cast<std::streamsize>(content.size()));
                    stream.flush();
                }
                if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
                {
                    std::error_code error;
                    std::filesystem::copy_file(temp, path,
                        std::filesystem::copy_options::overwrite_existing, error);
                    std::filesystem::remove(temp, error);
                }
                g_historyWrittenGeneration = generation;
            }
            catch (...)
            {
            }
        }

        void QueueHistoryWrite(std::wstring path, std::string content, uint64_t generation)
        {
            {
                std::lock_guard<std::mutex> queueLock(g_historyQueueMutex);
                g_historyPendingPath = std::move(path);
                g_historyPendingContent = std::move(content);
                if (g_historyWriterRunning)
                {
                    return;
                }
                g_historyWriterRunning = true;
            }
            std::thread([]
            {
                for (;;)
                {
                    std::string content;
                    std::wstring path;
                    uint64_t generation = 0;
                    {
                        std::lock_guard<std::mutex> queueLock(g_historyQueueMutex);
                        if (g_historyPendingContent.empty())
                        {
                            g_historyWriterRunning = false;
                            return;
                        }
                        content = std::move(g_historyPendingContent);
                        g_historyPendingContent.clear();
                        path = g_historyPendingPath;
                        generation = g_historyGeneration.load();
                    }
                    WriteHistoryAtomically(path, content, generation);
                }
            }).detach();
        }
    }

    BatteryHistory& BatteryHistory::Instance()
    {
        static BatteryHistory history;
        return history;
    }

    BatteryHistory::BatteryHistory()
    {
        Load();
    }

    std::wstring BatteryHistory::FilePath()
    {
        std::error_code error;
        auto directory = DataDirectory();
        std::filesystem::create_directories(directory, error);
        return (std::filesystem::path(directory) / L"battery-history.json").wstring();
    }

    void BatteryHistory::Load()
    {
        try
        {
            std::ifstream stream(FilePath(), std::ios::binary);
            if (!stream)
            {
                return;
            }
            std::string content((std::istreambuf_iterator<char>(stream)),
                std::istreambuf_iterator<char>());
            if (content.empty())
            {
                return;
            }
            auto root = JsonObject::Parse(winrt::to_hstring(content));
            int64_t now = static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());

            if (root.HasKey(L"devices"))
            {
                auto devices = root.GetNamedObject(L"devices");
                for (auto const& entry : devices)
                {
                    DeviceHistory history{};
                    auto object = entry.Value().GetObjectW();
                    if (object.HasKey(L"name"))
                    {
                        auto name = object.GetNamedValue(L"name");
                        if (name.ValueType() == JsonValueType::String)
                        {
                            history.Name = std::wstring(name.GetString());
                        }
                    }
                    if (object.HasKey(L"points"))
                    {
                        for (auto const& pointValue : object.GetNamedArray(L"points"))
                        {
                            if (pointValue.ValueType() != JsonValueType::Array)
                            {
                                continue;
                            }
                            auto point = pointValue.GetArray();
                            if (point.Size() < 2)
                            {
                                continue;
                            }
                            BatteryPoint item{};
                            item.TimeMs = JsonInt64(point, 0, 0);
                            item.Percent = JsonInt(point, 1, -1);
                            item.Charging = JsonBool(point, 2, false);
                            if (item.Percent >= 0 && item.Percent <= 100 && item.TimeMs > 0)
                            {
                                history.Points.push_back(item);
                            }
                        }
                    }
                    if (!history.Points.empty())
                    {
                        Prune(history, now);
                        m_devices[std::wstring(entry.Key())] = std::move(history);
                    }
                }
            }

            if (root.HasKey(L"thresholds"))
            {
                auto thresholds = root.GetNamedObject(L"thresholds");
                for (auto const& entry : thresholds)
                {
                    auto object = entry.Value();
                    if (object.ValueType() != JsonValueType::Number)
                    {
                        continue;
                    }
                    int value = static_cast<int>(object.GetNumber());
                    m_thresholds[std::wstring(entry.Key())] = value == 0 ? 0 : std::clamp(value, 5, 50);
                }
            }
        }
        catch (...)
        {
        }
        m_lastSaveTick = GetTickCount64();
    }

    std::string BatteryHistory::Serialize() const
    {
        try
        {
            JsonObject root;
            root.SetNamedValue(L"schema", JsonValue::CreateNumberValue(1));
            JsonObject devices;
            for (auto const& [id, history] : m_devices)
            {
                JsonObject device;
                device.SetNamedValue(L"name", JsonValue::CreateStringValue(history.Name));
                JsonArray points;
                for (auto const& point : history.Points)
                {
                    JsonArray item;
                    item.Append(JsonValue::CreateNumberValue(static_cast<double>(point.TimeMs)));
                    item.Append(JsonValue::CreateNumberValue(point.Percent));
                    item.Append(JsonValue::CreateBooleanValue(point.Charging));
                    points.Append(item);
                }
                device.SetNamedValue(L"points", points);
                devices.SetNamedValue(winrt::hstring(id), device);
            }
            root.SetNamedValue(L"devices", devices);

            JsonObject thresholds;
            for (auto const& [id, value] : m_thresholds)
            {
                thresholds.SetNamedValue(id, JsonValue::CreateNumberValue(value));
            }
            root.SetNamedValue(L"thresholds", thresholds);
            return winrt::to_string(root.Stringify());
        }
        catch (...)
        {
            return {};
        }
    }

    void BatteryHistory::Save()
    {
        if (!m_dirty)
        {
            return;
        }
        auto content = Serialize();
        if (content.empty())
        {
            return;
        }
        m_dirty = false;
        m_lastSaveTick = GetTickCount64();
        uint64_t generation = ++g_historyGeneration;
        QueueHistoryWrite(FilePath(), std::move(content), generation);
    }

    void BatteryHistory::Prune(DeviceHistory& history, int64_t nowMs) const
    {
        int64_t cutoff = nowMs - kHistoryAgeMs;
        history.Points.erase(std::remove_if(history.Points.begin(), history.Points.end(),
            [cutoff](BatteryPoint const& point) { return point.TimeMs < cutoff; }),
            history.Points.end());
        if (history.Points.size() > kMaxPoints)
        {
            history.Points.erase(history.Points.begin(),
                history.Points.end() - static_cast<std::ptrdiff_t>(kMaxPoints));
        }
    }

    void BatteryHistory::Observe(Models::DeviceInfo const& device, int64_t nowMs)
    {
        if (device.Id.empty() || !device.Online || device.Percent < 0 || device.Percent > 100)
        {
            return;
        }
        // 只要设备在线就允许写心跳点，哪怕快照是缓存的：引擎每秒回一次缓存，
        // 若坚持等 Fresh，空闲时段会整段没有历史，曲线只剩掉电时的孤立点。
        // 离线设备已在入口被挡掉，不会在设备休眠后继续补假直线。
        auto& history = m_devices[device.Id];
        if (!device.Name.empty() && history.Name != device.Name)
        {
            history.Name = device.Name;
            m_dirty = true;
        }

        bool charging = device.ChargingKnown && device.Charging;
        BatteryPoint point{ nowMs, device.Percent, charging };
        if (!history.Points.empty())
        {
            auto const& last = history.Points.back();
            bool changed = last.Percent != point.Percent || last.Charging != point.Charging;
            if (!changed && point.TimeMs - last.TimeMs < kHeartbeatMs)
            {
                return;
            }
        }
        if (!history.Points.empty() && point.TimeMs <= history.Points.back().TimeMs)
        {
            point.TimeMs = history.Points.back().TimeMs + 1;
        }
        history.Points.push_back(point);
        Prune(history, nowMs);
        m_dirty = true;

        if (GetTickCount64() - m_lastSaveTick >= kSaveDebounceTick)
        {
            Save();
        }
    }

    std::vector<BatteryPoint> BatteryHistory::Points(std::wstring const& deviceId, int64_t nowMs,
        int64_t windowMs) const
    {
        std::vector<BatteryPoint> result;
        auto found = m_devices.find(deviceId);
        if (found == m_devices.end())
        {
            return result;
        }
        int64_t from = nowMs - windowMs;
        auto const& points = found->second.Points;
        size_t begin = points.size();
        for (size_t index = 0; index < points.size(); ++index)
        {
            if (points[index].TimeMs >= from)
            {
                begin = index > 0 ? index - 1 : index;
                break;
            }
        }
        if (begin >= points.size())
        {
            return result;
        }
        result.assign(points.begin() + static_cast<std::ptrdiff_t>(begin), points.end());
        return result;
    }

    BatteryStats BatteryHistory::Stats(std::wstring const& deviceId, int currentPercent,
        int64_t nowMs) const
    {
        BatteryStats stats{};
        auto found = m_devices.find(deviceId);
        if (found == m_devices.end())
        {
            return stats;
        }
        int64_t cutoff = nowMs - kHistoryAgeMs;
        auto const& points = found->second.Points;
        stats.SampleCount = static_cast<int>(std::count_if(points.begin(), points.end(),
            [cutoff](BatteryPoint const& point) { return point.TimeMs >= cutoff; }));

        double totalDrop = 0.0;
        double totalHours = 0.0;
        for (size_t index = 1; index < points.size(); ++index)
        {
            auto const& a = points[index - 1];
            auto const& b = points[index];
            if (a.TimeMs < cutoff || b.TimeMs <= a.TimeMs)
            {
                continue;
            }
            // 充电区间不能参与耗电速度；未标记充电但明显上升的，按充电处理。
            if (a.Charging || b.Charging)
            {
                continue;
            }
            double hours = static_cast<double>(b.TimeMs - a.TimeMs) / 3600000.0;
            if (hours <= 0.0 || hours > 72.0)
            {
                continue;
            }
            int drop = a.Percent - b.Percent;
            if (drop < -kWobble)
            {
                continue;
            }
            totalDrop += drop;
            totalHours += hours;
        }
        if (totalDrop >= 2.0 && totalHours >= 0.25)
        {
            double rate = totalDrop / totalHours;
            if (rate > 0.0)
            {
                stats.HasRate = true;
                stats.RatePerHour = rate;
                if (currentPercent >= 0)
                {
                    stats.HasEstimate = true;
                    stats.HoursLeft = currentPercent / rate;
                }
            }
        }

        for (size_t index = points.size(); index-- > 0;)
        {
            auto const& point = points[index];
            bool charged = point.Charging;
            if (!charged && index > 0 && point.Percent - points[index - 1].Percent > kWobble)
            {
                charged = true;
            }
            if (charged)
            {
                stats.HasLastCharged = true;
                stats.LastChargedMs = point.TimeMs;
                break;
            }
        }
        return stats;
    }

    int BatteryHistory::DeviceThreshold(std::wstring const& deviceId) const
    {
        auto found = m_thresholds.find(deviceId);
        return found == m_thresholds.end() ? 0 : found->second;
    }

    void BatteryHistory::SetDeviceThreshold(std::wstring const& deviceId, int threshold)
    {
        int value = threshold == 0 ? 0 : std::clamp(threshold, 5, 50);
        auto found = m_thresholds.find(deviceId);
        if (found != m_thresholds.end() && found->second == value)
        {
            return;
        }
        m_thresholds[deviceId] = value;
        m_dirty = true;
        Save();
    }

    void BatteryHistory::Flush()
    {
        // 退出前同步落盘一次；后台线程此时可能还在写，代际检查保证不会用旧内容
        // 覆盖刚写下的最新快照。
        auto content = Serialize();
        if (content.empty())
        {
            return;
        }
        m_dirty = false;
        uint64_t generation = ++g_historyGeneration;
        WriteHistoryAtomically(FilePath(), content, generation);
    }
}
