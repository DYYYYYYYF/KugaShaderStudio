#include "Gpu/ShaderCompiler.hpp"

#include "Core/FileSystem.hpp"
#include "Core/Log.hpp"
#include "Core/Process.hpp"

#include <array>
#include <cstdlib>
#include <string>

namespace vk::engine
{
    namespace
    {
        Path fromUtf8(const std::string& value)
        {
            if (value.empty())
            {
                return Path();
            }

            return Path(toWide(value));
        }

        std::wstring quote(const Path& filePath)
        {
            return L"\"" + filePath.wstring() + L"\"";
        }

        Path environmentVulkanBin()
        {
            const char* sdk = std::getenv("VULKAN_SDK");
            if (sdk == nullptr || *sdk == '\0')
            {
                return Path();
            }

            return Path(toWide(std::string(sdk))) / L"Bin";
        }

        Path resolveTool(const std::string& configuredPath, const wchar_t* toolName)
        {
            if (!configuredPath.empty())
            {
                const Path candidate = fromUtf8(configuredPath);
                if (pathExists(candidate))
                {
                    return candidate;
                }
            }

            const Path fallback = environmentVulkanBin() / toolName;
            if (pathExists(fallback))
            {
                return fallback;
            }

            return Path();
        }

        std::string trimOutput(const std::string& text)
        {
            constexpr std::size_t maxLength = 1600;
            if (text.size() <= maxLength)
            {
                return text;
            }

            return text.substr(0, maxLength) + "\n...(输出已截断)";
        }
    }

    const char* ShaderCompiler::toString(ShaderLanguage language)
    {
        return language == ShaderLanguage::Glsl ? "GLSL" : "HLSL";
    }

    const char* ShaderCompiler::toString(ShaderStage stage)
    {
        switch (stage)
        {
        case ShaderStage::Vertex:
            return "vertex";
        case ShaderStage::Geometry:
            return "geometry";
        case ShaderStage::Fragment:
            return "fragment";
        case ShaderStage::Compute:
            return "compute";
        default:
            return "fragment";
        }
    }

    void ShaderCompiler::initialize()
    {
#if defined(KUGA_GLSLC_PATH)
        m_glslcPath = resolveTool(KUGA_GLSLC_PATH, L"glslc.exe");
#else
        m_glslcPath = resolveTool(std::string(), L"glslc.exe");
#endif

#if defined(KUGA_DXC_PATH)
        m_dxcPath = resolveTool(KUGA_DXC_PATH, L"dxc.exe");
#else
        m_dxcPath = resolveTool(std::string(), L"dxc.exe");
#endif

        if (!m_glslcPath.empty())
        {
            logInfo("glslc 路径：%s", m_glslcPath.string().c_str());
        }
        else
        {
            logWarning("未找到 glslc.exe，GLSL 热编译不可用");
        }

        if (!m_dxcPath.empty())
        {
            logInfo("dxc 路径：%s", m_dxcPath.string().c_str());
        }
        else
        {
            logWarning("未找到 dxc.exe，HLSL 热编译不可用");
        }
    }

    ShaderLanguage ShaderCompiler::detectLanguage(const Path& sourcePath)
    {
        const std::wstring extension = sourcePath.extension().wstring();
        return extension == L".hlsl" ? ShaderLanguage::Hlsl : ShaderLanguage::Glsl;
    }

