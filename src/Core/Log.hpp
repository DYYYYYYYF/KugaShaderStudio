#pragma once

#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

#include "Core/LogBridge.hpp"

// 引擎统一日志出口，双路输出：
//   1) 控制台：LogBridge.cpp 用 WriteConsoleW 输出宽字符，中文不受代码页 / 字体影响；
//   2) 文件：转发给 UncleDon-Logger 单例，UTF-8 落盘。
// 对外只暴露 logDebug / logInfo / logWarning / logError 四个宏，
// 用宏是为了让 __FILE__ / __LINE__ 指向真实调用点，而不是这个头文件。
namespace vk::engine
{
    namespace detail
    {
        // 与 Log::Logger::Level 取值一致
        inline constexpr int kLevelDebug = 0;
        inline constexpr int kLevelInfo = 1;
        inline constexpr int kLevelWarn = 2;
        inline constexpr int kLevelError = 3;

        inline std::string formatMessage(const char* format, std::va_list args)
        {
            std::va_list probe;
            va_copy(probe, args);
            const int required = std::vsnprintf(nullptr, 0, format, probe);
            va_end(probe);

            if (required <= 0)
            {
                return std::string();
            }

            std::vector<char> buffer(static_cast<std::size_t>(required) + 1, '\0');
            std::vsnprintf(buffer.data(), buffer.size(), format, args);
            return std::string(buffer.data(), static_cast<std::size_t>(required));
        }

        inline void logAt(int level, const char* file, int line, const char* format, ...)
        {
            const char* tag = "info";
            switch (level)
            {
            case kLevelDebug:
                tag = "debug";
                break;
            case kLevelWarn:
                tag = "warn";
                break;
            case kLevelError:
                tag = "error";
                break;
            default:
                break;
            }

            std::va_list args;
            va_start(args, format);
            const std::string message = formatMessage(format, args);
            va_end(args);

            writeConsoleLine(std::string("[") + tag + "] " + message + "\n");
            writeExternalLog(level, file, line, message);
        }
    } // namespace detail
} // namespace vk::engine

#define logDebug(...) ::vk::engine::detail::logAt(::vk::engine::detail::kLevelDebug, __FILE__, __LINE__, __VA_ARGS__)
#define logInfo(...) ::vk::engine::detail::logAt(::vk::engine::detail::kLevelInfo, __FILE__, __LINE__, __VA_ARGS__)
#define logWarning(...) ::vk::engine::detail::logAt(::vk::engine::detail::kLevelWarn, __FILE__, __LINE__, __VA_ARGS__)
#define logError(...) ::vk::engine::detail::logAt(::vk::engine::detail::kLevelError, __FILE__, __LINE__, __VA_ARGS__)