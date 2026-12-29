#include "pch.h"
#include "HoverWindow.xaml.h"

#if __has_include("HoverWindow.g.cpp")
#include "HoverWindow.g.cpp"
#endif

#include <cmath>
#include <algorithm>
#include <limits>

namespace Mux = winrt::Microsoft::UI::Xaml;
namespace Controls = winrt::Microsoft::UI::Xaml::Controls;
namespace Shapes = winrt::Microsoft::UI::Xaml::Shapes;

namespace
{
    winrt::MyFinderBattery::HoverWindow g_hover{ nullptr };
    std::vector<MyFinderBattery::Models::DeviceInfo> g_devices;
    winrt::Microsoft::UI::Composition::SystemBackdrops::DesktopAcrylicController g_acrylic{ nullptr };
    winrt::Microsoft::UI::Composition::SystemBackdrops::SystemBackdropConfiguration g_acrylicConfig{ nullptr };
    bool g_acrylicReady{ false };
    winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer g_hoverHideTimer{ nullptr };

    Mux::Style LookupStyle(wchar_t const* key)
    {
        return Mux::Application::Current().Resources().Lookup(winrt::box_value(winrt::hstring(key))).as<Mux::Style>();
    }

    Mux::Media::Brush LookupBrush(wchar_t const* key)
    {
        return Mux::Application::Current().Resources().Lookup(winrt::box_value(winrt::hstring(key))).as<Mux::Media::Brush>();
    }

    wchar_t const* GlyphForKind(std::wstring const& kind)
    {
        if (kind == L"mouse") return L"\uE962";
        if (kind == L"keyboard") return L"\uE765";
        if (kind == L"headset") return L"\uE7F6";
        if (kind == L"gamepad") return L"\uE7FC";
        return L"\uE772";
    }

    Shapes::Path CreateArc(double fraction, Mux::Media::Brush const& stroke)
    {
        constexpr double size = 28.0;
        constexpr double thickness = 3.0;
        constexpr double radius = (size - thickness) / 2.0;
        constexpr double center = size / 2.0;
        fraction = std::clamp(fraction, 0.0, 0.9999);
        double angle = (-90.0 + 360.0 * fraction) * 3.14159265358979323846 / 180.0;
        Mux::Media::PathFigure figure;
        figure.StartPoint(winrt::Windows::Foundation::Point{ static_cast<float>(center), static_cast<float>(center - radius) });
        figure.IsClosed(false);
        figure.IsFilled(false);
        Mux::Media::ArcSegment arc;
        arc.Point(winrt::Windows::Foundation::Point{
            static_cast<float>(center + radius * std::cos(angle)),
            static_cast<float>(center + radius * std::sin(angle)) });
        arc.Size(winrt::Windows::Foundation::Size{ static_cast<float>(radius), static_cast<float>(radius) });
        arc.IsLargeArc(fraction > 0.5);
        arc.SweepDirection(Mux::Media::SweepDirection::Clockwise);
        figure.Segments().Append(arc);
        Mux::Media::PathGeometry geometry;
        geometry.Figures().Append(figure);
        Shapes::Path path;
        path.Data(geometry);
        path.Stroke(stroke);
        path.StrokeThickness(thickness);
        path.StrokeStartLineCap(Mux::Media::PenLineCap::Round);
        path.StrokeEndLineCap(Mux::Media::PenLineCap::Round);
        return path;
    }
}

namespace winrt::MyFinderBattery::implementation
{
    using namespace ::MyFinderBattery;

    HoverWindow::HoverWindow()
    {
        InitializeComponent();
        Title(L"Watt Hub");
        if (auto presenter = AppWindow().Presenter().try_as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>())
        {
            presenter.SetBorderAndTitleBar(false, false);
            presenter.IsResizable(false);
            presenter.IsMaximizable(false);
            presenter.IsMinimizable(false);
        }
        AppWindow().IsShownInSwitchers(false);
        HWND hwnd = nullptr;
        Mux::Window window = *this;
        window.as<IWindowNative>()->get_WindowHandle(&hwnd);
        LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
        constexpr DWORD DwmWindowCornerPreference = 33;
        constexpr DWORD DwmWindowCornerRound = 2;
        DWORD corner = DwmWindowCornerRound;
        DwmSetWindowAttribute(hwnd, DwmWindowCornerPreference, &corner, sizeof(corner));
        constexpr DWORD DwmWindowBorderColor = 34;
        constexpr DWORD DwmColorNone = 0xFFFFFFFE;
        DWORD noBorder = DwmColorNone;
        DwmSetWindowAttribute(hwnd, DwmWindowBorderColor, &noBorder, sizeof(noBorder));
    }

    void HoverWindow::SetDevices(std::vector<Models::DeviceInfo> const& devices)
    {
        m_devices = devices;
        Rebuild();
    }

    void HoverWindow::Rebuild()
    {
        HoverList().Children().Clear();
        for (auto const& device : m_devices)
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
            name.Foreground(LookupBrush(L"TextFillColorPrimaryBrush"));
            name.TextTrimming(Mux::TextTrimming::CharacterEllipsis);
            name.VerticalAlignment(Mux::VerticalAlignment::Center);
            row.Children().Append(name);

            Controls::TextBlock percent;
            percent.Text(winrt::hstring(device.Percent >= 0 ? std::to_wstring(device.Percent) + L"%" : L"--"));
            percent.FontSize(12);
            percent.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
            percent.Foreground(LookupBrush(device.Percent >= 0 && device.Percent < 20 ? L"BatteryLowBrush" : L"TextFillColorPrimaryBrush"));
            percent.VerticalAlignment(Mux::VerticalAlignment::Center);
            Controls::Grid::SetColumn(percent, 1);
            row.Children().Append(percent);

            row.Padding(Mux::Thickness{ 4, 4, 4, 4 });
            HoverList().Children().Append(row);
        }
    }
}

