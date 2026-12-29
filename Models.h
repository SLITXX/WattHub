#pragma once

#include <string>
#include <vector>

namespace MyFinderBattery::Models
{
    struct DpiInfo
    {
        bool Supported{ false };
        bool CanSet{ false };
        int Current{ 0 };
        std::vector<int> Stages;
        std::wstring TargetToken;
        // 连续可写范围（例如 M650 L 的 400–4000 步进 100）；离散列表为空。
        bool HasCustom{ false };
        int CustomMin{ 0 };
        int CustomMax{ 0 };
        int CustomStep{ 0 };
    };

    struct DeviceInfo
    {
        std::wstring Id;
        std::wstring Name;
        std::wstring Kind;
        std::wstring Transport;
        std::wstring ConnectionState;
        int Percent{ -1 };
        bool Online{ false };
        bool Charging{ false };
        bool ChargingKnown{ false };
        bool Approximate{ false };
        // 本次查询是否真正从设备/系统拿到新读数；缓存值不写入历史。
        bool Fresh{ false };
        std::wstring MeasurementState;
        std::wstring SourceQuality;
        std::wstring Provider;
        DpiInfo Dpi;
    };

    struct Snapshot
    {
        std::vector<DeviceInfo> Devices;
        bool Complete{ false };
        bool Ready{ false };
        std::wstring Error;
    };
}
