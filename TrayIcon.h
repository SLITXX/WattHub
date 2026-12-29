#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <windows.h>

namespace MyFinderBattery
{
    enum class TrayEvent
    {
        LeftClick,
        RightClick,
        Show,
        HoverEnter,
        HoverLeave,
        DeviceChange,
    };

    class TrayIcon
    {
    public:
        using Handler = std::function<void(TrayEvent, int iconId)>;

        TrayIcon() = default;
        ~TrayIcon();

        TrayIcon(TrayIcon const&) = delete;
        TrayIcon& operator=(TrayIcon const&) = delete;

        bool Create(Handler handler);
        int AddIcon(HICON icon, std::wstring const& tip);
        bool UpdateIcon(int iconId, HICON icon, std::wstring const& tip);
        void RemoveIcon(int iconId);
        void RemoveAllIcons();
        void Remove();
        bool ShowBalloon(std::wstring const& title, std::wstring const& text,
            DWORD flags = NIIF_INFO);
        bool GetRect(int iconId, RECT& rect) const;
        // UI 线程绝不直接调用 GetRect：Shell_NotifyIconGetRect 是同步跨进程调用，
        // explorer 忙的时候会卡上几百毫秒。改读后台线程刷新的缓存。
        bool TryGetCachedRect(int iconId, RECT& rect) const;
        void RequestRectUpdate(int iconId = 0);
        // NOTIFYICON_VERSION_4 的托盘回调里 wParam 带光标坐标，点击瞬间记下来，
        // 打开面板时可以直接当锚点，省掉一次 Shell 查询。
        bool LastClickPoint(POINT& point) const;
        int FirstIconId() const;
        HWND WindowHandle() const { return m_window; }

    private:
        struct Item
        {
            NOTIFYICONDATAW Data{};
            bool Added{ false };
        };

        struct RectCache
        {
            std::mutex Mutex;
            std::map<UINT, RECT> Rects;
        };

        static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
        void HandleNotification(WPARAM wparam, LPARAM lparam);
        void ReAddAll();
        void InvalidateRect(UINT iconId);
        Item* Find(int iconId);

        HWND m_window{ nullptr };
        bool m_classRegistered{ false };
        UINT m_nextId{ 1 };
        UINT m_taskbarCreatedMessage{ 0 };
        std::vector<Item> m_items;
        Handler m_handler;
        std::shared_ptr<RectCache> m_rectCache{ std::make_shared<RectCache>() };
        POINT m_lastClickPoint{};
        uint64_t m_lastClickTick{ 0 };
    };
}