    ShaderStage ShaderCompiler::detectStage(const Path& sourcePath)
    {
        // 用完整文件名判断，既认 base.vert.glsl 这种 ".<阶段>." 形式，
        // 也认 basename_vertex.glsl 这类传统写法
        const std::wstring stem = sourcePath.filename().wstring();
        const bool isGeometry = stem.find(L".geom.") != std::wstring::npos ||
                                stem.find(L"geometry") != std::wstring::npos ||
                                stem.find(L"geom") != std::wstring::npos;
        const bool isFragment = stem.find(L".frag.") != std::wstring::npos ||
                                stem.find(L"frag") != std::wstring::npos;
        const bool isVertex = stem.find(L".vert.") != std::wstring::npos ||
                              stem.find(L"vert") != std::wstring::npos;

        // 计算阶段：<名字>.comp.glsl / <名字>.comp.hlsl
        // 判断必须排在顶点 / 片段之前：comp 文件名里常带 "vertex"、"fragment" 之类字样
        const bool isCompute = stem.find(L".comp.") != std::wstring::npos ||
                               stem.find(L".compute.") != std::wstring::npos;

        if (isCompute)
        {
            return ShaderStage::Compute;
        }

        if (isGeometry)
        {
            return ShaderStage::Geometry;
        }

        if (isFragment && !isVertex)
        {
            return ShaderStage::Fragment;
        }

        return ShaderStage::Vertex;
    }

    ShaderCompileResult ShaderCompiler::compile(const Path& sourcePath,
                                                ShaderStage stage,
                                                ShaderLanguage language,
                                                const Path& outputSpirvPath) const
    {
        ShaderCompileResult result;
        result.spirvPath = outputSpirvPath;

        std::error_code code;
        if (!pathExists(sourcePath))
        {
            result.message = "源文件不存在：" + sourcePath.string();
            logError("%s", result.message.c_str());
            return result;
        }

        if (outputSpirvPath.has_parent_path())
        {
            std::filesystem::create_directories(outputSpirvPath.parent_path(), code);
        }

        // 每次编译前删除旧产物，避免工具失败时误用上一次的 SPIR-V
        std::filesystem::remove(outputSpirvPath, code);

        std::wstring commandLine;
        if (language == ShaderLanguage::Glsl)
        {
            if (m_glslcPath.empty())
            {
                result.message = "未找到 glslc.exe（请设置 VULKAN_SDK 或重新配置 CMake）";
                return result;
            }

            const wchar_t* stageArgument = L"vert";
            if (stage == ShaderStage::Fragment)
            {
                stageArgument = L"frag";
            }
            else if (stage == ShaderStage::Geometry)
            {
                stageArgument = L"geom";
            }
            else if (stage == ShaderStage::Compute)
            {
                // .comp.glsl 走 compute 阶段，glslc 自动推断 local_size
                stageArgument = L"comp";
            }
            commandLine = quote(m_glslcPath) + L" -fshader-stage=" + stageArgument +
                          L" " + quote(sourcePath) + L" -o " + quote(outputSpirvPath);
        }
        else
        {
            if (m_dxcPath.empty())
            {
                result.message = "未找到 dxc.exe（请设置 VULKAN_SDK 或重新配置 CMake）";
                return result;
            }

            const wchar_t* profile = L"vs_6_0";
            if (stage == ShaderStage::Fragment)
            {
                profile = L"ps_6_0";
            }
            else if (stage == ShaderStage::Geometry)
            {
                profile = L"gs_6_0";
            }
            else if (stage == ShaderStage::Compute)
            {
                // dxc 生成 SPIR-V 时必须给 SPIR-V 目标环境，否则 Vulkan 侧会报版本不匹配
                profile = L"cs_6_0";
            }
            commandLine = quote(m_dxcPath) + L" -T " + profile +
                          L" -E main -spirv -fspv-target-env=vulkan1.2" +
                          L" -Fo " + quote(outputSpirvPath) + L" " + quote(sourcePath);
        }

        result.commandLine = toUtf8(commandLine).substr(0, 1024);

        const ProcessResult process = runProcessCapture(commandLine);
        if (!process.started)
        {
            result.message = "无法启动编译进程：" + result.commandLine;
            return result;
        }

        result.message = trimOutput(process.output);
        const bool produced = pathExists(outputSpirvPath) &&
                              std::filesystem::file_size(outputSpirvPath, code) > 0 &&
                              !code;

        if (process.exitCode != 0 || !produced)
        {
            result.success = false;
            if (result.message.empty())
            {
                result.message = "编译失败（退出码 " + std::to_string(process.exitCode) + "）";
            }
            return result;
        }

        result.success = true;
        return result;
    }
}