namespace MyFinderBattery
{
    void UpdateHoverWindow(std::vector<Models::DeviceInfo> const& devices)
    {
        g_devices = devices;
        if (g_hover != nullptr)
        {
            auto self = winrt::get_self<winrt::MyFinderBattery::implementation::HoverWindow>(g_hover);
            self->SetDevices(g_devices);
        }
    }

    void ShowHoverWindow(RECT const& anchor)
    {
        if (g_hover == nullptr)
        {
            auto projected = winrt::make<winrt::MyFinderBattery::implementation::HoverWindow>()
                .as<winrt::MyFinderBattery::HoverWindow>();
            auto self = winrt::get_self<winrt::MyFinderBattery::implementation::HoverWindow>(projected);
            self->SetDevices(g_devices);
            g_hover = projected;
        }
        if (g_devices.empty())
        {
            return;
        }

        HWND hwnd = nullptr;
        g_hover.as<IWindowNative>()->get_WindowHandle(&hwnd);
        auto self = winrt::get_self<winrt::MyFinderBattery::implementation::HoverWindow>(g_hover);
        self->Content().as<Mux::FrameworkElement>().Measure(
            winrt::Windows::Foundation::Size{ 300.0f, std::numeric_limits<float>::infinity() });
        float heightDip = self->Content().as<Mux::FrameworkElement>().DesiredSize().Height;
        if (heightDip < 60.0f)
        {
            heightDip = 60.0f;
        }

        UINT dpi = GetDpiForWindow(hwnd);
        double scale = dpi == 0 ? 1.0 : static_cast<double>(dpi) / 96.0;
        int width = static_cast<int>(std::lround(300.0 * scale));
        int height = static_cast<int>(std::lround(heightDip * scale));
        int x = anchor.right - width;
        int y = anchor.top - height - 8;

        MONITORINFO monitorInfo{};
        monitorInfo.cbSize = sizeof(monitorInfo);
        if (GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &monitorInfo))
        {
            auto const& work = monitorInfo.rcWork;
            x = std::max<int>(static_cast<int>(work.left) + 8, std::min(x, static_cast<int>(work.right) - width - 8));
            y = std::max<int>(static_cast<int>(work.top) + 8, std::min(y, static_cast<int>(work.bottom) - height - 8));
        }

        SetWindowPos(hwnd, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);

        try
        {
            using namespace winrt::Microsoft::UI::Composition::SystemBackdrops;
            if (!g_acrylicReady && DesktopAcrylicController::IsSupported())
            {
                g_acrylicConfig = SystemBackdropConfiguration();
                g_acrylicConfig.IsInputActive(true);
                g_acrylicConfig.Theme(SystemBackdropTheme::Default);
                g_acrylic = DesktopAcrylicController();
                g_acrylic.SetSystemBackdropConfiguration(g_acrylicConfig);
                auto target = g_hover.as<winrt::Microsoft::UI::Composition::ICompositionSupportsSystemBackdrop>();
                if (target != nullptr)
                {
                    g_acrylic.AddSystemBackdropTarget(target);
                    g_acrylicReady = true;
                }
            }
        }
        catch (...)
        {
        }

        int radius = static_cast<int>(std::lround(8.0 * scale));
        HRGN region = CreateRoundRectRgn(4, 4, width - 4, height - 4, radius * 2, radius * 2);
        if (region != nullptr)
        {
            SetWindowRgn(hwnd, region, TRUE);
        }

        try
        {
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(self->HoverRoot());
            auto compositor = visual.Compositor();
            visual.Opacity(0.0f);
            auto fade = compositor.CreateScalarKeyFrameAnimation();
            fade.InsertKeyFrame(1.0f, 1.0f);
            fade.Duration(std::chrono::milliseconds(140));
            visual.StartAnimation(L"Opacity", fade);
        }
        catch (...)
        {
        }
    }

    void HideHoverWindow()
    {
        if (g_hover == nullptr)
        {
            return;
        }
        HWND hwnd = nullptr;
        g_hover.as<IWindowNative>()->get_WindowHandle(&hwnd);
        if (hwnd == nullptr)
        {
            return;
        }
        try
        {
            auto self = winrt::get_self<winrt::MyFinderBattery::implementation::HoverWindow>(g_hover);
            auto visual = Mux::Hosting::ElementCompositionPreview::GetElementVisual(self->HoverRoot());
            auto compositor = visual.Compositor();
            auto fade = compositor.CreateScalarKeyFrameAnimation();
            fade.InsertKeyFrame(1.0f, 0.0f);
            fade.Duration(std::chrono::milliseconds(110));
            visual.StartAnimation(L"Opacity", fade);
        }
        catch (...)
        {
        }
        if (g_hoverHideTimer == nullptr)
        {
            g_hoverHideTimer = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread().CreateTimer();
            g_hoverHideTimer.Interval(std::chrono::milliseconds(130));
            g_hoverHideTimer.IsRepeating(false);
            g_hoverHideTimer.Tick([hwnd](auto const&, auto const&)
            {
                g_hoverHideTimer.Stop();
                ShowWindow(hwnd, SW_HIDE);
            });
        }
        g_hoverHideTimer.Stop();
        g_hoverHideTimer.Start();
    }
}
