#pragma once

#include <atomic>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

#include <Windows.h>

namespace vk::engine
{
    using Path = std::filesystem::path;

    // 用 ReadDirectoryChangesW 递归监听 shader 根目录。
    // 采用 overlapped 事件 + 独立线程，takeChanges() 由渲染循环每帧非阻塞调用。
    class ShaderWatcher
    {
    public:
        ShaderWatcher() = default;
        ~ShaderWatcher();

        ShaderWatcher(const ShaderWatcher&) = delete;
        ShaderWatcher& operator=(const ShaderWatcher&) = delete;

        bool watch(const Path& directory);
        void stop();

        // 取出自上次调用以来发生变化的文件（去重、去临时文件）。
        std::vector<Path> takeChanges();

        bool running() const { return m_running.load(); }
        const Path& directory() const { return m_directory; }

    private:
        void run();

        Path m_directory;
        HANDLE m_directoryHandle = static_cast<HANDLE>(INVALID_HANDLE_VALUE);
        HANDLE m_changeEvent = nullptr;
        HANDLE m_stopEvent = nullptr;

        std::thread m_thread;
        std::atomic<bool> m_running{ false };

        std::mutex m_mutex;
        std::vector<Path> m_pending;
    };
}