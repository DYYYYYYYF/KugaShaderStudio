#pragma once

#include <vulkan/vulkan.hpp>

#include <filesystem>
#include <string>

namespace vk::engine
{
    using Path = std::filesystem::path;

    enum class ShaderLanguage
    {
        Glsl,
        Hlsl
    };

    enum class ShaderStage
    {
        Vertex,
        Geometry,
        Fragment,
        // 计算阶段：<名字>.comp.glsl / <名字>.comp.hlsl
        Compute
    };

    struct ShaderCompileResult
    {
        bool        success = false;
        std::string message;
        std::string commandLine;
        Path        spirvPath;
    };

    // 按扩展名走不同的工具链：
    //   .glsl -> glslc.exe -fshader-stage=<vert|frag|geom|comp>
    //   .hlsl -> dxc.exe -T <vs_6_0|ps_6_0|gs_6_0|cs_6_0> -E main -spirv -fspv-target-env=vulkan1.2
    class ShaderCompiler
    {
    public:
        void initialize();

        ShaderCompileResult compile(const Path& sourcePath,
                                    ShaderStage stage,
                                    ShaderLanguage language,
                                    const Path& outputSpirvPath) const;

        static ShaderLanguage detectLanguage(const Path& sourcePath);
        static ShaderStage    detectStage(const Path& sourcePath);
        static const char*    toString(ShaderLanguage language);
        static const char*    toString(ShaderStage stage);

        const Path& glslcPath() const { return m_glslcPath; }
        const Path& dxcPath() const { return m_dxcPath; }

    private:
        Path m_glslcPath;
        Path m_dxcPath;
    };
}