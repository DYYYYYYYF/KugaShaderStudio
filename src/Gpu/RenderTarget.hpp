#pragma once

#include <vulkan/vulkan.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace vk::engine
{
    class GpuContext;

    // 一个窗口 = 一个 vk::SurfaceKHR + 一个 vk::SwapchainKHR。
    // 两个窗口共享同一个 vk::Device / 队列族，但各自维护 surface、swapchain、renderPass。
    class RenderTarget
    {
    public:
        static constexpr std::size_t framesInFlight = 2;

        struct Frame
        {
            vk::CommandBuffer commandBuffer;
            vk::Semaphore     imageAvailable;
            vk::Semaphore     renderFinished;
            vk::Fence         fence;
        };

        RenderTarget() = default;
        ~RenderTarget();

        RenderTarget(const RenderTarget&) = delete;
        RenderTarget& operator=(const RenderTarget&) = delete;

        void create(GpuContext& gpu, vk::SurfaceKHR surface, std::uint32_t width, std::uint32_t height);
        void destroy();
        void recreate(std::uint32_t width, std::uint32_t height);

        bool valid() const { return static_cast<bool>(m_swapchain); }

        vk::RenderPass renderPass() const { return m_renderPass; }
        vk::Format     colorFormat() const { return m_colorFormat; }
        // 深度附件格式：D32_SFLOAT 只做深度测试（不做模板）。
        // 预览区需要深度测试把立方体的背面挡掉，所以 renderPass 里常驻一个深度附件。
        vk::Format     depthFormat() const { return m_depthFormat; }
        vk::Extent2D   extent() const { return m_extent; }

        // 录制回调运行在 renderPass 内部，可用于绑定 pipeline / 绘制。
        using RecordCallback = std::function<void(vk::CommandBuffer, vk::Extent2D)>;

        // 完整的 acquire -> record -> submit -> present 流程。
        // 返回 false 表示本帧因窗口尺寸变化被跳过（已自动重建交换链）。
        bool renderFrame(const RecordCallback& recordCallback, const vk::ClearValue& clearValue);

        // 带「renderPass 外」回调的版本：preRecordCallback 在 vkCmdBeginRenderPass 之前录制。
        // Vulkan 规定 vkCmdDispatch 不能出现在 renderPass 内部（VUID-vkCmdDispatch-renderpass），
        // 所以 compute 的 dispatch 必须走这里，绘制仍留在 recordCallback 里。
        bool renderFrame(const RecordCallback& preRecordCallback,
                         const RecordCallback& recordCallback,
                         const vk::ClearValue& clearValue);

        void waitIdle() const;

    private:
        void createSwapchain(std::uint32_t width, std::uint32_t height);
        void createImageViews();
        void createDepthResources();
        void destroyDepthResources();
        void createRenderPass();
        void createFramebuffers();
        void createSyncObjects();
        void createCommandBuffers();

        // vk::Device 用指针持有，避免头文件依赖 GpuContext 的完整定义
        GpuContext* m_gpu = nullptr;

        vk::SurfaceKHR   m_surface;
        vk::SwapchainKHR m_swapchain;
        vk::Format       m_colorFormat = vk::Format::eB8G8R8A8Srgb;
        vk::ColorSpaceKHR m_colorSpace = vk::ColorSpaceKHR::eSrgbNonlinear;
        vk::PresentModeKHR m_presentMode = vk::PresentModeKHR::eFifo;
        vk::Extent2D     m_extent{};

        std::vector<vk::Image>       m_images;
        std::vector<vk::ImageView>   m_imageViews;
        std::vector<vk::Framebuffer> m_framebuffers;
        vk::RenderPass               m_renderPass;

        // 深度附件：所有交换链图像共用同一张，尺寸与 m_extent 一致
        vk::Format       m_depthFormat = vk::Format::eD32Sfloat;
        vk::Image        m_depthImage;
        vk::DeviceMemory m_depthMemory;
        vk::ImageView    m_depthImageView;

        std::vector<Frame> m_frames;
        std::size_t m_currentFrame = 0;

        bool m_needsRecreate = false;
        std::uint32_t m_pendingWidth = 0;
        std::uint32_t m_pendingHeight = 0;
    };
}