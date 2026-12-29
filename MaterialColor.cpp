#include "pch.h"
#include "MaterialColor.h"

#include <winrt/Windows.UI.ViewManagement.h>

#include <algorithm>
#include <cmath>
#include <mutex>

namespace
{
    using namespace winrt;
    using namespace winrt::Microsoft::UI::Xaml;

    constexpr double kPi = 3.14159265358979323846;

    struct Lab
    {
        double L{ 0.0 };
        double a{ 0.0 };
        double b{ 0.0 };
    };

    double SrgbToLinear(double c)
    {
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    }

    double LinearToSrgb(double c)
    {
        return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
    }

    Lab RgbToLab(double r, double g, double b)
    {
        double rl = SrgbToLinear(r);
        double gl = SrgbToLinear(g);
        double bl = SrgbToLinear(b);

        double x = 0.4124564 * rl + 0.3575761 * gl + 0.1804375 * bl;
        double y = 0.2126729 * rl + 0.7151522 * gl + 0.0721750 * bl;
        double z = 0.0193339 * rl + 0.1191920 * gl + 0.9503041 * bl;

        constexpr double xn = 0.95047;
        constexpr double yn = 1.0;
        constexpr double zn = 1.08883;

        auto f = [](double t) {
            return t > 0.008856 ? std::cbrt(t) : (7.787 * t + 16.0 / 116.0);
        };

        double fx = f(x / xn);
        double fy = f(y / yn);
        double fz = f(z / zn);

        return Lab{ 116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz) };
    }

    bool LabToRgb(Lab const& lab, double& r, double& g, double& b)
    {
        double fy = (lab.L + 16.0) / 116.0;
        double fx = fy + lab.a / 500.0;
        double fz = fy - lab.b / 200.0;

        auto finv = [](double t) {
            double t3 = t * t * t;
            return t3 > 0.008856 ? t3 : (t - 16.0 / 116.0) / 7.787;
        };

        constexpr double xn = 0.95047;
        constexpr double yn = 1.0;
        constexpr double zn = 1.08883;

        double x = xn * finv(fx);
        double y = yn * finv(fy);
        double z = zn * finv(fz);

        double rl = 3.2404542 * x - 1.5371385 * y - 0.4985314 * z;
        double gl = -0.9692660 * x + 1.8760108 * y + 0.0415560 * z;
        double bl = 0.0556434 * x - 0.2040259 * y + 1.0572252 * z;

        r = LinearToSrgb(rl);
        g = LinearToSrgb(gl);
        b = LinearToSrgb(bl);

        constexpr double eps = 0.0005;
        return r >= -eps && r <= 1.0 + eps &&
            g >= -eps && g <= 1.0 + eps &&
            b >= -eps && b <= 1.0 + eps;
    }

    uint8_t ToByte(double v)
    {
        return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
    }

    // 生成某色相、某目标 chroma、给定 L*（tone）的颜色。
    // 超出 sRGB 色域时逐步降低 chroma，直到可表示。
    MyFinderBattery::Material::Rgba Tonal(double hue, double chroma, double tone)
    {
        double hueRad = hue * kPi / 180.0;
        double cosH = std::cos(hueRad);
        double sinH = std::sin(hueRad);

        for (double c = chroma; c >= 0.0; c -= 0.5)
        {
            Lab lab{ tone, c * cosH, c * sinH };
            double r = 0.0;
            double g = 0.0;
            double b = 0.0;
            if (LabToRgb(lab, r, g, b))
            {
                return MyFinderBattery::Material::Rgba{ ToByte(r), ToByte(g), ToByte(b), 255 };
            }
        }

        uint8_t gray = ToByte(tone / 100.0);
        return MyFinderBattery::Material::Rgba{ gray, gray, gray, 255 };
    }

    struct Entry
    {
        wchar_t const* Key;
        MyFinderBattery::Material::Rgba Value;
    };

    std::mutex g_mutex;
    MyFinderBattery::Material::Scheme g_light{};
    MyFinderBattery::Material::Scheme g_dark{};
    MyFinderBattery::Material::Rgba g_seed{ 103, 80, 164, 255 };
    bool g_ready{ false };
}

