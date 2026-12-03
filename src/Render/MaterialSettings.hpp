#pragma once

// PBR 材质与视图状态的数据定义。
//
// 材质基础参数通过 descriptor set 0 / binding 1 的 UBO 上传，
// 与 shaders/glsl/base.frag.glsl、shaders/hlsl/base.frag.hlsl 里的 MaterialBlock 严格对应。
// 贴图槽目前只记录路径与解析出的元信息，用于面板展示，渲染侧尚未采样。

#include <cstdint>
#include <string>

namespace vk::engine
{
    struct MaterialSettings
    {
        // 基础色（线性空间，0..1）
        float albedo[3] = { 0.72f, 0.74f, 0.78f };

        float metallic = 0.15f;
        float roughness = 0.55f;
        float ambientOcclusion = 1.0f;
        float emissive = 0.0f;

        // 贴图槽（UTF-8 路径，空串表示未指定）
        std::string albedoMap;
        std::string normalMap;
        std::string ormMap;
    };

    // 贴图槽的解析结果，仅供面板显示
    struct TextureSlotInfo
    {
        bool exists = false;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint64_t fileSize = 0;
        std::string format;
    };

    // 模型面板可控的视图状态
    struct ModelViewState
    {
        float scale = 1.0f;
        float yaw = 32.0f;    // 绕 Y 轴，单位度
        float pitch = 18.0f;  // 绕 X 轴，单位度
        float zoom = 1.0f;   // 相机距离倍率，越大越远
        bool autoRotate = false;
    };
} // namespace vk::engine