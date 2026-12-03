#include "Shell/Win32Window.hpp"

#include "Core/Log.hpp"

#include <algorithm>

namespace vk::engine
{
    namespace
    {
        LRESULT CALLBACK kugaWindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
        {
            Win32Window* window = reinterpret_cast<Win32Window*>(
                ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));

            if (message == WM_NCCREATE)
            {
                const CREATESTRUCTW* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
                if (create != nullptr && create->lpCreateParams != nullptr)
                {
                    window = static_cast<Win32Window*>(create->lpCreateParams);
                    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window));
                }
            }

            if (window != nullptr)
            {
                if (const std::optional<LRESULT> handled = window->dispatch(hwnd, message, wparam, lparam);
                    handled.has_value())
                {
                    return *handled;
                }
            }

            return ::DefWindowProcW(hwnd, message, wparam, lparam);
        }
    }

    Win32Window::~Win32Window()
    {
        destroy();
    }

    bool Win32Window::ensureWindowClass()
    {
        static const bool registered = []() -> bool
        {
            WNDCLASSEXW description{};
            description.cbSize = sizeof(WNDCLASSEXW);
            description.style = CS_HREDRAW | CS_VREDRAW;
            description.lpfnWndProc = &kugaWindowProc;
            description.hInstance = ::GetModuleHandleW(nullptr);
            description.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
            description.hbrBackground = nullptr;
            description.lpszClassName = kWindowClassName;

            if (::RegisterClassExW(&description) == 0)
            {
                const DWORD error = ::GetLastError();
                if (error != ERROR_CLASS_ALREADY_EXISTS)
                {
                    logError("注册窗口类失败（错误码 %lu）", error);
                    return false;
                }
            }

            return true;
        }();

        return registered;
    }

    bool Win32Window::create(const std::wstring& title,
                             std::uint32_t width,
                             std::uint32_t height,
                             MessageHandler handler)
    {
        if (m_handle != nullptr)
        {
            return true;
        }

        if (!ensureWindowClass())
        {
            return false;
        }

        m_handler = std::move(handler);

        RECT clientRect{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
        // WS_CLIPCHILDREN：父窗口绘制时跳过子控件区域，避免抢掉预览子窗口 / EDIT 的画面
        const DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
        ::AdjustWindowRect(&clientRect, style, FALSE);

        m_handle = ::CreateWindowExW(
            0,
            kWindowClassName,
            title.c_str(),
            style,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            clientRect.right - clientRect.left,
            clientRect.bottom - clientRect.top,
            nullptr,
            nullptr,
            ::GetModuleHandleW(nullptr),
            this);

        if (m_handle == nullptr)
        {
            logError("创建窗口失败（错误码 %lu）", ::GetLastError());
            return false;
        }

        return true;
    }

    void Win32Window::destroy()
    {
        if (m_handle != nullptr && ::IsWindow(m_handle))
        {
            ::DestroyWindow(m_handle);
        }

        m_handle = nullptr;
    }

    void Win32Window::show(int command)
    {
        if (m_handle != nullptr)
        {
            ::ShowWindow(m_handle, command);
            ::SetForegroundWindow(m_handle);
        }
    }

    void Win32Window::hide()
    {
        if (m_handle != nullptr)
        {
            ::ShowWindow(m_handle, SW_HIDE);
        }
    }

    void Win32Window::setTitle(const std::wstring& title)
    {
        if (m_handle != nullptr)
        {
            ::SetWindowTextW(m_handle, title.c_str());
        }
    }

    void Win32Window::fitChild(HWND child, int x, int y, int width, int height) const
    {
        if (m_handle != nullptr && child != nullptr)
        {
            ::MoveWindow(child, x, y, std::max(width, 1), std::max(height, 1), TRUE);
        }
    }

    std::uint32_t Win32Window::clientWidth() const
    {
        RECT rect{};
        if (m_handle != nullptr && ::GetClientRect(m_handle, &rect))
        {
            return static_cast<std::uint32_t>(std::max<LONG>(rect.right - rect.left, 1));
        }

        return 0;
    }

    std::uint32_t Win32Window::clientHeight() const
    {
        RECT rect{};
        if (m_handle != nullptr && ::GetClientRect(m_handle, &rect))
        {
            return static_cast<std::uint32_t>(std::max<LONG>(rect.bottom - rect.top, 1));
        }

        return 0;
    }

    std::optional<LRESULT> Win32Window::dispatch(HWND window, UINT message, WPARAM wparam, LPARAM lparam) const
    {
        if (m_handler)
        {
            return m_handler(window, message, wparam, lparam);
        }

        return std::nullopt;
    }

    bool pumpMessages()
    {
        MSG message{};
        while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0)
        {
            if (message.message == WM_QUIT)
            {
                return false;
            }

            ::TranslateMessage(&message);
            ::DispatchMessageW(&message);
        }

        return true;
    }
}