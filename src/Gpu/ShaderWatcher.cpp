#include "Gpu/ShaderWatcher.hpp"

#include "Core/Log.hpp"

#include <algorithm>
#include <system_error>
#include <vector>

namespace vk::engine
{
    namespace
    {
        constexpr DWORD changeBufferSize = 32 * 1024;

        bool isIgnorableFile(const std::wstring& fileName)
        {
            if (fileName.empty())
            {
                return true;
            }

            // 编辑器的临时文件 / 备份文件
            if (fileName.find(L'~') != std::wstring::npos)
            {
                return true;
            }

            const std::filesystem::path candidate(fileName);
            const std::wstring extension = candidate.extension().wstring();
            return extension == L".tmp" || extension == L".swp" || extension == L".bak";
        }
    }

    ShaderWatcher::~ShaderWatcher()
    {
        stop();
    }

    bool ShaderWatcher::watch(const Path& directory)
    {
        stop();

        if (!std::filesystem::is_directory(directory))
        {
            logError("Shader 目录不存在：%s", directory.string().c_str());
            return false;
        }

        m_directory = directory;

        m_directoryHandle = ::CreateFileW(
            m_directory.wstring().c_str(),
            FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
            nullptr);

        if (m_directoryHandle == INVALID_HANDLE_VALUE)
        {
            logError("打开目录失败（错误码 %lu）：%s", ::GetLastError(), directory.string().c_str());
            return false;
        }

        m_changeEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
        m_stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);

        if (m_changeEvent == nullptr || m_stopEvent == nullptr)
        {
            logError("创建监听事件失败（错误码 %lu）", ::GetLastError());
            stop();
            return false;
        }

        m_running.store(true);
        m_thread = std::thread(&ShaderWatcher::run, this);

        logInfo("已开始监听 shader 目录：%s", m_directory.string().c_str());
        return true;
    }

    void ShaderWatcher::stop()
    {
        m_running.store(false);

        if (m_stopEvent != nullptr)
        {
            ::SetEvent(m_stopEvent);
        }

        if (m_thread.joinable())
        {
            m_thread.join();
        }

        if (m_changeEvent != nullptr)
        {
            ::CloseHandle(m_changeEvent);
            m_changeEvent = nullptr;
        }

        if (m_stopEvent != nullptr)
        {
            ::CloseHandle(m_stopEvent);
            m_stopEvent = nullptr;
        }

        if (m_directoryHandle != INVALID_HANDLE_VALUE && m_directoryHandle != nullptr)
        {
            ::CloseHandle(m_directoryHandle);
            m_directoryHandle = static_cast<HANDLE>(INVALID_HANDLE_VALUE);
        }
    }

    void ShaderWatcher::run()
    {
        std::vector<BYTE> buffer(changeBufferSize);

        while (m_running.load())
        {
            OVERLAPPED overlapped{};
            overlapped.hEvent = m_changeEvent;
            ::ResetEvent(m_changeEvent);

            const BOOL started = ::ReadDirectoryChangesW(
                m_directoryHandle,
                buffer.data(),
                static_cast<DWORD>(buffer.size()),
                TRUE, // 递归子目录
                FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE,
                nullptr,
                &overlapped,
                nullptr);

            if (!started)
            {
                logError("ReadDirectoryChangesW 失败（错误码 %lu）", ::GetLastError());
                return;
            }

            HANDLE waitHandles[2] = { m_changeEvent, m_stopEvent };
            const DWORD waitResult = ::WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);

            if (waitResult == WAIT_OBJECT_0 + 1)
            {
                ::CancelIo(m_directoryHandle);
                break;
            }

            if (waitResult != WAIT_OBJECT_0)
            {
                logWarning("等待目录变化失败（结果 %lu）", waitResult);
                break;
            }

            DWORD bytesTransferred = 0;
            if (!::GetOverlappedResult(m_directoryHandle, &overlapped, &bytesTransferred, FALSE))
            {
                continue;
            }

            if (bytesTransferred == 0)
            {
                continue;
            }

            const BYTE* cursor = buffer.data();
            {
                std::lock_guard<std::mutex> guard(m_mutex);

                while (true)
                {
                    const FILE_NOTIFY_INFORMATION* information =
                        reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(cursor);

                    std::wstring relativeName(information->FileName,
                                              information->FileNameLength / sizeof(wchar_t));

                    if (!isIgnorableFile(relativeName))
                    {
                        const Path changed = m_directory / Path(relativeName);
                        const bool known = std::find(m_pending.begin(), m_pending.end(), changed) != m_pending.end();
                        if (!known)
                        {
                            m_pending.push_back(changed);
                        }
                    }

                    if (information->NextEntryOffset == 0)
                    {
                        break;
                    }

                    cursor += information->NextEntryOffset;
                }
            }
        }
    }

    std::vector<Path> ShaderWatcher::takeChanges()
    {
        std::vector<Path> changed;
        {
            std::lock_guard<std::mutex> guard(m_mutex);
            changed.swap(m_pending);
        }
        return changed;
    }
}