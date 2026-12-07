#pragma once

#define VK_USE_PLATFORM_WIN32_KHR 1

#include <vulkan/vulkan.hpp>

#include <cstdint>
#include <vector>

// Compute 示例 A：图像处理。
//
// 输入是材质面板当前 Albedo（eCombinedImageSampler，shader read only），
// 输出是一张 storage image：compute 写完立刻转成 shader read only，
// 交给预览区的全屏显示管线采样。
//
// 之所以把「一张输入 → 一张输出 + 一次 dispatch」抽成独立类，
// 是为了让第二阶段（粒子火焰，SSBO 双向）和第三阶段（流体，多纹理）
// 复用同一套 descriptor / barrier 写法，而不是在 PreviewPanel 里继续堆代码。
namespace vk::engine
{
    class GpuContext;

    class ComputeImageFilter
    {
    public:
        // 与着色器里的 push_constant 严格一一对应：int mode + int2 extent + float sigma 共 32 字节
        enum class Mode : std::int32_t
        {
            Grayscale = 0,
            Sobel = 1,
            Gaussian = 2
        };

        struct PushConstants
        {
            std::int32_t mode = 0;
            std::int32_t width = 0;
            std::int32_t height = 0;
            float sigma = 2.2f;
            float kernelScale = 1.0f;
            float reserved0 = 0.0f;
            float reserved1 = 0.0f;
            float reserved2 = 0.0f;
        };

        static_assert(sizeof(PushConstants) == 32, "compute push_constant 必须是 32 字节");
        static_assert(sizeof(Mode) == 4, "Mode 必须按 4 字节枚举传递");

        ComputeImageFilter() = default;
        ~ComputeImageFilter();

        ComputeImageFilter(const ComputeImageFilter&) = delete;
        ComputeImageFilter& operator=(const ComputeImageFilter&) = delete;

        // 只建 layout / pool / sampler，不碰 pipeline：着色器由 App 编译后 setShader 灌进来
        bool create(GpuContext& gpu);
        void destroy();

        bool gpuReady() const { return m_gpu != nullptr; }

        bool setShader(std::vector<std::uint32_t> code);
        bool pipelineReady() const { return static_cast<bool>(m_pipeline); }

        // 输出尺寸跟随输入贴图：贴图换了、热重载了，这里会重建输出图
        bool ensureOutput(std::uint32_t width, std::uint32_t height);
        bool outputReady() const { return static_cast<bool>(m_outputView); }

        vk::ImageView outputView() const { return m_outputView; }
        vk::Extent2D outputExtent() const { return m_extent; }

        Mode mode() const { return m_mode; }
        void setMode(Mode value) { m_mode = value; }
        void setSigma(float value) { m_sigma = value; }
        float sigma() const { return m_sigma; }

        // 内含 compute 写前的 image barrier、descriptor 更新、dispatch、写后转采样布局
        void record(vk::CommandBuffer commandBuffer,
                    vk::ImageView source,
                    vk::Sampler sampler,
                    vk::ImageLayout sourceLayout);

        const char* modeName() const;

    private:
        void destroyOutput();
        bool ensureDescriptors(vk::ImageView source, vk::Sampler sampler);
        void transitionOutput(vk::CommandBuffer commandBuffer, vk::ImageLayout newLayout,
                              vk::AccessFlags sourceAccess, vk::AccessFlags destinationAccess,
                              vk::PipelineStageFlags sourceStage, vk::PipelineStageFlags destinationStage);

        GpuContext* m_gpu = nullptr;

        vk::DescriptorSetLayout m_setLayout;
        vk::DescriptorPool m_pool;
        vk::DescriptorSet m_set;
        vk::PipelineLayout m_pipelineLayout;
        vk::Pipeline m_pipeline;

        vk::Image m_outputImage;
        vk::DeviceMemory m_outputMemory;
        vk::ImageView m_outputView;
        vk::Extent2D m_extent{};
        vk::ImageLayout m_outputLayout = vk::ImageLayout::eUndefined;

        std::vector<std::uint32_t> m_shaderCode;
        bool m_pipelineDirty = false;
        bool m_descriptorsDirty = true;

        vk::ImageView m_boundSource;
        vk::Sampler m_boundSampler;

        Mode m_mode = Mode::Grayscale;
        float m_sigma = 2.2f;

        // 日志用：只在尺寸变化时打一次 dispatch 尺寸，避免每帧刷屏
        std::uint32_t m_loggedWidth = 0;
        std::uint32_t m_loggedHeight = 0;
    };
}
