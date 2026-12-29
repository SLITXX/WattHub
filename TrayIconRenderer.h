#pragma once

#include <string>
#include <windows.h>

namespace MyFinderBattery
{
    HICON RenderTrayDeviceIcon(std::wstring const& kind, int percent, bool charging);
    HICON RenderTrayDeviceIconSized(std::wstring const& kind, int percent, bool charging, int size);
    // wavy = true：波浪边实心饼；false：普通圆形电量条。
    HICON RenderTrayNumberIcon(int percent, bool approximate, bool charging, bool wavy = true);
    bool SystemUsesLightThemeCached();
    // -1 = 跟随系统，0 = 强制浅色，1 = 强制深色（应用内 ThemeMode）。
    void SetTrayDarkMode(int mode);
}
