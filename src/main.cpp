#include "App.hpp"

#include "Core/FileSystem.hpp"
#include "Core/Log.hpp"
#include "Core/LogBridge.hpp"

#include <Windows.h>

#include <exception>
#include <filesystem>
#include <string>
#include <system_error>

namespace
{
    // 控制台代码页统一成 UTF-8：源码是 UTF-8（/utf-8 编译），
    // 不改这一步 CMD 里中文必然乱码。
    // GUI 子系统（/SUBSYSTEM:WINDOWS）没有控制台，GetConsoleWindow() 返回空，
    // 这里直接跳过，既不会弹窗也不会调无效句柄。
    void configureConsole()
    {
        if (::GetConsoleWindow() == nullptr)
        {
            return;
        }

        ::SetConsoleOutputCP(CP_UTF8);
        ::SetConsoleCP(CP_UTF8);

        // 让控制台窗口标题也能正常显示中文
        ::SetConsoleTitleW(L"Kuga Shader Studio 日志");
    }

    // 日志文件落到可执行文件旁边的 log\ 目录，由 UncleDon-Logger 负责写入
    void openLogFile()
    {
        std::error_code error;
        const std::filesystem::path logDirectory = vk::engine::executableDirectory() / L"log";
        std::filesystem::create_directories(logDirectory, error);
        if (error)
        {
            return;
        }

        const std::filesystem::path logFile = logDirectory / L"kuga_shader_studio";

        // 库默认轮转阈值 1024 字节，一次启动就会切文件；调到 8 MB
        vk::engine::detail::setExternalLogMaxSize(8 * 1024 * 1024);
        vk::engine::detail::openExternalLogFile(vk::engine::toUtf8(logFile.wstring()));
    }
} // namespace

int main()
{
    configureConsole();
    openLogFile();

    logInfo("Kuga Shader Studio 启动（Vulkan 学习编辑器）");

    try
    {
        vk::engine::App application;

        if (!application.initialize())
        {
            logError("初始化失败，进程退出");
            application.shutdown();
            return 1;
        }

        application.run();
        application.shutdown();
    }
    catch (const std::exception& error)
    {
        logError("未捕获异常：%s", error.what());
        vk::engine::detail::closeExternalLogFile();
        return 1;
    }

    logInfo("Kuga Shader Studio 退出");
    return 0;
}