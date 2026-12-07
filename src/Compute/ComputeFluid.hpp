#pragma once

#include <cmath>

// Compute 示例 C：GPU 流体（Stable Fluids，512×512）
//
// 全部算子都写进同一个 compute 着色器（fluid.comp.glsl / fluid.comp.hlsl），
// 靠 push_constant 里的 pass 序号在着色器内切换：splat / advect / divergence /
// jacobi 压力迭代 / 减梯度。这样只建一条 compute 管线，热更新只需要重编一个
// .comp 文件，学习成本也最低。
//
// 七张 RGBA32F 存储图（全部 GENERAL 布局，compute 读写，无需 sampler）：
//   binding 0 velocity     速度（xy 分量）
//   binding 1 dye          染料（rgb）
//   binding 2 pressure     压力场
//   binding 3 divergence   速度散度（每帧只算一次）
//   binding 4 velocityTmp  半拉格朗日 advect 的输出
//   binding 5 dyeTmp       advect 输出
//   binding 6 pressureTmp  Jacobi 迭代的 ping
//
// 用 RGBA32F 统一格式，避免每个 binding 一种格式带来的 descriptor 差异；
// 512×512 时单张 4 MiB，七张共 28 MiB，桌面显卡完全吃得下。

#define VK_USE_PLATFORM_WIN32_KHR 1

#include <vulkan/vulkan.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace vk::engine
{
    class GpuContext;

    class ComputeFluid
    {
    public:
        // 与着色器里的 push_constant 严格一一对应，共 64 字节
        struct PushConstants
        {
            std::int32_t pass = 0;
            std::int32_t width = 0;
            std::int32_t height = 0;
            std::int32_t iterations = 0;
            float dt = 0.016f;
            float dissipation = 0.985f;
            float viscosity = 0.0f;
            float padding = 0.0f;
            float splat[4] = { 0.0f, 0.0f, 0.0f, 0.0f };      // xy 位置（归一化），zw 速度增量
            float splatColor[4] = { 0.0f, 0.0f, 0.0f, 0.0f }; // rgb 染料颜色，a 半径（归一化）
        };

        static_assert(sizeof(PushConstants) == 64, "流体 push_constant 必须是 64 字节");

        // 着色器内的 pass 取值，改这里必须同步改 .comp
        enum class Pass : std::int32_t
        {
            Splat = 0,
            AdvectVelocity = 1,
            CopyVelocity = 2,
            AdvectDye = 3,
            CopyDye = 4,
            Divergence = 5,
            JacobiPressure = 6,
            CopyPressure = 7,
            GradientSubtract = 8,
            Clear = 9
        };

        // 鼠标注入：位置 / 位移都在归一化 [0,1] 空间，避免 CPU 侧关心网格尺寸
        struct SplatInput
        {
            bool active = false;
            float x = 0.5f;
            float y = 0.5f;
            float deltaX = 0.0f;
            float deltaY = 0.0f;
            float radius = 0.02f;
            float color[3] = { 0.35f, 0.65f, 1.0f };
            float velocityScale = 6.0f;
        };

        ComputeFluid() = default;
        ~ComputeFluid();

        ComputeFluid(const ComputeFluid&) = delete;
        ComputeFluid& operator=(const ComputeFluid&) = delete;

        // 只建 layout / pool / 七张存储图，管线等着色器到位后再建
        bool create(GpuContext& gpu, std::uint32_t size = 512);
        void destroy();

        bool gpuReady() const { return m_gpu != nullptr; }
        bool setShader(std::vector<std::uint32_t> code);
        bool pipelineReady() const { return static_cast<bool>(m_pipeline); }

        vk::ImageView dyeView() const { return m_dye.view; }
        vk::Extent2D extent() const { return m_extent; }
        std::uint32_t gridSize() const { return m_extent.width; }
        float seconds() const { return m_seconds; }

        // 注入颜色：hue 0..1 转 RGB，避免在着色器里再算一遍 HSV
        static void hueToRgb(float hue, float (&rgb)[3])
        {
            const float h = (hue - std::floor(hue)) * 6.0f;
            const float x = 1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f);
            float r = 0.0f;
            float g = 0.0f;
            float b = 0.0f;

            if (h < 1.0f) { r = 1.0f; g = x; }
            else if (h < 2.0f) { r = x; g = 1.0f; }
            else if (h < 3.0f) { g = 1.0f; b = x; }
            else if (h < 4.0f) { g = x; b = 1.0f; }
            else if (h < 5.0f) { r = x; b = 1.0f; }
            else { r = 1.0f; b = x; }

            rgb[0] = r * 0.85f;
            rgb[1] = g * 0.85f;
            rgb[2] = b * 0.85f;
        }

        void setSplat(const SplatInput& input) { m_splat = input; }
        const SplatInput& splat() const { return m_splat; }

        // 内含：首帧布局迁移 → splat → advect 速度 → 散度 → Jacobi 压力迭代 →
        // 减梯度 → advect 染料 → 把染料转成 SHADER_READ_ONLY 交给显示管线
        void record(vk::CommandBuffer commandBuffer, float deltaSeconds);

        std::string description() const;

    private:
        bool createImages(std::uint32_t size);
        void destroyImages();
        bool ensureDescriptorSet();
        bool createPipeline();
        void destroyPipeline();

        struct FluidImage
        {
            vk::Image image;
            vk::DeviceMemory memory;
            vk::ImageView view;
        };

        bool createStoreImage(FluidImage& target, std::uint32_t width, std::uint32_t height);
        void destroyStoreImage(FluidImage& target);
        void transitionTo(vk::CommandBuffer commandBuffer, FluidImage& target,
                          vk::ImageLayout oldLayout, vk::ImageLayout newLayout);

        bool createPipelineLayout();

        GpuContext* m_gpu = nullptr;

        vk::DescriptorSetLayout m_setLayout;
        vk::DescriptorPool m_pool;
        vk::DescriptorSet m_set;
        vk::PipelineLayout m_pipelineLayout;
        vk::Pipeline m_pipeline;

        FluidImage m_velocity;
        FluidImage m_dye;
        FluidImage m_pressure;
        FluidImage m_divergence;
        FluidImage m_velocityTmp;
        FluidImage m_dyeTmp;
        FluidImage m_pressureTmp;

        std::vector<std::uint32_t> m_shaderCode;
        vk::Extent2D m_extent{};

        SplatInput m_splat{};
        float m_seconds = 0.0f;
        bool m_pipelineDirty = true;
        bool m_descriptorsDirty = true;
        bool m_imagesUploaded = false;   // 首帧把七张图从 UNDEFINED 迁到 GENERAL
        bool m_cleared = false;          // 首次清空速度 / 染料 / 压力
        bool m_loggedFirstFrame = false;
        std::uint32_t m_jacobiIterations = 24;
    };
}