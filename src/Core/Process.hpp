#pragma once

#include <string>

namespace vk::engine
{
    struct ProcessResult
    {
        bool        started = false;
        int         exitCode = -1;
        std::string output;      // stdout 与 stderr 合并后的文本
    };

    // 通过 CreateProcessW 执行命令行并同步等待，捕获子进程的输出。
    // 用于调用 glslc.exe / dxc.exe。
    ProcessResult runProcessCapture(const std::wstring& commandLine);
}