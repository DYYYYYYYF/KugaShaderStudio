#include "Core/LogBridge.hpp"

#include <cstdio>
#include <windows.h>

#ifdef KUGA_HAS_UNCLE_LOGGER

// <Windows.h> 会把 ERROR 定义成 0，和 Log::Logger::Level::ERROR 撞车。
// 本编译单元不包含 Windows.h，这里先摘掉以防上游头文件带进来。
#ifdef ERROR
#undef ERROR
#endif

// Logger.hpp 的 UL_* 宏体里引用了 ERROR 标识符，此处不使用这些宏
#include "Logger.hpp"

#endif // KUGA_HAS_UNCLE_LOGGER

namespace vk::engine::detail
{
    void openExternalLogFile(const std::string& basePathWithoutExtension)
    {
#ifdef KUGA_HAS_UNCLE_LOGGER
        ::Log::Logger::getInstance()->open(basePathWithoutExtension, std::ios::app);
#else
        (void)basePathWithoutExtension;
#endif
    }

    void writeExternalLog(int level, const char* file, int line, const std::string& message)
    {
#ifdef KUGA_HAS_UNCLE_LOGGER
        // 统一用 "%s" 作格式串，避免日志正文里的 % 被二次解析
        ::Log::Logger::getInstance()->log(static_cast<::Log::Logger::Level>(level),
                                          file,
                                          line,
                                          "%s",
                                          message.c_str());
#else
        (void)level;
        (void)file;
        (void)line;
        (void)message;
#endif
    }

    void setExternalLogMaxSize(int byteCount)
    {
#ifdef KUGA_HAS_UNCLE_LOGGER
        ::Log::Logger::getInstance()->setMaxSize(byteCount);
#else
        (void)byteCount;
#endif
    }

    void closeExternalLogFile()
    {
#ifdef KUGA_HAS_UNCLE_LOGGER
        ::Log::Logger::getInstance()->close();
#endif
    }

    void writeConsoleLine(const std::string& text)
    {
        // 控制台句柄可用时走 WriteConsoleW：
        // 只设置 SetConsoleOutputCP(CP_UTF8) 时，中文还会受「控制台字体」影响而变乱码，
        // 宽字符 API 由系统负责转换，最稳。
        const HANDLE console = ::GetStdHandle(STD_OUTPUT_HANDLE);
        if (console != nullptr && console != INVALID_HANDLE_VALUE)
        {
            DWORD consoleMode = 0;
            if (::GetConsoleMode(console, &consoleMode))
            {
                const int length = static_cast<int>(text.size());
                const int wideLength = ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), length, nullptr, 0);

                if (wideLength > 0)
                {
                    std::wstring wide(static_cast<std::size_t>(wideLength), L'\0');
                    ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), length, wide.data(), wideLength);

                    DWORD written = 0;
                    ::WriteConsoleW(console, wide.c_str(), static_cast<DWORD>(wide.size()), &written, nullptr);
                    return;
                }
            }
        }

        // stdout 被重定向到文件 / 管道时退回字节流，内容仍是 UTF-8
        std::fwrite(text.data(), 1, text.size(), stdout);
        std::fflush(stdout);
    }
} // namespace vk::engine::detail