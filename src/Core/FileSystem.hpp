#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace vk::engine
{
    using Path = std::filesystem::path;

    // UTF-8 <-> UTF-16（Win32 宽字符 API 与 std::string 之间的桥）
    std::wstring toWide(const std::string& value);
    std::string  toUtf8(const std::wstring& value);

    // 文本文件读写，统一按 UTF-8 处理，不做 BOM 写入。
    std::string readTextFile(const Path& filePath);
    bool        writeTextFile(const Path& filePath, const std::string& text);

    bool        pathExists(const Path& filePath);
    Path        executablePath();
    Path        executableDirectory();

    // 依次尝试：当前工作目录/shaders、exe 目录/shaders、exe 目录父级/shaders、
    // 源码树（CMAKE_SOURCE_DIR 的上一级）下的 shaders。全部失败时返回 cwd/shaders。
    Path resolveShaderRoot();

    // 递归列出 shaders 根目录下的 .glsl 与 .hlsl 文件，按路径排序。
    std::vector<Path> listShaderFiles(const Path& root);

    // 相对 posix 风格路径显示（日志用）
    std::string displayPath(const Path& filePath);
}