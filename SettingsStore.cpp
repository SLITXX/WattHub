#include "pch.h"
#include "SettingsStore.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <winrt/Windows.Data.Json.h>

namespace MyFinderBattery
{
    SettingsStore& SettingsStore::Instance()
    {
        static SettingsStore store;
        return store;
    }

    SettingsStore::SettingsStore()
    {
        Load();
    }

    std::wstring SettingsStore::DataDirectory()
    {
        wchar_t buffer[MAX_PATH]{};
        DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
        std::wstring base = length > 0 ? std::wstring(buffer, length) : L".";
        std::filesystem::path directory = std::filesystem::path(base) / L"Programs" / L"MyFinderBatteryWinUI";
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        return directory.wstring();
    }

    std::wstring SettingsStore::FilePath()
    {
        return (std::filesystem::path(DataDirectory()) / L"settings.json").wstring();
    }

    void SettingsStore::Load()
    {
        try
        {
            std::ifstream stream(FilePath());
            if (!stream)
            {
                return;
            }
            std::string content((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
            if (content.empty())
            {
                return;
            }
            auto json = winrt::Windows::Data::Json::JsonObject::Parse(winrt::to_hstring(content));
            m_settings.MultiTray = json.GetNamedBoolean(L"multiTray", false);
            if (json.HasKey(L"trayIconStyle"))
            {
                auto value = json.GetNamedValue(L"trayIconStyle");
                if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                {
                    m_settings.TrayIconStyle = std::wstring(value.GetString());
                }
            }
            if (json.HasKey(L"traySource"))
            {
                auto value = json.GetNamedValue(L"traySource");
                if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                {
                    m_settings.TraySource = std::wstring(value.GetString());
                }
            }
            if (json.HasKey(L"trayDeviceId"))
            {
                auto value = json.GetNamedValue(L"trayDeviceId");
                if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                {
                    m_settings.TrayDeviceId = std::wstring(value.GetString());
                }
            }
            if (json.HasKey(L"panelLayout"))
            {
                auto value = json.GetNamedValue(L"panelLayout");
                if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                {
                    m_settings.PanelLayout = std::wstring(value.GetString());
                }
            }
            if (json.HasKey(L"progressStyle"))
            {
                auto value = json.GetNamedValue(L"progressStyle");
                if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                {
                    m_settings.ProgressStyle = std::wstring(value.GetString());
                }
            }
            if (json.HasKey(L"customAccent"))
            {
                auto value = json.GetNamedValue(L"customAccent");
                if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                {
                    m_settings.CustomAccent = std::wstring(value.GetString());
                }
            }
            if (json.HasKey(L"themeMode"))
            {
                auto value = json.GetNamedValue(L"themeMode");
                if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                {
                    m_settings.ThemeMode = std::wstring(value.GetString());
                }
            }
            m_settings.NotifyLowEnabled = json.GetNamedBoolean(L"notifyLowEnabled", true);
            m_settings.NotifyThreshold = static_cast<int>(std::clamp(
                json.GetNamedNumber(L"notifyThreshold", 20), 5.0, 50.0));
            m_settings.NotifyCharging = json.GetNamedBoolean(L"notifyCharging", false);
            m_settings.NotifyCharged = json.GetNamedBoolean(L"notifyCharged", false);
            if (json.HasKey(L"deviceOrder"))
            {
                for (auto const& value : json.GetNamedArray(L"deviceOrder", nullptr))
                {
                    if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                    {
                        m_settings.DeviceOrder.push_back(std::wstring(value.GetString()));
                    }
                }
            }
            if (json.HasKey(L"trayDeviceIds"))
            {
                for (auto const& value : json.GetNamedArray(L"trayDeviceIds", nullptr))
                {
                    if (value.ValueType() == winrt::Windows::Data::Json::JsonValueType::String)
                    {
                        m_settings.TrayDeviceIds.push_back(std::wstring(value.GetString()));
                    }
                }
            }
        }
        catch (...)
        {
        }
    }

    void SettingsStore::Save() const
    {
        try
        {
            winrt::Windows::Data::Json::JsonObject json;
            json.SetNamedValue(L"multiTray", winrt::Windows::Data::Json::JsonValue::CreateBooleanValue(m_settings.MultiTray));
            winrt::Windows::Data::Json::JsonArray ids;
            for (auto const& id : m_settings.TrayDeviceIds)
            {
                ids.Append(winrt::Windows::Data::Json::JsonValue::CreateStringValue(id));
            }
            json.SetNamedValue(L"trayDeviceIds", ids);
            winrt::Windows::Data::Json::JsonArray order;
            for (auto const& id : m_settings.DeviceOrder)
            {
                order.Append(winrt::Windows::Data::Json::JsonValue::CreateStringValue(id));
            }
            json.SetNamedValue(L"deviceOrder", order);
            json.SetNamedValue(L"trayIconStyle", winrt::Windows::Data::Json::JsonValue::CreateStringValue(m_settings.TrayIconStyle));
            json.SetNamedValue(L"traySource", winrt::Windows::Data::Json::JsonValue::CreateStringValue(m_settings.TraySource));
            json.SetNamedValue(L"trayDeviceId", winrt::Windows::Data::Json::JsonValue::CreateStringValue(m_settings.TrayDeviceId));
            json.SetNamedValue(L"panelLayout", winrt::Windows::Data::Json::JsonValue::CreateStringValue(m_settings.PanelLayout));
            json.SetNamedValue(L"progressStyle", winrt::Windows::Data::Json::JsonValue::CreateStringValue(m_settings.ProgressStyle));
            json.SetNamedValue(L"customAccent", winrt::Windows::Data::Json::JsonValue::CreateStringValue(m_settings.CustomAccent));
            json.SetNamedValue(L"themeMode", winrt::Windows::Data::Json::JsonValue::CreateStringValue(m_settings.ThemeMode));
            json.SetNamedValue(L"notifyLowEnabled", winrt::Windows::Data::Json::JsonValue::CreateBooleanValue(m_settings.NotifyLowEnabled));
            json.SetNamedValue(L"notifyThreshold", winrt::Windows::Data::Json::JsonValue::CreateNumberValue(m_settings.NotifyThreshold));
            json.SetNamedValue(L"notifyCharging", winrt::Windows::Data::Json::JsonValue::CreateBooleanValue(m_settings.NotifyCharging));
            json.SetNamedValue(L"notifyCharged", winrt::Windows::Data::Json::JsonValue::CreateBooleanValue(m_settings.NotifyCharged));
            std::ofstream stream(FilePath(), std::ios::trunc);
            stream << winrt::to_string(json.Stringify());
        }
        catch (...)
        {
        }
    }

    void SettingsStore::Set(AppSettings const& settings)
    {
        // 各控件回调里经常是无条件 Set，内容没变就别写盘、别触发整条刷新链。
        if (settings.MultiTray == m_settings.MultiTray &&
            settings.TrayDeviceIds == m_settings.TrayDeviceIds &&
            settings.DeviceOrder == m_settings.DeviceOrder &&
            settings.TrayIconStyle == m_settings.TrayIconStyle &&
            settings.TraySource == m_settings.TraySource &&
            settings.TrayDeviceId == m_settings.TrayDeviceId &&
            settings.PanelLayout == m_settings.PanelLayout &&
            settings.ProgressStyle == m_settings.ProgressStyle &&
            settings.CustomAccent == m_settings.CustomAccent &&
            settings.ThemeMode == m_settings.ThemeMode &&
            settings.NotifyLowEnabled == m_settings.NotifyLowEnabled &&
            settings.NotifyThreshold == m_settings.NotifyThreshold &&
            settings.NotifyCharging == m_settings.NotifyCharging &&
            settings.NotifyCharged == m_settings.NotifyCharged)
        {
            return;
        }

        m_settings = settings;
        Save();
        if (m_onChanged)
        {
            m_onChanged();
        }
    }

    void SettingsStore::SetOnChanged(std::function<void()> handler)
    {
        m_onChanged = std::move(handler);
    }

    std::vector<Models::DeviceInfo> SettingsStore::Ordered(std::vector<Models::DeviceInfo> const& devices) const
    {
        std::vector<Models::DeviceInfo> result;
        result.reserve(devices.size());
        for (auto const& id : m_settings.DeviceOrder)
        {
            for (auto const& device : devices)
            {
                if (device.Id == id)
                {
                    bool duplicated = false;
                    for (auto const& existing : result)
                    {
                        if (existing.Id == id)
                        {
                            duplicated = true;
                            break;
                        }
                    }
                    if (!duplicated)
                    {
                        result.push_back(device);
                    }
                }
            }
        }
        for (auto const& device : devices)
        {
            bool present = false;
            for (auto const& existing : result)
            {
                if (existing.Id == device.Id)
                {
                    present = true;
                    break;
                }
            }
            if (!present)
            {
                result.push_back(device);
            }
        }
        return result;
    }

    bool SettingsStore::IsTrayDeviceEnabled(std::wstring const& deviceId) const
    {
        if (m_settings.TrayDeviceIds.empty())
        {
            return true;
        }
        for (auto const& id : m_settings.TrayDeviceIds)
        {
            if (id == deviceId)
            {
                return true;
            }
        }
        return false;
    }
}
