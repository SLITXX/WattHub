#include "pch.h"
#include "TrayIcon.h"

#include <windowsx.h>

namespace MyFinderBattery
{
    namespace
    {
        constexpr UINT TrayCallbackMessage = WM_APP + 1;
        constexpr UINT SingleInstanceMessage = WM_APP + 3;
        constexpr wchar_t TrayWindowClass[] = L"MyFinderBattery.TrayWindow";
    }

    TrayIcon::~TrayIcon()
    {
        Remove();
        m_handler = nullptr;
    }

    bool TrayIcon::Create(Handler handler)
    {
        m_handler = std::move(handler);

        HINSTANCE instance = GetModuleHandleW(nullptr);
        if (!m_classRegistered)
        {
            WNDCLASSEXW windowClass{};
            windowClass.cbSize = sizeof(windowClass);
            windowClass.lpfnWndProc = &TrayIcon::WindowProc;
            windowClass.hInstance = instance;
            windowClass.lpszClassName = TrayWindowClass;
            if (!RegisterClassExW(&windowClass))
            {
                return false;
            }
            m_classRegistered = true;
        }

        // 必须是隐藏的顶层窗口，message-only 窗口收不到 explorer 广播的
        // TaskbarCreated 消息。窗口全程不 Show，也不设 WS_EX_APPWINDOW，
        // 因此不会出现在任务栏或 Alt+Tab 里。
        m_window = CreateWindowExW(0, TrayWindowClass, L"", WS_POPUP, 0, 0, 0, 0,
            nullptr, nullptr, instance, this);
        if (m_window == nullptr)
        {
            return false;
        }

        m_taskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");
        return true;
    }

    int TrayIcon::AddIcon(HICON icon, std::wstring const& tip)
    {
        if (m_window == nullptr || icon == nullptr)
        {
            return 0;
        }

        Item item{};
        item.Data.cbSize = sizeof(NOTIFYICONDATAW);
        item.Data.hWnd = m_window;
        item.Data.uID = m_nextId++;
        item.Data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        item.Data.uCallbackMessage = TrayCallbackMessage;
        item.Data.hIcon = icon;
        wcsncpy_s(item.Data.szTip, tip.c_str(), _TRUNCATE);

        item.Added = Shell_NotifyIconW(NIM_ADD, &item.Data) != FALSE;
        if (item.Added)
        {
            item.Data.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &item.Data);
        }