namespace MyFinderBattery::Material
{
    Rgba AccentSeed()
    {
        try
        {
            winrt::Windows::UI::ViewManagement::UISettings settings;
            auto color = settings.GetColorValue(winrt::Windows::UI::ViewManagement::UIColorType::Accent);
            Rgba seed{ color.R, color.G, color.B, 255 };

            // 纯黑/纯白说明系统强调色不可用，换注册表回退。
            if (!((seed.R < 8 && seed.G < 8 && seed.B < 8) ||
                  (seed.R > 247 && seed.G > 247 && seed.B > 247)))
            {
                return seed;
            }
        }
        catch (...)
        {
        }

        // UISettings 在未打包桌面进程里偶尔不可用，读注册表里的强调色（ABGR）。
        return AccentSeedFromRegistry();
    }

    Rgba AccentSeedFromRegistry()
    {
        DWORD value = 0;
        DWORD size = sizeof(value);
        if (RegGetValueW(HKEY_CURRENT_USER,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                L"AccentColorMenu", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS)
        {
            Rgba seed{
                static_cast<uint8_t>(value & 0xFF),
                static_cast<uint8_t>((value >> 8) & 0xFF),
                static_cast<uint8_t>((value >> 16) & 0xFF),
                255 };
            if (!(seed.R < 8 && seed.G < 8 && seed.B < 8))
            {
                return seed;
            }
        }
        return Rgba{ 103, 80, 164, 255 };
    }

    Scheme BuildScheme(Rgba seed, bool dark)
    {
        Lab seedLab = RgbToLab(seed.R / 255.0, seed.G / 255.0, seed.B / 255.0);
        double chroma = std::sqrt(seedLab.a * seedLab.a + seedLab.b * seedLab.b);
        double hue = std::atan2(seedLab.b, seedLab.a) * 180.0 / kPi;
        if (!std::isfinite(hue) || chroma < 10.0)
        {
            // 灰阶壁纸/强调色无法提供有意义色相，用 Material 默认紫。
            hue = 264.0;
        }

        constexpr double cP = 36.0;
        constexpr double cS = 16.0;
        constexpr double cT = 24.0;
        constexpr double cN = 6.0;
        constexpr double cNV = 8.0;
        constexpr double cE = 72.0;

        const double pHue = hue;
        const double sHue = hue;
        const double tHue = hue + 60.0;
        const double eHue = 25.0;

        auto P = [&](double tone) { return Tonal(pHue, cP, tone); };
        auto S = [&](double tone) { return Tonal(sHue, cS, tone); };
        auto T = [&](double tone) { return Tonal(tHue, cT, tone); };
        auto N = [&](double tone) { return Tonal(hue, cN, tone); };
        auto NV = [&](double tone) { return Tonal(hue, cNV, tone); };
        auto E = [&](double tone) { return Tonal(eHue, cE, tone); };

        Scheme s{};
        if (dark)
        {
            s.Primary = P(80);              s.OnPrimary = P(20);
            s.PrimaryContainer = P(30);     s.OnPrimaryContainer = P(90);
            s.Secondary = S(80);            s.OnSecondary = S(20);
            s.SecondaryContainer = S(30);   s.OnSecondaryContainer = S(90);
            s.Tertiary = T(80);             s.OnTertiary = T(20);
            s.TertiaryContainer = T(30);    s.OnTertiaryContainer = T(90);
            s.Error = E(80);                s.OnError = E(20);
            s.ErrorContainer = E(30);       s.OnErrorContainer = E(90);
            s.Surface = N(6);               s.OnSurface = N(90);
            s.SurfaceVariant = NV(30);      s.OnSurfaceVariant = NV(80);
            s.SurfaceDim = N(6);            s.SurfaceBright = N(24);
            s.SurfaceContainerLowest = N(4);
            s.SurfaceContainerLow = N(10);
            s.SurfaceContainer = N(12);
            s.SurfaceContainerHigh = N(17);
            s.SurfaceContainerHighest = N(22);
            s.Outline = NV(60);             s.OutlineVariant = NV(30);
            s.InverseSurface = N(90);       s.InverseOnSurface = N(20);
            s.InversePrimary = P(40);
        }
        else
        {
            s.Primary = P(40);              s.OnPrimary = P(100);
            s.PrimaryContainer = P(90);     s.OnPrimaryContainer = P(10);
            s.Secondary = S(40);            s.OnSecondary = S(100);
            s.SecondaryContainer = S(90);   s.OnSecondaryContainer = S(10);
            s.Tertiary = T(40);             s.OnTertiary = T(100);
            s.TertiaryContainer = T(90);    s.OnTertiaryContainer = T(10);
            s.Error = E(40);                s.OnError = E(100);
            s.ErrorContainer = E(90);       s.OnErrorContainer = E(10);
            s.Surface = N(98);              s.OnSurface = N(10);
            s.SurfaceVariant = NV(90);      s.OnSurfaceVariant = NV(30);
            s.SurfaceDim = N(87);           s.SurfaceBright = N(98);
            s.SurfaceContainerLowest = N(100);
            s.SurfaceContainerLow = N(96);
            s.SurfaceContainer = N(94);
            s.SurfaceContainerHigh = N(92);
            s.SurfaceContainerHighest = N(90);
            s.Outline = NV(50);             s.OutlineVariant = NV(80);
            s.InverseSurface = N(20);       s.InverseOnSurface = N(95);
            s.InversePrimary = P(80);
        }
        return s;
    }

    void ApplyToResources(bool darkNow)
    {
        ApplyToResourcesWithSeed(AccentSeed(), darkNow);
    }

    void ApplyToResourcesWithSeed(Rgba seed, bool /*darkNow*/)
    {
        Scheme light = BuildScheme(seed, false);
        Scheme dark = BuildScheme(seed, true);

        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_seed = seed;
            g_light = light;
            g_dark = dark;
            g_ready = true;
        }

        auto resources = Application::Current().Resources();
        auto themeDictionaries = resources.ThemeDictionaries();

        std::vector<Entry> lightEntries{
            { L"MfPrimaryBrush", light.Primary },
            { L"MfOnPrimaryBrush", light.OnPrimary },
            { L"MfPrimaryContainerBrush", light.PrimaryContainer },
            { L"MfOnPrimaryContainerBrush", light.OnPrimaryContainer },
            { L"MfSecondaryBrush", light.Secondary },
            { L"MfOnSecondaryBrush", light.OnSecondary },
            { L"MfSecondaryContainerBrush", light.SecondaryContainer },
            { L"MfOnSecondaryContainerBrush", light.OnSecondaryContainer },
            { L"MfTertiaryBrush", light.Tertiary },
            { L"MfOnTertiaryBrush", light.OnTertiary },
            { L"MfTertiaryContainerBrush", light.TertiaryContainer },
            { L"MfOnTertiaryContainerBrush", light.OnTertiaryContainer },
            { L"MfErrorBrush", light.Error },
            { L"MfOnErrorBrush", light.OnError },
            { L"MfErrorContainerBrush", light.ErrorContainer },
            { L"MfOnErrorContainerBrush", light.OnErrorContainer },
            { L"MfSurfaceBrush", light.Surface },
            { L"MfOnSurfaceBrush", light.OnSurface },
            { L"MfSurfaceVariantBrush", light.SurfaceVariant },
            { L"MfOnSurfaceVariantBrush", light.OnSurfaceVariant },
            { L"MfSurfaceDimBrush", light.SurfaceDim },
            { L"MfSurfaceBrightBrush", light.SurfaceBright },
            { L"MfSurfaceContainerLowestBrush", light.SurfaceContainerLowest },
            { L"MfSurfaceContainerLowBrush", light.SurfaceContainerLow },
            { L"MfSurfaceContainerBrush", light.SurfaceContainer },
            { L"MfSurfaceContainerHighBrush", light.SurfaceContainerHigh },
            { L"MfSurfaceContainerHighestBrush", light.SurfaceContainerHighest },
            { L"MfOutlineBrush", light.Outline },
            { L"MfOutlineVariantBrush", light.OutlineVariant },
        };

        std::vector<Entry> darkEntries{
            { L"MfPrimaryBrush", dark.Primary },
            { L"MfOnPrimaryBrush", dark.OnPrimary },
            { L"MfPrimaryContainerBrush", dark.PrimaryContainer },
            { L"MfOnPrimaryContainerBrush", dark.OnPrimaryContainer },
            { L"MfSecondaryBrush", dark.Secondary },
            { L"MfOnSecondaryBrush", dark.OnSecondary },
            { L"MfSecondaryContainerBrush", dark.SecondaryContainer },
            { L"MfOnSecondaryContainerBrush", dark.OnSecondaryContainer },
            { L"MfTertiaryBrush", dark.Tertiary },
            { L"MfOnTertiaryBrush", dark.OnTertiary },
            { L"MfTertiaryContainerBrush", dark.TertiaryContainer },
            { L"MfOnTertiaryContainerBrush", dark.OnTertiaryContainer },
            { L"MfErrorBrush", dark.Error },
            { L"MfOnErrorBrush", dark.OnError },
            { L"MfErrorContainerBrush", dark.ErrorContainer },
            { L"MfOnErrorContainerBrush", dark.OnErrorContainer },
            { L"MfSurfaceBrush", dark.Surface },
            { L"MfOnSurfaceBrush", dark.OnSurface },
            { L"MfSurfaceVariantBrush", dark.SurfaceVariant },
            { L"MfOnSurfaceVariantBrush", dark.OnSurfaceVariant },
            { L"MfSurfaceDimBrush", dark.SurfaceDim },
            { L"MfSurfaceBrightBrush", dark.SurfaceBright },
            { L"MfSurfaceContainerLowestBrush", dark.SurfaceContainerLowest },
            { L"MfSurfaceContainerLowBrush", dark.SurfaceContainerLow },
            { L"MfSurfaceContainerBrush", dark.SurfaceContainer },
            { L"MfSurfaceContainerHighBrush", dark.SurfaceContainerHigh },
            { L"MfSurfaceContainerHighestBrush", dark.SurfaceContainerHighest },
            { L"MfOutlineBrush", dark.Outline },
            { L"MfOutlineVariantBrush", dark.OutlineVariant },
        };

        auto write = [](ResourceDictionary const& target, std::vector<Entry> const& entries) {
            for (auto const& entry : entries)
            {
                winrt::Windows::UI::Color color{};
                color.A = entry.Value.A;
                color.R = entry.Value.R;
                color.G = entry.Value.G;
                color.B = entry.Value.B;
                target.Insert(
                    winrt::box_value(winrt::hstring(entry.Key)),
                    Media::SolidColorBrush(color));
            }
        };

        try
        {
            auto lightDictionary = themeDictionaries.Lookup(
                winrt::box_value(winrt::hstring(L"Light"))).as<ResourceDictionary>();
            write(lightDictionary, lightEntries);
        }
        catch (...)
        {
        }

        try
        {
            auto darkDictionary = themeDictionaries.Lookup(
                winrt::box_value(winrt::hstring(L"Default"))).as<ResourceDictionary>();
            write(darkDictionary, darkEntries);
        }
        catch (...)
        {
        }
    }

    Scheme const& Current(bool dark)
    {
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (!g_ready)
            {
                g_dark = BuildScheme(g_seed, true);
                g_light = BuildScheme(g_seed, false);
                g_ready = true;
            }
        }
        return dark ? g_dark : g_light;
    }
}
