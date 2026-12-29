#pragma once

#include "HoverWindow.g.h"
#include "pch.h"

#include "Models.h"

#include <vector>

namespace winrt::MyFinderBattery::implementation
{
    using namespace ::MyFinderBattery;

    struct HoverWindow : HoverWindowT<HoverWindow>
    {
        HoverWindow();

        void SetDevices(std::vector<Models::DeviceInfo> const& devices);

    private:
        void Rebuild();
        std::vector<Models::DeviceInfo> m_devices;
    };
}

namespace winrt::MyFinderBattery::factory_implementation
{
    struct HoverWindow : HoverWindowT<HoverWindow, implementation::HoverWindow>
    {
    };
}

namespace MyFinderBattery
{
    void UpdateHoverWindow(std::vector<Models::DeviceInfo> const& devices);
    void ShowHoverWindow(RECT const& anchor);
    void HideHoverWindow();
}
