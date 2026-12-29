#pragma once

#include <cstdint>
#include <string>

namespace MyFinderBattery::Material
{
    struct Rgba
    {
        uint8_t R{ 0 };
        uint8_t G{ 0 };
        uint8_t B{ 0 };
        uint8_t A{ 255 };
    };

    // Material Design 3 的角色色（TonalSpot 方案）。浅色/深色各生成一套。
    struct Scheme
    {
        Rgba Primary;
        Rgba OnPrimary;
        Rgba PrimaryContainer;
        Rgba OnPrimaryContainer;

        Rgba Secondary;
        Rgba OnSecondary;
        Rgba SecondaryContainer;
        Rgba OnSecondaryContainer;

        Rgba Tertiary;
        Rgba OnTertiary;
        Rgba TertiaryContainer;
        Rgba OnTertiaryContainer;

        Rgba Error;
        Rgba OnError;
        Rgba ErrorContainer;
        Rgba OnErrorContainer;

        Rgba Surface;
        Rgba OnSurface;
        Rgba SurfaceVariant;
        Rgba OnSurfaceVariant;
        Rgba SurfaceDim;
        Rgba SurfaceBright;
        Rgba SurfaceContainerLowest;
        Rgba SurfaceContainerLow;
        Rgba SurfaceContainer;
        Rgba SurfaceContainerHigh;
        Rgba SurfaceContainerHighest;
        Rgba Outline;
        Rgba OutlineVariant;

        Rgba InverseSurface;
        Rgba InverseOnSurface;
        Rgba InversePrimary;
    };

    // 读取 Windows 系统强调色；失败时回退到 Material 默认紫。
    Rgba AccentSeed();

    // 由种子色生成 M3 调色板。dark=true 生成深色角色集。
    Scheme BuildScheme(Rgba seed, bool dark);

    // 只读注册表里的 AccentColorMenu（ABGR），用于轮询兜底；读不到返回默认紫。
    Rgba AccentSeedFromRegistry();

    // 把浅色和深色两套角色写进 Application.Resources 的 ThemeDictionaries，
    // 保持 XAML 里 {ThemeResource Mf...Brush} 的写法不变。
    void ApplyToResources(bool darkNow);

    // 用指定种子重算调色板（轮询到强调色变化时用，避免 UISettings 还没刷新）。
    void ApplyToResourcesWithSeed(Rgba seed, bool darkNow);

    // 供 C++ 侧直接取当前主题的配色（比走 XAML 资源查找快）。
    Scheme const& Current(bool dark);
}
