#pragma once

#include <string>

// UncleDon-Logger 的桥接层。
//
// 为什么不直接在 Log.hpp 里 include "Logger.hpp"：
// 那个头文件把枚举成员命名为 ERROR，而 <Windows.h>（wingdi.h）把 ERROR 定义成 0，
// 一旦两者出现在同一个编译单元，`Log::Logger::ERROR` 会被替换成 `Log::Logger::0`。
// 因此 Logger.hpp 只允许在 LogBridge.cpp 里出现，其余模块只看这份纯函数声明。
namespace vk::engine::detail
{
    // basePathWithoutExtension：不含 .log 后缀的路径，库内部会自己拼上 .log
    void openExternalLogFile(const std::string& basePathWithoutExtension);

    // level 取值与 Log::Logger::Level 一致：0=DEBUG 1=INFO 2=WARN 3=ERROR
    void writeExternalLog(int level, const char* file, int line, const std::string& message);

    // 轮转阈值（字节）。库默认只有 1024，一次启动就会切文件。
    void setExternalLogMaxSize(int byteCount);

    void closeExternalLogFile();

    // 控制台输出。实现放在 .cpp 里（那里才 include <Windows.h>），
    // 用 WriteConsoleW 走宽字符，绕开代码页与控制台字体导致的乱码。
    void writeConsoleLine(const std::string& text);
} // namespace vk::engine::detail