        int id = static_cast<int>(item.Data.uID);
        m_items.push_back(item);
        if (item.Added)
        {
            RequestRectUpdate(id);
        }
        return item.Added ? id : 0;
    }

    TrayIcon::Item* TrayIcon::Find(int iconId)
    {
        for (auto& item : m_items)
        {
            if (static_cast<int>(item.Data.uID) == iconId)
            {
                return &item;
            }
        }
        return nullptr;
    }

    bool TrayIcon::UpdateIcon(int iconId, HICON icon, std::wstring const& tip)
    {
        Item* item = Find(iconId);
        if (item == nullptr || !item->Added || icon == nullptr)
        {
            return false;
        }
        item->Data.hIcon = icon;
        wcsncpy_s(item->Data.szTip, tip.c_str(), _TRUNCATE);
        item->Data.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        bool ok = Shell_NotifyIconW(NIM_MODIFY, &item->Data) != FALSE;
        item->Data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        if (ok)
        {
            RequestRectUpdate(iconId);
        }
        return ok;
    }

    bool TrayIcon::ShowBalloon(std::wstring const& title, std::wstring const& text, DWORD flags)
    {
        Item* item = nullptr;
        for (auto& candidate : m_items)
        {
            if (candidate.Added)
            {
                item = &candidate;
                break;
            }
        }
        if (item == nullptr)
        {
            return false;
        }
        auto previousFlags = item->Data.uFlags;
        item->Data.uFlags = NIF_INFO;
        item->Data.dwInfoFlags = flags;
        wcsncpy_s(item->Data.szInfoTitle, title.c_str(), _TRUNCATE);
        wcsncpy_s(item->Data.szInfo, text.c_str(), _TRUNCATE);
        bool ok = Shell_NotifyIconW(NIM_MODIFY, &item->Data) != FALSE;
        item->Data.uFlags = previousFlags;
        return ok;
    }

    void TrayIcon::RemoveIcon(int iconId)
    {
        for (auto it = m_items.begin(); it != m_items.end(); ++it)
        {
            if (static_cast<int>(it->Data.uID) == iconId)
            {
                if (it->Added)
                {
                    Shell_NotifyIconW(NIM_DELETE, &it->Data);
                }
                InvalidateRect(it->Data.uID);
                m_items.erase(it);
                return;
            }
        }
    }

    void TrayIcon::RemoveAllIcons()
    {
        for (auto& item : m_items)
        {
            if (item.Added)
            {
                Shell_NotifyIconW(NIM_DELETE, &item.Data);
            }
        }
        m_items.clear();
        std::lock_guard<std::mutex> lock(m_rectCache->Mutex);
        m_rectCache->Rects.clear();
    }

    void TrayIcon::InvalidateRect(UINT iconId)
    {
        std::lock_guard<std::mutex> lock(m_rectCache->Mutex);
        m_rectCache->Rects.erase(iconId);
    }

    void TrayIcon::RequestRectUpdate(int iconId)
    {
        if (m_window == nullptr)
        {
            return;
        }

        std::vector<UINT> ids;
        for (auto const& item : m_items)
        {
            if (!item.Added)
            {
                continue;
            }
            if (iconId == 0 || static_cast<int>(item.Data.uID) == iconId)
            {
                ids.push_back(item.Data.uID);
            }
        }
        if (ids.empty())
        {
            return;
        }

        // 后台线程查询，结果写进缓存；失败就保留旧值，UI 侧永远不阻塞。
        HWND window = m_window;
        auto cache = m_rectCache;
        std::thread([window, cache, ids]()
        {
            for (UINT id : ids)
            {
                NOTIFYICONIDENTIFIER identifier{};
                identifier.cbSize = sizeof(identifier);
                identifier.hWnd = window;
                identifier.uID = id;
                RECT rect{};
                if (SUCCEEDED(Shell_NotifyIconGetRect(&identifier, &rect)))
                {
                    std::lock_guard<std::mutex> lock(cache->Mutex);
                    cache->Rects[id] = rect;
                }
            }
        }).detach();
    }

    bool TrayIcon::TryGetCachedRect(int iconId, RECT& rect) const
    {
        std::lock_guard<std::mutex> lock(m_rectCache->Mutex);
        auto found = m_rectCache->Rects.find(static_cast<UINT>(iconId));
        if (found == m_rectCache->Rects.end())
        {
            return false;
        }
        rect = found->second;
        return true;
    }

    bool TrayIcon::LastClickPoint(POINT& point) const
    {
        if (m_lastClickTick == 0 || GetTickCount64() - m_lastClickTick > 3000)
        {
            return false;
        }
        point = m_lastClickPoint;
        return true;
    }

    void TrayIcon::Remove()
    {
        RemoveAllIcons();
        if (m_window != nullptr)
        {
            DestroyWindow(m_window);
            m_window = nullptr;
        }
    }

    int TrayIcon::FirstIconId() const
    {
        return m_items.empty() ? 0 : static_cast<int>(m_items.front().Data.uID);
    }

    bool TrayIcon::GetRect(int iconId, RECT& rect) const
    {
        const Item* found = nullptr;
        for (auto const& item : m_items)
        {
            if (static_cast<int>(item.Data.uID) == iconId && item.Added)
            {
                found = &item;
                break;
            }
        }
        if (found == nullptr)
        {
            return false;
        }

        NOTIFYICONIDENTIFIER identifier{};
        identifier.cbSize = sizeof(identifier);
        identifier.hWnd = found->Data.hWnd;
        identifier.uID = found->Data.uID;
        return SUCCEEDED(Shell_NotifyIconGetRect(&identifier, &rect));
    }

    LRESULT CALLBACK TrayIcon::WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
    {
        auto self = reinterpret_cast<TrayIcon*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE)
        {
            auto create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
            return TRUE;
        }
        if (self != nullptr && self->m_taskbarCreatedMessage != 0 &&
            message == self->m_taskbarCreatedMessage)
        {
            self->ReAddAll();
            return 0;
        }
        if (message == TrayCallbackMessage && self != nullptr)
        {
            self->HandleNotification(wparam, lparam);
            return 0;
        }
        if (message == SingleInstanceMessage && self != nullptr)
        {
            if (self->m_handler)
            {
                self->m_handler(TrayEvent::Show, 0);
            }
            return 0;
        }
        if (message == WM_DEVICECHANGE && self != nullptr)
        {
            // USB/音频设备增删：由 MainWindow 去抖后只查一次，避免空闲定时唤醒耳机。
            if (self->m_handler)
            {
                self->m_handler(TrayEvent::DeviceChange, 0);
            }
            return TRUE;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    void TrayIcon::ReAddAll()
    {
        // explorer 重启后通知区域是空的，之前加过的图标需要重新注册。
        // 句柄由 TrayIconRenderer 持有，进程未退出时仍然有效。
        for (auto& item : m_items)
        {
            if (!item.Added)
            {
                continue;
            }
            item.Added = Shell_NotifyIconW(NIM_ADD, &item.Data) != FALSE;
            if (item.Added)
            {
                item.Data.uVersion = NOTIFYICON_VERSION_4;
                Shell_NotifyIconW(NIM_SETVERSION, &item.Data);
            }
        }
        RequestRectUpdate(0);
    }

    void TrayIcon::HandleNotification(WPARAM wparam, LPARAM lparam)
    {
        UINT notification = LOWORD(lparam);
        int iconId = static_cast<int>(HIWORD(lparam));

        // NOTIFYICON_VERSION_4：wParam 低/高 16 位是光标坐标。
        POINT cursor{ GET_X_LPARAM(wparam), GET_Y_LPARAM(wparam) };
        if (cursor.x != 0 || cursor.y != 0)
        {
            m_lastClickPoint = cursor;
            m_lastClickTick = GetTickCount64();
        }
        if (notification == NIN_POPUPOPEN)
        {
            if (m_handler)
            {
                m_handler(TrayEvent::HoverEnter, iconId);
            }
        }
        else if (notification == NIN_POPUPCLOSE)
        {
            if (m_handler)
            {
                m_handler(TrayEvent::HoverLeave, iconId);
            }
        }
        else if (notification == NIN_BALLOONUSERCLICK)
        {
            if (m_handler)
            {
                m_handler(TrayEvent::Show, static_cast<int>(LOWORD(wparam)));
            }
        }
        else if (notification == WM_LBUTTONUP || notification == NIN_SELECT || notification == NIN_KEYSELECT)
        {
            if (m_handler)
            {
                m_handler(TrayEvent::LeftClick, iconId);
            }
        }
        else if (notification == WM_RBUTTONUP || notification == WM_CONTEXTMENU)
        {
            if (m_handler)
            {
                m_handler(TrayEvent::RightClick, iconId);
            }
        }
    }
}
