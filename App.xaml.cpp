#include "pch.h"

#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include "MaterialColor.h"

namespace winrt
{
    using namespace Microsoft::UI::Xaml;
}

namespace
{
    bool HasShowArgument()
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
            if (_wcsicmp(arguments[index], L"--show") == 0)
            {
                found = true;
                break;
            }
        }
        LocalFree(arguments);
        return found;
    }
}

namespace winrt::MyFinderBattery::implementation
{
    App::App()
    {
        InitializeComponent();

#if defined _DEBUG && !defined DISABLE_XAML_GENERATED_BREAK_ON_UNHANDLED_EXCEPTION
        UnhandledException([](winrt::IInspectable const&, winrt::UnhandledExceptionEventArgs const& e)
            {
                if (IsDebuggerPresent())
                {
                    auto message = e.Message();
                    (void)message;
                    __debugbreak();
                }
            });
#endif
    }

    void App::OnLaunched(winrt::LaunchActivatedEventArgs const&)
    {
        HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\MyFinderBattery.SingleInstance");
        if (mutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS)
        {
            // 托盘窗口是隐藏的顶层窗口（不是 message-only），必须从桌面顶层找。
            HWND existingTray = nullptr;
            for (int attempt = 0; attempt < 30 && existingTray == nullptr; ++attempt)
            {
                existingTray = FindWindowExW(nullptr, nullptr, L"MyFinderBattery.TrayWindow", nullptr);
                if (existingTray == nullptr)
                {
                    Sleep(100);
                }
            }
            // 互斥量存在说明已有实例；即使暂时找不到托盘窗口也不能再起一份。
            if (existingTray != nullptr)
            {
                PostMessageW(existingTray, WM_APP + 3, 0, 0);
            }
            winrt::Microsoft::UI::Xaml::Application::Current().Exit();
            return;
        }

        // 先把 M3 调色板写进资源字典，MainWindow 的 XAML 解析时就能拿到正确颜色。
        ::MyFinderBattery::Material::ApplyToResources(false);

        m_window = winrt::make<MainWindow>();
        if (HasShowArgument())
        {
            m_window.Activate();
        }
    }
}
