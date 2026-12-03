#pragma once

#include <Windows.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace vk::engine
{
    // 极薄的 Win32 窗口封装：只负责创建窗口、派发消息，不持有任何 Vulkan 对象。
    class Win32Window
    {
    public:
        using MessageHandler = std::function<std::optional<LRESULT>(HWND, UINT, WPARAM, LPARAM)>;

        Win32Window() = default;
        ~Win32Window();

        Win32Window(const Win32Window&) = delete;
        Win32Window& operator=(const Win32Window&) = delete;

        bool create(const std::wstring& title,
                    std::uint32_t width,
                    std::uint32_t height,
                    MessageHandler handler);

        void destroy();

        void show(int command = SW_SHOW);
        void hide();
        void setTitle(const std::wstring& title);
        void fitChild(HWND child, int x, int y, int width, int height) const;

        HWND handle() const { return m_handle; }

        std::uint32_t clientWidth() const;
        std::uint32_t clientHeight() const;

        // 由 windowProc 调用，允许外部接管消息处理
        std::optional<LRESULT> dispatch(HWND window, UINT message, WPARAM wparam, LPARAM lparam) const;

    private:
        static bool ensureWindowClass();

        HWND m_handle = nullptr;
        MessageHandler m_handler;
        static constexpr const wchar_t* kWindowClassName = L"KugaShaderStudioWindow";
    };

    // 抽出 PeekMessage 循环，两个窗口共用同一个消息队列
    bool pumpMessages();
}