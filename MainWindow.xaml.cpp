#include "pch.h"
#include "MainWindow.xaml.h"

#include "BatteryHistory.h"
#include "NotificationService.h"
#include "TrayIconRenderer.h"
#include "SettingsStore.h"
#include "HoverWindow.xaml.h"
#include "M3eLoadingShapes.h"

#include <winrt/Microsoft.UI.Xaml.Automation.h>

#include <objbase.h>
#include <shlobj.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propsys.h>
#include <propvarutil.h>

#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <cwctype>
#include <limits>
#include <fstream>
#include <mutex>
#include <utility>
#include <timeapi.h>

namespace Mux = winrt::Microsoft::UI::Xaml;
namespace Controls = winrt::Microsoft::UI::Xaml::Controls;
namespace Shapes = winrt::Microsoft::UI::Xaml::Shapes;
namespace Dispatching = winrt::Microsoft::UI::Dispatching;

namespace winrt
{
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;
    using namespace Microsoft::UI::Xaml::Media;
    using namespace Microsoft::UI::Xaml::Shapes;
    using namespace Microsoft::UI::Windowing;
    using namespace Microsoft::UI::Dispatching;
    using namespace Windows::Foundation;
    using namespace Windows::Graphics;
}

namespace MyFinderBattery
{
    namespace
    {
        // PKEY_AudioEndpoint_FormFactor 在部分构建里只有声明，直接给出同值 GUID。
        const PROPERTYKEY kAudioEndpointFormFactorKey = {
            { 0x1da5d803, 0xd492, 0x4edd, { 0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e } },
            0
        };

        bool ContainsIgnoreCase(std::wstring const& text, std::wstring const& token)
        {
            if (text.empty() || token.empty())
            {
                return false;
            }
            auto it = std::search(text.begin(), text.end(), token.begin(), token.end(),
                [](wchar_t a, wchar_t b)
                {
                    return std::towlower(a) == std::towlower(b);
                });
            return it != text.end();
        }

        bool HasCommandLineArgument(wchar_t const* argument)
        {
            int count = 0;
            auto arguments = CommandLineToArgvW(GetCommandLineW(), &count);
            if (arguments == nullptr)
            {
                return false;
            }
            bool found = false;
            for (int index = 1; index < count; ++index)
            {
                if (_wcsicmp(arguments[index], argument) == 0)
                {
                    found = true;
                    break;
                }
            }
            LocalFree(arguments);
            return found;
        }
    }
}

namespace winrt::MyFinderBattery::implementation
{
    using namespace ::MyFinderBattery;


    namespace
    {
        using Mux::Application;
        using Mux::Style;
        using Mux::Media::Brush;
        using Mux::Media::PenLineCap;
        using Mux::Media::SolidColorBrush;
        using Mux::Media::SweepDirection;
        using Mux::Shapes::Path;

        void DebugLog(wchar_t const* format, ...);

        // 设备卡片名称下方的线性波浪进度：和右侧电量外框同一套观感。
        // 已充段与未充段之间留一小段空白，未充段从空白之后重新起笔。
        constexpr double kLinearWaveHeight = 6.0;
        constexpr double kLinearWaveAmplitude = 1.3;
        constexpr double kLinearWaveGap = 4.0;
        constexpr double kLinearWaveTrackThickness = 2.0;
        constexpr double kLinearWaveActiveThickness = 2.2;

        double LinearWaveTrackStart(double fraction, double width, double gap = kLinearWaveGap)
        {
            if (width <= 1.0)
            {
                return 0.0;
            }
            double activeEnd = width * std::clamp(fraction, 0.0, 1.0);
            if (activeEnd <= 1.0)
            {
                return 0.0;
            }
            return std::min(1.0, (activeEnd + gap) / width);
        }

        double StopTrackThickness(double height);

        // M3 stop indicator：接近满值但没满时，剩余轨道太短看不清，
        // 在整条轨道右端补一个小圆点标示满格终点。
        bool ShouldShowStopDot(double fraction, double width, double height, double gap)
        {
            if (!(width > 1.0) || fraction <= 0.0 || fraction >= 0.995)
            {
                return false;
            }
            double thickness = StopTrackThickness(height);
            double activeEnd = width * std::clamp(fraction, 0.0, 1.0);
            double trackEnd = width - thickness / 2.0;
            double trackStart = activeEnd > 0.5 ? activeEnd + gap : thickness / 2.0;
            double remaining = trackEnd - trackStart;
            return fraction > 0.9 || remaining < std::max(16.0, thickness * 3.0);
        }

        // 当前波浪条的轨道粗细：通用 6 高→2，设备卡 10 高→4，焦点条 14 高→6。
        double StopTrackThickness(double height)
        {
            if (height <= 7.0) return 2.0;
            if (height <= 11.0) return 4.0;
            return 6.0;
        }

        // M3 StopSize 上限 4dp；厚轨道按 0.6×粗细缩小，保证四周留出等量内边距。
        double StopDotSize(double height)
        {
            double thickness = StopTrackThickness(height);
            return std::max(1.5, std::min(4.0, thickness * 0.6));
        }

        // 圆点圆心与轨道末端圆帽的圆心重合；圆点到圆弧和上下边界的
        // 间隙都等于 (轨道粗细 − 圆点直径) / 2，视觉上同心。
        double StopDotEndInset(double height)
        {
            return StopTrackThickness(height) / 2.0;
        }

        Mux::Shapes::Ellipse CreateStopDot(double height, Brush const& brush)
        {
            double size = StopDotSize(height);
            Mux::Shapes::Ellipse dot;
            dot.Width(size);
            dot.Height(size);
            dot.Fill(brush);
            dot.Opacity(0.8);
            dot.IsHitTestVisible(false);
            dot.Visibility(Mux::Visibility::Collapsed);
            Mux::Media::ScaleTransform scale;
            scale.CenterX(size / 2.0);
            scale.CenterY(size / 2.0);
            scale.ScaleX(0.0);
            scale.ScaleY(0.0);
            dot.RenderTransform(scale);
            return dot;
        }

        void PositionStopDot(Mux::Shapes::Ellipse const& dot, double width, double height)
        {
            if (dot == nullptr || !(width > 1.0))
            {
                return;
            }
            double size = dot.Width();
            if (!(size > 0.0))
            {
                size = 4.0;
            }
            double capCenter = width - StopTrackThickness(height) / 2.0;
            Controls::Canvas::SetLeft(dot, std::max(0.0, capCenter - size / 2.0));
            Controls::Canvas::SetTop(dot, std::max(0.0, height / 2.0 - size / 2.0));
        }

        void ApplyStopDot(Mux::Shapes::Ellipse const& dot, double scale, bool show,
            double width, double height)
        {
            if (dot == nullptr)
            {
                return;
            }
            PositionStopDot(dot, width, height);
            dot.Visibility(show && scale > 0.01
                ? Mux::Visibility::Visible
                : Mux::Visibility::Collapsed);
            if (auto transform = dot.RenderTransform().try_as<Mux::Media::ScaleTransform>())
            {
                transform.ScaleX(scale);
                transform.ScaleY(scale);
            }
        }

        Style GetStyle(wchar_t const* key)
        {
            return Application::Current().Resources().Lookup(winrt::box_value(winrt::hstring(key))).as<Style>();
        }

        Brush GetBrush(wchar_t const* key)
        {
            return Application::Current().Resources().Lookup(winrt::box_value(winrt::hstring(key))).as<Brush>();
        }

        // 给定三次贝塞尔控制点的 y 值，用于 Material 3 的 easing token。
        // 二分求参数 t 再算 y，每帧一次，开销可以忽略。
        double CubicBezierEased(double x, double x1, double y1, double x2, double y2)
        {
            x = std::clamp(x, 0.0, 1.0);
            double low = 0.0;
            double high = 1.0;
            double t = x;
            for (int i = 0; i < 14; ++i)
            {
                double mt = 1.0 - t;
                double value = 3.0 * mt * mt * t * x1 + 3.0 * mt * t * t * x2 + t * t * t;
                if (std::abs(value - x) < 0.0001)
                {
                    break;
                }
                if (value < x)
                {
                    low = t;
                }
                else
                {
                    high = t;
                }
                t = (low + high) / 2.0;
            }
            double mt = 1.0 - t;
            return 3.0 * mt * mt * t * y1 + 3.0 * mt * t * t * y2 + t * t * t;
        }

        // M3 emphasized-decelerate / emphasized / standard 三组常用曲线。
        double EaseEmphasizedDecelerate(double x) { return CubicBezierEased(x, 0.05, 0.7, 0.1, 1.0); }
        double EaseEmphasized(double x) { return CubicBezierEased(x, 0.2, 0.0, 0.0, 1.0); }
        double EaseEmphasizedAccelerate(double x) { return CubicBezierEased(x, 0.3, 0.0, 0.8, 0.15); }

        // M3E expressive fast spatial：dampingRatio 0.6 / stiffness 800。
        // 和 footer 权重动画同一组物理 token，1/240s 固定子步，帧率无关。
        constexpr double M3eFastSpatialStiffness = 800.0;
        const double M3eFastSpatialDamping =
            2.0 * 0.6 * std::sqrt(M3eFastSpatialStiffness);

        void StepM3eFastSpatial(double& value, double& velocity, double target, double dt)
        {
            double accel = -M3eFastSpatialStiffness * (value - target) -
                M3eFastSpatialDamping * velocity;
            velocity += accel * dt;
            value += velocity * dt;
        }

        bool M3eFastSpatialSettled(double value, double target, double velocity)
        {
            return std::abs(value - target) < 0.15 && std::abs(velocity) < 2.0;
        }

        // M3E expressive default spatial：dampingRatio 0.8 / stiffness 380。
        // 列表行落位这种较大位移用它，比 fast spatial 更顺，不会像弹一下就到。
        constexpr double M3eDefaultSpatialStiffness = 380.0;
        const double M3eDefaultSpatialDamping =
            2.0 * 0.8 * std::sqrt(M3eDefaultSpatialStiffness);

        void StepM3eDefaultSpatial(double& value, double& velocity, double target, double dt)
        {
            double accel = -M3eDefaultSpatialStiffness * (value - target) -
                M3eDefaultSpatialDamping * velocity;
            velocity += accel * dt;
            value += velocity * dt;
        }

        bool M3eDefaultSpatialSettled(double value, double target, double velocity)
        {
            return std::abs(value - target) < 0.1 && std::abs(velocity) < 1.0;
        }

        // M3E fast effects（dampingRatio 1.0 / stiffness 800）：响应快、不反弹。
        // 刷新按钮回缩用它，避免 spatial 弹簧末尾的过冲被看成卡顿。
        constexpr double M3eFastDampedStiffness = 800.0;
        const double M3eFastDampedDamping = 2.0 * std::sqrt(M3eFastDampedStiffness);

        void StepM3eFastDamped(double& value, double& velocity, double target, double dt)
        {
            double accel = -M3eFastDampedStiffness * (value - target) -
                M3eFastDampedDamping * velocity;
            velocity += accel * dt;
            value += velocity * dt;
        }

        bool M3eFastDampedSettled(double value, double target, double velocity)
        {
            return std::abs(value - target) < 0.1 && std::abs(velocity) < 1.0;
        }

        // 自绘色相条用：HSV ↔ RGB。S/V 固定成 Android FreeformColorPicker 的
        // 0.62 / 0.78，保证生成的种子色够饱和但不刺眼。
        Material::Rgba HsvToRgba(double hue, double saturation, double value)
        {
            double h = std::fmod(hue, 360.0);
            if (h < 0.0)
            {
                h += 360.0;
            }
            double sector = h / 60.0;
            int index = static_cast<int>(std::floor(sector)) % 6;
            double f = sector - std::floor(sector);
            double p = value * (1.0 - saturation);
            double q = value * (1.0 - saturation * f);
            double t = value * (1.0 - saturation * (1.0 - f));
            double r = 0.0;
            double g = 0.0;
            double b = 0.0;
            switch (index)
            {
            case 0: r = value; g = t; b = p; break;
            case 1: r = q; g = value; b = p; break;
            case 2: r = p; g = value; b = t; break;
            case 3: r = p; g = q; b = value; break;
            case 4: r = t; g = p; b = value; break;
            default: r = value; g = p; b = q; break;
            }
            return Material::Rgba{
                static_cast<uint8_t>(std::clamp(r * 255.0, 0.0, 255.0)),
                static_cast<uint8_t>(std::clamp(g * 255.0, 0.0, 255.0)),
                static_cast<uint8_t>(std::clamp(b * 255.0, 0.0, 255.0)),
                255 };
        }

        double HueFromRgba(Material::Rgba color)
        {
            double r = color.R / 255.0;
            double g = color.G / 255.0;
            double b = color.B / 255.0;
            double maxValue = std::max({ r, g, b });
            double minValue = std::min({ r, g, b });
            double delta = maxValue - minValue;
            if (delta <= 0.0001)
            {
                return 0.0;
            }
            double hue = 0.0;
            if (maxValue == r)
            {
                hue = 60.0 * std::fmod((g - b) / delta, 6.0);
            }
            else if (maxValue == g)
            {
                hue = 60.0 * ((b - r) / delta + 2.0);
            }
            else
            {
                hue = 60.0 * ((r - g) / delta + 4.0);
            }
            if (hue < 0.0)
            {
                hue += 360.0;
            }
            return hue;
        }

        // M3E 不规则曲线外框：从 7 形状表里取一枚，按尺寸缩放后只描边。
        Mux::Media::PathGeometry MakeM3eOutline(int shapeIndex, double size)
        {
            (void)shapeIndex;
            Mux::Media::PathGeometry geometry;
            std::vector<Point> points;
            double outer = size * 0.46;
            double inner = outer * 0.75;   // MaterialShapes.Cookie7Sided
            double center = size / 2.0;
            constexpr double pi = 3.14159265358979323846;
            for (int i = 0; i < 14; ++i)
            {
                double angle = -pi / 2.0 + i * pi / 7.0;
                double radius = (i % 2 == 0) ? outer : inner;
                points.push_back(Point{
                    static_cast<float>(center + radius * std::cos(angle)),
                    static_cast<float>(center + radius * std::sin(angle)) });
            }
            Mux::Media::PathFigure figure;
            figure.IsClosed(true);
            figure.IsFilled(true);
            figure.StartPoint(points[0]);
            std::vector<Point> rest(points.begin() + 1, points.end());
            Mux::Media::PolyLineSegment line;
            line.Points().ReplaceAll(rest);
            figure.Segments().Append(line);
            geometry.Figures().Append(figure);
            return geometry;
        }

        // 连续圆角（squircle）路径：四角用 n=4 的超椭圆采样，比标准圆弧更软。
        Mux::Media::PathGeometry MakeSquircle(double width, double height, double radius)
        {
            Mux::Media::PathGeometry geometry;
            if (width < 1.0 || height < 1.0)
            {
                return geometry;
            }
            constexpr double pi = 3.14159265358979323846;
            constexpr int steps = 16;
            constexpr double exponent = 2.0 / 4.0;
            double r = std::min(radius, std::min(width, height) / 2.0);
            if (r < 0.5)
            {
                r = 0.0;
            }

            std::vector<Point> points;
            points.reserve(static_cast<size_t>(steps * 4 + 8));
            points.push_back(Point{ static_cast<float>(r), 0.0f });
            points.push_back(Point{ static_cast<float>(width - r), 0.0f });

            auto corner = [&](double cx, double cy, double sx, double sy, double from, double to)
            {
                for (int i = 1; i <= steps; ++i)
                {
                    double t = from + (to - from) * (static_cast<double>(i) / steps);
                    double dx = r * std::pow(std::cos(t), exponent);
                    double dy = r * std::pow(std::sin(t), exponent);
                    points.push_back(Point{
                        static_cast<float>(cx + sx * dx),
                        static_cast<float>(cy + sy * dy) });
                }
            };

            // 右上 → 右下 → 左下 → 左上。
            corner(width - r, r, 1.0, -1.0, pi / 2.0, 0.0);
            points.push_back(Point{ static_cast<float>(width), static_cast<float>(height - r) });
            corner(width - r, height - r, 1.0, 1.0, 0.0, pi / 2.0);
            points.push_back(Point{ static_cast<float>(r), static_cast<float>(height) });
            corner(r, height - r, -1.0, 1.0, pi / 2.0, 0.0);
            points.push_back(Point{ 0.0f, static_cast<float>(r) });
            corner(r, r, -1.0, -1.0, 0.0, pi / 2.0);

            Mux::Media::PathFigure figure;
            figure.IsClosed(true);
            figure.IsFilled(true);
            figure.StartPoint(points[0]);
            std::vector<Point> rest(points.begin() + 1, points.end());
            Mux::Media::PolyLineSegment line;
            line.Points().ReplaceAll(rest);
            figure.Segments().Append(line);
            geometry.Figures().Append(figure);
            return geometry;
        }

        // 图标旋转：绕自身中心，从当前角度继续转，避免重复点击时跳回 0。
        void StartIconSpinForever(Controls::FontIcon const& icon)
        {
            try
            {
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(icon);
                auto compositor = visual.Compositor();
                auto size = icon.ActualSize();
                visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });

                double base = visual.RotationAngleInDegrees();
                if (!std::isfinite(base))
                {
                    base = 0.0;
                }
                base = std::fmod(base, 360.0);
                if (base < 0.0)
                {
                    base += 360.0;
                }

                auto linear = compositor.CreateLinearEasingFunction();
                auto animation = compositor.CreateScalarKeyFrameAnimation();
                animation.InsertKeyFrame(0.0f, static_cast<float>(base));
                animation.InsertKeyFrame(1.0f, static_cast<float>(base + 360.0), linear);
                // 和设置按钮同一档速度（约 420ms 一圈）。
                animation.Duration(std::chrono::milliseconds(420));
                animation.IterationBehavior(
                    winrt::Microsoft::UI::Composition::AnimationIterationBehavior::Forever);
                visual.StartAnimation(L"RotationAngleInDegrees", animation);
            }
            catch (...)
            {
            }
        }

        // 停止无限旋转：补完当前这一圈再停，不会停在半路。
        void StopIconSpin(Controls::FontIcon const& icon)
        {
            try
            {
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(icon);
                auto compositor = visual.Compositor();
                double current = visual.RotationAngleInDegrees();
                if (!std::isfinite(current))
                {
                    current = 0.0;
                }
                visual.StopAnimation(L"RotationAngleInDegrees");

                // 只补完当前这一圈剩下的角度，并且限速在 140ms 内，不再多转一整圈。
                double target = std::ceil(current / 360.0) * 360.0;
                if (target - current < 1.0)
                {
                    target = current;
                }
                auto linear = compositor.CreateLinearEasingFunction();
                auto animation = compositor.CreateScalarKeyFrameAnimation();
                animation.InsertKeyFrame(0.0f, static_cast<float>(current));
                animation.InsertKeyFrame(1.0f, static_cast<float>(target), linear);
                animation.Duration(std::chrono::milliseconds(140));
                visual.StartAnimation(L"RotationAngleInDegrees", animation);
            }
            catch (...)
            {
            }
        }

        // 点一下就转一整圈（设置按钮用）。
        void SpinIconOnce(Controls::FontIcon const& icon)
        {
            try
            {
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(icon);
                auto compositor = visual.Compositor();
                auto size = icon.ActualSize();
                visual.CenterPoint(winrt::Windows::Foundation::Numerics::float3{
                    size.x / 2.0f, size.y / 2.0f, 0.0f });

                double base = visual.RotationAngleInDegrees();
                if (!std::isfinite(base))
                {
                    base = 0.0;
                }
                base = std::fmod(base, 360.0);
                if (base < 0.0)
                {
                    base += 360.0;
                }

                auto easing = compositor.CreateCubicBezierEasingFunction(
                    winrt::Windows::Foundation::Numerics::float2{ 0.2f, 0.0f },
                    winrt::Windows::Foundation::Numerics::float2{ 0.0f, 1.0f });
                auto animation = compositor.CreateScalarKeyFrameAnimation();
                animation.InsertKeyFrame(0.0f, static_cast<float>(base));
                animation.InsertKeyFrame(1.0f, static_cast<float>(base + 360.0), easing);
                animation.Duration(std::chrono::milliseconds(420));
                visual.StartAnimation(L"RotationAngleInDegrees", animation);
            }
            catch (...)
            {
            }
        }

        // 低电量环做很轻的呼吸，比一整块静态红更能引起注意。
        void StartLowBatteryPulse(Mux::Shapes::Path const& arc)
        {
            try
            {
                using float2 = winrt::Windows::Foundation::Numerics::float2;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(arc);
                auto compositor = visual.Compositor();
                auto easing = compositor.CreateCubicBezierEasingFunction(
                    float2{ 0.4f, 0.0f }, float2{ 0.2f, 1.0f });
                auto pulse = compositor.CreateScalarKeyFrameAnimation();
                pulse.InsertKeyFrame(0.0f, 1.0f);
                pulse.InsertKeyFrame(0.5f, 0.55f, easing);
                pulse.InsertKeyFrame(1.0f, 1.0f, easing);
                pulse.Duration(std::chrono::milliseconds(2400));
                pulse.IterationBehavior(
                    winrt::Microsoft::UI::Composition::AnimationIterationBehavior::Forever);
                visual.StartAnimation(L"Opacity", pulse);
            }
            catch (...)
            {
            }
        }

        void DebugLog(wchar_t const* format, ...)
        {
            wchar_t path[MAX_PATH]{};
            GetTempPathW(MAX_PATH, path);
            std::wstring file = std::wstring(path) + L"mfb-open.log";
            WIN32_FILE_ATTRIBUTE_DATA attributes{};
            if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &attributes) &&
                attributes.nFileSizeLow > 512 * 1024)
            {
                DeleteFileW(file.c_str());
            }
            FILE* handle = nullptr;
            if (_wfopen_s(&handle, file.c_str(), L"a") != 0 || handle == nullptr)
            {
                return;
            }
            fwprintf(handle, L"[%llu] ", static_cast<unsigned long long>(GetTickCount64()));
            va_list args;
            va_start(args, format);
            vfwprintf_s(handle, format, args);
            va_end(args);
            fwprintf(handle, L"\n");
            fclose(handle);
        }

        std::wstring StartupShortcutPath()
        {
            PWSTR folder = nullptr;
            std::wstring path;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Startup, KF_FLAG_DEFAULT, nullptr, &folder)) &&
                folder != nullptr)
            {
                path = folder;
                CoTaskMemFree(folder);
                path += L"\\Watt Hub.lnk";
            }
            return path;
        }

        // 旧版无空格显示名的快捷方式，迁移后必须清掉，避免开机启动两份。
        std::wstring LegacyStartupShortcutPath()
        {
            PWSTR folder = nullptr;
            std::wstring path;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Startup, KF_FLAG_DEFAULT, nullptr, &folder)) &&
                folder != nullptr)
            {
                path = folder;
                CoTaskMemFree(folder);
                path += L"\\WattHub.lnk";
            }
            return path;
        }

        std::wstring ExecutablePath()
        {
            wchar_t path[32768]{};
            DWORD length = GetModuleFileNameW(nullptr, path, 32768);
            if (length == 0 || length >= 32768)
            {
                return {};
            }
            return std::wstring(path, length);
        }

        bool FileExists(std::wstring const& path)
        {
            return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
        }

        bool RunHiddenAndWait(std::wstring const& commandLine, DWORD timeoutMs)
        {
            std::wstring command = commandLine;
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            startup.dwFlags = STARTF_USESHOWWINDOW;
            startup.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION process{};
            if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                    CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
            {
                return false;
            }
            DWORD wait = WaitForSingleObject(process.hProcess, timeoutMs);
            DWORD exitCode = 1;
            if (wait == WAIT_OBJECT_0)
            {
                GetExitCodeProcess(process.hProcess, &exitCode);
            }
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return wait == WAIT_OBJECT_0 && exitCode == 0;
        }

        bool ScheduledTaskExists()
        {
            return RunHiddenAndWait(L"schtasks.exe /Query /TN \"MyFinderBattery\"", 8000);
        }

        // 只能在后台线程调用：会拉起 schtasks.exe 并同步等待。
        int QueryStartupModeNow()
        {
            if (ScheduledTaskExists())
            {
                return 2;
            }
            return (FileExists(StartupShortcutPath()) || FileExists(LegacyStartupShortcutPath()))
                ? 1 : 0;
        }

        bool RunElevatedSchtasks(std::wstring const& parameters)
        {
            SHELLEXECUTEINFOW info{};
            info.cbSize = sizeof(info);
            info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
            info.lpVerb = L"runas";
            info.lpFile = L"schtasks.exe";
            info.lpParameters = parameters.c_str();
            info.nShow = SW_HIDE;
            if (!ShellExecuteExW(&info) || info.hProcess == nullptr)
            {
                return false;
            }
            DWORD wait = WaitForSingleObject(info.hProcess, 60000);
            DWORD exitCode = 1;
            if (wait == WAIT_OBJECT_0)
            {
                GetExitCodeProcess(info.hProcess, &exitCode);
            }
            CloseHandle(info.hProcess);
            return wait == WAIT_OBJECT_0 && exitCode == 0;
        }

        bool CreateStartupShortcut()
        {
            std::wstring linkPath = StartupShortcutPath();
            std::wstring exe = ExecutablePath();
            if (linkPath.empty() || exe.empty())
            {
                return false;
            }
            IShellLinkW* link = nullptr;
            if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                    __uuidof(IShellLinkW), reinterpret_cast<void**>(&link))))
            {
                return false;
            }
            link->SetPath(exe.c_str());
            std::wstring working = exe;
            auto slash = working.find_last_of(L"\\/");
            if (slash != std::wstring::npos)
            {
                working.resize(slash);
            }
            link->SetWorkingDirectory(working.c_str());
            link->SetDescription(L"Watt Hub");
            IPersistFile* persist = nullptr;
            bool ok = false;
            if (SUCCEEDED(link->QueryInterface(__uuidof(IPersistFile), reinterpret_cast<void**>(&persist))))
            {
                ok = SUCCEEDED(persist->Save(linkPath.c_str(), TRUE));
                persist->Release();
            }
            if (ok)
            {
                DeleteFileW(LegacyStartupShortcutPath().c_str());
            }
            link->Release();
            return ok;
        }

        bool RemoveStartupShortcut()
        {
            std::wstring path = StartupShortcutPath();
            if (path.empty())
            {
                return false;
            }
            bool ok = true;
            if (FileExists(path))
            {
                ok = DeleteFileW(path.c_str()) != FALSE;
            }
            std::wstring legacy = LegacyStartupShortcutPath();
            if (FileExists(legacy))
            {
                DeleteFileW(legacy.c_str());
            }
            return ok;
        }

        bool CreateElevatedStartupTask()
        {
            std::wstring exe = ExecutablePath();
            if (exe.empty())
            {
                return false;
            }
            std::wstring parameters = L"/Create /TN \"MyFinderBattery\" /TR \"\\\"";
            parameters += exe;
            parameters += L"\\\"\" /SC ONLOGON /RL HIGHEST /F";
            return RunElevatedSchtasks(parameters);
        }

        bool RemoveElevatedStartupTask()
        {
            return RunElevatedSchtasks(L"/Delete /TN \"MyFinderBattery\" /F");
        }

        void AnimatePageIn(Mux::UIElement const& element, int milliseconds)
        {
            element.Opacity(0.2);
            auto scale = Mux::Media::ScaleTransform();
            scale.ScaleX(0.98);
            scale.ScaleY(0.98);
            element.RenderTransform(scale);
            element.RenderTransformOrigin(winrt::Windows::Foundation::Point{ 0.5f, 1.0f });
            auto storyboard = Mux::Media::Animation::Storyboard();
            auto fade = Mux::Media::Animation::DoubleAnimation();
            fade.From(0.2); fade.To(1.0);
            fade.Duration(Mux::Duration(std::chrono::milliseconds(milliseconds)));
            auto easing = Mux::Media::Animation::CubicEase();
            easing.EasingMode(Mux::Media::Animation::EasingMode::EaseOut);
            fade.EasingFunction(easing);
            Mux::Media::Animation::Storyboard::SetTarget(fade, element);
            Mux::Media::Animation::Storyboard::SetTargetProperty(fade, L"Opacity");
            storyboard.Children().Append(fade);
            auto scaleX = Mux::Media::Animation::DoubleAnimation();
            scaleX.From(0.98); scaleX.To(1.0);
            scaleX.Duration(Mux::Duration(std::chrono::milliseconds(milliseconds)));
            scaleX.EasingFunction(easing);
            Mux::Media::Animation::Storyboard::SetTarget(scaleX, scale);
            Mux::Media::Animation::Storyboard::SetTargetProperty(scaleX, L"ScaleX");
            storyboard.Children().Append(scaleX);
            auto scaleY = Mux::Media::Animation::DoubleAnimation();
            scaleY.From(0.98); scaleY.To(1.0);
            scaleY.Duration(Mux::Duration(std::chrono::milliseconds(milliseconds)));
            scaleY.EasingFunction(easing);
            Mux::Media::Animation::Storyboard::SetTarget(scaleY, scale);
            Mux::Media::Animation::Storyboard::SetTargetProperty(scaleY, L"ScaleY");
            storyboard.Children().Append(scaleY);
            storyboard.Begin();
        }

        void AnimateElementOpacity(Mux::UIElement const& element, double from, double to, int milliseconds)
        {
            // 用合成器动画而不是 Storyboard，透明度变化不占 UI 线程，
            // 高度调整掉帧时淡入也不会跟着卡。
            try
            {
                element.Opacity(1.0);
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(element);
                auto compositor = visual.Compositor();
                auto fade = compositor.CreateScalarKeyFrameAnimation();
                fade.InsertKeyFrame(0.0f, static_cast<float>(from));
                auto easing = compositor.CreateCubicBezierEasingFunction(
                    winrt::Windows::Foundation::Numerics::float2{ 0.33f, 1.0f },
                    winrt::Windows::Foundation::Numerics::float2{ 0.68f, 1.0f });
                fade.InsertKeyFrame(1.0f, static_cast<float>(to), easing);
                fade.Duration(std::chrono::milliseconds(milliseconds));
                visual.Opacity(static_cast<float>(to));
                visual.StartAnimation(L"Opacity", fade);
            }
            catch (...)
            {
                element.Opacity(to);
            }
        }

        std::wstring ConnectionText(Models::DeviceInfo const& device)
        {
            std::wstring text = device.Transport.empty() ? L"无线" : device.Transport;
            text += L" · ";
            if (!device.Online)
            {
                text += device.Percent >= 0 ? L"睡眠或关闭" : L"未连接";
            }
            else if (device.ConnectionState == L"unconfirmed")
            {
                text += L"连接状态未确认";
            }
            else
            {
                text += L"已连接";
            }
            if (device.ChargingKnown && device.Charging)
            {
                text += L" · 充电中";
            }
            if (device.Approximate)
            {
                text += L" · 估算";
            }
            return text;
        }
    }

    MainWindow::MainWindow()
    {
        InitializeComponent();

        m_hwnd = GetWindowHandle();
        m_dispatcher = DispatcherQueue::GetForCurrentThread();
        s_instance = this;
        ConfigureFlyout();
        NotificationService::Instance().Initialize([this](std::wstring deviceId)
        {
            m_dispatcher.TryEnqueue([this, deviceId = std::move(deviceId)]
            {
                ShowPopup();
                if (!deviceId.empty())
                {
                    auto timer = m_dispatcher.CreateTimer();
                    timer.Interval(std::chrono::milliseconds(360));
                    timer.IsRepeating(false);
                    timer.Tick([this, timer, deviceId](auto const&, auto const&)
                    {
                        timer.Stop();
                        ShowDeviceDetail(deviceId);
                    });
                    timer.Start();
                }
            });
        });
        m_autoHide = !HasCommandLineArgument(L"--no-dismiss");
        m_showOnLaunch = HasCommandLineArgument(L"--show");
        m_openDetailOnLaunch = HasCommandLineArgument(L"--detail");
        m_useScaleAnim = false;
        {
            // 手动深浅色必须在第一帧之前生效，否则首次 Build 会按系统主题生成。
            auto const& mode = SettingsStore::Instance().Get().ThemeMode;
            if (mode == L"dark")
            {
                RootGrid().RequestedTheme(Mux::ElementTheme::Dark);
            }
            else if (mode == L"light")
            {
                RootGrid().RequestedTheme(Mux::ElementTheme::Light);
            }
        }

        RootGrid().ActualThemeChanged([this](auto const&, auto const&)
        {
            RefreshMaterialVisuals();
        });

        {
            Material::Rgba startupSeed;
            auto const& custom = SettingsStore::Instance().Get().CustomAccent;
            if (!custom.empty() && TryParseAccentHex(custom, startupSeed))
            {
                Material::ApplyToResourcesWithSeed(startupSeed, IsDarkTheme());
                m_lastAccentSeed = startupSeed;
                m_accentSeedKnown = true;
            }
        }
        StartAccentWatcher();
        UpdateGlassSurfaces();

        ConfigureWindow();
        CreateTray();
        StartTimers();

        if (HasCommandLineArgument(L"--test-notify"))
        {
            auto timer = m_dispatcher.CreateTimer();
            timer.Interval(std::chrono::milliseconds(2500));
            timer.IsRepeating(false);
            timer.Tick([this, timer](auto const&, auto const&)
            {
                timer.Stop();
                Models::DeviceInfo test{};
                test.Id = L"test-device";
                test.Name = L"测试设备";
                test.Percent = 15;
                test.Online = true;
                test.Fresh = true;
                test.MeasurementState = L"current";
                test.SourceQuality = L"device_reply";
                test.ChargingKnown = true;
                NotificationService::Instance().Evaluate(
                    test, 20, true, false, false, L"1 小时 20 分");
            });
            timer.Start();
        }

        m_engine = std::make_unique<EngineClient>(m_dispatcher,
            [this](Models::Snapshot const& snapshot)
            {
                Models::Snapshot view = snapshot;
                ApplyInputInactivity(view);
                ApplySnapshot(view);
            });

        HookDpiSlider();
        SpDpiValueChip().PointerEntered([this](auto const&, auto const&)
        {
            if (!m_dpiValueEditing && SpDpiValueHover() != nullptr)
            {
                SpDpiValueHover().Opacity(0.08);
            }
        });
        SpDpiValueChip().PointerExited([this](auto const&, auto const&)
        {
            if (SpDpiValueHover() != nullptr)
            {
                SpDpiValueHover().Opacity(0.0);
            }
        });
        SpDpiValueChip().PointerPressed([this](auto const&, auto const&)
        {
            m_dpiValueEditPressInside = true;
            if (!m_dpiValueEditing && SpDpiValueHover() != nullptr)
            {
                SpDpiValueHover().Opacity(0.12);
            }
        });
        RootGrid().AddHandler(Mux::UIElement::PointerPressedEvent(),
            winrt::box_value(Mux::Input::PointerEventHandler(
                [this](auto const&, auto const&)
                {
                    const bool inside = m_dpiValueEditPressInside;
                    m_dpiValueEditPressInside = false;
                    if (m_dpiValueEditing && !inside)
                    {
                        // 用户原意：没输入数字时点外部才取消；输入了合法值就应用。
                        FinishDpiValueEditOnDismiss();
                    }
                })), true);
        SpDpiValueChip().PointerReleased([this](auto const&, auto const&)
        {
            if (!m_dpiValueEditing && SpDpiValueHover() != nullptr)
            {
                SpDpiValueHover().Opacity(0.08);
            }
        });
        SpDpiValueChip().Tapped([this](auto const&, auto const&)
        {
            BeginDpiValueEdit();
        });
        SpDpiValueEdit().KeyDown([this](auto const&, Mux::Input::KeyRoutedEventArgs const& e)
        {
            if (!m_dpiValueEditing)
            {
                return;
            }
            if (e.Key() == winrt::Windows::System::VirtualKey::Enter)
            {
                CommitDpiValueEdit();
                e.Handled(true);
            }
            else if (e.Key() == winrt::Windows::System::VirtualKey::Escape)
            {
                CancelDpiValueEdit();
                e.Handled(true);
            }
        });
        // 输入变化时实时校验，避免上一次的「请重新输入」一直挂着。
        SpDpiValueEdit().TextChanged([this](auto const&, auto const&)
        {
            if (m_dpiValueEditing)
            {
                UpdateDpiEditHint();
            }
        });

        RefreshButton().Click([this](auto const&, auto const&)
        {
            // M3E 语义挤压：图标先横向拉伸再缩回，然后交给 loader。
            if (MotionEnabled())
            {
                try
                {
                    using float2 = winrt::Windows::Foundation::Numerics::float2;
                    using float3 = winrt::Windows::Foundation::Numerics::float3;
                    auto button = RefreshButton();
                    auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(button);
                    auto size = button.ActualSize();
                    visual.CenterPoint(float3{
                        size.x / 2.0f, size.y / 2.0f, 0.0f });
                    auto compositor = visual.Compositor();
                    auto ease = compositor.CreateCubicBezierEasingFunction(
                        float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });
                    auto squeeze = compositor.CreateVector3KeyFrameAnimation();
                    squeeze.InsertKeyFrame(0.0f, float3{ 1.0f, 1.0f, 1.0f });
                    squeeze.InsertKeyFrame(0.35f, float3{ 1.2f, 0.9f, 1.0f }, ease);
                    squeeze.InsertKeyFrame(1.0f, float3{ 1.0f, 1.0f, 1.0f }, ease);
                    squeeze.Duration(std::chrono::milliseconds(180));
                    visual.StopAnimation(L"Scale");
                    visual.StartAnimation(L"Scale", squeeze);
                }
                catch (...)
                {
                }
            }
            MarkManualRefresh();
            if (m_engine)
            {
                m_engine->RequestPoll(true);
            }
            StartRefreshIndicator();
        });

        auto hookChipPress = [this](Controls::Button const& chip, double restingRadius,
            bool backJelly)
        {
            chip.AddHandler(Mux::UIElement::PointerPressedEvent(),
                winrt::box_value(Mux::Input::PointerEventHandler(
                    [this, chip, restingRadius, backJelly](auto const&, auto const&)
                    { AnimateAccentPress(chip, true, restingRadius, nullptr, nullptr, backJelly); })), true);
            chip.AddHandler(Mux::UIElement::PointerReleasedEvent(),
                winrt::box_value(Mux::Input::PointerEventHandler(
                    [this, chip, restingRadius, backJelly](auto const&, auto const&)
                    { AnimateAccentPress(chip, false, restingRadius, nullptr, nullptr, backJelly); })), true);
            chip.AddHandler(Mux::UIElement::PointerCanceledEvent(),
                winrt::box_value(Mux::Input::PointerEventHandler(
                    [this, chip, restingRadius, backJelly](auto const&, auto const&)
                    { AnimateAccentPress(chip, false, restingRadius, nullptr, nullptr, backJelly); })), true);
            chip.AddHandler(Mux::UIElement::PointerCaptureLostEvent(),
                winrt::box_value(Mux::Input::PointerEventHandler(
                    [this, chip, restingRadius, backJelly](auto const&, auto const&)
                    { AnimateAccentPress(chip, false, restingRadius, nullptr, nullptr, backJelly); })), true);
        };
        hookChipPress(SpAccentSystemButton(), 8.0, true);
        hookChipPress(SpAccentCustomButton(), 8.0, true);
        hookChipPress(SpAccentPickerApply(), 18.0, false);
        SpAccentSystemButton().Click([this](auto const&, auto const&)
        {
            RequestCustomAccent(L"");
        });
        SpAccentCustomButton().Click([this](auto const&, auto const&)
        {
            ToggleAccentPicker();
        });
        SpAccentPickerApply().Click([this](auto const&, auto const&)
        {
            Material::Rgba seed = HsvToRgba(m_accentHue, 0.62, 0.78);
            // 先收起，收起结束再应用主题色，避免换色刷新卡住动画。
            RequestCustomAccent(AccentHex(seed));
        });

        ConfigureTrayMenu();
        MoreButton().Click([this](auto const&, auto const&)
        {
            Controls::Primitives::FlyoutShowOptions options;
            options.Placement(Controls::Primitives::FlyoutPlacementMode::Top);
            m_contextMenu.ShowAt(MoreButton(), options);
        });
        SettingsButton().Click([this](auto const&, auto const&)
        {
            if (!MotionEnabled())
            {
                if (!m_settingsOpen)
                {
                    ShowSettingsPage();
                }
                return;
            }
            if (auto icon = SettingsButton().Content().try_as<Controls::FontIcon>())
            {
                SpinIconOnce(icon);
            }
            if (m_settingsOpen)
            {
                return;
            }
            // 让齿轮先转起来再切页，否则按钮随旧页一起被折叠，看不到反馈。
            if (m_settingsSpinTimer == nullptr)
            {
                m_settingsSpinTimer = m_dispatcher.CreateTimer();
                // 只等一帧多一点，齿轮刚转起来就切页；再长就能感觉出延迟了。
                m_settingsSpinTimer.Interval(std::chrono::milliseconds(60));
                m_settingsSpinTimer.IsRepeating(false);
                m_settingsSpinTimer.Tick([this](auto const&, auto const&)
                {
                    m_settingsSpinTimer.Stop();
                    ShowSettingsPage();
                });
            }
            m_settingsSpinTimer.Stop();
            m_settingsSpinTimer.Start();
        });

        // 底部按压：权重式宽度重排（参考 MotionScheme fast spatial）。
        // Button 的类处理会把 PointerPressed 标记为 Handled，必须用 AddHandler(handledEventsToo=true)。
        InitFooterWeightMotion();
        auto hookFooterPress = [this](Controls::Button const& button,
            int groupIndex, int segmentIndex)
        {
            button.AddHandler(Mux::UIElement::PointerPressedEvent(),
                winrt::box_value(Mux::Input::PointerEventHandler(
                    [this, groupIndex, segmentIndex](auto const&, auto const&)
                    {
                        FooterPress(groupIndex, segmentIndex);
                    })),
                true);
        };
        hookFooterPress(RefreshButton(), 0, 0);
        // 悬停权重：只要 3 DIP 的轻微让位，指针扫过时能感觉到，
        // 但不会让设置/更多看起来突然变大。
        SettingsButton().PointerEntered([this](auto const&, auto const&)
        {
            FooterHover(1, 0, true);
        });
        SettingsButton().PointerExited([this](auto const&, auto const&)
        {
            FooterHover(1, 0, false);
        });
        MoreButton().PointerEntered([this](auto const&, auto const&)
        {
            FooterHover(1, 1, true);
        });
        MoreButton().PointerExited([this](auto const&, auto const&)
        {
            FooterHover(1, 1, false);
        });
        // 刷新按钮额外的 M3E icon button 按下 shape morph + 纵向果冻。
        auto hookRefreshPress = [this](Mux::RoutedEvent const& event, bool pressed)
        {
            RefreshButton().AddHandler(event,
                winrt::box_value(Mux::Input::PointerEventHandler(
                    [this, pressed](auto const&, auto const&)
                    {
                        AnimateRefreshPress(pressed);
                    })),
                true);
        };
        hookRefreshPress(Mux::UIElement::PointerPressedEvent(), true);
        hookRefreshPress(Mux::UIElement::PointerReleasedEvent(), false);
        hookRefreshPress(Mux::UIElement::PointerCanceledEvent(), false);
        hookRefreshPress(Mux::UIElement::PointerCaptureLostEvent(), false);
        hookFooterPress(SettingsButton(), 1, 0);
        hookFooterPress(MoreButton(), 1, 1);
        // 设置/更多也补上和分段按钮一致的 M3E 弹性挤压：
        // 宽度权重负责让位，Scale 负责手指按下去的挤压与回弹。
        AttachOptionFeedback(SettingsButton());
        AttachOptionFeedback(MoreButton());
        SpLayoutFullButton().Click([this](auto const&, auto const&)
        {
            ApplyPanelLayout(L"full");
        });
        SpLayoutTwoButton().Click([this](auto const&, auto const&)
        {
            ApplyPanelLayout(L"two");
        });
        hookFooterPress(SpProgressWavyButton(), 2, 0);
        hookFooterPress(SpProgressCircleButton(), 2, 1);
        hookFooterPress(SpLayoutFullButton(), 3, 0);
        hookFooterPress(SpLayoutTwoButton(), 3, 1);

        // 布局让位后 PointerPressed/Click 可能被吞；PointerReleased 作为兜底，
        // Apply 自身幂等，重复触发不会出问题。
        auto releaseApplies = [this](Controls::Button const& button,
            std::function<void()> action)
        {
            button.AddHandler(Mux::UIElement::PointerReleasedEvent(),
                winrt::box_value(Mux::Input::PointerEventHandler(
                    [action](auto const&, auto const&) { action(); })),
                true);
        };
        releaseApplies(SpProgressWavyButton(), [this] { ApplyProgressStyle(L"wavy"); });
        releaseApplies(SpProgressCircleButton(), [this] { ApplyProgressStyle(L"circle"); });
        releaseApplies(SpLayoutFullButton(), [this] { ApplyPanelLayout(L"full"); });
        releaseApplies(SpLayoutTwoButton(), [this] { ApplyPanelLayout(L"two"); });


        // 返回时标题栏整体向左轻推 4 DIP 再弹回，叠在按钮果冻上。
        auto kickTitleBar = [this](Mux::FrameworkElement const& bar)
        {
            if (bar == nullptr || !MotionEnabled())
            {
                return;
            }
            try
            {
                using float2 = winrt::Windows::Foundation::Numerics::float2;
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(bar);
                auto compositor = visual.Compositor();
                auto ease = compositor.CreateCubicBezierEasingFunction(
                    float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });
                auto slide = compositor.CreateVector3KeyFrameAnimation();
                slide.InsertKeyFrame(0.0f, float3{ 0.0f, 0.0f, 0.0f });
                slide.InsertKeyFrame(0.4f, float3{ -8.0f, 0.0f, 0.0f }, ease);
                slide.InsertKeyFrame(1.0f, float3{ 0.0f, 0.0f, 0.0f }, ease);
                slide.Duration(std::chrono::milliseconds(240));
                visual.StartAnimation(L"Offset", slide);
            }
            catch (...)
            {
            }
        };
        // 回踢要先看得见：延迟一帧多一点再切页，否则页面立刻折叠，
        // 位移动画根本不会被看到。
        auto kickAndHide = [this, kickTitleBar](Mux::FrameworkElement const& bar,
            std::function<void()> hide)
        {
            kickTitleBar(bar);
            if (!MotionEnabled())
            {
                hide();
                return;
            }
            auto timer = m_dispatcher.CreateTimer();
            timer.Interval(std::chrono::milliseconds(110));
            timer.IsRepeating(false);
            timer.Tick([timer, hide](auto const&, auto const&)
            {
                timer.Stop();
                hide();
            });
            timer.Start();
        };
        SpBackButton().Click([this, kickAndHide](auto const&, auto const&)
        {
            kickAndHide(SpTitleBar(), [this] { HideSettingsPage(); });
        });
        DtBackButton().Click([this, kickAndHide](auto const&, auto const&)
        {
            kickAndHide(DtTitleBar(), [this] { HideDeviceDetail(); });
        });
        SpStartupCombo().SelectionChanged([this](auto const&, auto const&)
        {
            if (m_settingsLoading)
            {
                return;
            }
            ApplyStartupMode(SpStartupCombo().SelectedIndex());
        });
        SpDpiDeviceCombo().DropDownOpened([this](auto const&, auto const&)
        {
            if (SpDpiDeviceCombo().Items().Size() == 0)
            {
                SpDpiDeviceCombo().IsDropDownOpen(false);
            }
        });
        SpTrayFixedCombo().DropDownOpened([this](auto const&, auto const&)
        {
            if (SpTrayFixedCombo().Items().Size() == 0)
            {
                SpTrayFixedCombo().IsDropDownOpen(false);
            }
        });

        m_currentPage = DevicePage();
        UpdateSystemBattery();
        SpMultiTraySwitch().PointerPressed([this](auto const&, auto const&)
        {
            AnimateSwitchPress(true);
        });
        SpMultiTraySwitch().PointerReleased([this](auto const&, auto const&)
        {
            AnimateSwitchPress(false);
        });
        SpMultiTraySwitch().PointerCaptureLost([this](auto const&, auto const&)
        {
            AnimateSwitchPress(false);
        });
        SpMultiTraySwitch().PointerExited([this](auto const&, auto const&)
        {
            AnimateSwitchPress(false);
        });
        SpMultiTraySwitch().Tapped([this](auto const&, auto const&)
        {
            if (m_settingsLoading)
            {
                return;
            }
            ApplyMultiTrayState(!SettingsStore::Instance().Get().MultiTray);
        });
        SpDarkModeSwitch().PointerPressed([this](auto const&, auto const&)
        {
            AnimateDarkModeSwitchPress(true);
        });
        SpDarkModeSwitch().PointerReleased([this](auto const&, auto const&)
        {
            AnimateDarkModeSwitchPress(false);
        });
        SpDarkModeSwitch().PointerCaptureLost([this](auto const&, auto const&)
        {
            AnimateDarkModeSwitchPress(false);
        });
        SpDarkModeSwitch().Tapped([this](auto const&, auto const&)
        {
            if (m_settingsLoading)
            {
                return;
            }
            ToggleDarkMode();
        });
        SpNotifyLowSwitch().PointerPressed([this](auto const&, auto const&)
        {
            AnimateNotifySwitchPress(true);
        });
        SpNotifyLowSwitch().PointerReleased([this](auto const&, auto const&)
        {
            AnimateNotifySwitchPress(false);
        });
        SpNotifyLowSwitch().PointerCaptureLost([this](auto const&, auto const&)
        {
            AnimateNotifySwitchPress(false);
        });
        SpNotifyLowSwitch().PointerExited([this](auto const&, auto const&)
        {
            AnimateNotifySwitchPress(false);
        });
        SpNotifyLowSwitch().Tapped([this](auto const&, auto const&)
        {
            if (m_settingsLoading)
            {
                return;
            }
            auto settings = SettingsStore::Instance().Get();
            settings.NotifyLowEnabled = !settings.NotifyLowEnabled;
            SettingsStore::Instance().Set(settings);
            UpdateNotificationSettings(true);
        });
        AttachOptionFeedback(SpNotifyMinus());
        AttachOptionFeedback(SpNotifyPlus());
        SpNotifyMinus().Click([this](auto const&, auto const&) { AdjustNotifyThreshold(-5); });
        SpNotifyPlus().Click([this](auto const&, auto const&) { AdjustNotifyThreshold(5); });
        SpNotifyChargingChip().Click([this](auto const&, auto const&)
        {
            if (m_settingsLoading)
            {
                return;
            }
            auto settings = SettingsStore::Instance().Get();
            settings.NotifyCharging = !settings.NotifyCharging;
            SettingsStore::Instance().Set(settings);
            UpdateNotificationSettings(false, true);
        });
        SpNotifyChargedChip().Click([this](auto const&, auto const&)
        {
            if (m_settingsLoading)
            {
                return;
            }
            auto settings = SettingsStore::Instance().Get();
            settings.NotifyCharged = !settings.NotifyCharged;
            SettingsStore::Instance().Set(settings);
            UpdateNotificationSettings(false, true);
        });
        AttachNotifyChipRow();
        SpSettingsScroll().SizeChanged([this](auto const&, auto const&)
        {
            UpdateSettingsContentWidth();
        });
        SpDpiScroll().SizeChanged([this](auto const&, auto const& args)
        {
            double count = static_cast<double>(SpDpiStages().ColumnDefinitions().Size());
            if (count <= 0.0)
            {
                return;
            }
            // 每档至少 56 DIP；档位太多时让 DPI 行横向滚动，避免 3-4 位数字被裁。
            double minTotal = count * 56.0 + (count - 1.0) * 6.0;
            SpDpiStages().Width(std::max(static_cast<double>(args.NewSize().Width), minTotal));
        });
        SpProgressWavyButton().Click([this](auto const&, auto const&)
        {
            ApplyProgressStyle(L"wavy");
        });
        SpProgressCircleButton().Click([this](auto const&, auto const&)
        {
            ApplyProgressStyle(L"circle");
        });
        AttachOptionFeedback(SpProgressWavyButton());
        AttachOptionFeedback(SpProgressCircleButton());
        AttachOptionFeedback(SpLayoutFullButton());
        AttachOptionFeedback(SpLayoutTwoButton());
        SpTrayStyleCombo().SelectionChanged([this](auto const&, auto const&)
        {
            if (m_settingsLoading)
            {
                return;
            }
            AppSettings settings = SettingsStore::Instance().Get();
            std::wstring style = SpTrayStyleCombo().SelectedIndex() == 1 ? L"device" : L"number";
            if (style == settings.TrayIconStyle)
            {
                return;
            }
            settings.TrayIconStyle = style;
            SettingsStore::Instance().Set(settings);
        });
        SpTraySourceCombo().SelectionChanged([this](auto const&, auto const&)
        {
            if (m_settingsLoading)
            {
                return;
            }
            AppSettings settings = SettingsStore::Instance().Get();
            int index = SpTraySourceCombo().SelectedIndex();
            std::wstring source = index == 1 ? L"lowest" : index == 2 ? L"fixed" : L"mouse";
            SpTrayFixedCombo().IsEnabled(source == L"fixed");
            if (source == settings.TraySource)
            {
                return;
            }
            settings.TraySource = source;
            SettingsStore::Instance().Set(settings);
        });
        SpTrayFixedCombo().SelectionChanged([this](auto const&, auto const&)
        {
            if (m_settingsLoading || SpTrayFixedCombo().SelectedIndex() < 0 ||
                static_cast<size_t>(SpTrayFixedCombo().SelectedIndex()) >= m_settingsDevices.size())
            {
                return;
            }
            AppSettings settings = SettingsStore::Instance().Get();
            std::wstring deviceId = m_settingsDevices[SpTrayFixedCombo().SelectedIndex()].Id;
            if (deviceId == settings.TrayDeviceId)
            {
                return;
            }
            settings.TrayDeviceId = deviceId;
            SettingsStore::Instance().Set(settings);
        });
        SpDpiDeviceCombo().SelectionChanged([this](auto const&, auto const&)
        {
            if (m_settingsLoading)
            {
                return;
            }
            m_settingsDpiIndex = SpDpiDeviceCombo().SelectedIndex();
            RebuildSettingsDpiStages();
        });

        Activated([this](auto const&, Mux::WindowActivatedEventArgs const& args)
        {
            if (args.WindowActivationState() != Mux::WindowActivationState::Deactivated)
            {
                if (m_acrylicConfig != nullptr)
                {
                    m_acrylicConfig.IsInputActive(true);
                }
            }

        });

        Closed([this](auto const&, Mux::WindowEventArgs const&)
        {
            if (m_pollTimer)
            {
                m_pollTimer.Stop();
            }
            if (m_inputTimer)
            {
                m_inputTimer.Stop();
            }
            StopInputSink();
            if (m_hideTimer)
            {
                m_hideTimer.Stop();
            }
            StopRingAnimation();
            if (m_acrylicReady)
            {
                try
                {
                    Mux::Window window = *this;
                    m_acrylic.RemoveSystemBackdropTarget(window.as<winrt::Microsoft::UI::Composition::ICompositionSupportsSystemBackdrop>());
                    m_acrylic.Close();
                }
                catch (...)
                {
                }
                m_acrylicReady = false;
            }
            UninstallMouseHook();
            if (s_instance == this)
            {
                s_instance = nullptr;
            }
            BatteryHistory::Instance().Flush();
            NotificationService::Instance().SetTray(nullptr);
            NotificationService::Instance().Reset();
            NotificationService::Instance().Shutdown();
            if (m_engine)
            {
                m_engine->Shutdown();
                m_engine.reset();
            }
            for (HICON icon : m_trayIconHandles)
            {
                if (icon != nullptr)
                {
                    DestroyIcon(icon);
                }
            }
            m_trayIconHandles.clear();
            m_trayIconIds.clear();
            HideHoverFlyout();
            if (m_tray)
            {
                m_tray->Remove();
                m_tray.reset();
            }
        });

        RootGrid().Loaded([this](auto const&, Mux::RoutedEventArgs const&)
        {
            ResizeToContent();
            if (m_showOnLaunch && !m_visible)
            {
                ShowPopup();
            }
            if (HasCommandLineArgument(L"--settings-page") || HasCommandLineArgument(L"--settings"))
            {
                ShowPopup();
                ShowSettingsPage();
            }
        });

        if (m_engine)
        {
            // 只读取持久化历史，不枚举、不查询硬件；首次真实查询由输入或手动刷新触发。
            m_engine->RequestReady();
        }

        if (m_showOnLaunch)
        {
            auto timer = m_dispatcher.CreateTimer();
            timer.Interval(std::chrono::milliseconds(400));
            timer.IsRepeating(false);
            timer.Tick([this, timer](auto const&, auto const&)
            {
                timer.Stop();
                if (!m_visible)
                {
                    ShowPopup();
                }
            });
            timer.Start();
        }

        // 启动方式查询要起 schtasks 进程，放后台跑；设置页只读缓存结果。
        RequestStartupModeQuery();
    }

    void MainWindow::ConfigureTrayMenu()
    {
        m_contextMenu = Controls::MenuFlyout();
        m_contextMenu.ShouldConstrainToRootBounds(false);
        try
        {
            m_contextMenu.SystemBackdrop(Mux::Media::DesktopAcrylicBackdrop());
        }
        catch (...)
        {
        }
        // 面板的外观全部通过 Style 在弹出前设定，Opened 回调里不再改属性。
        try
        {
            m_contextMenu.MenuFlyoutPresenterStyle(GetStyle(L"MfMenuFlyoutPresenterStyle"));
        }
        catch (...)
        {
        }

        auto addItem = [this](wchar_t const* text, std::function<void()> action)
        {
            Controls::MenuFlyoutItem item;
            item.Text(winrt::hstring(text));
            item.Style(GetStyle(L"MfMenuFlyoutItemStyle"));
            item.Click([action](auto const&, auto const&) { action(); });
            m_contextMenu.Items().Append(item);
        };
        addItem(L"打开面板", [this]
        {
            if (m_flyoutOpen)
            {
                ShowDevicePage();
            }
            else
            {
                ShowPopup();
            }
        });
        addItem(L"立即刷新", [this]
        {
            MarkManualRefresh();
            if (m_engine)
            {
                m_engine->RequestPoll(true);
            }
        });
        addItem(L"设置", [this]
        {
            if (m_flyoutOpen)
            {
                ShowSettingsPage();
            }
            else
            {
                m_pendingSettings = true;
                ShowPopup();
            }
        });
        m_contextMenu.Items().Append(Controls::MenuFlyoutSeparator());
        addItem(L"退出", [this] { Close(); });

        m_contextMenu.Opened([this](auto const&, auto const&)
        {
            m_menuOpen = true;
            // 外观已由 MfMenuFlyoutPresenterStyle 在弹出前设定，这里不再改属性，
            // 避免打开动画期间触发重新布局，导致每次弹出的动画表现不一致。

            // MenuFlyoutItem 模板里的悬浮背景 Border 不一定吃主题资源，
            // 这里直接把每一项模板内的 Border 圆角改成胶囊值。
            try
            {
                // 分组圆角：每组的首项只有上圆角、末项只有下圆角，中间项是矩形。
                // 分隔符会切出新的一组。相邻项高亮垂直方向没有间隙，拼起来是一整块。
                auto items = m_contextMenu.Items();
                auto applyCorners = [](Mux::DependencyObject item, Mux::CornerRadius corners)
                {
                    std::function<void(Mux::DependencyObject)> walk =
                        [&](Mux::DependencyObject node)
                    {
                        if (node == nullptr)
                        {
                            return;
                        }
                        if (auto border = node.try_as<Controls::Border>())
                        {
                            border.CornerRadius(corners);
                        }
                        int count = Mux::Media::VisualTreeHelper::GetChildrenCount(node);
                        for (int child = 0; child < count; ++child)
                        {
                            walk(Mux::Media::VisualTreeHelper::GetChild(node, child)
                                .try_as<Mux::DependencyObject>());
                        }
                    };
                    walk(item);
                };

                // 整个菜单算一组（分隔线不切组）：
                // 第一项只有上圆角，最后一项只有下圆角，中间全部是矩形。
                std::vector<Mux::DependencyObject> clickable;
                for (uint32_t index = 0; index < items.Size(); ++index)
                {
                    auto object = items.GetAt(index);
                    if (object.try_as<Controls::MenuFlyoutSeparator>() != nullptr)
                    {
                        continue;
                    }
                    if (auto item = object.try_as<Mux::DependencyObject>())
                    {
                        clickable.push_back(item);
                    }
                }

                for (size_t index = 0; index < clickable.size(); ++index)
                {
                    bool first = (index == 0);
                    bool last = (index + 1 == clickable.size());
                    Mux::CornerRadius corners{ 0, 0, 0, 0 };
                    if (first && last)
                    {
                        corners = Mux::CornerRadius{ 8, 8, 8, 8 };
                    }
                    else if (first)
                    {
                        corners = Mux::CornerRadius{ 8, 8, 0, 0 };
                    }
                    else if (last)
                    {
                        corners = Mux::CornerRadius{ 0, 0, 8, 8 };
                    }
                    applyCorners(clickable[index], corners);
                }
            }
            catch (...)
            {
            }
        });
        m_contextMenu.Closed([this](auto const&, auto const&) { m_menuOpen = false; });
    }

    void MainWindow::ShowTrayMenuAt(POINT cursor)
    {
        if (m_contextMenu == nullptr)
        {
            return;
        }
        POINT point = cursor;
        ScreenToClient(m_hwnd, &point);
        UINT dpi = TrayDpi();
        double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
        Controls::Primitives::FlyoutShowOptions options;
        options.Position(winrt::Windows::Foundation::Point{
            static_cast<float>(point.x / scale), static_cast<float>(point.y / scale) });
        SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetForegroundWindow(m_hwnd);
        m_contextMenu.ShowAt(m_anchor, options);
    }

    void MainWindow::ConfigureFlyout()
    {
        m_panelRoot = Content().as<Mux::FrameworkElement>();
        Controls::Grid anchor;
        anchor.Width(1);
        anchor.Height(1);
        Content(anchor);
        m_anchor = anchor;

        m_flyout = Controls::Flyout();
        m_flyout.ShouldConstrainToRootBounds(false);
        m_flyout.SystemBackdrop(Mux::Media::DesktopAcrylicBackdrop());
        // 关掉系统自带的打开/关闭过渡：它会和我们的缩放动画叠加，
        // 并在亚克力合成完成前露出一帧窗口默认亮底。
        try
        {
            m_flyout.AreOpenCloseAnimationsEnabled(false);
        }
        catch (...)
        {
        }
        // 第一帧就用最终底色，避免打开瞬间闪一下默认 Flyout 背景。
        try
        {
            m_flyout.FlyoutPresenterStyle(GetStyle(L"MfFlyoutPresenterStyle"));
        }
        catch (...)
        {
        }
        m_flyout.Content(m_panelRoot);
        m_flyout.Opened([this](auto const&, auto const&)
        {
            DebugLog(L"flyout opened");
            // 诊断：记录弹窗窗口在打开瞬间和 300ms 后的屏幕位置，
            // 用来判断"从上往下"是内容缩放还是窗口本身在移动。
            if (auto popup = FindFlyoutPopupWindow(); popup != nullptr)
            {
                RECT popupRect{};
                if (GetWindowRect(popup, &popupRect))
                {
                    DebugLog(L"popup rect t0=(%ld,%ld %ldx%ld)",
                        popupRect.left, popupRect.top,
                        popupRect.right - popupRect.left, popupRect.bottom - popupRect.top);
                }
                auto probe = m_dispatcher.CreateTimer();
                probe.Interval(std::chrono::milliseconds(300));
                probe.IsRepeating(false);
                probe.Tick([this, probe](auto const&, auto const&)
                {
                    probe.Stop();
                    if (auto later = FindFlyoutPopupWindow(); later != nullptr)
                    {
                        RECT laterRect{};
                        if (GetWindowRect(later, &laterRect))
                        {
                            DebugLog(L"popup rect t300=(%ld,%ld %ldx%ld)",
                                laterRect.left, laterRect.top,
                                laterRect.right - laterRect.left,
                                laterRect.bottom - laterRect.top);
                        }
                    }
                });
                probe.Start();
            }
            m_flyoutOpen = true;
            try
            {
                auto parent = Mux::Media::VisualTreeHelper::GetParent(m_panelRoot);
                while (parent != nullptr)
                {
                    if (auto presenter = parent.try_as<Controls::FlyoutPresenter>())
                    {
                        m_flyoutPresenter = presenter;
                        // 底色放在 FlyoutPresenter 上，高度动画期间内容位移时
                        // 窗口上沿不会露出一条没染色的亚克力。
                        presenter.CornerRadius(Mux::CornerRadius{ 20.0f, 20.0f, 20.0f, 20.0f });
                        presenter.BorderThickness(Mux::Thickness{ 0 });
                        presenter.Padding(Mux::Thickness{ 0 });
                        presenter.MinWidth(0);
                        presenter.MinHeight(0);
                        UpdateFlyoutTint();
                        break;
                    }
                    parent = Mux::Media::VisualTreeHelper::GetParent(parent);
                }
            }
            catch (...)
            {
            }

            // 面板打开后提前把设置页布局跑一遍，避免第一次切换时那一下掉帧。
            if (m_warmTimer == nullptr)
            {
                m_warmTimer = m_dispatcher.CreateTimer();
                m_warmTimer.Interval(std::chrono::milliseconds(80));
                m_warmTimer.IsRepeating(false);
                m_warmTimer.Tick([this](auto const&, auto const&)
                {
                    m_warmTimer.Stop();
                    WarmSettingsLayout();
                });
            }
            m_warmTimer.Stop();
            m_warmTimer.Start();
            InstallMouseHook();

            // 从托盘菜单点「设置」：此时 XamlRoot/DPI 已经正确，直接切页，
            // 不播 Shared Axis（面板整体还会做缩放入场）。
            if (m_pendingSettings)
            {
                m_pendingSettings = false;
                ShowSettingsPage(true);
            }

            PlayPanelEntrance();
            StartRingAnimation();
        });
        m_flyout.Closed([this](auto const&, auto const&) { ResetPanelAfterClose(); });

        LONG_PTR windowStyle = GetWindowLongPtrW(m_hwnd, GWL_STYLE);
        SetWindowLongPtrW(m_hwnd, GWL_STYLE, (windowStyle & ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU)) | WS_POPUP);
        LONG_PTR exStyle = GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE, (exStyle | WS_EX_TOOLWINDOW) & ~WS_EX_APPWINDOW);
        SetWindowPos(m_hwnd, HWND_BOTTOM, -32000, -32000, 1, 1,
            SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);
        ConfigureHoverFlyout();
    }

    void MainWindow::ConfigureHoverFlyout()
    {
        Controls::StackPanel content;
        content.Padding(Mux::Thickness{ 12, 10, 12, 10 });
        content.Spacing(6);
        m_hoverContent = content;

        m_hoverFlyout = Controls::Flyout();
        m_hoverFlyout.ShouldConstrainToRootBounds(false);
        m_hoverFlyout.SystemBackdrop(Mux::Media::DesktopAcrylicBackdrop());
        m_hoverFlyout.Content(content);
        m_hoverFlyout.Opened([this](auto const&, auto const&)
        {
            try
            {
                auto parent = Mux::Media::VisualTreeHelper::GetParent(m_hoverContent);
                while (parent != nullptr)
                {
                    if (auto presenter = parent.try_as<Controls::FlyoutPresenter>())
                    {
                        presenter.Background(nullptr);
                        presenter.BorderThickness(Mux::Thickness{ 0 });
                        presenter.Padding(Mux::Thickness{ 0 });
                        presenter.MinWidth(0);
                        presenter.MinHeight(0);
                        break;
                    }
                    parent = Mux::Media::VisualTreeHelper::GetParent(parent);
                }
            }
            catch (...)
            {
            }
        });
    }

    void MainWindow::UpdateHoverFlyoutContent()
    {
        if (m_hoverContent == nullptr)
        {
            return;
        }
        m_hoverContent.Children().Clear();
        for (auto const& device : SettingsStore::Instance().Ordered(m_snapshot.Devices))
        {
            Controls::Grid row;
            row.ColumnSpacing(8);
            Controls::ColumnDefinition nameColumn;
            nameColumn.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
            Controls::ColumnDefinition valueColumn;
            valueColumn.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
            row.ColumnDefinitions().Append(nameColumn);
            row.ColumnDefinitions().Append(valueColumn);

            Controls::TextBlock name;
            name.Text(winrt::hstring(device.Name));
            name.FontSize(12);
            name.Foreground(GetBrush(L"TextFillColorPrimaryBrush"));
            row.Children().Append(name);

            Controls::TextBlock percent;
            percent.Text(winrt::hstring(device.Percent >= 0
                ? std::to_wstring(device.Percent) + L"%" : L"--"));
            percent.FontSize(12);
            percent.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
            Controls::Grid::SetColumn(percent, 1);
            row.Children().Append(percent);
            m_hoverContent.Children().Append(row);
        }
    }

    void MainWindow::ShowHoverFlyout(RECT const& iconRect)
    {
        if (m_hoverFlyout == nullptr)
        {
            return;
        }
        UpdateHoverFlyoutContent();
        POINT point{ iconRect.right, iconRect.top };
        ScreenToClient(m_hwnd, &point);
        UINT dpi = TrayDpi();
        double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
        Controls::Primitives::FlyoutShowOptions options;
        options.Placement(Controls::Primitives::FlyoutPlacementMode::Top);
        options.Position(winrt::Windows::Foundation::Point{
            static_cast<float>(point.x / scale), static_cast<float>(point.y / scale) });
        try
        {
            SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            SetForegroundWindow(m_hwnd);
            m_hoverFlyout.ShowAt(m_anchor, options);
        }
        catch (...)
        {
        }
    }

    void MainWindow::HideHoverFlyout()
    {
        if (m_hoverFlyout != nullptr)
        {
            try
            {
                m_hoverFlyout.Hide();
            }
            catch (...)
            {
            }
        }
    }

    HWND MainWindow::GetWindowHandle()
    {
        if (m_hwnd == nullptr)
        {
            Mux::Window window = *this;
            window.as<IWindowNative>()->get_WindowHandle(&m_hwnd);
        }
        return m_hwnd;
    }

    void MainWindow::ConfigureWindow()
    {
        auto appWindow = AppWindow();
        auto presenter = appWindow.Presenter().as<OverlappedPresenter>();
        presenter.SetBorderAndTitleBar(false, false);
        presenter.IsResizable(false);
        presenter.IsMaximizable(false);
        presenter.IsMinimizable(false);
        presenter.IsAlwaysOnTop(true);
        appWindow.IsShownInSwitchers(false);

        LONG_PTR style = GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE, style | WS_EX_TOOLWINDOW);

        constexpr DWORD DwmWindowCornerPreference = 33;
        constexpr DWORD DwmWindowCornerRound = 2;
        DWORD corner = DwmWindowCornerRound;
        DwmSetWindowAttribute(m_hwnd, DwmWindowCornerPreference, &corner, sizeof(corner));
        constexpr DWORD DwmWindowBorderColor = 34;
        constexpr DWORD DwmColorNone = 0xFFFFFFFE;
        DWORD noBorder = DwmColorNone;
        DwmSetWindowAttribute(m_hwnd, DwmWindowBorderColor, &noBorder, sizeof(noBorder));

        HICON icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        if (icon != nullptr)
        {
            SendMessageW(m_hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
            SendMessageW(m_hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
        }

    }

    void MainWindow::CreateTray()
    {
        m_tray = std::make_unique<TrayIcon>();
        m_tray->Create([this](TrayEvent event, int iconId) { OnTrayEvent(event, iconId); });
        NotificationService::Instance().SetTray(m_tray.get());
        m_lastSettingsOrder = SettingsStore::Instance().Get().DeviceOrder;
        SettingsStore::Instance().SetOnChanged([this]
        {
            UpdateTrayIcons();
            // 只有设备顺序真的变了才重建卡片；单纯改托盘样式/多图标开关
            // 不需要把整页 XAML 重新造一遍。
            auto order = SettingsStore::Instance().Get().DeviceOrder;
            if (order != m_lastSettingsOrder)
            {
                m_lastSettingsOrder = std::move(order);
                if (m_settingsOpen)
                {
                    // 设置页在前台时先不重建被遮住的设备页，返回时再一次性重建。
                    m_orderRebuildPending = true;
                }
                else
                {
                    RebuildDeviceCards();
                }
            }
            if (m_visible)
            {
                ResizeToContent();
                PositionNearTray();
            }
        });
        UpdateTrayIcons();
    }

    void MainWindow::StartTimers()
    {
        CreateInputSink();

        m_inputTimer = m_dispatcher.CreateTimer();
        m_inputTimer.Interval(std::chrono::seconds(1));
        m_inputTimer.Tick([this](auto const&, auto const&) { TickInputPolling(); });
        m_inputTimer.Start();
    }

    void MainWindow::CreateInputSink()
    {
        if (m_inputSink != nullptr)
        {
            return;
        }

        HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = &MainWindow::InputSinkProc;
        windowClass.hInstance = instance;
        windowClass.lpszClassName = L"MFB_RawInputSink";
        RegisterClassExW(&windowClass);

        m_inputSink = CreateWindowExW(0, L"MFB_RawInputSink", L"", WS_POPUP,
            0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
        if (m_inputSink == nullptr)
        {
            return;
        }

        RAWINPUTDEVICE devices[2]{};
        devices[0].usUsagePage = 0x01;
        devices[0].usUsage = 0x06; // 键盘
        devices[0].dwFlags = RIDEV_INPUTSINK;
        devices[0].hwndTarget = m_inputSink;
        devices[1].usUsagePage = 0x01;
        devices[1].usUsage = 0x02; // 鼠标
        devices[1].dwFlags = RIDEV_INPUTSINK;
        devices[1].hwndTarget = m_inputSink;
        BOOL registered = RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE));
        DebugLog(L"raw input sink hwnd=%p registered=%d", m_inputSink, registered);
    }

    void MainWindow::StopInputSink()
    {
        if (m_inputSink != nullptr)
        {
            DestroyWindow(m_inputSink);
            m_inputSink = nullptr;
        }
    }

    LRESULT CALLBACK MainWindow::InputSinkProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
    {
        if (message == WM_INPUT && s_instance != nullptr)
        {
            RAWINPUT input{};
            UINT size = sizeof(input);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT,
                &input, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1))
            {
                uint64_t now = GetTickCount64();
                static bool loggedKeyboard = false;
                static bool loggedMouse = false;
                if (input.header.dwType == RIM_TYPEKEYBOARD)
                {
                    s_instance->m_lastKeyboardInput.store(now);
                    if (!loggedKeyboard)
                    {
                        loggedKeyboard = true;
                        DebugLog(L"raw input keyboard first");
                    }
                }
                else if (input.header.dwType == RIM_TYPEMOUSE)
                {
                    s_instance->m_lastMouseInput.store(now);
                    if (!loggedMouse)
                    {
                        loggedMouse = true;
                        DebugLog(L"raw input mouse first");
                    }
                }
            }
        }

        return DefWindowProcW(hwnd, message, wparam, lparam);
    }

    bool MainWindow::InputKindActive(std::wstring const& kind, uint64_t now) const
    {
        const bool keyboard = kind == L"keyboard";
        uint64_t last = keyboard ? m_lastKeyboardInput.load() : m_lastMouseInput.load();
        if (last != 0 && now >= last && now - last <= 60000)
        {
            return true;
        }

        // 手动刷新会主动查询并可能唤醒设备；给一个短暂宽限期，
        // 让引擎返回的“已连接”不会被 60 秒无输入规则立刻覆盖。
        uint64_t grace = keyboard ? m_keyboardGraceUntil : m_mouseGraceUntil;
        return grace != 0 && now <= grace;
    }

    void MainWindow::MarkManualRefresh()
    {
        const uint64_t now = GetTickCount64();
        DebugLog(L"manual refresh grace start");
        // 查询本身可能持续十几秒，宽限 90 秒足够覆盖查询 + 设备唤醒。
        m_keyboardGraceUntil = now + 90000;
        m_mouseGraceUntil = now + 90000;

        // 设备可能被第一次查询唤醒、但来不及在那一轮回应；5 秒后补查一次。
        auto retry = m_dispatcher.CreateTimer();
        retry.Interval(std::chrono::seconds(5));
        retry.IsRepeating(false);
        retry.Tick([this, retry](auto const&, auto const&)
        {
            retry.Stop();
            if (m_engine)
            {
                m_engine->RequestPoll(true);
            }
        });
        retry.Start();
    }

    void MainWindow::ApplyInputInactivity(Models::Snapshot& snapshot)
    {
        uint64_t now = GetTickCount64();
        for (auto& device : snapshot.Devices)
        {
            if ((device.Kind == L"keyboard" || device.Kind == L"mouse") &&
                !InputKindActive(device.Kind, now) &&
                !(device.ChargingKnown && device.Charging))
            {
                // 充电中的设备即使没有输入也保持在线，让后台心跳继续追踪电量。
                if (device.Online)
                {
                    DebugLog(L"input inactivity offline %s", device.Name.c_str());
                }
                device.Online = false;
                device.ConnectionState = L"disconnected";
            }
            else if (device.Kind == L"headset" && !HeadsetAudioActive(now) &&
                !((device.Fresh || device.MeasurementState == L"current") &&
                  device.ChargingKnown && device.Charging))
            {
                // 充电中的耳机不因没有音频而判离线：充电提示需要它保持在线，
                // 否则刚插上充电器的那次查询结果会被立刻覆盖成 disconnected。
                if (device.Online)
                {
                    DebugLog(L"headset audio inactivity offline %s", device.Name.c_str());
                }
                device.Online = false;
                device.ConnectionState = L"disconnected";
            }
        }
    }

    void MainWindow::PollKindDevices(std::wstring const& kind, uint64_t now)
    {
        if (!m_engine)
        {
            return;
        }

        for (auto const& device : m_snapshot.Devices)
        {
            if (device.Kind == kind && !device.Id.empty())
            {
                m_engine->RequestPollDevice(device.Id);
            }
        }

        if (kind == L"keyboard")
        {
            m_lastKeyboardPoll = now;
        }
        else
        {
            m_lastMousePoll = now;
        }
    }

    bool MainWindow::HeadsetAudioActive(uint64_t now) const
    {
        return m_lastHeadsetAudioActivity != 0 &&
            now >= m_lastHeadsetAudioActivity &&
            now - m_lastHeadsetAudioActivity <= 60000;
    }

    bool MainWindow::IsHeadsetAudioEndpoint() const
    {
        if (m_audioFormFactor == static_cast<uint32_t>(Headphones) ||
            m_audioFormFactor == static_cast<uint32_t>(Headset))
        {
            return true;
        }

        if (m_audioEndpointName.empty())
        {
            return false;
        }

        // 部分 2.4G 接收器会枚举成 Speakers，用电池设备名匹配端点 friendly name。
        for (auto const& device : m_snapshot.Devices)
        {
            if (device.Kind != L"headset" || device.Name.empty())
            {
                continue;
            }

            if (ContainsIgnoreCase(m_audioEndpointName, device.Name))
            {
                return true;
            }

            // 端点名通常省略品牌前缀（Sony INZONE H9 II → INZONE H9 II - Game），
            // 去掉设备名第一个词再匹配一次。
            size_t space = device.Name.find(L' ');
            if (space != std::wstring::npos && space + 1 < device.Name.size())
            {
                std::wstring tail = device.Name.substr(space + 1);
                if (tail.size() >= 4 && ContainsIgnoreCase(m_audioEndpointName, tail))
                {
                    return true;
                }
            }
        }

        return ContainsIgnoreCase(m_audioEndpointName, L"headphone") ||
            ContainsIgnoreCase(m_audioEndpointName, L"headset") ||
            ContainsIgnoreCase(m_audioEndpointName, L"earbud") ||
            ContainsIgnoreCase(m_audioEndpointName, L"airpods");
    }

    void MainWindow::RefreshHeadsetAudioMeter(uint64_t now, bool force)
    {
        bool refresh = force || m_audioMeter == nullptr ||
            m_audioMeterRefreshTick == 0 || now - m_audioMeterRefreshTick >= 5000;
        if (refresh)
        {
            m_audioMeterRefreshTick = now;
            m_audioMeter = nullptr;
            m_audioEndpoint = nullptr;
            m_audioEndpointName.clear();
            m_audioFormFactor = 0;

            if (!m_audioEnumerator)
            {
                if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                    CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                    m_audioEnumerator.put_void())))
                {
                    m_audioEnumerator = nullptr;
                }
            }

            if (m_audioEnumerator &&
                SUCCEEDED(m_audioEnumerator->GetDefaultAudioEndpoint(
                    eRender, eMultimedia, m_audioEndpoint.put())))
            {
                winrt::com_ptr<IPropertyStore> store;
                if (SUCCEEDED(m_audioEndpoint->OpenPropertyStore(STGM_READ, store.put())))
                {
                    PROPVARIANT value;
                    PropVariantInit(&value);
                    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) &&
                        value.vt == VT_LPWSTR)
                    {
                        m_audioEndpointName = value.pwszVal;
                    }
                    PropVariantClear(&value);

                    PropVariantInit(&value);
                    if (SUCCEEDED(store->GetValue(kAudioEndpointFormFactorKey, &value)) &&
                        value.vt == VT_UI4)
                    {
                        m_audioFormFactor = value.ulVal;
                    }
                    PropVariantClear(&value);
                }

                if (FAILED(m_audioEndpoint->Activate(__uuidof(IAudioMeterInformation),
                    CLSCTX_ALL, nullptr, m_audioMeter.put_void())))
                {
                    m_audioMeter = nullptr;
                }
            }

            static std::wstring lastLoggedName;
            static uint32_t lastLoggedForm = 0;
            if (m_audioEndpointName != lastLoggedName ||
                m_audioFormFactor != lastLoggedForm)
            {
                DebugLog(L"headset audio endpoint name=%s form=%u",
                    m_audioEndpointName.c_str(), m_audioFormFactor);
                lastLoggedName = m_audioEndpointName;
                lastLoggedForm = m_audioFormFactor;
            }
        }

        // 音频端点切换/插拔只触发一次查询，不按时间轮询。
        if (!m_lastEndpointForPoll.empty() &&
            (m_audioEndpointName != m_lastEndpointForPoll ||
             m_audioFormFactor != m_lastFormForPoll))
        {
            m_headsetOneShotPoll = true;
            DebugLog(L"headset audio endpoint changed; one-shot poll");
        }
        m_lastEndpointForPoll = m_audioEndpointName;
        m_lastFormForPoll = m_audioFormFactor;

        bool active = false;
        if (m_audioMeter)
        {
            float peak = 0.0f;
            if (SUCCEEDED(m_audioMeter->GetPeakValue(&peak)) &&
                peak > 0.0005f && IsHeadsetAudioEndpoint())
            {
                active = true;
                m_lastHeadsetAudioActivity = now;
            }
        }

        if (active && !m_headsetAudioActive)
        {
            m_forceHeadsetPoll = true;
            DebugLog(L"headset audio active endpoint=%s", m_audioEndpointName.c_str());
        }
        else if (!active && m_headsetAudioActive)
        {
            // 刚停止出声时耳机通常还醒着，3 秒后补一次查询；之后不再轮询。
            m_headsetSilencePollAt = now + 3000;
            DebugLog(L"headset audio silence endpoint=%s", m_audioEndpointName.c_str());
        }

        m_headsetAudioActive = active;
    }

    void MainWindow::PollHeadsets(uint64_t now)
    {
        if (!m_engine)
        {
            return;
        }

        // 用户明确要求：没有音频输出时不要唤醒耳机。充电提示依赖有音频时的
        // 1 分钟轮询，或插线触发的 USB/音频设备变化一次性查询；不做后台定时唤醒。
        if (!HeadsetAudioActive(now))
        {
            return;
        }

        if (m_forceHeadsetPoll)
        {
            m_forceHeadsetPoll = false;
            for (auto const& device : m_snapshot.Devices)
            {
                if (device.Kind == L"headset" && !device.Id.empty())
                {
                    m_engine->RequestPollDevice(device.Id);
                    m_lastHeadsetsPoll[device.Id] = now;
                }
            }
            DebugLog(L"headset audio resume poll");
        }

        for (auto const& device : m_snapshot.Devices)
        {
            if (device.Kind != L"headset" || device.Id.empty())
            {
                continue;
            }

            auto found = m_lastHeadsetsPoll.find(device.Id);
            if (found == m_lastHeadsetsPoll.end())
            {
                // 保留缓存显示，首次自动轮询推迟一个周期，避免启动即叫醒耳机。
                m_lastHeadsetsPoll[device.Id] = now;
                continue;
            }

            // 有音频时 1 分钟；充电中 5 分钟，减少重复查询。
            uint64_t interval = 60000;
            if (device.ChargingKnown && device.Charging)
            {
                interval = 300000;
            }
            if (now >= found->second && now - found->second >= interval)
            {
                m_engine->RequestPollDevice(device.Id);
                found->second = now;
            }
        }
    }

    void MainWindow::PollChargingDevices(uint64_t now)
    {
        if (!m_engine)
        {
            return;
        }
        // 充电中的键鼠即使停止输入也每 5 分钟补查一次：否则底座上充了几小时，
        // 下次唤醒时电量会从旧值直接跳到 100，看起来像是“一放上去就满电”。
        for (auto const& device : m_snapshot.Devices)
        {
            if (device.Id.empty() || !device.Online)
            {
                continue;
            }
            if (device.Kind != L"mouse" && device.Kind != L"keyboard")
            {
                continue;
            }
            if (!(device.ChargingKnown && device.Charging))
            {
                continue;
            }
            auto found = m_lastChargingPolls.find(device.Id);
            if (found == m_lastChargingPolls.end())
            {
                m_lastChargingPolls[device.Id] = now;
                continue;
            }
            if (now >= found->second && now - found->second >= 300000)
            {
                m_engine->RequestPollDevice(device.Id);
                found->second = now;
            }
        }
    }

    void MainWindow::TickInputPolling()
    {
        const uint64_t now = GetTickCount64();
        RefreshHeadsetAudioMeter(now, false);

        // 事件/静音后的一次性耳机查询：只在事件发生时查，不形成定时轮询。
        if (m_engine && (m_headsetOneShotPoll ||
            (m_headsetSilencePollAt != 0 && now >= m_headsetSilencePollAt)))
        {
            bool fromSilence = m_headsetSilencePollAt != 0 && now >= m_headsetSilencePollAt;
            m_headsetOneShotPoll = false;
            m_headsetSilencePollAt = 0;
            DebugLog(fromSilence ? L"headset silence one-shot poll"
                                 : L"headset event one-shot poll");
            for (auto const& device : m_snapshot.Devices)
            {
                if (device.Kind == L"headset" && !device.Id.empty())
                {
                    m_engine->RequestPollDevice(device.Id);
                    m_lastHeadsetsPoll[device.Id] = now;
                }
            }
        }

        if (m_engine)
        {
            auto const pollIfActive = [&](std::wstring const& kind, uint64_t lastInput, uint64_t& lastPoll,
                uint64_t& polledInput)
            {
                if (lastInput == 0 || now < lastInput)
                {
                    return;
                }
                // 同一段输入只查一次；新的按键/移动才重新触发。
                if (lastInput <= polledInput)
                {
                    return;
                }
                if (now - lastInput > 60000)
                {
                    return;
                }

                bool known = false;
                bool hasOffline = false;
                for (auto const& device : m_snapshot.Devices)
                {
                    if (device.Kind == kind)
                    {
                        known = true;
                        if (!device.Online)
                        {
                            hasOffline = true;
                        }
                    }
                }

                if (!known)
                {
                    // 首次运行或历史为空时没有设备 ID，只能做一次全量发现；
                    // 限制为每分钟最多一次，避免频繁扫描。
                    if (m_lastFallbackDiscovery == 0 || now - m_lastFallbackDiscovery >= 60000)
                    {
                        m_lastFallbackDiscovery = now;
                        m_engine->RequestPoll(false);
                    }
                    polledInput = lastInput;
                    return;
                }

                // 在线设备保持低干扰：等输入停 1 秒、最多 20 秒查一次。
                // 有设备显示未连接时加快恢复：连续输入也允许每 3 秒补查一次，
                // 不再等用户停下来，这样移动鼠标几秒内就能回到已连接。
                const uint64_t quietMs = hasOffline ? 0 : 1000;
                const uint64_t interval = hasOffline ? 3000 : 20000;
                if (now - lastInput < quietMs)
                {
                    return;
                }
                if (lastPoll != 0 && now >= lastPoll && now - lastPoll < interval)
                {
                    return;
                }

                PollKindDevices(kind, now);
                polledInput = lastInput;
            };

            pollIfActive(L"keyboard", m_lastKeyboardInput.load(), m_lastKeyboardPoll,
                m_lastKeyboardPolledInput);
            pollIfActive(L"mouse", m_lastMouseInput.load(), m_lastMousePoll,
                m_lastMousePolledInput);
        }

        // 面板收起时也要更新：60 秒无输入/无耳机音频输出时本地标记未连接，
        // 让托盘 tooltip 和隐藏的设备卡保持一致。
        Models::Snapshot view = m_snapshot;
        ApplyInputInactivity(view);
        ApplySnapshot(view);

        PollHeadsets(now);
        PollChargingDevices(now);
    }

    MainWindow* MainWindow::s_instance = nullptr;

    LRESULT CALLBACK MainWindow::MouseHookProc(int code, WPARAM wparam, LPARAM lparam)
    {
        // 只记录面板在鼠标按下这一刻是否还开着。托盘点击的按下会让 Flyout
        // 先 light-dismiss，等到鼠标抬起触发托盘回调时窗口状态已经变了。
        if (code == HC_ACTION && s_instance != nullptr && wparam == WM_LBUTTONUP &&
            s_instance->m_deviceFocus >= 0 &&
            s_instance->m_deviceFocusSettled)
        {
            POINT cursor{};
            GetCursorPos(&cursor);
            int idx = s_instance->DeviceIndexAtScreen(cursor);
            if (idx >= 0 &&
                idx < static_cast<int>(s_instance->m_deviceLiquidItems.size()))
            {
                std::wstring id = s_instance->m_deviceLiquidItems[idx].Id;
                if (!id.empty())
                {
                    s_instance->m_dispatcher.TryEnqueue(
                        [s = s_instance, id] { s->ShowDeviceDetail(id); });
                }
            }
        }
        if (code == HC_ACTION && s_instance != nullptr &&
            (wparam == WM_LBUTTONDOWN || wparam == WM_RBUTTONDOWN || wparam == WM_MBUTTONDOWN))
        {
            // 低级别鼠标钩子是全局的，别在每次按下时枚举整棵窗口树。
            // 平时直接用缓存的面板 HWND，只有缓存还没建立时才枚举一次。
            bool open = false;
            HWND popup = s_instance->m_popupHwnd;
            if (popup != nullptr && IsWindow(popup))
            {
                open = IsWindowVisible(popup) != FALSE;
            }
            else
            {
                try
                {
                    popup = s_instance->FindFlyoutPopupWindow();
                    if (popup != nullptr)
                    {
                        s_instance->m_popupHwnd = popup;
                        open = true;
                    }
                }
                catch (...)
                {
                }
            }
            s_instance->m_openAtMouseDown = open;
            s_instance->m_mouseDownTick = GetTickCount64();
        }
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    void MainWindow::InstallMouseHook()
    {
        if (m_mouseHook == nullptr)
        {
            m_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, &MainWindow::MouseHookProc, GetModuleHandleW(nullptr), 0);
        }
    }

    void MainWindow::UninstallMouseHook()
    {
        if (m_mouseHook != nullptr)
        {
            UnhookWindowsHookEx(m_mouseHook);
            m_mouseHook = nullptr;
        }
    }

    void MainWindow::OnTrayEvent(TrayEvent event, int iconId)
    {
        if (iconId != 0)
        {
            m_lastTrayIconId = iconId;
        }
        if (event == TrayEvent::HoverEnter || event == TrayEvent::HoverLeave)
        {
            return;
        }
        if (event == TrayEvent::LeftClick)
        {
            HideHoverFlyout();
            uint64_t now = GetTickCount64();
            if (now - m_lastTrayClick < 250)
            {
                return;
            }
            m_lastTrayClick = now;
            bool visible = false;
            try
            {
                visible = FindFlyoutPopupWindow() != nullptr;
            }
            catch (...)
            {
            }
            // 托盘点击的按下阶段会先让 Flyout light-dismiss 掉。等鼠标抬起触发托盘
            // 回调时，窗口已经不可见，不能误判成“本来就是关着的”又去打开。
            const bool recentClose = m_lastFlyoutClosedTick != 0 &&
                now - m_lastFlyoutClosedTick < 350;
            if (!visible && m_flyoutOpen && !recentClose)
            {
                // Closed 事件可能没触发，缓存还停在打开状态。以窗口实际可见性为准复位。
                ResetPanelAfterClose();
            }
            bool wasOpen = visible || recentClose;
            if (m_mouseDownTick != 0 && now - m_mouseDownTick <= 500)
            {
                wasOpen = m_openAtMouseDown;
                m_mouseDownTick = 0;
                m_openAtMouseDown = false;
            }
            DebugLog(L"left click iconId=%d last=%d cachedOpen=%d wasOpen=%d visible=%d",
                iconId, m_lastTrayIconId, m_flyoutOpen ? 1 : 0, wasOpen ? 1 : 0, m_visible ? 1 : 0);
            m_dispatcher.TryEnqueue([this, wasOpen]
            {
                if (wasOpen)
                {
                    CloseComboDropDowns();
                    HidePopup();
                }
                else
                {
                    ShowPopup();
                }
            });
        }
        else if (event == TrayEvent::RightClick)
        {
            // WM_RBUTTONUP 和 WM_CONTEXTMENU 有可能各来一条，去重。
            uint64_t now = GetTickCount64();
            if (now - m_lastTrayRightClick < 250)
            {
                return;
            }
            m_lastTrayRightClick = now;

            POINT cursor{};
            if (m_tray == nullptr || !m_tray->LastClickPoint(cursor))
            {
                GetCursorPos(&cursor);
            }
            // 托盘回调是在 tray 窗口的过程里执行的，explorer 还在等它返回。
            // 把 XAML 建菜单的动作挪到消息队列后面，别卡住 Shell。
            m_dispatcher.TryEnqueue([this, cursor] { ShowTrayMenuAt(cursor); });
        }
        else if (event == TrayEvent::DeviceChange)
        {
            // 只在 USB/音频设备增删时各设备查一次；空闲时不做时间轮询，
            // 避免为了充电提示每 5 分钟唤醒耳机。插线是否触发系统事件由硬件决定。
            uint64_t now = GetTickCount64();
            if (m_lastDeviceChangePoll != 0 && now - m_lastDeviceChangePoll < 3000)
            {
                return;
            }
            m_lastDeviceChangePoll = now;
            m_dispatcher.TryEnqueue([this]
            {
                if (m_engine == nullptr)
                {
                    return;
                }
                DebugLog(L"device change poll");
                for (auto const& device : m_snapshot.Devices)
                {
                    if (!device.Id.empty())
                    {
                        m_engine->RequestPollDevice(device.Id);
                    }
                }
            });
        }
        else if (event == TrayEvent::Show)
        {
            ShowPopup();
        }
    }

    void MainWindow::UpdateSystemBattery()
    {
        SYSTEM_POWER_STATUS status{};
        if (!GetSystemPowerStatus(&status) || status.BatteryLifePercent == 255)
        {
            m_pcPercent = -1;
            m_pcCharging = false;
            PcBatteryPanel().Visibility(Mux::Visibility::Collapsed);
            return;
        }
        m_pcPercent = static_cast<int>(status.BatteryLifePercent);
        m_pcCharging = (status.BatteryFlag & 8) != 0;
        PcBatteryPanel().Visibility(Mux::Visibility::Visible);
        PcBatteryText().Text(winrt::hstring(std::to_wstring(m_pcPercent)));
        auto const& scheme = Material::Current(IsDarkTheme());
        auto color = m_pcPercent <= 20 ? scheme.Error
            : m_pcPercent <= 50 ? scheme.Tertiary
            : scheme.Primary;
        auto brush = SolidColorBrush(ToUiColor(color));
        PcBatteryIcon().Foreground(brush);
        PcBatteryText().Foreground(brush);
    }

    void MainWindow::UpdateTrayIcons()
    {
        if (!m_tray)
        {
            return;
        }

        auto const& settings = SettingsStore::Instance().Get();
        auto devices = SettingsStore::Instance().Ordered(m_snapshot.Devices);

        std::vector<Models::DeviceInfo const*> desired;
        if (settings.MultiTray)
        {
            for (auto const& device : devices)
            {
                if (SettingsStore::Instance().IsTrayDeviceEnabled(device.Id))
                {
                    desired.push_back(&device);
                }
            }
            if (desired.empty())
            {
                for (auto const& device : devices)
                {
                    desired.push_back(&device);
                }
            }
            if (desired.size() > 4)
            {
                desired.resize(4);
            }
        }
        else
        {
            Models::DeviceInfo const* selected = nullptr;
            if (settings.TraySource == L"fixed")
            {
                for (auto const& device : devices)
                {
                    if (device.Id == settings.TrayDeviceId)
                    {
                        selected = &device;
                        break;
                    }
                }
            }
            else if (settings.TraySource == L"lowest")
            {
                // 睡眠/离线的设备仍保留着上次电量（引擎最多保留 5 分钟），
                // 这里不能按 online 过滤：否则键盘一睡着就只剩鼠标可选，
                // 明明键盘电量更低，托盘却一直显示鼠标。
                for (auto const& device : devices)
                {
                    if (device.Percent < 0)
                    {
                        continue;
                    }
                    if (selected == nullptr || device.Percent < selected->Percent ||
                        (device.Percent == selected->Percent && device.Online && !selected->Online))
                    {
                        selected = &device;
                    }
                }
            }
            else if (settings.TraySource == L"mouse")
            {
                for (auto const& device : devices)
                {
                    if (device.Kind == L"mouse" && device.Online)
                    {
                        selected = &device;
                        break;
                    }
                }
                if (selected == nullptr)
                {
                    for (auto const& device : devices)
                    {
                        if (device.Kind == L"mouse")
                        {
                            selected = &device;
                            break;
                        }
                    }
                }
            }
            if (selected == nullptr)
            {
                for (auto const& device : devices)
                {
                    if (device.Online && device.Percent >= 0)
                    {
                        selected = &device;
                        break;
                    }
                }
            }
            if (selected == nullptr && !devices.empty())
            {
                selected = &devices.front();
            }
            if (selected != nullptr)
            {
                desired.push_back(selected);
            }
        }

        std::wstring aggregatedTip;
        if (m_pcPercent >= 0)
        {
            aggregatedTip = L"本机 " + std::to_wstring(m_pcPercent) + L"%";
            if (m_pcCharging)
            {
                aggregatedTip += L" 充电中";
            }
        }
        for (auto const& device : devices)
        {
            if (!aggregatedTip.empty())
            {
                aggregatedTip += L"\n";
            }
            if (!device.Online)
            {
                aggregatedTip += device.Name +
                    (device.Percent >= 0 ? L" 睡眠或关闭" : L" 未连接");
            }
            else
            {
                aggregatedTip += device.Name + L" " +
                    (device.Percent >= 0 ? std::to_wstring(device.Percent) + L"%" : L"--");
            }
        }
        if (aggregatedTip.empty())
        {
            aggregatedTip = L"Watt Hub";
        }
        if (aggregatedTip.size() > 120)
        {
            aggregatedTip = aggregatedTip.substr(0, 119) + L"…";
        }

        const size_t count = std::max<size_t>(1, desired.size());
        if (m_trayIconIds.size() != count)
        {
            // 多图标增删后 Shell 可能不再把点击回调发给剩下的图标。
            // 数量变化时整套删掉重新添加，拿到全新的图标注册。
            for (int id : m_trayIconIds)
            {
                m_tray->RemoveIcon(id);
            }
            for (HICON icon : m_trayIconHandles)
            {
                if (icon != nullptr)
                {
                    DestroyIcon(icon);
                }
            }
            m_trayIconIds.clear();
            m_trayIconHandles.clear();
            m_trayIconSignatures.clear();
            m_lastTrayIconId = 0;
        }
        while (m_trayIconIds.size() > count)
        {
            m_tray->RemoveIcon(m_trayIconIds.back());
            m_trayIconIds.pop_back();
            if (!m_trayIconHandles.empty())
            {
                DestroyIcon(m_trayIconHandles.back());
                m_trayIconHandles.pop_back();
            }
        }

        for (size_t index = 0; index < count; ++index)
        {
            std::wstring kind;
            int percent = -1;
            bool approximate = false;
            bool charging = false;
            std::wstring tip = L"Watt Hub";
            if (index < desired.size())
            {
                auto const& device = *desired[index];
                kind = device.Kind;
                percent = device.Percent;
                approximate = device.Approximate;
                charging = device.ChargingKnown && device.Charging;
                if (device.Online)
                {
                    tip = device.Name + (percent >= 0
                        ? L" " + std::to_wstring(percent) + L"%" : L"");
                    if (percent >= 0)
                    {
                        auto estimate = EstimateTextFor(device);
                        if (!estimate.empty())
                        {
                            tip += L" · 预计 " + estimate;
                        }
                    }
                }
                else
                {
                    tip = device.Name +
                        (percent >= 0 ? L" 睡眠或关闭" : L" 未连接");
                }
            }
            // 多图标各显示自己的设备；只有单图标/无设备时才用汇总提示。
            if (count <= 1)
            {
                tip = aggregatedTip;
            }

            // 内容没变就不要重绘图标、也不要再走一次 Shell IPC。
            // 主题色也算内容：换了壁纸/强调色，颜色变了就必须重绘。
            SetTrayDarkMode(IsDarkTheme() ? 1 : 0);
            bool lightTheme = !IsDarkTheme();
            auto const& themeScheme = ::MyFinderBattery::Material::Current(!lightTheme);
            wchar_t themeToken[40]{};
            swprintf_s(themeToken, L"|%02X%02X%02X%02X%02X%02X%02X",
                themeScheme.Primary.R, themeScheme.Primary.G, themeScheme.Primary.B,
                themeScheme.Tertiary.R, themeScheme.Tertiary.G, themeScheme.Tertiary.B,
                themeScheme.Error.R);
            std::wstring signature = settings.TrayIconStyle + L"|" + settings.ProgressStyle +
                L"|" + kind + L"|" +
                std::to_wstring(percent) + (approximate ? L"|a" : L"|") +
                (charging ? L"|c" : L"|") + (lightTheme ? L"|L|" : L"|D|") +
                themeToken + tip;
            if (index < m_trayIconSignatures.size() &&
                m_trayIconSignatures[index] == signature)
            {
                continue;
            }

            HICON icon = settings.TrayIconStyle == L"device"
                ? RenderTrayDeviceIcon(kind, percent, charging)
                : RenderTrayNumberIcon(percent, approximate, charging, IsWavyProgress());
            if (icon == nullptr)
            {
                continue;
            }
            if (index < m_trayIconIds.size())
            {
                if (m_trayIconSignatures.size() <= index)
                {
                    m_trayIconSignatures.resize(index + 1);
                }
                m_trayIconSignatures[index] = signature;
                m_tray->UpdateIcon(m_trayIconIds[index], icon, tip);
                if (index < m_trayIconHandles.size() && m_trayIconHandles[index] != nullptr)
                {
                    DestroyIcon(m_trayIconHandles[index]);
                }
                if (m_trayIconHandles.size() <= index)
                {
                    m_trayIconHandles.resize(index + 1, nullptr);
                }
                m_trayIconHandles[index] = icon;
            }
            else
            {
                int id = m_tray->AddIcon(icon, tip);
                if (id != 0)
                {
                    m_trayIconIds.push_back(id);
                    m_trayIconHandles.push_back(icon);
                    if (m_trayIconSignatures.size() <= index)
                    {
                        m_trayIconSignatures.resize(index + 1);
                    }
                    m_trayIconSignatures[index] = signature;
                }
                else
                {
                    DestroyIcon(icon);
                }
            }
        }

        if (m_trayIconSignatures.size() > m_trayIconIds.size())
        {
            m_trayIconSignatures.resize(m_trayIconIds.size());
        }

        if (m_lastTrayIconId == 0 ||
            std::find(m_trayIconIds.begin(), m_trayIconIds.end(), m_lastTrayIconId) == m_trayIconIds.end())
        {
            m_lastTrayIconId = m_tray->FirstIconId();
        }
    }

    Mux::Media::Brush MainWindow::ThemeCardBrush()
    {
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);
        Material::Rgba tint = scheme.SurfaceContainerHigh;
        double mix = dark ? 0.10 : 0.07;
        tint.R = static_cast<uint8_t>(tint.R * (1.0 - mix) + scheme.Primary.R * mix);
        tint.G = static_cast<uint8_t>(tint.G * (1.0 - mix) + scheme.Primary.G * mix);
        tint.B = static_cast<uint8_t>(tint.B * (1.0 - mix) + scheme.Primary.B * mix);
        tint.A = 255;
        return SolidColorBrush(ToUiColor(tint));
    }

    Mux::Media::Brush MainWindow::DimCardBrush()
    {
        // 离线卡片用不透明的更暗底色，不能靠整体 Opacity，
        // 否则卡片会透出亚克力，层级和文字对比度都会乱。
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);
        Material::Rgba tint = scheme.SurfaceContainerHigh;
        double mix = dark ? 0.10 : 0.07;
        tint.R = static_cast<uint8_t>(tint.R * (1.0 - mix) + scheme.Primary.R * mix);
        tint.G = static_cast<uint8_t>(tint.G * (1.0 - mix) + scheme.Primary.G * mix);
        tint.B = static_cast<uint8_t>(tint.B * (1.0 - mix) + scheme.Primary.B * mix);
        double factor = dark ? 0.60 : 0.86;
        tint.R = static_cast<uint8_t>(tint.R * factor);
        tint.G = static_cast<uint8_t>(tint.G * factor);
        tint.B = static_cast<uint8_t>(tint.B * factor);
        tint.A = 255;
        return SolidColorBrush(ToUiColor(tint));
    }

    void MainWindow::UpdateSettingsCardTints()
    {
        auto content = SpSettingsContent();
        if (content == nullptr)
        {
            return;
        }
        for (auto const& child : content.Children())
        {
            if (auto card = child.try_as<Controls::Border>())
            {
                card.Background(ThemeCardBrush());
            }
        }
    }

    void MainWindow::RebuildSettingsPage()
    {
        bool previous = m_settingsLoading;
        m_settingsLoading = true;
        ResetNotifyChipRow();
        UpdateLayoutButtons(false);
        UpdateMultiTrayVisuals(SettingsStore::Instance().Get().MultiTray, false);
        UpdateProgressButtons(false);
        RebuildSettingsTrayOptions();
        RebuildSettingsDeviceList();
        RebuildSettingsDpiSection();
        RebuildAccentSection();
        UpdateDarkModeVisuals(false);
        UpdateNotificationSettings(false);
        UpdateStaticTextColors();

        // 设置卡片按组处理：外缘大圆角，组内相邻边小圆角。
        auto cards = SpSettingsContent().Children();
        const uint32_t cardCount = cards.Size();
        for (uint32_t index = 0; index < cardCount; ++index)
        {
            auto card = cards.GetAt(index).try_as<Controls::Border>();
            if (card == nullptr)
            {
                continue;
            }
            Mux::CornerRadius corners{ 8, 8, 8, 8 };
            if (cardCount == 1)
            {
                corners = Mux::CornerRadius{ 20, 20, 20, 20 };
            }
            else if (index == 0)
            {
                corners = Mux::CornerRadius{ 20, 20, 8, 8 };
            }
            else if (index + 1 == cardCount)
            {
                corners = Mux::CornerRadius{ 8, 8, 20, 20 };
            }
            card.CornerRadius(corners);
        }
        UpdateSettingsCardTints();
        m_settingsLoading = previous;
    }

    bool MainWindow::IsWavyProgress() const
    {
        return SettingsStore::Instance().Get().ProgressStyle != L"circle";
    }

    double MainWindow::SegmentPillRadius(Controls::Button const& button) const
    {
        double height = button.ActualHeight();
        return height > 8.0 ? height / 2.0 : 17.0;
    }

    void MainWindow::AnimateSegmentShape(Controls::Button const& first,
        Controls::Button const& second, double firstRadius, double secondRadius, bool animate)
    {
        if (first == nullptr || second == nullptr)
        {
            return;
        }
        auto setRadius = [](Controls::Button const& button, double radius)
        {
            if (button == nullptr)
            {
                return;
            }
            button.CornerRadius(Mux::CornerRadius{
                static_cast<float>(radius), static_cast<float>(radius),
                static_cast<float>(radius), static_cast<float>(radius) });
        };
        if (!animate || !MotionEnabled())
        {
            StopSegmentMorphRendering();
            // 如果另一组正在 morph，先把它们补到目标值，避免停在中间圆角。
            setRadius(m_segmentMorphFirst, m_segmentMorphToFirst);
            setRadius(m_segmentMorphSecond, m_segmentMorphToSecond);
            setRadius(first, firstRadius);
            setRadius(second, secondRadius);
            return;
        }

        // 两次点击可能在 240ms 内落到不同分组上；先把上一组直接补完，
        // 否则共享状态被覆盖后旧的那一组会永久停在中间圆角。
        if (m_segmentMorphHooked &&
            (m_segmentMorphFirst != nullptr || m_segmentMorphSecond != nullptr))
        {
            StopSegmentMorphRendering();
            setRadius(m_segmentMorphFirst, m_segmentMorphToFirst);
            setRadius(m_segmentMorphSecond, m_segmentMorphToSecond);
        }

        m_segmentMorphFirst = first;
        m_segmentMorphSecond = second;
        m_segmentMorphFromFirst = first.CornerRadius().TopLeft;
        m_segmentMorphFromSecond = second.CornerRadius().TopLeft;
        m_segmentMorphToFirst = firstRadius;
        m_segmentMorphToSecond = secondRadius;
        StartSegmentMorphRendering();
    }

    void MainWindow::StartSegmentMorphRendering()
    {
        if (m_segmentMorphHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency))
        {
            m_segmentMorphQpcFreq = frequency;
        }
        QueryPerformanceCounter(&m_segmentMorphLastQpc);
        m_segmentMorphElapsed = 0.0;
        m_segmentMorphToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&)
            {
                if (m_segmentMorphHooked)
                {
                    TickSegmentMorph();
                }
            });
        m_segmentMorphHooked = true;
    }

    void MainWindow::StopSegmentMorphRendering()
    {
        if (!m_segmentMorphHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_segmentMorphToken);
        }
        catch (...)
        {
        }
        m_segmentMorphToken = {};
        m_segmentMorphHooked = false;
    }

    void MainWindow::TickSegmentMorph()
    {
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = 0.0;
        if (m_segmentMorphQpcFreq.QuadPart > 0)
        {
            dt = static_cast<double>(nowQpc.QuadPart - m_segmentMorphLastQpc.QuadPart) /
                static_cast<double>(m_segmentMorphQpcFreq.QuadPart);
        }
        m_segmentMorphLastQpc = nowQpc;
        dt = std::clamp(dt, 0.0, 0.05);
        m_segmentMorphElapsed += dt;

        // 形状变化用强调曲线做连续插值，避免直角切换。
        // 每显示帧推进：120Hz 屏是 120fps，不再用 16ms 计时器。
        constexpr double durationMs = 240.0;
        double t = std::min(1.0, m_segmentMorphElapsed * 1000.0 / durationMs);
        double eased = EaseEmphasized(t);
        auto apply = [eased](Controls::Button const& button, double from, double to)
        {
            if (button == nullptr)
            {
                return;
            }
            double radius = from + (to - from) * eased;
            button.CornerRadius(Mux::CornerRadius{
                static_cast<float>(radius), static_cast<float>(radius),
                static_cast<float>(radius), static_cast<float>(radius) });
        };
        apply(m_segmentMorphFirst, m_segmentMorphFromFirst, m_segmentMorphToFirst);
        apply(m_segmentMorphSecond, m_segmentMorphFromSecond, m_segmentMorphToSecond);
        if (t >= 1.0)
        {
            m_segmentMorphFromFirst = m_segmentMorphToFirst;
            m_segmentMorphFromSecond = m_segmentMorphToSecond;
            StopSegmentMorphRendering();
        }
    }

    void MainWindow::ApplyProgressStyle(std::wstring const& style)
    {
        AppSettings settings = SettingsStore::Instance().Get();
        if (settings.ProgressStyle == style)
        {
            return;
        }
        settings.ProgressStyle = style;
        SettingsStore::Instance().Set(settings);
        UpdateProgressButtons(true);
        RebuildDeviceCards();
        if (m_detailOpen)
        {
            RebuildDetailPage();
        }
        if (m_visible)
        {
            ResizeToContent();
        }
    }

    void MainWindow::UpdateProgressButtons(bool animateSelection)
    {
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);
        bool wavy = IsWavyProgress();

        auto active = SolidColorBrush(ToUiColor(scheme.PrimaryContainer));
        auto activeText = SolidColorBrush(ToUiColor(scheme.OnPrimaryContainer));
        auto idleFill = SolidColorBrush(ToUiColor(scheme.SurfaceContainerHighest));
        auto idleText = SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant));

        auto setSegment = [&](Controls::Button const& button, Controls::FontIcon const& check,
                              Controls::TextBlock const& text, bool selected)
        {
            button.Background(selected ? active : idleFill);
            button.Foreground(selected ? activeText : idleText);
            text.Foreground(selected ? activeText : idleText);
            check.Foreground(selected ? activeText : idleText);
            SetCheckVisible(check, selected, animateSelection);
        };
        setSegment(SpProgressWavyButton(), SpProgressWavyCheck(), SpProgressWavyText(), wavy);
        setSegment(SpProgressCircleButton(), SpProgressCircleCheck(), SpProgressCircleText(), !wavy);

        // 用户偏好：静息是全圆角胶囊，点击选中的那段形变成圆角矩形。
        double pill = SegmentPillRadius(SpProgressWavyButton());
        AnimateSegmentShape(SpProgressWavyButton(), SpProgressCircleButton(),
            wavy ? 10.0 : pill, wavy ? pill : 10.0, animateSelection);
    }

    void MainWindow::UpdateLayoutButtons(bool animateSelection)
    {
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);
        bool full = SettingsStore::Instance().Get().PanelLayout == L"full";

        auto active = SolidColorBrush(ToUiColor(scheme.PrimaryContainer));
        auto activeText = SolidColorBrush(ToUiColor(scheme.OnPrimaryContainer));
        auto idleFill = SolidColorBrush(ToUiColor(scheme.SurfaceContainerHighest));
        auto idleText = SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant));

        auto setSegment = [&](Controls::Button const& button, Controls::FontIcon const& check,
                              Controls::TextBlock const& text, bool selected)
        {
            button.Background(selected ? active : idleFill);
            button.Foreground(selected ? activeText : idleText);
            text.Foreground(selected ? activeText : idleText);
            check.Foreground(selected ? activeText : idleText);
            SetCheckVisible(check, selected, animateSelection);
        };
        setSegment(SpLayoutFullButton(), SpLayoutFullCheck(), SpLayoutFullText(), full);
        setSegment(SpLayoutTwoButton(), SpLayoutTwoCheck(), SpLayoutTwoText(), !full);

        // 用户偏好：静息是全圆角胶囊，点击选中的那段形变成圆角矩形。
        double pill = SegmentPillRadius(SpLayoutFullButton());
        AnimateSegmentShape(SpLayoutFullButton(), SpLayoutTwoButton(),
            full ? 10.0 : pill, full ? pill : 10.0, animateSelection);
    }

    void MainWindow::ApplyPanelLayout(std::wstring const& layout)
    {
        AppSettings settings = SettingsStore::Instance().Get();
        if (settings.PanelLayout == layout)
        {
            return;
        }
        settings.PanelLayout = layout;
        SettingsStore::Instance().Set(settings);
        UpdateLayoutButtons(true);
        StopDeviceFocus(true);
        RebuildDeviceCards();
        AnimateDeviceListSwap();
        if (m_visible)
        {
            ResizeToContent();
        }
    }

    void MainWindow::AttachOptionFeedback(Controls::Button const& button)
    {
        if (button == nullptr)
        {
            return;
        }
        struct FeedbackState
        {
            bool pressed{ false };
            bool hasLast{ false };
            double lastX{ 0.0 };
            double lastY{ 0.0 };
            uint64_t lastTime{ 0 };
            double speed{ 0.0 };
        };
        auto state = std::make_shared<FeedbackState>();

        // ButtonBase 会在类处理器里把 PointerPressed/PointerReleased 标记为
        // Handled；普通 += 订阅收不到，必须用 AddHandler(..., handledEventsToo=true)。
        auto pressed = Mux::Input::PointerEventHandler([this, button, state](auto const&, auto const&)
        {
            state->pressed = true;
            AnimatePressed(button, true);
            // 长按 220ms 后追加第二段挤压：1.045/0.955 → 1.06/0.97。
            m_longPressButton = button;
            if (m_longPressTimer == nullptr)
            {
                m_longPressTimer = m_dispatcher.CreateTimer();
                m_longPressTimer.Interval(std::chrono::milliseconds(220));
                m_longPressTimer.IsRepeating(false);
                m_longPressTimer.Tick([this](auto const&, auto const&)
                {
                    m_longPressTimer.Stop();
                    auto target = m_longPressButton;
                    if (target == nullptr || !MotionEnabled())
                    {
                        return;
                    }
                    try
                    {
                        using float3 = winrt::Windows::Foundation::Numerics::float3;
                        auto visual = Mux::Hosting::ElementCompositionPreview::
                            GetElementVisual(target);
                        auto size = target.ActualSize();
                        visual.CenterPoint(float3{
                            size.x / 2.0f, size.y / 2.0f, 0.0f });
                        auto spring = visual.Compositor().CreateSpringVector3Animation();
                        spring.DampingRatio(1.0f);
                        spring.Period(std::chrono::milliseconds(150));
                        spring.FinalValue(float3{ 1.06f, 0.97f, 1.0f });
                        visual.StartAnimation(L"Scale", spring);
                    }
                    catch (...)
                    {
                    }
                });
            }
            m_longPressTimer.Stop();
            m_longPressTimer.Start();
        });
        button.AddHandler(Mux::UIElement::PointerPressedEvent(), winrt::box_value(pressed), true);

        auto release = Mux::Input::PointerEventHandler([this, button, state](auto const&, auto const&)
        {
            if (!state->pressed)
            {
                return;
            }
            state->pressed = false;
            state->hasLast = false;
            if (m_longPressTimer != nullptr)
            {
                m_longPressTimer.Stop();
            }
            if (m_longPressButton == button)
            {
                m_longPressButton = nullptr;
            }
            AnimatePressed(button, false);
        });
        button.AddHandler(Mux::UIElement::PointerReleasedEvent(), winrt::box_value(release), true);
        button.AddHandler(Mux::UIElement::PointerCanceledEvent(), winrt::box_value(release), true);
        button.AddHandler(Mux::UIElement::PointerCaptureLostEvent(), winrt::box_value(release), true);

        button.PointerEntered([state](auto const&, auto const&)
        {
            state->hasLast = false;
            state->speed = 0.0;
        });
        button.PointerExited([this, button, state](auto const&, auto const&)
        {
            state->hasLast = false;
            state->speed = 0.0;
            // 指针离开时无条件归位：速度挤压可能是在这个控件上产生的，
            // 而全局的归位计时器已经跟着下一个控件走了。
            state->pressed = false;
            if (m_longPressTimer != nullptr)
            {
                m_longPressTimer.Stop();
            }
            if (m_longPressButton == button)
            {
                m_longPressButton = nullptr;
            }
            AnimatePressed(button, false);
        });
        button.PointerMoved([this, button, state](auto const&, Mux::Input::PointerRoutedEventArgs const& args)
        {
            // 按下时交给 press jelly；速度挤压只在指针扫过时生效。
            if (state->pressed)
            {
                return;
            }
            auto point = args.GetCurrentPoint(button);
            auto position = point.Position();
            uint64_t stamp = point.Timestamp();
            if (!state->hasLast)
            {
                state->hasLast = true;
                state->lastX = position.X;
                state->lastY = position.Y;
                state->lastTime = stamp;
                return;
            }
            double dt = static_cast<double>(stamp - state->lastTime) / 1000000.0;
            double dx = position.X - state->lastX;
            double dy = position.Y - state->lastY;
            double distance = std::sqrt(dx * dx + dy * dy);
            state->lastX = position.X;
            state->lastY = position.Y;
            state->lastTime = stamp;
            if (dt <= 0.0005 || dt > 0.15)
            {
                state->speed = 0.0;
                return;
            }
            double instant = distance / dt;
            if (instant > 12000.0)
            {
                instant = 0.0;      // 指针跳跃/捕获切换，不是真实扫过
            }
            state->speed = state->speed * 0.55 + instant * 0.45;
            double amount = (state->speed - 260.0) / 2400.0;
            amount = std::max(0.0, std::min(1.0, amount));
            if (amount <= 0.0005)
            {
                return;
            }
            AnimateTouchSquash(button, amount * 0.03);

            // 指针停下 120ms 后弹回；只有最后一个被扫过的控件需要归位。
            if (m_touchSettleTimer == nullptr)
            {
                m_touchSettleTimer = m_dispatcher.CreateTimer();
                m_touchSettleTimer.Interval(std::chrono::milliseconds(120));
                m_touchSettleTimer.IsRepeating(false);
                m_touchSettleTimer.Tick([this](auto const&, auto const&)
                {
                    m_touchSettleTimer.Stop();
                    auto settle = std::move(m_touchSettleAction);
                    m_touchSettleAction = nullptr;
                    if (settle)
                    {
                        settle();
                    }
                });
            }
            m_touchSettleAction = [this, button, state]()
            {
                if (!state->pressed)
                {
                    AnimatePressed(button, false);
                }
            };
            m_touchSettleTimer.Stop();
            m_touchSettleTimer.Start();
        });
    }

    void MainWindow::AnimatePressed(Controls::Button const& button, bool pressed)
    {
        if (!MotionEnabled())
        {
            // 减弱动效：只保留按下 0.97、松开 120ms 回弹的必要触感。
            try
            {
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(button);
                auto size = button.ActualSize();
                visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
                auto compositor = visual.Compositor();
                auto spring = compositor.CreateSpringVector3Animation();
                spring.DampingRatio(1.0f);
                spring.Period(std::chrono::milliseconds(120));
                spring.FinalValue(pressed
                    ? float3{ 0.97f, 0.97f, 1.0f }
                    : float3{ 1.0f, 1.0f, 1.0f });
                visual.StartAnimation(L"Scale", spring);
            }
            catch (...)
            {
            }
            return;
        }
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(button);
            auto size = button.ActualSize();
            visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
            auto compositor = visual.Compositor();
            auto spring = compositor.CreateSpringVector3Animation();
            if (pressed)
            {
                // 按下：横向变宽、纵向变矮，很快到位（不弹）。
                spring.DampingRatio(1.0f);
                spring.Period(std::chrono::milliseconds(90));
                spring.FinalValue(float3{ 1.045f, 0.955f, 1.0f });
            }
            else
            {
                // 松开：expressive fast spatial，过冲后逐渐收窄回原位。
                spring.DampingRatio(0.55f);
                spring.Period(std::chrono::milliseconds(240));
                spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
            }
            visual.StartAnimation(L"Scale", spring);
        }
        catch (...)
        {
        }
    }

    void MainWindow::AnimateAccentPress(Controls::Button const& button, bool pressed,
        double restingRadius, Controls::Border const& dot, Controls::Border const& layer,
        bool backJelly)
    {
        if (button == nullptr)
        {
            return;
        }
        if (!MotionEnabled())
        {
            if (backJelly)
            {
                try
                {
                    using float3 = winrt::Windows::Foundation::Numerics::float3;
                    auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(button);
                    visual.StopAnimation(L"Scale");
                    visual.Scale(float3{ 1.0f, 1.0f, 1.0f });
                }
                catch (...)
                {
                }
                return;
            }
            button.CornerRadius(Mux::CornerRadius{ restingRadius, restingRadius,
                restingRadius, restingRadius });
            if (dot != nullptr)
            {
                dot.CornerRadius(Mux::CornerRadius{ 18, 18, 18, 18 });
            }
            if (layer != nullptr)
            {
                layer.CornerRadius(Mux::CornerRadius{ 22, 22, 22, 22 });
            }
            return;
        }

        if (backJelly)
        {
            // 和设置页返回按钮一致的果冻：按下 70ms 横向 1.22 / 纵向 0.90，
            // 160ms 回摆 0.97 / 1.03，260ms 回到 1。松开 140ms 收尾。
            try
            {
                using float2 = winrt::Windows::Foundation::Numerics::float2;
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(button);
                auto size = button.ActualSize();
                visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
                auto compositor = visual.Compositor();
                auto easeOut = compositor.CreateCubicBezierEasingFunction(
                    float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });
                auto easeInOut = compositor.CreateCubicBezierEasingFunction(
                    float2{ 0.42f, 0.0f }, float2{ 0.58f, 1.0f });
                if (pressed)
                {
                    visual.StopAnimation(L"Scale");
                    auto jelly = compositor.CreateVector3KeyFrameAnimation();
                    jelly.InsertKeyFrame(0.0f, float3{ 1.0f, 1.0f, 1.0f });
                    jelly.InsertKeyFrame(0.27f, float3{ 1.22f, 0.90f, 1.0f }, easeOut);
                    jelly.InsertKeyFrame(0.62f, float3{ 0.97f, 1.03f, 1.0f }, easeInOut);
                    jelly.InsertKeyFrame(1.0f, float3{ 1.0f, 1.0f, 1.0f }, easeOut);
                    jelly.Duration(std::chrono::milliseconds(260));
                    visual.StartAnimation(L"Scale", jelly);
                }
                // 松开不截断按压动画：点一下就让整套果冻自己放完。
            }
            catch (...)
            {
            }
            return;
        }

        // 换目标时先把上一个按钮复位，避免它卡在按下的圆角/缩放上。
        if (m_accentPressButton != nullptr && m_accentPressButton != button)
        {
            try
            {
                m_accentPressButton.CornerRadius(Mux::CornerRadius{
                    m_accentPressRestRadius, m_accentPressRestRadius,
                    m_accentPressRestRadius, m_accentPressRestRadius });
                auto oldVisual = Mux::Hosting::ElementCompositionPreview::
                    GetElementVisual(m_accentPressButton);
                oldVisual.StopAnimation(L"Scale");
                oldVisual.Scale(winrt::Windows::Foundation::Numerics::float3{ 1, 1, 1 });
            }
            catch (...)
            {
            }
            if (m_accentPressDot != nullptr)
            {
                m_accentPressDot.CornerRadius(Mux::CornerRadius{ 18, 18, 18, 18 });
            }
            if (m_accentPressLayer != nullptr)
            {
                m_accentPressLayer.CornerRadius(Mux::CornerRadius{ 22, 22, 22, 22 });
            }
        }

        if (m_accentPressButton != button)
        {
            m_accentPressButton = button;
            m_accentPressRestRadius = restingRadius;
            m_accentPressRadius = restingRadius;
            m_accentPressVel = 0.0;
        }
        m_accentPressDot = dot;
        m_accentPressLayer = layer;

        if (pressed)
        {
            m_accentPressRestRadius = restingRadius;
            // M3E 小按钮 pressed 形状：8 DIP 方圆形。和刷新按钮同一目标值。
            m_accentPressTarget = 8.0;
        }
        else
        {
            m_accentPressTarget = m_accentPressRestRadius > 0.0
                ? m_accentPressRestRadius : restingRadius;
        }

        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(button);
            auto size = button.ActualSize();
            visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
            auto spring = visual.Compositor().CreateSpringVector3Animation();
            if (pressed)
            {
                // 和刷新按钮同款按压：55ms 快速压扁，横向轻微撑开。
                spring.DampingRatio(0.7f);
                spring.Period(std::chrono::milliseconds(55));
                spring.FinalValue(float3{ 1.05f, 0.94f, 1.0f });
            }
            else
            {
                // 释放：低阻尼过冲后回弹；圆角同时逐帧弹回。
                spring.DampingRatio(0.55f);
                spring.Period(std::chrono::milliseconds(240));
                spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
            }
            visual.StartAnimation(L"Scale", spring);
        }
        catch (...)
        {
        }
        StartAccentPressRendering();
    }

    void MainWindow::AnimateSwatchPress(Controls::Button const& button, bool pressed)
    {
        if (button == nullptr)
        {
            return;
        }
        if (!MotionEnabled())
        {
            try
            {
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(button);
                visual.StopAnimation(L"Scale");
                visual.Scale(float3{ 1.0f, 1.0f, 1.0f });
            }
            catch (...)
            {
            }
            return;
        }
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(button);
            auto size = button.ActualSize();
            float cx = size.x > 1.0f ? size.x / 2.0f : 28.0f;
            float cy = size.y > 1.0f ? size.y / 2.0f : 28.0f;
            visual.CenterPoint(float3{ cx, cy, 0.0f });
            auto spring = visual.Compositor().CreateSpringVector3Animation();
            if (pressed)
            {
                // 和刷新按钮同款：55ms 压扁，横向撑开。
                spring.DampingRatio(0.7f);
                spring.Period(std::chrono::milliseconds(55));
                spring.FinalValue(float3{ 1.05f, 0.94f, 1.0f });
            }
            else
            {
                spring.DampingRatio(0.5f);
                spring.Period(std::chrono::milliseconds(220));
                spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
            }
            visual.StartAnimation(L"Scale", spring);
        }
        catch (...)
        {
        }
    }

    void MainWindow::ApplyAccentSwatchShape(int index)
    {
        if (index < 0 || index >= static_cast<int>(m_accentMorphs.size()))
        {
            return;
        }
        double p = std::clamp(m_accentMorphs[index].P, 0.0, 1.0);
        // Android 16 ThemePicker：选中时圆形 → 18 DIP 方圆形 + 3 DIP 环；
        // 内容内角 = 外角 - 描边/内边距，所以 24 → 12。
        double ringRadius = 28.0 - 10.0 * p;
        if (index < static_cast<int>(m_accentRings.size()))
        {
            if (auto ring = m_accentRings[index])
            {
                ring.CornerRadius(Mux::CornerRadius{
                    ringRadius, ringRadius, ringRadius, ringRadius });
                // 用户不要选中环：选中态只靠“圆形 → 方圆形”和 scale pop，
                // 环保留结构但始终隐藏。
                ring.Opacity(0.0);
            }
        }
        if (index < static_cast<int>(m_accentContents.size()))
        {
            double contentRadius = 22.0 - 12.0 * p;
            if (auto content = m_accentContents[index])
            {
                content.CornerRadius(Mux::CornerRadius{
                    contentRadius, contentRadius, contentRadius, contentRadius });
            }
        }
        if (index < static_cast<int>(m_accentLayers.size()))
        {
            if (auto layer = m_accentLayers[index])
            {
                layer.CornerRadius(Mux::CornerRadius{
                    ringRadius, ringRadius, ringRadius, ringRadius });
            }
        }
        if (index < static_cast<int>(m_accentFocusRings.size()))
        {
            if (auto focusRing = m_accentFocusRings[index])
            {
                focusRing.CornerRadius(Mux::CornerRadius{
                    ringRadius, ringRadius, ringRadius, ringRadius });
            }
        }
    }

    void MainWindow::StartAccentMorphRendering()
    {
        if (m_accentMorphHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency))
        {
            m_accentMorphQpcFreq = frequency;
        }
        QueryPerformanceCounter(&m_accentMorphLastQpc);
        m_accentMorphAccum = 0.0;
        m_accentMorphToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&)
            {
                if (m_accentMorphHooked)
                {
                    TickAccentMorph();
                }
            });
        m_accentMorphHooked = true;
    }

    void MainWindow::StopAccentMorphRendering()
    {
        if (!m_accentMorphHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_accentMorphToken);
        }
        catch (...)
        {
        }
        m_accentMorphToken = {};
        m_accentMorphHooked = false;
    }

    void MainWindow::TickAccentMorph()
    {
        if (!MotionEnabled())
        {
            for (int i = 0; i < static_cast<int>(m_accentMorphs.size()); ++i)
            {
                m_accentMorphs[i].P = m_accentMorphs[i].Target;
                m_accentMorphs[i].Velocity = 0.0;
                ApplyAccentSwatchShape(i);
            }
            StopAccentMorphRendering();
            return;
        }

        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = 0.0;
        if (m_accentMorphQpcFreq.QuadPart > 0)
        {
            dt = static_cast<double>(nowQpc.QuadPart - m_accentMorphLastQpc.QuadPart) /
                static_cast<double>(m_accentMorphQpcFreq.QuadPart);
        }
        m_accentMorphLastQpc = nowQpc;
        dt = std::clamp(dt, 0.0, 0.05);
        m_accentMorphAccum += dt;
        constexpr double step = 1.0 / 240.0;
        // expressive default spatial：ζ 0.6 / k 380，形状变化是 spatial，可以过冲。
        constexpr double stiffness = 380.0;
        constexpr double damping = 2.0 * 0.6 * 23.4;

        bool anyActive = false;
        while (m_accentMorphAccum >= step)
        {
            m_accentMorphAccum -= step;
            for (auto& morph : m_accentMorphs)
            {
                if (morph.P == morph.Target && std::abs(morph.Velocity) < 0.001)
                {
                    continue;
                }
                morph.Velocity += (-stiffness * (morph.P - morph.Target) -
                    damping * morph.Velocity) * step;
                morph.P += morph.Velocity * step;
            }
        }
        for (int i = 0; i < static_cast<int>(m_accentMorphs.size()); ++i)
        {
            auto& morph = m_accentMorphs[i];
            bool settled = std::abs(morph.P - morph.Target) < 0.001 &&
                std::abs(morph.Velocity) < 0.01;
            if (settled)
            {
                morph.P = morph.Target;
                morph.Velocity = 0.0;
            }
            else
            {
                anyActive = true;
            }
            ApplyAccentSwatchShape(i);
        }
        if (!anyActive)
        {
            StopAccentMorphRendering();
        }
    }

    void MainWindow::HookAccentHueSlider()
    {
        if (m_accentHueHooked)
        {
            return;
        }
        auto slider = SpAccentHueSlider();
        if (slider == nullptr)
        {
            return;
        }
        m_accentHueHooked = true;

        slider.SizeChanged([this](auto const&, auto const&)
        {
            UpdateAccentHueThumb();
        });
        auto onPressed = Mux::Input::PointerEventHandler(
            [this](auto const& sender, Mux::Input::PointerRoutedEventArgs const& e)
            {
                auto element = sender.template as<Mux::UIElement>();
                if (element == nullptr)
                {
                    return;
                }
                m_accentHueDragging = true;
                // 拖动色相条时暂停设置页垂直滚动，避免 ScrollViewer 抢手势。
                if (auto scroll = SpSettingsScroll())
                {
                    scroll.VerticalScrollMode(Controls::ScrollMode::Disabled);
                }
                if (m_accentHueTimer == nullptr)
                {
                    m_accentHueTimer = m_dispatcher.CreateTimer();
                    m_accentHueTimer.Interval(std::chrono::milliseconds(16));
                    m_accentHueTimer.Tick([this](auto const&, auto const&)
                    {
                        TickAccentHueTracking();
                    });
                }
                m_accentHueTimer.Start();
                POINT pressPoint{};
                if (GetCursorPos(&pressPoint))
                {
                    m_accentHuePressScreenX = pressPoint.x;
                }
                m_accentHuePressLocalX = e.GetCurrentPoint(element).Position().X;
                element.CapturePointer(e.Pointer());
                UpdateAccentHueFromPointer(m_accentHuePressLocalX);
                e.Handled(true);
            });
        auto onMoved = Mux::Input::PointerEventHandler(
            [this](auto const& sender, Mux::Input::PointerRoutedEventArgs const& e)
            {
                if (!m_accentHueDragging)
                {
                    return;
                }
                auto element = sender.template as<Mux::UIElement>();
                if (element == nullptr)
                {
                    return;
                }
                UpdateAccentHueFromPointer(e.GetCurrentPoint(element).Position().X);
                e.Handled(true);
            });
        auto onReleased = Mux::Input::PointerEventHandler(
            [this](auto const& sender, Mux::Input::PointerRoutedEventArgs const& e)
            {
                if (!m_accentHueDragging)
                {
                    return;
                }
                m_accentHueDragging = false;
                if (m_accentHueTimer != nullptr)
                {
                    m_accentHueTimer.Stop();
                }
                if (auto scroll = SpSettingsScroll())
                {
                    scroll.VerticalScrollMode(Controls::ScrollMode::Auto);
                }
                try
                {
                    auto element = sender.template as<Mux::UIElement>();
                    if (element != nullptr)
                    {
                        element.ReleasePointerCapture(e.Pointer());
                    }
                }
                catch (...)
                {
                }
                if (auto thumb = SpAccentHueThumb())
                {
                    if (MotionEnabled())
                    {
                        try
                        {
                            using float3 = winrt::Windows::Foundation::Numerics::float3;
                            auto visual = Mux::Hosting::ElementCompositionPreview::
                                GetElementVisual(thumb);
                            visual.CenterPoint(float3{ 12.0f, 12.0f, 0.0f });
                            auto spring = visual.Compositor().CreateSpringVector3Animation();
                            spring.DampingRatio(0.5f);
                            spring.Period(std::chrono::milliseconds(220));
                            spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
                            visual.StartAnimation(L"Scale", spring);
                        }
                        catch (...)
                        {
                        }
                    }
                }
            });
        // 设置页的 ScrollViewer 会把拖动当平移并标记 Handled，
        // 必须用 handledEventsToo=true 才能持续拿到 PointerMoved。
        slider.AddHandler(Mux::UIElement::PointerPressedEvent(),
            winrt::box_value(onPressed), true);
        slider.AddHandler(Mux::UIElement::PointerMovedEvent(),
            winrt::box_value(onMoved), true);
        slider.AddHandler(Mux::UIElement::PointerReleasedEvent(),
            winrt::box_value(onReleased), true);
        slider.AddHandler(Mux::UIElement::PointerCanceledEvent(),
            winrt::box_value(onReleased), true);
        slider.AddHandler(Mux::UIElement::PointerCaptureLostEvent(),
            winrt::box_value(onReleased), true);
    }

    void MainWindow::StopAccentHueDrag()
    {
        m_accentHueDragging = false;
        if (m_accentHueTimer != nullptr)
        {
            m_accentHueTimer.Stop();
        }
        if (auto scroll = SpSettingsScroll())
        {
            scroll.VerticalScrollMode(Controls::ScrollMode::Auto);
        }
    }

    void MainWindow::TickAccentHueTracking()
    {
        if (!m_accentHueDragging)
        {
            if (m_accentHueTimer != nullptr)
            {
                m_accentHueTimer.Stop();
            }
            return;
        }
        auto slider = SpAccentHueSlider();
        if (slider == nullptr)
        {
            return;
        }
        POINT pt{};
        if (!GetCursorPos(&pt))
        {
            return;
        }
        // 先保留屏幕坐标；下面 ScreenToClient 会改写 pt。
        int screenX = pt.x;
        HWND hwnd = WindowFromPoint(pt);
        if (hwnd == nullptr)
        {
            return;
        }
        hwnd = GetAncestor(hwnd, GA_ROOT);
        if (hwnd == nullptr)
        {
            return;
        }
        double scale = 1.0;
        UINT dpi = GetDpiForWindow(hwnd);
        if (dpi >= 96)
        {
            scale = static_cast<double>(dpi) / 96.0;
        }
        // 主窗口是移到 -32000 的隐藏宿主，TransformToVisual 的坐标系带巨大偏移；
        // 这里只用光标的屏幕位移换算成 DIP 位移，再叠加按下时的本地 x。
        double localX = m_accentHuePressLocalX +
            (screenX - m_accentHuePressScreenX) / scale;
        double width = slider.ActualWidth();
        if (localX >= -40.0 && localX <= width + 40.0)
        {
            UpdateAccentHueFromPointer(localX);
        }
    }

    void MainWindow::UpdateAccentHueFromPointer(double x)
    {
        auto slider = SpAccentHueSlider();
        if (slider == nullptr)
        {
            return;
        }
        double width = slider.ActualWidth();
        if (width <= 1.0)
        {
            width = 260.0;
        }
        constexpr double thumbSize = 24.0;
        double travel = std::max(1.0, width - thumbSize);
        double fraction = std::clamp((x - thumbSize / 2.0) / travel, 0.0, 1.0);
        m_accentHue = fraction * 360.0;

        if (auto thumb = SpAccentHueThumb())
        {
            if (MotionEnabled())
            {
                try
                {
                    using float3 = winrt::Windows::Foundation::Numerics::float3;
                    auto visual = Mux::Hosting::ElementCompositionPreview::
                        GetElementVisual(thumb);
                    visual.CenterPoint(float3{ 12.0f, 12.0f, 0.0f });
                    auto spring = visual.Compositor().CreateSpringVector3Animation();
                    spring.DampingRatio(0.7f);
                    spring.Period(std::chrono::milliseconds(55));
                    spring.FinalValue(float3{ 1.12f, 0.92f, 1.0f });
                    visual.StartAnimation(L"Scale", spring);
                }
                catch (...)
                {
                }
            }
        }
        SyncAccentPickerPreview();
    }

    void MainWindow::UpdateAccentHueThumb()
    {
        auto slider = SpAccentHueSlider();
        auto thumb = SpAccentHueThumb();
        if (slider == nullptr || thumb == nullptr)
        {
            return;
        }
        double width = slider.ActualWidth();
        if (width <= 1.0)
        {
            width = 260.0;
        }
        double thumbSize = thumb.Width();
        if (!(thumbSize > 0.0))
        {
            thumbSize = 24.0;
        }
        double travel = std::max(0.0, width - thumbSize);
        double x = (std::clamp(m_accentHue, 0.0, 360.0) / 360.0) * travel;
        thumb.Margin(Mux::Thickness{ x, 0.0, 0.0, 0.0 });
    }

    void MainWindow::AnimateIconButtonPress(Controls::Button const& button, bool pressed)
    {
        if (button == nullptr)
        {
            return;
        }
        using float3 = winrt::Windows::Foundation::Numerics::float3;
        if (!MotionEnabled())
        {
            button.CornerRadius(Mux::CornerRadius{ 20, 20, 20, 20 });
            return;
        }

        // 换目标时先把上一个按钮复位。
        if (m_iconPressButton != nullptr && m_iconPressButton != button)
        {
            try
            {
                m_iconPressButton.CornerRadius(Mux::CornerRadius{ 20, 20, 20, 20 });
                auto oldVisual = Mux::Hosting::ElementCompositionPreview::
                    GetElementVisual(m_iconPressButton);
                oldVisual.StopAnimation(L"Scale");
                oldVisual.Scale(float3{ 1.0f, 1.0f, 1.0f });
            }
            catch (...)
            {
            }
        }
        if (m_iconPressButton != button)
        {
            m_iconPressButton = button;
            m_iconPressRadius = 20.0;
            m_iconPressVel = 0.0;
            m_iconPressTarget = 20.0;
        }
        m_iconPressTarget = pressed ? 8.0 : m_iconPressRest;

        try
        {
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(button);
            auto size = button.ActualSize();
            float cx = size.x > 1.0f ? size.x / 2.0f : 20.0f;
            float cy = size.y > 1.0f ? size.y / 2.0f : 20.0f;
            visual.CenterPoint(float3{ cx, cy, 0.0f });
            auto spring = visual.Compositor().CreateSpringVector3Animation();
            if (pressed)
            {
                // 形状已经变方，附加一点轻微挤压，保持手感但不过度。
                spring.DampingRatio(0.7f);
                spring.Period(std::chrono::milliseconds(55));
                spring.FinalValue(float3{ 1.02f, 0.96f, 1.0f });
            }
            else
            {
                spring.DampingRatio(0.5f);
                spring.Period(std::chrono::milliseconds(240));
                spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
            }
            visual.StartAnimation(L"Scale", spring);
        }
        catch (...)
        {
        }
        StartIconPressRendering();
    }

    void MainWindow::StartIconPressRendering()
    {
        if (m_iconPressHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency))
        {
            m_iconPressQpcFreq = frequency;
        }
        QueryPerformanceCounter(&m_iconPressLastQpc);
        m_iconPressAccum = 0.0;
        m_iconPressToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&)
            {
                if (m_iconPressHooked)
                {
                    TickIconPress();
                }
            });
        m_iconPressHooked = true;
    }

    void MainWindow::StopIconPressRendering()
    {
        if (!m_iconPressHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_iconPressToken);
        }
        catch (...)
        {
        }
        m_iconPressToken = {};
        m_iconPressHooked = false;
    }

    void MainWindow::TickIconPress()
    {
        auto button = m_iconPressButton;
        if (button == nullptr || !MotionEnabled())
        {
            if (button != nullptr)
            {
                button.CornerRadius(Mux::CornerRadius{ 20, 20, 20, 20 });
            }
            StopIconPressRendering();
            return;
        }

        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = 0.0;
        if (m_iconPressQpcFreq.QuadPart > 0)
        {
            dt = static_cast<double>(nowQpc.QuadPart - m_iconPressLastQpc.QuadPart) /
                static_cast<double>(m_iconPressQpcFreq.QuadPart);
        }
        m_iconPressLastQpc = nowQpc;
        dt = std::clamp(dt, 0.0, 0.05);
        m_iconPressAccum += dt;
        constexpr double step = 1.0 / 240.0;
        while (m_iconPressAccum >= step)
        {
            m_iconPressAccum -= step;
            StepM3eFastSpatial(m_iconPressRadius, m_iconPressVel, m_iconPressTarget, step);
        }
        bool settled = M3eFastSpatialSettled(m_iconPressRadius, m_iconPressTarget, m_iconPressVel);
        if (settled)
        {
            m_iconPressRadius = m_iconPressTarget;
            m_iconPressVel = 0.0;
        }
        double radius = m_iconPressRadius;
        button.CornerRadius(Mux::CornerRadius{ radius, radius, radius, radius });
        if (settled)
        {
            StopIconPressRendering();
        }
    }

    void MainWindow::StartAccentPressRendering()
    {
        if (m_accentPressHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency))
        {
            m_accentPressQpcFreq = frequency;
        }
        QueryPerformanceCounter(&m_accentPressLastQpc);
        m_accentPressAccum = 0.0;
        m_accentPressToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&)
            {
                if (m_accentPressHooked)
                {
                    TickAccentPress();
                }
            });
        m_accentPressHooked = true;
    }

    void MainWindow::StopAccentPressRendering()
    {
        if (!m_accentPressHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_accentPressToken);
        }
        catch (...)
        {
        }
        m_accentPressToken = {};
        m_accentPressHooked = false;
    }

    void MainWindow::TickAccentPress()
    {
        auto button = m_accentPressButton;
        if (button == nullptr || !MotionEnabled())
        {
            if (button != nullptr)
            {
                button.CornerRadius(Mux::CornerRadius{
                    m_accentPressRestRadius, m_accentPressRestRadius,
                    m_accentPressRestRadius, m_accentPressRestRadius });
            }
            StopAccentPressRendering();
            return;
        }

        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = 0.0;
        if (m_accentPressQpcFreq.QuadPart > 0)
        {
            dt = static_cast<double>(nowQpc.QuadPart - m_accentPressLastQpc.QuadPart) /
                static_cast<double>(m_accentPressQpcFreq.QuadPart);
        }
        m_accentPressLastQpc = nowQpc;
        dt = std::clamp(dt, 0.0, 0.05);
        m_accentPressAccum += dt;
        constexpr double step = 1.0 / 240.0;
        while (m_accentPressAccum >= step)
        {
            m_accentPressAccum -= step;
            StepM3eFastSpatial(m_accentPressRadius, m_accentPressVel,
                m_accentPressTarget, step);
        }
        bool settled = M3eFastSpatialSettled(m_accentPressRadius,
            m_accentPressTarget, m_accentPressVel);
        if (settled)
        {
            m_accentPressRadius = m_accentPressTarget;
            m_accentPressVel = 0.0;
        }
        double radius = m_accentPressRadius;
        button.CornerRadius(Mux::CornerRadius{ radius, radius, radius, radius });

        // 色块的可见形状是 36 DIP 色点 + 44 DIP state layer，按钮本身透明；
        // 用按钮圆角的进度同步 morph 这两个可见元素，否则形状变化看不见。
        double rest = m_accentPressRestRadius;
        double progress = 1.0;
        if (rest > 8.05)
        {
            progress = std::clamp((radius - 8.0) / (rest - 8.0), 0.0, 1.0);
        }
        if (m_accentPressDot != nullptr)
        {
            double dotRadius = 8.0 + 10.0 * progress;
            m_accentPressDot.CornerRadius(Mux::CornerRadius{
                dotRadius, dotRadius, dotRadius, dotRadius });
        }
        if (m_accentPressLayer != nullptr)
        {
            double layerRadius = 8.0 + 14.0 * progress;
            m_accentPressLayer.CornerRadius(Mux::CornerRadius{
                layerRadius, layerRadius, layerRadius, layerRadius });
        }

        if (settled && std::abs(m_accentPressRadius - m_accentPressTarget) < 0.1 &&
            std::abs(m_accentPressVel) < 1.0)
        {
            StopAccentPressRendering();
        }
    }

    void MainWindow::AnimateTouchSquash(Controls::Button const& button, double amount)
    {
        if (!MotionEnabled())
        {
            return;
        }
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(button);
            auto size = button.ActualSize();
            visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
            auto compositor = visual.Compositor();
            auto spring = compositor.CreateSpringVector3Animation();
            spring.DampingRatio(1.0f);
            spring.Period(std::chrono::milliseconds(70));
            spring.FinalValue(float3{
                static_cast<float>(1.0 + amount * 0.55),
                static_cast<float>(1.0 - amount),
                1.0f });
            visual.StartAnimation(L"Scale", spring);
        }
        catch (...)
        {
        }
    }

    void MainWindow::SetCheckVisible(Controls::FontIcon const& icon, bool visible, bool animate)
    {
        if (icon == nullptr)
        {
            return;
        }
        double target = visible ? 1.0 : 0.0;
        double from = icon.Opacity();
        // 先把最终值写进 XAML 属性：动画被打断也不会让勾选消失。
        icon.Opacity(target);

        // 未选中时勾选仍占位，会把纯文字往右顶半个勾选槽。
        // 给整组内容一个 -8 DIP 的视觉补偿，让未选中的文字真正居中；
        // 选中时回到 0，勾选和文字作为一组居中。
        auto const targetShift = visible ? 0.0 : -8.0;
        try
        {
            if (auto stack = icon.Parent().try_as<Controls::StackPanel>())
            {
                auto shift = stack.RenderTransform().try_as<Mux::Media::TranslateTransform>();
                if (shift == nullptr)
                {
                    shift = Mux::Media::TranslateTransform();
                    stack.RenderTransform(shift);
                }
                double fromShift = shift.X();
                // 同样先把终值写进 XAML，动画中断不会留下偏移。
                shift.X(targetShift);
                if (animate && MotionEnabled() && std::abs(fromShift - targetShift) >= 0.01)
                {
                    auto move = Mux::Media::Animation::DoubleAnimation();
                    move.From(fromShift);
                    move.To(targetShift);
                    move.Duration(Mux::Duration(std::chrono::milliseconds(160)));
                    auto easing = Mux::Media::Animation::CubicEase();
                    easing.EasingMode(Mux::Media::Animation::EasingMode::EaseOut);
                    move.EasingFunction(easing);
                    auto storyboard = Mux::Media::Animation::Storyboard();
                    Mux::Media::Animation::Storyboard::SetTarget(move, shift);
                    Mux::Media::Animation::Storyboard::SetTargetProperty(move, L"X");
                    storyboard.Children().Append(move);
                    storyboard.Begin();
                }
            }
        }
        catch (...)
        {
        }

        if (!animate || !MotionEnabled() || std::abs(from - target) < 0.01)
        {
            return;
        }
        try
        {
            using float2 = winrt::Windows::Foundation::Numerics::float2;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(icon);
            auto compositor = visual.Compositor();
            auto easing = compositor.CreateCubicBezierEasingFunction(
                float2{ 0.05f, 0.7f }, float2{ 0.1f, 1.0f });
            auto fade = compositor.CreateScalarKeyFrameAnimation();
            fade.InsertKeyFrame(0.0f, static_cast<float>(from));
            fade.InsertKeyFrame(1.0f, static_cast<float>(target), easing);
            fade.Duration(std::chrono::milliseconds(110));
            visual.StartAnimation(L"Opacity", fade);
        }
        catch (...)
        {
        }
    }

    void MainWindow::AttachElasticRow(Controls::Grid const& row,
        std::vector<Controls::Button> const& buttons)
    {
        ResetElasticRow();
        if (row == nullptr || buttons.empty())
        {
            return;
        }
        m_elasticRow = row;
        m_elasticButtons = buttons;
        const size_t count = buttons.size();
        m_elasticValues.assign(count, 1.0);
        m_elasticVelocity.assign(count, 0.0);
        m_elasticTargets.assign(count, 1.0);

        if (m_elasticTimer == nullptr)
        {
            m_elasticTimer = m_dispatcher.CreateTimer();
            m_elasticTimer.Interval(std::chrono::milliseconds(16));
            m_elasticTimer.IsRepeating(true);
            m_elasticTimer.Tick([this](auto const&, auto const&) { TickElasticRow(); });
        }
        for (size_t i = 0; i < count; ++i)
        {
            int index = static_cast<int>(i);
            auto pressed = Mux::Input::PointerEventHandler([this, index](auto const&, auto const&)
            {
                ElasticPress(index);
            });
            buttons[i].AddHandler(Mux::UIElement::PointerPressedEvent(),
                winrt::box_value(pressed), true);
            auto release = Mux::Input::PointerEventHandler([this](auto const&, auto const&)
            {
                ElasticRelease();
            });
            buttons[i].AddHandler(Mux::UIElement::PointerReleasedEvent(),
                winrt::box_value(release), true);
            buttons[i].AddHandler(Mux::UIElement::PointerCanceledEvent(),
                winrt::box_value(release), true);
            buttons[i].AddHandler(Mux::UIElement::PointerCaptureLostEvent(),
                winrt::box_value(release), true);
        }
    }

    void MainWindow::ElasticPress(int index)
    {
        if (!MotionEnabled())
        {
            return;
        }
        if (index < 0 || static_cast<size_t>(index) >= m_elasticTargets.size())
        {
            return;
        }
        m_elasticPressed = index;
        m_elasticHoldUntil = 0;
        for (size_t i = 0; i < m_elasticTargets.size(); ++i)
        {
            m_elasticTargets[i] = static_cast<int>(i) == index ? 1.10 : 0.80;
        }
        m_elasticLastTick = GetTickCount64();
        if (m_elasticTimer != nullptr)
        {
            m_elasticTimer.Start();
        }
    }

    void MainWindow::ElasticRelease()
    {
        if (m_elasticPressed < 0)
        {
            return;
        }
        // 让扩张先被看见，再回位；Click 已经在这之前发出 DPI 写入。
        m_elasticHoldUntil = GetTickCount64() + 520;
    }

    void MainWindow::TickElasticRow()
    {
        if (m_elasticTimer == nullptr)
        {
            return;
        }
        uint64_t now = GetTickCount64();
        double dt = static_cast<double>(now - m_elasticLastTick) / 1000.0;
        m_elasticLastTick = now;
        if (dt <= 0.0)
        {
            return;
        }
        dt = std::min(dt, 0.05);

        if (m_elasticHoldUntil != 0 && now >= m_elasticHoldUntil)
        {
            m_elasticHoldUntil = 0;
            m_elasticPressed = -1;
            for (auto& target : m_elasticTargets)
            {
                target = 1.0;
            }
        }

        // M3E expressive fast spatial：stiffness 800 / damping 0.6 ≈ 222ms。
        constexpr double stiffness = 800.0;
        constexpr double dampingRatio = 0.6;
        const double damping = 2.0 * dampingRatio * std::sqrt(stiffness);
        bool moving = false;
        for (size_t i = 0; i < m_elasticValues.size(); ++i)
        {
            double accel = -stiffness * (m_elasticValues[i] - m_elasticTargets[i]) -
                damping * m_elasticVelocity[i];
            m_elasticVelocity[i] += accel * dt;
            m_elasticValues[i] += m_elasticVelocity[i] * dt;
            if (std::abs(m_elasticVelocity[i]) > 0.0005 ||
                std::abs(m_elasticValues[i] - m_elasticTargets[i]) > 0.0005)
            {
                moving = true;
            }
        }

        if (m_elasticRow != nullptr)
        {
            auto columns = m_elasticRow.ColumnDefinitions();
            size_t count = std::min(static_cast<size_t>(columns.Size()), m_elasticValues.size());
            for (size_t i = 0; i < count; ++i)
            {
                double weight = std::max(0.05, m_elasticValues[i]);
                columns.GetAt(static_cast<uint32_t>(i)).Width(
                    Mux::GridLength(weight, Mux::GridUnitType::Star));
            }
        }

        if (!moving && m_elasticPressed < 0 && m_elasticHoldUntil == 0)
        {
            for (auto& value : m_elasticValues)
            {
                value = 1.0;
            }
            if (m_elasticRow != nullptr)
            {
                auto columns = m_elasticRow.ColumnDefinitions();
                for (size_t i = 0; i < m_elasticValues.size() &&
                    i < static_cast<size_t>(columns.Size()); ++i)
                {
                    columns.GetAt(static_cast<uint32_t>(i)).Width(
                        Mux::GridLength(1.0, Mux::GridUnitType::Star));
                }
            }
            m_elasticTimer.Stop();
        }
    }

    void MainWindow::ResetElasticRow()
    {
        if (m_elasticTimer != nullptr)
        {
            m_elasticTimer.Stop();
        }
        try
        {
            if (m_elasticRow != nullptr)
            {
                auto columns = m_elasticRow.ColumnDefinitions();
                for (uint32_t i = 0; i < columns.Size(); ++i)
                {
                    columns.GetAt(i).Width(Mux::GridLength(1.0, Mux::GridUnitType::Star));
                }
            }
        }
        catch (...)
        {
        }
        m_elasticRow = nullptr;
        m_elasticButtons.clear();
        m_elasticValues.clear();
        m_elasticVelocity.clear();
        m_elasticTargets.clear();
        m_elasticPressed = -1;
        m_elasticHoldUntil = 0;
        m_elasticLastTick = 0;
    }

    void MainWindow::StartM3eLoader(Shapes::Polygon polygon, double size)
    {
        // 按值传入：StopM3eLoader 会清空成员，不能让它把实参也一起置空。
        StopM3eLoader();
        if (polygon == nullptr)
        {
            return;
        }
        m_m3eLoaderPolygon = polygon;
        m_m3eLoaderSize = size;
        m_m3eLoaderRotate = Mux::Media::RotateTransform();
        m_m3eLoaderRotate.CenterX(size / 2.0);
        m_m3eLoaderRotate.CenterY(size / 2.0);
        m_m3eLoaderRotate.Angle(0.0);
        polygon.RenderTransform(m_m3eLoaderRotate);

        m_m3eSpringPos = 0.0;
        m_m3eSpringVel = 0.0;
        m_m3eSpringTarget = 1.0;
        m_m3eMorphTarget = 1;
        m_m3ePrevCycle = 0;
        m_m3eStartTick = GetTickCount64();
        m_m3eLastTick = m_m3eStartTick;
        UpdateM3eShape(0.0, 0.0);

        if (!MotionEnabled())
        {
            return;     // 减弱动效：保留第一枚静态形状
        }

        if (m_m3eLoaderTimer == nullptr)
        {
            m_m3eLoaderTimer = m_dispatcher.CreateTimer();
            m_m3eLoaderTimer.Interval(std::chrono::milliseconds(16));
            m_m3eLoaderTimer.IsRepeating(true);
            m_m3eLoaderTimer.Tick([this](auto const&, auto const&) { TickM3eLoader(); });
        }
        m_m3eLoaderTimer.Start();
    }

    void MainWindow::StopM3eLoader()
    {
        if (m_m3eLoaderTimer != nullptr)
        {
            m_m3eLoaderTimer.Stop();
        }
        // 保留 m_m3eLoaderPolygon：空状态卡仍在树里，返回设备页时要能
        // 用同一枚图形重启 loader；置空会让 8064 的重启判断永远失败。
        m_m3eLoaderRotate = nullptr;
    }

    void MainWindow::TickM3eLoader()
    {
        if (m_m3eLoaderPolygon == nullptr || m_m3eLoaderTimer == nullptr)
        {
            if (m_m3eLoaderTimer != nullptr)
            {
                m_m3eLoaderTimer.Stop();
            }
            return;
        }

        uint64_t now = GetTickCount64();
        double dt = static_cast<double>(now - m_m3eLastTick) / 1000.0;
        m_m3eLastTick = now;
        if (dt <= 0.0)
        {
            return;
        }
        dt = std::min(dt, 0.05);

        constexpr double shapeSeconds = 0.650;
        double elapsed = static_cast<double>(now - m_m3eStartTick) / 1000.0;
        int cycle = static_cast<int>(elapsed / shapeSeconds);
        if (cycle > m_m3ePrevCycle)
        {
            m_m3eMorphTarget += cycle - m_m3ePrevCycle;
            m_m3ePrevCycle = cycle;
            m_m3eSpringTarget = static_cast<double>(m_m3eMorphTarget);
        }
        double fraction = std::fmod(elapsed, shapeSeconds) / shapeSeconds;

        // M3E loading indicator: SpringForce(mass=1, stiffness=200, damping=0.6).
        constexpr double stiffness = 200.0;
        constexpr double dampingRatio = 0.6;
        const double damping = 2.0 * dampingRatio * std::sqrt(stiffness);
        double accel = -stiffness * (m_m3eSpringPos - m_m3eSpringTarget) -
            damping * m_m3eSpringVel;
        m_m3eSpringVel += accel * dt;
        m_m3eSpringPos += m_m3eSpringVel * dt;

        double base = static_cast<double>(m_m3eMorphTarget - 1);
        double perShape = m_m3eSpringPos - base;
        double rotation = std::fmod(140.0 * base + 50.0 * fraction + 90.0 * perShape, 360.0);
        if (rotation < 0.0)
        {
            rotation += 360.0;
        }
        UpdateM3eShape(m_m3eSpringPos, rotation);
    }

    void MainWindow::UpdateM3eShape(double morph, double rotation)
    {
        if (m_m3eLoaderPolygon == nullptr)
        {
            return;
        }
        const int shapeCount = ::MyFinderBattery::M3eShapes::kShapeCount;
        const int pointCount = ::MyFinderBattery::M3eShapes::kPointCount;
        double indexValue = std::floor(morph);
        int index = static_cast<int>(indexValue);
        int from = index % shapeCount;
        if (from < 0)
        {
            from += shapeCount;
        }
        int to = (from + 1) % shapeCount;
        double t = std::clamp(morph - indexValue, 0.0, 1.0);

        double scale = m_m3eLoaderSize * 0.79 / 2.0;
        double center = m_m3eLoaderSize / 2.0;
        std::vector<Point> points;
        points.reserve(static_cast<size_t>(pointCount));
        for (int i = 0; i < pointCount; ++i)
        {
            double x = ::MyFinderBattery::M3eShapes::kShapes[from][i][0] +
                (::MyFinderBattery::M3eShapes::kShapes[to][i][0] -
                    ::MyFinderBattery::M3eShapes::kShapes[from][i][0]) * t;
            double y = ::MyFinderBattery::M3eShapes::kShapes[from][i][1] +
                (::MyFinderBattery::M3eShapes::kShapes[to][i][1] -
                    ::MyFinderBattery::M3eShapes::kShapes[from][i][1]) * t;
            points.push_back(Point{
                static_cast<float>(center + x * scale),
                static_cast<float>(center + y * scale) });
        }
        m_m3eLoaderPolygon.Points().ReplaceAll(points);
        if (m_m3eLoaderRotate != nullptr)
        {
            m_m3eLoaderRotate.Angle(rotation);
        }
    }

    void MainWindow::UpdateSettingsContentWidth()
    {
        try
        {
            double width = SpSettingsScroll().ActualWidth();
            if (width > 80.0)
            {
                // 减去 ScrollViewer 左右 Padding（12+12），让内容真正居中。
                SpSettingsContent().Width(std::max(180.0, width - 24.0));
            }
        }
        catch (...)
        {
        }
    }

    void MainWindow::RebuildSettingsTrayOptions()
    {
        // Clear/重新选中会触发 SelectionChanged；不屏蔽会把默认索引
        // 当成用户选择写回，切一次主题就把托盘设置重置成 number/mouse。
        bool previous = m_settingsLoading;
        m_settingsLoading = true;
        auto const& settings = SettingsStore::Instance().Get();

        SpTrayStyleCombo().Items().Clear();
        SpTrayStyleCombo().Items().Append(winrt::box_value(winrt::hstring(L"电量数字")));
        SpTrayStyleCombo().Items().Append(winrt::box_value(winrt::hstring(L"设备图标")));
        SpTrayStyleCombo().SelectedIndex(settings.TrayIconStyle == L"device" ? 1 : 0);

        SpTraySourceCombo().Items().Clear();
        SpTraySourceCombo().Items().Append(winrt::box_value(winrt::hstring(L"当前鼠标")));
        SpTraySourceCombo().Items().Append(winrt::box_value(winrt::hstring(L"最低电量")));
        SpTraySourceCombo().Items().Append(winrt::box_value(winrt::hstring(L"指定设备")));
        int sourceIndex = settings.TraySource == L"lowest" ? 1 : settings.TraySource == L"fixed" ? 2 : 0;
        SpTraySourceCombo().SelectedIndex(sourceIndex);

        SpTrayFixedCombo().Items().Clear();
        for (auto const& device : m_settingsDevices)
        {
            SpTrayFixedCombo().Items().Append(winrt::box_value(winrt::hstring(device.Name)));
        }
        int fixedIndex = 0;
        for (size_t index = 0; index < m_settingsDevices.size(); ++index)
        {
            if (m_settingsDevices[index].Id == settings.TrayDeviceId)
            {
                fixedIndex = static_cast<int>(index);
                break;
            }
        }
        if (SpTrayFixedCombo().Items().Size() > 0)
        {
            SpTrayFixedCombo().SelectedIndex(fixedIndex);
        }
        SpTrayFixedCombo().IsEnabled(settings.TraySource == L"fixed");
        m_settingsLoading = previous;
    }

    void MainWindow::RebuildSettingsDeviceList()
    {
        bool previous = m_settingsLoading;
        m_settingsLoading = true;
        SpTrayDeviceList().Children().Clear();
        bool multi = SettingsStore::Instance().Get().MultiTray;
        SpMultiTrayStateText().Text(winrt::hstring(
            multi ? L"开（最多 4 个）" : L"关（单图标）"));
        for (size_t index = 0; index < m_settingsDevices.size(); ++index)
        {
            auto const& device = m_settingsDevices[index];

            // 分组列表：首行上圆角、末行下圆角，中间行四角都是小圆角。
            Mux::CornerRadius rowCorners{ 8, 8, 8, 8 };
            const size_t rowCount = m_settingsDevices.size();
            if (rowCount == 1)
            {
                rowCorners = Mux::CornerRadius{ 18, 18, 18, 18 };
            }
            else if (index == 0)
            {
                rowCorners = Mux::CornerRadius{ 18, 18, 8, 8 };
            }
            else if (index + 1 == rowCount)
            {
                rowCorners = Mux::CornerRadius{ 8, 8, 18, 18 };
            }
            Controls::Border rowHost;
            rowHost.CornerRadius(rowCorners);
            rowHost.Padding(Mux::Thickness{ 10, 2, 4, 2 });
            auto const& scheme = Material::Current(IsDarkTheme());
            rowHost.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHigh)));

            Controls::Grid row;
            row.ColumnSpacing(4);
            Controls::ColumnDefinition nameColumn;
            nameColumn.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
            Controls::ColumnDefinition gripColumn;
            gripColumn.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
            row.ColumnDefinitions().Append(nameColumn);
            row.ColumnDefinitions().Append(gripColumn);

            Controls::CheckBox box;
            std::wstring text = device.Name;
            if (device.Percent >= 0)
            {
                text += L"  " + std::to_wstring(device.Percent);
            }
            box.Content(winrt::box_value(winrt::hstring(text)));
            box.Tag(winrt::box_value(winrt::hstring(device.Id)));
            box.IsChecked(SettingsStore::Instance().IsTrayDeviceEnabled(device.Id));
            box.IsEnabled(multi);
            box.Checked([this](auto const&, auto const&) { UpdateSettingsSelection(); });
            box.Unchecked([this](auto const&, auto const&) { UpdateSettingsSelection(); });
            Controls::Grid::SetColumn(box, 0);
            row.Children().Append(box);

            // 拖动重排手柄：按住后整行浮起，其他行按权重让位。
            Controls::Border gripHost;
            gripHost.Width(30);
            gripHost.Height(30);
            gripHost.CornerRadius(Mux::CornerRadius{ 15, 15, 15, 15 });
            gripHost.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
            gripHost.VerticalAlignment(Mux::VerticalAlignment::Center);
            Controls::FontIcon gripIcon;
            gripIcon.Glyph(L"\uE76F");
            gripIcon.FontSize(11);
            gripIcon.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));
            gripIcon.HorizontalAlignment(Mux::HorizontalAlignment::Center);
            gripIcon.VerticalAlignment(Mux::VerticalAlignment::Center);
            gripHost.Child(gripIcon);
            Controls::Grid::SetColumn(gripHost, 1);
            row.Children().Append(gripHost);

            gripHost.PointerPressed([this, rowHost, gripHost](auto const&, auto const& args)
            {
                auto panel = SpTrayDeviceList();
                uint32_t current = 0;
                if (panel == nullptr || !panel.Children().IndexOf(rowHost, current))
                {
                    return;
                }
                auto point = args.GetCurrentPoint(panel);
                BeginSettingsDrag(static_cast<size_t>(current), point.Position().Y);
                gripHost.CapturePointer(args.Pointer());
            });
            gripHost.PointerMoved([this](auto const&, auto const& args)
            {
                if (!m_deviceDragActive)
                {
                    return;
                }
                auto point = args.GetCurrentPoint(SpTrayDeviceList());
                MoveSettingsDrag(point.Position().Y);
            });
            gripHost.PointerReleased([this, gripHost](auto const&, auto const& args)
            {
                if (m_deviceDragActive)
                {
                    EndSettingsDrag();
                }
                gripHost.ReleasePointerCapture(args.Pointer());
            });
            gripHost.PointerCaptureLost([this](auto const&, auto const&)
            {
                if (m_deviceDragActive)
                {
                    EndSettingsDrag();
                }
            });

            rowHost.Child(row);
            SpTrayDeviceList().Children().Append(rowHost);
        }
        SpTrayHint().Text(winrt::hstring(multi
            ? L"最多显示 4 个图标；全部勾选表示显示全部设备。拖动右侧手柄调整顺序。"
            : L"关闭时只显示一个托盘图标（由上方规则决定）。拖动右侧手柄调整面板顺序。"));
        m_settingsLoading = previous;
    }

    void MainWindow::StartDeviceDragRendering()
    {
        if (m_deviceDragRenderingHooked)
        {
            return;
        }
        m_deviceDragRenderingToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&)
            {
                if (!m_deviceDragRenderingHooked)
                {
                    return;
                }
                if (m_deviceDragActive)
                {
                    TickDeviceDragMotion();
                }
                else if (!m_deviceDragSettleOffsets.empty())
                {
                    TickDeviceDragSettle();
                }
                else
                {
                    StopDeviceDragRendering();
                }
            });
        m_deviceDragRenderingHooked = true;
    }

    void MainWindow::StopDeviceDragRendering()
    {
        if (!m_deviceDragRenderingHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_deviceDragRenderingToken);
        }
        catch (...)
        {
        }
        m_deviceDragRenderingToken = {};
        m_deviceDragRenderingHooked = false;
    }

    void MainWindow::BeginSettingsDrag(size_t index, double pointerY)
    {
        auto panel = SpTrayDeviceList();
        if (panel == nullptr)
        {
            return;
        }
        m_deviceDragRows.clear();
        m_deviceDragBaseY.clear();
        m_deviceDragHeights.clear();
        for (auto const& child : panel.Children())
        {
            auto host = child.try_as<Controls::Border>();
            if (host == nullptr)
            {
                continue;
            }
            m_deviceDragRows.push_back(host);
            m_deviceDragBaseY.push_back(static_cast<double>(host.ActualOffset().y));
            m_deviceDragHeights.push_back(static_cast<double>(host.ActualHeight()));
        }
        if (index >= m_deviceDragRows.size())
        {
            return;
        }
        m_deviceDragActive = true;
        m_deviceDragFrom = index;
        m_deviceDragTarget = index;
        m_deviceDragStartY = pointerY;
        m_deviceDragDy = 0.0;
        m_deviceDragOffsets.assign(m_deviceDragRows.size(), 0.0);
        m_deviceDragTargetOffsets.assign(m_deviceDragRows.size(), 0.0);
        m_deviceDragVelocities.assign(m_deviceDragRows.size(), 0.0);
        m_deviceDragSettleOffsets.clear();
        m_deviceDragSettleVelocities.clear();
        LARGE_INTEGER dragFrequency{};
        if (QueryPerformanceFrequency(&dragFrequency))
        {
            m_deviceDragQpcFreq = dragFrequency;
        }
        QueryPerformanceCounter(&m_deviceDragLastQpc);
        m_deviceDragAccum = 0.0;
        StartDeviceDragRendering();

        auto row = m_deviceDragRows[index];
        Controls::Canvas::SetZIndex(row, 20);
        auto const& scheme = Material::Current(IsDarkTheme());
        row.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHighest)));
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(row);
            auto size = row.ActualSize();
            visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
            auto spring = visual.Compositor().CreateSpringVector3Animation();
            spring.DampingRatio(0.72f);
            spring.Period(std::chrono::milliseconds(140));
            spring.FinalValue(float3{ 1.03f, 1.03f, 1.0f });
            visual.StartAnimation(L"Scale", spring);
        }
        catch (...)
        {
        }
    }

    void MainWindow::MoveSettingsDrag(double pointerY)
    {
        if (!m_deviceDragActive || m_deviceDragFrom >= m_deviceDragRows.size())
        {
            return;
        }
        double dy = pointerY - m_deviceDragStartY;
        m_deviceDragDy = dy;
        m_deviceDragRows[m_deviceDragFrom].Translation(
            winrt::Windows::Foundation::Numerics::float3{
                0.0f, static_cast<float>(dy), 0.0f });

        double draggedCenter = m_deviceDragBaseY[m_deviceDragFrom] +
            m_deviceDragHeights[m_deviceDragFrom] / 2.0 + dy;
        size_t target = 0;
        for (size_t i = 0; i < m_deviceDragRows.size(); ++i)
        {
            if (i == m_deviceDragFrom)
            {
                continue;
            }
            if (m_deviceDragBaseY[i] + m_deviceDragHeights[i] / 2.0 < draggedCenter)
            {
                ++target;
            }
        }
        if (target == m_deviceDragTarget)
        {
            return;
        }
        m_deviceDragTarget = target;

        // 目标变了才更新让位行的目标位移；位置由 M3E fast spatial 弹簧推进，
        // 连续扫过多个槽位时不会每帧重算、也不会跳帧。
        double shift = m_deviceDragHeights[m_deviceDragFrom];
        for (size_t i = 0; i < m_deviceDragRows.size(); ++i)
        {
            if (i == m_deviceDragFrom)
            {
                continue;
            }
            double offset = 0.0;
            if (m_deviceDragFrom < target && i > m_deviceDragFrom && i <= target)
            {
                offset = -shift;
            }
            else if (m_deviceDragFrom > target && i >= target && i < m_deviceDragFrom)
            {
                offset = shift;
            }
            m_deviceDragTargetOffsets[i] = offset;
            try
            {
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(
                    m_deviceDragRows[i]);
                auto size = m_deviceDragRows[i].ActualSize();
                visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
                // 让位压扁同样走弹簧，不硬切。
                auto spring = visual.Compositor().CreateSpringVector3Animation();
                spring.DampingRatio(0.78f);
                spring.Period(std::chrono::milliseconds(150));
                spring.FinalValue(float3{
                    1.0f, offset != 0.0 ? 0.97f : 1.0f, 1.0f });
                visual.StartAnimation(L"Scale", spring);
            }
            catch (...)
            {
            }
        }
    }

    void MainWindow::TickDeviceDragMotion()
    {
        if (!m_deviceDragActive)
        {
            return;
        }
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = 0.0;
        if (m_deviceDragQpcFreq.QuadPart > 0)
        {
            dt = static_cast<double>(nowQpc.QuadPart - m_deviceDragLastQpc.QuadPart) /
                static_cast<double>(m_deviceDragQpcFreq.QuadPart);
        }
        m_deviceDragLastQpc = nowQpc;
        dt = std::clamp(dt, 0.0, 0.05);
        m_deviceDragAccum += dt;
        constexpr double step = 1.0 / 240.0;
        while (m_deviceDragAccum >= step)
        {
            m_deviceDragAccum -= step;
            for (size_t i = 0; i < m_deviceDragRows.size() &&
                i < m_deviceDragOffsets.size() &&
                i < m_deviceDragVelocities.size(); ++i)
            {
                if (i == m_deviceDragFrom)
                {
                    continue;
                }
                StepM3eFastSpatial(m_deviceDragOffsets[i], m_deviceDragVelocities[i],
                    m_deviceDragTargetOffsets[i], step);
            }
        }
        for (size_t i = 0; i < m_deviceDragRows.size() &&
            i < m_deviceDragOffsets.size() &&
            i < m_deviceDragVelocities.size(); ++i)
        {
            if (i == m_deviceDragFrom)
            {
                continue;
            }
            if (M3eFastSpatialSettled(m_deviceDragOffsets[i],
                m_deviceDragTargetOffsets[i], m_deviceDragVelocities[i]))
            {
                m_deviceDragOffsets[i] = m_deviceDragTargetOffsets[i];
                m_deviceDragVelocities[i] = 0.0;
            }
            m_deviceDragRows[i].Translation(
                winrt::Windows::Foundation::Numerics::float3{
                    0.0f, static_cast<float>(m_deviceDragOffsets[i]), 0.0f });
        }
    }

    void MainWindow::EndSettingsDrag()
    {
        if (!m_deviceDragActive || m_deviceDragFrom >= m_deviceDragRows.size())
        {
            return;
        }
        m_deviceDragActive = false;

        auto panel = SpTrayDeviceList();
        size_t from = m_deviceDragFrom;
        size_t to = m_deviceDragTarget;
        m_deviceDragSettleRow = m_deviceDragRows[from];
        if (panel == nullptr)
        {
            ResetSettingsDragVisuals();
            return;
        }

        // FLIP：先记录每一行当前的视觉位置（布局位置 + 拖动位移）。
        std::vector<double> oldTops;
        oldTops.reserve(m_deviceDragRows.size());
        for (size_t i = 0; i < m_deviceDragRows.size(); ++i)
        {
            double visualOffset = i == from ? m_deviceDragDy : m_deviceDragOffsets[i];
            oldTops.push_back(
                static_cast<double>(m_deviceDragRows[i].ActualOffset().y) + visualOffset);
        }

        // 顺序立刻提交；这一帧还被下面的 FLIP 偏移抵消，用户看不到跳变。
        CommitSettingsDrag(from, to);
        panel.UpdateLayout();

        m_deviceDragSettleOffsets.assign(m_deviceDragRows.size(), 0.0);
        m_deviceDragSettleVelocities.assign(m_deviceDragRows.size(), 0.0);
        using float3 = winrt::Windows::Foundation::Numerics::float3;
        for (size_t i = 0; i < m_deviceDragRows.size(); ++i)
        {
            double delta = oldTops[i] -
                static_cast<double>(m_deviceDragRows[i].ActualOffset().y);
            m_deviceDragSettleOffsets[i] = delta;
            m_deviceDragRows[i].Translation(float3{
                0.0f, static_cast<float>(delta), 0.0f });
            // 抬起的行和让位行都用弹簧回到 1.0，落点没有硬切。
            try
            {
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(
                    m_deviceDragRows[i]);
                auto spring = visual.Compositor().CreateSpringVector3Animation();
                spring.DampingRatio(0.72f);
                spring.Period(std::chrono::milliseconds(160));
                spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
                visual.StartAnimation(L"Scale", spring);
            }
            catch (...)
            {
            }
        }

        // 高亮在松手那一刻就交还给列表；ZIndex 保留到落位完成，避免被压住。
        auto const& scheme = Material::Current(IsDarkTheme());
        for (auto const& row : m_deviceDragRows)
        {
            if (row != nullptr)
            {
                row.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHigh)));
            }
        }

        QueryPerformanceCounter(&m_deviceDragLastQpc);
        m_deviceDragSettleAccum = 0.0;
        StartDeviceDragRendering();
    }

    void MainWindow::TickDeviceDragSettle()
    {
        if (m_deviceDragRows.empty() ||
            m_deviceDragSettleOffsets.size() != m_deviceDragRows.size())
        {
            ResetSettingsDragVisuals();
            return;
        }
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = 0.0;
        if (m_deviceDragQpcFreq.QuadPart > 0)
        {
            dt = static_cast<double>(nowQpc.QuadPart - m_deviceDragLastQpc.QuadPart) /
                static_cast<double>(m_deviceDragQpcFreq.QuadPart);
        }
        m_deviceDragLastQpc = nowQpc;
        dt = std::clamp(dt, 0.0, 0.05);
        m_deviceDragSettleAccum += dt;
        constexpr double step = 1.0 / 240.0;
        while (m_deviceDragSettleAccum >= step)
        {
            m_deviceDragSettleAccum -= step;
            for (size_t i = 0; i < m_deviceDragSettleOffsets.size(); ++i)
            {
                StepM3eDefaultSpatial(m_deviceDragSettleOffsets[i],
                    m_deviceDragSettleVelocities[i], 0.0, step);
            }
        }
        bool moving = false;
        for (size_t i = 0; i < m_deviceDragSettleOffsets.size(); ++i)
        {
            if (M3eDefaultSpatialSettled(m_deviceDragSettleOffsets[i], 0.0,
                m_deviceDragSettleVelocities[i]))
            {
                m_deviceDragSettleOffsets[i] = 0.0;
                m_deviceDragSettleVelocities[i] = 0.0;
            }
            else
            {
                moving = true;
            }
            m_deviceDragRows[i].Translation(
                winrt::Windows::Foundation::Numerics::float3{
                    0.0f, static_cast<float>(m_deviceDragSettleOffsets[i]), 0.0f });
        }
        if (!moving)
        {
            ResetSettingsDragVisuals();
        }
    }

    void MainWindow::CommitSettingsDrag(size_t from, size_t to)
    {
        auto panel = SpTrayDeviceList();
        auto dragged = m_deviceDragSettleRow;
        if (from != to && from < m_settingsDevices.size() &&
            panel != nullptr && dragged != nullptr)
        {
            auto moved = m_settingsDevices[from];
            m_settingsDevices.erase(m_settingsDevices.begin() + from);
            size_t insertAt = std::min(to, m_settingsDevices.size());
            m_settingsDevices.insert(m_settingsDevices.begin() + insertAt, moved);

            // 直接重排现有行，不重建整个设置页：拖完没有卡顿，滚动位置也不会跳。
            uint32_t oldIndex = 0;
            bool found = false;
            for (uint32_t index = 0; index < panel.Children().Size(); ++index)
            {
                if (panel.Children().GetAt(index) == dragged)
                {
                    oldIndex = index;
                    found = true;
                    break;
                }
            }
            if (found)
            {
                panel.Children().RemoveAt(oldIndex);
                uint32_t target = std::min<uint32_t>(
                    static_cast<uint32_t>(to), panel.Children().Size());
                panel.Children().InsertAt(target, dragged);
            }

            for (uint32_t index = 0; index < panel.Children().Size(); ++index)
            {
                auto host = panel.Children().GetAt(index).try_as<Controls::Border>();
                if (host == nullptr)
                {
                    continue;
                }
                const uint32_t count = panel.Children().Size();
                Mux::CornerRadius corners{ 8, 8, 8, 8 };
                if (count == 1)
                {
                    corners = Mux::CornerRadius{ 18, 18, 18, 18 };
                }
                else if (index == 0)
                {
                    corners = Mux::CornerRadius{ 18, 18, 8, 8 };
                }
                else if (index + 1 == count)
                {
                    corners = Mux::CornerRadius{ 8, 8, 18, 18 };
                }
                host.CornerRadius(corners);
            }

            std::vector<std::wstring> order;
            for (auto const& device : m_settingsDevices)
            {
                order.push_back(device.Id);
            }
            AppSettings settings = SettingsStore::Instance().Get();
            settings.DeviceOrder = order;
            SettingsStore::Instance().Set(settings);
            // 设备顺序已变：两个 ComboBox 还按旧索引映射，必须重建，
            // 否则后续写入的 TrayDeviceId/DPI 会落到别的设备上。
            RebuildSettingsTrayOptions();
            RebuildSettingsDpiSection();
        }
    }

    void MainWindow::ResetSettingsDragVisuals()
    {
        auto const& scheme = Material::Current(IsDarkTheme());
        for (auto const& row : m_deviceDragRows)
        {
            if (row == nullptr)
            {
                continue;
            }
            row.Translation(winrt::Windows::Foundation::Numerics::float3{ 0.0f, 0.0f, 0.0f });
            Controls::Canvas::SetZIndex(row, 0);
            row.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHigh)));
            try
            {
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(row);
                visual.StopAnimation(L"Scale");
                visual.Scale(winrt::Windows::Foundation::Numerics::float3{ 1.0f, 1.0f, 1.0f });
            }
            catch (...)
            {
            }
        }
        StopDeviceDragRendering();
        m_deviceDragRows.clear();
        m_deviceDragBaseY.clear();
        m_deviceDragHeights.clear();
        m_deviceDragOffsets.clear();
        m_deviceDragTargetOffsets.clear();
        m_deviceDragVelocities.clear();
        m_deviceDragSettleOffsets.clear();
        m_deviceDragSettleVelocities.clear();
        m_deviceDragSettleRow = nullptr;
        m_deviceDragActive = false;
        m_deviceDragFrom = 0;
        m_deviceDragTarget = 0;
    }

    void MainWindow::ApplyMultiTrayState(bool on)
    {
        AppSettings settings = SettingsStore::Instance().Get();
        if (settings.MultiTray != on)
        {
            settings.MultiTray = on;
            if (on && settings.TrayDeviceIds.empty())
            {
                for (auto const& device : m_settingsDevices)
                {
                    settings.TrayDeviceIds.push_back(device.Id);
                }
            }
            SettingsStore::Instance().Set(settings);
        }
        UpdateMultiTrayVisuals(on, true);
        // 列表重建会触发整页布局，放到动画之后再跑，否则会抢掉前几帧。
        if (m_switchRebuildTimer == nullptr)
        {
            m_switchRebuildTimer = m_dispatcher.CreateTimer();
            m_switchRebuildTimer.Interval(std::chrono::milliseconds(120));
            m_switchRebuildTimer.IsRepeating(false);
            m_switchRebuildTimer.Tick([this](auto const&, auto const&)
            {
                m_switchRebuildTimer.Stop();
                RebuildSettingsTrayOptions();
                RebuildSettingsDeviceList();
            });
        }
        m_switchRebuildTimer.Stop();
        m_switchRebuildTimer.Start();
    }

    void MainWindow::AnimateSwitchPress(bool pressed)
    {
        if (!MotionEnabled())
        {
            return;
        }
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto thumb = SpMultiTrayThumb();
            auto track = SpMultiTrayTrack();
            // 拇指朝行进方向拉伸：左态固定左缘、右态固定右缘，不越出轨道。
            double thumbX = SpMultiTrayThumbTranslate().X();
            auto thumbVisual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(thumb);
            auto thumbSize = thumb.ActualSize();
            float centerX = thumbX > 10.0 ? thumbSize.x : 0.0f;
            thumbVisual.CenterPoint(float3{ centerX, thumbSize.y / 2.0f, 0.0f });
            auto compositor = thumbVisual.Compositor();
            auto thumbSpring = compositor.CreateSpringVector3Animation();
            thumbSpring.DampingRatio(0.62f);
            thumbSpring.Period(std::chrono::milliseconds(55));
            thumbSpring.FinalValue(pressed ? float3{ 1.24f, 1.0f, 1.0f } : float3{ 1.0f, 1.0f, 1.0f });
            thumbVisual.StartAnimation(L"Scale", thumbSpring);

            auto trackVisual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(track);
            auto trackSize = track.ActualSize();
            trackVisual.CenterPoint(float3{ trackSize.x / 2.0f, trackSize.y / 2.0f, 0.0f });
            auto trackSpring = compositor.CreateSpringVector3Animation();
            trackSpring.DampingRatio(0.7f);
            trackSpring.Period(std::chrono::milliseconds(55));
            trackSpring.FinalValue(pressed ? float3{ 1.0f, 0.94f, 1.0f } : float3{ 1.0f, 1.0f, 1.0f });
            trackVisual.StartAnimation(L"Scale", trackSpring);
        }
        catch (...)
        {
        }
    }

    void MainWindow::AnimateDarkModeSwitchPress(bool pressed)
    {
        if (!MotionEnabled())
        {
            return;
        }
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto thumb = SpDarkModeThumb();
            auto track = SpDarkModeTrack();
            if (thumb == nullptr || track == nullptr)
            {
                return;
            }
            auto thumbVisual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(thumb);
            auto thumbSize = thumb.ActualSize();
            // 与多托盘开关同一套判断：thumb 朝行进方向拉伸，固定远侧边缘。
            float centerX = SpDarkModeThumbTranslate().X() > 10.0 ? thumbSize.x : 0.0f;
            thumbVisual.CenterPoint(float3{ centerX, thumbSize.y / 2.0f, 0.0f });
            auto compositor = thumbVisual.Compositor();
            auto thumbSpring = compositor.CreateSpringVector3Animation();
            thumbSpring.DampingRatio(0.62f);
            thumbSpring.Period(std::chrono::milliseconds(55));
            thumbSpring.FinalValue(pressed
                ? float3{ 1.24f, 1.0f, 1.0f } : float3{ 1.0f, 1.0f, 1.0f });
            thumbVisual.StartAnimation(L"Scale", thumbSpring);

            auto trackVisual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(track);
            auto trackSize = track.ActualSize();
            trackVisual.CenterPoint(float3{ trackSize.x / 2.0f, trackSize.y / 2.0f, 0.0f });
            auto trackSpring = compositor.CreateSpringVector3Animation();
            trackSpring.DampingRatio(0.7f);
            trackSpring.Period(std::chrono::milliseconds(55));
            trackSpring.FinalValue(pressed
                ? float3{ 1.0f, 0.94f, 1.0f } : float3{ 1.0f, 1.0f, 1.0f });
            trackVisual.StartAnimation(L"Scale", trackSpring);
        }
        catch (...)
        {
        }
    }

    void MainWindow::UpdateDarkModeVisuals(bool animate)
    {
        auto track = SpDarkModeTrack();
        auto thumb = SpDarkModeThumb();
        if (track == nullptr || thumb == nullptr)
        {
            return;
        }
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);

        // 与多托盘开关完全同一套：直接上色，不做颜色动画。
        // 之前给 BorderBrush 做 ColorAnimation，ThemeResource 共享 brush
        // 会卡在旧的 Outline 色，选中时轨道外多出一圈深色边框。
        track.Background(SolidColorBrush(ToUiColor(
            dark ? scheme.Primary : scheme.SurfaceContainerHighest)));
        track.BorderBrush(SolidColorBrush(ToUiColor(
            dark ? scheme.Primary : scheme.Outline)));
        thumb.Background(SolidColorBrush(ToUiColor(
            dark ? scheme.OnPrimary : scheme.Outline)));
        // M3 Switch：未选中 handle 16，选中 24。
        double darkThumbSize = dark ? 24.0 : 16.0;
        thumb.Width(darkThumbSize);
        thumb.Height(darkThumbSize);
        thumb.CornerRadius(Mux::CornerRadius{
            darkThumbSize / 2.0, darkThumbSize / 2.0,
            darkThumbSize / 2.0, darkThumbSize / 2.0 });
        // 和托盘开关完全一致：选中时 thumb 里有 check。
        if (auto check = SpDarkModeCheck())
        {
            check.Foreground(SolidColorBrush(ToUiColor(scheme.Primary)));
            check.Opacity(dark ? 1.0 : 0.0);
        }

        // 和多托盘开关完全同一套：90ms emphasized 逐帧推进 thumb，
        // 不用合成器 Offset，避免两个开关手感不一致。
        double target = dark ? 16.0 : 0.0;
        if (!animate || !MotionEnabled())
        {
            SpDarkModeThumbTranslate().X(target);
        }
        else
        {
            m_darkThumbFrom = SpDarkModeThumbTranslate().X();
            m_darkThumbTo = target;
            m_darkThumbStartTick = GetTickCount64();
            if (!m_darkThumbRenderingHooked)
            {
                m_darkThumbRenderingToken = Mux::Media::CompositionTarget::Rendering(
                    [this](auto const&, auto const&) { TickDarkThumbAnimation(); });
                m_darkThumbRenderingHooked = true;
            }
        }

        auto const& settings = SettingsStore::Instance().Get();
        std::wstring state;
        if (settings.ThemeMode.empty())
        {
            state = dark ? L"跟随系统 · 深色" : L"跟随系统 · 浅色";
        }
        else
        {
            state = dark ? L"深色" : L"浅色";
        }
        SpDarkModeStateText().Text(winrt::hstring(state));
    }

    void MainWindow::ToggleDarkMode()
    {
        auto settings = SettingsStore::Instance().Get();
        bool dark = IsDarkTheme();
        settings.ThemeMode = dark ? L"light" : L"dark";
        SettingsStore::Instance().Set(settings);
        ApplyThemeMode();
    }

    void MainWindow::ApplyThemeMode()
    {
        auto const& mode = SettingsStore::Instance().Get().ThemeMode;
        Mux::ElementTheme theme = Mux::ElementTheme::Default;
        if (mode == L"dark")
        {
            theme = Mux::ElementTheme::Dark;
        }
        else if (mode == L"light")
        {
            theme = Mux::ElementTheme::Light;
        }
        try
        {
            RootGrid().RequestedTheme(theme);
        }
        catch (...)
        {
        }
        Material::ApplyToResourcesWithSeed(EffectiveAccentSeed(), IsDarkTheme());
        // RefreshMaterialVisuals 内部已经带动画刷新开关；这里不要重复调用，
        // 否则第二次 StopAnimation 会把刚起步的弹簧截断，看起来像没动画。
        RefreshMaterialVisuals();
    }

    void MainWindow::AnimateSwitchCheck(bool on)
    {
        auto check = SpMultiTrayCheck();
        if (check == nullptr)
        {
            return;
        }
        check.Opacity(on ? 1.0 : 0.0);
        if (!MotionEnabled())
        {
            return;
        }
        try
        {
            using float2 = winrt::Windows::Foundation::Numerics::float2;
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(check);
            auto size = check.ActualSize();
            if (size.x < 1.0f)
            {
                size = float2{ 12.0f, 12.0f };
            }
            visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
            auto compositor = visual.Compositor();
            auto easing = compositor.CreateCubicBezierEasingFunction(
                float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });
            auto scale = compositor.CreateVector3KeyFrameAnimation();
            if (on)
            {
                scale.InsertKeyFrame(0.0f, float3{ 0.4f, 0.4f, 1.0f });
                scale.InsertKeyFrame(0.65f, float3{ 1.08f, 1.08f, 1.0f }, easing);
                scale.InsertKeyFrame(1.0f, float3{ 1.0f, 1.0f, 1.0f }, easing);
            }
            else
            {
                scale.InsertKeyFrame(0.0f, float3{ 1.0f, 1.0f, 1.0f });
                scale.InsertKeyFrame(1.0f, float3{ 0.4f, 0.4f, 1.0f }, easing);
            }
            scale.Duration(std::chrono::milliseconds(220));
            visual.StartAnimation(L"Scale", scale);

            auto rotate = compositor.CreateScalarKeyFrameAnimation();
            rotate.InsertKeyFrame(0.0f, on ? -45.0f : 0.0f);
            rotate.InsertKeyFrame(1.0f, on ? 0.0f : 45.0f, easing);
            rotate.Duration(std::chrono::milliseconds(220));
            visual.StartAnimation(L"RotationAngleInDegrees", rotate);
        }
        catch (...)
        {
        }
    }

    void MainWindow::UpdateNotificationSettings(bool animate, bool animateChips)
    {
        auto track = SpNotifyLowTrack();
        auto thumb = SpNotifyLowThumb();
        if (track == nullptr || thumb == nullptr)
        {
            return;
        }
        auto const& settings = SettingsStore::Instance().Get();
        bool on = settings.NotifyLowEnabled;
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);

        track.Background(SolidColorBrush(ToUiColor(
            on ? scheme.Primary : scheme.SurfaceContainerHighest)));
        // M3E 关闭态必须有外轨道：2px Outline；打开态描边与 Primary 填充同色。
        track.BorderBrush(SolidColorBrush(ToUiColor(
            on ? scheme.Primary : scheme.Outline)));
        track.BorderThickness(Mux::Thickness{ 2, 2, 2, 2 });
        thumb.BorderThickness(Mux::Thickness{ 0 });
        thumb.Background(SolidColorBrush(ToUiColor(
            on ? scheme.OnPrimary : scheme.Outline)));
        double thumbSize = on ? 24.0 : 16.0;
        thumb.Width(thumbSize);
        thumb.Height(thumbSize);
        thumb.CornerRadius(Mux::CornerRadius{
            static_cast<float>(thumbSize / 2.0), static_cast<float>(thumbSize / 2.0),
            static_cast<float>(thumbSize / 2.0), static_cast<float>(thumbSize / 2.0) });
        if (auto check = SpNotifyLowCheck())
        {
            check.Foreground(SolidColorBrush(ToUiColor(scheme.Primary)));
            if (animate)
            {
                AnimateNotifySwitchCheck(on);
            }
            else
            {
                check.Opacity(on ? 1.0 : 0.0);
            }
        }
        SpNotifyStateText().Text(winrt::hstring(
            std::wstring(on ? L"开" : L"关") + L" · " + std::to_wstring(settings.NotifyThreshold)));
        SpNotifyThresholdText().Text(winrt::hstring(std::to_wstring(settings.NotifyThreshold)));

        auto paintChip = [&](Controls::Button const& chip, Controls::FontIcon const& check, bool selected)
        {
            if (chip == nullptr)
            {
                return;
            }
            chip.Background(SolidColorBrush(ToUiColor(
                selected ? scheme.SecondaryContainer : scheme.SurfaceContainerHighest)));
            chip.Foreground(SolidColorBrush(ToUiColor(
                selected ? scheme.OnSecondaryContainer : scheme.OnSurfaceVariant)));
            if (check != nullptr)
            {
                check.Visibility(selected ? Mux::Visibility::Visible : Mux::Visibility::Collapsed);
            }
        };
        paintChip(SpNotifyChargingChip(), SpNotifyChargingCheck(), settings.NotifyCharging);
        paintChip(SpNotifyChargedChip(), SpNotifyChargedCheck(), settings.NotifyCharged);
        double chargingRadius = settings.NotifyCharging ? 8.0 : 16.0;
        double chargedRadius = settings.NotifyCharged ? 8.0 : 16.0;
        if (m_notifyChipRadiusTargets.size() == 2)
        {
            m_notifyChipRadiusTargets[0] = chargingRadius;
            m_notifyChipRadiusTargets[1] = chargedRadius;
            if (animateChips && MotionEnabled())
            {
                // 胶囊↔圆角矩形用弹簧，与点击挤压共用 Rendering + QPC。
                StartNotifyChipRendering();
            }
            else
            {
                for (size_t index = 0; index < 2; ++index)
                {
                    m_notifyChipRadius[index] = m_notifyChipRadiusTargets[index];
                    m_notifyChipRadiusVelocity[index] = 0.0;
                    auto button = index == 0 ? SpNotifyChargingChip() : SpNotifyChargedChip();
                    if (button != nullptr)
                    {
                        double radius = m_notifyChipRadius[index];
                        button.CornerRadius(Mux::CornerRadius{
                            static_cast<float>(radius), static_cast<float>(radius),
                            static_cast<float>(radius), static_cast<float>(radius) });
                    }
                }
            }
        }

        double target = on ? 16.0 : 0.0;
        if (!animate || !MotionEnabled())
        {
            if (m_notifySwitchRenderingHooked)
            {
                try
                {
                    Mux::Media::CompositionTarget::Rendering(m_notifySwitchRenderingToken);
                }
                catch (...)
                {
                }
                m_notifySwitchRenderingHooked = false;
            }
            SpNotifyLowThumbTranslate().X(target);
            return;
        }
        m_notifySwitchFrom = SpNotifyLowThumbTranslate().X();
        m_notifySwitchTo = target;
        m_notifySwitchStart = GetTickCount64();
        if (!m_notifySwitchRenderingHooked)
        {
            m_notifySwitchRenderingToken = Mux::Media::CompositionTarget::Rendering(
                [this](auto const&, auto const&) { TickNotifySwitchAnimation(); });
            m_notifySwitchRenderingHooked = true;
        }
    }

    void MainWindow::TickNotifySwitchAnimation()
    {
        if (!m_notifySwitchRenderingHooked)
        {
            return;
        }
        double t = std::clamp(
            static_cast<double>(GetTickCount64() - m_notifySwitchStart) / 90.0, 0.0, 1.0);
        double eased = EaseEmphasized(t);
        SpNotifyLowThumbTranslate().X(
            m_notifySwitchFrom + (m_notifySwitchTo - m_notifySwitchFrom) * eased);
        if (t >= 1.0)
        {
            SpNotifyLowThumbTranslate().X(m_notifySwitchTo);
            try
            {
                Mux::Media::CompositionTarget::Rendering(m_notifySwitchRenderingToken);
            }
            catch (...)
            {
            }
            m_notifySwitchRenderingHooked = false;
        }
    }

    void MainWindow::AnimateNotifySwitchCheck(bool on)
    {
        auto check = SpNotifyLowCheck();
        if (check == nullptr)
        {
            return;
        }
        check.Opacity(on ? 1.0 : 0.0);
        if (!MotionEnabled())
        {
            return;
        }
        try
        {
            using float2 = winrt::Windows::Foundation::Numerics::float2;
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(check);
            auto size = check.ActualSize();
            if (size.x < 1.0f)
            {
                size = float2{ 12.0f, 12.0f };
            }
            visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
            auto compositor = visual.Compositor();
            auto easing = compositor.CreateCubicBezierEasingFunction(
                float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });
            auto scale = compositor.CreateVector3KeyFrameAnimation();
            if (on)
            {
                scale.InsertKeyFrame(0.0f, float3{ 0.4f, 0.4f, 1.0f });
                scale.InsertKeyFrame(0.65f, float3{ 1.08f, 1.08f, 1.0f }, easing);
                scale.InsertKeyFrame(1.0f, float3{ 1.0f, 1.0f, 1.0f }, easing);
            }
            else
            {
                scale.InsertKeyFrame(0.0f, float3{ 1.0f, 1.0f, 1.0f });
                scale.InsertKeyFrame(1.0f, float3{ 0.4f, 0.4f, 1.0f }, easing);
            }
            scale.Duration(std::chrono::milliseconds(220));
            visual.StartAnimation(L"Scale", scale);

            auto rotate = compositor.CreateScalarKeyFrameAnimation();
            rotate.InsertKeyFrame(0.0f, on ? -45.0f : 0.0f);
            rotate.InsertKeyFrame(1.0f, on ? 0.0f : 45.0f, easing);
            rotate.Duration(std::chrono::milliseconds(220));
            visual.StartAnimation(L"RotationAngleInDegrees", rotate);
        }
        catch (...)
        {
        }
    }

    void MainWindow::AnimateNotifySwitchPress(bool pressed)
    {
        if (!MotionEnabled())
        {
            return;
        }
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto thumb = SpNotifyLowThumb();
            auto track = SpNotifyLowTrack();
            if (thumb == nullptr || track == nullptr)
            {
                return;
            }
            bool on = SettingsStore::Instance().Get().NotifyLowEnabled;
            auto thumbVisual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(thumb);
            auto thumbSize = thumb.ActualSize();
            float centerX = on ? thumbSize.x : 0.0f;
            thumbVisual.CenterPoint(float3{ centerX, thumbSize.y / 2.0f, 0.0f });
            auto compositor = thumbVisual.Compositor();
            auto thumbSpring = compositor.CreateSpringVector3Animation();
            thumbSpring.DampingRatio(0.62f);
            thumbSpring.Period(std::chrono::milliseconds(55));
            thumbSpring.FinalValue(pressed ? float3{ 1.24f, 1.0f, 1.0f } : float3{ 1.0f, 1.0f, 1.0f });
            thumbVisual.StartAnimation(L"Scale", thumbSpring);

            auto trackVisual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(track);
            auto trackSize = track.ActualSize();
            trackVisual.CenterPoint(float3{ trackSize.x / 2.0f, trackSize.y / 2.0f, 0.0f });
            auto trackSpring = compositor.CreateSpringVector3Animation();
            trackSpring.DampingRatio(0.7f);
            trackSpring.Period(std::chrono::milliseconds(55));
            trackSpring.FinalValue(pressed ? float3{ 1.0f, 0.94f, 1.0f } : float3{ 1.0f, 1.0f, 1.0f });
            trackVisual.StartAnimation(L"Scale", trackSpring);
        }
        catch (...)
        {
        }
    }

    void MainWindow::AttachNotifyChipRow()
    {
        m_notifyChipRow = SpNotifyChipRow();
        m_notifyChipButtons = { SpNotifyChargingChip(), SpNotifyChargedChip() };
        if (m_notifyChipRow == nullptr || m_notifyChipButtons.size() != 2 ||
            m_notifyChipButtons[0] == nullptr || m_notifyChipButtons[1] == nullptr)
        {
            return;
        }
        m_notifyChipValues.assign(2, 1.0);
        m_notifyChipVelocity.assign(2, 0.0);
        m_notifyChipTargets.assign(2, 1.0);
        m_notifyChipRadius.assign(2, 16.0);
        m_notifyChipRadiusVelocity.assign(2, 0.0);
        m_notifyChipRadiusTargets.assign(2, 16.0);
        m_notifyChipScales.assign(2, nullptr);
        m_notifyChipScaleX.assign(2, 1.0);
        m_notifyChipScaleXVelocity.assign(2, 0.0);
        m_notifyChipScaleXTargets.assign(2, 1.0);
        m_notifyChipScaleY.assign(2, 1.0);
        m_notifyChipScaleYVelocity.assign(2, 0.0);
        m_notifyChipScaleYTargets.assign(2, 1.0);

        for (size_t index = 0; index < m_notifyChipButtons.size(); ++index)
        {
            auto button = m_notifyChipButtons[index];
            Mux::Media::ScaleTransform scale;
            scale.CenterX(0.5);
            scale.CenterY(0.5);
            button.RenderTransform(scale);
            button.RenderTransformOrigin(winrt::Windows::Foundation::Point{ 0.5f, 0.5f });
            m_notifyChipScales[index] = scale;

            int target = static_cast<int>(index);
            auto pressed = Mux::Input::PointerEventHandler(
                [this, target](auto const&, auto const&) { NotifyChipPress(target); });
            button.AddHandler(Mux::UIElement::PointerPressedEvent(),
                winrt::box_value(pressed), true);
        }
    }

    void MainWindow::NotifyChipPress(int index)
    {
        if (!MotionEnabled() || index < 0 || index >= 2)
        {
            return;
        }
        m_notifyChipPressed = index;
        m_notifyChipSqueezeUntil = GetTickCount64() + 180;
        for (int i = 0; i < 2; ++i)
        {
            bool pressed = i == index;
            m_notifyChipTargets[i] = pressed ? 1.10 : 0.90;
            m_notifyChipScaleXTargets[i] = pressed ? 1.02 : 0.985;
            m_notifyChipScaleYTargets[i] = pressed ? 0.94 : 1.0;
        }
        StartNotifyChipRendering();
    }

    void MainWindow::StartNotifyChipRendering()
    {
        if (m_notifyChipRenderingHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency))
        {
            m_notifyChipQpcFreq = frequency;
        }
        QueryPerformanceCounter(&m_notifyChipLastQpc);
        m_notifyChipAccum = 0.0;
        m_notifyChipRenderingToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&) { TickNotifyChipRow(); });
        m_notifyChipRenderingHooked = true;
    }

    void MainWindow::StopNotifyChipRendering()
    {
        if (!m_notifyChipRenderingHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_notifyChipRenderingToken);
        }
        catch (...)
        {
        }
        m_notifyChipRenderingHooked = false;
    }

    void MainWindow::ResetNotifyChipRow()
    {
        StopNotifyChipRendering();
        m_notifyChipPressed = -1;
        m_notifyChipSqueezeUntil = 0;
        for (size_t i = 0; i < m_notifyChipValues.size(); ++i)
        {
            m_notifyChipValues[i] = 1.0;
            m_notifyChipVelocity[i] = 0.0;
            m_notifyChipTargets[i] = 1.0;
            m_notifyChipRadiusVelocity[i] = 0.0;
            m_notifyChipScaleX[i] = 1.0;
            m_notifyChipScaleXVelocity[i] = 0.0;
            m_notifyChipScaleXTargets[i] = 1.0;
            m_notifyChipScaleY[i] = 1.0;
            m_notifyChipScaleYVelocity[i] = 0.0;
            m_notifyChipScaleYTargets[i] = 1.0;
            if (i < m_notifyChipScales.size() && m_notifyChipScales[i] != nullptr)
            {
                m_notifyChipScales[i].ScaleX(1.0);
                m_notifyChipScales[i].ScaleY(1.0);
            }
        }
        if (m_notifyChipRow != nullptr)
        {
            auto columns = m_notifyChipRow.ColumnDefinitions();
            for (uint32_t i = 0; i < columns.Size(); ++i)
            {
                columns.GetAt(i).Width(Mux::GridLength(1.0, Mux::GridUnitType::Star));
            }
        }
    }

    void MainWindow::TickNotifyChipRow()
    {
        if (!m_notifyChipRenderingHooked)
        {
            return;
        }
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = static_cast<double>(nowQpc.QuadPart - m_notifyChipLastQpc.QuadPart) /
            static_cast<double>(m_notifyChipQpcFreq.QuadPart);
        m_notifyChipLastQpc = nowQpc;
        if (dt <= 0.0)
        {
            return;
        }
        dt = std::min(dt, 0.05);
        uint64_t nowTick = GetTickCount64();
        if (m_notifyChipSqueezeUntil != 0 && nowTick >= m_notifyChipSqueezeUntil)
        {
            m_notifyChipSqueezeUntil = 0;
            m_notifyChipPressed = -1;
            for (int i = 0; i < 2; ++i)
            {
                m_notifyChipTargets[i] = 1.0;
                m_notifyChipScaleXTargets[i] = 1.0;
                m_notifyChipScaleYTargets[i] = 1.0;
            }
        }

        m_notifyChipAccum += dt;
        constexpr double step = 1.0 / 240.0;
        bool moving = false;
        while (m_notifyChipAccum >= step)
        {
            m_notifyChipAccum -= step;
            auto spring = [step](double& value, double& velocity, double target,
                double stiffness, double dampingRatio)
            {
                double damping = 2.0 * dampingRatio * std::sqrt(stiffness);
                double accel = -stiffness * (value - target) - damping * velocity;
                velocity += accel * step;
                value += velocity * step;
            };
            constexpr double weightStiffness = 500.0;
            constexpr double radiusStiffness = 700.0;
            constexpr double scaleStiffness = 650.0;
            for (size_t i = 0; i < 2; ++i)
            {
                spring(m_notifyChipValues[i], m_notifyChipVelocity[i],
                    m_notifyChipTargets[i], weightStiffness, 0.55);
                spring(m_notifyChipRadius[i], m_notifyChipRadiusVelocity[i],
                    m_notifyChipRadiusTargets[i], radiusStiffness, 0.78);
                spring(m_notifyChipScaleX[i], m_notifyChipScaleXVelocity[i],
                    m_notifyChipScaleXTargets[i], scaleStiffness, 0.7);
                spring(m_notifyChipScaleY[i], m_notifyChipScaleYVelocity[i],
                    m_notifyChipScaleYTargets[i], scaleStiffness, 0.6);
                m_notifyChipValues[i] = std::clamp(m_notifyChipValues[i], 0.5, 1.6);
                m_notifyChipRadius[i] = std::clamp(m_notifyChipRadius[i], 7.0, 18.0);
                m_notifyChipScaleX[i] = std::clamp(m_notifyChipScaleX[i], 0.94, 1.1);
                m_notifyChipScaleY[i] = std::clamp(m_notifyChipScaleY[i], 0.88, 1.06);
            }
        }

        if (m_notifyChipRow != nullptr)
        {
            auto columns = m_notifyChipRow.ColumnDefinitions();
            for (size_t i = 0; i < 2 && i < columns.Size(); ++i)
            {
                columns.GetAt(static_cast<uint32_t>(i)).Width(
                    Mux::GridLength(std::max(0.05, m_notifyChipValues[i]),
                        Mux::GridUnitType::Star));
            }
        }
        for (size_t i = 0; i < 2 && i < m_notifyChipButtons.size(); ++i)
        {
            auto button = m_notifyChipButtons[i];
            if (button != nullptr)
            {
                double radius = m_notifyChipRadius[i];
                button.CornerRadius(Mux::CornerRadius{
                    static_cast<float>(radius), static_cast<float>(radius),
                    static_cast<float>(radius), static_cast<float>(radius) });
            }
            if (i < m_notifyChipScales.size() && m_notifyChipScales[i] != nullptr)
            {
                m_notifyChipScales[i].ScaleX(m_notifyChipScaleX[i]);
                m_notifyChipScales[i].ScaleY(m_notifyChipScaleY[i]);
            }
            if (std::abs(m_notifyChipVelocity[i]) > 0.001 ||
                std::abs(m_notifyChipValues[i] - m_notifyChipTargets[i]) > 0.001 ||
                std::abs(m_notifyChipRadiusVelocity[i]) > 0.001 ||
                std::abs(m_notifyChipRadius[i] - m_notifyChipRadiusTargets[i]) > 0.001 ||
                std::abs(m_notifyChipScaleXVelocity[i]) > 0.001 ||
                std::abs(m_notifyChipScaleX[i] - m_notifyChipScaleXTargets[i]) > 0.001 ||
                std::abs(m_notifyChipScaleYVelocity[i]) > 0.001 ||
                std::abs(m_notifyChipScaleY[i] - m_notifyChipScaleYTargets[i]) > 0.001)
            {
                moving = true;
            }
        }
        if (!moving && m_notifyChipSqueezeUntil == 0)
        {
            StopNotifyChipRendering();
        }
    }

    void MainWindow::AdjustNotifyThreshold(int delta)
    {
        auto settings = SettingsStore::Instance().Get();
        int next = std::clamp(settings.NotifyThreshold + delta, 5, 50);
        if (next == settings.NotifyThreshold)
        {
            return;
        }
        settings.NotifyThreshold = next;
        SettingsStore::Instance().Set(settings);
        UpdateNotificationSettings(false);
    }

    void MainWindow::UpdateMultiTrayVisuals(bool on, bool animate)
    {
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);
        SpMultiTrayTrack().Background(SolidColorBrush(ToUiColor(
            on ? scheme.Primary : scheme.SurfaceContainerHighest)));
        SpMultiTrayTrack().BorderBrush(SolidColorBrush(ToUiColor(
            on ? scheme.Primary : scheme.Outline)));
        SpMultiTrayThumb().Background(SolidColorBrush(ToUiColor(
            on ? scheme.OnPrimary : scheme.Outline)));
        // M3 Switch：未选中 handle 16，选中 24。
        double trayThumbSize = on ? 24.0 : 16.0;
        SpMultiTrayThumb().Width(trayThumbSize);
        SpMultiTrayThumb().Height(trayThumbSize);
        SpMultiTrayThumb().CornerRadius(Mux::CornerRadius{
            trayThumbSize / 2.0, trayThumbSize / 2.0,
            trayThumbSize / 2.0, trayThumbSize / 2.0 });
        SpMultiTrayCheck().Foreground(SolidColorBrush(ToUiColor(scheme.Primary)));
        if (animate)
        {
            AnimateSwitchCheck(on);
        }
        else
        {
            SpMultiTrayCheck().Opacity(on ? 1.0 : 0.0);
        }
        SpMultiTrayStateText().Text(winrt::hstring(
            on ? L"开（最多 4 个）" : L"关（单图标）"));

        double target = on ? 16.0 : 0.0;
        if (!animate || !MotionEnabled())
        {
            SpMultiTrayThumbTranslate().X(target);
            return;
        }
        // 从当前实际位置出发：动画中途再次点击时直接反向，不会跳回起点。
        m_switchFrom = SpMultiTrayThumbTranslate().X();
        m_switchTo = target;
        m_switchStartTick = GetTickCount64();
        if (!m_switchRenderingHooked)
        {
            m_switchRenderingToken = Mux::Media::CompositionTarget::Rendering(
                [this](auto const&, auto const&) { TickSwitchAnimation(); });
            m_switchRenderingHooked = true;
        }
    }

    void MainWindow::TickSwitchAnimation()
    {
        if (!m_switchRenderingHooked)
        {
            return;
        }
        double t = std::clamp(
            static_cast<double>(GetTickCount64() - m_switchStartTick) / 90.0, 0.0, 1.0);
        double eased = EaseEmphasized(t);
        SpMultiTrayThumbTranslate().X(m_switchFrom + (m_switchTo - m_switchFrom) * eased);
        if (t >= 1.0)
        {
            SpMultiTrayThumbTranslate().X(m_switchTo);
            try
            {
                Mux::Media::CompositionTarget::Rendering(m_switchRenderingToken);
            }
            catch (...)
            {
            }
            m_switchRenderingHooked = false;
        }
    }

    void MainWindow::TickDarkThumbAnimation()
    {
        if (!m_darkThumbRenderingHooked)
        {
            return;
        }
        double t = std::clamp(
            static_cast<double>(GetTickCount64() - m_darkThumbStartTick) / 90.0, 0.0, 1.0);
        double eased = EaseEmphasized(t);
        SpDarkModeThumbTranslate().X(
            m_darkThumbFrom + (m_darkThumbTo - m_darkThumbFrom) * eased);
        if (t >= 1.0)
        {
            SpDarkModeThumbTranslate().X(m_darkThumbTo);
            try
            {
                Mux::Media::CompositionTarget::Rendering(m_darkThumbRenderingToken);
            }
            catch (...)
            {
            }
            m_darkThumbRenderingHooked = false;
        }
    }

    void MainWindow::UpdateSettingsSelection()
    {
        if (m_settingsLoading || SpTrayDeviceList().Children().Size() != m_settingsDevices.size())
        {
            return;
        }
        std::vector<std::wstring> selected;
        Controls::CheckBox firstBox = nullptr;
        for (auto const& child : SpTrayDeviceList().Children())
        {
            auto host = child.try_as<Controls::Border>();
            if (host == nullptr)
            {
                continue;
            }
            auto row = host.Child() != nullptr ? host.Child().try_as<Controls::Grid>() : nullptr;
            if (row == nullptr || row.Children().Size() == 0)
            {
                continue;
            }
            auto box = row.Children().GetAt(0).try_as<Controls::CheckBox>();
            if (box != nullptr && firstBox == nullptr)
            {
                firstBox = box;
            }
            if (box != nullptr && box.IsChecked() && box.IsChecked().Value())
            {
                selected.push_back(winrt::unbox_value<winrt::hstring>(box.Tag()).c_str());
            }
        }
        // 空列表在存储层表示“全部启用”，不能把“全部取消”写进去。
        // 至少保留一台，否则存储语义会反转成全部显示。
        if (selected.empty() && firstBox != nullptr)
        {
            firstBox.IsChecked(true);
            return;
        }
        AppSettings settings = SettingsStore::Instance().Get();
        std::vector<std::wstring> ids = selected.size() == m_settingsDevices.size()
            ? std::vector<std::wstring>{}
            : selected;
        bool multi = SettingsStore::Instance().Get().MultiTray;
        if (settings.MultiTray == multi && settings.TrayDeviceIds == ids)
        {
            return;
        }
        settings.MultiTray = multi;
        settings.TrayDeviceIds = ids;
        SettingsStore::Instance().Set(settings);
    }

    void MainWindow::RebuildStartupSection()
    {
        bool previous = m_settingsLoading;
        m_settingsLoading = true;
        SpStartupCombo().Items().Clear();
        SpStartupCombo().Items().Append(winrt::box_value(winrt::hstring(L"关闭")));
        SpStartupCombo().Items().Append(winrt::box_value(winrt::hstring(L"普通自启")));
        SpStartupCombo().Items().Append(winrt::box_value(winrt::hstring(L"最高权限自启")));

        // 这里只读缓存：真正的检测在后台线程跑（schtasks 最坏要等 8 秒）。
        if (!m_startupModeKnown)
        {
            SpStartupCombo().SelectedIndex(0);
            SpStartupHint().Text(winrt::hstring(L"正在检测开机启动方式…"));
            RequestStartupModeQuery();
            m_settingsLoading = previous;
            return;
        }

        int mode = m_startupMode;
        SpStartupCombo().SelectedIndex(mode);
        if (mode == 2)
        {
            SpStartupHint().Text(winrt::hstring(L"登录时以管理员权限自动启动（计划任务）。"));
        }
        else if (mode == 1)
        {
            SpStartupHint().Text(winrt::hstring(L"登录时在当前用户权限下自动启动。"));
        }
        else
        {
            SpStartupHint().Text(winrt::hstring(L"不随系统登录自动启动。"));
        }
        m_settingsLoading = previous;
    }

    void MainWindow::ApplyStartupMode(int mode)
    {
        if (mode < 0 || mode > 2)
        {
            return;
        }
        if (m_startupApplying.exchange(true))
        {
            return;
        }

        SpStartupHint().Text(winrt::hstring(L"正在应用…"));
        auto dispatcher = m_dispatcher;
        // 这里可能弹 UAC、起 schtasks 并等最多 60 秒，绝不能留在 UI 线程。
        std::thread([this, mode, dispatcher]()
        {
            // ShellLink COM 需要本线程初始化，否则快捷方式创建会返回
            // CO_E_NOTINITIALIZED，界面却显示“已开启”。
            HRESULT comInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            bool ok = true;
            const bool elevated = ScheduledTaskExists();
            if (mode == 2)
            {
                if (!elevated)
                {
                    ok = CreateElevatedStartupTask();
                }
                if (ok)
                {
                    RemoveStartupShortcut();
                }
            }
            else
            {
                if (elevated)
                {
                    ok = RemoveElevatedStartupTask();
                }
                if (ok)
                {
                    if (mode == 1)
                    {
                        ok = CreateStartupShortcut();
                    }
                    else
                    {
                        RemoveStartupShortcut();
                    }
                }
            }

            int resulting = QueryStartupModeNow();
            if (SUCCEEDED(comInit))
            {
                CoUninitialize();
            }
            dispatcher.TryEnqueue([this, ok, resulting]
            {
                m_startupApplying.store(false);
                if (s_instance != this)
                {
                    return;
                }
                m_startupMode = resulting;
                m_startupModeKnown = true;
                RebuildStartupSection();
                if (!ok)
                {
                    SpStartupHint().Text(winrt::hstring(
                        L"操作未完成，可能是取消了管理员确认或权限不足。"));
                }
            });
        }).detach();
    }

    void MainWindow::RequestStartupModeQuery()
    {
        auto guard = m_startupModeQuerying;
        if (guard == nullptr || guard->exchange(true))
        {
            return;
        }
        auto dispatcher = m_dispatcher;
        std::thread([this, dispatcher, guard]()
        {
            int mode = QueryStartupModeNow();
            guard->store(false);
            dispatcher.TryEnqueue([this, mode]
            {
                if (s_instance != this)
                {
                    return;
                }
                m_startupMode = mode;
                m_startupModeKnown = true;
                if (m_settingsOpen)
                {
                    RebuildStartupSection();
                }
            });
        }).detach();
    }

    void MainWindow::RebuildSettingsDpiSection()
    {
        bool previous = m_settingsLoading;
        m_settingsLoading = true;
        // 保存当前选中的 DPI 设备，重建后按 Id 恢复，避免跳回第一台。
        std::wstring previousDpiDeviceId;
        int previousComboIndex = SpDpiDeviceCombo().SelectedIndex();
        if (previousComboIndex >= 0)
        {
            int seen = 0;
            for (auto const& device : m_settingsDevices)
            {
                if (!device.Dpi.Supported)
                {
                    continue;
                }
                if (seen == previousComboIndex)
                {
                    previousDpiDeviceId = device.Id;
                    break;
                }
                ++seen;
            }
        }
        SpDpiStages().Children().Clear();
        SpDpiDeviceCombo().Items().Clear();
        m_settingsDpiIndex = -1;
        for (size_t index = 0; index < m_settingsDevices.size(); ++index)
        {
            if (!m_settingsDevices[index].Dpi.Supported)
            {
                continue;
            }
            SpDpiDeviceCombo().Items().Append(winrt::box_value(winrt::hstring(m_settingsDevices[index].Name)));
        }
        if (SpDpiDeviceCombo().Items().Size() == 0)
        {
            SpDpiDeviceCombo().IsEnabled(false);
            SpDpiCurrentText().Text(L"没有支持 DPI 调节的设备。");
            SpDpiHint().Text(L"该功能只对引擎报告可读写的型号开放。");
            m_settingsLoading = previous;
            return;
        }
        SpDpiDeviceCombo().IsEnabled(true);
        int restoreIndex = 0;
        if (!previousDpiDeviceId.empty())
        {
            int seen = 0;
            for (auto const& device : m_settingsDevices)
            {
                if (!device.Dpi.Supported)
                {
                    continue;
                }
                if (device.Id == previousDpiDeviceId)
                {
                    restoreIndex = seen;
                    break;
                }
                ++seen;
            }
        }
        SpDpiDeviceCombo().SelectedIndex(restoreIndex);
        m_settingsDpiIndex = restoreIndex;
        m_settingsLoading = previous;
        RebuildSettingsDpiStages();
    }

    void MainWindow::RebuildSettingsDpiStages()
    {
        // 拖动/输入期间任何快照/主题重建都不能把滑杆值重置回设备当前值。
        if (m_dpiSliderDragging || m_dpiValueEditing)
        {
            return;
        }
        ResetElasticRow();
        SpDpiStages().Children().Clear();
        SpDpiStages().ColumnDefinitions().Clear();
        m_settingsDpiDeviceId.clear();
        m_dpiSelectedButton = nullptr;
        SpDpiCustomRow().Visibility(Mux::Visibility::Collapsed);

        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);
        auto active = SolidColorBrush(ToUiColor(scheme.PrimaryContainer));
        auto activeText = SolidColorBrush(ToUiColor(scheme.OnPrimaryContainer));
        auto idle = SolidColorBrush(ToUiColor(scheme.SurfaceContainerHighest));
        auto idleText = SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant));
        auto paint = [active, activeText, idle, idleText](Controls::Button const& button, bool selected)
        {
            button.Background(selected ? active : idle);
            button.Foreground(selected ? activeText : idleText);
        };

        size_t selected = 0;
        for (size_t index = 0; index < m_settingsDevices.size(); ++index)
        {
            if (!m_settingsDevices[index].Dpi.Supported)
            {
                continue;
            }
            if (static_cast<int>(selected) == m_settingsDpiIndex)
            {
                auto const& device = m_settingsDevices[index];
                m_settingsDpiDeviceId = device.Id;
                SpDpiCurrentText().Text(winrt::hstring(L"当前 DPI：" + std::to_wstring(device.Dpi.Current)));
                bool usable = device.Dpi.CanSet && !device.Dpi.TargetToken.empty();
                if (device.Dpi.HasCustom && usable)
                {
                    m_dpiSliderMin = static_cast<double>(device.Dpi.CustomMin);
                    m_dpiSliderMax = static_cast<double>(device.Dpi.CustomMax);
                    m_dpiSliderStep = static_cast<double>(std::max(1, device.Dpi.CustomStep));
                    double steps = std::round(
                        (device.Dpi.Current - m_dpiSliderMin) / m_dpiSliderStep);
                    int snapped = static_cast<int>(m_dpiSliderMin + steps * m_dpiSliderStep);
                    m_dpiSliderValue = std::clamp(snapped,
                        static_cast<int>(m_dpiSliderMin), static_cast<int>(m_dpiSliderMax));
                    m_dpiSliderAppliedValue = m_dpiSliderValue;
                    double span = std::max(1.0, m_dpiSliderMax - m_dpiSliderMin);
                    m_dpiSliderTargetRatio = std::clamp(
                        (m_dpiSliderValue - m_dpiSliderMin) / span, 0.0, 1.0);
                    m_dpiSliderDisplayRatio = m_dpiSliderTargetRatio;
                    m_dpiSliderVelocity = 0.0;
                    StopDpiSliderSpring();
                    if (auto label = SpDpiSliderValue())
                    {
                        label.Text(winrt::hstring(std::to_wstring(m_dpiSliderValue)));
                    }
                    SpDpiCustomRow().Visibility(Mux::Visibility::Visible);
                    // 行刚显示时 ActualWidth 还是 0/旧值；等一帧布局完成再摆 thumb。
                    if (m_dpiSliderTimer == nullptr)
                    {
                        m_dpiSliderTimer = m_dispatcher.CreateTimer();
                        m_dpiSliderTimer.Interval(std::chrono::milliseconds(16));
                        m_dpiSliderTimer.IsRepeating(false);
                        m_dpiSliderTimer.Tick([this](auto const&, auto const&)
                        {
                            UpdateDpiSliderVisuals();
                        });
                    }
                    m_dpiSliderTimer.Stop();
                    m_dpiSliderTimer.Start();
                    UpdateDpiSliderVisuals();
                }
                else
                {
                    SpDpiCustomRow().Visibility(Mux::Visibility::Collapsed);
                }
                std::vector<Controls::Button> stageButtons;
                int stageIndex = 0;
                for (int stage : device.Dpi.Stages)
                {
                    Controls::ColumnDefinition column;
                    column.Width(Mux::GridLength(1.0, Mux::GridUnitType::Star));
                    SpDpiStages().ColumnDefinitions().Append(column);

                    Controls::Button button;
                    button.Style(GetStyle(L"MfSegmentStyle"));
                    bool stageSelected = stage == device.Dpi.Current;
                    // 用户偏好：静息是全圆角胶囊，选中形变成圆角矩形。
                    float stageRadius = stageSelected ? 10.0f : 17.0f;
                    button.CornerRadius(Mux::CornerRadius{ stageRadius, stageRadius, stageRadius, stageRadius });
                    button.Content(winrt::box_value(winrt::hstring(std::to_wstring(stage))));
                    button.IsEnabled(usable);
                    Controls::Grid::SetColumn(button, stageIndex);
                    paint(button, stageSelected);
                    if (stageSelected)
                    {
                        m_dpiSelectedButton = button;
                    }
                    stageButtons.push_back(button);

                    std::wstring deviceId = device.Id;
                    int value = stage;
                    button.Click([this, deviceId, value, paint, button](auto const&, auto const&)
                    {
                        // 用户偏好：静息胶囊，点击选中的那段形变成圆角矩形；
                        // 旧选中从 R10 长回胶囊，新选中从胶囊缩到 R10。
                        Controls::Button previousSelected = m_dpiSelectedButton;
                        for (auto const& child : SpDpiStages().Children())
                        {
                            if (auto candidate = child.try_as<Controls::Button>())
                            {
                                paint(candidate, false);
                            }
                        }
                        paint(button, true);
                        m_dpiSelectedButton = button;
                        if (previousSelected == nullptr)
                        {
                            button.CornerRadius(Mux::CornerRadius{ 10, 10, 10, 10 });
                        }
                        else if (previousSelected != button)
                        {
                            AnimateSegmentShape(previousSelected, button, 17.0, 10.0, true);
                        }
                        // 乐观更新当前值和滑杆，别等 HID 返回才变。
                        SpDpiCurrentText().Text(winrt::hstring(
                            L"当前 DPI：" + std::to_wstring(value)));
                        m_dpiSliderValue = value;
                        if (auto label = SpDpiSliderValue())
                        {
                            label.Text(winrt::hstring(std::to_wstring(value)));
                        }
                        double span = std::max(1.0, m_dpiSliderMax - m_dpiSliderMin);
                        m_dpiSliderTargetRatio = std::clamp(
                            (value - m_dpiSliderMin) / span, 0.0, 1.0);
                        StartDpiSliderSpring();
                        SetDpiForDevice(deviceId, value);
                        SpDpiHint().Text(L"正在写入 DPI，等待设备确认…");
                    });
                    SpDpiStages().Children().Append(button);
                    ++stageIndex;
                }
                if (!stageButtons.empty())
                {
                    AttachElasticRow(SpDpiStages(), stageButtons);
                    double count = static_cast<double>(SpDpiStages().ColumnDefinitions().Size());
                    double minTotal = count * 56.0 + (count - 1.0) * 6.0;
                    double viewport = static_cast<double>(SpDpiScroll().ActualWidth());
                    SpDpiStages().Width(std::max(viewport > 0.0 ? viewport : minTotal, minTotal));
                }
                if (usable && device.Dpi.HasCustom)
                {
                    SpDpiHint().Text(winrt::hstring(
                        std::to_wstring(device.Dpi.CustomMin) + L"–" +
                        std::to_wstring(device.Dpi.CustomMax) + L" · 步进 " +
                        std::to_wstring(device.Dpi.CustomStep) + L" · 松开自动应用。"));
                }
                else
                {
                    SpDpiHint().Text(winrt::hstring(usable
                        ? L"写入后会重新读取确认。"
                        : L"该设备当前不允许写入 DPI（未实机验证或已离线）。"));
                }
                return;
            }
            ++selected;
        }
    }

    void MainWindow::ApplyRoundedRegion()
    {
        RECT window{};
        if (!GetWindowRect(m_hwnd, &window))
        {
            return;
        }
        int width = window.right - window.left;
        int height = window.bottom - window.top;
        if (width <= 8 || height <= 8)
        {
            return;
        }
        UINT dpi = TrayDpi();
        double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
        int radius = static_cast<int>(std::lround(8.0 * scale));
        HRGN region = CreateRoundRectRgn(4, 4, width - 4, height - 4, radius * 2, radius * 2);
        if (region != nullptr)
        {
            SetWindowRgn(m_hwnd, region, TRUE);
        }
    }

    bool MainWindow::AnimateFlyoutWindowHeight(double fromDip, double toDip)
    {
        try
        {
            auto xamlRoot = RootGrid().XamlRoot();
            if (xamlRoot == nullptr)
            {
                return false;
            }
            auto environment = xamlRoot.ContentIslandEnvironment();
            auto windowId = environment.AppWindowId();
            auto appWindow = winrt::Microsoft::UI::Windowing::AppWindow::GetFromWindowId(windowId);
            if (appWindow == nullptr)
            {
                return false;
            }
            auto size = appWindow.Size();
            auto position = appWindow.Position();
            UINT dpi = TrayDpi();
            double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
            int startHeight = static_cast<int>(std::lround(fromDip * scale));
            int targetHeight = static_cast<int>(std::lround(toDip * scale));
            if (startHeight <= 0)
            {
                startHeight = size.Height;
            }
            auto started = GetTickCount64();
            auto appWindowId = windowId;
            int width = size.Width;
            int left = position.X;
            int bottom = position.Y + size.Height;
            auto timer = m_dispatcher.CreateTimer();
            timer.Interval(std::chrono::milliseconds(8));
            timer.Tick([this, timer, appWindowId, started, startHeight, targetHeight, width, left, bottom](auto const&, auto const&)
            {
                double t = std::min(1.0, static_cast<double>(GetTickCount64() - started) / 220.0);
                const double c1 = 0.35;
                const double c3 = c1 + 1.0;
                double eased = 1.0 + c3 * std::pow(t - 1.0, 3.0) + c1 * std::pow(t - 1.0, 2.0);
                int height = static_cast<int>(std::lround(startHeight + (targetHeight - startHeight) * eased));
                try
                {
                    auto window = winrt::Microsoft::UI::Windowing::AppWindow::GetFromWindowId(appWindowId);
                    if (window != nullptr)
                    {
                        window.MoveAndResize(winrt::Windows::Graphics::RectInt32{
                            left, bottom - height, width, height });
                    }
                }
                catch (...)
                {
                }
                if (t >= 1.0)
                {
                    timer.Stop();
                }
            });
            timer.Start();
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    // 面板打开时的入场：内容轻微放大 + 淡入，卡片逐个上浮。
    void MainWindow::PlayPanelEntrance()
    {
        using float2 = winrt::Windows::Foundation::Numerics::float2;
        using float3 = winrt::Windows::Foundation::Numerics::float3;

        if (!MotionEnabled())
        {
            try
            {
                if (m_panelRoot != nullptr)
                {
                    auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(m_panelRoot);
                    visual.StopAnimation(L"Scale");
                    visual.StopAnimation(L"Opacity");
                    visual.Scale(float3{ 1.0f, 1.0f, 1.0f });
                    visual.Opacity(1.0f);
                    m_panelRoot.Opacity(1.0);
                }
            }
            catch (...)
            {
            }
            return;
        }

        // 面板入场：340ms 从 0.84 放大到 1，同时轻微淡入（和之前一致的版本）。
        try
        {
            auto surface = m_panelRoot;
            if (surface != nullptr)
            {
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(surface);
                auto compositor = visual.Compositor();
                auto easing = compositor.CreateCubicBezierEasingFunction(
                    float2{ 0.05f, 0.7f }, float2{ 0.1f, 1.0f });

                auto scale = compositor.CreateVector3KeyFrameAnimation();
                scale.InsertKeyFrame(0.0f, float3{ 0.84f, 0.84f, 1.0f });
                scale.InsertKeyFrame(1.0f, float3{ 1.0f, 1.0f, 1.0f }, easing);
                scale.Duration(std::chrono::milliseconds(340));
                visual.StartAnimation(L"Scale", scale);

                auto fade = compositor.CreateScalarKeyFrameAnimation();
                fade.InsertKeyFrame(0.0f, 0.9f);
                fade.InsertKeyFrame(1.0f, 1.0f, easing);
                fade.Duration(std::chrono::milliseconds(200));
                visual.StartAnimation(L"Opacity", fade);
            }
        }
        catch (...)
        {
        }

        auto panel = DevicePanel();
        if (panel == nullptr)
        {
            return;
        }

        auto children = panel.Children();
        for (uint32_t index = 0; index < children.Size(); ++index)
        {
            auto element = children.GetAt(index).try_as<Mux::UIElement>();
            if (element == nullptr)
            {
                continue;
            }
            try
            {
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(element);
                auto compositor = visual.Compositor();
                auto delay = std::chrono::milliseconds(26 * static_cast<int>(index));
                auto easing = compositor.CreateCubicBezierEasingFunction(
                    float2{ 0.05f, 0.7f }, float2{ 0.1f, 1.0f });

                Mux::Hosting::ElementCompositionPreview::SetIsTranslationEnabled(element, true);

                auto slide = compositor.CreateVector3KeyFrameAnimation();
                slide.InsertKeyFrame(0.0f, float3{ 0.0f, 10.0f, 0.0f });
                slide.InsertKeyFrame(1.0f, float3{ 0.0f, 0.0f, 0.0f }, easing);
                slide.Duration(std::chrono::milliseconds(300));
                slide.DelayTime(delay);
                visual.StartAnimation(L"Translation", slide);

                auto fade = compositor.CreateScalarKeyFrameAnimation();
                fade.InsertKeyFrame(0.0f, 0.0f);
                fade.InsertKeyFrame(1.0f, 1.0f, easing);
                fade.Duration(std::chrono::milliseconds(260));
                fade.DelayTime(delay);
                visual.StartAnimation(L"Opacity", fade);
            }
            catch (...)
            {
            }
        }
    }

    bool MainWindow::TryParseAccentHex(std::wstring const& text, Material::Rgba& color)
    {
        std::wstring value = text;
        if (!value.empty() && value.front() == L'#')
        {
            value.erase(value.begin());
        }
        if (value.size() != 6)
        {
            return false;
        }
        auto digit = [](wchar_t c) -> int
        {
            if (c >= L'0' && c <= L'9') return c - L'0';
            if (c >= L'a' && c <= L'f') return c - L'a' + 10;
            if (c >= L'A' && c <= L'F') return c - L'A' + 10;
            return -1;
        };
        int values[6]{};
        for (int i = 0; i < 6; ++i)
        {
            values[i] = digit(value[i]);
            if (values[i] < 0)
            {
                return false;
            }
        }
        color = Material::Rgba{
            static_cast<uint8_t>(values[0] * 16 + values[1]),
            static_cast<uint8_t>(values[2] * 16 + values[3]),
            static_cast<uint8_t>(values[4] * 16 + values[5]),
            255 };
        return true;
    }

    std::wstring MainWindow::AccentHex(Material::Rgba color)
    {
        static wchar_t const* digits = L"0123456789ABCDEF";
        std::wstring text = L"#";
        text += digits[(color.R >> 4) & 0x0F];
        text += digits[color.R & 0x0F];
        text += digits[(color.G >> 4) & 0x0F];
        text += digits[color.G & 0x0F];
        text += digits[(color.B >> 4) & 0x0F];
        text += digits[color.B & 0x0F];
        return text;
    }

    Material::Rgba MainWindow::EffectiveAccentSeed() const
    {
        auto const& settings = SettingsStore::Instance().Get();
        Material::Rgba custom;
        if (!settings.CustomAccent.empty() && TryParseAccentHex(settings.CustomAccent, custom))
        {
            return custom;
        }
        return Material::AccentSeed();
    }

    void MainWindow::ApplyAccentNow(Material::Rgba seed)
    {
        Material::ApplyToResourcesWithSeed(seed, IsDarkTheme());
        // RefreshMaterialVisuals 内部会原地刷新主题色区；
        // 这里不再单独重建，避免同一次换色更新两遍。
        RefreshMaterialVisuals();
    }

    void MainWindow::BeginAccentTransition(Material::Rgba seed)
    {
        // 直接切换，不做圆形揭示。
        ApplyAccentNow(seed);
    }

    void MainWindow::RebuildAccentSection()
    {
        auto host = SpAccentSwatches();
        if (host == nullptr)
        {
            return;
        }

        auto const& scheme = Material::Current(IsDarkTheme());
        auto const& settings = SettingsStore::Instance().Get();
        Material::Rgba custom{};
        bool hasCustom = !settings.CustomAccent.empty() &&
            TryParseAccentHex(settings.CustomAccent, custom);

        static wchar_t const* presets[] = {
            L"#6750A4", L"#0B57D0", L"#00696D", L"#006E1C",
            L"#7D5700", L"#8F4C38", L"#B3261E", L"#B90063" };
        auto transparent = SolidColorBrush(
            winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0));
        auto stateLayerColor = ToUiColor(scheme.OnSurface);
        auto darkInk = winrt::Windows::UI::ColorHelper::FromArgb(255, 0, 0, 0);
        auto lightInk = winrt::Windows::UI::ColorHelper::FromArgb(255, 255, 255, 255);

        // 只在第一次（或可视树被整体重建后）创建色块。换主题色/重新选中
        // 一律原地更新；不能 Clear()，否则按下的按钮会被删除，
        // PointerReleased 的果冻弹簧就作用在已脱离可视树的元素上。
        if (host.Children().Size() != 8 || m_accentSwatches.size() != 8)
        {
            host.Children().Clear();
            m_accentSwatches.clear();
            m_accentRings.clear();
            m_accentContents.clear();
            m_accentLayers.clear();
            m_accentFocusRings.clear();
            m_accentQuads.clear();
            m_accentSchemeLight.clear();
            m_accentSchemeDark.clear();
            m_accentWasSelected.assign(8, false);
            m_accentMorphs.assign(8, AccentSwatchMorphState{});

            const bool dark = IsDarkTheme();
            for (int i = 0; i < 8; ++i)
            {
                std::wstring hex = presets[i];
                Material::Rgba color;
                if (!TryParseAccentHex(hex, color))
                {
                    continue;
                }
                // Android 16 ThemePicker 的色块是四象限配色圆：
                // 用该种子生成的角色色拼色，而不是单色圆点。
                // 浅/深两套预计算，明暗切换时直接原地重涂，不再算 Lab/LCh。
                m_accentSchemeLight.push_back(Material::BuildScheme(color, false));
                m_accentSchemeDark.push_back(Material::BuildScheme(color, true));
                auto const& seedScheme = dark
                    ? m_accentSchemeDark.back() : m_accentSchemeLight.back();

                auto swatch = Controls::Button();
                swatch.Width(56);
                swatch.Height(56);
                swatch.Padding(Mux::Thickness{ 0 });
                swatch.CornerRadius(Mux::CornerRadius{ 28, 28, 28, 28 });
                swatch.BorderThickness(Mux::Thickness{ 0 });
                swatch.Background(transparent);
                swatch.UseSystemFocusVisuals(false);
                swatch.HorizontalContentAlignment(Mux::HorizontalAlignment::Center);
                swatch.VerticalContentAlignment(Mux::VerticalAlignment::Center);
                try
                {
                    auto style = Application::Current().Resources()
                        .Lookup(winrt::box_value(L"MfSwatchButtonStyle"))
                        .try_as<Style>();
                    if (style != nullptr)
                    {
                        swatch.Style(style);
                    }
                }
                catch (...)
                {
                }

                // 选中描边：3 DIP primary 环，圆角随选中 morph 28 → 18。
                auto ring = Controls::Border();
                ring.Width(56);
                ring.Height(56);
                ring.CornerRadius(Mux::CornerRadius{ 28, 28, 28, 28 });
                ring.BorderThickness(Mux::Thickness{ 3, 3, 3, 3 });
                ring.BorderBrush(SolidColorBrush(ToUiColor(scheme.Primary)));
                ring.Background(transparent);
                ring.Opacity(0.0);
                ring.IsHitTestVisible(false);

                auto quadrants = Controls::Grid();
                Controls::RowDefinition quadRow0;
                quadRow0.Height(Mux::GridLength(1, Mux::GridUnitType::Star));
                Controls::RowDefinition quadRow1;
                quadRow1.Height(Mux::GridLength(1, Mux::GridUnitType::Star));
                quadrants.RowDefinitions().Append(quadRow0);
                quadrants.RowDefinitions().Append(quadRow1);
                Controls::ColumnDefinition quadCol0;
                quadCol0.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
                Controls::ColumnDefinition quadCol1;
                quadCol1.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
                quadrants.ColumnDefinitions().Append(quadCol0);
                quadrants.ColumnDefinitions().Append(quadCol1);
                std::vector<Controls::Border> quadCells;
                auto addQuadrant = [&](Material::Rgba fill, int row, int col)
                {
                    auto cell = Controls::Border();
                    cell.Background(SolidColorBrush(ToUiColor(fill)));
                    Controls::Grid::SetRow(cell, row);
                    Controls::Grid::SetColumn(cell, col);
                    quadrants.Children().Append(cell);
                    quadCells.push_back(cell);
                };
                addQuadrant(seedScheme.Primary, 0, 0);
                addQuadrant(seedScheme.Tertiary, 0, 1);
                addQuadrant(seedScheme.Secondary, 1, 0);
                addQuadrant(seedScheme.SurfaceContainerHighest, 1, 1);
                m_accentQuads.push_back(quadCells);

                // 内容圆角：未选中 22（圆形），选中 10（方圆角）。
                // 44 尺寸让 3 DIP 的选中环和内容之间露出卡片底色，环才看得清。
                auto content = Controls::Border();
                content.Width(44);
                content.Height(44);
                content.CornerRadius(Mux::CornerRadius{ 22, 22, 22, 22 });
                content.HorizontalAlignment(Mux::HorizontalAlignment::Center);
                content.VerticalAlignment(Mux::VerticalAlignment::Center);
                content.Background(transparent);
                content.Child(quadrants);
                content.IsHitTestVisible(false);

                // state layer 压在最上层，形状与外框一起 morph。
                auto layer = Controls::Border();
                layer.Width(56);
                layer.Height(56);
                layer.CornerRadius(Mux::CornerRadius{ 28, 28, 28, 28 });
                layer.Background(SolidColorBrush(stateLayerColor));
                layer.Opacity(0.0);
                layer.IsHitTestVisible(false);

                // 自定义焦点环：关闭系统焦点框后，键盘 Tab 用这个 2 DIP 环。
                auto focusRing = Controls::Border();
                focusRing.Width(56);
                focusRing.Height(56);
                focusRing.CornerRadius(Mux::CornerRadius{ 28, 28, 28, 28 });
                focusRing.BorderThickness(Mux::Thickness{ 2, 2, 2, 2 });
                focusRing.BorderBrush(SolidColorBrush(ToUiColor(scheme.OnSurface)));
                focusRing.Opacity(0.0);
                focusRing.IsHitTestVisible(false);

                auto contentRoot = Controls::Grid();
                contentRoot.Background(transparent);
                contentRoot.Children().Append(ring);
                contentRoot.Children().Append(content);
                contentRoot.Children().Append(layer);
                contentRoot.Children().Append(focusRing);
                swatch.Content(contentRoot);

                Controls::ToolTipService::SetToolTip(swatch,
                    winrt::box_value(winrt::hstring(hex)));
                winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(
                    swatch, winrt::hstring(L"主题色 " + hex));
                swatch.GotFocus([focusRing, swatch](auto const&, auto const&)
                {
                    // 只有键盘焦点才显示环；鼠标点击也会 GotFocus，
                    // 不能让点选后的色块多出一圈。
                    focusRing.Opacity(
                        swatch.FocusState() == Mux::FocusState::Keyboard ? 1.0 : 0.0);
                });
                swatch.LostFocus([focusRing](auto const&, auto const&)
                {
                    focusRing.Opacity(0.0);
                });
                swatch.Click([this, hex](auto const&, auto const&)
                {
                    RequestCustomAccent(hex);
                });

                auto layerRef = layer;
                auto hookPress = [this, swatch, layerRef](Mux::RoutedEvent const& event,
                    bool pressed, double layerOpacity)
                {
                    swatch.AddHandler(event,
                        winrt::box_value(Mux::Input::PointerEventHandler(
                            [this, swatch, layerRef, pressed, layerOpacity](
                                auto const&, auto const&)
                            {
                                layerRef.Opacity(pressed ? 0.12 : layerOpacity);
                                AnimateSwatchPress(swatch, pressed);
                            })), true);
                };
                hookPress(Mux::UIElement::PointerPressedEvent(), true, 0.12);
                hookPress(Mux::UIElement::PointerReleasedEvent(), false, 0.08);
                hookPress(Mux::UIElement::PointerCanceledEvent(), false, 0.0);
                hookPress(Mux::UIElement::PointerCaptureLostEvent(), false, 0.0);
                swatch.PointerEntered([layerRef](auto const&, auto const&)
                {
                    if (layerRef.Opacity() < 0.1)
                    {
                        layerRef.Opacity(0.08);
                    }
                });
                swatch.PointerExited([layerRef](auto const&, auto const&)
                {
                    layerRef.Opacity(0.0);
                });

                Controls::Grid::SetRow(swatch, i / 4);
                Controls::Grid::SetColumn(swatch, i % 4);
                host.Children().Append(swatch);

                m_accentSwatches.push_back(swatch);
                m_accentRings.push_back(ring);
                m_accentContents.push_back(content);
                m_accentLayers.push_back(layer);
            }
        }

        bool matchedPreset = false;
        const bool darkNow = IsDarkTheme();
        for (int i = 0; i < 8 && i < static_cast<int>(m_accentSwatches.size()); ++i)
        {
            std::wstring hex = presets[i];
            Material::Rgba color;
            if (!TryParseAccentHex(hex, color))
            {
                continue;
            }
            bool selected = hasCustom &&
                _wcsicmp(settings.CustomAccent.c_str(), hex.c_str()) == 0;
            if (selected)
            {
                matchedPreset = true;
            }

            if (auto ring = m_accentRings[i])
            {
                ring.BorderBrush(SolidColorBrush(ToUiColor(scheme.Primary)));
            }
            if (auto layer = m_accentLayers[i])
            {
                layer.Background(SolidColorBrush(stateLayerColor));
            }
            // 四象限随明暗主题重涂；色块本身不重建。
            if (i < static_cast<int>(m_accentQuads.size()) &&
                i < static_cast<int>(m_accentSchemeLight.size()) &&
                i < static_cast<int>(m_accentSchemeDark.size()))
            {
                auto const& seedScheme = darkNow
                    ? m_accentSchemeDark[i] : m_accentSchemeLight[i];
                auto const& cells = m_accentQuads[i];
                if (cells.size() == 4)
                {
                    cells[0].Background(SolidColorBrush(ToUiColor(seedScheme.Primary)));
                    cells[1].Background(SolidColorBrush(ToUiColor(seedScheme.Tertiary)));
                    cells[2].Background(SolidColorBrush(ToUiColor(seedScheme.Secondary)));
                    cells[3].Background(SolidColorBrush(
                        ToUiColor(seedScheme.SurfaceContainerHighest)));
                }
            }

            if (i >= static_cast<int>(m_accentMorphs.size()))
            {
                continue;
            }
            auto& morph = m_accentMorphs[i];
            double target = selected ? 1.0 : 0.0;
            if (!morph.Initialized)
            {
                morph.Initialized = true;
                morph.P = target;
                morph.Target = target;
                morph.Velocity = 0.0;
                ApplyAccentSwatchShape(i);
            }
            else if (morph.Target != target)
            {
                morph.Target = target;
                if (selected && MotionEnabled())
                {
                    // 选中块弹一下：从 0.94 弹回 1，和形状 morph 同拍。
                    try
                    {
                        using float3 = winrt::Windows::Foundation::Numerics::float3;
                        // pop 作用在内容层，容器 Scale 留给按压缩放，避免互相覆盖。
                        Mux::UIElement popTarget = nullptr;
                        if (i < static_cast<int>(m_accentContents.size()) &&
                            m_accentContents[i] != nullptr)
                        {
                            popTarget = m_accentContents[i];
                        }
                        else
                        {
                            popTarget = m_accentSwatches[i];
                        }
                        auto visual = Mux::Hosting::ElementCompositionPreview::
                            GetElementVisual(popTarget);
                        visual.CenterPoint(float3{ 22.0f, 22.0f, 0.0f });
                        visual.Scale(float3{ 0.94f, 0.94f, 1.0f });
                        auto spring = visual.Compositor().CreateSpringVector3Animation();
                        spring.DampingRatio(0.45f);
                        spring.Period(std::chrono::milliseconds(180));
                        spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
                        visual.StartAnimation(L"Scale", spring);
                    }
                    catch (...)
                    {
                    }

                    // 同一行的其它色块依次收缩 2% 再弹回，形成横向让位。
                    int rowStart = (i / 4) * 4;
                    for (int j = rowStart; j < rowStart + 4 &&
                        j < static_cast<int>(m_accentSwatches.size()); ++j)
                    {
                        if (j == i)
                        {
                            continue;
                        }
                        try
                        {
                            using float2 = winrt::Windows::Foundation::Numerics::float2;
                            using float3 = winrt::Windows::Foundation::Numerics::float3;
                            auto visual = Mux::Hosting::ElementCompositionPreview::
                                GetElementVisual(m_accentSwatches[j]);
                            visual.CenterPoint(float3{ 28.0f, 28.0f, 0.0f });
                            auto compositor = visual.Compositor();
                            auto ease = compositor.CreateCubicBezierEasingFunction(
                                float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });
                            auto squash = compositor.CreateVector3KeyFrameAnimation();
                            squash.InsertKeyFrame(0.0f, float3{ 1.0f, 1.0f, 1.0f });
                            squash.InsertKeyFrame(0.3f, float3{
                                0.98f, 0.98f, 1.0f }, ease);
                            squash.InsertKeyFrame(1.0f, float3{ 1.0f, 1.0f, 1.0f }, ease);
                            squash.Duration(std::chrono::milliseconds(240));
                            squash.DelayTime(std::chrono::milliseconds(
                                20 * (j - rowStart)));
                            visual.StartAnimation(L"Scale", squash);
                        }
                        catch (...)
                        {
                        }
                    }
                }
                StartAccentMorphRendering();
            }
            m_accentWasSelected[i] = selected;
        }

        auto animateChip = [&](Controls::Button const& chip, bool selected,
            winrt::Windows::UI::Color targetBg, winrt::Windows::UI::Color targetInk)
        {
            if (chip == nullptr)
            {
                return;
            }
            chip.Foreground(SolidColorBrush(targetInk));
            chip.BorderThickness(Mux::Thickness{ 0 });
            auto oldBrush = chip.Background().try_as<Mux::Media::SolidColorBrush>();
            auto from = oldBrush != nullptr ? oldBrush.Color() : targetBg;
            auto brush = SolidColorBrush(from);
            chip.Background(brush);
            if (!MotionEnabled() || from == targetBg)
            {
                brush.Color(targetBg);
                return;
            }
            try
            {
                auto fade = Mux::Media::Animation::ColorAnimation();
                fade.From(from);
                fade.To(targetBg);
                fade.Duration(Mux::Duration(std::chrono::milliseconds(120)));
                auto easing = Mux::Media::Animation::CubicEase();
                easing.EasingMode(Mux::Media::Animation::EasingMode::EaseOut);
                fade.EasingFunction(easing);
                auto storyboard = Mux::Media::Animation::Storyboard();
                Mux::Media::Animation::Storyboard::SetTarget(fade, brush);
                Mux::Media::Animation::Storyboard::SetTargetProperty(fade, L"Color");
                storyboard.Children().Append(fade);
                storyboard.Begin();
            }
            catch (...)
            {
            }
        };

        bool systemSelected = !hasCustom;
        bool customSelected = hasCustom && !matchedPreset;
        auto activeBg = ToUiColor(scheme.SecondaryContainer);
        auto activeInk = ToUiColor(scheme.OnSecondaryContainer);
        auto idleBg = ToUiColor(scheme.SurfaceContainerHigh);
        auto idleInk = ToUiColor(scheme.OnSurfaceVariant);
        animateChip(SpAccentSystemButton(), systemSelected,
            systemSelected ? activeBg : idleBg, systemSelected ? activeInk : idleInk);
        animateChip(SpAccentCustomButton(), customSelected,
            customSelected ? activeBg : idleBg, customSelected ? activeInk : idleInk);

        auto animateCheck = [this](Controls::FontIcon const& check, bool selected,
            winrt::Windows::UI::Color ink)
        {
            if (check == nullptr)
            {
                return;
            }
            check.Foreground(SolidColorBrush(ink));
            check.Visibility(selected ? Mux::Visibility::Visible : Mux::Visibility::Collapsed);
            if (!selected || !MotionEnabled())
            {
                return;
            }
            try
            {
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(check);
                visual.CenterPoint(float3{ 7.0f, 7.0f, 0.0f });
                visual.Scale(float3{ 0.5f, 0.5f, 1.0f });
                auto spring = visual.Compositor().CreateSpringVector3Animation();
                spring.DampingRatio(0.65f);
                spring.Period(std::chrono::milliseconds(80));
                spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
                visual.StartAnimation(L"Scale", spring);
            }
            catch (...)
            {
            }
        };
        animateCheck(SpAccentSystemCheck(), systemSelected,
            systemSelected ? activeInk : idleInk);
        animateCheck(SpAccentCustomCheck(), customSelected,
            customSelected ? activeInk : idleInk);
        if (SpAccentCustomIcon() != nullptr)
        {
            SpAccentCustomIcon().Foreground(SolidColorBrush(
                customSelected ? ToUiColor(custom) : idleInk));
        }

        // “应用”按钮是静态 XAML + ThemeResource，运行时 Insert 新 Brush 不会
        // 让它重新求值，必须在换色时命令式重涂，否则永远停在启动时的颜色。
        if (auto apply = SpAccentPickerApply())
        {
            apply.Background(SolidColorBrush(ToUiColor(scheme.PrimaryContainer)));
            apply.Foreground(SolidColorBrush(ToUiColor(scheme.OnPrimaryContainer)));
        }
        if (auto host = SpAccentPickerHost())
        {
            // 内联取色面板本身是一块子表面：用和设置卡同一套 primary wash，
            // 避免它在卡片上像一块没有归属的默认控件。
            host.Background(ThemeCardBrush());
        }
        if (auto previewHex = SpAccentPreviewHex())
        {
            previewHex.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));
        }
    }

    void MainWindow::SyncAccentPickerPreview()
    {
        Material::Rgba seed = HsvToRgba(m_accentHue, 0.62, 0.78);
        if (auto dot = SpAccentPreviewDot())
        {
            dot.Background(SolidColorBrush(ToUiColor(seed)));
        }
        if (auto hex = SpAccentPreviewHex())
        {
            hex.Text(winrt::hstring(AccentHex(seed)));
        }
        if (auto thumb = SpAccentHueThumb())
        {
            thumb.Background(SolidColorBrush(ToUiColor(seed)));
        }
        UpdateAccentHueThumb();
    }

    void MainWindow::ToggleAccentPicker()
    {
        if (m_accentPickerOpen)
        {
            CloseAccentPicker();
        }
        else
        {
            OpenAccentPicker();
        }
    }

    void MainWindow::OpenAccentPicker()
    {
        auto host = SpAccentPickerHost();
        if (host == nullptr || m_accentPickerOpen)
        {
            return;
        }
        m_accentPickerOpen = true;
        m_accentPickerClosePhase = 0;
        m_accentPickerCloseElapsed = 0.0;

        Material::Rgba seed = EffectiveAccentSeed();
        m_accentHue = HueFromRgba(seed);
        HookAccentHueSlider();
        SyncAccentPickerPreview();

        if (!MotionEnabled())
        {
            host.Height(std::numeric_limits<double>::quiet_NaN());
            host.Clip(nullptr);
            host.Opacity(1.0);
            host.Translation(winrt::Windows::Foundation::Numerics::float3{ 0, 0, 0 });
            host.Visibility(Mux::Visibility::Visible);
            if (auto apply = SpAccentPickerApply()) { apply.Opacity(1.0); }
            if (auto slider = SpAccentHueSlider()) { slider.Opacity(1.0); }
            return;
        }

        // 测量前先让面板完全不可见：opacity 0 + 高度 0 的 Clip。
        // 否则把 Height 临时改成 NaN 的那一帧会闪出完整内容。
        m_accentPickerFromOpacity = 0.0;
        host.Opacity(0.0);
        if (auto apply = SpAccentPickerApply()) { apply.Opacity(0.0); }
        if (auto slider = SpAccentHueSlider()) { slider.Opacity(0.0); }
        auto measureClip = Mux::Media::RectangleGeometry();
        measureClip.Rect(winrt::Windows::Foundation::Rect{ 0, 0, 340, 0 });
        host.Clip(measureClip);
        host.Visibility(Mux::Visibility::Visible);
        host.Height(std::numeric_limits<double>::quiet_NaN());
        host.UpdateLayout();
        double targetHeight = host.ActualHeight();
        if (targetHeight <= 1.0)
        {
            targetHeight = host.DesiredSize().Height;
        }
        if (targetHeight <= 1.0)
        {
            targetHeight = 280.0;
        }
        m_accentPickerToHeight = targetHeight;
        m_accentPickerFromHeight = 0.0;
        m_accentPickerCurrentHeight = 0.0;

        double width = host.ActualWidth();
        if (width <= 1.0)
        {
            width = 300.0;
        }

        // 从 0 高度开始逐帧展开；同时用 Clip 防止内容在高度之外溢出。
        // 只改 Clip 不改 Height 会让面板在首帧直接以完整高度出现（零帧打开）。
        host.Height(0.0);
        auto clip = Mux::Media::RectangleGeometry();
        clip.Rect(winrt::Windows::Foundation::Rect{
            0.0f, 0.0f, static_cast<float>(width), 0.0f });
        host.Clip(clip);
        m_accentPickerFromOpacity = 0.0;
        host.Opacity(0.0);
        host.Translation(winrt::Windows::Foundation::Numerics::float3{ 0, 6, 0 });
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(host);
            visual.CenterPoint(float3{
                static_cast<float>(width / 2.0),
                static_cast<float>(targetHeight / 2.0), 0.0f });
            visual.Scale(float3{ 0.97f, 0.97f, 1.0f });
        }
        catch (...)
        {
        }
        if (auto apply = SpAccentPickerApply()) { apply.Opacity(0.0); }
        if (auto slider = SpAccentHueSlider()) { slider.Opacity(0.0); }

        m_accentPickerElapsed = 0.0;
        m_accentPickerDuration = 0.32;
        m_accentPickerCollapseOnFinish = false;
        StartAccentPickerRendering();
    }

    void MainWindow::CloseAccentPicker()
    {
        StopAccentHueDrag();
        auto host = SpAccentPickerHost();
        if (host == nullptr)
        {
            return;
        }
        if (!m_accentPickerOpen && m_accentPickerCurrentHeight <= 0.5)
        {
            return;
        }
        m_accentPickerOpen = false;
        if (!MotionEnabled())
        {
            ResetAccentPicker();
            return;
        }
        // 把焦点移出正在收起的面板，避免 ScrollViewer 为了保持
        // ColorPicker/应用按钮可见而自动滚动，造成页面上下乱飞。
        try
        {
            // 返回按钮在设置页标题栏里，不在 ScrollViewer 内容中；
            // 把焦点移到它，既移出 ColorPicker，也不会触发内容滚动。
            if (auto back = SpBackButton())
            {
                back.Focus(Mux::FocusState::Programmatic);
            }
        }
        catch (...)
        {
        }
        m_accentPickerFromHeight = m_accentPickerCurrentHeight;
        if (m_accentPickerFromHeight <= 0.5)
        {
            m_accentPickerFromHeight = m_accentPickerToHeight > 0.5
                ? m_accentPickerToHeight : host.ActualHeight();
        }
        if (m_accentPickerClosePhase != 0)
        {
            return;
        }
        m_accentPickerFromOpacity = host.Opacity();
        // 两段式收起：先在原位淡出/微缩，设置页布局完全不动；
        // 等面板不可见后，再把高度收回，避免看到面板边缩边把下面卡片推走。
        m_accentPickerClosePhase = 1;
        m_accentPickerCloseElapsed = 0.0;
        m_accentPickerCollapseOnFinish = false;
        host.Height(m_accentPickerFromHeight);
        host.Clip(nullptr);
        if (auto apply = SpAccentPickerApply()) { apply.Opacity(1.0); }
        if (auto slider = SpAccentHueSlider()) { slider.Opacity(1.0); }
        StartAccentPickerRendering();
    }

    void MainWindow::ResetAccentPicker()
    {
        StopAccentHueDrag();
        StopAccentPickerRendering();
        m_accentPickerOpen = false;
        m_accentPickerCurrentHeight = 0.0;
        m_accentPickerFromHeight = 0.0;
        m_accentPickerToHeight = 0.0;
        m_accentPickerCollapseOnFinish = false;
        m_accentPickerClosePhase = 0;
        m_accentPickerCloseElapsed = 0.0;
        auto host = SpAccentPickerHost();
        if (host == nullptr)
        {
            return;
        }
        // 收起到 0 高度 + 全透明，再隐藏；不要在可见状态下恢复自然高度，
        // 否则下一帧会先闪回完整面板。下次展开时 OpenAccentPicker 会重新测量。
        host.Height(0.0);
        auto zeroClip = Mux::Media::RectangleGeometry();
        zeroClip.Rect(winrt::Windows::Foundation::Rect{ 0, 0, 340, 0 });
        host.Clip(zeroClip);
        host.Opacity(0.0);
        host.Translation(winrt::Windows::Foundation::Numerics::float3{ 0, 0, 0 });
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(host);
            visual.StopAnimation(L"Scale");
            visual.Scale(float3{ 1.0f, 1.0f, 1.0f });
        }
        catch (...)
        {
        }
        if (auto apply = SpAccentPickerApply()) { apply.Opacity(0.0); }
        if (auto slider = SpAccentHueSlider()) { slider.Opacity(0.0); }
        host.Visibility(Mux::Visibility::Collapsed);
        if (m_hasPendingAccent)
        {
            m_dispatcher.TryEnqueue([this] { ApplyPendingAccent(); });
        }
    }

    void MainWindow::StartAccentPickerRendering()
    {
        if (m_accentPickerMotionHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency))
        {
            m_accentPickerQpcFreq = frequency;
        }
        QueryPerformanceCounter(&m_accentPickerLastQpc);
        m_accentPickerMotionToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&)
            {
                if (m_accentPickerMotionHooked)
                {
                    TickAccentPicker();
                }
            });
        m_accentPickerMotionHooked = true;
    }

    void MainWindow::StopAccentPickerRendering()
    {
        if (!m_accentPickerMotionHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_accentPickerMotionToken);
        }
        catch (...)
        {
        }
        m_accentPickerMotionToken = {};
        m_accentPickerMotionHooked = false;
    }

    void MainWindow::TickAccentPicker()
    {
        auto host = SpAccentPickerHost();
        if (host == nullptr)
        {
            StopAccentPickerRendering();
            return;
        }
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = 0.0;
        if (m_accentPickerQpcFreq.QuadPart > 0)
        {
            dt = static_cast<double>(nowQpc.QuadPart - m_accentPickerLastQpc.QuadPart) /
                static_cast<double>(m_accentPickerQpcFreq.QuadPart);
        }
        m_accentPickerLastQpc = nowQpc;
        dt = std::clamp(dt, 0.0, 0.05);

        if (m_accentPickerClosePhase != 0)
        {
            m_accentPickerCloseElapsed += dt;
            auto apply = SpAccentPickerApply();
            auto hueSlider = SpAccentHueSlider();
            if (m_accentPickerClosePhase == 1)
            {
                // 面板在原高度上淡出 + 微缩，设置页布局不动。
                constexpr double visualMs = 0.22;
                double t = std::min(1.0, m_accentPickerCloseElapsed / visualMs);
                double e = CubicBezierEased(t, 0.4, 0.0, 0.2, 1.0);
                host.Height(m_accentPickerFromHeight);
                host.Clip(nullptr);
                host.Opacity(m_accentPickerFromOpacity * (1.0 - e));
                if (apply != nullptr) { apply.Opacity(1.0); }
                if (hueSlider != nullptr) { hueSlider.Opacity(1.0); }
                try
                {
                    using float3 = winrt::Windows::Foundation::Numerics::float3;
                    auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(host);
                    float scale = static_cast<float>(1.0 - 0.06 * e);
                    visual.Scale(float3{ scale, scale, 1.0f });
                }
                catch (...)
                {
                }
                if (t >= 1.0)
                {
                    m_accentPickerClosePhase = 2;
                    m_accentPickerCloseElapsed = 0.0;
                    host.Opacity(0.0);
                    if (apply != nullptr) { apply.Opacity(0.0); }
                    if (hueSlider != nullptr) { hueSlider.Opacity(0.0); }
                    auto fullClip = Mux::Media::RectangleGeometry();
                    double w = host.ActualWidth();
                    fullClip.Rect(winrt::Windows::Foundation::Rect{
                        0.0f, 0.0f, static_cast<float>(w > 1.0 ? w : 300.0),
                        static_cast<float>(m_accentPickerFromHeight) });
                    host.Clip(fullClip);
                }
                return;
            }
            if (m_accentPickerClosePhase == 2)
            {
                // 面板已经不可见，再把高度收回；下方卡片平滑让位。
                constexpr double layoutMs = 0.18;
                double t = std::min(1.0, m_accentPickerCloseElapsed / layoutMs);
                double e = 1.0 - CubicBezierEased(t, 0.4, 0.0, 0.2, 1.0);
                double height = std::max(0.0, m_accentPickerFromHeight * e);
                host.Height(height);
                host.Opacity(0.0);
                if (auto clip = host.Clip().try_as<Mux::Media::RectangleGeometry>())
                {
                    double w = host.ActualWidth();
                    clip.Rect(winrt::Windows::Foundation::Rect{
                        0.0f, 0.0f, static_cast<float>(w > 1.0 ? w : 300.0),
                        static_cast<float>(height) });
                }
                if (t >= 1.0)
                {
                    host.Height(0.0);
                    host.Clip(nullptr);
                    host.Opacity(0.0);
                    host.Visibility(Mux::Visibility::Collapsed);
                    m_accentPickerCurrentHeight = 0.0;
                    m_accentPickerClosePhase = 0;
                    m_accentPickerCloseElapsed = 0.0;
                    StopAccentPickerRendering();
                    if (m_hasPendingAccent)
                    {
                        m_dispatcher.TryEnqueue([this] { ApplyPendingAccent(); });
                    }
                }
                return;
            }
        }

        m_accentPickerElapsed += dt;

        double t = m_accentPickerDuration > 0.0
            ? std::min(1.0, m_accentPickerElapsed / m_accentPickerDuration) : 1.0;
        // 收起用对称 ease-in-out：前段慢、中段匀、末段收；
        // 不再用 1 - emphasized 那种前 70ms 就缩掉大半的曲线。
        double eased = m_accentPickerCollapseOnFinish
            ? 1.0 - CubicBezierEased(t, 0.4, 0.0, 0.2, 1.0)
            : EaseEmphasizedDecelerate(t);
        double height = m_accentPickerFromHeight +
            (m_accentPickerToHeight - m_accentPickerFromHeight) * eased;
        height = std::max(0.0, height);
        m_accentPickerCurrentHeight = height;
        host.Height(height);
        if (auto clip = host.Clip().try_as<Mux::Media::RectangleGeometry>())
        {
            double width = host.ActualWidth();
            if (width <= 1.0)
            {
                width = 300.0;
            }
            clip.Rect(winrt::Windows::Foundation::Rect{
                0.0f, 0.0f, static_cast<float>(width),
                static_cast<float>(height) });
        }
        double opacity;
        if (m_accentPickerCollapseOnFinish)
        {
            // 先让面板看得见地缩到约 40%，最后 40% 时间才淡出。
            double fadeT = std::clamp((t - 0.58) / 0.42, 0.0, 1.0);
            opacity = m_accentPickerFromOpacity * (1.0 - EaseEmphasized(fadeT));
        }
        else
        {
            opacity = m_accentPickerFromOpacity +
                (1.0 - m_accentPickerFromOpacity) * eased;
        }
        host.Opacity(opacity);
        host.Translation(winrt::Windows::Foundation::Numerics::float3{
            0.0f, static_cast<float>(6.0 * (1.0 - eased)), 0.0f });
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(host);
            float scale = static_cast<float>(0.97 + 0.03 * eased);
            visual.Scale(float3{ scale, scale, 1.0f });
        }
        catch (...)
        {
        }

        // 应用行先出现，色盘晚约 30ms，形成 M3E stagger，而不是整块同时弹出。
        auto stagger = [eased](double delay)
        {
            double value = (eased - delay) / (1.0 - delay);
            return std::clamp(value, 0.0, 1.0);
        };
        if (m_accentPickerCollapseOnFinish)
        {
            // 收起时内容保持不透明，靠整个面板的晚段淡出消失；
            // 不要提前把应用行/色盘淡掉，否则看起来是“瞬间消失”。
            if (auto apply = SpAccentPickerApply()) { apply.Opacity(1.0); }
            if (auto slider = SpAccentHueSlider()) { slider.Opacity(1.0); }
        }
        else
        {
            if (auto apply = SpAccentPickerApply())
            {
                apply.Opacity(stagger(0.05));
            }
            if (auto hueSlider = SpAccentHueSlider())
            {
                hueSlider.Opacity(stagger(0.15));
            }
        }

        if (t >= 1.0)
        {
            if (m_accentPickerCollapseOnFinish)
            {
                // 先落到 0 高度 + 全透明，最后才 Collapsed。
                // 之前先 Collapsed 再把 Height 恢复成 NaN / Opacity 恢复成 1，
                // 会在布局刷新时闪回完整面板。
                m_accentPickerCurrentHeight = 0.0;
                host.Height(0.0);
                auto zeroClip = Mux::Media::RectangleGeometry();
                zeroClip.Rect(winrt::Windows::Foundation::Rect{ 0, 0,
                    static_cast<float>(host.ActualWidth() > 1.0 ? host.ActualWidth() : 340.0), 0 });
                host.Clip(zeroClip);
                host.Opacity(0.0);
                host.Translation(winrt::Windows::Foundation::Numerics::float3{ 0, 0, 0 });
                try
                {
                    using float3 = winrt::Windows::Foundation::Numerics::float3;
                    auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(host);
                    visual.Scale(float3{ 1.0f, 1.0f, 1.0f });
                }
                catch (...)
                {
                }
                if (auto apply = SpAccentPickerApply()) { apply.Opacity(0.0); }
                if (auto slider = SpAccentHueSlider()) { slider.Opacity(0.0); }
                host.Visibility(Mux::Visibility::Collapsed);
            }
            else
            {
                host.Height(m_accentPickerToHeight);
                host.Clip(nullptr);
                host.Opacity(1.0);
                host.Translation(winrt::Windows::Foundation::Numerics::float3{ 0, 0, 0 });
                try
                {
                    using float3 = winrt::Windows::Foundation::Numerics::float3;
                    auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(host);
                    visual.Scale(float3{ 1.0f, 1.0f, 1.0f });
                }
                catch (...)
                {
                }
                if (auto apply = SpAccentPickerApply()) { apply.Opacity(1.0); }
                if (auto slider = SpAccentHueSlider()) { slider.Opacity(1.0); }
                UpdateAccentHueThumb();
            }
            StopAccentPickerRendering();
            if (m_hasPendingAccent)
            {
                m_dispatcher.TryEnqueue([this] { ApplyPendingAccent(); });
            }
        }
    }

    void MainWindow::RequestCustomAccent(std::wstring const& hex)
    {
        auto host = SpAccentPickerHost();
        const bool pickerOpen = m_accentPickerOpen && host != nullptr &&
            host.Visibility() == Mux::Visibility::Visible;
        if (!pickerOpen)
        {
            SetCustomAccent(hex);
            return;
        }
        m_pendingAccentHex = hex;
        m_hasPendingAccent = true;
        CloseAccentPicker();
    }

    void MainWindow::ApplyPendingAccent()
    {
        if (!m_hasPendingAccent)
        {
            return;
        }
        m_hasPendingAccent = false;
        std::wstring hex = m_pendingAccentHex;
        m_pendingAccentHex.clear();
        SetCustomAccent(hex);
    }

    void MainWindow::SetCustomAccent(std::wstring const& hex)
    {
        AppSettings settings = SettingsStore::Instance().Get();
        if (settings.CustomAccent == hex)
        {
            RebuildAccentSection();
            return;
        }
        settings.CustomAccent = hex;
        SettingsStore::Instance().Set(settings);
        Material::Rgba seed = EffectiveAccentSeed();
        m_lastAccentSeed = seed;
        m_accentSeedKnown = true;
        BeginAccentTransition(seed);
    }

    void MainWindow::StartAccentWatcher()
    {
        try
        {
            m_uiSettings = winrt::Windows::UI::ViewManagement::UISettings();
            try
            {
                m_motionEnabled = m_uiSettings.AnimationsEnabled();
            }
            catch (...)
            {
            }
            if (!m_accentSeedKnown)
            {
                m_lastAccentSeed = EffectiveAccentSeed();
                m_accentSeedKnown = true;
            }
            m_accentColorToken = m_uiSettings.ColorValuesChanged(
                [this](winrt::Windows::UI::ViewManagement::UISettings const&,
                       winrt::Windows::Foundation::IInspectable const&)
                {
                    auto dispatcher = m_dispatcher;
                    if (dispatcher == nullptr)
                    {
                        return;
                    }
                    dispatcher.TryEnqueue([this]
                    {
                        if (!SettingsStore::Instance().Get().CustomAccent.empty())
                        {
                            return;
                        }
                        Material::Rgba seed = Material::AccentSeed();
                        if (seed.R == m_lastAccentSeed.R &&
                            seed.G == m_lastAccentSeed.G &&
                            seed.B == m_lastAccentSeed.B)
                        {
                            return;
                        }
                        m_lastAccentSeed = seed;
                        BeginAccentTransition(seed);
                    });
                });
        }
        catch (...)
        {
        }

        // 兜底轮询：ColorValuesChanged 并不保证每次换壁纸都触发。
        // 必须轮询和启动时同一个种子源（UISettings）：注册表里的
        // AccentColorMenu 在「自动从背景选色」下可能是旧值，用它会把配色带偏。
        if (m_accentPollTimer == nullptr)
        {
            m_accentPollTimer = m_dispatcher.CreateTimer();
            m_accentPollTimer.Interval(std::chrono::seconds(3));
            m_accentPollTimer.IsRepeating(true);
            m_accentPollTimer.Tick([this](auto const&, auto const&)
            {
                try
                {
                    bool motion = m_uiSettings != nullptr ? m_uiSettings.AnimationsEnabled() : true;
                    if (m_motionEnabled && !motion)
                    {
                        // 系统刚关闭动画：把正在跑的自绘动画落到终值。
                        StopM3eLoader();
                        FinishRingAnimation();
                        StopLowBatteryPulses();
                        ResetElasticRow();
                        StopNameMarquee();
                    }
                    m_motionEnabled = motion;
                }
                catch (...)
                {
                }

                if (!SettingsStore::Instance().Get().CustomAccent.empty())
                {
                    return;
                }
                Material::Rgba seed = Material::AccentSeed();
                if (!m_accentSeedKnown)
                {
                    m_accentSeedKnown = true;
                    m_lastAccentSeed = seed;
                    return;
                }
                if (seed.R == m_lastAccentSeed.R &&
                    seed.G == m_lastAccentSeed.G &&
                    seed.B == m_lastAccentSeed.B)
                {
                    return;
                }
                m_lastAccentSeed = seed;
                BeginAccentTransition(seed);
            });
        }
        m_accentPollTimer.Start();
    }

    // 打开面板后的 320ms 内，系统可能把光标临时切成等待状态（IDC_WAIT）。
    // 这里用 16ms 定时器盯着光标，一旦是等待光标就强制换回箭头，
    // 视觉上就不会再出现转圈。只在这个短窗口内生效，不影响其他程序。
    void MainWindow::StartCursorGuard()
    {
        if (m_cursorGuardTimer == nullptr)
        {
            m_cursorGuardTimer = m_dispatcher.CreateTimer();
            m_cursorGuardTimer.Interval(std::chrono::milliseconds(16));
            m_cursorGuardTimer.IsRepeating(true);
            m_cursorGuardTimer.Tick([this](auto const&, auto const&)
            {
                if (GetTickCount64() >= m_cursorGuardStopTick)
                {
                    m_cursorGuardTimer.Stop();
                    return;
                }
                CURSORINFO info{};
                info.cbSize = sizeof(info);
                if (!GetCursorInfo(&info) || info.hCursor == nullptr)
                {
                    return;
                }
                if (info.hCursor == LoadCursorW(nullptr, IDC_WAIT) ||
                    info.hCursor == LoadCursorW(nullptr, IDC_APPSTARTING))
                {
                    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                }
            });
        }
        m_cursorGuardStopTick = GetTickCount64() + 320;
        m_cursorGuardTimer.Stop();
        m_cursorGuardTimer.Start();
    }

    void MainWindow::StartRefreshIndicator()
    {
        StartRefreshMorph();
        m_refreshSpinning = true;
        m_refreshStartTick = GetTickCount64();
        m_refreshDoneTick = 0;

        if (m_refreshTimer == nullptr)
        {
            m_refreshTimer = m_dispatcher.CreateTimer();
            m_refreshTimer.Interval(std::chrono::milliseconds(40));
            m_refreshTimer.IsRepeating(true);
            m_refreshTimer.Tick([this](auto const&, auto const&) { TickRefreshIndicator(); });
        }
        m_refreshTimer.Stop();
        m_refreshTimer.Start();
    }

    void MainWindow::TickRefreshIndicator()
    {
        if (!m_refreshSpinning)
        {
            if (m_refreshTimer != nullptr)
            {
                m_refreshTimer.Stop();
            }
            return;
        }

        uint64_t now = GetTickCount64();
        uint64_t elapsed = now - m_refreshStartTick;
        // 快照回来就算完成；6 秒兜底，避免引擎没响应时一直转。
        // 最短 450ms ≈ 刚好转过一圈多一点，不再拖到 900ms。
        bool done = m_refreshDoneTick != 0 || elapsed >= 6000;
        if (!done || elapsed < 450)
        {
            return;
        }

        m_refreshTimer.Stop();
        m_refreshSpinning = false;
        FinishRefreshMorph();
        // 详情页“立即刷新”的图标也要收尾；否则快照内容没变时会一直转。
        if (m_detailRefreshIcon != nullptr)
        {
            StopIconSpin(m_detailRefreshIcon);
        }
    }

    void MainWindow::StartRefreshRendering()
    {
        if (m_refreshRenderingHooked)
        {
            return;
        }
        m_refreshRenderingToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&)
            {
                if (m_refreshRenderingHooked)
                {
                    TickRefreshMorph();
                }
            });
        m_refreshRenderingHooked = true;
    }

    void MainWindow::StopRefreshRendering()
    {
        if (!m_refreshRenderingHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_refreshRenderingToken);
        }
        catch (...)
        {
        }
        m_refreshRenderingToken = {};
        m_refreshRenderingHooked = false;
    }

    void MainWindow::UpdateRefreshLoaderShape(double morph, double rotation)
    {
        if (m_refreshLoaderPolygon == nullptr)
        {
            return;
        }
        const int shapeCount = ::MyFinderBattery::M3eShapes::kShapeCount;
        const int pointCount = ::MyFinderBattery::M3eShapes::kPointCount;
        double indexValue = std::floor(morph);
        int index = static_cast<int>(indexValue);
        int from = index % shapeCount;
        if (from < 0)
        {
            from += shapeCount;
        }
        int to = (from + 1) % shapeCount;
        double t = std::clamp(morph - indexValue, 0.0, 1.0);

        double size = m_refreshLoaderPolygon.Width();
        if (!(size > 1.0))
        {
            size = 28.0;
        }
        double scale = size * 0.79 / 2.0;
        double center = size / 2.0;
        std::vector<Point> points;
        points.reserve(static_cast<size_t>(pointCount));
        for (int i = 0; i < pointCount; ++i)
        {
            double x = ::MyFinderBattery::M3eShapes::kShapes[from][i][0] +
                (::MyFinderBattery::M3eShapes::kShapes[to][i][0] -
                    ::MyFinderBattery::M3eShapes::kShapes[from][i][0]) * t;
            double y = ::MyFinderBattery::M3eShapes::kShapes[from][i][1] +
                (::MyFinderBattery::M3eShapes::kShapes[to][i][1] -
                    ::MyFinderBattery::M3eShapes::kShapes[from][i][1]) * t;
            points.push_back(Point{
                static_cast<float>(center + x * scale),
                static_cast<float>(center + y * scale) });
        }
        m_refreshLoaderPolygon.Points().ReplaceAll(points);
        if (m_refreshLoaderRotate != nullptr)
        {
            m_refreshLoaderRotate.Angle(rotation);
        }
    }

    void MainWindow::StartRefreshMorph()
    {
        auto button = RefreshButton();
        if (button == nullptr)
        {
            return;
        }
        if (m_refreshOriginalIcon == nullptr)
        {
            m_refreshOriginalIcon = button.Content().try_as<Controls::FontIcon>();
        }

        auto const& scheme = Material::Current(IsDarkTheme());
        if (m_refreshLoaderContent == nullptr)
        {
            // 36 DIP 按钮里放 28 DIP 的 loading 图形盒，活动形状约 22 DIP；
            // 官方 48/38 的比例缩到按钮尺寸后仍保留留白。
            constexpr double loaderSize = 28.0;
            m_refreshLoaderPolygon = Shapes::Polygon();
            m_refreshLoaderPolygon.Width(loaderSize);
            m_refreshLoaderPolygon.Height(loaderSize);
            m_refreshLoaderPolygon.Fill(SolidColorBrush(ToUiColor(scheme.Primary)));
            m_refreshLoaderPolygon.HorizontalAlignment(Mux::HorizontalAlignment::Center);
            m_refreshLoaderPolygon.VerticalAlignment(Mux::VerticalAlignment::Center);

            m_refreshLoaderRotate = Mux::Media::RotateTransform();
            m_refreshLoaderRotate.CenterX(loaderSize / 2.0);
            m_refreshLoaderRotate.CenterY(loaderSize / 2.0);
            m_refreshLoaderRotate.Angle(0.0);
            m_refreshLoaderPolygon.RenderTransform(m_refreshLoaderRotate);

            m_refreshRestoreIcon = Controls::FontIcon();
            m_refreshRestoreIcon.Glyph(L"\uE72C");
            m_refreshRestoreIcon.FontSize(14.0);
            m_refreshRestoreIcon.Foreground(
                SolidColorBrush(ToUiColor(scheme.OnSecondaryContainer)));
            m_refreshRestoreIcon.HorizontalAlignment(Mux::HorizontalAlignment::Center);
            m_refreshRestoreIcon.VerticalAlignment(Mux::VerticalAlignment::Center);
            m_refreshRestoreIcon.Opacity(0.0);

            m_refreshLoaderContent = Controls::Grid();
            m_refreshLoaderContent.Children().Append(m_refreshLoaderPolygon);
            m_refreshLoaderContent.Children().Append(m_refreshRestoreIcon);
        }
        else
        {
            m_refreshLoaderPolygon.Fill(SolidColorBrush(ToUiColor(scheme.Primary)));
            if (m_refreshRestoreIcon != nullptr)
            {
                m_refreshRestoreIcon.Foreground(
                    SolidColorBrush(ToUiColor(scheme.OnSecondaryContainer)));
            }
        }

        button.Content(m_refreshLoaderContent);
        m_refreshLoaderPolygon.Opacity(1.0);
        if (m_refreshRestoreIcon != nullptr)
        {
            m_refreshRestoreIcon.Opacity(0.0);
        }
        m_refreshFinishing = false;
        m_refreshMorphStart = GetTickCount64();
        m_refreshLoaderLastTick = m_refreshMorphStart;
        m_refreshLoaderSpringPos = 0.0;
        m_refreshLoaderSpringVel = 0.0;
        m_refreshLoaderSpringTarget = 1.0;
        m_refreshLoaderMorphTarget = 1;
        m_refreshLoaderPrevCycle = 0;
        UpdateRefreshLoaderShape(0.0, 0.0);

        if (!MotionEnabled())
        {
            StopRefreshRendering();
            return;
        }
        StartRefreshRendering();
    }

    void MainWindow::TickRefreshMorph()
    {
        auto button = RefreshButton();
        if (button == nullptr || m_refreshLoaderPolygon == nullptr)
        {
            StopRefreshRendering();
            RestoreRefreshButton();
            return;
        }
        uint64_t now = GetTickCount64();
        if (m_refreshFinishing)
        {
            // 加载完成后淡回刷新图标；加载图形继续 morph，不会定格。
            double t = std::clamp(
                static_cast<double>(now - m_refreshFinishStart) / 140.0, 0.0, 1.0);
            double eased = EaseEmphasizedDecelerate(t);
            m_refreshLoaderPolygon.Opacity(1.0 - eased);
            if (m_refreshRestoreIcon != nullptr)
            {
                m_refreshRestoreIcon.Opacity(eased);
            }
            if (t >= 1.0)
            {
                StopRefreshRendering();
                RestoreRefreshButton();
                return;
            }
        }

        double dt = std::clamp(
            static_cast<double>(now - m_refreshLoaderLastTick) / 1000.0, 0.0, 0.05);
        m_refreshLoaderLastTick = now;

        constexpr double shapeSeconds = 0.650;
        double elapsed = static_cast<double>(now - m_refreshMorphStart) / 1000.0;
        int cycle = static_cast<int>(elapsed / shapeSeconds);
        if (cycle > m_refreshLoaderPrevCycle)
        {
            m_refreshLoaderMorphTarget += cycle - m_refreshLoaderPrevCycle;
            m_refreshLoaderPrevCycle = cycle;
            m_refreshLoaderSpringTarget = static_cast<double>(m_refreshLoaderMorphTarget);
        }
        double fraction = std::fmod(elapsed, shapeSeconds) / shapeSeconds;

        // M3E loading indicator 的形状切换：SpringForce stiffness 200 / damping 0.6。
        constexpr double stiffness = 200.0;
        constexpr double dampingRatio = 0.6;
        const double damping = 2.0 * dampingRatio * std::sqrt(stiffness);
        double accel = -stiffness * (m_refreshLoaderSpringPos - m_refreshLoaderSpringTarget) -
            damping * m_refreshLoaderSpringVel;
        m_refreshLoaderSpringVel += accel * dt;
        m_refreshLoaderSpringPos += m_refreshLoaderSpringVel * dt;

        double base = static_cast<double>(m_refreshLoaderMorphTarget - 1);
        double perShape = m_refreshLoaderSpringPos - base;
        double rotation = std::fmod(140.0 * base + 50.0 * fraction + 90.0 * perShape, 360.0);
        if (rotation < 0.0)
        {
            rotation += 360.0;
        }
        UpdateRefreshLoaderShape(m_refreshLoaderSpringPos, rotation);
    }

    void MainWindow::FinishRefreshMorph()
    {
        if (!MotionEnabled() || !m_refreshRenderingHooked)
        {
            StopRefreshRendering();
            RestoreRefreshButton();
            return;
        }
        if (m_refreshFinishing)
        {
            return;
        }
        m_refreshFinishing = true;
        m_refreshFinishStart = GetTickCount64();
    }

    void MainWindow::RestoreRefreshButton()
    {
        StopRefreshRendering();
        m_refreshFinishing = false;
        auto button = RefreshButton();
        if (button != nullptr)
        {
            button.Width(36.0);
            if (m_refreshOriginalIcon != nullptr)
            {
                button.Content(m_refreshOriginalIcon);
            }
        }
        if (m_refreshLoaderPolygon != nullptr)
        {
            m_refreshLoaderPolygon.Opacity(1.0);
        }
        if (m_refreshRestoreIcon != nullptr)
        {
            m_refreshRestoreIcon.Opacity(0.0);
        }
        m_refreshLoaderSpringPos = 0.0;
        m_refreshLoaderSpringVel = 0.0;
        m_refreshLoaderSpringTarget = 1.0;
        m_refreshLoaderMorphTarget = 1;
        m_refreshLoaderPrevCycle = 0;
    }

    void MainWindow::AnimateRefreshPress(bool pressed)
    {
        auto button = RefreshButton();
        if (button == nullptr)
        {
            return;
        }
        if (!MotionEnabled())
        {
            button.CornerRadius(Mux::CornerRadius{ 18, 18, 18, 18 });
            return;
        }
        // M3E icon button pressed 形状：圆角 full(18) -> 8 DIP 的方圆形。
        m_refreshPressTarget = pressed ? 8.0 : 18.0;
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(button);
            auto size = button.ActualSize();
            visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
            auto spring = visual.Compositor().CreateSpringVector3Animation();
            if (pressed)
            {
                // 只压纵向，横向交给 footer 权重弹簧，避免双重加速。
                spring.DampingRatio(0.7f);
                spring.Period(std::chrono::milliseconds(55));
                spring.FinalValue(float3{ 1.0f, 0.94f, 1.0f });
            }
            else
            {
                spring.DampingRatio(0.55f);
                spring.Period(std::chrono::milliseconds(240));
                spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
            }
            visual.StartAnimation(L"Scale", spring);
        }
        catch (...)
        {
        }
        StartRefreshPressRendering();
    }

    void MainWindow::StartRefreshPressRendering()
    {
        if (m_refreshPressHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency))
        {
            m_refreshPressQpcFreq = frequency;
        }
        QueryPerformanceCounter(&m_refreshPressLastQpc);
        m_refreshPressAccum = 0.0;
        m_refreshPressToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&)
            {
                if (m_refreshPressHooked)
                {
                    TickRefreshPress();
                }
            });
        m_refreshPressHooked = true;
    }

    void MainWindow::StopRefreshPressRendering()
    {
        if (!m_refreshPressHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_refreshPressToken);
        }
        catch (...)
        {
        }
        m_refreshPressToken = {};
        m_refreshPressHooked = false;
    }

    void MainWindow::TickRefreshPress()
    {
        auto button = RefreshButton();
        if (button == nullptr || !MotionEnabled())
        {
            button.CornerRadius(Mux::CornerRadius{ 18, 18, 18, 18 });
            StopRefreshPressRendering();
            return;
        }
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = 0.0;
        if (m_refreshPressQpcFreq.QuadPart > 0)
        {
            dt = static_cast<double>(nowQpc.QuadPart - m_refreshPressLastQpc.QuadPart) /
                static_cast<double>(m_refreshPressQpcFreq.QuadPart);
        }
        m_refreshPressLastQpc = nowQpc;
        dt = std::clamp(dt, 0.0, 0.05);
        m_refreshPressAccum += dt;
        constexpr double step = 1.0 / 240.0;
        while (m_refreshPressAccum >= step)
        {
            m_refreshPressAccum -= step;
            StepM3eFastSpatial(m_refreshPressRadius, m_refreshPressVel,
                m_refreshPressTarget, step);
        }
        if (M3eFastSpatialSettled(m_refreshPressRadius, m_refreshPressTarget,
            m_refreshPressVel))
        {
            m_refreshPressRadius = m_refreshPressTarget;
            m_refreshPressVel = 0.0;
        }
        double radius = m_refreshPressRadius;
        button.CornerRadius(Mux::CornerRadius{ radius, radius, radius, radius });
        if (std::abs(m_refreshPressRadius - m_refreshPressTarget) < 0.1 &&
            std::abs(m_refreshPressVel) < 1.0)
        {
            StopRefreshPressRendering();
        }
    }

    void MainWindow::UpdateStaticTextColors()
    {
        // 静态 XAML 里的 {ThemeResource Mf...Brush} 在手动深浅色下不会
        // 重新求值（仍停在启动时的系统主题），这些文字/图标必须命令式重涂。
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);
        auto muted = SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant));
        auto primaryContainer = SolidColorBrush(ToUiColor(scheme.PrimaryContainer));
        auto onPrimaryContainer = SolidColorBrush(ToUiColor(scheme.OnPrimaryContainer));
        auto secondaryContainer = SolidColorBrush(ToUiColor(scheme.SecondaryContainer));
        auto onSecondaryContainer = SolidColorBrush(ToUiColor(scheme.OnSecondaryContainer));

        // 标题栏不铺整条底色：只给返回按钮一个主题色圆形、
        // 给标题一个主题色胶囊，其余融入亚克力。
        if (auto bar = SpTitleBar()) { bar.Background(nullptr); }
        if (auto bar = DtTitleBar()) { bar.Background(nullptr); }
        if (auto button = SpBackButton())
        {
            button.Background(primaryContainer);
            button.Foreground(onPrimaryContainer);
        }
        if (auto button = DtBackButton())
        {
            button.Background(primaryContainer);
            button.Foreground(onPrimaryContainer);
        }
        if (auto chip = SpTitleChip()) { chip.Background(secondaryContainer); }
        if (auto chip = DtTitleChip()) { chip.Background(secondaryContainer); }
        if (auto glyph = SpSettingsGlyph()) { glyph.Foreground(onSecondaryContainer); }
        if (auto text = SpTitleText()) { text.Foreground(onSecondaryContainer); }
        if (auto title = DtTitle()) { title.Foreground(onSecondaryContainer); }
        if (auto text = SpDarkModeStateText()) { text.Foreground(muted); }
        if (auto text = SpMultiTrayStateText()) { text.Foreground(muted); }
        if (auto text = SpAccentPreviewHex()) { text.Foreground(muted); }
        if (auto text = SpTrayDeviceListLabel()) { text.Foreground(muted); }
        if (auto text = SpTrayHint()) { text.Foreground(muted); }
        if (auto text = SpStartupHint()) { text.Foreground(muted); }
        if (auto text = SpDpiCurrentText()) { text.Foreground(muted); }
        if (auto text = SpDpiHint()) { text.Foreground(muted); }
    }

    void MainWindow::UpdateFlyoutTint()
    {
        // 不能让系统亚克力直接当底色：它只跟随系统主题，手动切浅色会
        // 出现“卡片浅、面板还是深色”。这里用 AcrylicBrush 自己给面板
        // 上 tint，既保留毛玻璃，又能随应用主题换浅/深色。
        bool dark = IsDarkTheme();
        auto surface = ToUiColor(Material::Current(dark).Surface);
        // 面板下面仍是 DesktopAcrylicBackdrop 提供的真模糊，
        // 这里只叠一层 40% 的 surface 着色；同时把宿主窗口的
        // immersive dark mode 一起切，系统亚克力的深/浅底色才会跟着变。
        // 只保留很薄的一层着色，主要靠系统亚克力透出壁纸。
        surface.A = 0x33;
        auto brush = SolidColorBrush(surface);

        if (m_popupHwnd == nullptr || !IsWindow(m_popupHwnd))
        {
            m_popupHwnd = FindFlyoutPopupWindow();
        }
        if (m_popupHwnd != nullptr && IsWindow(m_popupHwnd))
        {
            BOOL darkMode = dark ? TRUE : FALSE;
            HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
            if (dwm == nullptr)
            {
                dwm = LoadLibraryW(L"dwmapi.dll");
            }
            if (dwm != nullptr)
            {
                using SetAttr = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
                auto setAttr = reinterpret_cast<SetAttr>(
                    GetProcAddress(dwm, "DwmSetWindowAttribute"));
                if (setAttr != nullptr)
                {
                    // DWMWA_USE_IMMERSIVE_DARK_MODE = 20（Win11）
                    // 主窗口和弹窗都要设置，系统亚克力才会按应用主题取深/浅材质。
                    setAttr(m_popupHwnd, 20, &darkMode, sizeof(darkMode));
                    if (m_hwnd != nullptr)
                    {
                        setAttr(m_hwnd, 20, &darkMode, sizeof(darkMode));
                    }
                }
            }
        }

        try
        {
            if (m_flyoutPresenter != nullptr)
            {
                m_flyoutPresenter.Background(brush);
                return;
            }
            auto parent = Mux::Media::VisualTreeHelper::GetParent(m_panelRoot);
            while (parent != nullptr)
            {
                if (auto presenter = parent.try_as<Controls::FlyoutPresenter>())
                {
                    m_flyoutPresenter = presenter;
                    presenter.Background(brush);
                    break;
                }
                parent = Mux::Media::VisualTreeHelper::GetParent(parent);
            }
        }
        catch (...)
        {
        }
    }

    void MainWindow::UpdateGlassSurfaces()
    {
        try
        {
            bool dark = IsDarkTheme();
            auto const& scheme = Material::Current(dark);

            // 恢复原生亚克力：PagesRoot 不铺 tonal 底色。
            PagesRoot().Background(nullptr);
            UpdateSettingsCardTints();

            // 底部两组小胶囊用不同的 M3 容器角色区分：左组走 secondary，
            // 右组走 primary；文字/图标用对应的 on-container 角色。
            auto leftFill = SolidColorBrush(ToUiColor(scheme.SecondaryContainer));
            auto rightFill = SolidColorBrush(ToUiColor(scheme.PrimaryContainer));
            auto leftInk = SolidColorBrush(ToUiColor(scheme.OnSecondaryContainer));
            auto rightInk = SolidColorBrush(ToUiColor(scheme.OnPrimaryContainer));
            RefreshButton().Background(leftFill);
            StatusPill().Background(leftFill);
            SettingsButton().Background(rightFill);
            MoreButton().Background(rightFill);
            FooterText().Foreground(leftInk);
            RefreshButton().Foreground(leftInk);
            SettingsButton().Foreground(rightInk);
            MoreButton().Foreground(rightInk);
            PcBatteryIcon().Foreground(leftInk);
            PcBatteryText().Foreground(leftInk);
            Material::Rgba divider = scheme.OnSecondaryContainer;
            divider.A = 90;
            StatusDivider().Background(SolidColorBrush(ToUiColor(divider)));

            UpdateStaticTextColors();

            // 设置页的静态卡片也走同一套 tonal surface + 连续圆角。
            for (auto const& child : SpSettingsContent().Children())
            {
                if (auto border = child.try_as<Controls::Border>())
                {
                    ApplyCardSurface(border, 16.0);
                }
            }
            UpdateFlyoutTint();
        }
        catch (...)
        {
        }
    }

    void MainWindow::InitFooterWeightMotion()
    {
        if (m_footerMotionReady)
        {
            return;
        }
        m_footerMotionReady = true;

        // 左组：只有刷新按钮参与宽度变化；状态胶囊不压缩，靠 StackPanel 自然右移。
        m_footerLeftGroup.KeepTotal = false;
        m_footerLeftGroup.Segments = {
            FooterSegment{ RefreshButton(), 36.0, 0.0, 0.0, 0.0, 26.0 }
        };

        // 右组：设置 / 更多共用一个分段胶囊，总宽恒定，一段变宽另一段变窄。
        m_footerRightGroup.KeepTotal = true;
        m_footerRightGroup.Segments = {
            FooterSegment{ SettingsButton(), 42.0, 0.0, 0.0, 0.0, 24.0 },
            FooterSegment{ MoreButton(), 42.0, 0.0, 0.0, 0.0, 24.0 },
        };

        // 设置页的两个二选一分段控件：通过 Grid 列宽做同样的权重让位。
        m_progressSegmentGroup.KeepTotal = true;
        m_progressSegmentGroup.UseColumns = true;
        m_progressSegmentGroup.Segments = {
            FooterSegment{ SpProgressWavyButton(), 0.0, 0.0, 0.0, 0.0, 60.0, SpProgressWavyColumn() },
            FooterSegment{ SpProgressCircleButton(), 0.0, 0.0, 0.0, 0.0, 60.0, SpProgressCircleColumn() },
        };

        m_layoutSegmentGroup.KeepTotal = true;
        m_layoutSegmentGroup.UseColumns = true;
        m_layoutSegmentGroup.Segments = {
            FooterSegment{ SpLayoutFullButton(), 0.0, 0.0, 0.0, 0.0, 60.0, SpLayoutFullColumn() },
            FooterSegment{ SpLayoutTwoButton(), 0.0, 0.0, 0.0, 0.0, 60.0, SpLayoutTwoColumn() },
        };
    }

    void MainWindow::FooterHover(int groupIndex, int segmentIndex, bool on)
    {
        if (!MotionEnabled())
        {
            return;
        }
        InitFooterWeightMotion();
        auto& group = groupIndex == 0 ? m_footerLeftGroup
            : groupIndex == 1 ? m_footerRightGroup
            : groupIndex == 2 ? m_progressSegmentGroup
            : m_layoutSegmentGroup;
        if (segmentIndex < 0 || static_cast<size_t>(segmentIndex) >= group.Segments.size())
        {
            return;
        }
        if (!group.Active)
        {
            group.Active = true;
            for (auto& segment : group.Segments)
            {
                double width = segment.Element != nullptr ? segment.Element.ActualWidth() : 0.0;
                if (group.UseColumns && segment.Column != nullptr)
                {
                    width = segment.Column.ActualWidth();
                }
                // 只在还没有基准时测量一次。页面切换后布局尚未稳定，
                // ActualWidth 可能还是上一帧被撑宽的值，反复测量会让按钮逐次变大。
                if (width > 1.0 && segment.BaseWidth <= 1.0)
                {
                    segment.BaseWidth = width;
                }
                if (group.UseColumns && segment.Column != nullptr && segment.BaseWidth > 1.0)
                {
                    segment.Column.Width(Mux::GridLength(
                        segment.BaseWidth, Mux::GridUnitType::Pixel));
                }
                segment.Offset = 0.0;
                segment.Velocity = 0.0;
            }
        }
        if (!on)
        {
            if (group.HoverSegment == segmentIndex)
            {
                group.HoverSegment = -1;
            }
        }
        else
        {
            group.HoverSegment = segmentIndex;
        }
        StartFooterWeightMotion();
    }

    void MainWindow::FooterPress(int groupIndex, int segmentIndex)
    {
        if (!MotionEnabled())
        {
            return;
        }
        InitFooterWeightMotion();
        auto& group = groupIndex == 0 ? m_footerLeftGroup
            : groupIndex == 1 ? m_footerRightGroup
            : groupIndex == 2 ? m_progressSegmentGroup
            : m_layoutSegmentGroup;
        if (segmentIndex < 0 || static_cast<size_t>(segmentIndex) >= group.Segments.size())
        {
            return;
        }

        if (!group.Active)
        {
            group.Active = true;
            for (auto& segment : group.Segments)
            {
                double width = segment.Element != nullptr ? segment.Element.ActualWidth() : 0.0;
                if (group.UseColumns && segment.Column != nullptr)
                {
                    width = segment.Column.ActualWidth();
                }
                // 只在还没有基准时测量一次。页面切换后布局尚未稳定，
                // ActualWidth 可能还是上一帧被撑宽的值，反复测量会让按钮逐次变大。
                if (width > 1.0 && segment.BaseWidth <= 1.0)
                {
                    segment.BaseWidth = width;
                }
                if (group.UseColumns && segment.Column != nullptr && segment.BaseWidth > 1.0)
                {
                    segment.Column.Width(Mux::GridLength(segment.BaseWidth, Mux::GridUnitType::Pixel));
                }
                segment.Offset = 0.0;
                segment.Velocity = 0.0;
            }
        }
        group.Pressed = segmentIndex;

        // 和参考实现一致：点击后被点段变宽，同组其它段变窄让位。
        // MotionScheme fast spatial 的权重是 1.1 / 0.65，这里换算成 10 DIP 增量。
        double grow = 10.0;
        if (group.KeepTotal)
        {
            for (size_t index = 0; index < group.Segments.size(); ++index)
            {
                if (static_cast<int>(index) == segmentIndex)
                {
                    continue;
                }
                grow = std::min(grow,
                    group.Segments[index].BaseWidth - group.Segments[index].MinWidth - 2.0);
            }
            grow = std::max(0.0, grow);
        }
        for (size_t index = 0; index < group.Segments.size(); ++index)
        {
            bool pressed = static_cast<int>(index) == segmentIndex;
            group.Segments[index].TargetOffset = pressed
                ? grow
                : (group.KeepTotal ? -grow : 0.0);
        }

        // 参考实现是点击后保持 220ms 再弹回，不绑定松开时机。
        m_footerHoldUntil = GetTickCount64() + 220;
        StartFooterWeightMotion();
    }

    void MainWindow::TickFooterWeightMotion(double dt)
    {
        uint64_t now = GetTickCount64();
        if (now >= m_footerHoldUntil)
        {
            for (auto* group : { &m_footerLeftGroup, &m_footerRightGroup, &m_progressSegmentGroup, &m_layoutSegmentGroup })
            {
                if (group->Pressed < 0)
                {
                    continue;
                }
                group->Pressed = -1;
                for (auto& segment : group->Segments)
                {
                    segment.TargetOffset = 0.0;
                }
            }
        }

        // 悬停权重：指针停在设置/更多某一段时，该段 +6、另一段 -6。
        // 按下期间由 FooterPress 的 10/-10 优先。
        for (auto* group : { &m_footerLeftGroup, &m_footerRightGroup,
            &m_progressSegmentGroup, &m_layoutSegmentGroup })
        {
            if (group->Pressed >= 0)
            {
                continue;
            }
            for (size_t index = 0; index < group->Segments.size(); ++index)
            {
                double target = 0.0;
                if (group->HoverSegment >= 0 && group->Segments.size() > 1)
                {
                    // 悬停权重克制一点，只做 3 DIP，避免按钮看起来“变大”。
                    target = static_cast<int>(index) == group->HoverSegment
                        ? 3.0 : -3.0;
                }
                group->Segments[index].TargetOffset = target;
            }
        }

        // MotionScheme.expressive().fastSpatialSpec(): dampingRatio 0.6, stiffness 800.
        constexpr double stiffness = 800.0;
        constexpr double dampingRatio = 0.6;
        const double damping = 2.0 * dampingRatio * std::sqrt(stiffness);

        bool anyActive = false;
        for (auto* group : { &m_footerLeftGroup, &m_footerRightGroup, &m_progressSegmentGroup, &m_layoutSegmentGroup })
        {
            if (!group->Active)
            {
                continue;
            }
            anyActive = true;

            for (auto& segment : group->Segments)
            {
                double accel = -stiffness * (segment.Offset - segment.TargetOffset) -
                    damping * segment.Velocity;
                segment.Velocity += accel * dt;
                segment.Offset += segment.Velocity * dt;
            }

            // 分段胶囊总宽恒定：去掉权重残差，中缝只随布局移动。
            if (group->KeepTotal && !group->Segments.empty())
            {
                double sum = 0.0;
                for (auto const& segment : group->Segments)
                {
                    sum += segment.Offset;
                }
                double mean = sum / static_cast<double>(group->Segments.size());
                for (auto& segment : group->Segments)
                {
                    segment.Offset -= mean;
                }
            }

            ApplyFooterGroupWidths(*group);

            if (group->Pressed < 0)
            {
                bool settled = true;
                for (auto const& segment : group->Segments)
                {
                    if (std::abs(segment.Offset) > 0.02 || std::abs(segment.Velocity) > 0.5)
                    {
                        settled = false;
                        break;
                    }
                }
                if (settled)
                {
                    for (auto& segment : group->Segments)
                    {
                        segment.Offset = 0.0;
                        segment.Velocity = 0.0;
                        segment.TargetOffset = 0.0;
                        if (group->UseColumns && segment.Column != nullptr)
                        {
                            segment.Column.Width(Mux::GridLength(1.0, Mux::GridUnitType::Star));
                        }
                        else if (segment.Element != nullptr)
                        {
                            segment.Element.Width(segment.BaseWidth);
                        }
                    }
                    group->Active = false;
                }
            }
        }

        if (!anyActive)
        {
            StopFooterWeightMotion(false);
        }
    }

    void MainWindow::ApplyFooterGroupWidths(FooterGroupState& group)
    {
        for (auto& segment : group.Segments)
        {
            double width = std::clamp(segment.BaseWidth + segment.Offset,
                segment.MinWidth, segment.BaseWidth + 16.0);
            if (group.UseColumns)
            {
                if (segment.Column != nullptr)
                {
                    segment.Column.Width(Mux::GridLength(width, Mux::GridUnitType::Pixel));
                }
                continue;
            }
            if (segment.Element != nullptr)
            {
                segment.Element.Width(width);
            }
        }
    }

    void MainWindow::StartFooterWeightMotion()
    {
        if (m_footerRenderingHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart == 0)
        {
            return;
        }
        m_footerQpcFreq = frequency;
        QueryPerformanceCounter(&m_footerLastQpc);
        m_footerFrameAccum = 0.0;
        m_footerRenderingToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&)
            {
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                double dt = static_cast<double>(now.QuadPart - m_footerLastQpc.QuadPart) /
                    static_cast<double>(m_footerQpcFreq.QuadPart);
                m_footerLastQpc = now;
                if (dt <= 0.0)
                {
                    return;
                }
                dt = std::min(dt, 0.05);

                // 固定 1/240s 子步，60/120/144Hz 下弹簧都稳定。
                constexpr double step = 1.0 / 240.0;
                m_footerFrameAccum += dt;
                while (m_footerFrameAccum >= step && m_footerRenderingHooked)
                {
                    TickFooterWeightMotion(step);
                    m_footerFrameAccum -= step;
                }
            });
        m_footerRenderingHooked = true;
    }

    void MainWindow::StopFooterWeightMotion(bool snapToBase)
    {
        if (m_footerRenderingHooked)
        {
            Mux::Media::CompositionTarget::Rendering(m_footerRenderingToken);
            m_footerRenderingHooked = false;
            m_footerRenderingToken = {};
        }
        if (snapToBase)
        {
            for (auto* group : { &m_footerLeftGroup, &m_footerRightGroup, &m_progressSegmentGroup, &m_layoutSegmentGroup })
            {
                for (auto& segment : group->Segments)
                {
                    segment.Offset = 0.0;
                    segment.Velocity = 0.0;
                    segment.TargetOffset = 0.0;
                    if (group->UseColumns && segment.Column != nullptr)
                    {
                        segment.Column.Width(Mux::GridLength(1.0, Mux::GridUnitType::Star));
                    }
                    else if (segment.Element != nullptr && segment.BaseWidth > 0.0)
                    {
                        segment.Element.Width(segment.BaseWidth);
                    }
                }
                group->Pressed = -1;
                group->Active = false;
            }
        }
        m_footerHoldUntil = 0;
    }

    void MainWindow::ApplyCardSurface(Controls::Border const& card, double radius)
    {
        // 用户偏好原生亚克力面板，保留原卡片表面；此函数保留为空，避免改动调用点。
        (void)card;
        (void)radius;
    }

    void MainWindow::RefreshMaterialVisuals()
    {
        // 卡片和托盘图标都是代码创建的，颜色不随 ThemeResource 自动刷新，直接重建。
        try
        {
            UpdateLayoutButtons(false);
            UpdateProgressButtons(false);
            UpdateMultiTrayVisuals(SettingsStore::Instance().Get().MultiTray, false);
            UpdateNotificationSettings(false);
            UpdateGlassSurfaces();
            // 主题色/明暗变化后原地刷新色块、chip 与「应用」按钮；
            // 不重建色块，正在进行的按压/释放动画不会被打断。
            RebuildAccentSection();
            // 带弹簧动画，手动/系统主题切换时 handle 都会滑过去。
            UpdateDarkModeVisuals(true);
            // 设置页的托盘设备行、DPI 档位是代码固化的颜色，也随主题/明暗重建。
            RebuildSettingsTrayOptions();
            RebuildSettingsDpiSection();
            RebuildSettingsDeviceList();
            RebuildDeviceCards();
            UpdateSystemBattery();
            // 签名里虽然有主题色，但主题判定有缓存；清空一次强制全量重绘。
            m_trayIconSignatures.clear();
            UpdateTrayIcons();

            // 换主题/强调色时给整个面板一次很短的淡入，掩盖资源重建的硬跳变。
            // 起点只写在关键帧 0 帧里，不改 XAML 属性。
            if (MotionEnabled())
            {
                try
                {
                    using float2 = winrt::Windows::Foundation::Numerics::float2;
                    auto visual = Mux::Hosting::ElementCompositionPreview::
                        GetElementVisual(RootGrid());
                    auto compositor = visual.Compositor();
                    auto easing = compositor.CreateCubicBezierEasingFunction(
                        float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });
                    auto fade = compositor.CreateScalarKeyFrameAnimation();
                    fade.InsertKeyFrame(0.0f, 0.86f);
                    fade.InsertKeyFrame(1.0f, 1.0f, easing);
                    fade.Duration(std::chrono::milliseconds(150));
                    visual.StartAnimation(L"Opacity", fade);
                }
                catch (...)
                {
                }
            }
        }
        catch (...)
        {
        }
    }

    // M3 Shared Axis X：新页从侧面 20px 处滑入并淡入；旧页已立即折叠，避免双层文字。

    void MainWindow::AnimateRootHeightElastic(double from, double to)
    {
        try
        {
            if (from <= 0.0)
            {
                from = 1.0;
            }
            RootGrid().Height(from);
            auto storyboard = Mux::Media::Animation::Storyboard();
            auto resize = Mux::Media::Animation::DoubleAnimation();
            resize.From(from);
            resize.To(to);
            resize.Duration(Mux::Duration(std::chrono::milliseconds(280)));
            resize.EnableDependentAnimation(true);
            resize.FillBehavior(Mux::Media::Animation::FillBehavior::Stop);
            auto easing = Mux::Media::Animation::ElasticEase();
            easing.Oscillations(1);
            easing.Springiness(0.35);
            easing.EasingMode(Mux::Media::Animation::EasingMode::EaseOut);
            resize.EasingFunction(easing);
            Mux::Media::Animation::Storyboard::SetTarget(resize, RootGrid());
            Mux::Media::Animation::Storyboard::SetTargetProperty(resize, L"Height");
            storyboard.Children().Append(resize);
            Mux::Media::RectangleGeometry clip;
            clip.Rect(winrt::Windows::Foundation::Rect{ 0.0f, 0.0f, 340.0f, static_cast<float>(from) });
            RootGrid().Clip(clip);
            storyboard.Completed([this, to](auto const&, auto const&)
            {
                RootGrid().Clip(nullptr);
                RootGrid().Height(to);
            });
            storyboard.Begin();
        }
        catch (...)
        {
            RootGrid().Height(to);
        }
    }

    void MainWindow::ResetPageVisual(Controls::Grid const& page)
    {
        if (page == nullptr)
        {
            return;
        }
        try
        {
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(page);
            visual.StopAnimation(L"Opacity");
            visual.StopAnimation(L"Translation");
            visual.Opacity(1.0f);
            Mux::Hosting::ElementCompositionPreview::SetIsTranslationEnabled(page, true);
            page.Translation(float3{ 0.0f, 0.0f, 0.0f });
        }
        catch (...)
        {
        }
        page.Opacity(1.0);
        page.IsHitTestVisible(true);
    }

    void MainWindow::FinishOutgoingPage()
    {
        if (m_pageExitTimer != nullptr)
        {
            m_pageExitTimer.Stop();
        }
        if (m_navOutgoingPage != nullptr)
        {
            ResetPageVisual(m_navOutgoingPage);
            m_navOutgoingPage.Visibility(Mux::Visibility::Collapsed);
            m_navOutgoingPage = nullptr;
        }
        // 中断/快速连翻时，把所有非当前页折叠，避免残页参与测量。
        for (auto page : { DevicePage(), DetailPage(), SettingsPage() })
        {
            if (page != nullptr && page != m_currentPage)
            {
                page.Visibility(Mux::Visibility::Collapsed);
            }
        }
    }

    void MainWindow::StopNavigationAnimation()
    {
        m_navCompleted = nullptr;
        FinishOutgoingPage();
        ResetPageVisual(DevicePage());
        ResetPageVisual(DetailPage());
        ResetPageVisual(SettingsPage());
        try
        {
            if (m_navRenderingHooked)
            {
                Mux::Media::CompositionTarget::Rendering(m_navRenderingToken);
                m_navRenderingHooked = false;
            }
        }
        catch (...)
        {
        }
        if (m_panelTranslate != nullptr)
        {
            RootGrid().RenderTransform(nullptr);
            m_panelTranslate = nullptr;
        }
        RootGrid().Clip(nullptr);
        PagesRoot().Clip(nullptr);
        m_pagesClip = nullptr;
        RootGrid().Height(std::numeric_limits<double>::quiet_NaN());
    }

    HWND MainWindow::FindFlyoutPopupWindow()
    {
        struct Context
        {
            DWORD pid;
            HWND result;
        };
        Context context{ GetCurrentProcessId(), nullptr };
        EnumWindows([](HWND window, LPARAM param) -> BOOL
        {
            auto context = reinterpret_cast<Context*>(param);
            DWORD pid = 0;
            GetWindowThreadProcessId(window, &pid);
            if (pid != context->pid || !IsWindowVisible(window))
            {
                return TRUE;
            }
            wchar_t className[128]{};
            GetClassNameW(window, className, 128);
            if (wcscmp(className, L"Microsoft.UI.Content.PopupWindowSiteBridge") != 0)
            {
                return TRUE;
            }
            RECT rect{};
            if (!GetWindowRect(window, &rect))
            {
                return TRUE;
            }
            UINT dpi = GetDpiForWindow(window);
            double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
            int contentWidth = static_cast<int>(std::lround(340.0 * scale));
            int width = rect.right - rect.left;
            // 面板弹窗 = 340 DIP 内容 + 阴影；ComboBox 下拉等同进程 popup 更窄。
            if (width < contentWidth || width > contentWidth + 100)
            {
                return TRUE;
            }
            context->result = window;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&context));
        return context.result;
    }

    double MainWindow::MeasurePageHeight(Mux::FrameworkElement const& page)
    {
        page.Measure(Size{ 340.0f, std::numeric_limits<float>::infinity() });
        double height = page.DesiredSize().Height;
        if (height < 1.0)
        {
            height = 360.0;
        }
        return height;
    }

    UINT MainWindow::TrayDpi()
    {
        // 托盘可能停在另一块不同缩放率的屏幕上：优先用弹窗自身 DPI，
        // 否则按托盘图标所在的监视器取有效 DPI，而不是隐藏宿主的 DPI。
        if (m_popupHwnd != nullptr && IsWindow(m_popupHwnd))
        {
            UINT dpi = GetDpiForWindow(m_popupHwnd);
            if (dpi != 0)
            {
                return dpi;
            }
        }
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        HMONITOR monitor = MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST);
        RECT iconRect{};
        if (m_tray != nullptr &&
            m_tray->TryGetCachedRect(
                m_lastTrayIconId != 0 ? m_lastTrayIconId : m_tray->FirstIconId(), iconRect))
        {
            monitor = MonitorFromRect(&iconRect, MONITOR_DEFAULTTONEAREST);
        }
        if (GetMonitorInfoW(monitor, &info))
        {
            HMODULE shcore = GetModuleHandleW(L"shcore.dll");
            if (shcore == nullptr)
            {
                shcore = LoadLibraryW(L"shcore.dll");
            }
            if (shcore != nullptr)
            {
                using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
                auto getDpi = reinterpret_cast<GetDpiForMonitorFn>(
                    GetProcAddress(shcore, "GetDpiForMonitor"));
                if (getDpi != nullptr)
                {
                    UINT x = 0;
                    UINT y = 0;
                    // MDT_EFFECTIVE_DPI = 0
                    if (SUCCEEDED(getDpi(monitor, 0, &x, &y)) && x != 0)
                    {
                        return x;
                    }
                }
            }
        }
        return GetDpiForWindow(m_hwnd);
    }

    void MainWindow::UpdateSettingsScrollMaxHeight()
    {
        double maxPage = 540.0;
        MONITORINFO monitorInfo{};
        monitorInfo.cbSize = sizeof(monitorInfo);
        HMONITOR monitor = MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST);
        RECT iconRect{};
        if (m_tray != nullptr &&
            m_tray->TryGetCachedRect(m_lastTrayIconId != 0 ? m_lastTrayIconId : m_tray->FirstIconId(), iconRect))
        {
            monitor = MonitorFromRect(&iconRect, MONITOR_DEFAULTTONEAREST);
        }
        UINT dpi = (m_popupHwnd != nullptr && IsWindow(m_popupHwnd))
            ? GetDpiForWindow(m_popupHwnd)
            : TrayDpi();
        double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
        if (GetMonitorInfoW(monitor, &monitorInfo))
        {
            // rcWork 是物理像素，MaxHeight 是 DIP。
            double workHeight = static_cast<double>(monitorInfo.rcWork.bottom - monitorInfo.rcWork.top) / scale;
            maxPage = std::min(maxPage, std::max(240.0, workHeight - 48.0));
        }
        SpSettingsScroll().MaxHeight(std::max(160.0, maxPage - 48.0));
    }

    void MainWindow::UpdateDetailScrollMaxHeight()
    {
        double maxPage = 540.0;
        MONITORINFO monitorInfo{};
        monitorInfo.cbSize = sizeof(monitorInfo);
        HMONITOR monitor = MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST);
        RECT iconRect{};
        if (m_tray != nullptr &&
            m_tray->TryGetCachedRect(m_lastTrayIconId != 0 ? m_lastTrayIconId : m_tray->FirstIconId(), iconRect))
        {
            monitor = MonitorFromRect(&iconRect, MONITOR_DEFAULTTONEAREST);
        }
        UINT dpi = (m_popupHwnd != nullptr && IsWindow(m_popupHwnd))
            ? GetDpiForWindow(m_popupHwnd)
            : TrayDpi();
        double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
        if (GetMonitorInfoW(monitor, &monitorInfo))
        {
            double workHeight = static_cast<double>(
                monitorInfo.rcWork.bottom - monitorInfo.rcWork.top) / scale;
            maxPage = std::min(maxPage, std::max(240.0, workHeight - 48.0));
        }
        if (auto scroll = DtScroll())
        {
            scroll.MaxHeight(std::max(160.0, maxPage - 48.0));
        }
    }

    void MainWindow::WarmSettingsLayout()
    {
        if (m_settingsOpen || m_navRenderingHooked || !m_flyoutOpen)
        {
            return;
        }
        double pinned = RootGrid().ActualHeight();
        if (pinned <= 0.0)
        {
            return;
        }

        // 此刻没有下拉框等其它 popup，缓存下来，动画时就不会误改 ComboBox 的弹层。
        if (m_popupHwnd == nullptr || !IsWindow(m_popupHwnd))
        {
            m_popupHwnd = FindFlyoutPopupWindow();
        }

        try
        {
            RootGrid().Height(pinned);
            m_settingsDevices = SettingsStore::Instance().Ordered(m_snapshot.Devices);
            RebuildSettingsPage();
            RebuildStartupSection();
            UpdateSettingsScrollMaxHeight();

            // 合成器透明度动画会 HoldEnd，直接设 Opacity 可能被它覆盖，先停掉。
            auto settingsVisual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(SettingsPage());
            settingsVisual.StopAnimation(L"Opacity");
            settingsVisual.Opacity(0.0f);

            SettingsPage().Visibility(Mux::Visibility::Visible);
            SettingsPage().Measure(Size{ 340.0f, std::numeric_limits<float>::infinity() });
            SettingsPage().UpdateLayout();

            SettingsPage().Visibility(Mux::Visibility::Collapsed);
            settingsVisual.Opacity(1.0f);
        }
        catch (...)
        {
            SettingsPage().Visibility(Mux::Visibility::Collapsed);
        }
        RootGrid().Height(std::numeric_limits<double>::quiet_NaN());
    }

    void MainWindow::AnimateRootHeight(double from, double to, std::function<void()> completed)
    {
        try
        {
            if (from <= 0.0)
            {
                from = std::max(1.0, RootGrid().ActualHeight());
            }
            if (to <= 0.0)
            {
                to = from;
            }

            m_navFrom = from;
            m_navTo = to;
            m_navGrowing = to > from;
            // 变高时内容一次性按目标高度排好，动画期间只改窗口高度和裁切，
            // 避免整页每隔几毫秒重新测量排布。变矮仍按当前高度逐帧布局。
            m_lastWindowHeight = 0;
            QueryPerformanceFrequency(&m_navQpcFreq);
            if (m_navQpcFreq.QuadPart <= 0)
            {
                m_navQpcFreq.QuadPart = 10000000;
            }
            QueryPerformanceCounter(&m_navStartQpc);
            m_navLastApplyQpc = m_navStartQpc;
            m_navLastTickQpc = m_navStartQpc;
            m_navMaxGapMs = 0.0;
            m_navMaxTickMs = 0.0;
            m_navApplyCount = 0;
            m_navCompleted = std::move(completed);

            // 先固定到旧高度，避免开始动画前按两页叠加的高度渲染一帧。
            RootGrid().Height(from);

            // Flyout 的弹窗窗口在内容变高时跟得很慢，期间内容会按最终位置布局、
            // 顶部被裁掉。这里每帧把窗口矩形和内容高度同步推进。
            if (m_popupHwnd == nullptr || !IsWindow(m_popupHwnd))
            {
                m_popupHwnd = FindFlyoutPopupWindow();
            }
            if (m_popupHwnd != nullptr)
            {
                RECT popupRect{};
                GetWindowRect(m_popupHwnd, &popupRect);
                UINT dpi = GetDpiForWindow(m_popupHwnd);
                double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
                m_popupLeft = popupRect.left;
                m_popupBottom = popupRect.bottom;
                m_popupWidth = popupRect.right - popupRect.left;
                // 用固定宽度反推阴影边距，避免动画被中断时用错的旧高度。
                m_popupMarginY = (m_popupWidth -
                    static_cast<int>(std::lround(340.0 * scale))) / 2;
                m_popupFinalTop = m_popupBottom -
                    (static_cast<int>(std::lround(to * scale)) + m_popupMarginY * 2);
            }

            // 依赖属性动画在 WinUI 里被布局循环拖慢；这里按合成帧回调、用高精度
            // 计时器插值，保证 230ms 就是 230ms，且每帧均匀更新。
            if (!m_navRenderingHooked)
            {
                m_navRenderingToken = Mux::Media::CompositionTarget::Rendering(
                    [this](auto const&, auto const&) { TickNavigationHeight(); });
                m_navRenderingHooked = true;
            }
        }
        catch (...)
        {
            if (m_navRenderingHooked)
            {
                try
                {
                    Mux::Media::CompositionTarget::Rendering(m_navRenderingToken);
                }
                catch (...)
                {
                }
                m_navRenderingHooked = false;
            }
            if (m_panelTranslate != nullptr)
            {
                RootGrid().RenderTransform(nullptr);
                m_panelTranslate = nullptr;
            }
            RootGrid().Clip(nullptr);
            RootGrid().Height(std::numeric_limits<double>::quiet_NaN());
            auto callback = std::move(m_navCompleted);
            m_navCompleted = nullptr;
            if (callback)
            {
                callback();
            }
        }
    }

    void MainWindow::TickNavigationHeight()
    {
        const double durationMs = std::max(1.0, m_navDurationMs);
        LARGE_INTEGER tickStart{};
        QueryPerformanceCounter(&tickStart);
        auto recordTick = [this, &tickStart]
        {
            LARGE_INTEGER tickEnd{};
            QueryPerformanceCounter(&tickEnd);
            double ms = static_cast<double>(tickEnd.QuadPart - tickStart.QuadPart) * 1000.0 /
                static_cast<double>(m_navQpcFreq.QuadPart);
            if (ms > m_navMaxTickMs)
            {
                m_navMaxTickMs = ms;
            }
        };
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const double elapsedMs = static_cast<double>(now.QuadPart - m_navStartQpc.QuadPart) *
            1000.0 / static_cast<double>(m_navQpcFreq.QuadPart);
        const double t = std::min(1.0, elapsedMs / durationMs);

        // 记录渲染回调间隔，用来定位切换页时的 UI 线程停顿。
        if (m_navLastTickQpc.QuadPart != 0)
        {
            double gapMs = static_cast<double>(now.QuadPart - m_navLastTickQpc.QuadPart) *
                1000.0 / static_cast<double>(m_navQpcFreq.QuadPart);
            if (gapMs > m_navMaxGapMs)
            {
                m_navMaxGapMs = gapMs;
            }
        }
        m_navLastTickQpc = now;

        // 高度动画按显示刷新率驱动（用户明确否决 60Hz 上限）。
        // 300Hz 下逐帧 SetWindowPos 的成本由上面的外层优化分担：环/波浪延后、
        // 预热避让、重复导航幂等；不再降帧。
        m_navLastApplyQpc = now;
        ++m_navApplyCount;

        // easeOutBack（c1 = 0.42）：末端有约 1% 的轻微过冲回弹。
        // 这是用户要的手感，之前改成单调的 emphasized 曲线就没有回弹了。
        constexpr double c1 = 0.42;
        constexpr double c3 = c1 + 1.0;
        const double u = t - 1.0;
        const double eased = 1.0 + c3 * u * u * u + c1 * u * u;
        // 保留 easeOutBack 的回弹；footer 已从 ContentPanel 的裁剪边界缩进，
        // 收缩时的 2.3 DIP 下冲只会裁到空白，不会再切到胶囊。
        const double current = m_navFrom + (m_navTo - m_navFrom) * eased;

        // 两页交叉期间把页面层裁到当前高度，旧页不会从新页下方露出来。
        if (m_pagesClip == nullptr)
        {
            m_pagesClip = Mux::Media::RectangleGeometry();
        }
        m_pagesClip.Rect(winrt::Windows::Foundation::Rect{
            0.0f, 0.0f, 340.0f, static_cast<float>(std::max(1.0, current)) });
        PagesRoot().Clip(m_pagesClip);

        if (m_popupHwnd != nullptr && IsWindow(m_popupHwnd))
        {
            UINT dpi = GetDpiForWindow(m_popupHwnd);
            double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
            int windowHeight = static_cast<int>(std::lround(current * scale)) + m_popupMarginY * 2;
            if (windowHeight == m_lastWindowHeight && t < 1.0)
            {
                recordTick();
                return;
            }
            m_lastWindowHeight = windowHeight;

            RootGrid().Height(current);
            SetWindowPos(m_popupHwnd, nullptr,
                m_popupLeft, m_popupBottom - windowHeight,
                m_popupWidth, windowHeight,
                SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER);

            // 变高时 Flyout 会把内容按最终位置摆放、窗口随后才追上；把内容补到
            // 窗口上沿。变矮时内容已经贴在窗口顶部，不能再动。
            RECT actualRect{};
            if (GetWindowRect(m_popupHwnd, &actualRect))
            {
                if (m_panelTranslate == nullptr)
                {
                    m_panelTranslate = Mux::Media::TranslateTransform();
                    RootGrid().RenderTransform(m_panelTranslate);
                }
                m_panelTranslate.Y(m_navGrowing
                    ? (actualRect.top - m_popupFinalTop) / scale
                    : 0.0);
            }
        }
        else
        {
            RootGrid().Height(current);
        }

        if (t < 1.0)
        {
            recordTick();
            return;
        }

        if (m_navRenderingHooked)
        {
            Mux::Media::CompositionTarget::Rendering(m_navRenderingToken);
            m_navRenderingHooked = false;
        }
        if (m_panelTranslate != nullptr)
        {
            RootGrid().RenderTransform(nullptr);
            m_panelTranslate = nullptr;
        }
        RootGrid().Height(m_navTo);
        recordTick();
        DebugLog(L"nav done from=%.0f to=%.0f applies=%d maxGap=%.1fms maxTick=%.1fms",
            m_navFrom, m_navTo, m_navApplyCount, m_navMaxGapMs, m_navMaxTickMs);
        auto completed = std::move(m_navCompleted);
        m_navCompleted = nullptr;
        if (completed)
        {
            completed();
        }
        RootGrid().Clip(nullptr);
        PagesRoot().Clip(nullptr);
        m_pagesClip = nullptr;
        // 目标高度就是当前页的自然高度，交还 auto，后续内容变化仍能自然撑开。
        RootGrid().Height(std::numeric_limits<double>::quiet_NaN());
    }

    void MainWindow::NavigateToPage(Controls::Grid const& target,
        std::function<void()> afterNavigation)
    {
        if (m_currentPage == nullptr)
        {
            m_currentPage = DevicePage();
        }
        if (m_currentPage == target)
        {
            // 同一手势可能被胶囊和卡片根节点各触发一次；正在切页时不能
            // 提前放行逐帧任务，否则环动画又会和高度动画重叠。
            if (!m_navRenderingHooked && afterNavigation)
            {
                afterNavigation();
            }
            return;
        }

        // 离开设备页时把圆环/空状态 loader 收尾，别让 timer 继续写已折叠的元素。
        if (target != DevicePage())
        {
            FinishRingAnimation();
            StopM3eLoader();
            // 保留 m_waveAnimations：返回设备页时要重播波浪增长和数字滚动，
            // 隐藏期间计时器已停止，path 停在最终值不会继续被写成 0 宽。
        }

        Controls::Grid previous = m_currentPage;
        // 若上一段动画还没结束，从当前实际高度接着走，避免第一帧跳变。
        double interruptedHeight = RootGrid().ActualHeight();
        StopNavigationAnimation();
        // 离开设备页时必须停掉 focus 的弹跳驱动：PointerExited 会在 140ms 后
        // 重新挂上 Rendering 并把 RootGrid/popup 高度压回折叠态，导致详情页先变小。
        StopDeviceFocus(true);

        target.Visibility(Mux::Visibility::Visible);
        target.IsHitTestVisible(true);
        LARGE_INTEGER measureFreq{};
        LARGE_INTEGER measureStart{};
        QueryPerformanceFrequency(&measureFreq);
        QueryPerformanceCounter(&measureStart);
        double toHeight = MeasurePageHeight(target);
        double fromHeight = interruptedHeight > 1.0
            ? interruptedHeight
            : MeasurePageHeight(previous);
        LARGE_INTEGER measureEnd{};
        QueryPerformanceCounter(&measureEnd);
        DebugLog(L"nav measure %.1fms from=%.0f to=%.0f",
            static_cast<double>(measureEnd.QuadPart - measureStart.QuadPart) * 1000.0 /
            static_cast<double>(measureFreq.QuadPart),
            fromHeight, toHeight);

        // 设备页是根页，进入详情/设置向前（从右滑入），返回时反向。
        float direction = target == DevicePage() ? -1.0f : 1.0f;
        m_currentPage = target;
        m_navDurationMs = MotionEnabled() ? 260.0 : 1.0;

        // 旧页立即消失；新页从 96 DIP 外滑入，末尾有约 3 DIP 的轻微过冲回弹。
        if (previous != nullptr && previous != target)
        {
            previous.IsHitTestVisible(false);
            ResetPageVisual(previous);
            previous.Visibility(Mux::Visibility::Collapsed);
        }
        if (MotionEnabled())
        {
            try
            {
                using float2 = winrt::Windows::Foundation::Numerics::float2;
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(target);
                visual.StopAnimation(L"Translation");
                visual.StopAnimation(L"Opacity");
                visual.StopAnimation(L"Scale");
                auto compositor = visual.Compositor();
                auto easing = compositor.CreateCubicBezierEasingFunction(
                    float2{ 0.05f, 0.7f }, float2{ 0.1f, 1.0f });

                auto size = target.ActualSize();
                visual.CenterPoint(float3{
                    size.x > 1.0f ? size.x / 2.0f : 170.0f,
                    size.y > 1.0f ? size.y / 2.0f : 240.0f,
                    0.0f });

                Mux::Hosting::ElementCompositionPreview::SetIsTranslationEnabled(target, true);
                auto slide = compositor.CreateVector3KeyFrameAnimation();
                slide.InsertKeyFrame(0.0f, float3{ direction * 96.0f, 0.0f, 0.0f });
                slide.InsertKeyFrame(0.84f, float3{ -direction * 3.0f, 0.0f, 0.0f }, easing);
                slide.InsertKeyFrame(1.0f, float3{ 0.0f, 0.0f, 0.0f }, easing);
                slide.Duration(std::chrono::milliseconds(300));
                visual.StartAnimation(L"Translation", slide);

                auto fade = compositor.CreateScalarKeyFrameAnimation();
                fade.InsertKeyFrame(0.0f, 0.35f);
                fade.InsertKeyFrame(1.0f, 1.0f, easing);
                fade.Duration(std::chrono::milliseconds(220));
                visual.StartAnimation(L"Opacity", fade);

                auto scale = compositor.CreateVector3KeyFrameAnimation();
                scale.InsertKeyFrame(0.0f, float3{ 0.99f, 0.99f, 1.0f });
                scale.InsertKeyFrame(1.0f, float3{ 1.0f, 1.0f, 1.0f }, easing);
                scale.Duration(std::chrono::milliseconds(300));
                visual.StartAnimation(L"Scale", scale);
            }
            catch (...)
            {
            }
        }

        AnimateRootHeight(fromHeight, toHeight,
            [this, target, afterNavigation = std::move(afterNavigation)]
        {
            if (m_currentPage == target)
            {
                FinishOutgoingPage();
                target.IsHitTestVisible(true);
                if (afterNavigation)
                {
                    afterNavigation();
                }
            }
        });

        if (target == DevicePage() && m_m3eLoaderPolygon != nullptr &&
            m_snapshot.Devices.empty())
        {
            StartM3eLoader(m_m3eLoaderPolygon, m_m3eLoaderSize);
        }
    }

    void MainWindow::ShowDevicePage()
    {
        m_settingsOpen = false;
        m_detailOpen = false;
        // 返回设备页前把可能残留的底部宽度动画吸附回基准，避免胶囊闪一下。
        StopFooterWeightMotion(true);
        if (m_orderRebuildPending)
        {
            m_orderRebuildPending = false;
            RebuildDeviceCards();
        }
        NavigateToPage(DevicePage());
        // 每次进入设备页都重播波浪进度条和数字滚动。
        if (MotionEnabled() && (!m_ringAnimations.empty() || !m_waveAnimations.empty()))
        {
            PrepareRingAnimation();
            StartRingAnimation();
        }
    }

    void MainWindow::ShowSettingsPage(bool immediate)
    {
        if (m_settingsOpen)
        {
            return;
        }
        // 从托盘菜单直接进设置（immediate）不会走 NavigateToPage，
        // 这里主动收掉 focus 动画和底部宽度弹簧，避免残留列宽导致重排闪烁。
        StopFooterWeightMotion(true);
        StopDeviceFocus(true);
        ResetAccentPicker();
        m_settingsOpen = true;
        m_detailOpen = false;
        m_settingsDevices = SettingsStore::Instance().Ordered(m_snapshot.Devices);
        LARGE_INTEGER perfFreq{};
        LARGE_INTEGER rebuildStart{};
        QueryPerformanceFrequency(&perfFreq);
        QueryPerformanceCounter(&rebuildStart);
        RebuildSettingsPage();
        RebuildStartupSection();
        UpdateSettingsScrollMaxHeight();
        LARGE_INTEGER rebuildEnd{};
        QueryPerformanceCounter(&rebuildEnd);
        DebugLog(L"settings rebuild %.1fms",
            static_cast<double>(rebuildEnd.QuadPart - rebuildStart.QuadPart) * 1000.0 /
            static_cast<double>(perfFreq.QuadPart));

        if (immediate)
        {
            // 面板还没显示时直接把设置页摆好：不播 Shared Axis，也不做高度动画，
            // 避免"设备页闪一下再滑过去"。随后整块面板统一做缩放出场。
            DevicePage().Visibility(Mux::Visibility::Collapsed);
            DevicePage().IsHitTestVisible(false);
            SettingsPage().Visibility(Mux::Visibility::Visible);
            SettingsPage().IsHitTestVisible(true);
            SettingsPage().Opacity(1.0);
            SettingsPage().Translation(
                winrt::Windows::Foundation::Numerics::float3{ 0.0f, 0.0f, 0.0f });
            try
            {
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(SettingsPage());
                visual.StopAnimation(L"Opacity");
                visual.StopAnimation(L"Translation");
                visual.Opacity(1.0f);
            }
            catch (...)
            {
            }
            RootGrid().Height(std::numeric_limits<double>::quiet_NaN());
            m_currentPage = SettingsPage();
        }
        else
        {
            NavigateToPage(SettingsPage());
        }

        if (HasCommandLineArgument(L"--auto-back"))
        {
            if (m_autoBackTimer == nullptr)
            {
                m_autoBackTimer = m_dispatcher.CreateTimer();
                m_autoBackTimer.Interval(std::chrono::seconds(2));
                m_autoBackTimer.IsRepeating(false);
                m_autoBackTimer.Tick([this](auto const&, auto const&)
                {
                    m_autoBackTimer.Stop();
                    if (m_settingsOpen)
                    {
                        HideSettingsPage();
                    }
                });
            }
            m_autoBackTimer.Stop();
            m_autoBackTimer.Start();
        }
    }

    void MainWindow::HideSettingsPage()
    {
        if (!m_settingsOpen)
        {
            return;
        }
        ResetElasticRow();
        ResetNotifyChipRow();
        ShowDevicePage();
    }

    void MainWindow::SetDpiForDevice(std::wstring const& deviceId, int dpi)
    {
        if (!m_engine)
        {
            return;
        }
        for (auto const& device : m_snapshot.Devices)
        {
            if (device.Id == deviceId && device.Dpi.CanSet && !device.Dpi.TargetToken.empty())
            {
                m_dpiWritePendingValue = dpi;
                m_dpiWritePendingUntil = GetTickCount64() + 2500;
                m_engine->RequestSetDpi(deviceId, dpi, device.Dpi.Current, device.Dpi.TargetToken);
                return;
            }
        }
    }

    void MainWindow::ApplyDpiSlider()
    {
        if (m_settingsDpiDeviceId.empty())
        {
            return;
        }
        for (auto const& device : m_settingsDevices)
        {
            if (device.Id != m_settingsDpiDeviceId)
            {
                continue;
            }
            if (!device.Dpi.HasCustom || !device.Dpi.CanSet ||
                m_dpiSliderValue == m_dpiSliderAppliedValue)
            {
                return;
            }
            SpDpiHint().Text(L"正在写入 DPI，等待设备确认…");
            SpDpiCurrentText().Text(winrt::hstring(
                L"当前 DPI：" + std::to_wstring(m_dpiSliderValue)));
            SetDpiForDevice(m_settingsDpiDeviceId, m_dpiSliderValue);
            return;
        }
    }

    std::wstring MainWindow::DpiRangeText() const
    {
        return std::to_wstring(static_cast<int>(m_dpiSliderMin)) + L"–" +
            std::to_wstring(static_cast<int>(m_dpiSliderMax)) + L" · 步进 " +
            std::to_wstring(static_cast<int>(m_dpiSliderStep)) + L" · ";
    }

    bool MainWindow::TryParseDpiEditValue(std::wstring const& text, int& value) const
    {
        if (text.empty())
        {
            return false;
        }
        int parsed = 0;
        try
        {
            size_t consumed = 0;
            parsed = std::stoi(text, &consumed);
            if (consumed != text.size())
            {
                return false;
            }
        }
        catch (std::exception const&)
        {
            return false;
        }
        for (auto const& device : m_settingsDevices)
        {
            if (device.Id != m_settingsDpiDeviceId)
            {
                continue;
            }
            auto const& dpi = device.Dpi;
            if (!dpi.HasCustom || !dpi.CanSet || dpi.CustomStep <= 0)
            {
                return false;
            }
            if (parsed < dpi.CustomMin || parsed > dpi.CustomMax ||
                (parsed - dpi.CustomMin) % dpi.CustomStep != 0)
            {
                return false;
            }
            value = parsed;
            return true;
        }
        return false;
    }

    void MainWindow::UpdateDpiEditHint()
    {
        if (!m_dpiValueEditing)
        {
            return;
        }
        std::wstring text = SpDpiValueEdit().Text().c_str();
        if (text.empty())
        {
            SpDpiHint().Text(winrt::hstring(DpiRangeText() + L"输入后按 Enter 或点外部应用。"));
            return;
        }
        int value = 0;
        if (TryParseDpiEditValue(text, value))
        {
            SpDpiHint().Text(winrt::hstring(DpiRangeText() + L"Enter 或点外部应用。"));
        }
        else
        {
            SpDpiHint().Text(winrt::hstring(DpiRangeText() + L"请输入范围内的数字。"));
        }
    }

    void MainWindow::FinishDpiValueEditOnDismiss()
    {
        if (!m_dpiValueEditing)
        {
            return;
        }
        // 空输入才取消；有内容就按 Enter 同样处理，合法则应用。
        if (SpDpiValueEdit().Text().empty())
        {
            CancelDpiValueEdit();
            return;
        }
        CommitDpiValueEdit();
    }

    void MainWindow::BeginDpiValueEdit()
    {
        if (m_dpiValueEditing || m_settingsDpiDeviceId.empty())
        {
            return;
        }
        for (auto const& device : m_settingsDevices)
        {
            if (device.Id != m_settingsDpiDeviceId)
            {
                continue;
            }
            if (!device.Dpi.HasCustom || !device.Dpi.CanSet)
            {
                return;
            }
            m_dpiValueEditing = true;
            DebugLog(L"dpi edit begin");
            // Flyout 弹窗本身是 WS_EX_NOACTIVATE；先把宿主窗口抢回前台，
            // TextBox 才可能拿到键盘焦点。
            SetForegroundWindow(m_hwnd);
            if (m_dpiApplyTimer != nullptr)
            {
                m_dpiApplyTimer.Stop();
            }
            if (SpDpiValueHover() != nullptr)
            {
                SpDpiValueHover().Opacity(0.0);
            }
            SpDpiSliderValue().Visibility(Mux::Visibility::Collapsed);
            SpDpiValueEdit().Text(L"");
            SpDpiValueEdit().Visibility(Mux::Visibility::Visible);
            UpdateDpiEditHint();
            AnimateDpiValueChip(true);
            StopDpiSliderSpring();
            SpDpiValueEdit().Focus(Mux::FocusState::Programmatic);
            // 弹窗首帧可能还没就绪，下个调度回合把 Win32 焦点显式打到 popup。
            m_dispatcher.TryEnqueue([this]
            {
                if (!m_dpiValueEditing || SpDpiValueEdit() == nullptr)
                {
                    return;
                }
                SetForegroundWindow(m_hwnd);
                HWND popup = FindFlyoutPopupWindow();
                if (popup != nullptr)
                {
                    ::SetFocus(popup);
                }
                SpDpiValueEdit().Focus(Mux::FocusState::Programmatic);
                DebugLog(L"dpi edit focus fg=%p popup=%p", GetForegroundWindow(), popup);
            });
            return;
        }
    }

    void MainWindow::CommitDpiValueEdit()
    {
        if (!m_dpiValueEditing)
        {
            return;
        }
        Models::DeviceInfo const* selected = nullptr;
        for (auto const& device : m_settingsDevices)
        {
            if (device.Id == m_settingsDpiDeviceId)
            {
                selected = &device;
                break;
            }
        }
        if (selected == nullptr || !selected->Dpi.HasCustom || !selected->Dpi.CanSet)
        {
            CancelDpiValueEdit();
            return;
        }
        std::wstring text = SpDpiValueEdit().Text().c_str();
        DebugLog(L"dpi edit try text=%s", text.c_str());
        if (text.empty())
        {
            DebugLog(L"dpi edit cancel empty");
            CancelDpiValueEdit();
            return;
        }
        int value = 0;
        try
        {
            size_t consumed = 0;
            value = std::stoi(text, &consumed);
            if (consumed != text.size())
            {
                throw std::invalid_argument("trailing");
            }
        }
        catch (std::exception const&)
        {
            DebugLog(L"dpi edit reject non-numeric text=%s", text.c_str());
            SpDpiHint().Text(L"请输入数字 DPI。");
            SpDpiValueEdit().SelectAll();
            SetForegroundWindow(m_hwnd);
            if (HWND popup = FindFlyoutPopupWindow())
            {
                ::SetFocus(popup);
            }
            SpDpiValueEdit().Focus(Mux::FocusState::Programmatic);
            return;
        }
        auto const& dpi = selected->Dpi;
        if (dpi.CustomStep <= 0 || value < dpi.CustomMin || value > dpi.CustomMax ||
            (value - dpi.CustomMin) % dpi.CustomStep != 0)
        {
            DebugLog(L"dpi edit reject range text=%s value=%d min=%d max=%d step=%d",
                text.c_str(), value, dpi.CustomMin, dpi.CustomMax, dpi.CustomStep);
            SpDpiHint().Text(winrt::hstring(DpiRangeText() + L"请重新输入。"));
            SpDpiValueEdit().SelectAll();
            SetForegroundWindow(m_hwnd);
            if (HWND popup = FindFlyoutPopupWindow())
            {
                ::SetFocus(popup);
            }
            SpDpiValueEdit().Focus(Mux::FocusState::Programmatic);
            return;
        }

        DebugLog(L"dpi edit commit=%s", text.c_str());
        m_dpiValueEditing = false;
        SpDpiValueEdit().Visibility(Mux::Visibility::Collapsed);
        SpDpiSliderValue().Visibility(Mux::Visibility::Visible);
        AnimateDpiValueChip(false);
        SpDpiSliderValue().Text(winrt::hstring(std::to_wstring(value)));
        m_dpiSliderValue = value;
        double span = std::max(1.0, m_dpiSliderMax - m_dpiSliderMin);
        m_dpiSliderTargetRatio = std::clamp(
            (m_dpiSliderValue - m_dpiSliderMin) / span, 0.0, 1.0);
        StartDpiSliderSpring();
        SpDpiCurrentText().Text(winrt::hstring(L"当前 DPI：" + std::to_wstring(value)));
        if (m_dpiSliderValue != m_dpiSliderAppliedValue)
        {
            SpDpiHint().Text(L"正在写入 DPI，等待设备确认…");
            SetDpiForDevice(m_settingsDpiDeviceId, value);
        }
        else
        {
            SpDpiHint().Text(winrt::hstring(DpiRangeText() + L"松开自动应用。"));
        }
    }

    void MainWindow::CancelDpiValueEdit()
    {
        if (!m_dpiValueEditing)
        {
            return;
        }
        m_dpiValueEditing = false;
        SpDpiValueEdit().Visibility(Mux::Visibility::Collapsed);
        SpDpiValueEdit().Text(L"");
        SpDpiSliderValue().Visibility(Mux::Visibility::Visible);
        AnimateDpiValueChip(false);
        if (SpDpiValueHover() != nullptr)
        {
            SpDpiValueHover().Opacity(0.0);
        }
        SpDpiHint().Text(winrt::hstring(DpiRangeText() + L"松开自动应用。"));
    }

    void MainWindow::AnimateDpiValueChip(bool editing)
    {
        double toWidth = editing ? 72.0 : 54.0;
        double toRadius = editing ? 10.0 : 14.0;
        double fromWidth = SpDpiValueChip().Width();
        if (!(fromWidth > 0.0))
        {
            fromWidth = editing ? 54.0 : 72.0;
        }
        double fromRadius = SpDpiValueChipBg().CornerRadius().TopLeft;
        if (!(fromRadius > 0.0))
        {
            fromRadius = editing ? 14.0 : 10.0;
        }
        if (!MotionEnabled())
        {
            SpDpiValueChip().Width(toWidth);
            Mux::CornerRadius radius{ static_cast<float>(toRadius), static_cast<float>(toRadius),
                                      static_cast<float>(toRadius), static_cast<float>(toRadius) };
            SpDpiValueChipBg().CornerRadius(radius);
            SpDpiValueHover().CornerRadius(radius);
            StopDpiChipSpring();
            return;
        }

        // 宽度和圆角都走弹簧：宽度允许轻微过冲，圆角临界阻尼。
        m_dpiChipWidth = fromWidth;
        m_dpiChipRadius = fromRadius;
        m_dpiChipWidthVelocity = 0.0;
        m_dpiChipRadiusVelocity = 0.0;
        m_dpiChipToWidth = toWidth;
        m_dpiChipToRadius = toRadius;

        if (editing)
        {
            try
            {
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto chip = SpDpiValueChip();
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(chip);
                auto size = chip.ActualSize();
                visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
                visual.Scale(float3{ 0.94f, 0.96f, 1.0f });
                auto spring = visual.Compositor().CreateSpringVector3Animation();
                spring.DampingRatio(0.5f);
                spring.Period(std::chrono::milliseconds(220));
                spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
                visual.StartAnimation(L"Scale", spring);
            }
            catch (...)
            {
            }
        }

        StartDpiChipSpring();
    }

    void MainWindow::StartDpiChipSpring()
    {
        if (m_dpiChipSpringHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency))
        {
            m_dpiChipSpringFreq = frequency;
        }
        QueryPerformanceCounter(&m_dpiChipSpringLast);
        m_dpiChipSpringToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&)
            {
                if (m_dpiChipSpringHooked)
                {
                    TickDpiChipSpring();
                }
            });
        m_dpiChipSpringHooked = true;
    }

    void MainWindow::TickDpiChipSpring()
    {
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = 0.0;
        if (m_dpiChipSpringFreq.QuadPart > 0)
        {
            dt = static_cast<double>(nowQpc.QuadPart - m_dpiChipSpringLast.QuadPart) /
                static_cast<double>(m_dpiChipSpringFreq.QuadPart);
        }
        m_dpiChipSpringLast = nowQpc;
        dt = std::clamp(dt, 0.0, 0.05);

        constexpr double widthStiffness = 500.0;
        constexpr double widthDamping = 2.0 * 0.6 * 22.360679775;
        constexpr double radiusStiffness = 800.0;
        constexpr double radiusDamping = 2.0 * 28.284271247;
        double remaining = dt;
        while (remaining > 0.0)
        {
            double h = std::min(remaining, 1.0 / 240.0);
            double wa = -widthStiffness * (m_dpiChipWidth - m_dpiChipToWidth) -
                widthDamping * m_dpiChipWidthVelocity;
            m_dpiChipWidthVelocity += wa * h;
            m_dpiChipWidth += m_dpiChipWidthVelocity * h;

            double ra = -radiusStiffness * (m_dpiChipRadius - m_dpiChipToRadius) -
                radiusDamping * m_dpiChipRadiusVelocity;
            m_dpiChipRadiusVelocity += ra * h;
            m_dpiChipRadius += m_dpiChipRadiusVelocity * h;
            remaining -= h;
        }
        SpDpiValueChip().Width(m_dpiChipWidth);
        Mux::CornerRadius corners{
            static_cast<float>(m_dpiChipRadius), static_cast<float>(m_dpiChipRadius),
            static_cast<float>(m_dpiChipRadius), static_cast<float>(m_dpiChipRadius) };
        SpDpiValueChipBg().CornerRadius(corners);
        SpDpiValueHover().CornerRadius(corners);
        if (std::abs(m_dpiChipWidth - m_dpiChipToWidth) < 0.05 &&
            std::abs(m_dpiChipWidthVelocity) < 0.5 &&
            std::abs(m_dpiChipRadius - m_dpiChipToRadius) < 0.05 &&
            std::abs(m_dpiChipRadiusVelocity) < 0.5)
        {
            SpDpiValueChip().Width(m_dpiChipToWidth);
            Mux::CornerRadius finalCorners{
                static_cast<float>(m_dpiChipToRadius), static_cast<float>(m_dpiChipToRadius),
                static_cast<float>(m_dpiChipToRadius), static_cast<float>(m_dpiChipToRadius) };
            SpDpiValueChipBg().CornerRadius(finalCorners);
            SpDpiValueHover().CornerRadius(finalCorners);
            StopDpiChipSpring();
        }
    }

    void MainWindow::StopDpiChipSpring()
    {
        if (!m_dpiChipSpringHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_dpiChipSpringToken);
        }
        catch (...)
        {
        }
        m_dpiChipSpringToken = {};
        m_dpiChipSpringHooked = false;
    }

    void MainWindow::ScheduleDpiDeferredRefresh()
    {
        if (m_dpiDeferredRefresh == nullptr)
        {
            m_dpiDeferredRefresh = m_dispatcher.CreateTimer();
            m_dpiDeferredRefresh.Interval(std::chrono::milliseconds(400));
            m_dpiDeferredRefresh.IsRepeating(false);
            m_dpiDeferredRefresh.Tick([this](auto const&, auto const&)
            {
                m_dpiDeferredRefresh.Stop();
                if (!m_settingsOpen)
                {
                    return;
                }
                const bool busy = m_dpiSliderDragging || m_dpiValueEditing ||
                    m_dpiSliderSpringHooked || m_dpiChipSpringHooked ||
                    (m_dpiWritePendingUntil != 0 && GetTickCount64() < m_dpiWritePendingUntil);
                if (busy)
                {
                    ScheduleDpiDeferredRefresh();
                    return;
                }
                m_settingsDevices = SettingsStore::Instance().Ordered(m_snapshot.Devices);
                RebuildSettingsDpiSection();
            });
        }
        m_dpiDeferredRefresh.Stop();
        m_dpiDeferredRefresh.Start();
    }

    void MainWindow::HookDpiSlider()
    {
        if (m_dpiSliderHooked)
        {
            return;
        }
        auto slider = SpDpiSlider();
        if (slider == nullptr)
        {
            return;
        }
        m_dpiSliderHooked = true;
        slider.SizeChanged([this](auto const&, auto const&)
        {
            UpdateDpiSliderVisuals();
        });
        auto onPressed = Mux::Input::PointerEventHandler(
            [this](auto const& sender, Mux::Input::PointerRoutedEventArgs const& e)
            {
                auto element = sender.template as<Mux::UIElement>();
                if (element == nullptr)
                {
                    return;
                }
                m_dpiSliderDragging = true;
                // 上一次松手的自动应用如果还没落，先取消，别在拖动中途写回旧值。
                if (m_dpiApplyTimer != nullptr)
                {
                    m_dpiApplyTimer.Stop();
                }
                if (auto thumb = SpDpiSliderThumb())
                {
                    thumb.Width(2.0);   // 紧凑滑杆：按下 2×28
                    if (MotionEnabled())
                    {
                        try
                        {
                            auto visual = Mux::Hosting::ElementCompositionPreview::
                                GetElementVisual(thumb);
                            visual.StopAnimation(L"Scale");
                            using float3 = winrt::Windows::Foundation::Numerics::float3;
                            visual.Scale(float3{ 1.0f, 1.0f, 1.0f });
                        }
                        catch (...)
                        {
                        }
                    }
                }
                if (auto scroll = SpSettingsScroll())
                {
                    scroll.VerticalScrollMode(Controls::ScrollMode::Disabled);
                }
                element.CapturePointer(e.Pointer());
                UpdateDpiSliderFromPointer(e.GetCurrentPoint(element).Position().X);
                e.Handled(true);
            });
        auto onMoved = Mux::Input::PointerEventHandler(
            [this](auto const& sender, Mux::Input::PointerRoutedEventArgs const& e)
            {
                if (!m_dpiSliderDragging)
                {
                    return;
                }
                auto element = sender.template as<Mux::UIElement>();
                if (element == nullptr)
                {
                    return;
                }
                UpdateDpiSliderFromPointer(e.GetCurrentPoint(element).Position().X);
                e.Handled(true);
            });
        auto onReleased = Mux::Input::PointerEventHandler(
            [this](auto const& sender, Mux::Input::PointerRoutedEventArgs const& e)
            {
                if (!m_dpiSliderDragging)
                {
                    return;
                }
                m_dpiSliderDragging = false;
                m_dpiSettingsPending = false;
                if (auto thumb = SpDpiSliderThumb())
                {
                    thumb.Width(3.0);
                    if (MotionEnabled())
                    {
                        try
                        {
                            auto visual = Mux::Hosting::ElementCompositionPreview::
                                GetElementVisual(thumb);
                            auto size = thumb.ActualSize();
                            using float3 = winrt::Windows::Foundation::Numerics::float3;
                            visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
                            visual.Scale(float3{ 0.7f, 0.92f, 1.0f });
                            auto spring = visual.Compositor().CreateSpringVector3Animation();
                            spring.DampingRatio(0.55f);
                            spring.Period(std::chrono::milliseconds(220));
                            spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
                            visual.StartAnimation(L"Scale", spring);
                        }
                        catch (...)
                        {
                        }
                    }
                }
                if (auto scroll = SpSettingsScroll())
                {
                    scroll.VerticalScrollMode(Controls::ScrollMode::Auto);
                }
                // 滑到哪自动应用：松开后等 350ms，连续拖动只写最终值。
                if (m_dpiSliderValue != m_dpiSliderAppliedValue)
                {
                    if (m_dpiApplyTimer == nullptr)
                    {
                        m_dpiApplyTimer = m_dispatcher.CreateTimer();
                        m_dpiApplyTimer.Interval(std::chrono::milliseconds(350));
                        m_dpiApplyTimer.IsRepeating(false);
                        m_dpiApplyTimer.Tick([this](auto const&, auto const&)
                        {
                            m_dpiApplyTimer.Stop();
                            ApplyDpiSlider();
                        });
                    }
                    m_dpiApplyTimer.Stop();
                    m_dpiApplyTimer.Start();
                }
                try
                {
                    auto element = sender.template as<Mux::UIElement>();
                    if (element != nullptr)
                    {
                        element.ReleasePointerCapture(e.Pointer());
                    }
                }
                catch (...)
                {
                }
                UpdateDpiSliderVisuals();
                e.Handled(true);
            });
        slider.AddHandler(Mux::UIElement::PointerPressedEvent(), winrt::box_value(onPressed), true);
        slider.AddHandler(Mux::UIElement::PointerMovedEvent(), winrt::box_value(onMoved), true);
        slider.AddHandler(Mux::UIElement::PointerReleasedEvent(), winrt::box_value(onReleased), true);
        slider.AddHandler(Mux::UIElement::PointerCanceledEvent(), winrt::box_value(onReleased), true);
        slider.AddHandler(Mux::UIElement::PointerCaptureLostEvent(), winrt::box_value(onReleased), true);
    }

    void MainWindow::UpdateDpiSliderFromPointer(double x)
    {
        auto slider = SpDpiSlider();
        auto thumb = SpDpiSliderThumb();
        if (slider == nullptr || thumb == nullptr)
        {
            return;
        }
        double width = slider.ActualWidth();
        if (width <= 1.0)
        {
            return;
        }
        double thumbWidth = thumb.Width();
        if (!(thumbWidth > 0.0))
        {
            thumbWidth = 3.0;
        }
        double travel = std::max(1.0, width - thumbWidth);
        double fraction = std::clamp((x - thumbWidth / 2.0) / travel, 0.0, 1.0);
        double raw = m_dpiSliderMin + fraction * (m_dpiSliderMax - m_dpiSliderMin);
        double steps = std::round((raw - m_dpiSliderMin) / std::max(1.0, m_dpiSliderStep));
        int value = static_cast<int>(m_dpiSliderMin + steps * m_dpiSliderStep);
        m_dpiSliderValue = std::clamp(value,
            static_cast<int>(m_dpiSliderMin), static_cast<int>(m_dpiSliderMax));
        if (auto label = SpDpiSliderValue())
        {
            label.Text(winrt::hstring(std::to_wstring(m_dpiSliderValue)));
        }
        // 位置轴走弹簧（ζ0.55 / 450ms），拖动时手柄带一点跟随和回弹。
        double span = std::max(1.0, m_dpiSliderMax - m_dpiSliderMin);
        m_dpiSliderTargetRatio = std::clamp(
            (m_dpiSliderValue - m_dpiSliderMin) / span, 0.0, 1.0);
        StartDpiSliderSpring();
    }

    void MainWindow::StartDpiSliderSpring()
    {
        if (m_dpiSliderSpringHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency))
        {
            m_dpiSliderSpringFreq = frequency;
        }
        QueryPerformanceCounter(&m_dpiSliderSpringLast);
        m_dpiSliderSpringToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&)
            {
                if (m_dpiSliderSpringHooked)
                {
                    TickDpiSliderSpring();
                }
            });
        m_dpiSliderSpringHooked = true;
    }

    void MainWindow::TickDpiSliderSpring()
    {
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = 0.0;
        if (m_dpiSliderSpringFreq.QuadPart > 0)
        {
            dt = static_cast<double>(nowQpc.QuadPart - m_dpiSliderSpringLast.QuadPart) /
                static_cast<double>(m_dpiSliderSpringFreq.QuadPart);
        }
        m_dpiSliderSpringLast = nowQpc;
        dt = std::clamp(dt, 0.0, 0.05);

        // MechControl M3Slider：ζ0.55，stiffness 450（不是周期 450ms）。
        constexpr double dampingRatio = 0.55;
        constexpr double stiffness = 450.0;
        const double damping = 2.0 * dampingRatio * std::sqrt(stiffness);
        constexpr double substep = 1.0 / 240.0;
        double remaining = dt;
        while (remaining > 0.0)
        {
            double h = std::min(remaining, substep);
            double accel = -stiffness * (m_dpiSliderDisplayRatio - m_dpiSliderTargetRatio) -
                damping * m_dpiSliderVelocity;
            m_dpiSliderVelocity += accel * h;
            m_dpiSliderDisplayRatio += m_dpiSliderVelocity * h;
            remaining -= h;
        }
        UpdateDpiSliderVisuals();

        if (std::abs(m_dpiSliderDisplayRatio - m_dpiSliderTargetRatio) < 0.0003 &&
            std::abs(m_dpiSliderVelocity) < 0.0003)
        {
            m_dpiSliderDisplayRatio = m_dpiSliderTargetRatio;
            m_dpiSliderVelocity = 0.0;
            UpdateDpiSliderVisuals();
            StopDpiSliderSpring();
        }
    }

    void MainWindow::StopDpiSliderSpring()
    {
        if (!m_dpiSliderSpringHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_dpiSliderSpringToken);
        }
        catch (...)
        {
        }
        m_dpiSliderSpringToken = {};
        m_dpiSliderSpringHooked = false;
    }

    void MainWindow::UpdateDpiSliderVisuals()
    {
        auto slider = SpDpiSlider();
        auto thumb = SpDpiSliderThumb();
        auto active = SpDpiSliderTrackActive();
        auto inactive = SpDpiSliderTrackInactive();
        if (slider == nullptr || thumb == nullptr || active == nullptr || inactive == nullptr)
        {
            return;
        }
        double width = slider.ActualWidth();
        if (width <= 1.0)
        {
            return;
        }
        double thumbWidth = thumb.Width();
        if (!(thumbWidth > 0.0))
        {
            thumbWidth = 3.0;
        }
        double travel = std::max(0.0, width - thumbWidth);
        double fraction = std::clamp(m_dpiSliderDisplayRatio, 0.0, 1.0);
        double thumbLeft = fraction * travel;
        double center = thumbLeft + thumbWidth / 2.0;

        // 手柄两侧各 5 DIP 空隙：已完成/未完成轨道都不穿过手柄，短滑杆也能看清。
        constexpr double gap = 5.0;
        double activeWidth = std::max(0.0, center - gap);
        double inactiveStart = std::min(width, center + gap);
        double inactiveWidth = std::max(0.0, width - inactiveStart);

        thumb.Margin(Mux::Thickness{ thumbLeft, 0.0, 0.0, 0.0 });
        active.Width(activeWidth);
        inactive.Margin(Mux::Thickness{ inactiveStart, 0.0, 0.0, 0.0 });
        inactive.Width(inactiveWidth);
    }

    void MainWindow::ResetPanelAfterClose()
    {
        DebugLog(L"flyout closed/reset");
        m_lastFlyoutClosedTick = GetTickCount64();
        UninstallMouseHook();
        ResetElasticRow();
        ResetNotifyChipRow();
        StopM3eLoader();
        FinishRingAnimation();
        StopNavigationAnimation();
        ResetAccentPicker();
        StopFooterWeightMotion(true);
        if (m_warmTimer != nullptr)
        {
            m_warmTimer.Stop();
        }
        if (m_autoBackTimer != nullptr)
        {
            m_autoBackTimer.Stop();
        }
        // 覆盖层必须和主面板一起清理，避免 Flyout 被 light-dismiss 后残留。
        StopDeviceFocus(true);
        if (m_dpiValueEditing)
        {
            // 面板被外部点击关闭时，合法输入也要落盘；非法或空输入才丢弃。
            std::wstring text = SpDpiValueEdit().Text().c_str();
            int value = 0;
            if (TryParseDpiEditValue(text, value))
            {
                CommitDpiValueEdit();
            }
            if (m_dpiValueEditing)
            {
                CancelDpiValueEdit();
            }
        }
        m_popupHwnd = nullptr;
        m_flyoutOpen = false;
        m_visible = false;

        // 关闭时一律复位到设备页，下次打开面板从概览开始，也顺手清掉
        // 可能还挂着的合成器透明度动画。
        m_settingsOpen = false;
        m_detailOpen = false;
        m_detailDeviceId.clear();
        try
        {
            auto resetOpacity = [](Mux::FrameworkElement const& page)
            {
                try
                {
                    auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(page);
                    visual.StopAnimation(L"Opacity");
                    visual.StopAnimation(L"Translation");
                    visual.Opacity(1.0f);
                }
                catch (...)
                {
                }
                page.Opacity(1.0);
                page.Translation(winrt::Windows::Foundation::Numerics::float3{ 0.0f, 0.0f, 0.0f });
            };
            resetOpacity(SettingsPage());
            resetOpacity(DetailPage());
            resetOpacity(DevicePage());

            if (m_panelRoot != nullptr)
            {
                try
                {
                    // 入场用的是 XAML ScaleTransform，关闭时要一起清掉，
                    // 否则下次打开会带着上一次的残留变换。
                    m_panelRoot.RenderTransform(nullptr);
                    m_panelRoot.RenderTransformOrigin(winrt::Windows::Foundation::Point{ 0.0f, 0.0f });
                    m_panelRoot.Opacity(1.0);
                }
                catch (...)
                {
                }
                try
                {
                    auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(m_panelRoot);
                    visual.StopAnimation(L"Opacity");
                    visual.StopAnimation(L"Scale");
                    visual.Opacity(1.0f);
                    visual.Scale(winrt::Windows::Foundation::Numerics::float3{ 1.0f, 1.0f, 1.0f });
                }
                catch (...)
                {
                }
            }
        }
        catch (...)
        {
        }
        SettingsPage().Visibility(Mux::Visibility::Collapsed);
        SettingsPage().IsHitTestVisible(true);
        DetailPage().Visibility(Mux::Visibility::Collapsed);
        DetailPage().IsHitTestVisible(true);
        DevicePage().Visibility(Mux::Visibility::Visible);
        DevicePage().IsHitTestVisible(true);
        m_currentPage = DevicePage();

        // 关闭时重建一次列表：丢掉可能还挂在一半位置的跑马灯动画和新元素，
        // 下次打开从干净状态开始（这一步发生在不可见时，没有感知成本）。
        try
        {
            RebuildDeviceCards();
        }
        catch (...)
        {
        }
    }

    void MainWindow::CloseComboDropDowns()
    {
        auto close = [](Controls::ComboBox const& combo)
        {
            try
            {
                if (combo != nullptr && combo.IsDropDownOpen())
                {
                    combo.IsDropDownOpen(false);
                }
            }
            catch (...)
            {
            }
        };
        close(SpTrayStyleCombo());
        close(SpTraySourceCombo());
        close(SpTrayFixedCombo());
        close(SpDpiDeviceCombo());
        close(SpStartupCombo());
    }

    void MainWindow::TogglePopup()
    {
        // 托盘左键是“打开面板”，不应该继承托盘右键菜单点「设置」时残留的
        // pending 状态；否则上一次菜单打开失败后，下一次普通点击会直接进设置。
        m_pendingSettings = false;
        bool visible = false;
        bool isOpen = false;
        try
        {
            visible = FindFlyoutPopupWindow() != nullptr;
            isOpen = m_flyout != nullptr && m_flyout.IsOpen();
        }
        catch (...)
        {
        }
        DebugLog(L"toggle visible=%d isOpen=%d cached=%d",
            visible ? 1 : 0, isOpen ? 1 : 0, m_flyoutOpen ? 1 : 0);

        if (!visible && isOpen)
        {
            // Flyout 内部状态还认为打开着，但窗口已经不在了：强制复位后再重新显示。
            try
            {
                m_flyout.Hide();
            }
            catch (...)
            {
            }
            ResetPanelAfterClose();
            m_dispatcher.TryEnqueue([this] { ShowPopup(); });
            return;
        }
        if (!visible && m_flyoutOpen)
        {
            ResetPanelAfterClose();
        }
        if (visible)
        {
            CloseComboDropDowns();
            HidePopup();
        }
        else
        {
            ShowPopup();
        }
    }

    void MainWindow::ShowPopup()
    {
        if (m_flyout == nullptr)
        {
            return;
        }
        // 上一次异常退出可能留下覆盖层，打开前先清掉并恢复基座设备层。
        CloseDeviceOverlay(true);
        bool visible = false;
        bool isOpen = false;
        try
        {
            visible = FindFlyoutPopupWindow() != nullptr;
            isOpen = m_flyout.IsOpen();
        }
        catch (...)
        {
        }
        if (visible)
        {
            m_flyoutOpen = true;
            m_visible = true;
            return;
        }
        if (isOpen)
        {
            // 内部状态卡在打开，但窗口实际不存在：先复位。
            try
            {
                m_flyout.Hide();
            }
            catch (...)
            {
            }
            ResetPanelAfterClose();
        }

        RECT icon{};
        int iconId = m_lastTrayIconId != 0 ? m_lastTrayIconId : (m_tray ? m_tray->FirstIconId() : 0);
        bool rectOk = false;

        // 托盘点击的 wParam 已经带了光标坐标，此刻光标就在图标上，直接当锚点。
        // 这样可以完全避开 Shell_NotifyIconGetRect 这次同步跨进程查询。
        POINT click{};
        if (m_tray != nullptr && m_tray->LastClickPoint(click))
        {
            icon = { click.x, click.y, click.x, click.y };
            rectOk = true;
        }
        if (!rectOk && m_tray != nullptr && iconId != 0)
        {
            rectOk = m_tray->TryGetCachedRect(iconId, icon);
        }
        if (!rectOk && m_tray != nullptr)
        {
            for (int candidate : m_trayIconIds)
            {
                if (candidate != 0 && m_tray->TryGetCachedRect(candidate, icon))
                {
                    iconId = candidate;
                    rectOk = true;
                    break;
                }
            }
        }
        if (!rectOk && m_tray != nullptr)
        {
            int first = m_tray->FirstIconId();
            if (first != 0 && m_tray->TryGetCachedRect(first, icon))
            {
                iconId = first;
                rectOk = true;
            }
        }
        if (!rectOk)
        {
            // 刚切换多图标/图标被移除时，缓存里可能还没有矩形。
            // 托盘点击时光标就在图标上，直接用光标位置作锚点，保证还能打开。
            POINT cursor{};
            if (GetCursorPos(&cursor))
            {
                icon = { cursor.x, cursor.y, cursor.x, cursor.y };
                rectOk = true;
                if (m_tray != nullptr)
                {
                    m_lastTrayIconId = m_tray->FirstIconId();
                }
            }
        }
        else if (iconId != 0)
        {
            m_lastTrayIconId = iconId;
        }
        if (m_tray != nullptr)
        {
            // 后台刷新，下一次打开就有准确矩形可用了。
            m_tray->RequestRectUpdate(iconId);
        }
        DebugLog(L"show enter isOpen=%d cached=%d last=%d icon=%d rect=%d",
            isOpen ? 1 : 0, m_flyoutOpen ? 1 : 0, m_lastTrayIconId, iconId, rectOk ? 1 : 0);
        if (!rectOk)
        {
            return;
        }
        POINT point{ icon.right, icon.top };
        ScreenToClient(m_hwnd, &point);
        UINT dpi = TrayDpi();
        double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
        RECT mainRect{};
        GetWindowRect(m_hwnd, &mainRect);
        DebugLog(L"show pos icon=(%ld,%ld,%ld,%ld) main=(%ld,%ld %ldx%ld) client=(%ld,%ld) scale=%.2f dpi=%u",
            icon.left, icon.top, icon.right, icon.bottom,
            mainRect.left, mainRect.top,
            mainRect.right - mainRect.left, mainRect.bottom - mainRect.top,
            point.x, point.y, scale, dpi);
        Controls::Primitives::FlyoutShowOptions options;
        options.Placement(Controls::Primitives::FlyoutPlacementMode::Top);
        options.Position(winrt::Windows::Foundation::Point{
            static_cast<float>(point.x / scale), static_cast<float>(point.y / scale) });
        auto cursorState = []() -> int
        {
            CURSORINFO info{};
            info.cbSize = sizeof(info);
            if (!GetCursorInfo(&info) || info.hCursor == nullptr)
            {
                return 0;
            }
            if (info.hCursor == LoadCursorW(nullptr, IDC_WAIT))
            {
                return 1;
            }
            if (info.hCursor == LoadCursorW(nullptr, IDC_APPSTARTING))
            {
                return 2;
            }
            return 0;
        };
        DebugLog(L"cursor before show=%d", cursorState());

        SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        // 必须保留：Flyout 依赖宿主窗口成为前台，亚克力才会被激活渲染。
        SetForegroundWindow(m_hwnd);
        // 打开期间强制把等待光标换回箭头（见 StartCursorGuard）。
        StartCursorGuard();
        UpdateSystemBattery();
        m_visible = true;
        // 打开面板只显示缓存；不在这里查询硬件，避免唤醒休眠中的键鼠。
        m_ringPlayedForThisOpen = false;
        if (m_m3eLoaderPolygon != nullptr && m_snapshot.Devices.empty() &&
            !m_settingsOpen && !m_detailOpen)
        {
            StartM3eLoader(m_m3eLoaderPolygon, m_m3eLoaderSize);
        }
        PrepareRingAnimation();

        // 从托盘菜单点「设置」进来的：先把设备页藏起来，避免显示瞬间闪设备页。
        // 真正的页面切换放到 Opened 里做，那时 XamlRoot 和 DPI 已经正确，
        // 提前布置设置页会因为测量环境不对导致字号/布局异常。
        if (m_pendingSettings)
        {
            DevicePage().Visibility(Mux::Visibility::Collapsed);
            DevicePage().IsHitTestVisible(false);
        }

        // 面板入场起点：缩放 0.84 + 轻微透明，ShowAt 之前预设好。
        if (MotionEnabled())
        {
            try
            {
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(m_panelRoot);
                visual.CenterPoint(float3{ 170.0f, 480.0f, 0.0f });
                visual.Scale(float3{ 0.84f, 0.84f, 1.0f });
                visual.Opacity(0.9f);
            }
            catch (...)
            {
            }
        }

        m_flyout.ShowAt(m_anchor, options);
        DebugLog(L"cursor after show=%d", cursorState());
        // Opened 没触发（粘滞状态/极快开关）时兜底：恢复可见并启动圆环动画。
        m_dispatcher.TryEnqueue([this]
        {
            if (!m_visible || m_ringPlayedForThisOpen)
            {
                return;
            }
            try
            {
                if (m_panelRoot != nullptr)
                {
                    m_panelRoot.RenderTransform(nullptr);
                    m_panelRoot.RenderTransformOrigin(winrt::Windows::Foundation::Point{ 0.0f, 0.0f });
                    m_panelRoot.Opacity(1.0);
                    try
                    {
                        using float3 = winrt::Windows::Foundation::Numerics::float3;
                        auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(m_panelRoot);
                        visual.StopAnimation(L"Scale");
                        visual.StopAnimation(L"Opacity");
                        visual.Scale(float3{ 1.0f, 1.0f, 1.0f });
                        visual.Opacity(1.0f);
                    }
                    catch (...)
                    {
                    }
                }
            }
            catch (...)
            {
            }
            if (!m_ringAnimations.empty() || !m_waveAnimations.empty())
            {
                PrepareRingAnimation();
                StartRingAnimation();
            }
        });
    }

    void MainWindow::HidePopup()
    {
        CloseDeviceOverlay(true);
        if (m_flyout != nullptr)
        {
            try
            {
                // 不判断 IsOpen：有时窗口还可见但 IsOpen 已经返回 false。
                m_flyout.Hide();
            }
            catch (...)
            {
            }
        }
        m_visible = false;
    }

    void MainWindow::ResizeToContent()
    {
        if (m_flyout != nullptr)
        {
            return;
        }
        float height = 0.0f;
        if (m_settingsOpen)
        {
            height = 540.0f;
        }
        else
        {
            DevicePage().Measure(Size{ 340.0f, std::numeric_limits<float>::infinity() });
            height = DevicePage().DesiredSize().Height;
        }
        if (height < 1.0f)
        {
            height = 360.0f;
        }

        UINT dpi = TrayDpi();
        double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
        SizeInt32 size{ static_cast<int32_t>(std::lround(340.0 * scale)),
                        static_cast<int32_t>(std::lround(height * scale)) };
        AppWindow().ResizeClient(size);
        ApplyRoundedRegion();
    }

    void MainWindow::PositionNearTray()
    {
        if (m_flyout != nullptr)
        {
            return;
        }
        RECT anchor{};
        bool haveAnchor = m_tray &&
            m_tray->TryGetCachedRect(m_lastTrayIconId != 0 ? m_lastTrayIconId : m_tray->FirstIconId(), anchor);
        if (!haveAnchor)
        {
            POINT cursor{};
            GetCursorPos(&cursor);
            MONITORINFO fallbackMonitor{};
            fallbackMonitor.cbSize = sizeof(fallbackMonitor);
            HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
            if (GetMonitorInfoW(monitor, &fallbackMonitor))
            {
                auto const& work = fallbackMonitor.rcWork;
                anchor = { work.right - 24, work.bottom - 24, work.right - 16, work.bottom - 16 };
            }
            else
            {
                anchor = { cursor.x, cursor.y, cursor.x, cursor.y };
            }
        }

        RECT window{};
        GetWindowRect(m_hwnd, &window);
        int width = window.right - window.left;
        int height = window.bottom - window.top;
        if (width <= 0 || height <= 0)
        {
            return;
        }

        MONITORINFO monitorInfo{};
        monitorInfo.cbSize = sizeof(monitorInfo);
        HMONITOR monitor = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
        if (!GetMonitorInfoW(monitor, &monitorInfo))
        {
            return;
        }

        auto const& work = monitorInfo.rcWork;
        int x = anchor.right - width;
        int y = anchor.top - height - 8;
        x = std::max(static_cast<int>(work.left) + 8, std::min(x, static_cast<int>(work.right) - width - 8));
        y = std::max(static_cast<int>(work.top) + 8, std::min(y, static_cast<int>(work.bottom) - height - 8));

        SetWindowPos(m_hwnd, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    }

    void MainWindow::ApplySnapshot(Models::Snapshot const& snapshot)
    {
        // 历史与通知必须在签名早退之前处理：每秒的缓存快照不会写入历史，
        // 但 20 分钟心跳和低电量边沿判断不能因为“界面没变化”而漏掉。
        ObserveHistory(snapshot);
        EvaluateNotifications(snapshot);

        // 没有任何历史时先做一次全量发现，否则输入轮询不知道设备 ID。
        // 只执行一次；之后都走按设备查询。
        if (!m_discoveryAttempted && snapshot.Ready && snapshot.Devices.empty() && m_engine)
        {
            m_discoveryAttempted = true;
            m_engine->RequestPoll(false);
        }

        // 刷新按钮的旋转在收到新快照后就该收尾（最短一圈由 Tick 里保证）。
        if (m_refreshSpinning && m_refreshDoneTick == 0)
        {
            m_refreshDoneTick = GetTickCount64();
        }

        // 引擎每 30 秒回一次快照，内容没变就别重建整个 XAML 设备列表。
        std::wstring signature = snapshot.Error;
        signature += snapshot.Complete ? L"|1|" : L"|0|";
        signature += snapshot.Ready ? L"1" : L"0";
        for (auto const& device : snapshot.Devices)
        {
            signature += device.Id + L"\x1" + device.Name + L"\x1" + device.Kind + L"\x1" +
                device.Transport + L"\x1" + device.ConnectionState + L"\x1" +
                (device.Online ? L"1" : L"0") +
                (device.ChargingKnown ? L"1" : L"0") +
                (device.Charging ? L"1" : L"0") +
                (device.Approximate ? L"1" : L"0") +
                std::to_wstring(device.Percent) + L"\x1" +
                (device.Dpi.Supported ? L"1" : L"0") +
                (device.Dpi.CanSet ? L"1" : L"0") +
                (device.Dpi.HasCustom ? L"1" : L"0") +
                std::to_wstring(device.Dpi.Current) +
                std::to_wstring(device.Dpi.CustomMin) + L"," +
                std::to_wstring(device.Dpi.CustomMax) + L"," +
                std::to_wstring(device.Dpi.CustomStep) + L"," +
                device.Dpi.TargetToken + L"\x1";
            for (int stage : device.Dpi.Stages)
            {
                signature += std::to_wstring(stage) + L",";
            }
            signature += L"\x2";
        }
        if (m_snapshotInitialized && signature == m_snapshotSignature)
        {
            // 设备没变，但本机电量可能变了，这条更新很便宜。
            UpdateSystemBattery();
            return;
        }
        m_snapshotSignature = std::move(signature);
        m_snapshotInitialized = true;

        // 聚焦展开/收起的动画途中重建整列设备会让动画突然消失，先存起来。
        if (m_deviceFocus >= 0 || m_deviceFocusHooked || m_deviceCollapsing)
        {
            m_pendingSnapshot = snapshot;
            m_rebuildPending = true;
            UpdateSystemBattery();
            UpdateTrayIcons();
            return;
        }

        bool layoutChanged = snapshot.Devices.size() != m_lastDeviceCount;
        m_lastDeviceCount = snapshot.Devices.size();
        bool structureChanged = snapshot.Devices.size() != m_snapshot.Devices.size();
        if (!structureChanged)
        {
            for (size_t index = 0; index < snapshot.Devices.size(); ++index)
            {
                if (snapshot.Devices[index].Id != m_snapshot.Devices[index].Id ||
                    snapshot.Devices[index].Kind != m_snapshot.Devices[index].Kind ||
                    snapshot.Devices[index].Name != m_snapshot.Devices[index].Name)
                {
                    structureChanged = true;
                    break;
                }
            }
        }
        // 记录电量变化的设备，重建列表时只让这些数字弹一下。
        m_bouncedDeviceIds.clear();
        for (auto const& next : snapshot.Devices)
        {
            for (auto const& previous : m_snapshot.Devices)
            {
                if (previous.Id == next.Id)
                {
                    if (previous.Percent >= 0 && next.Percent >= 0 &&
                        previous.Percent != next.Percent)
                    {
                        m_bouncedDeviceIds.push_back(next.Id);
                    }
                    break;
                }
            }
        }
        bool dpiChanged = false;
        bool onlineChanged = false;
        for (auto const& next : snapshot.Devices)
        {
            auto previous = std::find_if(m_snapshot.Devices.begin(), m_snapshot.Devices.end(),
                [&next](Models::DeviceInfo const& device) { return device.Id == next.Id; });
            if (previous == m_snapshot.Devices.end())
            {
                dpiChanged = true;
                onlineChanged = true;
                break;
            }
            if (previous->Online != next.Online ||
                previous->ConnectionState != next.ConnectionState)
            {
                onlineChanged = true;
            }
            if (previous->Dpi.Supported != next.Dpi.Supported ||
                previous->Dpi.CanSet != next.Dpi.CanSet ||
                previous->Dpi.Current != next.Dpi.Current ||
                previous->Dpi.Stages != next.Dpi.Stages ||
                previous->Dpi.HasCustom != next.Dpi.HasCustom ||
                previous->Dpi.CustomMin != next.Dpi.CustomMin ||
                previous->Dpi.CustomMax != next.Dpi.CustomMax ||
                previous->Dpi.CustomStep != next.Dpi.CustomStep)
            {
                dpiChanged = true;
                break;
            }
        }
        m_snapshot = snapshot;
        if (m_openDetailOnLaunch && m_visible && !m_detailOpen && !m_snapshot.Devices.empty())
        {
            m_openDetailOnLaunch = false;
            // 调试入口：优先选历史点最多的在线设备，便于检查曲线。
            Models::DeviceInfo const* chosen = nullptr;
            int best = -1;
            int64_t now = NowMs();
            for (auto const& device : m_snapshot.Devices)
            {
                int samples = BatteryHistory::Instance().Stats(
                    device.Id, device.Percent, now).SampleCount;
                if (samples > best)
                {
                    chosen = &device;
                    best = samples;
                }
            }
            if (chosen == nullptr && !m_snapshot.Devices.empty())
            {
                chosen = &m_snapshot.Devices.front();
            }
            if (chosen == nullptr)
            {
                return;
            }
            // 调试入口：等面板和初始设备列表稳定后再切详情页。
            std::wstring id = chosen->Id;
            auto timer = m_dispatcher.CreateTimer();
            timer.Interval(std::chrono::milliseconds(5000));
            timer.IsRepeating(false);
            timer.Tick([this, timer, id](auto const&, auto const&)
            {
                timer.Stop();
                ShowDeviceDetail(id);
            });
            timer.Start();
        }
        // 只是百分比/充电状态变化时，卡片仍需要重建，但不要重播整列入场 stagger。
        m_suppressDeviceItemsAnim = !structureChanged;
        if (structureChanged || snapshot.Complete || onlineChanged)
        {
            RebuildDeviceCards();
        }
        m_suppressDeviceItemsAnim = false;

        UpdateSystemBattery();
        UpdateTrayIcons();
        uint64_t nowTick = GetTickCount64();
        bool writePending = m_dpiWritePendingUntil != 0 && nowTick < m_dpiWritePendingUntil;
        if (writePending)
        {
            for (auto const& device : snapshot.Devices)
            {
                if (device.Id == m_settingsDpiDeviceId &&
                    device.Dpi.Current == m_dpiWritePendingValue)
                {
                    writePending = false;
                    m_dpiWritePendingUntil = 0;
                    break;
                }
            }
        }
        const bool dpiAnimating = m_dpiSliderSpringHooked || m_dpiChipSpringHooked;
        if (m_settingsOpen && (m_dpiSliderDragging || m_dpiValueEditing))
        {
            // 拖动/输入中收到轮询结果时先挂起，别把用户正在操作的值重置回设备旧值。
            m_dpiSettingsPending = true;
        }
        else if (m_settingsOpen && (writePending || dpiAnimating))
        {
            // 写入未确认或形变动画还在跑：先让动画过完，400ms 后再对账重建。
            m_dpiSettingsPending = true;
            ScheduleDpiDeferredRefresh();
        }
        else if (m_settingsOpen)
        {
            if (structureChanged || snapshot.Complete || onlineChanged)
            {
                m_settingsDevices = SettingsStore::Instance().Ordered(m_snapshot.Devices);
                RebuildSettingsPage();
            }
            else if (dpiChanged)
            {
                // 普通轮询也会带回新的 DPI（包括瞬时失败后的恢复）；
                // 只局部重建 DPI 区，不重建整页、不打断滚动和按压动画。
                m_settingsDevices = SettingsStore::Instance().Ordered(m_snapshot.Devices);
                RebuildSettingsDpiSection();
            }
        }

        if (m_detailOpen && (structureChanged || snapshot.Complete || onlineChanged))
        {
            bool found = false;
            for (auto const& device : m_snapshot.Devices)
            {
                if (device.Id == m_detailDeviceId)
                {
                    found = true;
                    break;
                }
            }
            if (found)
            {
                RebuildDetailPage();
            }
            else
            {
                HideDeviceDetail();
            }
        }

        (void)layoutChanged;
    }

    // 名称跑马灯改用 8ms 计时器手动推进 Translation：
    // 合成器动画的 HoldEnd 在 StopAnimation 后不一定回到 XAML 值，
    // 会造成"鼠标移开后名字卡在半路"。手动推进则停止时能可靠归零。
    void MainWindow::StartNameMarquee(Mux::FrameworkElement const& host,
        Controls::StackPanel const& strip,
        Controls::TextBlock const& first,
        Controls::TextBlock const& second)
    {
        if (strip == nullptr || first == nullptr)
        {
            return;
        }
        using float3 = winrt::Windows::Foundation::Numerics::float3;
        if (!MotionEnabled())
        {
            // 不做跑马灯时用省略号兜底，避免长名称被硬裁。
            try
            {
                strip.Translation(float3{ 0.0f, 0.0f, 0.0f });
                if (second != nullptr)
                {
                    second.Visibility(Mux::Visibility::Collapsed);
                }
                double hostWidth = host != nullptr ? host.ActualWidth() : 0.0;
                if (hostWidth > 0.0)
                {
                    first.MaxWidth(hostWidth);
                }
                first.TextTrimming(Mux::TextTrimming::CharacterEllipsis);
            }
            catch (...)
            {
            }
            return;
        }

        try
        {
            // 之前可能因关闭系统动画设过 MaxWidth=省略号宽度，先放开再测量。
            first.MaxWidth(std::numeric_limits<double>::infinity());
            first.TextTrimming(Mux::TextTrimming::None);
            double hostWidth = host != nullptr ? host.ActualWidth() : 0.0;
            double textWidth = first.ActualWidth();
            const bool overflow = textWidth > hostWidth + 2.0 &&
                textWidth > 1.0 && hostWidth > 1.0;

            auto it = std::find_if(m_nameMarquees.begin(), m_nameMarquees.end(),
                [&](NameMarqueeState const& state) { return state.Strip == strip; });

            if (!overflow)
            {
                if (it != m_nameMarquees.end() && it->Active)
                {
                    it->Active = false;
                    strip.Translation(float3{ 0.0f, 0.0f, 0.0f });
                    if (second != nullptr)
                    {
                        second.Visibility(Mux::Visibility::Collapsed);
                    }
                }
                return;
            }

            // 只要超出可用宽度就自动滚，不需要悬停。
            first.TextTrimming(Mux::TextTrimming::None);
            first.MaxWidth(std::numeric_limits<double>::infinity());
            if (second != nullptr)
            {
                second.Visibility(Mux::Visibility::Visible);
            }

            if (it == m_nameMarquees.end())
            {
                NameMarqueeState state;
                state.Host = host;
                state.Strip = strip;
                state.First = first;
                state.Second = second;
                state.Distance = textWidth + 32.0;
                state.StartTick = GetTickCount64();
                state.Active = true;
                m_nameMarquees.push_back(state);
                strip.Translation(float3{ 0.0f, 0.0f, 0.0f });
            }
            else
            {
                it->Host = host;
                it->First = first;
                it->Second = second;
                it->Distance = textWidth + 32.0;
                if (!it->Active)
                {
                    it->Active = true;
                    it->StartTick = GetTickCount64();
                    strip.Translation(float3{ 0.0f, 0.0f, 0.0f });
                }
            }

            if (m_marqueeTimer == nullptr)
            {
                m_marqueeTimer = m_dispatcher.CreateTimer();
                m_marqueeTimer.Interval(std::chrono::milliseconds(8));
                m_marqueeTimer.IsRepeating(true);
                m_marqueeTimer.Tick([this](auto const&, auto const&) { TickNameMarquee(); });
            }
            m_marqueeTimer.Start();
        }
        catch (...)
        {
        }
    }

    void MainWindow::TickNameMarquee()
    {
        using float3 = winrt::Windows::Foundation::Numerics::float3;
        bool any = false;
        uint64_t now = GetTickCount64();
        for (auto& state : m_nameMarquees)
        {
            if (!state.Active || state.Strip == nullptr || state.Distance <= 1.0)
            {
                continue;
            }
            any = true;
            // 30 DIP/s 匀速滚一轮，然后停 1.2s 再从起点开始。
            // 停在 offset = distance 时第二份正好回到起点，与下一轮 offset 0 画面一致。
            double elapsed = static_cast<double>(now - state.StartTick);
            double scrollMs = std::max(1.0, state.Distance / 0.030);
            constexpr double pauseMs = 1200.0;
            double phase = std::fmod(elapsed, scrollMs + pauseMs);
            double offset = phase < scrollMs ? phase * 0.030 : state.Distance;
            try
            {
                state.Strip.Translation(float3{ static_cast<float>(-offset), 0.0f, 0.0f });
            }
            catch (...)
            {
            }
        }
        if (!any && m_marqueeTimer != nullptr)
        {
            m_marqueeTimer.Stop();
        }
    }

    void MainWindow::StopNameMarquee()
    {
        if (m_marqueeTimer != nullptr)
        {
            m_marqueeTimer.Stop();
        }
        using float3 = winrt::Windows::Foundation::Numerics::float3;
        for (auto& state : m_nameMarquees)
        {
            try
            {
                if (state.Strip != nullptr)
                {
                    state.Strip.Translation(float3{ 0.0f, 0.0f, 0.0f });
                }
                if (state.Second != nullptr)
                {
                    state.Second.Visibility(Mux::Visibility::Collapsed);
                }
            }
            catch (...)
            {
            }
        }
        m_nameMarquees.clear();
    }

    // 切换布局时给列表一个很短的交叉淡入，避免内容瞬间换脸。
    void MainWindow::AnimateDeviceListSwap()
    {
        if (!MotionEnabled())
        {
            return;
        }
        try
        {
            using float2 = winrt::Windows::Foundation::Numerics::float2;
            auto panel = DevicePanel();
            if (panel == nullptr)
            {
                return;
            }
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(panel);
            auto compositor = visual.Compositor();
            auto easing = compositor.CreateCubicBezierEasingFunction(
                float2{ 0.05f, 0.7f }, float2{ 0.1f, 1.0f });

            auto fade = compositor.CreateScalarKeyFrameAnimation();
            fade.InsertKeyFrame(0.0f, 0.0f);
            fade.InsertKeyFrame(1.0f, 1.0f, easing);
            fade.Duration(std::chrono::milliseconds(220));
            visual.StartAnimation(L"Opacity", fade);
        }
        catch (...)
        {
        }
    }

    void MainWindow::RebuildDeviceCards()
    {
        StopRingAnimation();
        StopM3eLoader();
        StopDeviceFocus(true);
        StopNameMarquee();
        m_orderRebuildPending = false;
        m_deviceLiquidItems.clear();
        auto panel = DevicePanel();
        panel.Children().Clear();
        m_ringAnimations.clear();
        m_waveAnimations.clear();
        m_bouncedDeviceIds.clear();

        if (m_snapshot.Devices.empty())
        {
            const bool recognizing = m_snapshot.Error.empty() && !m_snapshot.Complete;
            if (recognizing)
            {
                // 识别中：两张骨架胶囊，缓慢呼吸，比空卡片更像“正在加载”。
                auto const& scheme = Material::Current(IsDarkTheme());
                const double skelH = 50.0;
                const double skelGap = 8.0;
                for (int i = 0; i < 2; ++i)
                {
                    Controls::Border skeleton;
                    skeleton.Width(316.0);
                    skeleton.Height(skelH);
                    skeleton.CornerRadius(Mux::CornerRadius{ 18, 18, 18, 18 });
                    skeleton.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHigh)));
                    skeleton.IsHitTestVisible(false);

                    Controls::Grid content;
                    content.Margin(Mux::Thickness{ 14, 0, 14, 0 });
                    content.ColumnSpacing(10);
                    Controls::ColumnDefinition iconCol;
                    iconCol.Width(Mux::GridLength(24, Mux::GridUnitType::Pixel));
                    Controls::ColumnDefinition lineCol;
                    lineCol.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
                    Controls::ColumnDefinition badgeCol;
                    badgeCol.Width(Mux::GridLength(26, Mux::GridUnitType::Pixel));
                    content.ColumnDefinitions().Append(iconCol);
                    content.ColumnDefinitions().Append(lineCol);
                    content.ColumnDefinitions().Append(badgeCol);

                    Controls::Border iconBlock;
                    iconBlock.Width(24); iconBlock.Height(24);
                    iconBlock.CornerRadius(Mux::CornerRadius{ 12, 12, 12, 12 });
                    iconBlock.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHighest)));
                    iconBlock.VerticalAlignment(Mux::VerticalAlignment::Center);
                    content.Children().Append(iconBlock);

                    Controls::Border lineBlock;
                    lineBlock.Width(96); lineBlock.Height(9);
                    lineBlock.CornerRadius(Mux::CornerRadius{ 4.5f, 4.5f, 4.5f, 4.5f });
                    lineBlock.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHighest)));
                    lineBlock.HorizontalAlignment(Mux::HorizontalAlignment::Left);
                    lineBlock.VerticalAlignment(Mux::VerticalAlignment::Center);
                    Controls::Grid::SetColumn(lineBlock, 1);
                    content.Children().Append(lineBlock);

                    Controls::Border badgeBlock;
                    badgeBlock.Width(26); badgeBlock.Height(26);
                    badgeBlock.CornerRadius(Mux::CornerRadius{ 13, 13, 13, 13 });
                    badgeBlock.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHighest)));
                    badgeBlock.VerticalAlignment(Mux::VerticalAlignment::Center);
                    Controls::Grid::SetColumn(badgeBlock, 2);
                    content.Children().Append(badgeBlock);

                    skeleton.Child(content);
                    Controls::Canvas::SetLeft(skeleton, 0.0);
                    Controls::Canvas::SetTop(skeleton,
                        static_cast<double>(i) * (skelH + skelGap));
                    panel.Children().Append(skeleton);
                    try
                    {
                        auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(skeleton);
                        auto compositor = visual.Compositor();
                        auto pulse = compositor.CreateScalarKeyFrameAnimation();
                        pulse.InsertKeyFrame(0.0f, 0.55f);
                        pulse.InsertKeyFrame(0.5f, 1.0f);
                        pulse.InsertKeyFrame(1.0f, 0.55f);
                        pulse.Duration(std::chrono::milliseconds(1600));
                        pulse.IterationBehavior(winrt::Microsoft::UI::Composition::AnimationIterationBehavior::Forever);
                        visual.StartAnimation(L"Opacity", pulse);
                    }
                    catch (...)
                    {
                    }
                }
                panel.Height(2.0 * skelH + skelGap);
                FooterText().Text(L"正在识别设备…");
                return;
            }
            auto empty = CreateEmptyCard();
            empty.Width(316);
            Controls::Canvas::SetLeft(empty, 0);
            Controls::Canvas::SetTop(empty, 0);
            panel.Children().Append(empty);
            panel.Height(96);
            FooterText().Text(m_snapshot.Error.empty()
                ? (m_snapshot.Complete
                    ? winrt::hstring(L"未发现支持的设备")
                    : winrt::hstring(L"正在识别设备…"))
                : winrt::hstring(m_snapshot.Error));
            return;
        }

        auto devices = SettingsStore::Instance().Ordered(m_snapshot.Devices);
        // “矩形”布局走独立的磁贴渲染，不再经过胶囊/液态聚焦系统。
        if (SettingsStore::Instance().Get().PanelLayout == L"full")
        {
            try
            {
                RebuildDeviceTiles(devices);
            }
            catch (winrt::hresult_error const& e)
            {
                DebugLog(L"tiles hresult=0x%08X msg=%s",
                    static_cast<unsigned int>(e.code().value), e.message().c_str());
            }
            catch (...)
            {
                DebugLog(L"tiles unknown exception");
            }
            return;
        }
        auto const& scheme = Material::Current(IsDarkTheme());
        const double contentW = 316.0;
        const double gap = 8.0;
        const double capH = 50.0;
        const bool fullWidthSetting =
            SettingsStore::Instance().Get().PanelLayout == L"full";
        const bool twoCol = !fullWidthSetting && devices.size() > 1;
        const double capW = twoCol ? (contentW - gap) / 2.0 : contentW;

        panel.Width(contentW);
        for (size_t index = 0; index < devices.size(); ++index)
        {
            CreateDeviceItemVisual(devices[index], static_cast<int>(index),
                capW, capH, false, panel);
        }

        const size_t count = m_deviceLiquidItems.size();
        for (size_t index = 0; index < count; ++index)
        {
            auto& item = m_deviceLiquidItems[index];
            if (!twoCol)
            {
                item.BaseX = 0.0;
                item.BaseY = static_cast<double>(index) * (capH + gap);
            }
            else
            {
                item.BaseX = static_cast<double>(index % 2) * (capW + gap);
                item.BaseY = static_cast<double>(index / 2) * (capH + gap);
            }
            item.FocusX = item.BaseX;
            item.FocusY = item.BaseY;
            item.FocusW = item.BaseW;
            item.FocusH = item.BaseH;
            item.StartX = item.BaseX;
            item.StartY = item.BaseY;
            item.StartW = item.BaseW;
            item.StartH = item.BaseH;
            item.CurX = item.BaseX;
            item.CurY = item.BaseY;
            item.CurW = item.BaseW;
            item.CurH = item.BaseH;
        }
        const size_t rows = (count + 1) / 2;
        m_deviceBaseCanvasH = twoCol
            ? static_cast<double>(rows) * capH + static_cast<double>(rows - 1) * gap
            : static_cast<double>(count) * capH + static_cast<double>(count - 1) * gap;
        m_deviceFocusCanvasH = m_deviceBaseCanvasH;
        panel.Height(m_deviceBaseCanvasH);
        if (!m_navRenderingHooked)
        {
            RootGrid().Height(std::numeric_limits<double>::quiet_NaN());
        }
        m_deviceCurCanvasH = m_deviceBaseCanvasH;
        m_deviceCanvasFrom = m_deviceBaseCanvasH;
        m_deviceCanvasTo = m_deviceBaseCanvasH;
        m_deviceCollapsing = false;
        ApplyDeviceLiquid(1.0, 1.0, 1.0);

        size_t connected = 0;
        for (auto const& device : m_snapshot.Devices)
        {
            if (device.Online)
            {
                ++connected;
            }
        }
        std::wstring footer = std::to_wstring(connected) + L"/" +
            std::to_wstring(m_snapshot.Devices.size());
        FooterText().Text(winrt::hstring(footer));

        if (m_visible && m_flyoutOpen && !m_settingsOpen && !m_detailOpen &&
            !m_ringPlayedForThisOpen && (!m_ringAnimations.empty() || !m_waveAnimations.empty()))
        {
            PrepareRingAnimation();
            StartRingAnimation();
        }
        if (!m_suppressDeviceItemsAnim && m_visible && m_flyoutOpen &&
            m_ringPlayedForThisOpen && !m_settingsOpen && !m_detailOpen && m_deviceFocus < 0)
        {
            AnimateDeviceItems();
        }

        // 从矩形切回胶囊时高度会变矮；不补这段过渡，窗口会硬切。
        if (m_visible && m_flyoutOpen && !m_settingsOpen && !m_detailOpen &&
            !m_navRenderingHooked)
        {
            double fromHeight = RootGrid().ActualHeight();
            double toHeight = MeasurePageHeight(DevicePage());
            if (fromHeight > 1.0 && toHeight > 1.0 &&
                std::abs(fromHeight - toHeight) > 0.5)
            {
                AnimateRootHeight(fromHeight, toHeight, [] {});
            }
        }
    }

    void MainWindow::RebuildDeviceTiles(std::vector<Models::DeviceInfo> const& devices)
    {
        auto panel = DevicePanel();
        if (panel == nullptr || devices.empty())
        {
            return;
        }
        auto const& scheme = Material::Current(IsDarkTheme());
        const double contentW = 316.0;
        const double gap = 8.0;

        auto isOnline = [](Models::DeviceInfo const& d) { return d.Online; };
        auto isLow = [](Models::DeviceInfo const& d)
        {
            return d.Percent >= 0 && d.Percent < 20;
        };
        auto fillFor = [&](Models::DeviceInfo const& device) -> Mux::Media::Brush
        {
            // 离线用不透明暗色底；在线保持中性 surface。
            return device.Online ? ThemeCardBrush() : DimCardBrush();
        };

        // M3 磁贴内容：图标 + 状态 chip、电量数字、线性进度、名称/连接方式。
        auto makeContent = [&](Models::DeviceInfo const& device, double width, double height,
            bool compact, double leftPad) -> Controls::Grid
        {
            const bool online = device.Online;
            const bool low = isLow(device);
            auto ink = scheme.OnSurface;
            auto subInk = scheme.OnSurfaceVariant;

            Controls::Grid root;
            root.Width(width);
            root.Height(height);
            root.Opacity(online ? 1.0 : 0.55);
            root.Padding(Mux::Thickness{ leftPad, compact ? 8.0 : 12.0, 12.0, compact ? 8.0 : 12.0 });

            Controls::RowDefinition topRow;
            topRow.Height(Mux::GridLength(0, Mux::GridUnitType::Auto));
            Controls::RowDefinition numRow;
            numRow.Height(Mux::GridLength(1, Mux::GridUnitType::Star));
            Controls::RowDefinition barRow;
            barRow.Height(Mux::GridLength(0, Mux::GridUnitType::Auto));
            Controls::RowDefinition nameRow;
            nameRow.Height(Mux::GridLength(0, Mux::GridUnitType::Auto));
            root.RowDefinitions().Append(topRow);
            root.RowDefinitions().Append(numRow);
            root.RowDefinitions().Append(barRow);
            root.RowDefinitions().Append(nameRow);

            // 和双列胶囊完全同一套设备图标底板：键盘圆角方 Primary、耳机花瓣
            // Tertiary、手柄菱形 Secondary、鼠标圆形 Secondary；低电 Error。
            const double badgeSize = compact ? 32.0 : 36.0;
            int badgeShape = 0; // 0 circle, 1 squircle, 2 flower, 3 diamond
            Material::Rgba iconFill = scheme.SecondaryContainer;
            Material::Rgba iconInk = scheme.OnSecondaryContainer;
            if (device.Kind == L"keyboard")
            {
                iconFill = scheme.PrimaryContainer;
                iconInk = scheme.OnPrimaryContainer;
                badgeShape = 1;
            }
            else if (device.Kind == L"headset")
            {
                iconFill = scheme.TertiaryContainer;
                iconInk = scheme.OnTertiaryContainer;
                badgeShape = 2;
            }
            else if (device.Kind == L"gamepad")
            {
                iconFill = scheme.SecondaryContainer;
                iconInk = scheme.OnSecondaryContainer;
                badgeShape = 3;
            }
            if (low)
            {
                iconFill = scheme.ErrorContainer;
                iconInk = scheme.OnErrorContainer;
            }
            auto iconBrush = SolidColorBrush(ToUiColor(iconFill));
            Controls::Grid iconBadge;
            iconBadge.Width(badgeSize);
            iconBadge.Height(badgeSize);
            iconBadge.HorizontalAlignment(Mux::HorizontalAlignment::Left);
            iconBadge.VerticalAlignment(Mux::VerticalAlignment::Top);
            if (badgeShape == 2)
            {
                iconBadge.Children().Append(CreateFilledBadgePath(1.2 * badgeSize / 26.0, badgeSize, iconBrush));
            }
            else if (badgeShape == 3)
            {
                Shapes::Polygon diamond;
                diamond.Fill(iconBrush);
                double half = badgeSize / 2.0;
                diamond.Points().Append(winrt::Windows::Foundation::Point{
                    static_cast<float>(half), static_cast<float>(badgeSize * 0.10) });
                diamond.Points().Append(winrt::Windows::Foundation::Point{
                    static_cast<float>(badgeSize * 0.90), static_cast<float>(half) });
                diamond.Points().Append(winrt::Windows::Foundation::Point{
                    static_cast<float>(half), static_cast<float>(badgeSize * 0.90) });
                diamond.Points().Append(winrt::Windows::Foundation::Point{
                    static_cast<float>(badgeSize * 0.10), static_cast<float>(half) });
                iconBadge.Children().Append(diamond);
            }
            else if (badgeShape == 1)
            {
                Shapes::Rectangle squircle;
                squircle.Width(badgeSize);
                squircle.Height(badgeSize);
                squircle.RadiusX(badgeSize * 0.30);
                squircle.RadiusY(badgeSize * 0.30);
                squircle.Fill(iconBrush);
                iconBadge.Children().Append(squircle);
            }
            else
            {
                Shapes::Ellipse circle;
                circle.Width(badgeSize);
                circle.Height(badgeSize);
                circle.Fill(iconBrush);
                iconBadge.Children().Append(circle);
            }
            if (device.Online && device.ChargingKnown && device.Charging)
            {
                iconBadge.Children().Append(CreateChargingRing(badgeSize,
                    badgeShape, badgeShape == 2 ? 1.2 * badgeSize / 26.0 : 0.0,
                    scheme.Primary));
            }
            Controls::FontIcon icon;
            icon.Glyph(GlyphForKind(device.Kind));
            icon.FontSize(compact ? 16.0 : 18.0);
            icon.Foreground(SolidColorBrush(ToUiColor(iconInk)));
            icon.HorizontalAlignment(Mux::HorizontalAlignment::Center);
            icon.VerticalAlignment(Mux::VerticalAlignment::Center);
            // E7F6 的墨迹在字形框里略偏下，耳机单独上提 1 DIP。
            if (device.Kind == L"headset")
            {
                Mux::Media::TranslateTransform lift;
                lift.Y(-1.0);
                icon.RenderTransform(lift);
            }
            iconBadge.Children().Append(icon);
            root.Children().Append(iconBadge);

            // 右侧电量数字 + 花瓣/圆形底板，跟随「电量背景」设置。
            const bool wavyFrame = IsWavyProgress();
            Material::Rgba badgeFill = low ? scheme.ErrorContainer : scheme.PrimaryContainer;
            Material::Rgba badgeInk = low ? scheme.OnErrorContainer : scheme.OnPrimaryContainer;
            const double percentSize = compact ? 64.0 : 92.0;
            Controls::Grid percentFrame;
            percentFrame.Width(percentSize);
            percentFrame.Height(percentSize);
            percentFrame.HorizontalAlignment(Mux::HorizontalAlignment::Right);
            percentFrame.VerticalAlignment(Mux::VerticalAlignment::Top);
            percentFrame.Margin(Mux::Thickness{ 0, 8, 0, 0 });
            double flowerAmplitude = wavyFrame
                ? std::min(2.4, 1.1 * percentSize / 30.0) : 0.0;
            percentFrame.Children().Append(CreateFilledBadgePath(
                flowerAmplitude, percentSize,
                SolidColorBrush(ToUiColor(badgeFill))));
            Controls::TextBlock number;
            number.Text(winrt::hstring(device.Percent < 0
                ? L"--" : std::to_wstring(device.Percent)));
            number.FontSize(compact ? 32.0 : 48.0);
            number.FontWeight(winrt::Microsoft::UI::Text::FontWeights::Bold());
            number.Foreground(SolidColorBrush(ToUiColor(badgeInk)));
            number.HorizontalAlignment(Mux::HorizontalAlignment::Center);
            number.VerticalAlignment(Mux::VerticalAlignment::Center);
            number.TextAlignment(Mux::TextAlignment::Center);
            {
                Mux::Media::TranslateTransform shift;
                // 这个字体的数字墨迹中心比行盒中心高约 1 DIP（48px），
                // 需要向下补 1 DIP 才能落在花瓣底板的视觉中心。
                shift.Y(1.0);
                number.RenderTransform(shift);
            }
            percentFrame.Children().Append(number);
            Controls::Grid::SetRow(percentFrame, 0);
            root.Children().Append(percentFrame);

            double barW = std::max(0.0, width - leftPad - 12.0);
            // 和胶囊/详情页同一套 M3E 线性波浪电量条；矩形卡加粗，别比原来的直条细。
            const double tileWaveHeight = 10.0;
            const double tileWaveAmplitude = 2.2;
            const double tileWaveTrackThickness = 4.0;
            const double tileWaveActiveThickness = 4.5;
            Controls::Canvas waveHost;
            waveHost.Height(tileWaveHeight);
            waveHost.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);
            waveHost.Margin(Mux::Thickness{ 0, 4, 0, 4 });
            Shapes::Path waveTrack;
            waveTrack.Stroke(SolidColorBrush(ToUiColor(scheme.SecondaryContainer)));
            waveTrack.StrokeThickness(tileWaveTrackThickness);
            waveTrack.StrokeStartLineCap(PenLineCap::Round);
            waveTrack.StrokeEndLineCap(PenLineCap::Round);
            waveTrack.Opacity(0.55);
            Shapes::Path waveActive;
            waveActive.Stroke(MakeRingBrush(scheme, low));
            waveActive.StrokeThickness(tileWaveActiveThickness);
            waveActive.StrokeStartLineCap(PenLineCap::Round);
            waveActive.StrokeEndLineCap(PenLineCap::Round);
            waveHost.Children().Append(waveTrack);
            waveHost.Children().Append(waveActive);
            Mux::Shapes::Ellipse waveDot =
                CreateStopDot(tileWaveHeight, MakeRingBrush(scheme, low));
            waveHost.Children().Append(waveDot);
            const double waveFraction = device.Percent >= 0
                ? static_cast<double>(device.Percent) / 100.0 : 0.0;
            auto updateWave = [this, waveTrack, waveActive, waveDot, waveFraction,
                tileWaveHeight, tileWaveAmplitude, compact](double waveWidth)
            {
                const double wavelength = compact ? 30.0 : 38.0;
                bool showDot =
                    ShouldShowStopDot(waveFraction, waveWidth, tileWaveHeight, 6.0);
                double trackInset = showDot ? StopDotEndInset(tileWaveHeight) : 0.0;
                UpdateLinearWavePath(waveTrack, 1.0, waveWidth, tileWaveHeight,
                    0.0, 0.0, LinearWaveTrackStart(waveFraction, waveWidth, 6.0), wavelength,
                    trackInset);
                UpdateLinearWavePath(waveActive, waveFraction, waveWidth, tileWaveHeight,
                    tileWaveAmplitude, 0.0, 0.0, wavelength);
                if (m_ringPeriodActive)
                {
                    PositionStopDot(waveDot, waveWidth, tileWaveHeight);
                    waveDot.Visibility(showDot
                        ? Mux::Visibility::Visible : Mux::Visibility::Collapsed);
                }
                else
                {
                    ApplyStopDot(waveDot, showDot ? 1.0 : 0.0, showDot,
                        waveWidth, tileWaveHeight);
                }
            };
            waveHost.SizeChanged([updateWave](auto const&, auto const& args)
            {
                updateWave(static_cast<double>(args.NewSize().Width));
            });
            Controls::Grid::SetRow(waveHost, 2);
            root.Children().Append(waveHost);
            if (device.Percent >= 0)
            {
                LinearWaveAnimation waveAnim{ waveHost, waveActive, waveTrack, number,
                    waveFraction, device.Percent };
                waveAnim.Height = tileWaveHeight;
                waveAnim.Amplitude = tileWaveAmplitude;
                waveAnim.Gap = 6.0;
                waveAnim.Wavelength = compact ? 30.0 : 38.0;
                waveAnim.Dot = waveDot;
                m_waveAnimations.push_back(waveAnim);
            }

            Controls::StackPanel namePanel;
            namePanel.Spacing(1);
            Controls::TextBlock name;
            name.Text(winrt::hstring(device.Name));
            name.FontSize(compact ? 12.0 : 14.0);
            name.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
            name.Foreground(SolidColorBrush(ToUiColor(ink)));
            name.TextWrapping(Mux::TextWrapping::NoWrap);
            name.TextTrimming(Mux::TextTrimming::CharacterEllipsis);
            name.MaxWidth(barW);
            namePanel.Children().Append(name);
            Controls::TextBlock subtitle;
            std::wstring sub = online
                ? (device.Transport.empty() ? L"无线" : device.Transport)
                : L"上次电量";
            subtitle.Text(winrt::hstring(sub));
            subtitle.FontSize(compact ? 9.0 : 11.0);
            subtitle.Foreground(SolidColorBrush(ToUiColor(subInk)));
            subtitle.Opacity(online ? 0.78 : 1.0);
            subtitle.TextTrimming(Mux::TextTrimming::CharacterEllipsis);
            subtitle.MaxWidth(barW);
            namePanel.Children().Append(subtitle);
            Controls::Grid::SetRow(namePanel, 3);
            root.Children().Append(namePanel);
            return root;
        };

        auto animateTile = [this](Controls::Grid const& group, bool pressed)
        {
            if (group == nullptr || !MotionEnabled())
            {
                return;
            }
            try
            {
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(group);
                auto size = group.ActualSize();
                visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
                auto spring = visual.Compositor().CreateSpringVector3Animation();
                if (pressed)
                {
                    spring.DampingRatio(1.0f);
                    spring.Period(std::chrono::milliseconds(90));
                    spring.FinalValue(float3{ 0.985f, 0.985f, 1.0f });
                }
                else
                {
                    spring.DampingRatio(0.55f);
                    spring.Period(std::chrono::milliseconds(240));
                    spring.FinalValue(float3{ 1.0f, 1.0f, 1.0f });
                }
                visual.StartAnimation(L"Scale", spring);
            }
            catch (...)
            {
            }
        };

        auto attach = [this, animateTile](Mux::UIElement const& hit,
            Controls::Grid const& group, Mux::UIElement const& stateLayer,
            std::wstring const& id)
        {
            hit.Tapped([this, id](auto const&, auto const&)
            {
                ShowDeviceDetail(id);
            });
            hit.PointerEntered([stateLayer](auto const&, auto const&)
            {
                stateLayer.Opacity(0.08);
            });
            hit.PointerExited([this, animateTile, group, stateLayer](auto const&, auto const&)
            {
                stateLayer.Opacity(0.0);
                animateTile(group, false);
            });
            hit.PointerPressed([this, animateTile, group, stateLayer](auto const&, auto const&)
            {
                stateLayer.Opacity(0.12);
                animateTile(group, true);
            });
            hit.PointerReleased([this, animateTile, group, stateLayer](auto const&, auto const&)
            {
                stateLayer.Opacity(0.08);
                animateTile(group, false);
            });
            hit.PointerCanceled([this, animateTile, group, stateLayer](auto const&, auto const&)
            {
                stateLayer.Opacity(0.0);
                animateTile(group, false);
            });
            hit.PointerCaptureLost([this, animateTile, group, stateLayer](auto const&, auto const&)
            {
                stateLayer.Opacity(0.0);
                animateTile(group, false);
            });
        };

        auto buildRoundedPath = [](std::vector<winrt::Windows::Foundation::Point> const& pts,
            double radius) -> Mux::Media::PathGeometry
        {
            auto geo = Mux::Media::PathGeometry();
            auto figure = Mux::Media::PathFigure();
            figure.IsClosed(true);
            figure.IsFilled(true);
            const int n = static_cast<int>(pts.size());
            std::vector<winrt::Windows::Foundation::Point> starts(n), ends(n);
            for (int i = 0; i < n; ++i)
            {
                auto prev = pts[(i + n - 1) % n];
                auto cur = pts[i];
                auto next = pts[(i + 1) % n];
                double ix = static_cast<double>(cur.X - prev.X);
                double iy = static_cast<double>(cur.Y - prev.Y);
                double ox = static_cast<double>(next.X - cur.X);
                double oy = static_cast<double>(next.Y - cur.Y);
                double il = std::sqrt(ix * ix + iy * iy);
                double ol = std::sqrt(ox * ox + oy * oy);
                if (il < 0.001) { il = 0.001; }
                if (ol < 0.001) { ol = 0.001; }
                double r = std::min({ radius, il / 2.0, ol / 2.0 });
                starts[i] = winrt::Windows::Foundation::Point{
                    static_cast<float>(cur.X - ix / il * r),
                    static_cast<float>(cur.Y - iy / il * r) };
                ends[i] = winrt::Windows::Foundation::Point{
                    static_cast<float>(cur.X + ox / ol * r),
                    static_cast<float>(cur.Y + oy / ol * r) };
            }
            figure.StartPoint(ends[0]);
            for (int i = 1; i < n; ++i)
            {
                auto line = Mux::Media::LineSegment();
                line.Point(starts[i]);
                figure.Segments().Append(line);
                auto curve = Mux::Media::QuadraticBezierSegment();
                curve.Point1(pts[i]);
                curve.Point2(ends[i]);
                figure.Segments().Append(curve);
            }
            auto closeLine = Mux::Media::LineSegment();
            closeLine.Point(starts[0]);
            figure.Segments().Append(closeLine);
            auto closeCurve = Mux::Media::QuadraticBezierSegment();
            closeCurve.Point1(pts[0]);
            closeCurve.Point2(ends[0]);
            figure.Segments().Append(closeCurve);
            geo.Figures().Append(figure);
            return geo;
        };

        auto makeRectCard = [&](Models::DeviceInfo const& device, double w, double h,
            bool compact, Mux::CornerRadius corners) -> Controls::Grid
        {
            auto group = Controls::Grid();
            group.Width(w);
            group.Height(h);
            auto fill = fillFor(device);
            Controls::Border fillBorder;
            fillBorder.Background(fill);
            fillBorder.CornerRadius(corners);
            fillBorder.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);
            fillBorder.VerticalAlignment(Mux::VerticalAlignment::Stretch);
            Controls::Border state;
            state.Background(SolidColorBrush(ToUiColor(scheme.OnSurface)));
            state.CornerRadius(corners);
            state.Opacity(0.0);
            state.IsHitTestVisible(false);
            auto content = makeContent(device, w, h, compact, 14.0);
            content.IsHitTestVisible(false);
            content.HorizontalAlignment(Mux::HorizontalAlignment::Left);
            content.VerticalAlignment(Mux::VerticalAlignment::Top);
            group.Children().Append(fillBorder);
            group.Children().Append(state);
            group.Children().Append(content);
            attach(fillBorder, group, state, device.Id);
            return group;
        };

        auto makeShapeCard = [&](Models::DeviceInfo const& device,
            std::vector<winrt::Windows::Foundation::Point> const& pts,
            double groupW, double groupH, double contentW, double contentH,
            double leftPad, bool compact) -> Controls::Grid
        {
            auto group = Controls::Grid();
            group.Width(groupW);
            group.Height(groupH);
            auto geo = buildRoundedPath(pts, 16.0);
            auto stateGeo = buildRoundedPath(pts, 16.0);
            auto bg = Shapes::Path();
            bg.Data(geo);
            bg.Fill(fillFor(device));
            bg.StrokeThickness(0.0);
            bg.HorizontalAlignment(Mux::HorizontalAlignment::Left);
            bg.VerticalAlignment(Mux::VerticalAlignment::Top);
            auto state = Shapes::Path();
            state.Data(stateGeo);
            state.Fill(SolidColorBrush(ToUiColor(scheme.OnSurface)));
            state.StrokeThickness(0.0);
            state.Opacity(0.0);
            state.IsHitTestVisible(false);
            state.HorizontalAlignment(Mux::HorizontalAlignment::Left);
            state.VerticalAlignment(Mux::VerticalAlignment::Top);
            auto content = makeContent(device, contentW, contentH, compact, leftPad);
            content.IsHitTestVisible(false);
            content.HorizontalAlignment(Mux::HorizontalAlignment::Left);
            content.VerticalAlignment(Mux::VerticalAlignment::Top);
            group.Children().Append(bg);
            group.Children().Append(state);
            group.Children().Append(content);
            attach(bg, group, state, device.Id);
            return group;
        };

        double contentH = 0.0;
        const size_t count = devices.size();
        if (count == 3)
        {
            // 上排两张矩形卡，第三台放在下面，做成一条稍窄的长横条。
            const double topH = 160.0;
            const double stripW = contentW;
            const double stripH = 84.0;
            const double cardW = (contentW - gap) / 2.0;

            auto makeStrip = [&](Models::DeviceInfo const& device) -> Controls::Grid
            {
                const bool online = device.Online;
                const bool low = isLow(device);
                auto fill = fillFor(device);
                auto ink = scheme.OnSurface;
                auto subInk = scheme.OnSurfaceVariant;

                auto group = Controls::Grid();
                group.Width(stripW);
                group.Height(stripH);
                Controls::Border fillBorder;
                fillBorder.Background(fill);
                fillBorder.CornerRadius(Mux::CornerRadius{ 8, 8, 20, 20 });
                fillBorder.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);
                fillBorder.VerticalAlignment(Mux::VerticalAlignment::Stretch);
                Controls::Border state;
                state.Background(SolidColorBrush(ToUiColor(scheme.OnSurface)));
                state.CornerRadius(Mux::CornerRadius{ 8, 8, 20, 20 });
                state.Opacity(0.0);
                state.IsHitTestVisible(false);

                Controls::Grid content;
                content.Width(stripW);
                content.Height(stripH);
                content.Opacity(online ? 1.0 : 0.55);
                content.Padding(Mux::Thickness{ 12, 8, 12, 8 });
                content.ColumnSpacing(10);
                Controls::ColumnDefinition iconCol;
                iconCol.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
                Controls::ColumnDefinition midCol;
                midCol.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
                Controls::ColumnDefinition numCol;
                numCol.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
                content.ColumnDefinitions().Append(iconCol);
                content.ColumnDefinitions().Append(midCol);
                content.ColumnDefinitions().Append(numCol);

                const double badgeSize = 32.0;
                int badgeShape = 0;
                Material::Rgba iconFill = scheme.SecondaryContainer;
                Material::Rgba iconInk = scheme.OnSecondaryContainer;
                if (device.Kind == L"keyboard")
                {
                    iconFill = scheme.PrimaryContainer;
                    iconInk = scheme.OnPrimaryContainer;
                    badgeShape = 1;
                }
                else if (device.Kind == L"headset")
                {
                    iconFill = scheme.TertiaryContainer;
                    iconInk = scheme.OnTertiaryContainer;
                    badgeShape = 2;
                }
                else if (device.Kind == L"gamepad")
                {
                    iconFill = scheme.SecondaryContainer;
                    iconInk = scheme.OnSecondaryContainer;
                    badgeShape = 3;
                }
                if (low)
                {
                    iconFill = scheme.ErrorContainer;
                    iconInk = scheme.OnErrorContainer;
                }
                auto iconBrush = SolidColorBrush(ToUiColor(iconFill));
                Controls::Grid iconBadge;
                iconBadge.Width(badgeSize);
                iconBadge.Height(badgeSize);
                iconBadge.HorizontalAlignment(Mux::HorizontalAlignment::Left);
                iconBadge.VerticalAlignment(Mux::VerticalAlignment::Center);
                if (badgeShape == 2)
                {
                    iconBadge.Children().Append(CreateFilledBadgePath(
                        1.2 * badgeSize / 26.0, badgeSize, iconBrush));
                }
                else if (badgeShape == 3)
                {
                    Shapes::Polygon diamond;
                    diamond.Fill(iconBrush);
                    double half = badgeSize / 2.0;
                    diamond.Points().Append(winrt::Windows::Foundation::Point{
                        static_cast<float>(half), static_cast<float>(badgeSize * 0.10) });
                    diamond.Points().Append(winrt::Windows::Foundation::Point{
                        static_cast<float>(badgeSize * 0.90), static_cast<float>(half) });
                    diamond.Points().Append(winrt::Windows::Foundation::Point{
                        static_cast<float>(half), static_cast<float>(badgeSize * 0.90) });
                    diamond.Points().Append(winrt::Windows::Foundation::Point{
                        static_cast<float>(badgeSize * 0.10), static_cast<float>(half) });
                    iconBadge.Children().Append(diamond);
                }
                else if (badgeShape == 1)
                {
                    Shapes::Rectangle squircle;
                    squircle.Width(badgeSize);
                    squircle.Height(badgeSize);
                    squircle.RadiusX(badgeSize * 0.30);
                    squircle.RadiusY(badgeSize * 0.30);
                    squircle.Fill(iconBrush);
                    iconBadge.Children().Append(squircle);
                }
                else
                {
                    Shapes::Ellipse circle;
                    circle.Width(badgeSize);
                    circle.Height(badgeSize);
                    circle.Fill(iconBrush);
                    iconBadge.Children().Append(circle);
                }
                if (device.Online && device.ChargingKnown && device.Charging)
                {
                    iconBadge.Children().Append(CreateChargingRing(badgeSize,
                        badgeShape, badgeShape == 2 ? 1.2 * badgeSize / 26.0 : 0.0,
                        scheme.Primary));
                }
                Controls::FontIcon icon;
                icon.Glyph(GlyphForKind(device.Kind));
                icon.FontSize(16.0);
                icon.Foreground(SolidColorBrush(ToUiColor(iconInk)));
                icon.HorizontalAlignment(Mux::HorizontalAlignment::Center);
                icon.VerticalAlignment(Mux::VerticalAlignment::Center);
                if (device.Kind == L"headset")
                {
                    Mux::Media::TranslateTransform lift;
                    lift.Y(-1.0);
                    icon.RenderTransform(lift);
                }
                iconBadge.Children().Append(icon);
                content.Children().Append(iconBadge);

                Controls::StackPanel middle;
                middle.Spacing(1);
                middle.VerticalAlignment(Mux::VerticalAlignment::Center);
                Controls::TextBlock name;
                name.Text(winrt::hstring(device.Name));
                name.FontSize(13.0);
                name.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
                name.Foreground(SolidColorBrush(ToUiColor(ink)));
                name.TextWrapping(Mux::TextWrapping::NoWrap);
                name.TextTrimming(Mux::TextTrimming::CharacterEllipsis);
                name.MaxWidth(150.0);
                middle.Children().Append(name);
                Controls::TextBlock subtitle;
                subtitle.Text(winrt::hstring(online
                    ? (device.Transport.empty() ? L"无线" : device.Transport)
                    : L"上次电量"));
                subtitle.FontSize(10.0);
                subtitle.Foreground(SolidColorBrush(ToUiColor(subInk)));
                subtitle.TextTrimming(Mux::TextTrimming::CharacterEllipsis);
                subtitle.MaxWidth(150.0);
                middle.Children().Append(subtitle);

                Controls::Canvas waveHost;
                waveHost.Height(10.0);
                waveHost.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);
                waveHost.Margin(Mux::Thickness{ 0, 3, 0, 0 });
                Shapes::Path waveTrack;
                waveTrack.Stroke(SolidColorBrush(ToUiColor(scheme.SecondaryContainer)));
                waveTrack.StrokeThickness(4.0);
                waveTrack.StrokeStartLineCap(PenLineCap::Round);
                waveTrack.StrokeEndLineCap(PenLineCap::Round);
                waveTrack.Opacity(0.55);
                Shapes::Path waveActive;
                waveActive.Stroke(MakeRingBrush(scheme, low));
                waveActive.StrokeThickness(4.5);
                waveActive.StrokeStartLineCap(PenLineCap::Round);
                waveActive.StrokeEndLineCap(PenLineCap::Round);
                waveHost.Children().Append(waveTrack);
                waveHost.Children().Append(waveActive);
                Mux::Shapes::Ellipse waveDot =
                    CreateStopDot(10.0, MakeRingBrush(scheme, low));
                waveHost.Children().Append(waveDot);
                const double waveFraction = device.Percent >= 0
                    ? static_cast<double>(device.Percent) / 100.0 : 0.0;
                auto updateWave = [this, waveTrack, waveActive, waveDot, waveFraction](
                    double waveWidth)
                {
                    const double wavelength = 30.0;
                    bool showDot =
                        ShouldShowStopDot(waveFraction, waveWidth, 10.0, 6.0);
                    double trackInset = showDot ? StopDotEndInset(10.0) : 0.0;
                    UpdateLinearWavePath(waveTrack, 1.0, waveWidth, 10.0,
                        0.0, 0.0, LinearWaveTrackStart(waveFraction, waveWidth, 6.0),
                        wavelength, trackInset);
                    UpdateLinearWavePath(waveActive, waveFraction, waveWidth, 10.0,
                        2.2, 0.0, 0.0, wavelength);
                    if (m_ringPeriodActive)
                    {
                        PositionStopDot(waveDot, waveWidth, 10.0);
                        waveDot.Visibility(showDot
                            ? Mux::Visibility::Visible : Mux::Visibility::Collapsed);
                    }
                    else
                    {
                        ApplyStopDot(waveDot, showDot ? 1.0 : 0.0, showDot,
                            waveWidth, 10.0);
                    }
                };
                waveHost.SizeChanged([updateWave](auto const&, auto const& args)
                {
                    updateWave(static_cast<double>(args.NewSize().Width));
                });
                middle.Children().Append(waveHost);
                Controls::Grid::SetColumn(middle, 1);
                content.Children().Append(middle);

                const bool wavyFrame = IsWavyProgress();
                Material::Rgba badgeFill = low ? scheme.ErrorContainer
                    : scheme.PrimaryContainer;
                Material::Rgba badgeInk = low ? scheme.OnErrorContainer
                    : scheme.OnPrimaryContainer;
                const double percentSize = 64.0;
                Controls::Grid percentFrame;
                percentFrame.Width(percentSize);
                percentFrame.Height(percentSize);
                percentFrame.HorizontalAlignment(Mux::HorizontalAlignment::Right);
                percentFrame.VerticalAlignment(Mux::VerticalAlignment::Center);
                double flowerAmplitude = wavyFrame
                    ? std::min(2.4, 1.1 * percentSize / 30.0) : 0.0;
                percentFrame.Children().Append(CreateFilledBadgePath(
                    flowerAmplitude, percentSize,
                    SolidColorBrush(ToUiColor(badgeFill))));
                Controls::TextBlock number;
                number.Text(winrt::hstring(device.Percent < 0
                    ? L"--" : std::to_wstring(device.Percent)));
                number.FontSize(32.0);
                number.FontWeight(winrt::Microsoft::UI::Text::FontWeights::Bold());
                number.Foreground(SolidColorBrush(ToUiColor(badgeInk)));
                number.HorizontalAlignment(Mux::HorizontalAlignment::Center);
                number.VerticalAlignment(Mux::VerticalAlignment::Center);
                number.TextAlignment(Mux::TextAlignment::Center);
                {
                    Mux::Media::TranslateTransform shift;
                    shift.Y(1.0);
                    number.RenderTransform(shift);
                }
                percentFrame.Children().Append(number);
                Controls::Grid::SetColumn(percentFrame, 2);
                content.Children().Append(percentFrame);

                if (device.Percent >= 0)
                {
                    LinearWaveAnimation waveAnim{ waveHost, waveActive, waveTrack,
                        number, waveFraction, device.Percent };
                    waveAnim.Height = 10.0;
                    waveAnim.Amplitude = 2.2;
                    waveAnim.Gap = 6.0;
                    waveAnim.Wavelength = 30.0;
                    waveAnim.Dot = waveDot;
                    m_waveAnimations.push_back(waveAnim);
                }

                content.IsHitTestVisible(false);
                group.Children().Append(fillBorder);
                group.Children().Append(state);
                group.Children().Append(content);
                attach(fillBorder, group, state, device.Id);
                return group;
            };

            auto first = makeRectCard(devices[0], cardW, topH, true,
                Mux::CornerRadius{ 20, 8, 8, 8 });
            Controls::Canvas::SetLeft(first, 0.0);
            Controls::Canvas::SetTop(first, 0.0);
            panel.Children().Append(first);

            auto second = makeRectCard(devices[1], cardW, topH, true,
                Mux::CornerRadius{ 8, 20, 8, 8 });
            Controls::Canvas::SetLeft(second, cardW + gap);
            Controls::Canvas::SetTop(second, 0.0);
            panel.Children().Append(second);

            auto strip = makeStrip(devices[2]);
            Controls::Canvas::SetLeft(strip, 0.0);
            Controls::Canvas::SetTop(strip, topH + gap);
            panel.Children().Append(strip);
            contentH = topH + gap + stripH;
        }
        else if (count == 2)
        {
            const double cardW = (contentW - gap) / 2.0;
            const double cardH = 160.0;
            // 外缘大圆角、内边小圆角；两张卡相对镜像。
            auto first = makeRectCard(devices[0], cardW, cardH, true,
                Mux::CornerRadius{ 20, 8, 8, 20 });
            Controls::Canvas::SetLeft(first, 0.0);
            Controls::Canvas::SetTop(first, 0.0);
            panel.Children().Append(first);
            auto second = makeRectCard(devices[1], cardW, cardH, true,
                Mux::CornerRadius{ 8, 20, 20, 8 });
            Controls::Canvas::SetLeft(second, cardW + gap);
            Controls::Canvas::SetTop(second, 0.0);
            panel.Children().Append(second);
            contentH = cardH;
        }
        else if (count == 1)
        {
            const double cardH = 160.0;
            auto only = makeRectCard(devices[0], contentW, cardH, true,
                Mux::CornerRadius{ 20, 20, 20, 20 });
            Controls::Canvas::SetLeft(only, 0.0);
            Controls::Canvas::SetTop(only, 0.0);
            panel.Children().Append(only);
            contentH = cardH;
        }
        else
        {
            const double cardW = (contentW - gap) / 2.0;
            const double cardH = 160.0;
            const size_t rows = (count + 1) / 2;
            for (size_t i = 0; i < count; ++i)
            {
                const size_t col = i % 2;
                const size_t row = i / 2;
                const bool top = row == 0;
                const bool bottom = row + 1 == rows;
                const bool left = col == 0;
                const bool right = col == 1;
                Mux::CornerRadius corners{ 8, 8, 8, 8 };
                if (top && left) { corners.TopLeft = 20; }
                if (top && right) { corners.TopRight = 20; }
                if (bottom && left) { corners.BottomLeft = 20; }
                if (bottom && right) { corners.BottomRight = 20; }
                auto card = makeRectCard(devices[i], cardW, cardH, true, corners);
                Controls::Canvas::SetLeft(card,
                    static_cast<double>(i % 2) * (cardW + gap));
                Controls::Canvas::SetTop(card,
                    static_cast<double>(i / 2) * (cardH + gap));
                panel.Children().Append(card);
            }
            contentH = static_cast<double>(rows) * cardH +
                static_cast<double>(rows - 1) * gap;
        }

        panel.Width(contentW);
        panel.Height(contentH);
        m_deviceBaseCanvasH = contentH;
        m_deviceFocusCanvasH = contentH;
        m_deviceCurCanvasH = contentH;
        m_deviceCanvasFrom = contentH;
        m_deviceCanvasTo = contentH;
        m_deviceCollapsing = false;
        if (!m_navRenderingHooked)
        {
            RootGrid().Height(std::numeric_limits<double>::quiet_NaN());
        }

        size_t connected = 0;
        for (auto const& device : devices)
        {
            if (device.Online)
            {
                ++connected;
            }
        }
        FooterText().Text(winrt::hstring(
            std::to_wstring(connected) + L"/" + std::to_wstring(devices.size())));

        if (m_visible && m_flyoutOpen && !m_settingsOpen && !m_detailOpen &&
            !m_ringPlayedForThisOpen && !m_waveAnimations.empty())
        {
            PrepareRingAnimation();
            StartRingAnimation();
        }

        // 矩形/拼图卡比胶囊高，切换布局后要同步原生 Flyout 高度，
        // 否则内容会被旧的窗口高度裁掉。
        if (m_visible && m_flyoutOpen && !m_settingsOpen && !m_detailOpen)
        {
            double fromHeight = RootGrid().ActualHeight();
            double toHeight = MeasurePageHeight(DevicePage());
            if (fromHeight > 1.0 && toHeight > 1.0 &&
                std::abs(fromHeight - toHeight) > 0.5)
            {
                AnimateRootHeight(fromHeight, toHeight, [] {});
            }
        }
    }

    Controls::Grid MainWindow::CreateFocusCardContent(Models::DeviceInfo const& device)
    {
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);
        const bool wavy = IsWavyProgress();

        auto containerInk = SolidColorBrush(ToUiColor(scheme.OnPrimaryContainer));
        auto primaryFill = SolidColorBrush(ToUiColor(scheme.Primary));
        auto onPrimaryInk = SolidColorBrush(ToUiColor(scheme.OnPrimary));

        Controls::Grid root;
        root.Width(316);
        root.Height(DeviceFocusHeight());

        Controls::Border host;
        host.Padding(Mux::Thickness{ 16, 14, 16, 14 });
        root.Children().Append(host);

        Controls::Grid grid;
        Controls::RowDefinition topRow;
        topRow.Height(Mux::GridLength(0, Mux::GridUnitType::Auto));
        Controls::RowDefinition midRow;
        midRow.Height(Mux::GridLength(1, Mux::GridUnitType::Star));
        Controls::RowDefinition barRow;
        barRow.Height(Mux::GridLength(0, Mux::GridUnitType::Auto));
        grid.RowDefinitions().Append(topRow);
        grid.RowDefinitions().Append(midRow);
        grid.RowDefinitions().Append(barRow);
        host.Child(grid);

        Controls::Grid top;
        Controls::ColumnDefinition leftCol;
        leftCol.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
        Controls::ColumnDefinition badgeCol;
        badgeCol.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
        top.ColumnDefinitions().Append(leftCol);
        top.ColumnDefinitions().Append(badgeCol);

        Controls::StackPanel left;
        left.Spacing(4);
        left.VerticalAlignment(Mux::VerticalAlignment::Center);

        Controls::Border chip;
        chip.Background(primaryFill);
        chip.CornerRadius(Mux::CornerRadius{ 12, 12, 12, 12 });
        chip.Padding(Mux::Thickness{ 10, 3, 10, 3 });
        chip.HorizontalAlignment(Mux::HorizontalAlignment::Left);
        Controls::TextBlock chipText;
        chipText.Text(winrt::hstring(device.Online ? L"已连接"
            : device.Percent >= 0 ? L"睡眠或关闭" : L"未连接"));
        chipText.FontSize(11);
        chipText.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        chipText.Foreground(onPrimaryInk);
        chip.Child(chipText);
        left.Children().Append(chip);

        // 大标题可能比列宽长，同样按“溢出就自动滚”处理，避免末尾被硬裁。
        Controls::Grid nameHost;
        nameHost.Height(30);
        nameHost.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);
        nameHost.Margin(Mux::Thickness{ 0, 4, 0, 0 });

        Controls::Canvas nameCanvas;
        nameCanvas.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);
        nameCanvas.Height(30);

        Controls::StackPanel nameStrip;
        nameStrip.Orientation(Controls::Orientation::Horizontal);
        nameStrip.Spacing(32);
        nameStrip.VerticalAlignment(Mux::VerticalAlignment::Center);

        auto makeName = [&]()
        {
            Controls::TextBlock label;
            label.Text(winrt::hstring(device.Name));
            label.FontSize(22);
            label.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
            label.Foreground(containerInk);
            label.TextWrapping(Mux::TextWrapping::NoWrap);
            label.TextTrimming(Mux::TextTrimming::None);
            label.VerticalAlignment(Mux::VerticalAlignment::Center);
            return label;
        };

        Controls::TextBlock name = makeName();
        Controls::TextBlock nameCopy = makeName();
        nameCopy.Visibility(Mux::Visibility::Collapsed);
        nameStrip.Children().Append(name);
        nameStrip.Children().Append(nameCopy);
        Controls::Canvas::SetLeft(nameStrip, 0.0);
        Controls::Canvas::SetTop(nameStrip, 0.0);
        nameCanvas.Children().Append(nameStrip);
        nameHost.Children().Append(nameCanvas);
        left.Children().Append(nameHost);

        auto nameHostRef = nameHost;
        auto nameStripRef = nameStrip;
        auto nameRef = name;
        auto nameCopyRef = nameCopy;
        nameHost.SizeChanged([this, nameHostRef, nameStripRef, nameRef, nameCopyRef](
            auto const&, auto const& args)
        {
            Mux::Media::RectangleGeometry clip;
            clip.Rect(winrt::Windows::Foundation::Rect{
                0.0f, 0.0f,
                static_cast<float>(args.NewSize().Width),
                static_cast<float>(args.NewSize().Height) });
            nameHostRef.Clip(clip);
            StartNameMarquee(nameHostRef, nameStripRef, nameRef, nameCopyRef);
        });
        nameRef.SizeChanged([this, nameHostRef, nameStripRef, nameRef, nameCopyRef](
            auto const&, auto const&)
        {
            StartNameMarquee(nameHostRef, nameStripRef, nameRef, nameCopyRef);
        });

        Controls::TextBlock transport;
        transport.Text(winrt::hstring(ConnectionText(device)));
        transport.FontSize(12);
        transport.Foreground(containerInk);
        transport.Opacity(0.75);
        left.Children().Append(transport);

        // 聚焦卡直接给出预计可用，不必再进详情页；充电中或数据不足时不占位。
        bool focusCharging = device.ChargingKnown && device.Charging;
        auto focusEstimate = EstimateTextFor(device);
        if (device.Online && !focusCharging && !focusEstimate.empty())
        {
            Controls::TextBlock estimate;
            estimate.Text(winrt::hstring(L"预计可用 " + focusEstimate));
            estimate.FontSize(12);
            estimate.Foreground(containerInk);
            estimate.Opacity(0.65);
            left.Children().Append(estimate);
        }
        Controls::Grid::SetColumn(left, 0);
        top.Children().Append(left);

        // 徽章画 96，但布局盒给 104：花瓣半径超过 96 的一半，
        // 放 96 盒里会被 Shape 的布局裁剪拍平顶部两瓣。
        Controls::Grid badge;
        badge.Width(104);
        badge.Height(104);
        badge.VerticalAlignment(Mux::VerticalAlignment::Center);
        Controls::Grid::SetColumn(badge, 1);
        auto badgeBrush = primaryFill;
        Shapes::Path badgeShape = CreateFilledBadgePath(wavy ? 2.4 : 0.0, 96.0, badgeBrush);
        badgeShape.HorizontalAlignment(Mux::HorizontalAlignment::Center);
        badgeShape.VerticalAlignment(Mux::VerticalAlignment::Center);
        badge.Children().Append(badgeShape);
        Controls::TextBlock percent;
        percent.Text(winrt::hstring(device.Percent < 0 ? L"--" : std::to_wstring(device.Percent)));
        percent.FontSize(36);
        percent.FontWeight(winrt::Microsoft::UI::Text::FontWeights::Bold());
        percent.Foreground(onPrimaryInk);
        percent.HorizontalAlignment(Mux::HorizontalAlignment::Center);
        percent.VerticalAlignment(Mux::VerticalAlignment::Center);
        {
            Mux::Media::TranslateTransform shift;
            shift.Y(1.0);
            percent.RenderTransform(shift);
        }
        badge.Children().Append(percent);
        top.Children().Append(badge);
        Controls::Grid::SetRow(top, 0);
        grid.Children().Append(top);

        Controls::FontIcon icon;
        icon.Glyph(GlyphForKind(device.Kind));
        icon.FontSize(24);
        icon.Foreground(containerInk);
        icon.Opacity(0.9);
        icon.HorizontalAlignment(Mux::HorizontalAlignment::Left);
        icon.VerticalAlignment(Mux::VerticalAlignment::Bottom);
        Controls::Grid::SetRow(icon, 1);
        grid.Children().Append(icon);

        // 焦点卡底部：同款波浪进度，线宽 3.6/4.0、振幅 2.0、中缝 8。
        Controls::Canvas bar;
        bar.Height(14);
        bar.Margin(Mux::Thickness{ 0, 12, 0, 0 });
        Material::Rgba trackColor = scheme.OnPrimaryContainer;
        trackColor.A = 40;
        Shapes::Path track;
        track.Stroke(SolidColorBrush(ToUiColor(trackColor)));
        track.StrokeThickness(6.0);
        track.StrokeStartLineCap(PenLineCap::Round);
        track.StrokeEndLineCap(PenLineCap::Round);
        Shapes::Path active;
        active.Stroke(primaryFill);
        active.StrokeThickness(6.8);
        active.StrokeStartLineCap(PenLineCap::Round);
        active.StrokeEndLineCap(PenLineCap::Round);
        bar.Children().Append(track);
        bar.Children().Append(active);
        Mux::Shapes::Ellipse barDot = CreateStopDot(14.0, primaryFill);
        bar.Children().Append(barDot);
        const double focusPercent = device.Percent >= 0
            ? static_cast<double>(device.Percent) / 100.0
            : 0.0;
        auto drawBar = [this, track, active, barDot, focusPercent](double width)
        {
            bool showDot = ShouldShowStopDot(focusPercent, width, 14.0, 10.0);
            double trackInset = showDot ? StopDotEndInset(14.0) : 0.0;
            UpdateLinearWavePath(track, 1.0, width, 14.0, 0.0, 0.0,
                LinearWaveTrackStart(focusPercent, width, 10.0), 40.0, trackInset);
            UpdateLinearWavePath(active, focusPercent, width, 14.0, 3.0, 0.0, 0.0, 40.0);
            ApplyStopDot(barDot, showDot ? 1.0 : 0.0, showDot, width, 14.0);
        };
        bar.SizeChanged([drawBar](auto const&, auto const& args)
        {
            drawBar(static_cast<double>(args.NewSize().Width));
        });
        Controls::Grid::SetRow(bar, 2);
        grid.Children().Append(bar);
        return root;
    }

    void MainWindow::ApplyDeviceLiquid(double pos, double size, double radius)
    {
        // 位置/尺寸各用一条弹簧（0..1），从本次过渡的 Start 插值到 Focus。
        // 位置允许过冲做液体感；尺寸在写入时钳制，绝不把内容撑出面板。
        (void)radius;
        double tp = pos;
        double ts = std::clamp(size, 0.0, 1.0);
        double canvasH = m_deviceCanvasFrom +
            (m_deviceCanvasTo - m_deviceCanvasFrom) * tp;
        if (!(canvasH >= 1.0))
        {
            canvasH = 1.0;
        }
        m_deviceCurCanvasH = canvasH;

        auto applyItems = [&](std::vector<DeviceLiquidItem>& items)
        {
            for (auto& item : items)
            {
                if (item.Root == nullptr)
                {
                    continue;
                }
                double x = item.StartX + (item.FocusX - item.StartX) * tp;
                double y = item.StartY + (item.FocusY - item.StartY) * tp;
                double w = item.StartW + (item.FocusW - item.StartW) * ts;
                double h = item.StartH + (item.FocusH - item.StartH) * ts;
                if (w < 1.0)
                {
                    w = 1.0;
                }
                if (h < 1.0)
                {
                    h = 1.0;
                }
                item.CurX = x;
                item.CurY = y;
                item.CurW = w;
                item.CurH = h;

                // 焦点内容的出现程度只由当前高度决定：50 -> 196。
                double span = DeviceFocusHeight() - item.BaseH;
                double expand = span > 1.0
                    ? std::clamp((h - item.BaseH) / span, 0.0, 1.0)
                    : 0.0;
                double itemRadius = 25.0 - 5.0 * expand;
                Mux::CornerRadius corners{ static_cast<float>(itemRadius),
                    static_cast<float>(itemRadius), static_cast<float>(itemRadius),
                    static_cast<float>(itemRadius) };
                item.Root.Width(w);
                item.Root.Height(h);
                Controls::Canvas::SetLeft(item.Root, x);
                Controls::Canvas::SetTop(item.Root, y);
                item.Root.CornerRadius(corners);
                item.Wash.CornerRadius(corners);
                if (item.FocusClip != nullptr)
                {
                    item.FocusClip.Rect(winrt::Windows::Foundation::Rect{ 0.0f, 0.0f,
                        static_cast<float>(w), static_cast<float>(h) });
                }
                // 展开用 fade-through；收起/切换离开时反过来：
                // 卡片内容一直保留到快变回胶囊，避免中途出现一张空卡片（视觉上的闪一下）。
                const bool shrinking = item.FocusH + 0.5 < item.StartH;
                double compactOpacity = 0.0;
                double focusOpacity = 0.0;
                double washOpacity = 0.0;
                if (shrinking)
                {
                    focusOpacity = std::clamp(expand / 0.12, 0.0, 1.0);
                    compactOpacity = 1.0 - focusOpacity;
                    washOpacity = focusOpacity;
                }
                else
                {
                    compactOpacity = std::clamp(1.0 - expand / 0.30, 0.0, 1.0);
                    focusOpacity = std::clamp((expand - 0.65) / 0.30, 0.0, 1.0);
                    washOpacity = std::clamp((expand - 0.45) / 0.35, 0.0, 1.0);
                }
                item.CompactLayer.Opacity(compactOpacity * (item.Online ? 1.0 : 0.55));
                item.FocusLayer.Opacity(focusOpacity);
                item.Wash.Opacity(washOpacity);
                if (expand > 0.0)
                {
                    Mux::Media::TranslateTransform shift;
                    shift.Y((1.0 - expand) * 4.0);
                    item.FocusLayer.RenderTransform(shift);
                }
            }
        };
        applyItems(m_deviceLiquidItems);

        // Canvas 必须容纳弹簧过冲，footer 和窗口才会一起"弹"。
        DevicePanel().Height(canvasH);
        if (m_deviceFocusHooked)
        {
            double rootH = m_deviceBaseRootH + (canvasH - m_deviceBaseCanvasH);
            RootGrid().Height(rootH);
            if (m_deviceFocusPopup != nullptr && IsWindow(m_deviceFocusPopup))
            {
                UINT dpi = GetDpiForWindow(m_deviceFocusPopup);
                double scale = dpi ? static_cast<double>(dpi) / 96.0 : 1.0;
                int windowHeight = static_cast<int>(std::lround(rootH * scale)) +
                    m_deviceFocusPopupMarginY * 2;
                SetWindowPos(m_deviceFocusPopup, nullptr, m_deviceFocusPopupLeft,
                    m_deviceFocusPopupBottom - windowHeight, m_deviceFocusPopupWidth,
                    windowHeight, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER |
                    SWP_FRAMECHANGED);
            }
        }
    }

    void MainWindow::UpdateDeviceFocusTargets()
    {
        const double contentW = 316.0;
        const double gap = 8.0;
        const double capH = 50.0;
        const double cardH = DeviceFocusHeight();

        auto resetToBase = [&](std::vector<DeviceLiquidItem>& items)
        {
            for (auto& item : items)
            {
                item.FocusX = item.BaseX;
                item.FocusY = item.BaseY;
                item.FocusW = item.BaseW;
                item.FocusH = item.BaseH;
            }
        };
        if (m_deviceFocus < 0 ||
            m_deviceFocus >= static_cast<int>(m_deviceLiquidItems.size()))
        {
            resetToBase(m_deviceLiquidItems);
            m_deviceFocusCanvasH = m_deviceBaseCanvasH;
            m_deviceCanvasTo = m_deviceBaseCanvasH;
            return;
        }

        const bool fullSetting =
            SettingsStore::Instance().Get().PanelLayout == L"full";
        const size_t n = m_deviceLiquidItems.size();
        const size_t focused = static_cast<size_t>(m_deviceFocus);
        auto& items = m_deviceLiquidItems;

        // 按当前屏幕上的垂直顺序决定卡片插在哪一行。
        // 卡片跟随悬停胶囊所在行，放大后仍然包住鼠标。
        std::vector<size_t> order(n);
        for (size_t i = 0; i < n; ++i)
        {
            order[i] = i;
        }
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b)
        {
            double ay = items[a].CurY;
            double by = items[b].CurY;
            if (std::abs(ay - by) > 0.5)
            {
                return ay < by;
            }
            if (a == focused)
            {
                return true;
            }
            if (b == focused)
            {
                return false;
            }
            return items[a].CurX < items[b].CurX;
        });
        size_t k = 0;
        for (size_t i = 0; i < n; ++i)
        {
            if (order[i] == focused)
            {
                k = i;
                break;
            }
        }

        const double pitch = capH + gap;
        // 全宽胶囊：卡片留在它原本的槽位放大。
        // 上面的设备保持在上、下面的保持在下，中间的就从中间展开。
        if (fullSetting)
        {
            const double cardY = static_cast<double>(k) * pitch;
            for (size_t i = 0; i < k; ++i)
            {
                auto& it = items[order[i]];
                it.FocusX = 0.0;
                it.FocusY = static_cast<double>(i) * pitch;
                it.FocusW = contentW;
                it.FocusH = capH;
            }
            auto& focusedItemFull = items[focused];
            focusedItemFull.FocusX = 0.0;
            focusedItemFull.FocusY = cardY;
            focusedItemFull.FocusW = contentW;
            focusedItemFull.FocusH = cardH;
            const double belowStart = cardY + cardH + gap;
            for (size_t i = k + 1; i < n; ++i)
            {
                auto& it = items[order[i]];
                it.FocusX = 0.0;
                it.FocusY = belowStart + static_cast<double>(i - k - 1) * pitch;
                it.FocusW = contentW;
                it.FocusH = capH;
            }
            m_deviceFocusCanvasH = cardY + cardH +
                static_cast<double>(n - 1 - k) * pitch;
            m_deviceCanvasTo = m_deviceFocusCanvasH;
            return;
        }
        const size_t restCount = n - 1;
        size_t cols = 1;
        double restW = contentW;
        if (restCount > 1 && !fullSetting)
        {
            cols = 2;
            restW = (contentW - gap) / 2.0;
        }

        // 双列：按悬停胶囊当前所在行决定卡片的行位。
        // 同一行的另一台算在卡片下面；卡片留在这一行，上下的各归各位。
        double yFocused = items[focused].CurY;
        std::vector<size_t> above;
        std::vector<size_t> below;
        for (size_t i = 0; i < n; ++i)
        {
            size_t idx = order[i];
            if (idx == focused)
            {
                continue;
            }
            if (items[idx].CurY < yFocused - 1.0)
            {
                above.push_back(idx);
            }
            else
            {
                below.push_back(idx);
            }
        }
        size_t aboveRows = above.empty()
            ? 0 : (above.size() + cols - 1) / cols;
        size_t belowRows = below.empty()
            ? 0 : (below.size() + cols - 1) / cols;

        // 卡片必须包住悬停胶囊。按"距设备区底部的距离"判断，和窗口高度无关：
        // 卡片底部距离 = belowRows * pitch，要求它落在 [d-196, d-50]。
        double d = m_deviceCurCanvasH - yFocused;
        if (!(d >= 0.0))
        {
            d = 0.0;
        }
        size_t minBelowRows = d > cardH
            ? static_cast<size_t>(std::ceil((d - cardH) / pitch)) : 0;
        size_t maxBelowRows = d > capH
            ? static_cast<size_t>(std::floor((d - capH) / pitch)) : 0;
        if (belowRows > maxBelowRows)
        {
            // 下方容纳不下这么多行：把多出来的移回卡片上方。
            size_t keep = maxBelowRows * cols;
            while (below.size() > keep)
            {
                above.push_back(below.back());
                below.pop_back();
            }
            belowRows = below.empty()
                ? 0 : (below.size() + cols - 1) / cols;
            aboveRows = above.empty()
                ? 0 : (above.size() + cols - 1) / cols;
        }
        if (belowRows < minBelowRows)
        {
            // 留一点空行，保证卡片上沿仍能盖住悬停胶囊。
            belowRows = minBelowRows;
        }

        double cardY = static_cast<double>(aboveRows) * pitch;
        m_deviceFocusCanvasH = cardY + cardH + static_cast<double>(belowRows) * pitch;
        m_deviceCanvasTo = m_deviceFocusCanvasH;

        auto place = [&](std::vector<DeviceLiquidItem>& vec,
            std::vector<size_t> const& list, double startY)
        {
            // 双列时最后一行只剩一台：让它撑满整行，不留半宽空位。
            const bool loneLast = cols > 1 && (list.size() % cols == 1);
            for (size_t i = 0; i < list.size(); ++i)
            {
                size_t idx = list[i];
                const bool lone = loneLast && (i + 1 == list.size());
                double x = lone ? 0.0 : static_cast<double>(i % cols) * (restW + gap);
                double y = startY + static_cast<double>(i / cols) * pitch;
                auto& it = vec[idx];
                it.FocusX = x;
                it.FocusY = y;
                it.FocusW = lone ? contentW : restW;
                it.FocusH = capH;
            }
        };
        place(items, above, 0.0);
        place(items, below, cardY + cardH + gap);

        auto& focusedItem = items[focused];
        focusedItem.FocusX = 0.0;
        focusedItem.FocusY = cardY;
        focusedItem.FocusW = contentW;
        focusedItem.FocusH = cardH;

        // 覆盖层 item 与基座保持同一套目标。
    }

    void MainWindow::SetDeviceStartFromCurrent()
    {
        auto copy = [](std::vector<DeviceLiquidItem>& items)
        {
            for (auto& item : items)
            {
                item.StartX = item.CurX;
                item.StartY = item.CurY;
                item.StartW = item.CurW;
                item.StartH = item.CurH;
            }
        };
        copy(m_deviceLiquidItems);
        m_deviceCanvasFrom = m_deviceCurCanvasH;
    }

    void MainWindow::ResetDeviceFocusSprings()
    {
        m_devicePosSpring = DeviceFocusSpring{ 0.0, 0.0, 380.0, 0.72 };
        m_deviceSizeSpring = DeviceFocusSpring{ 0.0, 0.0, 600.0, 1.0 };
        m_deviceRadiusSpring = DeviceFocusSpring{ 0.0, 0.0, 700.0, 0.9 };
        m_deviceFocusTarget = 1.0;
        m_deviceFocusSettled = false;
        // 立刻按 p = 0 应用：起点 = 当前画面，不会瞬移。
        ApplyDeviceLiquid(0.0, 0.0, 0.0);
    }

    void MainWindow::CloseDeviceOverlay(bool restoreBase)
    {
        if (m_deviceOverlay != nullptr)
        {
            try
            {
                if (restoreBase)
                {
                    if (m_deviceOverlay.IsOpen())
                    {
                        m_deviceOverlay.IsOpen(false);
                    }
                    m_deviceOverlayOffscreen = false;
                }
                else if (m_deviceOverlay.IsOpen())
                {
                    // 聚焦收起：把覆盖窗移到屏幕外，而不是隐藏顶层窗口。
                    // 顶层窗显隐会让下面的 Flyout 亚克力重绘一帧，看起来就是胶囊闪一下。
                    m_deviceOverlay.VerticalOffset(m_deviceOverlayOffsetY - 32000.0);
                    m_deviceOverlayOffscreen = true;
                }
            }
            catch (...)
            {
            }
        }
        m_deviceOverlayOpen = false;
        if (restoreBase)
        {
            SetBaseDeviceLayerVisible(true);
        }
    }

    void MainWindow::SetBaseDeviceLayerVisible(bool visible)
    {
        try
        {
            // 只隐藏绘制和命中，高度继续参与布局：footer 和面板背景完全不动。
            DevicePanel().Opacity(visible ? 1.0 : 0.0);
            DevicePanel().IsHitTestVisible(visible);
        }
        catch (...)
        {
        }
    }

    int MainWindow::DeviceIndexAtScreen(POINT const& cursor)
    {
        if (m_deviceFocus < 0 || m_deviceFocusPopup == nullptr ||
            !IsWindow(m_deviceFocusPopup))
        {
            return -1;
        }
        UINT dpi = GetDpiForWindow(m_deviceFocusPopup);
        double scale = dpi ? static_cast<double>(dpi) / 96.0 : 1.0;
        RECT win{};
        if (!GetWindowRect(m_deviceFocusPopup, &win))
        {
            return -1;
        }
        // 基座设备层被隐藏后，它的 Canvas 子项不保证按最新位置重新排列；
        // 直接用我们每帧写入的 Cur 几何 + 设备区原点换算屏幕坐标。
        double baseLeft = win.left + m_deviceFocusPopupMarginY + 12.0 * scale;
        double baseTop = win.top + m_deviceFocusPopupMarginY + 12.0 * scale;
        for (size_t i = 0; i < m_deviceLiquidItems.size(); ++i)
        {
            auto& item = m_deviceLiquidItems[i];
            if (item.Root == nullptr)
            {
                continue;
            }
            double left = baseLeft + item.CurX * scale;
            double top = baseTop + item.CurY * scale;
            double right = left + item.CurW * scale;
            double bottom = top + item.CurH * scale;
            if (cursor.x >= left && cursor.x <= right &&
                cursor.y >= top && cursor.y <= bottom)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    void MainWindow::SwitchDeviceFocus(int index)
    {
        if (index < 0 || index >= static_cast<int>(m_deviceLiquidItems.size()))
        {
            return;
        }
        if (index == m_deviceFocus && !m_deviceCollapsing)
        {
            return;
        }
        SetDeviceStartFromCurrent();
        if (m_deviceFocus >= 0 && m_deviceFocus < static_cast<int>(m_deviceLiquidItems.size()))
        {
            auto& previous = m_deviceLiquidItems[m_deviceFocus];
            if (previous.Root)
            {
                previous.Root.Opacity(1.0);
            }
        }
        m_deviceFocus = index;
        if (m_deviceLiquidItems[index].Root)
        {
            m_deviceLiquidItems[index].Root.Opacity(1.0);
        }
        m_deviceCollapsing = false;
        m_devicePendingFocus = -1;
        m_deviceSwitchCommitted = true;
        UpdateDeviceFocusTargets();
        ResetDeviceFocusSprings();
        StartDeviceFocusDriver();
        GetCursorPos(&m_deviceFocusCursor);
        m_deviceFocusCursorValid = true;
    }

    void MainWindow::ExpandDeviceFocus(int index)
    {
        if (!MotionEnabled() || index < 0 ||
            index >= static_cast<int>(m_deviceLiquidItems.size()))
        {
            return;
        }
        if (m_deviceFocus >= 0 || m_deviceCollapsing)
        {
            SwitchDeviceFocus(index);
            return;
        }

        m_deviceFocus = index;
        if (m_deviceLiquidItems[index].Root)
        {
            m_deviceLiquidItems[index].Root.Opacity(1.0);
        }
        m_devicePendingFocus = -1;
        m_deviceSwitchCommitted = false;
        RootGrid().Clip(nullptr);
        PagesRoot().Clip(nullptr);
        m_deviceBaseRootH = RootGrid().ActualHeight();
        m_deviceBaseCanvasH = DevicePanel().Height();
        if (!(m_deviceBaseCanvasH > 0.0))
        {
            m_deviceBaseCanvasH = 50.0;
        }
        m_deviceCurCanvasH = m_deviceBaseCanvasH;
        m_deviceCanvasFrom = m_deviceBaseCanvasH;
        m_deviceCanvasTo = m_deviceBaseCanvasH;
        for (auto& item : m_deviceLiquidItems)
        {
            item.CurX = item.BaseX;
            item.CurY = item.BaseY;
            item.CurW = item.BaseW;
            item.CurH = item.BaseH;
            item.StartX = item.BaseX;
            item.StartY = item.BaseY;
            item.StartW = item.BaseW;
            item.StartH = item.BaseH;
        }
        UpdateDeviceFocusTargets();

        m_deviceFocusPopup = FindFlyoutPopupWindow();
        if (m_deviceFocusPopup != nullptr)
        {
            RECT rect{};
            if (GetWindowRect(m_deviceFocusPopup, &rect))
            {
                UINT dpi = GetDpiForWindow(m_deviceFocusPopup);
                double scale = dpi ? static_cast<double>(dpi) / 96.0 : 1.0;
                m_deviceFocusPopupLeft = rect.left;
                m_deviceFocusPopupBottom = rect.bottom;
                m_deviceFocusPopupWidth = rect.right - rect.left;
                m_deviceFocusPopupMarginY = (m_deviceFocusPopupWidth -
                    static_cast<int>(std::lround(340.0 * scale))) / 2;
            }
        }
        RootGrid().Height(m_deviceBaseRootH);

        // 单窗口：聚焦内容就在基座 Flyout 里，不再用第二扇窗口渲染设备，
        // 避免收起时两套渲染互换造成胶囊闪烁。
        // 展开区域的原生命中映射不可靠，设备交互统一走鼠标钩子 + 屏幕坐标。
        try
        {
            DevicePanel().IsHitTestVisible(false);
            DevicePanel().Opacity(1.0);
        }
        catch (...)
        {
        }
        ResetDeviceFocusSprings();
        StartDeviceFocusDriver();
        GetCursorPos(&m_deviceFocusCursor);
        m_deviceFocusCursorValid = true;

        // 指针守卫：只依赖 PointerExited 在鼠标瞬移/事件丢失时不会收起。
        if (m_deviceGuardTimer == nullptr)
        {
            m_deviceGuardTimer = m_dispatcher.CreateTimer();
            m_deviceGuardTimer.Interval(std::chrono::milliseconds(16));
            m_deviceGuardTimer.IsRepeating(true);
            m_deviceGuardTimer.Tick([this](auto const&, auto const&)
            {
                if (m_deviceFocus < 0 ||
                    m_deviceFocus >= static_cast<int>(m_deviceLiquidItems.size()) ||
                    m_deviceFocusPopup == nullptr || !IsWindow(m_deviceFocusPopup))
                {
                    m_deviceGuardTimer.Stop();
                    m_deviceOutsideSince = 0;
                    return;
                }
                if (!m_deviceFocusSettled)
                {
                    m_deviceOutsideSince = 0;
                    return;
                }
                POINT cursor{};
                GetCursorPos(&cursor);
                uint64_t now = GetTickCount64();
                int moveDx = std::abs(cursor.x - m_deviceGuardLastCursor.x);
                int moveDy = std::abs(cursor.y - m_deviceGuardLastCursor.y);
                m_deviceGuardLastCursor = cursor;
                int idx = DeviceIndexAtScreen(cursor);
                if (idx >= 0)
                {
                    m_deviceOutsideSince = 0;
                    if (moveDx > 2 || moveDy > 2)
                    {
                        // 指针还在移动：不切换。否则划过中间设备时会被它先抢走，
                        // 目标胶囊被挤走，最后聚焦到错误的卡片。
                        m_deviceSwitchCandidate = -1;
                        m_deviceGuardStillSince = now;
                        return;
                    }
                    if (idx == m_deviceFocus)
                    {
                        m_deviceSwitchCandidate = -1;
                        return;
                    }
                    if (!m_deviceFocusCursorValid)
                    {
                        return;
                    }
                    if (std::abs(cursor.x - m_deviceFocusCursor.x) <= 6 &&
                        std::abs(cursor.y - m_deviceFocusCursor.y) <= 6)
                    {
                        return;
                    }
                    // 在目标上停稳约 90ms 才切换。
                    if (m_deviceSwitchCandidate != idx)
                    {
                        m_deviceSwitchCandidate = idx;
                        m_deviceGuardStillSince = now;
                        return;
                    }
                    if (now - m_deviceGuardStillSince >= 90)
                    {
                        m_deviceSwitchCandidate = -1;
                        SwitchDeviceFocus(idx);
                    }
                    return;
                }
                m_deviceSwitchCandidate = -1;
                // 切换动画把设备挪走、而指针其实没离开上次提交的位置时，
                // 不能算作用户移出，否则切换玩着玩着会偶发整个焦点被收起。
                if (!m_deviceFocusCursorValid ||
                    (std::abs(cursor.x - m_deviceFocusCursor.x) <= 6 &&
                     std::abs(cursor.y - m_deviceFocusCursor.y) <= 6))
                {
                    m_deviceOutsideSince = 0;
                    return;
                }
                if (m_deviceOutsideSince == 0)
                {
                    m_deviceOutsideSince = GetTickCount64();
                }
                else if (GetTickCount64() - m_deviceOutsideSince > 260)
                {
                    m_deviceGuardTimer.Stop();
                    m_deviceOutsideSince = 0;
                    CollapseDeviceFocus();
                }
            });
        }
        m_deviceOutsideSince = 0;
        GetCursorPos(&m_deviceGuardLastCursor);
        m_deviceGuardStillSince = GetTickCount64();
        m_deviceSwitchCandidate = -1;
        m_deviceGuardTimer.Stop();
        m_deviceGuardTimer.Start();
    }

    void MainWindow::CollapseDeviceFocus()
    {
        if (m_deviceFocus < 0 || m_deviceCollapsing)
        {
            return;
        }
        if (m_deviceGuardTimer != nullptr)
        {
            m_deviceGuardTimer.Stop();
        }
        SetDeviceStartFromCurrent();
        m_deviceCollapsing = true;
        m_devicePendingFocus = -1;
        for (auto& item : m_deviceLiquidItems)
        {
            item.FocusX = item.BaseX;
            item.FocusY = item.BaseY;
            item.FocusW = item.BaseW;
            item.FocusH = item.BaseH;
        }
        m_deviceFocusCanvasH = m_deviceBaseCanvasH;
        m_deviceCanvasTo = m_deviceBaseCanvasH;
        ResetDeviceFocusSprings();
        StartDeviceFocusDriver();
    }

    void MainWindow::StartDeviceFocusDriver()
    {
        if (m_deviceFocusHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart == 0)
        {
            return;
        }
        m_deviceFocusQpcFreq = frequency;
        QueryPerformanceCounter(&m_deviceFocusLastQpc);
        m_deviceFocusAccum = 0.0;
        m_deviceFocusToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&) { TickDeviceFocus(); });
        m_deviceFocusHooked = true;
    }

    void MainWindow::TickDeviceFocus()
    {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        double dt = static_cast<double>(now.QuadPart - m_deviceFocusLastQpc.QuadPart) /
            static_cast<double>(m_deviceFocusQpcFreq.QuadPart);
        m_deviceFocusLastQpc = now;
        if (dt <= 0.0)
        {
            return;
        }
        dt = std::min(dt, 0.05);
        constexpr double step = 1.0 / 240.0;
        auto integrate = [this](DeviceFocusSpring& spring, double dtStep)
        {
            double damping = 2.0 * spring.Zeta * std::sqrt(spring.Stiffness);
            double accel = -spring.Stiffness * (spring.Value - m_deviceFocusTarget) -
                damping * spring.Velocity;
            spring.Velocity += accel * dtStep;
            spring.Value += spring.Velocity * dtStep;
        };
        m_deviceFocusAccum += dt;
        while (m_deviceFocusAccum >= step && m_deviceFocusHooked)
        {
            integrate(m_devicePosSpring, step);
            integrate(m_deviceSizeSpring, step);
            integrate(m_deviceRadiusSpring, step);
            m_deviceFocusAccum -= step;
        }
        ApplyDeviceLiquid(m_devicePosSpring.Value, m_deviceSizeSpring.Value,
            m_deviceRadiusSpring.Value);

        // 视觉上已经到位（弹簧尾巴还在抖）就允许悬停切换，
        // 不必等到严格收敛，否则展开后要等 1-2 秒才能切另一台。
        if (!m_deviceCollapsing && !m_deviceFocusSettled &&
            std::abs(m_devicePosSpring.Value - 1.0) < 0.03 &&
            std::abs(m_deviceSizeSpring.Value - 1.0) < 0.03)
        {
            m_deviceFocusSettled = true;
        }

        bool settled = true;
        for (DeviceFocusSpring const* spring :
            { &m_devicePosSpring, &m_deviceSizeSpring, &m_deviceRadiusSpring })
        {
            if (std::abs(spring->Value - m_deviceFocusTarget) > 0.002 ||
                std::abs(spring->Velocity) > 0.05)
            {
                settled = false;
                break;
            }
        }
        if (!settled)
        {
            return;
        }

        m_devicePosSpring.Value = m_deviceFocusTarget;
        m_devicePosSpring.Velocity = 0.0;
        m_deviceSizeSpring.Value = m_deviceFocusTarget;
        m_deviceSizeSpring.Velocity = 0.0;
        m_deviceRadiusSpring.Value = m_deviceFocusTarget;
        m_deviceRadiusSpring.Velocity = 0.0;
        ApplyDeviceLiquid(m_devicePosSpring.Value, m_deviceSizeSpring.Value,
            m_deviceRadiusSpring.Value);
        // 展开完成后不要放开 RootGrid 高度：一旦按自然高度重新布局，
        // 弹窗和覆盖层的屏幕位置会微移，鼠标下方的覆盖卡片会收到假的 PointerExited。
        if (m_deviceFocusHooked)
        {
            Mux::Media::CompositionTarget::Rendering(m_deviceFocusToken);
            m_deviceFocusHooked = false;
            m_deviceFocusToken = {};
        }

        if (!m_deviceCollapsing)
        {
            m_deviceFocusSettled = true;
        }
        if (m_deviceCollapsing)
        {
            m_deviceFocus = -1;
            m_deviceCollapsing = false;
            m_devicePendingFocus = -1;
            m_deviceSwitchCommitted = false;
            m_deviceFocusTarget = 0.0;
            m_deviceFocusSettled = false;
            m_deviceFocusCursorValid = false;
            m_deviceCurCanvasH = m_deviceBaseCanvasH;
            m_deviceCanvasFrom = m_deviceBaseCanvasH;
            m_deviceCanvasTo = m_deviceBaseCanvasH;
            for (auto& item : m_deviceLiquidItems)
            {
                if (item.Root)
                {
                }
                item.FocusX = item.BaseX;
                item.FocusY = item.BaseY;
                item.FocusW = item.BaseW;
                item.FocusH = item.BaseH;
                item.StartX = item.BaseX;
                item.StartY = item.BaseY;
                item.StartW = item.BaseW;
                item.StartH = item.BaseH;
                item.CurX = item.BaseX;
                item.CurY = item.BaseY;
                item.CurW = item.BaseW;
                item.CurH = item.BaseH;
            }
            ApplyDeviceLiquid(1.0, 1.0, 1.0);
            try
            {
                DevicePanel().IsHitTestVisible(true);
            }
            catch (...)
            {
            }
            // 保持钉在基础高度，避免 Flyout 再走一次测量/改窗口。
            RootGrid().Height(m_deviceBaseRootH);
            if (m_rebuildPending)
            {
                m_rebuildPending = false;
                Models::Snapshot pending = m_pendingSnapshot;
                m_snapshotSignature.clear();
                m_dispatcher.TryEnqueue([this, pending] { ApplySnapshot(pending); });
            }
            if (m_deviceGuardTimer != nullptr)
            {
                m_deviceGuardTimer.Stop();
            }
            m_deviceOutsideSince = 0;
            // 收起后必须把 popup 窗口也缩回基础高度；只把 RootGrid.Height
            // 设回 NaN 不会让已放大的 PopupWindow 自己缩回去。
            if (m_deviceFocusPopup != nullptr && IsWindow(m_deviceFocusPopup))
            {
                UINT dpi = GetDpiForWindow(m_deviceFocusPopup);
                double scale = dpi ? static_cast<double>(dpi) / 96.0 : 1.0;
                int windowHeight = static_cast<int>(std::lround(m_deviceBaseRootH * scale)) +
                    m_deviceFocusPopupMarginY * 2;
                SetWindowPos(m_deviceFocusPopup, nullptr, m_deviceFocusPopupLeft,
                    m_deviceFocusPopupBottom - windowHeight, m_deviceFocusPopupWidth,
                    windowHeight, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER |
                    SWP_FRAMECHANGED);
                m_deviceFocusPopup = nullptr;
            }
        }
    }

    void MainWindow::StopDeviceFocus(bool snapToBase)
    {
        if (m_deviceFocusHooked)
        {
            Mux::Media::CompositionTarget::Rendering(m_deviceFocusToken);
            m_deviceFocusHooked = false;
            m_deviceFocusToken = {};
        }
        if (m_deviceHoverTimer != nullptr)
        {
            m_deviceHoverTimer.Stop();
        }
        if (m_deviceExitTimer != nullptr)
        {
            m_deviceExitTimer.Stop();
        }
        if (m_deviceGuardTimer != nullptr)
        {
            m_deviceGuardTimer.Stop();
        }
        m_deviceOutsideSince = 0;
        m_deviceOverlayOpen = false;
        try
        {
            DevicePanel().IsHitTestVisible(true);
            DevicePanel().Opacity(1.0);
        }
        catch (...)
        {
        }
        if (snapToBase)
        {
            m_deviceFocus = -1;
            m_deviceCollapsing = false;
            m_devicePendingFocus = -1;
            m_deviceSwitchCommitted = false;
            m_hoveredDeviceIndex = -1;
            m_deviceFocusTarget = 0.0;
            m_deviceFocusSettled = false;
            m_deviceFocusCursorValid = false;
            m_deviceCurCanvasH = m_deviceBaseCanvasH;
            m_deviceCanvasFrom = m_deviceBaseCanvasH;
            m_deviceCanvasTo = m_deviceBaseCanvasH;
            for (auto& item : m_deviceLiquidItems)
            {
                if (item.Root)
                {
                }
                item.FocusX = item.BaseX;
                item.FocusY = item.BaseY;
                item.FocusW = item.BaseW;
                item.FocusH = item.BaseH;
                item.StartX = item.BaseX;
                item.StartY = item.BaseY;
                item.StartW = item.BaseW;
                item.StartH = item.BaseH;
                item.CurX = item.BaseX;
                item.CurY = item.BaseY;
                item.CurW = item.BaseW;
                item.CurH = item.BaseH;
            }
            ApplyDeviceLiquid(1.0, 1.0, 1.0);
            if (m_deviceFocusPopup != nullptr && IsWindow(m_deviceFocusPopup))
            {
                UINT dpi = GetDpiForWindow(m_deviceFocusPopup);
                double scale = dpi ? static_cast<double>(dpi) / 96.0 : 1.0;
                int windowHeight = static_cast<int>(std::lround(m_deviceBaseRootH * scale)) +
                    m_deviceFocusPopupMarginY * 2;
                SetWindowPos(m_deviceFocusPopup, nullptr, m_deviceFocusPopupLeft,
                    m_deviceFocusPopupBottom - windowHeight, m_deviceFocusPopupWidth,
                    windowHeight, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER |
                    SWP_FRAMECHANGED);
            }
            m_deviceFocusPopup = nullptr;
            RootGrid().Height(std::numeric_limits<double>::quiet_NaN());
        }
    }

    void MainWindow::AnimateValueBounce(Controls::TextBlock const& value)
    {
        if (value == nullptr)
        {
            return;
        }
        try
        {
            using float2 = winrt::Windows::Foundation::Numerics::float2;
            using float3 = winrt::Windows::Foundation::Numerics::float3;
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(value);
            auto size = value.ActualSize();
            float centerX = size.x > 1.0f ? size.x / 2.0f : static_cast<float>(value.FontSize());
            float centerY = size.y > 1.0f ? size.y / 2.0f : static_cast<float>(value.FontSize());
            visual.CenterPoint(float3{ centerX, centerY, 0.0f });
            auto compositor = visual.Compositor();
            auto easing = compositor.CreateCubicBezierEasingFunction(
                float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });
            auto bounce = compositor.CreateVector3KeyFrameAnimation();
            bounce.InsertKeyFrame(0.0f, float3{ 1.0f, 1.0f, 1.0f });
            bounce.InsertKeyFrame(0.45f, float3{ 1.12f, 1.12f, 1.0f }, easing);
            bounce.InsertKeyFrame(1.0f, float3{ 1.0f, 1.0f, 1.0f }, easing);
            bounce.Duration(std::chrono::milliseconds(320));
            visual.StartAnimation(L"Scale", bounce);
        }
        catch (...)
        {
        }
    }

    void MainWindow::AnimateDeviceItems()
    {
        if (!MotionEnabled())
        {
            return;
        }
        // 延迟一帧半再做：刚创建的元素还没挂到视觉树上，立刻启动动画会丢失。
        if (m_deviceAnimTimer == nullptr)
        {
            m_deviceAnimTimer = m_dispatcher.CreateTimer();
            m_deviceAnimTimer.Interval(std::chrono::milliseconds(40));
            m_deviceAnimTimer.IsRepeating(false);
            m_deviceAnimTimer.Tick([this](auto const&, auto const&)
            {
                m_deviceAnimTimer.Stop();

                auto panel = DevicePanel();
                if (panel == nullptr)
                {
                    return;
                }

                auto children = panel.Children();
                for (uint32_t index = 0; index < children.Size(); ++index)
                {
                    auto element = children.GetAt(index).try_as<Mux::UIElement>();
                    if (element == nullptr)
                    {
                        continue;
                    }
                    try
                    {
                        using float2 = winrt::Windows::Foundation::Numerics::float2;
                        using float3 = winrt::Windows::Foundation::Numerics::float3;
                        auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(element);
                        auto compositor = visual.Compositor();
                        auto easing = compositor.CreateCubicBezierEasingFunction(
                            float2{ 0.05f, 0.7f }, float2{ 0.1f, 1.0f });
                        auto delay = std::chrono::milliseconds(26 * static_cast<int>(index));

                        auto size = element.ActualSize();
                        visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
                        Mux::Hosting::ElementCompositionPreview::SetIsTranslationEnabled(element, true);

                        auto fade = compositor.CreateScalarKeyFrameAnimation();
                        fade.InsertKeyFrame(0.0f, 0.0f);
                        fade.InsertKeyFrame(1.0f, 1.0f, easing);
                        fade.Duration(std::chrono::milliseconds(200));
                        fade.DelayTime(delay);
                        visual.StartAnimation(L"Opacity", fade);

                        auto scale = compositor.CreateVector3KeyFrameAnimation();
                        scale.InsertKeyFrame(0.0f, float3{ 0.94f, 0.94f, 1.0f });
                        scale.InsertKeyFrame(1.0f, float3{ 1.0f, 1.0f, 1.0f }, easing);
                        scale.Duration(std::chrono::milliseconds(260));
                        scale.DelayTime(delay);
                        visual.StartAnimation(L"Scale", scale);

                        auto slide = compositor.CreateVector3KeyFrameAnimation();
                        slide.InsertKeyFrame(0.0f, float3{ 0.0f, 8.0f, 0.0f });
                        slide.InsertKeyFrame(1.0f, float3{ 0.0f, 0.0f, 0.0f }, easing);
                        slide.Duration(std::chrono::milliseconds(240));
                        slide.DelayTime(delay);
                        visual.StartAnimation(L"Translation", slide);
                    }
                    catch (...)
                    {
                    }
                }
            });
        }
        m_deviceAnimTimer.Stop();
        m_deviceAnimTimer.Start();
    }

    void MainWindow::CreateDeviceItemVisual(Models::DeviceInfo const& device, int index,
        double capW, double capH, bool overlay, Controls::Canvas const& host)
    {
        auto const& scheme = Material::Current(IsDarkTheme());
        const double contentW = 316.0;

        auto capsule = CreateDeviceCapsule(device, true);
        // 宽度不要写死：聚焦时剩余设备会从 154 长到 316，
        // 胶囊必须跟着 Root 拉伸，波浪条和右侧电量才会重新排布到全宽。
        capsule.Height(capH);
        capsule.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);
        capsule.VerticalAlignment(Mux::VerticalAlignment::Top);
        // 胶囊必须参与命中：按压/悬停反馈挂在 capsule 上，
        // 置为不可命中会让这些 Pointer 事件永远不触发。
        capsule.IsTapEnabled(false);

        Controls::Border wash;
        wash.Background(SolidColorBrush(ToUiColor(scheme.PrimaryContainer)));
        wash.CornerRadius(Mux::CornerRadius{ 25, 25, 25, 25 });
        wash.Opacity(0.0);
        wash.IsHitTestVisible(false);

        auto focusLayer = CreateFocusCardContent(device);
        focusLayer.Width(contentW);
        focusLayer.Height(DeviceFocusHeight());
        focusLayer.HorizontalAlignment(Mux::HorizontalAlignment::Left);
        focusLayer.VerticalAlignment(Mux::VerticalAlignment::Top);
        focusLayer.Opacity(0.0);
        focusLayer.IsHitTestVisible(false);

        Controls::Border root;
        root.Background(device.Online ? ThemeCardBrush() : DimCardBrush());
        root.CornerRadius(Mux::CornerRadius{ 25, 25, 25, 25 });
        root.Width(capW);
        root.Height(capH);

        Controls::Grid stack;
        stack.Children().Append(wash);
        stack.Children().Append(capsule);
        stack.Children().Append(focusLayer);
        root.Child(stack);

        DeviceLiquidItem item;
        item.Id = device.Id;
        item.Online = device.Online;
        item.Root = root;
        item.CompactLayer = capsule;
        item.FocusLayer = focusLayer;
        item.Wash = wash;
        item.BaseW = capW;
        item.BaseH = capH;
        item.FocusW = capW;
        item.FocusH = capH;
        item.StartW = capW;
        item.StartH = capH;
        item.CurW = capW;
        item.CurH = capH;

        // 只裁焦点层，不裁根节点：根节点的组合裁剪会连输入命中一起裁掉，
        // 导致展开后上方剩余胶囊收不到 PointerEntered。
        auto focusClip = Mux::Media::RectangleGeometry();
        focusClip.Rect(winrt::Windows::Foundation::Rect{ 0.0f, 0.0f,
            static_cast<float>(capW), static_cast<float>(capH) });
        focusLayer.Clip(focusClip);
        item.FocusClip = focusClip;

        host.Children().Append(root);
        AttachDeviceItemEvents(item, index, overlay);
        if (overlay)
        {
            m_deviceOverlayItems.push_back(item);
        }
        else
        {
            m_deviceLiquidItems.push_back(item);
        }
    }

    void MainWindow::AttachDeviceItemEvents(DeviceLiquidItem& item, int index, bool overlay)
    {
        // 覆盖层只负责视觉：它的 popup 输入映射不可靠，
        // 悬停切换/收起/点击统一由守卫计时器和鼠标钩子按屏幕坐标处理。
        if (overlay)
        {
            return;
        }
        auto root = item.Root;
        root.PointerEntered([this, index, overlay](auto const&, auto const&)
        {
            if (m_deviceOverlayOpen || m_deviceFocus >= 0)
            {
                return;
            }
            m_hoveredDeviceIndex = index;
            if (m_deviceExitTimer != nullptr)
            {
                m_deviceExitTimer.Stop();
            }
            if (m_deviceFocus == index)
            {
                // 收起过程中回到原卡：取消这次收起，直接重新展开。
                if (m_deviceCollapsing)
                {
                    SetDeviceStartFromCurrent();
                    m_deviceCollapsing = false;
                    m_devicePendingFocus = -1;
                    UpdateDeviceFocusTargets();
                    ResetDeviceFocusSprings();
                    StartDeviceFocusDriver();
                }
                return;
            }
            // 已有聚焦卡时切到另一台：不再等待，直接提交切换。
            const bool switching = m_deviceFocus >= 0 || m_deviceCollapsing;
            m_devicePendingFocus = index;
            if (switching)
            {
                // 布局在静止指针下方移动也会触发 PointerEntered，那不是用户在选。
                // 只有指针真的移动过才允许切换，否则切换后会被自己弹回去。
                if (m_deviceFocusCursorValid)
                {
                    POINT cursor{};
                    GetCursorPos(&cursor);
                    if (std::abs(cursor.x - m_deviceFocusCursor.x) <= 6 &&
                        std::abs(cursor.y - m_deviceFocusCursor.y) <= 6)
                    {
                        return;
                    }
                }
                m_deviceSwitchCommitted = true;
                SwitchDeviceFocus(index);
                return;
            }
            if (m_deviceHoverTimer == nullptr)
            {
                m_deviceHoverTimer = m_dispatcher.CreateTimer();
                m_deviceHoverTimer.Interval(std::chrono::milliseconds(300));
                m_deviceHoverTimer.IsRepeating(false);
                m_deviceHoverTimer.Tick([this](auto const&, auto const&)
                {
                    m_deviceHoverTimer.Stop();
                    int pending = m_devicePendingFocus;
                    if (pending < 0 ||
                        pending >= static_cast<int>(m_deviceLiquidItems.size()))
                    {
                        return;
                    }
                    if (m_hoveredDeviceIndex != pending)
                    {
                        return;
                    }
                    ExpandDeviceFocus(pending);
                });
            }
            m_deviceHoverTimer.Interval(std::chrono::milliseconds(300));
            m_deviceHoverTimer.Stop();
            m_deviceHoverTimer.Start();
        });
        root.PointerExited([this, index, overlay](auto const&, auto const&)
        {
            // 聚焦期间禁用 XAML 命中会让元素收到一次假的 PointerExited，
            // 这里必须忽略，否则展开动画刚开始就被 exit timer 收起。
            if (m_deviceOverlayOpen || m_deviceFocus >= 0)
            {
                return;
            }
            if (m_hoveredDeviceIndex == index)
            {
                m_hoveredDeviceIndex = -1;
            }
            if (m_devicePendingFocus == index && !m_deviceSwitchCommitted)
            {
                m_devicePendingFocus = -1;
                if (m_deviceHoverTimer != nullptr)
                {
                    m_deviceHoverTimer.Stop();
                }
            }
            if (m_deviceFocus == index)
            {
                if (m_deviceExitTimer == nullptr)
                {
                    m_deviceExitTimer = m_dispatcher.CreateTimer();
                    m_deviceExitTimer.Interval(std::chrono::milliseconds(220));
                    m_deviceExitTimer.IsRepeating(false);
                    m_deviceExitTimer.Tick([this](auto const&, auto const&)
                    {
                        m_deviceExitTimer.Stop();
                        if (m_hoveredDeviceIndex == m_deviceFocus)
                        {
                            return;
                        }
                        CollapseDeviceFocus();
                    });
                }
                m_deviceExitTimer.Stop();
                m_deviceExitTimer.Start();
            }
        });
        std::wstring deviceId = item.Id;
        root.Tapped([this, deviceId](auto const&, auto const&)
        {
            ShowDeviceDetail(deviceId);
        });
    }

    Controls::Border MainWindow::CreateDeviceCapsule(Models::DeviceInfo const& device, bool compact)
    {
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);
        const bool low = device.Percent >= 0 && device.Percent < 20;

        const double capsuleHeight = compact ? 50.0 : 54.0;
        const double capsuleRadius = capsuleHeight / 2.0;
        const double capsulePaddingLeft = compact ? 8.0 : 12.0;
        const double capsulePaddingRight = compact ? 6.0 : 10.0;

        Controls::Border capsule;
        DebugLog(L"capsule %s online=%d compact=%d",
            device.Name.c_str(), device.Online ? 1 : 0, compact ? 1 : 0);
        capsule.Background(device.Online ? ThemeCardBrush()
            : SolidColorBrush(ToUiColor(Material::Rgba{ 0, 0, 0, 0 })));
        capsule.CornerRadius(Mux::CornerRadius{ capsuleRadius, capsuleRadius, capsuleRadius, capsuleRadius });
        capsule.MinHeight(capsuleHeight);
        // padding 放在内层：state layer 要铺满整个外框，圆角和边距才能和胶囊一致。
        capsule.Padding(Mux::Thickness{ 0 });
        capsule.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);

        Controls::Grid content;
        content.ColumnSpacing(compact ? 4 : 6);

        Controls::ColumnDefinition iconColumn;
        iconColumn.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
        Controls::ColumnDefinition nameColumn;
        nameColumn.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
        Controls::ColumnDefinition ringColumn;
        ringColumn.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
        Controls::ColumnDefinition chevronColumn;
        chevronColumn.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
        content.ColumnDefinitions().Append(iconColumn);
        content.ColumnDefinitions().Append(nameColumn);
        content.ColumnDefinitions().Append(ringColumn);
        content.ColumnDefinitions().Append(chevronColumn);

        // M3E 图标底板：不同设备类型用不同形状 + Monet 容器色。
        const double badgeSize = compact ? 26.0 : 30.0;
        int badgeShape = 0; // 0 circle, 1 squircle, 2 flower, 3 diamond
        Material::Rgba iconFill = scheme.SecondaryContainer;
        Material::Rgba iconInk = scheme.OnSecondaryContainer;
        if (device.Kind == L"keyboard")
        {
            iconFill = scheme.PrimaryContainer;
            iconInk = scheme.OnPrimaryContainer;
            badgeShape = 1;
        }
        else if (device.Kind == L"headset")
        {
            iconFill = scheme.TertiaryContainer;
            iconInk = scheme.OnTertiaryContainer;
            badgeShape = 2;
        }
        else if (device.Kind == L"gamepad")
        {
            iconFill = scheme.SecondaryContainer;
            iconInk = scheme.OnSecondaryContainer;
            badgeShape = 3;
        }
        if (low)
        {
            iconFill = scheme.ErrorContainer;
            iconInk = scheme.OnErrorContainer;
        }
        auto iconBrush = SolidColorBrush(ToUiColor(iconFill));

        Controls::Grid iconBadge;
        iconBadge.Width(badgeSize);
        iconBadge.Height(badgeSize);
        iconBadge.VerticalAlignment(Mux::VerticalAlignment::Center);
        Controls::Grid::SetColumn(iconBadge, 0);

        if (badgeShape == 2)
        {
            auto flower = CreateFilledBadgePath(1.2, badgeSize, iconBrush);
            iconBadge.Children().Append(flower);
        }
        else if (badgeShape == 3)
        {
            Shapes::Polygon diamond;
            diamond.Fill(iconBrush);
            double half = badgeSize / 2.0;
            diamond.Points().Append(winrt::Windows::Foundation::Point{
                static_cast<float>(half), static_cast<float>(badgeSize * 0.10) });
            diamond.Points().Append(winrt::Windows::Foundation::Point{
                static_cast<float>(badgeSize * 0.90), static_cast<float>(half) });
            diamond.Points().Append(winrt::Windows::Foundation::Point{
                static_cast<float>(half), static_cast<float>(badgeSize * 0.90) });
            diamond.Points().Append(winrt::Windows::Foundation::Point{
                static_cast<float>(badgeSize * 0.10), static_cast<float>(half) });
            iconBadge.Children().Append(diamond);
        }
        else if (badgeShape == 1)
        {
            Shapes::Rectangle squircle;
            squircle.Width(badgeSize);
            squircle.Height(badgeSize);
            squircle.RadiusX(badgeSize * 0.30);
            squircle.RadiusY(badgeSize * 0.30);
            squircle.Fill(iconBrush);
            iconBadge.Children().Append(squircle);
        }
        else
        {
            Shapes::Ellipse circle;
            circle.Width(badgeSize);
            circle.Height(badgeSize);
            circle.Fill(iconBrush);
            iconBadge.Children().Append(circle);
        }

        if (device.Online && device.ChargingKnown && device.Charging)
        {
            iconBadge.Children().Append(CreateChargingRing(badgeSize,
                badgeShape, badgeShape == 2 ? 1.2 : 0.0, scheme.Primary));
        }
        Controls::FontIcon icon;
        icon.Glyph(GlyphForKind(device.Kind));
        icon.FontSize(compact ? 13.0 : 15.0);
        icon.Foreground(SolidColorBrush(ToUiColor(iconInk)));
        icon.HorizontalAlignment(Mux::HorizontalAlignment::Center);
        icon.VerticalAlignment(Mux::VerticalAlignment::Center);
        if (device.Kind == L"headset")
        {
            Mux::Media::TranslateTransform lift;
            lift.Y(-1.0);
            icon.RenderTransform(lift);
        }
        iconBadge.Children().Append(icon);

        // 名称可能超出列宽：Grid 负责裁剪，Canvas 让内容按自然宽度排版。
        // strip 里放两份相同文本，滚动到第二份时无缝接上。
        Controls::Grid nameHost;
        nameHost.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);
        nameHost.VerticalAlignment(Mux::VerticalAlignment::Center);
        nameHost.Height(20);

        Controls::Canvas nameCanvas;
        nameCanvas.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);
        nameCanvas.Height(20);

        Controls::StackPanel nameStrip;
        nameStrip.Orientation(Controls::Orientation::Horizontal);
        nameStrip.Spacing(32);
        nameStrip.VerticalAlignment(Mux::VerticalAlignment::Center);

        auto makeName = [&]()
        {
            Controls::TextBlock label;
            label.Text(winrt::hstring(device.Name));
            label.FontSize(compact ? 11.5 : 13.0);
            label.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
            label.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurface)));
            label.TextWrapping(Mux::TextWrapping::NoWrap);
            label.TextTrimming(Mux::TextTrimming::None);
            label.VerticalAlignment(Mux::VerticalAlignment::Center);
            return label;
        };

        Controls::TextBlock name = makeName();
        Controls::TextBlock nameCopy = makeName();
        nameCopy.Visibility(Mux::Visibility::Collapsed);

        nameStrip.Children().Append(name);
        nameStrip.Children().Append(nameCopy);
        Controls::Canvas::SetLeft(nameStrip, 0.0);
        Controls::Canvas::SetTop(nameStrip, 0.0);
        nameCanvas.Children().Append(nameStrip);
        nameHost.Children().Append(nameCanvas);
        Controls::Grid::SetColumn(nameHost, 1);

        auto nameHostRef = nameHost;
        auto nameStripRef = nameStrip;
        auto nameRef = name;
        auto nameCopyRef = nameCopy;
        nameHost.SizeChanged([this, nameHostRef, nameStripRef, nameRef, nameCopyRef](
            auto const&, auto const& args)
        {
            Mux::Media::RectangleGeometry clip;
            clip.Rect(winrt::Windows::Foundation::Rect{
                0.0f, 0.0f,
                static_cast<float>(args.NewSize().Width),
                static_cast<float>(args.NewSize().Height) });
            nameHostRef.Clip(clip);
            // 双列/全宽的可用宽度会随聚焦变形变化，每次都重新判断是否要滚动。
            StartNameMarquee(nameHostRef, nameStripRef, nameRef, nameCopyRef);
        });
        nameRef.SizeChanged([this, nameHostRef, nameStripRef, nameRef, nameCopyRef](
            auto const&, auto const&)
        {
            StartNameMarquee(nameHostRef, nameStripRef, nameRef, nameCopyRef);
        });

        // M3E 线性波浪进度：名称下方一条波浪线，和右侧电量环同色。
        Controls::Canvas waveHost;
        waveHost.Height(kLinearWaveHeight);
        waveHost.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);

        Shapes::Path waveTrack;
        waveTrack.Stroke(SolidColorBrush(ToUiColor(scheme.SecondaryContainer)));
        waveTrack.StrokeThickness(kLinearWaveTrackThickness);
        waveTrack.StrokeStartLineCap(PenLineCap::Round);
        waveTrack.StrokeEndLineCap(PenLineCap::Round);
        waveTrack.Opacity(0.55);

        Shapes::Path waveActive;
        waveActive.Stroke(MakeRingBrush(scheme, low));
        waveActive.StrokeThickness(kLinearWaveActiveThickness);
        waveActive.StrokeStartLineCap(PenLineCap::Round);
        waveActive.StrokeEndLineCap(PenLineCap::Round);

        waveHost.Children().Append(waveTrack);
        waveHost.Children().Append(waveActive);

        const double waveFraction = device.Percent >= 0
            ? static_cast<double>(device.Percent) / 100.0
            : 0.0;
        auto updateWave = [this, waveTrack, waveActive, waveFraction](double width)
        {
            // 双列胶囊的可用宽度很窄，波长缩短一些，波数更多；全宽保持原样。
            const double wavelength = width <= 160.0 ? 18.0 : 28.0;
            // 未充段保持直线，只让已充段呈波浪；中间留 6 DIP 空白。
            UpdateLinearWavePath(waveTrack, 1.0, width, kLinearWaveHeight,
                0.0, 0.0, LinearWaveTrackStart(waveFraction, width, 6.0), wavelength);
            UpdateLinearWavePath(waveActive, waveFraction, width, kLinearWaveHeight,
                kLinearWaveAmplitude, 0.0, 0.0, wavelength);
        };
        waveHost.SizeChanged([updateWave](auto const&, auto const& args)
        {
            updateWave(static_cast<double>(args.NewSize().Width));
        });

        Controls::StackPanel nameColumnHost;
        nameColumnHost.Spacing(2);
        nameColumnHost.VerticalAlignment(Mux::VerticalAlignment::Center);
        nameColumnHost.Children().Append(nameHost);
        nameColumnHost.Children().Append(waveHost);
        Controls::Grid::SetColumn(nameColumnHost, 1);

        Controls::TextBlock percentValue;
        percentValue.Text(winrt::hstring(device.Percent < 0
            ? L"--"
            : std::to_wstring(device.Percent)));
        percentValue.FontSize(compact ? 12.0 : 14.0);
        percentValue.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        percentValue.HorizontalAlignment(Mux::HorizontalAlignment::Center);
        percentValue.VerticalAlignment(Mux::VerticalAlignment::Center);
        percentValue.IsHitTestVisible(false);
        // 数字按字形盒居中，视觉基线偏低；只做渲染位移，不影响布局。
        {
            Mux::Media::TranslateTransform textShift;
            textShift.Y(0.5);
            percentValue.RenderTransform(textShift);
        }

        // 右侧改实色徽章：保留「电量指示」的形状（7 瓣花 / 正圆），
        // 只填充不描边；低电量走 error 容器色。
        const bool wavyFrame = IsWavyProgress();
        Material::Rgba badgeFill = low ? scheme.ErrorContainer : scheme.PrimaryContainer;
        Material::Rgba badgeInk = low ? scheme.OnErrorContainer : scheme.OnPrimaryContainer;
        percentValue.Foreground(SolidColorBrush(ToUiColor(badgeInk)));
        Controls::Grid percentFrame;
        percentFrame.Width(30);
        percentFrame.Height(30);
        percentFrame.IsHitTestVisible(false);
        Shapes::Path badge = CreateFilledBadgePath(
            wavyFrame ? 1.1 : 0.0, 30.0, SolidColorBrush(ToUiColor(badgeFill)));
        percentFrame.Children().Append(badge);
        percentFrame.Children().Append(percentValue);
        Controls::Grid::SetColumn(percentFrame, 2);

        if (device.Percent >= 0)
        {
            // 双列紧凑胶囊的波浪条太短，不加 stop dot；其余波浪条保留。
            m_waveAnimations.push_back(LinearWaveAnimation{
                waveHost, waveActive, waveTrack, percentValue, waveFraction, device.Percent });
        }
        if (MotionEnabled() &&
            std::find(m_bouncedDeviceIds.begin(), m_bouncedDeviceIds.end(), device.Id) !=
                m_bouncedDeviceIds.end())
        {
            auto valueBlock = percentValue;
            m_dispatcher.TryEnqueue([this, valueBlock] { AnimateValueBounce(valueBlock); });
        }

        Controls::FontIcon chevron;
        chevron.Glyph(L"");
        chevron.FontSize(10);
        chevron.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));
        chevron.VerticalAlignment(Mux::VerticalAlignment::Center);
        Controls::Grid::SetColumn(chevron, 3);

        content.Children().Append(iconBadge);
        content.Children().Append(nameColumnHost);
        content.Children().Append(percentFrame);
        // 紧凑胶囊宽度吃紧，箭头省掉；点击区域仍然是整块胶囊。
        if (!compact)
        {
            content.Children().Append(chevron);
        }

        Controls::Border stateLayer;
        stateLayer.CornerRadius(Mux::CornerRadius{ capsuleRadius, capsuleRadius, capsuleRadius, capsuleRadius });
        stateLayer.Background(SolidColorBrush(ToUiColor(scheme.Primary)));
        stateLayer.Opacity(0.0);
        stateLayer.IsHitTestVisible(false);

        auto animateLayer = [stateLayer](float target)
        {
            // 先把 XAML 值设好：即使合成器动画因为元素还没挂到视觉树上而丢失，
            // 第一次悬停也一定看得到高亮（之前要悬停第二次才亮的 bug 就在这里）。
            double from = stateLayer.Opacity();
            stateLayer.Opacity(target);
            try
            {
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(stateLayer);
                auto compositor = visual.Compositor();
                auto animation = compositor.CreateScalarKeyFrameAnimation();
                auto easing = compositor.CreateCubicBezierEasingFunction(
                    winrt::Windows::Foundation::Numerics::float2{ 0.2f, 0.0f },
                    winrt::Windows::Foundation::Numerics::float2{ 0.0f, 1.0f });
                animation.InsertKeyFrame(0.0f, static_cast<float>(from));
                animation.InsertKeyFrame(1.0f, target, easing);
                animation.Duration(std::chrono::milliseconds(140));
                visual.StartAnimation(L"Opacity", animation);
            }
            catch (...)
            {
            }
        };

        // 按压缩放回弹（设备面板本体也要有触感）。
        auto animateScale = [capsule](float target, int milliseconds)
        {
            try
            {
                using float2 = winrt::Windows::Foundation::Numerics::float2;
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(capsule);
                auto compositor = visual.Compositor();
                auto size = capsule.ActualSize();
                visual.CenterPoint(float3{ size.x / 2.0f, size.y / 2.0f, 0.0f });
                auto easing = compositor.CreateCubicBezierEasingFunction(
                    float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });
                auto current = visual.Scale();
                auto animation = compositor.CreateVector3KeyFrameAnimation();
                animation.InsertKeyFrame(0.0f, current);
                animation.InsertKeyFrame(1.0f, float3{ target, target, 1.0f }, easing);
                animation.Duration(std::chrono::milliseconds(milliseconds));
                visual.StartAnimation(L"Scale", animation);
            }
            catch (...)
            {
            }
        };

        capsule.PointerEntered([animateLayer](auto const&, auto const&)
        {
            animateLayer(0.08f);
        });
        capsule.PointerExited([animateLayer, animateScale](auto const&, auto const&)
        {
            animateLayer(0.0f);
            animateScale(1.0f, 200);
        });
        capsule.PointerPressed([this, animateLayer, animateScale](auto const&, auto const&)
        {
            DebugLog(L"capsule pointer pressed");
            animateLayer(0.12f);
            animateScale(0.96f, 90);
        });
        capsule.PointerReleased([animateLayer, animateScale](auto const&, auto const&)
        {
            animateLayer(0.08f);
            animateScale(1.0f, 200);
        });
        capsule.PointerCaptureLost([animateLayer, animateScale](auto const&, auto const&)
        {
            animateLayer(0.0f);
            animateScale(1.0f, 200);
        });

        std::wstring deviceId = device.Id;
        capsule.IsTapEnabled(true);
        capsule.Tapped([this, deviceId](auto const&, auto const&)
        {
            DebugLog(L"capsule tapped id=%s", deviceId.c_str());
            ShowDeviceDetail(deviceId);
        });

        Controls::Border contentHost;
        contentHost.Padding(Mux::Thickness{ capsulePaddingLeft, 0, capsulePaddingRight, 0 });
        contentHost.Child(content);

        Controls::Grid root;
        root.Children().Append(contentHost);
        root.Children().Append(stateLayer);
        capsule.Child(root);
        ApplyCardSurface(capsule, capsuleRadius);
        return capsule;
    }

    void MainWindow::ShowDeviceDetail(std::wstring const& deviceId)
    {
        // 胶囊和卡片根的 Tapped 会同时冒泡到同一个手势，重复进入会重建两次
        // 详情页并让环动画提前启动；同一设备已在详情页时直接忽略。
        if (m_detailOpen && m_currentPage == DetailPage() &&
            m_detailDeviceId == deviceId)
        {
            return;
        }
        DebugLog(L"show detail id=%s", deviceId.c_str());
        // 先把胶囊上的环收尾，避免动画中途切页后停在半截。
        FinishRingAnimation();
        m_detailDeviceId = deviceId;
        m_detailOpen = true;
        m_settingsOpen = false;
        m_detailLastDeviceId = deviceId;
        m_detailLastPercent = -1;
        m_detailLastStatus.clear();
        // 换设备时重置连接状态，避免用上一台的状态做一次假 morph。
        m_detailConnectedKnown = false;
        m_detailConnected = false;
        m_detailChipFill = Material::Rgba{};

        LARGE_INTEGER detailFreq{};
        LARGE_INTEGER detailStart{};
        QueryPerformanceFrequency(&detailFreq);
        QueryPerformanceCounter(&detailStart);
        RebuildDetailPage();
        UpdateDetailScrollMaxHeight();
        LARGE_INTEGER detailEnd{};
        QueryPerformanceCounter(&detailEnd);
        DebugLog(L"detail rebuild %.1fms",
            static_cast<double>(detailEnd.QuadPart - detailStart.QuadPart) * 1000.0 /
            static_cast<double>(detailFreq.QuadPart));

        NavigateToPage(DetailPage());

        // 详情页的大环也走一次增长动画。
        if (!m_ringAnimations.empty() || !m_waveAnimations.empty())
        {
            m_ringPlayedForThisOpen = true;
            PrepareRingAnimation();
            StartRingAnimation();
        }
    }

    void MainWindow::HideDeviceDetail()
    {
        m_detailOpen = false;
        m_detailLastPercent = -1;
        m_detailLastDeviceId.clear();
        m_detailLastStatus.clear();
        ResetElasticRow();
        ShowDevicePage();
    }

    int64_t MainWindow::NowMs()
    {
        return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    }

    std::wstring MainWindow::FormatDuration(double hours)
    {
        if (!std::isfinite(hours) || hours <= 0.0)
        {
            return L"—";
        }
        int minutes = static_cast<int>(std::lround(hours * 60.0));
        if (minutes < 30)
        {
            return L"不足 30 分钟";
        }
        if (minutes < 60)
        {
            return std::to_wstring(minutes) + L" 分钟";
        }
        int totalHours = minutes / 60;
        int restMinutes = minutes % 60;
        if (totalHours < 24)
        {
            std::wstring text = std::to_wstring(totalHours) + L" 小时";
            if (restMinutes >= 5)
            {
                text += L" " + std::to_wstring(restMinutes) + L" 分";
            }
            return text;
        }
        int days = totalHours / 24;
        int restHours = totalHours % 24;
        std::wstring text = std::to_wstring(days) + L" 天";
        if (restHours > 0)
        {
            text += L" " + std::to_wstring(restHours) + L" 小时";
        }
        return text;
    }

    std::wstring MainWindow::EstimateTextFor(Models::DeviceInfo const& device) const
    {
        auto stats = BatteryHistory::Instance().Stats(device.Id, device.Percent, NowMs());
        return stats.HasEstimate ? FormatDuration(stats.HoursLeft) : std::wstring{};
    }

    void MainWindow::ObserveHistory(Models::Snapshot const& snapshot)
    {
        int64_t now = NowMs();
        for (auto const& device : snapshot.Devices)
        {
            BatteryHistory::Instance().Observe(device, now);
        }
        if (!m_detailOpen || m_detailDeviceId.empty() || m_historyCanvas == nullptr)
        {
            return;
        }
        int64_t window = m_historyRange == L"week"
            ? 7 * 24 * 60 * 60 * 1000LL
            : 24 * 60 * 60 * 1000LL;
        auto points = BatteryHistory::Instance().Points(m_detailDeviceId, now, window);
        int64_t newest = points.empty() ? -1 : points.back().TimeMs;
        if (newest != m_historyLastRedrawPoint || points.size() != m_historyLastRedrawCount)
        {
            RefreshHistoryChart();
        }
    }

    void MainWindow::EvaluateNotifications(Models::Snapshot const& snapshot)
    {
        if (snapshot.Complete)
        {
            // 设备彻底消失（拔掉/关掉）后清掉充电边沿，重新插上还能再提醒。
            std::unordered_set<std::wstring> ids;
            for (auto const& device : snapshot.Devices)
            {
                if (!device.Id.empty())
                {
                    ids.insert(device.Id);
                }
            }
            NotificationService::Instance().RetainDevices(ids);
        }
        auto const& settings = SettingsStore::Instance().Get();
        int64_t now = NowMs();
        for (auto const& device : snapshot.Devices)
        {
            int threshold = BatteryHistory::Instance().DeviceThreshold(device.Id);
            if (threshold == 0)
            {
                threshold = settings.NotifyThreshold;
            }
            auto stats = BatteryHistory::Instance().Stats(device.Id, device.Percent, now);
            std::wstring estimate = stats.HasEstimate ? FormatDuration(stats.HoursLeft) : L"";
            NotificationService::Instance().Evaluate(device, threshold, settings.NotifyLowEnabled,
                settings.NotifyCharging, settings.NotifyCharged, estimate);
        }
    }

    std::shared_ptr<MainWindow::SegmentState> MainWindow::BuildSegmentControl(
        std::vector<std::wstring> const& labels, int selected,
        double buttonWidth, double buttonHeight, double fontSize,
        std::function<void(int)> onSelect)
    {
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);
        auto state = std::make_shared<SegmentState>();
        state->SlotWidth = buttonWidth;
        state->Selected = selected;

        // 外层整条胶囊 = 轨道；边距只由 Padding=3 控制，指示器贴住槽位。
        Controls::Border track;
        track.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHighest)));
        double outerRadius = (buttonHeight + 6.0) / 2.0;
        // 选中框必须始终是全胶囊：圆角 = 槽高/2；拉伸形变只改宽度，
        // 不再降低圆角，避免移动中变成圆角矩形。
        double innerRadius = buttonHeight / 2.0;
        track.CornerRadius(Mux::CornerRadius{
            static_cast<float>(outerRadius), static_cast<float>(outerRadius),
            static_cast<float>(outerRadius), static_cast<float>(outerRadius) });
        track.Padding(Mux::Thickness{ 3, 3, 3, 3 });
        track.VerticalAlignment(Mux::VerticalAlignment::Center);

        Controls::Grid host;
        for (size_t index = 0; index < labels.size(); ++index)
        {
            Controls::ColumnDefinition column;
            column.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
            host.ColumnDefinitions().Append(column);
        }

        Controls::Border pill;
        pill.Width(buttonWidth);
        pill.Height(buttonHeight);
        pill.HorizontalAlignment(Mux::HorizontalAlignment::Left);
        pill.VerticalAlignment(Mux::VerticalAlignment::Center);
        pill.CornerRadius(Mux::CornerRadius{
            static_cast<float>(innerRadius), static_cast<float>(innerRadius),
            static_cast<float>(innerRadius), static_cast<float>(innerRadius) });
        pill.Background(SolidColorBrush(ToUiColor(scheme.PrimaryContainer)));
        pill.IsHitTestVisible(false);
        Mux::Media::TranslateTransform offset;
        pill.RenderTransform(offset);
        Controls::Grid::SetColumn(pill, 0);
        Controls::Grid::SetColumnSpan(pill, static_cast<int>(labels.size()));
        host.Children().Append(pill);

        for (size_t index = 0; index < labels.size(); ++index)
        {
            Controls::Button button;
            // MfChipStyle 自带 hover 8% / pressed 12% state layer；
            // 选中底色只由指示器绘制，按钮本体必须保持透明。
            button.Style(GetStyle(L"MfChipStyle"));
            button.Background(SolidColorBrush(ToUiColor(Material::Rgba{ 0, 0, 0, 0 })));
            button.BorderThickness(Mux::Thickness{ 0 });
            button.Width(buttonWidth);
            button.Height(buttonHeight);
            button.MinWidth(0);
            button.MinHeight(0);
            button.Padding(Mux::Thickness{ 0 });
            button.CornerRadius(Mux::CornerRadius{
                static_cast<float>(innerRadius), static_cast<float>(innerRadius),
                static_cast<float>(innerRadius), static_cast<float>(innerRadius) });
            button.HorizontalContentAlignment(Mux::HorizontalAlignment::Center);
            button.VerticalContentAlignment(Mux::VerticalAlignment::Center);
            Controls::TextBlock label;
            label.Text(winrt::hstring(labels[index]));
            label.FontSize(fontSize);
            label.HorizontalAlignment(Mux::HorizontalAlignment::Center);
            label.VerticalAlignment(Mux::VerticalAlignment::Center);
            button.Content(label);
            Controls::Grid::SetColumn(button, static_cast<int>(index));
            host.Children().Append(button);
            state->Buttons.push_back(button);
            state->Labels.push_back(label);

            int target = static_cast<int>(index);
            std::weak_ptr<SegmentState> weak = state;
            button.Click([weak, target, onSelect](auto const&, auto const&)
            {
                if (weak.lock() != nullptr)
                {
                    onSelect(target);
                }
            });
        }

        track.Child(host);
        state->Track = track;
        state->Host = host;
        state->Pill = pill;
        state->Offset = offset;
        m_segments.push_back(state);
        SelectSegment(state, selected, false);
        return state;
    }

    void MainWindow::SelectSegment(std::shared_ptr<SegmentState> const& state,
        int index, bool animate)
    {
        if (state == nullptr || index < 0 ||
            index >= static_cast<int>(state->Buttons.size()))
        {
            return;
        }
        state->Selected = index;
        auto const& scheme = Material::Current(IsDarkTheme());
        for (size_t i = 0; i < state->Labels.size(); ++i)
        {
            state->Labels[i].Foreground(SolidColorBrush(ToUiColor(
                static_cast<int>(i) == index ? scheme.OnPrimaryContainer
                                             : scheme.OnSurfaceVariant)));
        }
        PlaceSegmentIndicator(*state, animate);
    }

    void MainWindow::PlaceSegmentIndicator(SegmentState& state, bool animate)
    {
        if (state.Selected < 0 || state.SlotWidth <= 0.0 || state.Pill == nullptr)
        {
            return;
        }
        state.Pill.Width(state.SlotWidth);
        double target = static_cast<double>(state.Selected) * state.SlotWidth;
        state.TargetX = target;
        if (!state.Placed || !animate || !MotionEnabled())
        {
            state.Offset.X(target);
            state.X = target;
            state.Velocity = 0.0;
            state.Placed = true;
            state.Pill.Width(state.SlotWidth);
            double restRadius = std::max(0.0, state.Pill.Height() / 2.0);
            state.Pill.CornerRadius(Mux::CornerRadius{
                static_cast<float>(restRadius), static_cast<float>(restRadius),
                static_cast<float>(restRadius), static_cast<float>(restRadius) });
            return;
        }
        // X 与速度保持连续；拉伸形变由 Tick 根据当前速度重算，快速连点不会跳回起点。
        StartSegmentRendering();
    }

    void MainWindow::StartSegmentRendering()
    {
        if (m_segmentRenderingHooked)
        {
            return;
        }
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency))
        {
            m_segmentQpcFreq = frequency;
        }
        QueryPerformanceCounter(&m_segmentLastQpc);
        m_segmentAccum = 0.0;
        m_segmentRenderingToken = Mux::Media::CompositionTarget::Rendering(
            [this](auto const&, auto const&) { TickSegmentRendering(); });
        m_segmentRenderingHooked = true;
    }

    void MainWindow::StopSegmentRendering()
    {
        if (!m_segmentRenderingHooked)
        {
            return;
        }
        try
        {
            Mux::Media::CompositionTarget::Rendering(m_segmentRenderingToken);
        }
        catch (...)
        {
        }
        m_segmentRenderingHooked = false;
    }

    void MainWindow::TickSegmentRendering()
    {
        if (!m_segmentRenderingHooked)
        {
            return;
        }
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        double dt = static_cast<double>(nowQpc.QuadPart - m_segmentLastQpc.QuadPart) /
            static_cast<double>(m_segmentQpcFreq.QuadPart);
        m_segmentLastQpc = nowQpc;
        if (dt <= 0.0)
        {
            return;
        }
        dt = std::min(dt, 0.05);
        m_segmentAccum += dt;

        constexpr double step = 1.0 / 240.0;
        constexpr double stiffness = 520.0;
        constexpr double dampingRatio = 0.62;
        const double damping = 2.0 * dampingRatio * std::sqrt(stiffness);

        bool moving = false;
        for (auto& weak : m_segments)
        {
            auto state = weak;
            if (state == nullptr || !state->Placed)
            {
                continue;
            }
            double local = m_segmentAccum;
            while (local >= step)
            {
                local -= step;
                double accel = -stiffness * (state->X - state->TargetX) -
                    damping * state->Velocity;
                state->Velocity += accel * step;
                state->X += state->Velocity * step;
            }
            // 速度驱动拉伸：移动中指示器向两侧拉长，但始终保持全胶囊；
            // 速度归零后精确回到槽宽。形变只来自宽度，不降低圆角。
            constexpr double maxStretch = 10.0;
            double stretch = std::min(maxStretch, std::abs(state->Velocity) * 0.018);
            double restRadius = std::max(0.0, state->Pill.Height() / 2.0);
            if (std::abs(state->Velocity) > 0.5 ||
                std::abs(state->X - state->TargetX) > 0.05)
            {
                moving = true;
                state->Pill.Width(state->SlotWidth + stretch);
                state->Offset.X(state->X - stretch * 0.5);
                state->Pill.CornerRadius(Mux::CornerRadius{
                    static_cast<float>(restRadius), static_cast<float>(restRadius),
                    static_cast<float>(restRadius), static_cast<float>(restRadius) });
            }
            else
            {
                state->X = state->TargetX;
                state->Velocity = 0.0;
                state->Pill.Width(state->SlotWidth);
                state->Offset.X(state->TargetX);
                state->Pill.CornerRadius(Mux::CornerRadius{
                    static_cast<float>(restRadius), static_cast<float>(restRadius),
                    static_cast<float>(restRadius), static_cast<float>(restRadius) });
            }
        }
        m_segmentAccum = std::fmod(m_segmentAccum, step);
        if (!moving)
        {
            StopSegmentRendering();
        }
    }

    void MainWindow::ResetSegments()
    {
        StopSegmentRendering();
        m_segments.clear();
        m_historySegment.reset();
        m_alertSegment.reset();
        m_segmentAccum = 0.0;
    }

    void MainWindow::BuildHistoryCard(Controls::StackPanel const& content,
        Models::DeviceInfo const& device)
    {
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);

        m_historyEstimateValue = nullptr;
        m_historyRateValue = nullptr;
        m_historyChargedValue = nullptr;

        Controls::Border card;
        card.Style(GetStyle(L"MfCardStyle"));
        card.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHigh)));
        card.CornerRadius(Mux::CornerRadius{ 16, 16, 16, 16 });
        ApplyCardSurface(card, 16.0);

        Controls::StackPanel panel;
        panel.Spacing(10);

        Controls::Grid header;
        Controls::ColumnDefinition titleColumn;
        titleColumn.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
        Controls::ColumnDefinition rangeColumn;
        rangeColumn.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
        header.ColumnDefinitions().Append(titleColumn);
        header.ColumnDefinitions().Append(rangeColumn);

        Controls::TextBlock title;
        title.Text(L"电量历史");
        title.FontSize(14);
        title.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        title.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurface)));
        title.VerticalAlignment(Mux::VerticalAlignment::Center);
        header.Children().Append(title);

        m_historySegment = BuildSegmentControl({ L"24 小时", L"7 天" },
            m_historyRange == L"week" ? 1 : 0, 62.0, 30.0, 12.0,
            [this](int index) { SetHistoryRange(index == 1 ? L"week" : L"day"); });
        Controls::Grid::SetColumn(m_historySegment->Track, 1);
        header.Children().Append(m_historySegment->Track);
        panel.Children().Append(header);

        Controls::Grid chartHost;
        chartHost.Height(148);
        Controls::Canvas canvas;
        canvas.Height(148);
        canvas.HorizontalAlignment(Mux::HorizontalAlignment::Stretch);
        // 透明背景才能接收 PointerMoved；纯 null 背景的 Canvas 不参与命中测试。
        // alpha=1 而不是 0：完全透明的画刷在部分合成路径下仍不参与命中测试。
        canvas.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(1, 0, 0, 0)));
        m_historyCanvas = canvas;
        m_historyChartDeviceId = device.Id;
        m_historyLastRedrawPoint = -1;
        m_historyLastRedrawCount = 0;
        m_historyApplyHover = nullptr;
        m_historyClearHover = nullptr;
        m_historyHoverActive = false;
        // 指针处理器只注册一次；图表重建只替换悬停回调，避免处理器随重叠加。
        canvas.PointerMoved([this](auto const&, Mux::Input::PointerRoutedEventArgs const& args)
        {
            if (m_historyCanvas == nullptr || !m_historyApplyHover)
            {
                return;
            }
            auto position = args.GetCurrentPoint(m_historyCanvas).Position();
            m_historyHoverActive = true;
            m_historyHoverX = position.X;
            m_historyApplyHover(position.X);
        });
        canvas.PointerExited([this](auto const&, auto const&)
        {
            m_historyHoverActive = false;
            if (m_historyClearHover != nullptr)
            {
                m_historyClearHover();
            }
        });
        chartHost.Children().Append(canvas);

        Controls::TextBlock empty;
        empty.Text(L"正在积累数据");
        empty.FontSize(12);
        empty.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));
        empty.HorizontalAlignment(Mux::HorizontalAlignment::Center);
        empty.VerticalAlignment(Mux::VerticalAlignment::Center);
        empty.IsHitTestVisible(false);
        m_historyEmptyText = empty;
        chartHost.Children().Append(empty);
        panel.Children().Append(chartHost);

        Controls::Grid stats;
        stats.ColumnSpacing(8);
        for (int index = 0; index < 3; ++index)
        {
            Controls::ColumnDefinition column;
            column.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
            stats.ColumnDefinitions().Append(column);
        }
        auto addStat = [&](int column, std::wstring const& label, Controls::TextBlock& value)
        {
            if (value == nullptr)
            {
                value = Controls::TextBlock();
            }
            Controls::StackPanel block;
            block.Spacing(2);
            block.VerticalAlignment(Mux::VerticalAlignment::Center);
            Controls::TextBlock caption;
            caption.Text(winrt::hstring(label));
            caption.FontSize(11);
            caption.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));
            block.Children().Append(caption);
            value.FontSize(13);
            value.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
            value.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurface)));
            value.Text(L"—");
            block.Children().Append(value);
            Controls::Grid::SetColumn(block, column);
            stats.Children().Append(block);
        };
        addStat(0, L"预计可用", m_historyEstimateValue);
        addStat(1, L"耗电速度", m_historyRateValue);
        addStat(2, L"上次充电", m_historyChargedValue);
        panel.Children().Append(stats);

        card.Child(panel);
        content.Children().Append(card);

        canvas.SizeChanged([this](auto const&, auto const&)
        {
            RefreshHistoryChart();
        });
        RefreshHistoryChart();
    }

    void MainWindow::BuildAlertCard(Controls::StackPanel const& content,
        Models::DeviceInfo const& device)
    {
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);

        Controls::Border card;
        card.Style(GetStyle(L"MfCardStyle"));
        card.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHigh)));
        card.CornerRadius(Mux::CornerRadius{ 16, 16, 16, 16 });
        ApplyCardSurface(card, 16.0);

        Controls::StackPanel panel;
        panel.Spacing(10);

        Controls::TextBlock title;
        title.Text(L"提醒");
        title.FontSize(14);
        title.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        title.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurface)));
        panel.Children().Append(title);

        Controls::Grid row;
        Controls::ColumnDefinition labelColumn;
        labelColumn.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
        Controls::ColumnDefinition actionsColumn;
        actionsColumn.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
        row.ColumnDefinitions().Append(labelColumn);
        row.ColumnDefinitions().Append(actionsColumn);

        Controls::StackPanel labelBlock;
        labelBlock.Spacing(2);
        labelBlock.VerticalAlignment(Mux::VerticalAlignment::Center);
        Controls::TextBlock label;
        label.Text(L"低电量阈值");
        label.FontSize(13);
        label.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        label.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurface)));
        labelBlock.Children().Append(label);
        m_detailAlertHint = Controls::TextBlock();
        m_detailAlertHint.FontSize(12);
        m_detailAlertHint.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));
        labelBlock.Children().Append(m_detailAlertHint);
        row.Children().Append(labelBlock);

        int customThreshold = BatteryHistory::Instance().DeviceThreshold(m_detailDeviceId);
        m_alertSegment = BuildSegmentControl({ L"跟随设置", L"自定义" },
            customThreshold == 0 ? 0 : 1, 68.0, 30.0, 11.0,
            [this](int index)
            {
                if (index == 0)
                {
                    BatteryHistory::Instance().SetDeviceThreshold(m_detailDeviceId, 0);
                }
                else if (BatteryHistory::Instance().DeviceThreshold(m_detailDeviceId) == 0)
                {
                    int fallback = std::clamp(
                        SettingsStore::Instance().Get().NotifyThreshold, 5, 50);
                    BatteryHistory::Instance().SetDeviceThreshold(m_detailDeviceId, fallback);
                }
                UpdateAlertCardVisuals();
            });
        Controls::Grid::SetColumn(m_alertSegment->Track, 1);
        row.Children().Append(m_alertSegment->Track);
        panel.Children().Append(row);

        m_detailAlertStepper = Controls::Grid();
        m_detailAlertStepper.ColumnSpacing(10);
        Controls::ColumnDefinition stepColumn;
        stepColumn.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
        Controls::ColumnDefinition hintColumn;
        hintColumn.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
        m_detailAlertStepper.ColumnDefinitions().Append(stepColumn);
        m_detailAlertStepper.ColumnDefinitions().Append(hintColumn);

        // 步进器合成一条 M3E 胶囊轨道：减少 / 数值 / 增加共享同一块容器。
        Controls::Border stepTrack;
        stepTrack.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHighest)));
        stepTrack.CornerRadius(Mux::CornerRadius{ 18, 18, 18, 18 });
        stepTrack.Padding(Mux::Thickness{ 3, 3, 3, 3 });
        stepTrack.VerticalAlignment(Mux::VerticalAlignment::Center);

        Controls::StackPanel stepRow;
        stepRow.Orientation(Controls::Orientation::Horizontal);
        stepRow.Spacing(2);

        auto makeStepButton = [&](std::wstring const& text)
        {
            Controls::Button button;
            button.Style(GetStyle(L"MfChipStyle"));
            button.Background(SolidColorBrush(ToUiColor(Material::Rgba{ 0, 0, 0, 0 })));
            button.BorderThickness(Mux::Thickness{ 0 });
            button.Width(30);
            button.Height(30);
            button.MinWidth(0);
            button.MinHeight(0);
            button.Padding(Mux::Thickness{ 0 });
            button.CornerRadius(Mux::CornerRadius{ 15, 15, 15, 15 });
            button.HorizontalContentAlignment(Mux::HorizontalAlignment::Center);
            button.VerticalContentAlignment(Mux::VerticalAlignment::Center);
            Controls::TextBlock label;
            label.Text(winrt::hstring(text));
            label.FontSize(16);
            label.HorizontalAlignment(Mux::HorizontalAlignment::Center);
            label.VerticalAlignment(Mux::VerticalAlignment::Center);
            button.Content(label);
            return button;
        };
        auto minus = makeStepButton(L"−");
        auto plus = makeStepButton(L"+");
        stepRow.Children().Append(minus);

        Controls::Border valueChip;
        valueChip.Width(46);
        valueChip.Height(30);
        valueChip.CornerRadius(Mux::CornerRadius{ 15, 15, 15, 15 });
        valueChip.Background(SolidColorBrush(ToUiColor(scheme.PrimaryContainer)));
        m_detailAlertValueChip = valueChip;
        m_detailAlertValue = Controls::TextBlock();
        m_detailAlertValue.FontSize(13);
        m_detailAlertValue.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        m_detailAlertValue.Foreground(SolidColorBrush(ToUiColor(scheme.OnPrimaryContainer)));
        m_detailAlertValue.HorizontalAlignment(Mux::HorizontalAlignment::Center);
        m_detailAlertValue.VerticalAlignment(Mux::VerticalAlignment::Center);
        valueChip.Child(m_detailAlertValue);
        stepRow.Children().Append(valueChip);
        stepRow.Children().Append(plus);
        stepTrack.Child(stepRow);
        Controls::Grid::SetColumn(stepTrack, 0);
        m_detailAlertStepper.Children().Append(stepTrack);

        Controls::TextBlock hint;
        hint.Text(L"低于该值提醒 · 5–50");
        hint.FontSize(11);
        hint.VerticalAlignment(Mux::VerticalAlignment::Center);
        hint.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));
        Controls::Grid::SetColumn(hint, 1);
        m_detailAlertStepper.Children().Append(hint);
        panel.Children().Append(m_detailAlertStepper);

        AttachOptionFeedback(minus);
        AttachOptionFeedback(plus);
        minus.Click([this](auto const&, auto const&) { AdjustDeviceAlertThreshold(-5); });
        plus.Click([this](auto const&, auto const&) { AdjustDeviceAlertThreshold(5); });

        card.Child(panel);
        content.Children().Append(card);
        UpdateAlertCardVisuals();
    }

    void MainWindow::UpdateAlertCardVisuals()
    {
        if (m_detailAlertHint == nullptr || m_alertSegment == nullptr ||
            m_detailAlertStepper == nullptr || m_detailAlertValue == nullptr)
        {
            return;
        }
        int custom = BatteryHistory::Instance().DeviceThreshold(m_detailDeviceId);
        bool follow = custom == 0;
        int shown = follow ? SettingsStore::Instance().Get().NotifyThreshold : custom;
        SelectSegment(m_alertSegment, follow ? 0 : 1, true);
        m_detailAlertHint.Text(winrt::hstring(follow
            ? L"跟随设置（" + std::to_wstring(shown) + L"）"
            : L"仅此设备"));
        m_detailAlertValue.Text(winrt::hstring(std::to_wstring(shown)));
        m_detailAlertStepper.Visibility(follow ? Mux::Visibility::Collapsed : Mux::Visibility::Visible);
    }

    void MainWindow::AnimateAlertValue(int value, int direction)
    {
        if (m_detailAlertValue == nullptr || m_detailAlertValueChip == nullptr)
        {
            return;
        }
        if (!MotionEnabled() || direction == 0)
        {
            return;
        }
        auto block = m_detailAlertValue;
        auto chip = m_detailAlertValueChip;
        m_dispatcher.TryEnqueue([block, chip, direction]
        {
            try
            {
                using float2 = winrt::Windows::Foundation::Numerics::float2;
                using float3 = winrt::Windows::Foundation::Numerics::float3;
                auto compositor = Mux::Hosting::ElementCompositionPreview::GetElementVisual(block)
                    .Compositor();
                auto easing = compositor.CreateCubicBezierEasingFunction(
                    float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });

                // 数字沿 +/− 方向滚入：先停掉上一轮，取回布局位置作为终点，
                // 起点直接写进关键帧，快速连点也不会留下永久偏移。
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(block);
                visual.StopAnimation(L"Offset");
                visual.StopAnimation(L"Opacity");
                auto baseOffset = visual.Offset();
                auto offset = compositor.CreateVector3KeyFrameAnimation();
                offset.InsertKeyFrame(0.0f, float3{
                    baseOffset.x, baseOffset.y + static_cast<float>(direction) * 6.0f,
                    baseOffset.z });
                offset.InsertKeyFrame(1.0f, baseOffset, easing);
                offset.Duration(std::chrono::milliseconds(160));
                visual.StartAnimation(L"Offset", offset);

                auto fade = compositor.CreateScalarKeyFrameAnimation();
                fade.InsertKeyFrame(0.0f, 0.35f);
                fade.InsertKeyFrame(1.0f, 1.0f, easing);
                fade.Duration(std::chrono::milliseconds(160));
                visual.StartAnimation(L"Opacity", fade);

                auto chipVisual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(chip);
                chipVisual.StopAnimation(L"Scale");
                auto size = chip.ActualSize();
                chipVisual.CenterPoint(float3{
                    size.x > 1.0f ? size.x / 2.0f : 23.0f,
                    size.y > 1.0f ? size.y / 2.0f : 15.0f, 0.0f });
                auto pulse = compositor.CreateVector3KeyFrameAnimation();
                auto pulseEasing = compositor.CreateCubicBezierEasingFunction(
                    float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });
                pulse.InsertKeyFrame(0.0f, float3{ 1.0f, 1.0f, 1.0f });
                pulse.InsertKeyFrame(0.45f, float3{ 1.06f, 0.94f, 1.0f }, pulseEasing);
                pulse.InsertKeyFrame(1.0f, float3{ 1.0f, 1.0f, 1.0f }, pulseEasing);
                pulse.Duration(std::chrono::milliseconds(200));
                chipVisual.StartAnimation(L"Scale", pulse);
            }
            catch (...)
            {
            }
        });
    }

    void MainWindow::AdjustDeviceAlertThreshold(int delta)
    {
        int current = BatteryHistory::Instance().DeviceThreshold(m_detailDeviceId);
        if (current == 0)
        {
            current = std::clamp(SettingsStore::Instance().Get().NotifyThreshold, 5, 50);
        }
        int next = std::clamp(current + delta, 5, 50);
        if (next == current)
        {
            return;
        }
        BatteryHistory::Instance().SetDeviceThreshold(m_detailDeviceId, next);
        UpdateAlertCardVisuals();
        AnimateAlertValue(next, delta > 0 ? 1 : -1);
    }

    void MainWindow::SetHistoryRange(std::wstring const& range)
    {
        if (m_historyRange == range)
        {
            return;
        }
        m_historyRange = range;
        UpdateHistoryRangeButtons();
        m_historyLastRedrawPoint = -1;
        m_historyLastRedrawCount = 0;
        RefreshHistoryChart();
    }

    void MainWindow::UpdateHistoryRangeButtons()
    {
        SelectSegment(m_historySegment, m_historyRange == L"week" ? 1 : 0, true);
    }

    void MainWindow::RefreshHistoryChart()
    {
        if (m_historyCanvas == nullptr || m_historyChartDeviceId.empty())
        {
            return;
        }
        Models::DeviceInfo const* device = nullptr;
        for (auto const& candidate : m_snapshot.Devices)
        {
            if (candidate.Id == m_detailDeviceId)
            {
                device = &candidate;
                break;
            }
        }
        if (device == nullptr)
        {
            return;
        }

        int64_t now = NowMs();
        int64_t window = m_historyRange == L"week"
            ? 7 * 24 * 60 * 60 * 1000LL
            : 24 * 60 * 60 * 1000LL;
        auto points = BatteryHistory::Instance().Points(m_historyChartDeviceId, now, window);
        int64_t from = now - window;
        points.erase(std::remove_if(points.begin(), points.end(),
            [from](BatteryPoint const& point) { return point.TimeMs < from; }), points.end());
        // 24 小时 / 7 天是上限，不是必须铺满：历史还不满整个窗口时按真实数据区间
        // 自适应，曲线铺满画布，避免左侧一大片空白被误认为“没有历史”。
        constexpr int64_t kMinSpanMs = 60 * 60 * 1000LL;
        if (!points.empty() && points.front().TimeMs > from)
        {
            from = points.front().TimeMs;
        }
        if (now - from < kMinSpanMs)
        {
            from = now - kMinSpanMs;
        }
        int64_t span = std::max<int64_t>(1, now - from);

        auto stats = BatteryHistory::Instance().Stats(m_historyChartDeviceId, device->Percent, now);
        bool charging = device->ChargingKnown && device->Charging;
        if (m_historyEstimateValue != nullptr)
        {
            m_historyEstimateValue.Text(winrt::hstring(
                !device->Online ? L"—"
                : charging ? L"充电中"
                : stats.HasEstimate ? L"约 " + FormatDuration(stats.HoursLeft)
                : L"学习中"));
        }
        if (m_historyRateValue != nullptr)
        {
            if (!stats.HasRate)
            {
                m_historyRateValue.Text(L"学习中");
            }
            else
            {
                wchar_t buffer[32]{};
                double daily = stats.RatePerHour * 24.0;
                if (daily >= 100.0)
                {
                    swprintf_s(buffer, L"每小时 %.1f", stats.RatePerHour);
                }
                else
                {
                    swprintf_s(buffer, L"每天 %.1f", daily);
                }
                m_historyRateValue.Text(winrt::hstring(buffer));
            }
        }
        if (m_historyChargedValue != nullptr)
        {
            if (!stats.HasLastCharged)
            {
                m_historyChargedValue.Text(L"—");
            }
            else
            {
                double hours = static_cast<double>(now - stats.LastChargedMs) / 3600000.0;
                if (hours < 1.0)
                {
                    m_historyChargedValue.Text(L"刚刚");
                }
                else if (hours < 24.0)
                {
                    m_historyChargedValue.Text(std::to_wstring(static_cast<int>(std::lround(hours))) + L" 小时前");
                }
                else
                {
                    m_historyChargedValue.Text(std::to_wstring(static_cast<int>(hours / 24.0)) + L" 天前");
                }
            }
        }

        m_historyLastRedrawPoint = points.empty() ? -1 : points.back().TimeMs;
        m_historyLastRedrawCount = points.size();
        m_historyCanvas.Children().Clear();
        m_historyApplyHover = nullptr;
        m_historyClearHover = nullptr;
        bool enough = points.size() >= 2;
        if (m_historyEmptyText != nullptr)
        {
            m_historyEmptyText.Visibility(enough ? Mux::Visibility::Collapsed : Mux::Visibility::Visible);
        }
        m_historyCanvas.Visibility(enough ? Mux::Visibility::Visible : Mux::Visibility::Collapsed);
        if (!enough)
        {
            m_historyHoverActive = false;
            return;
        }

        double width = m_historyCanvas.ActualWidth();
        if (width < 40.0)
        {
            width = 268.0;
        }
        const double height = 148.0;
        const double left = 30.0;
        const double right = 8.0;
        const double top = 8.0;
        const double bottom = 22.0;
        double plotW = std::max(60.0, width - left - right);
        double plotH = height - top - bottom;
        auto xOf = [&](int64_t stamp)
        {
            return left + (static_cast<double>(stamp - from) / static_cast<double>(span)) * plotW;
        };
        auto yOfValue = [top, plotH](double percent)
        {
            double value = std::clamp(percent, 0.0, 100.0);
            return top + (1.0 - value / 100.0) * plotH;
        };
        auto yOf = [&](int percent) { return yOfValue(static_cast<double>(percent)); };

        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);
        auto gridBrush = SolidColorBrush(ToUiColor(scheme.OutlineVariant));
        auto faintBrush = SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant));

        for (int level : { 0, 50, 100 })
        {
            Shapes::Line grid;
            grid.X1(left);
            grid.X2(left + plotW);
            grid.Y1(yOf(level));
            grid.Y2(yOf(level));
            grid.Stroke(gridBrush);
            grid.StrokeThickness(1);
            grid.Opacity(0.55);
            Controls::Canvas::SetZIndex(grid, 1);
            m_historyCanvas.Children().Append(grid);

            Controls::TextBlock label;
            label.Text(winrt::hstring(std::to_wstring(level)));
            label.FontSize(10);
            Controls::Canvas::SetZIndex(label, 10);
            label.Width(24);
            label.TextAlignment(Mux::TextAlignment::Right);
            label.Foreground(faintBrush);
            Controls::Canvas::SetLeft(label, 0);
            Controls::Canvas::SetTop(label, yOf(level) - 7);
            m_historyCanvas.Children().Append(label);
        }

        // 540 宽面板里 8 个日期标签会互相压住；周视图同样用 4 个刻度。
        int tickCount = 4;
        for (int index = 0; index <= tickCount; ++index)
        {
            int64_t stamp = from + (span * index) / tickCount;
            std::wstring text;
            if (index == tickCount)
            {
                text = L"现在";
            }
            else
            {
                std::time_t seconds = static_cast<std::time_t>(stamp / 1000);
                std::tm local{};
                localtime_s(&local, &seconds);
                wchar_t buffer[32]{};
                if (m_historyRange == L"week" && span > 36 * 60 * 60 * 1000LL)
                {
                    swprintf_s(buffer, L"%d/%d", local.tm_mon + 1, local.tm_mday);
                }
                else
                {
                    swprintf_s(buffer, L"%02d:%02d", local.tm_hour, local.tm_min);
                }
                text = buffer;
            }
            Controls::TextBlock label;
            label.Text(winrt::hstring(text));
            label.FontSize(10);
            Controls::Canvas::SetZIndex(label, 10);
            label.Width(56);
            label.TextAlignment(Mux::TextAlignment::Center);
            label.Foreground(faintBrush);
            double x = left + (plotW * index) / tickCount;
            Controls::Canvas::SetLeft(label, std::clamp(x - 28.0, 0.0, std::max(0.0, width - 56.0)));
            Controls::Canvas::SetTop(label, height - 16.0);
            m_historyCanvas.Children().Append(label);
        }

        for (size_t index = 0; index < points.size();)
        {
            if (!points[index].Charging)
            {
                ++index;
                continue;
            }
            size_t end = index;
            while (end + 1 < points.size() && points[end + 1].Charging)
            {
                ++end;
            }
            double x1 = xOf(points[index].TimeMs);
            double x2 = xOf(points[end].TimeMs);
            Controls::Border band;
            band.Width(std::max(2.0, x2 - x1));
            band.Height(plotH);
            band.CornerRadius(Mux::CornerRadius{ 4, 4, 4, 4 });
            band.Background(SolidColorBrush(ToUiColor(scheme.SecondaryContainer)));
            band.Opacity(0.38);
            band.IsHitTestVisible(false);
            Controls::Canvas::SetLeft(band, x1);
            Controls::Canvas::SetTop(band, top);
            m_historyCanvas.Children().Append(band);
            index = end + 1;
        }

        // 单调三次插值：相邻采样点之间平滑过渡，但保持局部单调、不过冲，
        // 既能去掉逐点折线的“一格一格”，也不会把充电跳变画成假峰值。
        auto xAt = [&](double stampMs)
        {
            return left + ((stampMs - static_cast<double>(from)) /
                static_cast<double>(span)) * plotW;
        };
        auto lineGeometry = [&](bool closed)
        {
            size_t count = points.size();
            std::vector<double> xs(count);
            std::vector<double> ys(count);
            for (size_t index = 0; index < count; ++index)
            {
                xs[index] = static_cast<double>(points[index].TimeMs);
                ys[index] = static_cast<double>(points[index].Percent);
            }
            std::vector<double> delta(count > 1 ? count - 1 : 0, 0.0);
            std::vector<double> slope(count, 0.0);
            for (size_t index = 0; index + 1 < count; ++index)
            {
                double dx = std::max(1.0, xs[index + 1] - xs[index]);
                delta[index] = (ys[index + 1] - ys[index]) / dx;
            }
            if (count == 2)
            {
                slope[0] = slope[1] = delta[0];
            }
            else if (count > 2)
            {
                slope[0] = delta[0];
                slope[count - 1] = delta[count - 2];
                for (size_t index = 1; index + 1 < count; ++index)
                {
                    slope[index] = (delta[index - 1] + delta[index]) * 0.5;
                }
                // Fritsch–Carlson 限幅，避免插值越过数据点。
                for (size_t index = 0; index + 1 < count; ++index)
                {
                    if (delta[index] == 0.0)
                    {
                        slope[index] = 0.0;
                        slope[index + 1] = 0.0;
                        continue;
                    }
                    double a = slope[index] / delta[index];
                    double b = slope[index + 1] / delta[index];
                    double magnitude = a * a + b * b;
                    if (magnitude > 9.0)
                    {
                        double scale = 3.0 / std::sqrt(magnitude);
                        slope[index] = scale * a * delta[index];
                        slope[index + 1] = scale * b * delta[index];
                    }
                }
            }

            Mux::Media::PathGeometry geometry;
            Mux::Media::PathFigure figure;
            figure.StartPoint(winrt::Windows::Foundation::Point{
                static_cast<float>(xAt(xs[0])),
                static_cast<float>(yOfValue(ys[0])) });
            Mux::Media::PolyLineSegment segment;
            for (size_t index = 0; index + 1 < count; ++index)
            {
                double h = std::max(1.0, xs[index + 1] - xs[index]);
                double px = xAt(xs[index + 1]) - xAt(xs[index]);
                int steps = std::clamp(static_cast<int>(std::ceil(std::abs(px) / 6.0)), 4, 24);
                for (int step = 1; step <= steps; ++step)
                {
                    double u = static_cast<double>(step) / static_cast<double>(steps);
                    double u2 = u * u;
                    double u3 = u2 * u;
                    double h00 = 2.0 * u3 - 3.0 * u2 + 1.0;
                    double h10 = u3 - 2.0 * u2 + u;
                    double h01 = -2.0 * u3 + 3.0 * u2;
                    double h11 = u3 - u2;
                    double value = h00 * ys[index] + h10 * h * slope[index] +
                        h01 * ys[index + 1] + h11 * h * slope[index + 1];
                    value = std::clamp(value, 0.0, 100.0);
                    double stamp = xs[index] + u * h;
                    segment.Points().Append(winrt::Windows::Foundation::Point{
                        static_cast<float>(xAt(stamp)),
                        static_cast<float>(yOfValue(value)) });
                }
            }
            if (closed)
            {
                segment.Points().Append(winrt::Windows::Foundation::Point{
                    static_cast<float>(xAt(xs.back())),
                    static_cast<float>(yOf(0)) });
                segment.Points().Append(winrt::Windows::Foundation::Point{
                    static_cast<float>(xAt(xs.front())),
                    static_cast<float>(yOf(0)) });
                figure.IsClosed(true);
            }
            figure.Segments().Append(segment);
            geometry.Figures().Append(figure);
            return geometry;
        };

        auto area = Shapes::Path();
        area.Data(lineGeometry(true));
        Mux::Media::LinearGradientBrush fill;
        fill.StartPoint(winrt::Windows::Foundation::Point{ 0.5f, 0.0f });
        fill.EndPoint(winrt::Windows::Foundation::Point{ 0.5f, 1.0f });
        Mux::Media::GradientStop strong;
        strong.Color(winrt::Windows::UI::ColorHelper::FromArgb(46,
            scheme.Primary.R, scheme.Primary.G, scheme.Primary.B));
        strong.Offset(0.0);
        Mux::Media::GradientStop clear;
        clear.Color(winrt::Windows::UI::ColorHelper::FromArgb(0,
            scheme.Primary.R, scheme.Primary.G, scheme.Primary.B));
        clear.Offset(1.0);
        fill.GradientStops().Append(strong);
        fill.GradientStops().Append(clear);
        area.Fill(fill);
        area.IsHitTestVisible(false);
        m_historyCanvas.Children().Append(area);

        auto line = Shapes::Path();
        line.Data(lineGeometry(false));
        line.Stroke(SolidColorBrush(ToUiColor(scheme.Primary)));
        line.StrokeThickness(1.6);
        Controls::Canvas::SetZIndex(line, 2);
        line.StrokeStartLineCap(Mux::Media::PenLineCap::Round);
        line.StrokeEndLineCap(Mux::Media::PenLineCap::Round);
        line.StrokeLineJoin(Mux::Media::PenLineJoin::Round);
        line.IsHitTestVisible(false);
        m_historyCanvas.Children().Append(line);

        Shapes::Ellipse dot;
        dot.Width(7);
        dot.Height(7);
        dot.Fill(SolidColorBrush(ToUiColor(scheme.Primary)));
        Controls::Canvas::SetZIndex(dot, 3);
        dot.IsHitTestVisible(false);
        Controls::Canvas::SetLeft(dot, xOf(points.back().TimeMs) - 3.5);
        Controls::Canvas::SetTop(dot, yOf(points.back().Percent) - 3.5);
        m_historyCanvas.Children().Append(dot);

        // 悬停十字线与读数胶囊。图表数据变化时整张图重建，旧处理器随旧 Canvas 一起丢弃。
        Shapes::Line cross;
        cross.X1(0);
        cross.X2(0);
        cross.Y1(top);
        cross.Y2(top + plotH);
        cross.Stroke(faintBrush);
        cross.StrokeThickness(1);
        cross.Opacity(0.0);
        cross.IsHitTestVisible(false);
        Controls::Canvas::SetZIndex(cross, 4);
        m_historyCanvas.Children().Append(cross);

        Shapes::Ellipse hoverDot;
        hoverDot.Width(6);
        hoverDot.Height(6);
        hoverDot.Fill(SolidColorBrush(ToUiColor(scheme.Primary)));
        hoverDot.Opacity(0.0);
        hoverDot.IsHitTestVisible(false);
        Controls::Canvas::SetZIndex(hoverDot, 5);
        m_historyCanvas.Children().Append(hoverDot);

        Controls::Border tip;
        tip.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHighest)));
        tip.CornerRadius(Mux::CornerRadius{ 8, 8, 8, 8 });
        tip.Padding(Mux::Thickness{ 8, 4, 8, 4 });
        tip.Opacity(0.0);
        tip.IsHitTestVisible(false);
        Controls::Canvas::SetZIndex(tip, 6);
        Controls::TextBlock tipText;
        tipText.FontSize(11);
        tipText.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurface)));
        tip.Child(tipText);
        m_historyCanvas.Children().Append(tip);

        auto drawPoints = std::make_shared<std::vector<BatteryPoint>>(points);
        m_historyApplyHover = [this, drawPoints, cross, hoverDot, tip, tipText,
            left, top, plotW, plotH, width, from, span, yOfValue](double pointerX)
        {
            if (drawPoints->empty())
            {
                return;
            }
            double x = std::clamp(pointerX, left, left + plotW);
            // 光标时间连续映射，并在相邻采样点之间线性插值；不再吸附到离散点。
            int64_t stamp = from + static_cast<int64_t>(std::llround(
                ((x - left) / plotW) * static_cast<double>(span)));
            auto const& points = *drawPoints;
            if (stamp < points.front().TimeMs || stamp > points.back().TimeMs)
            {
                cross.Opacity(0.0);
                hoverDot.Opacity(0.0);
                tip.Opacity(0.0);
                return;
            }
            BatteryPoint const* before = &points.front();
            BatteryPoint const* after = nullptr;
            for (auto const& point : points)
            {
                if (point.TimeMs <= stamp)
                {
                    before = &point;
                }
                else
                {
                    after = &point;
                    break;
                }
            }
            double value = static_cast<double>(before->Percent);
            if (after != nullptr && after->TimeMs > before->TimeMs)
            {
                double ratio = static_cast<double>(stamp - before->TimeMs) /
                    static_cast<double>(after->TimeMs - before->TimeMs);
                value += ratio * static_cast<double>(after->Percent - before->Percent);
            }
            double py = yOfValue(value);
            cross.X1(x);
            cross.X2(x);
            cross.Opacity(0.55);
            hoverDot.Opacity(1.0);
            Controls::Canvas::SetLeft(hoverDot, x - 3.0);
            Controls::Canvas::SetTop(hoverDot, py - 3.0);
            std::time_t seconds = static_cast<std::time_t>(stamp / 1000);
            std::tm local{};
            localtime_s(&local, &seconds);
            int shownPercent = static_cast<int>(std::lround(value));
            wchar_t moment[48]{};
            if (m_historyRange == L"week" && span > 36 * 60 * 60 * 1000LL)
            {
                swprintf_s(moment, L"%d/%d %02d:%02d · %d", local.tm_mon + 1,
                    local.tm_mday, local.tm_hour, local.tm_min, shownPercent);
            }
            else
            {
                swprintf_s(moment, L"%02d:%02d · %d", local.tm_hour, local.tm_min,
                    shownPercent);
            }
            tipText.Text(winrt::hstring(moment));
            tip.Opacity(1.0);
            double tipLeft = std::clamp(x + 8.0, 0.0, std::max(0.0, width - 96.0));
            double tipTop = std::clamp(py - 34.0, 0.0, top + plotH - 26.0);
            Controls::Canvas::SetLeft(tip, tipLeft);
            Controls::Canvas::SetTop(tip, tipTop);
        };
        m_historyClearHover = [cross, hoverDot, tip]()
        {
            cross.Opacity(0.0);
            hoverDot.Opacity(0.0);
            tip.Opacity(0.0);
        };
        // 图表重建时鼠标可能仍停在图上：按上次坐标恢复读数，不等下一次 PointerMoved。
        if (m_historyHoverActive)
        {
            m_historyApplyHover(m_historyHoverX);
        }
    }

    void MainWindow::RebuildDetailPage()
    {
        ResetElasticRow();
        ResetSegments();
        m_detailAlertValueChip = nullptr;
        m_detailRefreshIcon = nullptr;
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);

        Models::DeviceInfo const* device = nullptr;
        for (auto const& candidate : m_snapshot.Devices)
        {
            if (candidate.Id == m_detailDeviceId)
            {
                device = &candidate;
                break;
            }
        }
        if (device == nullptr)
        {
            return;
        }

        DtTitle().Text(winrt::hstring(device->Name));

        auto content = DtContent();
        // 只清掉内容，保留已经挂进 m_ringAnimations 之外的东西；环会在下面重建。
        content.Children().Clear();
        m_ringAnimations.clear();

        const bool low = device->Percent >= 0 && device->Percent < 20;

        constexpr double bigRingSize = 132.0;
        constexpr double bigRingThickness = 13.0;
        const double bigAmplitude = IsWavyProgress() ? 2.8 : 0.0;

        Controls::Grid ringBox;
        ringBox.Width(bigRingSize);
        ringBox.Height(bigRingSize);
        ringBox.HorizontalAlignment(Mux::HorizontalAlignment::Center);
        ringBox.Margin(Mux::Thickness{ 0, 6, 0, 2 });

        Controls::Canvas ringCanvas;
        ringCanvas.Width(bigRingSize);
        ringCanvas.Height(bigRingSize);

        // 轨道和进度弧同振幅、同相位，视觉上才是同一条波浪的两段。
        Shapes::Path track = CreateWavePath(1.0,
            SolidColorBrush(ToUiColor(scheme.SecondaryContainer)), bigAmplitude, 0.0,
            bigRingSize, bigRingThickness);
        track.Opacity(0.55);
        ringCanvas.Children().Append(track);

        Shapes::Path arc{ nullptr };
        if (device->Percent >= 0)
        {
            arc = CreateWavePath(static_cast<double>(device->Percent) / 100.0,
                MakeRingBrush(scheme, low), bigAmplitude, 0.0,
                bigRingSize, bigRingThickness);
            ringCanvas.Children().Append(arc);
        }

        // 环内不再显示百分比，改为设备类型图标：电量由环本身的长度表达。
        Controls::FontIcon centerIcon;
        centerIcon.Glyph(GlyphForKind(device->Kind));
        centerIcon.FontSize(44);
        centerIcon.Foreground(SolidColorBrush(ToUiColor(low ? scheme.Error : scheme.Primary)));
        m_detailCenterIcon = centerIcon;
        centerIcon.HorizontalAlignment(Mux::HorizontalAlignment::Center);
        centerIcon.VerticalAlignment(Mux::VerticalAlignment::Center);
        centerIcon.IsHitTestVisible(false);

        ringBox.Children().Append(ringCanvas);
        ringBox.Children().Append(centerIcon);

        std::wstring batteryState = device->Percent < 0 ? L"电量未知"
            : device->Percent >= 60 ? L"电量充足"
            : device->Percent >= 20 ? L"电量一般"
            : L"电量偏低";
        std::wstring statusText = batteryState;
        statusText += device->Online ? L" · 已连接"
            : device->Percent >= 0 ? L" · 睡眠或关闭" : L" · 未连接";
        if (device->ChargingKnown && device->Charging)
        {
            statusText += L" · 充电中";
        }

        // Hero：左边电量环（环内是设备图标），右边是电量数字和状态。
        Controls::Grid hero;
        hero.ColumnSpacing(20);
        Controls::ColumnDefinition ringColumnDefinition;
        ringColumnDefinition.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
        Controls::ColumnDefinition valueColumnDefinition;
        valueColumnDefinition.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
        hero.ColumnDefinitions().Append(ringColumnDefinition);
        hero.ColumnDefinitions().Append(valueColumnDefinition);

        ringBox.HorizontalAlignment(Mux::HorizontalAlignment::Left);
        ringBox.Margin(Mux::Thickness{ 0 });
        Controls::Grid::SetColumn(ringBox, 0);
        hero.Children().Append(ringBox);

        Controls::StackPanel heroInfo;
        heroInfo.VerticalAlignment(Mux::VerticalAlignment::Center);
        heroInfo.Spacing(2);

        int previousPercent = (m_detailDeviceId == m_detailLastDeviceId) ? m_detailLastPercent : -1;
        Controls::TextBlock bigValue;
        bigValue.Text(winrt::hstring(device->Percent < 0 ? L"--" : std::to_wstring(device->Percent)));
        bigValue.FontSize(56);
        bigValue.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        bigValue.Foreground(SolidColorBrush(ToUiColor(low ? scheme.Error : scheme.OnSurface)));

        if (MotionEnabled() && previousPercent >= 0 && device->Percent >= 0 &&
            previousPercent != device->Percent)
        {
            // M3 数字滚动：从下方 24 DIP roll in，带 2 DIP 过冲，而不是原地淡入。
            auto valueBlock = bigValue;
            m_dispatcher.TryEnqueue([valueBlock]
            {
                try
                {
                    using float2 = winrt::Windows::Foundation::Numerics::float2;
                    using float3 = winrt::Windows::Foundation::Numerics::float3;
                    auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(valueBlock);
                    auto compositor = visual.Compositor();
                    auto easing = compositor.CreateCubicBezierEasingFunction(
                        float2{ 0.05f, 0.7f }, float2{ 0.1f, 1.0f });
                    auto fade = compositor.CreateScalarKeyFrameAnimation();
                    fade.InsertKeyFrame(0.0f, 0.0f);
                    fade.InsertKeyFrame(1.0f, 1.0f, easing);
                    fade.Duration(std::chrono::milliseconds(180));
                    visual.StartAnimation(L"Opacity", fade);

                    Mux::Hosting::ElementCompositionPreview::SetIsTranslationEnabled(valueBlock, true);
                    auto slide = compositor.CreateVector3KeyFrameAnimation();
                    slide.InsertKeyFrame(0.0f, float3{ 0.0f, 24.0f, 0.0f });
                    slide.InsertKeyFrame(0.72f, float3{ 0.0f, -2.0f, 0.0f }, easing);
                    slide.InsertKeyFrame(1.0f, float3{ 0.0f, 0.0f, 0.0f }, easing);
                    slide.Duration(std::chrono::milliseconds(280));
                    visual.StartAnimation(L"Translation", slide);
                }
                catch (...)
                {
                }
            });
        }
        m_detailLastDeviceId = device->Id;
        m_detailLastPercent = device->Percent;

        const bool connected = device->Online;
        // 连接态用胶囊 + SecondaryContainer；断开态收成小圆角 + TertiaryContainer。
        const double chipRadius = connected ? 12.0 : 8.0;
        const Material::Rgba chipFill = low ? scheme.ErrorContainer
            : (connected ? scheme.SecondaryContainer : scheme.TertiaryContainer);
        const Material::Rgba chipInk = low ? scheme.OnErrorContainer
            : (connected ? scheme.OnSecondaryContainer : scheme.OnTertiaryContainer);
        const bool connectionChanged = m_detailConnectedKnown &&
            m_detailConnected != connected;
        const double fromRadius = m_detailConnected ? 12.0 : 8.0;
        const Material::Rgba fromFill = m_detailChipFill;
        m_detailConnectedKnown = true;
        m_detailConnected = connected;
        m_detailChipFill = chipFill;

        Controls::Border statusChip;
        statusChip.CornerRadius(Mux::CornerRadius{ chipRadius, chipRadius, chipRadius, chipRadius });
        statusChip.Padding(Mux::Thickness{ 8, 4, 8, 4 });
        statusChip.Background(SolidColorBrush(ToUiColor(chipFill)));
        statusChip.HorizontalAlignment(Mux::HorizontalAlignment::Left);

        Controls::TextBlock statusChipText;
        statusChipText.Text(winrt::hstring(statusText));
        statusChipText.FontSize(12);
        statusChipText.TextWrapping(Mux::TextWrapping::Wrap);
        statusChipText.MaxWidth(160);
        statusChipText.Foreground(SolidColorBrush(ToUiColor(chipInk)));
        statusChip.Child(statusChipText);

        // 连接状态切换时圆角与色块一起变形，而不是直接换脸。
        if (MotionEnabled() && connectionChanged)
        {
            m_chipMorphChip = statusChip;
            m_chipMorphFromRadius = fromRadius;
            m_chipMorphToRadius = chipRadius;
            m_chipMorphFromColor = fromFill;
            m_chipMorphToColor = chipFill;
            m_chipMorphStart = GetTickCount64();
            statusChip.CornerRadius(Mux::CornerRadius{ fromRadius, fromRadius, fromRadius, fromRadius });
            auto brush = SolidColorBrush(ToUiColor(fromFill));
            m_chipMorphBrush = brush;
            statusChip.Background(brush);
            auto chip = statusChip;
            if (m_chipMorphTimer == nullptr)
            {
                m_chipMorphTimer = m_dispatcher.CreateTimer();
                m_chipMorphTimer.Interval(std::chrono::milliseconds(16));
                m_chipMorphTimer.IsRepeating(true);
                m_chipMorphTimer.Tick([this, chip](auto const&, auto const&)
                {
                    if (m_chipMorphChip == nullptr || m_chipMorphBrush == nullptr)
                    {
                        m_chipMorphTimer.Stop();
                        return;
                    }
                    double t = std::clamp(
                        static_cast<double>(GetTickCount64() - m_chipMorphStart) / 220.0, 0.0, 1.0);
                    double eased = EaseEmphasized(t);
                    double radius = m_chipMorphFromRadius +
                        (m_chipMorphToRadius - m_chipMorphFromRadius) * eased;
                    m_chipMorphChip.CornerRadius(Mux::CornerRadius{
                        static_cast<float>(radius), static_cast<float>(radius),
                        static_cast<float>(radius), static_cast<float>(radius) });
                    auto lerp = [eased](uint8_t a, uint8_t b)
                    {
                        return static_cast<uint8_t>(std::lround(a + (b - a) * eased));
                    };
                    m_chipMorphBrush.Color(winrt::Windows::UI::ColorHelper::FromArgb(
                        lerp(m_chipMorphFromColor.A, m_chipMorphToColor.A),
                        lerp(m_chipMorphFromColor.R, m_chipMorphToColor.R),
                        lerp(m_chipMorphFromColor.G, m_chipMorphToColor.G),
                        lerp(m_chipMorphFromColor.B, m_chipMorphToColor.B)));
                    if (t >= 1.0)
                    {
                        m_chipMorphTimer.Stop();
                        m_chipMorphChip = nullptr;
                        m_chipMorphBrush = nullptr;
                    }
                });
            }
            m_chipMorphTimer.Stop();
            m_chipMorphTimer.Start();
        }

        // 状态文案变化时 chip 做一次 M3E 形状回弹（缩放 + 淡入）。
        bool statusChanged = MotionEnabled() && !m_detailLastStatus.empty() &&
            m_detailLastStatus != statusText;
        m_detailLastStatus = statusText;
        if (statusChanged)
        {
            auto chip = statusChip;
            m_dispatcher.TryEnqueue([chip]
            {
                try
                {
                    using float2 = winrt::Windows::Foundation::Numerics::float2;
                    using float3 = winrt::Windows::Foundation::Numerics::float3;
                    auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(chip);
                    auto size = chip.ActualSize();
                    visual.CenterPoint(float3{
                        size.x > 1.0f ? size.x / 2.0f : 40.0f,
                        size.y > 1.0f ? size.y / 2.0f : 12.0f,
                        0.0f });
                    auto compositor = visual.Compositor();
                    auto easing = compositor.CreateCubicBezierEasingFunction(
                        float2{ 0.2f, 0.0f }, float2{ 0.0f, 1.0f });
                    auto scale = compositor.CreateVector3KeyFrameAnimation();
                    scale.InsertKeyFrame(0.0f, float3{ 0.88f, 0.88f, 1.0f });
                    scale.InsertKeyFrame(0.62f, float3{ 1.04f, 1.04f, 1.0f }, easing);
                    scale.InsertKeyFrame(1.0f, float3{ 1.0f, 1.0f, 1.0f }, easing);
                    scale.Duration(std::chrono::milliseconds(260));
                    visual.StartAnimation(L"Scale", scale);

                    auto fade = compositor.CreateScalarKeyFrameAnimation();
                    fade.InsertKeyFrame(0.0f, 0.35f);
                    fade.InsertKeyFrame(1.0f, 1.0f, easing);
                    fade.Duration(std::chrono::milliseconds(200));
                    visual.StartAnimation(L"Opacity", fade);
                }
                catch (...)
                {
                }
            });
        }

        heroInfo.Children().Append(bigValue);
        heroInfo.Children().Append(statusChip);
        Controls::Grid::SetColumn(heroInfo, 1);
        hero.Children().Append(heroInfo);

        if (arc != nullptr)
        {
            if (low)
            {
                if (MotionEnabled())
                {
                    StartLowBatteryPulse(arc);
                }
            }
            m_ringAnimations.push_back(RingAnimation{
                arc, bigValue, static_cast<double>(device->Percent) / 100.0, device->Percent,
                bigAmplitude, bigRingSize, bigRingThickness });
        }

        content.Children().Append(hero);

        BuildHistoryCard(content, *device);

        // 设备信息卡
        Controls::Border infoCard;
        infoCard.Style(GetStyle(L"MfCardStyle"));
        infoCard.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHigh)));
        infoCard.CornerRadius(Mux::CornerRadius{ 16, 16, 16, 16 });
        ApplyCardSurface(infoCard, 16.0);

        Controls::StackPanel infoPanel;
        infoPanel.Spacing(8);

        auto addInfoRow = [&](std::wstring const& label, std::wstring const& value)
        {
            Controls::Grid row;
            Controls::ColumnDefinition labelColumn;
            labelColumn.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
            Controls::ColumnDefinition valueColumn;
            valueColumn.Width(Mux::GridLength(0, Mux::GridUnitType::Auto));
            row.ColumnDefinitions().Append(labelColumn);
            row.ColumnDefinitions().Append(valueColumn);

            Controls::TextBlock labelText;
            labelText.Text(winrt::hstring(label));
            labelText.FontSize(13);
            labelText.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));
            row.Children().Append(labelText);

            Controls::TextBlock valueText;
            valueText.Text(winrt::hstring(value));
            valueText.FontSize(13);
            valueText.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
            valueText.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurface)));
            Controls::Grid::SetColumn(valueText, 1);
            row.Children().Append(valueText);

            infoPanel.Children().Append(row);
        };

        std::wstring kindText = device->Kind == L"mouse" ? L"鼠标"
            : device->Kind == L"keyboard" ? L"键盘"
            : device->Kind == L"headset" ? L"耳机"
            : device->Kind == L"gamepad" ? L"手柄"
            : L"外设";

        addInfoRow(L"设备类型", kindText);
        addInfoRow(L"连接方式", device->Transport.empty() ? L"无线" : device->Transport);
        addInfoRow(L"连接状态", device->Online ? L"已连接"
            : device->Percent >= 0 ? L"睡眠或关闭" : L"未连接");
        addInfoRow(L"电量状态", batteryState + (device->Approximate ? L"（估算）" : L""));
        if (device->ChargingKnown)
        {
            addInfoRow(L"充电", device->Charging ? L"充电中" : L"未充电");
        }

        infoCard.Child(infoPanel);
        content.Children().Append(infoCard);

        BuildAlertCard(content, *device);

        // 快捷操作
        Controls::Button refreshAction;
        refreshAction.Style(GetStyle(L"MfSegmentStyle"));
        AttachOptionFeedback(refreshAction);
        refreshAction.MinHeight(40);
        refreshAction.CornerRadius(Mux::CornerRadius{ 20, 20, 20, 20 });

        Controls::FontIcon refreshIcon;
        refreshIcon.Glyph(L"");
        refreshIcon.FontSize(14);
        refreshIcon.VerticalAlignment(Mux::VerticalAlignment::Center);
        refreshIcon.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));
        Controls::TextBlock refreshLabel;
        refreshLabel.Text(L"立即刷新");
        refreshLabel.FontSize(13);
        refreshLabel.VerticalAlignment(Mux::VerticalAlignment::Center);
        refreshLabel.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));
        Controls::StackPanel refreshContent;
        refreshContent.Orientation(Controls::Orientation::Horizontal);
        refreshContent.Spacing(6);
        refreshContent.HorizontalAlignment(Mux::HorizontalAlignment::Center);
        refreshContent.VerticalAlignment(Mux::VerticalAlignment::Center);
        refreshContent.Children().Append(refreshIcon);
        refreshContent.Children().Append(refreshLabel);
        m_detailRefreshIcon = refreshIcon;
        refreshAction.Content(refreshContent);
        refreshAction.Click([this, refreshIcon](auto const&, auto const&)
        {
            if (MotionEnabled())
            {
                StartIconSpinForever(refreshIcon);
            }
            MarkManualRefresh();
            if (m_engine)
            {
                m_engine->RequestPoll(true);
            }
            StartRefreshIndicator();
        });
        content.Children().Append(refreshAction);

        // DPI 调节（设备支持时才显示）
        if (device->Dpi.Supported && !device->Dpi.Stages.empty())
        {
            Controls::Border dpiCard;
            dpiCard.Style(GetStyle(L"MfCardStyle"));
            dpiCard.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHigh)));
            dpiCard.CornerRadius(Mux::CornerRadius{ 16, 16, 16, 16 });
            ApplyCardSurface(dpiCard, 16.0);

            Controls::StackPanel dpiPanel;
            dpiPanel.Spacing(8);

            Controls::TextBlock dpiTitle;
            dpiTitle.Text(L"DPI");
            dpiTitle.FontSize(14);
            dpiTitle.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
            dpiTitle.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurface)));
            dpiPanel.Children().Append(dpiTitle);

            Controls::TextBlock dpiCurrent;
            dpiCurrent.FontSize(12);
            dpiCurrent.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));
            dpiCurrent.Text(winrt::hstring(L"当前 " + std::to_wstring(device->Dpi.Current)));
            dpiPanel.Children().Append(dpiCurrent);

            // DPI 档位行：数字按钮等宽填满一行，按下时做 transport 权重扩张。
            Controls::Grid stages;
            stages.ColumnSpacing(6);

            auto active = SolidColorBrush(ToUiColor(scheme.PrimaryContainer));
            auto activeText = SolidColorBrush(ToUiColor(scheme.OnPrimaryContainer));
            auto idle = SolidColorBrush(ToUiColor(scheme.SurfaceContainerHighest));
            auto idleText = SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant));
            auto paint = [active, activeText, idle, idleText](Controls::Button const& button, bool selected)
            {
                button.Background(selected ? active : idle);
                button.Foreground(selected ? activeText : idleText);
            };

            std::wstring deviceId = device->Id;
            std::vector<Controls::Button> stageButtons;
            int stageIndex = 0;
            for (int stage : device->Dpi.Stages)
            {
                Controls::ColumnDefinition column;
                column.Width(Mux::GridLength(1.0, Mux::GridUnitType::Star));
                stages.ColumnDefinitions().Append(column);

                Controls::Button button;
                button.Style(GetStyle(L"MfSegmentStyle"));
                button.CornerRadius(Mux::CornerRadius{ 17, 17, 17, 17 });
                button.Content(winrt::box_value(winrt::hstring(std::to_wstring(stage))));
                button.IsEnabled(device->Dpi.CanSet);
                Controls::Grid::SetColumn(button, stageIndex);
                paint(button, stage == device->Dpi.Current);
                stageButtons.push_back(button);

                int target = stage;
                button.Click([this, deviceId, target, paint, stages, button](auto const&, auto const&)
                {
                    // 先清掉旧档位高亮，再更新新档位。
                    for (auto const& child : stages.Children())
                    {
                        if (auto candidate = child.try_as<Controls::Button>())
                        {
                            paint(candidate, false);
                        }
                    }
                    paint(button, true);
                    SetDpiForDevice(deviceId, target);
                });
                stages.Children().Append(button);
                ++stageIndex;
            }
            if (!stageButtons.empty())
            {
                AttachElasticRow(stages, stageButtons);
                const double count = static_cast<double>(stageButtons.size());
                const double minTotal = count * 56.0 + (count - 1.0) * 6.0;

                // 档位多时横向滚动，保证每档至少 56 DIP，数字不被裁。
                Controls::ScrollViewer stageScroll;
                stageScroll.HorizontalScrollBarVisibility(Controls::ScrollBarVisibility::Auto);
                stageScroll.VerticalScrollBarVisibility(Controls::ScrollBarVisibility::Disabled);
                stageScroll.HorizontalScrollMode(Controls::ScrollMode::Enabled);
                stageScroll.VerticalScrollMode(Controls::ScrollMode::Disabled);
                stageScroll.Content(stages);
                stageScroll.SizeChanged([stages, minTotal](auto const&, auto const& args)
                {
                    double viewport = static_cast<double>(args.NewSize().Width);
                    stages.Width(std::max(viewport > 0.0 ? viewport : minTotal, minTotal));
                });
                stages.Width(minTotal);
                dpiPanel.Children().Append(stageScroll);
            }
            else
            {
                dpiPanel.Children().Append(stages);
            }
            dpiCard.Child(dpiPanel);
            content.Children().Append(dpiCard);
        }
    }

    Brush MainWindow::LookupBrush(wchar_t const* key)
    {
        return GetBrush(key);
    }

    Style MainWindow::LookupStyle(wchar_t const* key)
    {
        return GetStyle(key);
    }

    wchar_t const* MainWindow::GlyphForKind(std::wstring const& kind)
    {
        if (kind == L"mouse")
        {
            return L"\uE962";
        }
        if (kind == L"keyboard")
        {
            return L"\uE765";
        }
        if (kind == L"headset")
        {
            return L"\uE7F6";
        }
        if (kind == L"gamepad")
        {
            return L"\uE7FC";
        }
        return L"\uE772";
    }

    Controls::Border MainWindow::CreateEmptyCard()
    {
        bool dark = IsDarkTheme();
        auto const& scheme = Material::Current(dark);

        Controls::Border card;
        card.Style(GetStyle(L"MfCardStyle"));
        card.Background(SolidColorBrush(ToUiColor(scheme.SurfaceContainerHigh)));
        card.CornerRadius(Mux::CornerRadius{ 16, 16, 16, 16 });

        Controls::Grid grid;
        grid.ColumnSpacing(12);

        Controls::ColumnDefinition iconColumn;
        iconColumn.Width(Mux::GridLength(36, Mux::GridUnitType::Pixel));
        Controls::ColumnDefinition textColumn;
        textColumn.Width(Mux::GridLength(1, Mux::GridUnitType::Star));
        grid.ColumnDefinitions().Append(iconColumn);
        grid.ColumnDefinitions().Append(textColumn);

        Controls::Border iconBadge;
        iconBadge.Width(36);
        iconBadge.Height(36);
        iconBadge.CornerRadius(Mux::CornerRadius{ 18, 18, 18, 18 });
        iconBadge.Background(SolidColorBrush(ToUiColor(scheme.SecondaryContainer)));
        iconBadge.VerticalAlignment(Mux::VerticalAlignment::Center);

        // M3E 7 \u5F62\u72B6 loading indicator\uFF1A\u7A7A\u72B6\u6001/\u8BC6\u522B\u4E2D\u7684\u201C\u6D3B\u7740\u201D\u4FE1\u53F7\u3002
        Controls::Canvas loadingHost;
        loadingHost.Width(32);
        loadingHost.Height(32);
        loadingHost.HorizontalAlignment(Mux::HorizontalAlignment::Center);
        loadingHost.VerticalAlignment(Mux::VerticalAlignment::Center);

        Shapes::Polygon loadingShape;
        loadingShape.Fill(SolidColorBrush(ToUiColor(scheme.OnSecondaryContainer)));
        loadingShape.Width(32);
        loadingShape.Height(32);
        loadingHost.Children().Append(loadingShape);
        iconBadge.Child(loadingHost);
        // 即使面板当前不可见，也先把句柄和第一枚形状准备好；ShowPopup 打开时再启动。
        m_m3eLoaderPolygon = loadingShape;
        m_m3eLoaderSize = 32.0;
        m_m3eLoaderRotate = nullptr;
        UpdateM3eShape(0.0, 0.0);
        if (m_visible && !m_settingsOpen && !m_detailOpen)
        {
            StartM3eLoader(loadingShape, 32.0);
        }

        Controls::StackPanel labels;
        labels.Spacing(2);
        labels.VerticalAlignment(Mux::VerticalAlignment::Center);

        Controls::TextBlock title;
        title.Text(L"未发现支持的设备");
        title.Style(GetStyle(L"MfTitleStyle"));
        title.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurface)));

        Controls::TextBlock subtitle;
        subtitle.Text(L"插入接收器或连接蓝牙后会自动刷新");
        subtitle.Style(GetStyle(L"MfSubtitleStyle"));
        subtitle.Foreground(SolidColorBrush(ToUiColor(scheme.OnSurfaceVariant)));

        labels.Children().Append(title);
        labels.Children().Append(subtitle);
        Controls::Grid::SetColumn(labels, 1);

        grid.Children().Append(iconBadge);
        grid.Children().Append(labels);
        card.Child(grid);
        ApplyCardSurface(card, 20.0);
        return card;
    }

    bool MainWindow::IsDarkTheme()
    {
        auto const& mode = SettingsStore::Instance().Get().ThemeMode;
        if (mode == L"dark")
        {
            return true;
        }
        if (mode == L"light")
        {
            return false;
        }
        try
        {
            auto root = RootGrid();
            if (root != nullptr)
            {
                auto theme = root.ActualTheme();
                if (theme == Mux::ElementTheme::Dark)
                {
                    return true;
                }
                if (theme == Mux::ElementTheme::Light)
                {
                    return false;
                }
            }
        }
        catch (...)
        {
        }
        return Mux::Application::Current().RequestedTheme() == Mux::ApplicationTheme::Dark;
    }

    winrt::Windows::UI::Color MainWindow::ToUiColor(Material::Rgba const& color)
    {
        winrt::Windows::UI::Color result{};
        result.A = color.A;
        result.R = color.R;
        result.G = color.G;
        result.B = color.B;
        return result;
    }

    Brush MainWindow::MakeRingBrush(Material::Scheme const& scheme, bool low)
    {
        // M3 进度指示器只有 Primary（活动弧）和 SecondaryContainer（轨道）两个
        // 颜色角色，没有渐变 token。单色也让强调色不会被第二个色相带偏。
        return SolidColorBrush(ToUiColor(low ? scheme.Error : scheme.Primary));
    }

    Path MainWindow::CreateWavePath(double fraction, Brush const& stroke,
        double amplitude, double phase, double size, double thickness)
    {
        Path path;
        path.Stroke(stroke);
        path.StrokeThickness(thickness);
        path.StrokeStartLineCap(PenLineCap::Round);
        path.StrokeEndLineCap(PenLineCap::Round);
        path.StrokeLineJoin(PenLineJoin::Round);
        UpdateWavePath(path, fraction, amplitude, phase, size, thickness);
        return path;
    }

    // 实色徽章：复用环形波形的几何，但改成填充、不描边。
    // 「电量指示」为波浪时得到 7 瓣花形，圆形模式得到正圆。
    Path MainWindow::CreateFilledBadgePath(double amplitude, double size, Brush const& fill)
    {
        Path path;
        path.Stroke(nullptr);
        path.Fill(fill);
        UpdateWavePath(path, 1.0, amplitude, 0.0, size, 0.0);
        if (auto geometry = path.Data().try_as<Mux::Media::PathGeometry>())
        {
            for (uint32_t index = 0; index < geometry.Figures().Size(); ++index)
            {
                geometry.Figures().GetAt(index).IsFilled(true);
            }
        }
        return path;
    }

    Shapes::Shape MainWindow::CreateChargingRing(double size, int badgeShape,
        double amplitude, Material::Rgba const& color)
    {
        auto stroke = SolidColorBrush(ToUiColor(color));
        auto clear = SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0));
        Shapes::Shape ring{ nullptr };
        if (badgeShape == 2)
        {
            auto flower = CreateFilledBadgePath(amplitude, size, clear);
            flower.Stroke(stroke);
            flower.StrokeThickness(1.5);
            flower.StrokeLineJoin(PenLineJoin::Round);
            ring = flower;
        }
        else if (badgeShape == 3)
        {
            Shapes::Polygon diamond;
            diamond.Fill(clear);
            diamond.Stroke(stroke);
            diamond.StrokeThickness(1.5);
            diamond.StrokeLineJoin(PenLineJoin::Round);
            double half = size / 2.0;
            diamond.Points().Append(Point{ static_cast<float>(half),
                static_cast<float>(size * 0.10) });
            diamond.Points().Append(Point{ static_cast<float>(size * 0.90),
                static_cast<float>(half) });
            diamond.Points().Append(Point{ static_cast<float>(half),
                static_cast<float>(size * 0.90) });
            diamond.Points().Append(Point{ static_cast<float>(size * 0.10),
                static_cast<float>(half) });
            ring = diamond;
        }
        else if (badgeShape == 1)
        {
            Shapes::Rectangle squircle;
            squircle.Width(size);
            squircle.Height(size);
            squircle.RadiusX(size * 0.30);
            squircle.RadiusY(size * 0.30);
            squircle.Fill(clear);
            squircle.Stroke(stroke);
            squircle.StrokeThickness(1.5);
            ring = squircle;
        }
        else
        {
            Shapes::Ellipse circle;
            circle.Width(size);
            circle.Height(size);
            circle.Fill(clear);
            circle.Stroke(stroke);
            circle.StrokeThickness(1.5);
            ring = circle;
        }
        ring.HorizontalAlignment(Mux::HorizontalAlignment::Center);
        ring.VerticalAlignment(Mux::VerticalAlignment::Center);
        ring.IsHitTestVisible(false);
        return ring;
    }

    // 沿圆弧半径做正弦扰动：r(θ) = R + A·sin(k·θ + φ)。
    // 用 PolyLineSegment 而不是 ArcSegment，每帧只替换点集合，开销可控。
    void MainWindow::UpdateLinearWavePath(Path const& path, double fraction, double width,
        double height, double amplitude, double phase, double startFraction,
        double wavelength, double endInset)
    {
        if (path == nullptr)
        {
            return;
        }
        if (fraction <= 0.001 || width <= 1.0)
        {
            path.Visibility(Mux::Visibility::Collapsed);
            return;
        }

        constexpr double pi = 3.14159265358979323846;
        // startFraction 用来给未充段让出中间空隙：两段都按绝对 x 计算相位，
        // 间隔两侧的波形能接上，只是中间不画线。
        double start = width * std::clamp(startFraction, 0.0, 1.0);
        double end = width * std::clamp(fraction, 0.0, 1.0);
        if (endInset > 0.0)
        {
            // 终点让给 stop dot：轨道结束在圆点圆心，圆点就是线的终点。
            end = std::max(start, end - endInset);
        }
        if (end - start <= 1.0)
        {
            path.Visibility(Mux::Visibility::Collapsed);
            return;
        }
        path.Visibility(Mux::Visibility::Visible);

        int steps = std::max(4, static_cast<int>((end - start) / 3.0));
        auto pointAt = [&](int index)
        {
            double x = start + (end - start) * static_cast<double>(index) /
                static_cast<double>(steps);
            double y = height / 2.0 + amplitude * std::sin(2.0 * pi * x / wavelength + phase);
            return Point{ static_cast<float>(x), static_cast<float>(y) };
        };

        Mux::Media::PathFigure figure;
        figure.IsClosed(false);
        figure.IsFilled(false);
        figure.StartPoint(pointAt(0));
        std::vector<Point> points;
        points.reserve(static_cast<size_t>(steps));
        for (int index = 1; index <= steps; ++index)
        {
            points.push_back(pointAt(index));
        }
        Mux::Media::PolyLineSegment line;
        line.Points().ReplaceAll(points);
        figure.Segments().Append(line);
        Mux::Media::PathGeometry geometry;
        geometry.Figures().Append(figure);
        path.Data(geometry);
    }

    void MainWindow::UpdateWavePath(Path const& path, double fraction, double amplitude,
        double phase, double size, double thickness)
    {
        if (path == nullptr)
        {
            return;
        }
        if (fraction <= 0.0005)
        {
            path.Visibility(Mux::Visibility::Collapsed);
            return;
        }
        path.Visibility(Mux::Visibility::Visible);

        constexpr double kPi = 3.14159265358979323846;
        constexpr double kLobes = 7.0;

        double clamped = std::clamp(fraction, 0.0, 1.0);
        bool full = clamped >= 0.9999;
        double sweep = 360.0 * (full ? 1.0 : clamped);
        double center = size / 2.0;
        double baseRadius = (size - thickness) / 2.0 - 1.0 - amplitude;
        // 30 DIP 也要能看出 7 个波峰，采样太稀会退化成多边形。
        int steps = std::max(24, static_cast<int>(std::lround(140.0 * clamped)));

        // 圆形电量条模式：零振幅的满圈直接给真正的正圆，不再是折线。
        if (full && amplitude <= 0.0001)
        {
            Mux::Media::EllipseGeometry circle;
            circle.Center(Point{ static_cast<float>(center), static_cast<float>(center) });
            circle.RadiusX(static_cast<float>(baseRadius));
            circle.RadiusY(static_cast<float>(baseRadius));
            path.Data(circle);
            return;
        }

        auto pointAt = [&](int index)
        {
            double t = static_cast<double>(index) / static_cast<double>(steps);
            double angle = (-90.0 + sweep * t) * kPi / 180.0;
            double radius = baseRadius + amplitude * std::sin(kLobes * angle + phase);
            return Point{
                static_cast<float>(center + radius * std::cos(angle)),
                static_cast<float>(center + radius * std::sin(angle)) };
        };

        Mux::Media::PathFigure figure;
        // 满圈闭合，波浪首尾没有接缝；部分进度弧保持开口。
        figure.IsClosed(full);
        figure.IsFilled(false);
        figure.StartPoint(pointAt(0));

        std::vector<Point> points;
        points.reserve(static_cast<size_t>(steps));
        for (int index = 1; index <= steps; ++index)
        {
            points.push_back(pointAt(index));
        }

        Mux::Media::PolyLineSegment line;
        line.Points().ReplaceAll(points);
        figure.Segments().Append(line);

        Mux::Media::PathGeometry geometry;
        geometry.Figures().Append(figure);
        path.Data(geometry);
    }

    void MainWindow::PrepareRingAnimation()
    {
        for (auto const& anim : m_ringAnimations)
        {
            UpdateWavePath(anim.Arc, 0.0, anim.Amplitude, 0.0, anim.Size, anim.Thickness);
            if (anim.Label != nullptr)
            {
                anim.Label.Text(winrt::hstring(L"0"));
            }
        }
        for (auto& wave : m_waveAnimations)
        {
            double width = wave.Host != nullptr ? wave.Host.ActualWidth() : 0.0;
            const double wavelength = wave.Wavelength > 0.0
                ? wave.Wavelength : (width <= 160.0 ? 18.0 : 28.0);
            UpdateLinearWavePath(wave.Active, 0.0, width, wave.Height,
                wave.Amplitude, 0.0, 0.0, wavelength);
            UpdateLinearWavePath(wave.Track, 1.0, width, wave.Height,
                0.0, 0.0, 0.0, wavelength);
            if (wave.Label != nullptr)
            {
                wave.Label.Text(winrt::hstring(L"0"));
            }

            wave.DotScale = 0.0;
            wave.DotVelocity = 0.0;
            ApplyStopDot(wave.Dot, 0.0, false, width, wave.Height);
        }
    }

    void MainWindow::StartRingAnimation()
    {
        StopRingAnimation();
        if (m_ringAnimations.empty() && m_waveAnimations.empty())
        {
            return;
        }
        m_ringPlayedForThisOpen = true;
        if (!MotionEnabled())
        {
            FinishRingAnimation();
            return;
        }
        m_ringStartTick = GetTickCount64();
        if (m_ringTimer == nullptr)
        {
            m_ringTimer = m_dispatcher.CreateTimer();
            m_ringTimer.Interval(std::chrono::milliseconds(8));
            m_ringTimer.IsRepeating(true);
            m_ringTimer.Tick([this](auto const&, auto const&) { TickRingAnimation(); });
        }
        // 提高计时器分辨率，否则 8ms interval 实际约 15.6ms。
        timeBeginPeriod(1);
        m_ringPeriodActive = true;
        m_ringTimer.Stop();
        m_ringTimer.Start();
    }

    void MainWindow::TickRingAnimation()
    {
        // M3 的 long2 = 500ms，圆环是焦点元素，用 emphasized-decelerate 稍微拉长到 560ms。
        constexpr double durationMs = 560.0;
        constexpr double kPi = 3.14159265358979323846;
        double t = std::min(1.0, static_cast<double>(GetTickCount64() - m_ringStartTick) / durationMs);
        double eased = EaseEmphasizedDecelerate(t);
        // 进度增长期间波浪相位整体流动，形成"流动感"；静止后停表。
        // 相位取 2π 的整数倍（这里是两圈），动画结束时 sin(θ + 4π) ≡ sin(θ)，
        // 进度弧能精确落回与轨道相同的波形，不会停在错位的相位上。
        double phase = eased * kPi * 4.0;
        for (auto const& anim : m_ringAnimations)
        {
            UpdateWavePath(anim.Arc, anim.Target * eased, anim.Amplitude, phase,
                anim.Size, anim.Thickness);
            if (anim.Label != nullptr)
            {
                int percent = static_cast<int>(std::lround(anim.Percent * eased));
                anim.Label.Text(winrt::hstring(std::to_wstring(percent)));
            }
        }
        for (auto& wave : m_waveAnimations)
        {
            double width = wave.Host != nullptr ? wave.Host.ActualWidth() : 0.0;
            const double wavelength = wave.Wavelength > 0.0
                ? wave.Wavelength : (width <= 160.0 ? 18.0 : 28.0);
            double fraction = wave.Target * eased;
            bool showDot = ShouldShowStopDot(fraction, width, wave.Height, wave.Gap);
            double trackInset = showDot ? StopDotEndInset(wave.Height) : 0.0;
            UpdateLinearWavePath(wave.Active, fraction, width, wave.Height,
                wave.Amplitude, phase, 0.0, wavelength);
            UpdateLinearWavePath(wave.Track, 1.0, width, wave.Height,
                0.0, 0.0, LinearWaveTrackStart(fraction, width, wave.Gap), wavelength,
                trackInset);
            if (wave.Label != nullptr)
            {
                int percent = static_cast<int>(std::lround(wave.Percent * eased));
                wave.Label.Text(winrt::hstring(std::to_wstring(percent)));
            }

            // 终点圆点：ζ0.6 / k420 液态弹簧，8ms 计时器一帧。
            double dotTarget = showDot ? 1.0 : 0.0;
            constexpr double dotStiffness = 420.0;
            constexpr double dotDampingRatio = 0.6;
            constexpr double dotDt = 0.008;
            double dotDamping = 2.0 * dotDampingRatio * std::sqrt(dotStiffness);
            double dotAccel = -dotStiffness * (wave.DotScale - dotTarget) -
                dotDamping * wave.DotVelocity;
            wave.DotVelocity += dotAccel * dotDt;
            wave.DotScale += wave.DotVelocity * dotDt;
            if (wave.DotScale < 0.0)
            {
                wave.DotScale = 0.0;
                wave.DotVelocity = 0.0;
            }
            ApplyStopDot(wave.Dot, wave.DotScale, showDot, width, wave.Height);
        }
        if (t >= 1.0)
        {
            StopRingAnimation();
            for (auto const& anim : m_ringAnimations)
            {
                UpdateWavePath(anim.Arc, anim.Target, anim.Amplitude, phase,
                    anim.Size, anim.Thickness);
                if (anim.Label != nullptr)
                {
                    anim.Label.Text(winrt::hstring(std::to_wstring(anim.Percent)));
                }
            }
            for (auto& wave : m_waveAnimations)
            {
                double width = wave.Host != nullptr ? wave.Host.ActualWidth() : 0.0;
                const double wavelength = wave.Wavelength > 0.0
                    ? wave.Wavelength : (width <= 160.0 ? 18.0 : 28.0);
                bool showDot = ShouldShowStopDot(wave.Target, width, wave.Height, wave.Gap);
                double trackInset = showDot ? StopDotEndInset(wave.Height) : 0.0;
                UpdateLinearWavePath(wave.Active, wave.Target, width, wave.Height,
                    wave.Amplitude, phase, 0.0, wavelength);
                UpdateLinearWavePath(wave.Track, 1.0, width, wave.Height,
                    0.0, 0.0, LinearWaveTrackStart(wave.Target, width, wave.Gap), wavelength,
                    trackInset);
                if (wave.Label != nullptr)
                {
                    wave.Label.Text(winrt::hstring(std::to_wstring(wave.Percent)));
                }

                wave.DotScale = showDot ? 1.0 : 0.0;
                wave.DotVelocity = 0.0;
                ApplyStopDot(wave.Dot, wave.DotScale, showDot, width, wave.Height);
            }
        }
    }

    void MainWindow::StopRingAnimation()
    {
        if (m_ringTimer != nullptr)
        {
            m_ringTimer.Stop();
        }
        if (m_ringPeriodActive)
        {
            timeEndPeriod(1);
            m_ringPeriodActive = false;
        }
    }

    void MainWindow::StopLowBatteryPulses()
    {
        for (auto const& anim : m_ringAnimations)
        {
            if (anim.Arc == nullptr)
            {
                continue;
            }
            try
            {
                auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(anim.Arc);
                visual.StopAnimation(L"Opacity");
                visual.Opacity(1.0f);
            }
            catch (...)
            {
            }
        }
    }

    void MainWindow::FinishRingAnimation()
    {
        StopRingAnimation();
        for (auto const& anim : m_ringAnimations)
        {
            UpdateWavePath(anim.Arc, anim.Target, anim.Amplitude, 0.0,
                anim.Size, anim.Thickness);
            if (anim.Label != nullptr)
            {
                anim.Label.Text(winrt::hstring(std::to_wstring(anim.Percent)));
            }
        }
        for (auto& wave : m_waveAnimations)
        {
            double width = wave.Host != nullptr ? wave.Host.ActualWidth() : 0.0;
            bool showDot = ShouldShowStopDot(wave.Target, width, wave.Height, wave.Gap);
            double trackInset = showDot ? StopDotEndInset(wave.Height) : 0.0;
            UpdateLinearWavePath(wave.Active, wave.Target, width, wave.Height,
                wave.Amplitude, 0.0);
            UpdateLinearWavePath(wave.Track, 1.0, width, wave.Height,
                0.0, 0.0, LinearWaveTrackStart(wave.Target, width, wave.Gap), 28.0,
                trackInset);
            if (wave.Label != nullptr)
            {
                wave.Label.Text(winrt::hstring(std::to_wstring(wave.Percent)));
            }

            wave.DotScale = showDot ? 1.0 : 0.0;
            wave.DotVelocity = 0.0;
            ApplyStopDot(wave.Dot, wave.DotScale, showDot, width, wave.Height);
        }
        StopLowBatteryPulses();
    }
}
