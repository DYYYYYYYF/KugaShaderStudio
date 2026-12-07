#include "Core/FileSystem.hpp"

#include "Core/Log.hpp"

#include <Windows.h>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <system_error>

namespace vk::engine
{
    namespace
    {
        std::string narrowFromWide(const std::wstring& value)
        {
            if (value.empty())
            {
                return std::string();
            }

            const int required = ::WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
                                                        nullptr, 0, nullptr, nullptr);
            if (required <= 0)
            {
                return std::string();
            }

            std::string result(static_cast<std::size_t>(required), '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
                                  result.data(), required, nullptr, nullptr);
            return result;
        }

        std::wstring wideFromNarrow(const std::string& value)
        {
            if (value.empty())
            {
                return std::wstring();
            }

            const int required = ::MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
                                                        nullptr, 0);
            if (required <= 0)
            {
                return std::wstring();
            }

            std::wstring result(static_cast<std::size_t>(required), L'\0');
            ::MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
                                  result.data(), required);
            return result;
        }
    }

    std::wstring toWide(const std::string& value)
    {
        return wideFromNarrow(value);
    }

    std::string toUtf8(const std::wstring& value)
    {
        return narrowFromWide(value);
    }

    std::string readTextFile(const Path& filePath)
    {
        std::ifstream stream(filePath, std::ios::binary);
        if (!stream.is_open())
        {
            logWarning("无法打开文件读取：%s", filePath.string().c_str());
            return std::string();
        }

        std::ostringstream buffer;
        buffer << stream.rdbuf();
        std::string content = buffer.str();

        // 去掉 UTF-8 BOM，避免编辑器里出现看不见的首字符
        if (content.size() >= 3 &&
            static_cast<unsigned char>(content[0]) == 0xEF &&
            static_cast<unsigned char>(content[1]) == 0xBB &&
            static_cast<unsigned char>(content[2]) == 0xBF)
        {
            content.erase(0, 3);
        }

        return content;
    }

    bool writeTextFile(const Path& filePath, const std::string& text)
    {
        std::error_code code;
        if (filePath.has_parent_path())
        {
            std::filesystem::create_directories(filePath.parent_path(), code);
        }

        std::ofstream stream(filePath, std::ios::binary | std::ios::trunc);
        if (!stream.is_open())
        {
            logError("写入文件失败：%s", filePath.string().c_str());
            return false;
        }

        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
        stream.flush();
        return stream.good();
    }

    bool pathExists(const Path& filePath)
    {
        std::error_code code;
        return std::filesystem::exists(filePath, code);
    }

    Path executablePath()
    {
        std::wstring buffer(MAX_PATH, L'\0');
        while (true)
        {
            const DWORD written = ::GetModuleFileNameW(nullptr, buffer.data(),
                                                       static_cast<DWORD>(buffer.size()));
            if (written == 0)
            {
                return Path();
            }

            if (static_cast<std::size_t>(written) < buffer.size() - 1)
            {
                buffer.resize(written);
                break;
            }

            buffer.resize(buffer.size() * 2);
        }

        return Path(buffer);
    }

    Path executableDirectory()
    {
        const Path module = executablePath();
        return module.empty() ? std::filesystem::current_path() : module.parent_path();
    }

    Path resolveShaderRoot()
    {
        const Path exe = executableDirectory();

        std::vector<Path> candidates;

        // 开发态优先源码工程根的 shaders：exe 同级那份是 POST_BUILD 复制的快照，
        // 改它不会同步回源码；改源码目录才能一边编辑一边热更新。
        if (!exe.empty())
        {
            candidates.push_back(exe / L".." / L".." / L".." / L"shaders");
        }

        candidates.push_back(std::filesystem::current_path() / L"shaders");
        candidates.push_back(exe / L"shaders");

        if (!exe.empty() && exe.has_parent_path())
        {
            candidates.push_back(exe.parent_path() / L"shaders");
            if (exe.parent_path().has_parent_path())
            {
                candidates.push_back(exe.parent_path().parent_path() / L"shaders");
            }
        }

        candidates.push_back(std::filesystem::current_path() / L".." / L".." / L".." / L".." / L"shaders");

        for (const Path& candidate : candidates)
        {
            std::error_code code;
            const Path normalized = std::filesystem::weakly_canonical(candidate, code);
            if (code || !std::filesystem::is_directory(normalized))
            {
                continue;
            }

            // 必须是真正的 shader 根（含 glsl 子目录），避免命中同名的无关目录
            const Path languageRoot = normalized / L"glsl";
            if (std::filesystem::is_directory(languageRoot, code) && !code)
            {
                return normalized;
            }
        }

        return std::filesystem::current_path() / L"shaders";
    }

    std::vector<Path> listShaderFiles(const Path& root)
    {
        std::vector<Path> files;
        std::error_code   code;
        if (!std::filesystem::is_directory(root, code))
        {
            return files;
        }

        for (std::filesystem::recursive_directory_iterator it(root, code), end; it != end; it.increment(code))
        {
            if (code)
            {
                break;
            }

            if (!it->is_regular_file())
            {
                continue;
            }

            const std::wstring extension = it->path().extension().wstring();
            if (extension == L".glsl" || extension == L".hlsl")
            {
                files.push_back(it->path());
            }
        }

        std::sort(files.begin(), files.end());
        return files;
    }

    std::string displayPath(const Path& filePath)
    {
        const Path exe = executableDirectory();
        std::error_code code;
        const Path absolute = std::filesystem::weakly_canonical(filePath, code);
        return absolute.string();
    }
}