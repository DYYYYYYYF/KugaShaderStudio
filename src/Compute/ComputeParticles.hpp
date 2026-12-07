#pragma once

#define VK_USE_PLATFORM_WIN32_KHR 1

#include <vulkan/vulkan.hpp>

#include <cstdint>
#include <vector>

#include "Gpu/GpuContext.hpp"

// Compute 示例 B：粒子火焰。
//
// 与示例 A（一张图进、一张图出）不同，这里的产物是「缓冲区」而不是图像：
//   1. compute 着色器每帧就地更新 [count] 个粒子（生命周期、速度积分、颜色渐变）；
//   2. graphics 以 POINT_LIST 绘制同一条 SSBO，深度测试关、加法混合开，
//      叠加后就是一束从发射器往上收的火焰。
//
// 之所以让 compute 与 vertex 共享同一个 SSBO，是为了把「compute 产数据、
// graphics 消费数据」这条最短链路讲清楚：唯一需要自己写的就是那道 barrier。
namespace vk::engine
{
    class ComputeParticles
    {
    public:
        // 着色器里的粒子布局：positionLife(xyz + 剩余寿命)、velocity(xyz + 年龄)、color(rgba)
        struct Particle
        {
            float positionLife[4];
            float velocity[4];
            float color[4];
        };

        static_assert(sizeof(Particle) == 48, "粒子必须是 48 字节，与 GLSL/HLSL 的 vec4×3 对齐");

        // 每帧参数（set=0, binding=0）：发射器位置 / 颜色渐变 / 时间与速率
        struct FrameUniform
        {
            float emitter[4];   // xyz 发射器, w 发散半径
            float colorHot[4];  // 火焰根部颜色
            float colorCool[4]; // 火焰尾端颜色
            float timing[4];    // x=deltaSeconds, y=elapsedSeconds, z=上浮速度, w=重力
            float shape[4];     // x=粒子半径(NDC), y=强度, z=粒子数, w=寿命(秒)
        };

        static_assert(sizeof(FrameUniform) == 80, "FrameUniform 必须是 5 个 vec4");

        struct Settings
        {
            float emitterX = 0.0f;
            float emitterY = -0.78f;
            float spread = 0.16f;
            float riseSpeed = 0.85f;
            float gravity = -0.06f;
            float lifeSpan = 2.2f;
            float radius = 2.6f;
            float intensity = 1.0f;
        };

        ComputeParticles() = default;
        ~ComputeParticles();

        ComputeParticles(const ComputeParticles&) = delete;
        ComputeParticles& operator=(const ComputeParticles&) = delete;

        // count 默认 40960（≥ 4 万）：一次分配，之后永不重建
        bool create(GpuContext& gpu, std::uint32_t count = 40960);
        void destroy();

        bool gpuReady() const { return m_gpu != nullptr; }

        bool setComputeShader(std::vector<std::uint32_t> code);
        bool setGraphicsShaders(std::vector<std::uint32_t> vertexCode,
                                std::vector<std::uint32_t> fragmentCode);

        bool computeReady() const { return static_cast<bool>(m_computePipeline); }
        bool graphicsReady() const { return static_cast<bool>(m_graphicsPipeline); }
        bool ready() const { return computeReady() && graphicsReady(); }

        std::uint32_t particleCount() const { return m_count; }
        const Settings& settings() const { return m_settings; }
        Settings& settings() { return m_settings; }

        bool createGraphicsPipeline(vk::RenderPass renderPass);
        void destroyGraphicsPipeline();

        // compute 更新 + graphics 绘制；region 是预览区在附件里的像素矩形
        void record(vk::CommandBuffer commandBuffer,
                    std::int32_t x, std::int32_t y,
                    std::uint32_t width, std::uint32_t height,
                    float deltaSeconds, float elapsedSeconds);

        // 拆开两段：dispatch 必须在 renderPass 外录制（VUID-vkCmdDispatch-renderpass），
        // 绘制留在 renderPass 内。record() 只是两者的串联兼容入口。
        void recordCompute(vk::CommandBuffer commandBuffer, float deltaSeconds, float elapsedSeconds);
        void recordDraw(vk::CommandBuffer commandBuffer,
                        std::int32_t x, std::int32_t y,
                        std::uint32_t width, std::uint32_t height);

        const char* modeName() const { return "粒子火焰（compute 更新 + 点精灵加法混合）"; }

    private:
        bool createBuffers();
        bool ensureDescriptorSet();
        bool createComputePipeline();
        void writeFrameUniform(float deltaSeconds, float elapsedSeconds);
        void barrier(vk::CommandBuffer commandBuffer,
                     vk::AccessFlags sourceAccess, vk::AccessFlags destinationAccess,
                     vk::PipelineStageFlags sourceStage, vk::PipelineStageFlags destinationStage);

        GpuContext* m_gpu = nullptr;

        vk::DescriptorSetLayout m_setLayout;
        vk::DescriptorPool m_pool;
        vk::DescriptorSet m_set;
        vk::PipelineLayout m_computeLayout;
        vk::PipelineLayout m_graphicsLayout;
        vk::Pipeline m_computePipeline;
        vk::Pipeline m_graphicsPipeline;

        GpuContext::BufferAllocation m_particleBuffer{};
        GpuContext::BufferAllocation m_uniformBuffer{};
        vk::DeviceSize m_particleBytes = 0;

        std::vector<std::uint32_t> m_computeCode;
        std::vector<std::uint32_t> m_vertexCode;
        std::vector<std::uint32_t> m_fragmentCode;
        bool m_descriptorsDirty = true;

        vk::RenderPass m_boundRenderPass;
        std::uint32_t m_count = 40960;

        Settings m_settings{};
        std::uint32_t m_loggedGroupCount = 0;
    };

    static_assert(sizeof(ComputeParticles::Particle) == 48, "粒子跨语言对齐必须是 48 字节");
}