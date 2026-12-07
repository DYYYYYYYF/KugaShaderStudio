#include "Gpu/RenderTarget.hpp"

#include "Core/Log.hpp"
#include "Gpu/GpuContext.hpp"

#include <algorithm>
#include <array>
#include <limits>

namespace vk::engine
{
    RenderTarget::~RenderTarget()
    {
        destroy();
    }

    void RenderTarget::create(GpuContext& gpu, vk::SurfaceKHR surface, std::uint32_t width, std::uint32_t height)
    {
        destroy();

        m_gpu = &gpu;
        m_surface = surface;

        createSwapchain(width, height);
        createDepthResources();
        createRenderPass();
        createFramebuffers();
        createSyncObjects();
        createCommandBuffers();

        logInfo("渲染目标创建完成：%ux%u，%zu 张交换链图像，深度附件格式 %d",
                m_extent.width, m_extent.height, m_images.size(),
                static_cast<int>(m_depthFormat));
    }

    void RenderTarget::createSwapchain(std::uint32_t width, std::uint32_t height)
    {
        const vk::PhysicalDevice physicalDevice = m_gpu->physicalDevice();
        const vk::Device         device = m_gpu->device();

        const vk::SurfaceCapabilitiesKHR capabilities = physicalDevice.getSurfaceCapabilitiesKHR(m_surface);

        const std::vector<vk::SurfaceFormatKHR> availableFormats = physicalDevice.getSurfaceFormatsKHR(m_surface);
        vk::SurfaceFormatKHR chosenFormat{ vk::Format::eB8G8R8A8Srgb, vk::ColorSpaceKHR::eSrgbNonlinear };

        if (availableFormats.size() == 1 && availableFormats.front().format == vk::Format::eUndefined)
        {
            chosenFormat = vk::SurfaceFormatKHR{ vk::Format::eB8G8R8A8Srgb, vk::ColorSpaceKHR::eSrgbNonlinear };
        }
        else if (!availableFormats.empty())
        {
            chosenFormat = availableFormats.front();
            for (const vk::SurfaceFormatKHR& candidate : availableFormats)
            {
                if (candidate.format == vk::Format::eB8G8R8A8Srgb &&
                    candidate.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear)
                {
                    chosenFormat = candidate;
                    break;
                }
            }
        }

        m_colorFormat = chosenFormat.format;
        m_colorSpace = chosenFormat.colorSpace;

        const std::vector<vk::PresentModeKHR> presentModes = physicalDevice.getSurfacePresentModesKHR(m_surface);
        m_presentMode = vk::PresentModeKHR::eFifo;
        for (const vk::PresentModeKHR& mode : presentModes)
        {
            if (mode == vk::PresentModeKHR::eMailbox)
            {
                m_presentMode = mode;
                break;
            }
        }

        vk::Extent2D extent{ width, height };
        if (capabilities.currentExtent.width != std::numeric_limits<std::uint32_t>::max())
        {
            extent = capabilities.currentExtent;
        }
        else
        {
            extent.width = std::clamp(width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
            extent.height = std::clamp(height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);
        }

        extent.width = std::max<std::uint32_t>(extent.width, 1u);
        extent.height = std::max<std::uint32_t>(extent.height, 1u);

        std::uint32_t imageCount = capabilities.minImageCount + 1;
        if (capabilities.maxImageCount > 0 && imageCount > capabilities.maxImageCount)
        {
            imageCount = capabilities.maxImageCount;
        }

        const std::uint32_t graphicsFamily = m_gpu->graphicsFamily();
        const std::uint32_t presentFamily = m_gpu->presentFamily();

        std::vector<std::uint32_t> uniqueFamilies{ graphicsFamily };
        vk::SharingMode sharingMode = vk::SharingMode::eExclusive;
        if (presentFamily != graphicsFamily)
        {
            sharingMode = vk::SharingMode::eConcurrent;
            uniqueFamilies.push_back(presentFamily);
        }

        vk::CompositeAlphaFlagBitsKHR compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
        if (!(capabilities.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::eOpaque))
        {
            compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eInherit;
        }

        vk::SwapchainCreateInfoKHR swapchainInfo;
        swapchainInfo.setSurface(m_surface)
            .setMinImageCount(imageCount)
            .setImageFormat(m_colorFormat)
            .setImageColorSpace(m_colorSpace)
            .setImageExtent(extent)
            .setImageArrayLayers(1)
            .setImageUsage(vk::ImageUsageFlagBits::eColorAttachment)
            .setImageSharingMode(sharingMode)
            .setQueueFamilyIndices(uniqueFamilies)
            .setPreTransform(capabilities.currentTransform)
            .setCompositeAlpha(compositeAlpha)
            .setPresentMode(m_presentMode)
            .setClipped(true)
            .setOldSwapchain(nullptr);

        m_swapchain = device.createSwapchainKHR(swapchainInfo);
        m_images = device.getSwapchainImagesKHR(m_swapchain);
        m_extent = extent;

        for (vk::ImageView& view : m_imageViews)
        {
            if (view)
            {
                device.destroyImageView(view);
            }
        }
        m_imageViews.clear();

        createImageViews();
    }

    void RenderTarget::createImageViews()
    {
        const vk::Device device = m_gpu->device();

        m_imageViews.resize(m_images.size());
        for (std::size_t index = 0; index < m_images.size(); ++index)
        {
            vk::ImageViewCreateInfo viewInfo;
            viewInfo.setImage(m_images[index])
                .setViewType(vk::ImageViewType::e2D)
                .setFormat(m_colorFormat)
                .setSubresourceRange(vk::ImageSubresourceRange(
                    vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1));

            m_imageViews[index] = device.createImageView(viewInfo);
        }
    }

    void RenderTarget::createDepthResources()
    {
        destroyDepthResources();

        if (m_gpu == nullptr || !m_gpu->device())
        {
            return;
        }

        const vk::Device device = m_gpu->device();

        // 只申请 DeviceLocal 内存：深度缓冲每帧都被 renderPass 覆盖，CPU 侧永远不读
        vk::ImageCreateInfo imageInfo;
        imageInfo.setImageType(vk::ImageType::e2D)
            .setFormat(m_depthFormat)
            .setExtent(vk::Extent3D{ m_extent.width, m_extent.height, 1 })
            .setMipLevels(1)
            .setArrayLayers(1)
            .setSamples(vk::SampleCountFlagBits::e1)
            .setTiling(vk::ImageTiling::eOptimal)
            .setUsage(vk::ImageUsageFlagBits::eDepthStencilAttachment)
            .setSharingMode(vk::SharingMode::eExclusive)
            .setInitialLayout(vk::ImageLayout::eUndefined);

        m_depthImage = device.createImage(imageInfo);

        const vk::MemoryRequirements requirements = device.getImageMemoryRequirements(m_depthImage);

        vk::MemoryAllocateInfo allocateInfo;
        allocateInfo.setAllocationSize(requirements.size)
            .setMemoryTypeIndex(m_gpu->findMemoryType(requirements.memoryTypeBits,
                                                    vk::MemoryPropertyFlagBits::eDeviceLocal));

        m_depthMemory = device.allocateMemory(allocateInfo);
        device.bindImageMemory(m_depthImage, m_depthMemory, 0);

        vk::ImageViewCreateInfo viewInfo;
        viewInfo.setImage(m_depthImage)
            .setViewType(vk::ImageViewType::e2D)
            .setFormat(m_depthFormat)
            .setSubresourceRange(vk::ImageSubresourceRange(
                vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1));

        m_depthImageView = device.createImageView(viewInfo);

        logInfo("深度附件就绪：%ux%u，D32_SFLOAT", m_extent.width, m_extent.height);
    }

    void RenderTarget::destroyDepthResources()
    {
        if (m_gpu == nullptr || !m_gpu->device())
        {
            m_depthImage = nullptr;
            m_depthMemory = nullptr;
            m_depthImageView = nullptr;
            return;
        }

        const vk::Device device = m_gpu->device();

        if (m_depthImageView)
        {
            device.destroyImageView(m_depthImageView);
            m_depthImageView = nullptr;
        }

        if (m_depthImage)
        {
            device.destroyImage(m_depthImage);
            m_depthImage = nullptr;
        }

        if (m_depthMemory)
        {
            device.freeMemory(m_depthMemory);
            m_depthMemory = nullptr;
        }
    }

    void RenderTarget::createRenderPass()
    {
        const vk::Device device = m_gpu->device();

        vk::AttachmentDescription colorAttachment;
        colorAttachment.setFormat(m_colorFormat)
            .setSamples(vk::SampleCountFlagBits::e1)
            .setLoadOp(vk::AttachmentLoadOp::eClear)
            .setStoreOp(vk::AttachmentStoreOp::eStore)
            .setStencilLoadOp(vk::AttachmentLoadOp::eDontCare)
            .setStencilStoreOp(vk::AttachmentStoreOp::eDontCare)
            .setInitialLayout(vk::ImageLayout::eUndefined)
            .setFinalLayout(vk::ImageLayout::ePresentSrcKHR);

        // 深度附件：每帧以 clear 开始，离开 renderPass 时停留在 Optimal，
        // 下一帧再次通过 initialLayout=eUndefined 丢弃旧内容（不需要保存历史深度）
        vk::AttachmentDescription depthAttachment;
        depthAttachment.setFormat(m_depthFormat)
            .setSamples(vk::SampleCountFlagBits::e1)
            .setLoadOp(vk::AttachmentLoadOp::eClear)
            .setStoreOp(vk::AttachmentStoreOp::eStore)
            .setStencilLoadOp(vk::AttachmentLoadOp::eDontCare)
            .setStencilStoreOp(vk::AttachmentStoreOp::eDontCare)
            .setInitialLayout(vk::ImageLayout::eUndefined)
            .setFinalLayout(vk::ImageLayout::eDepthStencilAttachmentOptimal);

        const vk::AttachmentReference colorReference(0, vk::ImageLayout::eColorAttachmentOptimal);
        const vk::AttachmentReference depthReference(1, vk::ImageLayout::eDepthStencilAttachmentOptimal);

        vk::SubpassDescription subpass;
        subpass.setPipelineBindPoint(vk::PipelineBindPoint::eGraphics)
            .setColorAttachments(colorReference)
            .setPDepthStencilAttachment(&depthReference);

        // 深度读写发生在 Early（清空 / 测试）与 Late（写入）两个阶段，
        // 因此 src / dst 都要把这两段和 ColorAttachmentOutput 一起声明
        vk::SubpassDependency dependency;
        dependency.setSrcSubpass(VK_SUBPASS_EXTERNAL)
            .setDstSubpass(0)
            .setSrcStageMask(vk::PipelineStageFlagBits::eColorAttachmentOutput |
                             vk::PipelineStageFlagBits::eEarlyFragmentTests |
                             vk::PipelineStageFlagBits::eLateFragmentTests)
            .setDstStageMask(vk::PipelineStageFlagBits::eColorAttachmentOutput |
                             vk::PipelineStageFlagBits::eEarlyFragmentTests |
                             vk::PipelineStageFlagBits::eLateFragmentTests)
            .setSrcAccessMask(vk::AccessFlags{})
            .setDstAccessMask(vk::AccessFlagBits::eColorAttachmentWrite |
                              vk::AccessFlagBits::eDepthStencilAttachmentWrite);

        const std::array<vk::AttachmentDescription, 2> attachments{ colorAttachment, depthAttachment };

        vk::RenderPassCreateInfo renderPassInfo;
        renderPassInfo.setAttachments(attachments)
            .setSubpasses(subpass)
            .setDependencies(dependency);

        m_renderPass = device.createRenderPass(renderPassInfo);
    }

    void RenderTarget::createFramebuffers()
    {
        const vk::Device device = m_gpu->device();

        m_framebuffers.resize(m_imageViews.size());
        for (std::size_t index = 0; index < m_imageViews.size(); ++index)
        {
            // 附件顺序必须与 renderPass 一致：0 = 颜色，1 = 深度
            const std::array<vk::ImageView, 2> attachments{ m_imageViews[index], m_depthImageView };

            vk::FramebufferCreateInfo framebufferInfo;
            framebufferInfo.setRenderPass(m_renderPass)
                .setAttachments(attachments)
                .setWidth(m_extent.width)
                .setHeight(m_extent.height)
                .setLayers(1);

            m_framebuffers[index] = device.createFramebuffer(framebufferInfo);
        }

        if (m_framebuffers.size() == m_imageViews.size())
        {
            logInfo("帧缓冲就绪：%zu 个（颜色 + 深度 D32_SFLOAT，%ux%u）",
                    m_framebuffers.size(), m_extent.width, m_extent.height);
        }
    }

    void RenderTarget::createSyncObjects()
    {
        const vk::Device device = m_gpu->device();

        m_frames.clear();
        m_frames.resize(framesInFlight);

        vk::SemaphoreCreateInfo semaphoreInfo;
        vk::FenceCreateInfo fenceInfo;
        fenceInfo.setFlags(vk::FenceCreateFlagBits::eSignaled);

        for (Frame& frame : m_frames)
        {
            frame.imageAvailable = device.createSemaphore(semaphoreInfo);
            frame.renderFinished = device.createSemaphore(semaphoreInfo);
            frame.fence = device.createFence(fenceInfo);
        }
    }

    void RenderTarget::createCommandBuffers()
    {
        const vk::Device device = m_gpu->device();

        vk::CommandBufferAllocateInfo allocateInfo;
        allocateInfo.setCommandPool(m_gpu->commandPool())
            .setLevel(vk::CommandBufferLevel::ePrimary)
            .setCommandBufferCount(static_cast<std::uint32_t>(m_frames.size()));

        const std::vector<vk::CommandBuffer> commandBuffers = device.allocateCommandBuffers(allocateInfo);

        for (std::size_t index = 0; index < m_frames.size() && index < commandBuffers.size(); ++index)
        {
            m_frames[index].commandBuffer = commandBuffers[index];
        }
    }

    void RenderTarget::recreate(std::uint32_t width, std::uint32_t height)
    {
        if (m_gpu == nullptr || width == 0 || height == 0)
        {
            return;
        }

        m_pendingWidth = std::max(width, 1u);
        m_pendingHeight = std::max(height, 1u);

        m_gpu->waitIdle();

        const vk::Device device = m_gpu->device();

        for (vk::Framebuffer& framebuffer : m_framebuffers)
        {
            if (framebuffer)
            {
                device.destroyFramebuffer(framebuffer);
                framebuffer = nullptr;
            }
        }
        m_framebuffers.clear();

        for (vk::ImageView& view : m_imageViews)
        {
            if (view)
            {
                device.destroyImageView(view);
                view = nullptr;
            }
        }
        m_imageViews.clear();

        // 尺寸变了，深度图必须跟着重建（旧尺寸的视图不能再挂到新帧缓冲上）
        destroyDepthResources();

        if (m_renderPass)
        {
            device.destroyRenderPass(m_renderPass);
            m_renderPass = nullptr;
        }

        if (m_swapchain)
        {
            device.destroySwapchainKHR(m_swapchain);
            m_swapchain = nullptr;
        }

        m_images.clear();

        createSwapchain(m_pendingWidth, m_pendingHeight);
        createDepthResources();
        createRenderPass();
        createFramebuffers();

        logInfo("渲染目标已重建：%ux%u（含深度附件）", m_extent.width, m_extent.height);
    }

    void RenderTarget::destroy()
    {
        if (m_gpu == nullptr)
        {
            return;
        }

        const vk::Device device = m_gpu->device();
        if (device)
        {
            device.waitIdle();

            for (Frame& frame : m_frames)
            {
                if (frame.imageAvailable)
                {
                    device.destroySemaphore(frame.imageAvailable);
                }
                if (frame.renderFinished)
                {
                    device.destroySemaphore(frame.renderFinished);
                }
                if (frame.fence)
                {
                    device.destroyFence(frame.fence);
                }
            }
            m_frames.clear();

            for (vk::Framebuffer& framebuffer : m_framebuffers)
            {
                if (framebuffer)
                {
                    device.destroyFramebuffer(framebuffer);
                }
            }
            m_framebuffers.clear();

            for (vk::ImageView& view : m_imageViews)
            {
                if (view)
                {
                    device.destroyImageView(view);
                }
            }
            m_imageViews.clear();

            destroyDepthResources();

            if (m_renderPass)
            {
                device.destroyRenderPass(m_renderPass);
                m_renderPass = nullptr;
            }

            if (m_swapchain)
            {
                device.destroySwapchainKHR(m_swapchain);
                m_swapchain = nullptr;
            }
        }

        m_images.clear();

        if (m_surface && m_gpu->instance())
        {
            m_gpu->instance().destroySurfaceKHR(m_surface);
        }
        m_surface = nullptr;

        m_gpu = nullptr;
    }

    void RenderTarget::waitIdle() const
    {
        if (m_gpu != nullptr)
        {
            m_gpu->device().waitIdle();
        }
    }

    bool RenderTarget::renderFrame(const RecordCallback& recordCallback, const vk::ClearValue& clearValue)
    {
        return renderFrame(RecordCallback{}, recordCallback, clearValue);
    }

    bool RenderTarget::renderFrame(const RecordCallback& preRecordCallback,
                                   const RecordCallback& recordCallback,
                                   const vk::ClearValue& clearValue)
    {
        if (m_gpu == nullptr || !m_swapchain || m_frames.empty())
        {
            return false;
        }

        const vk::Device device = m_gpu->device();
        Frame& frame = m_frames[m_currentFrame];

        device.waitForFences(1, &frame.fence, true, std::numeric_limits<std::uint64_t>::max());

        std::uint32_t imageIndex = 0;
        vk::Result acquireResult = vk::Result::eSuccess;
        try
        {
            const vk::ResultValue<std::uint32_t> acquired = device.acquireNextImageKHR(
                m_swapchain, UINT64_MAX, frame.imageAvailable, nullptr);

            acquireResult = acquired.result;
            imageIndex = acquired.value;
        }
        catch (const vk::OutOfDateKHRError&)
        {
            recreate(m_extent.width, m_extent.height);
            return false;
        }

        if (acquireResult == vk::Result::eErrorOutOfDateKHR)
        {
            recreate(m_extent.width, m_extent.height);
            return false;
        }

        if (acquireResult != vk::Result::eSuccess && acquireResult != vk::Result::eSuboptimalKHR)
        {
            logWarning("acquireNextImageKHR 返回 %d", static_cast<int>(acquireResult));
            return false;
        }
        if (imageIndex >= m_framebuffers.size())
        {
            recreate(m_extent.width, m_extent.height);
            return false;
        }

        device.resetFences(1, &frame.fence);

        frame.commandBuffer.reset(vk::CommandBufferResetFlagBits::eReleaseResources);

        vk::CommandBufferBeginInfo beginInfo;
        beginInfo.setFlags(vk::CommandBufferUsageFlagBits::eOneTimeSubmit);

        frame.commandBuffer.begin(beginInfo);

        // 附件 0 用调用方给的颜色；附件 1 是深度，固定清成 1.0（远平面），
        // 这样上一帧残留的深度值不会影响本帧的深度测试
        vk::ClearValue depthClear;
        depthClear.setDepthStencil(vk::ClearDepthStencilValue{ 1.0f, 0 });

        const std::array<vk::ClearValue, 2> clearValues{ clearValue, depthClear };

        vk::RenderPassBeginInfo renderPassInfo;
        renderPassInfo.setRenderPass(m_renderPass)
            .setFramebuffer(m_framebuffers[imageIndex])
            .setRenderArea(vk::Rect2D{ { 0, 0 }, m_extent })
            .setClearValues(clearValues);

        // dispatch 只能在 renderPass 外录制，先给调用方一次机会
        if (preRecordCallback)
        {
            preRecordCallback(frame.commandBuffer, m_extent);
        }

        frame.commandBuffer.beginRenderPass(renderPassInfo, vk::SubpassContents::eInline);

        if (recordCallback)
        {
            recordCallback(frame.commandBuffer, m_extent);
        }

        frame.commandBuffer.endRenderPass();
        frame.commandBuffer.end();

        const vk::PipelineStageFlags waitStage = vk::PipelineStageFlagBits::eColorAttachmentOutput;

        vk::SubmitInfo submitInfo;
        submitInfo.setWaitSemaphores(frame.imageAvailable)
            .setWaitDstStageMask(waitStage)
            .setCommandBuffers(frame.commandBuffer)
            .setSignalSemaphores(frame.renderFinished);

        m_gpu->graphicsQueue().submit(submitInfo, frame.fence);

        vk::PresentInfoKHR presentInfo;
        presentInfo.setWaitSemaphores(frame.renderFinished)
            .setSwapchains(m_swapchain)
            .setImageIndices(imageIndex);

        const vk::Result presentResult = m_gpu->presentQueue().presentKHR(presentInfo);

        m_currentFrame = (m_currentFrame + 1) % framesInFlight;

        if (presentResult == vk::Result::eSuboptimalKHR)
        {
            m_needsRecreate = true;
        }
        else if (presentResult == vk::Result::eErrorOutOfDateKHR)
        {
            recreate(m_extent.width, m_extent.height);
            return false;
        }

        return true;
    }
}