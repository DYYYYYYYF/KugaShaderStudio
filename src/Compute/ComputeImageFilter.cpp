#include "Compute/ComputeImageFilter.hpp"

#include <array>
#include <cstring>
#include <exception>

#include "Core/Log.hpp"
#include "Gpu/GpuContext.hpp"

namespace vk::engine
{
    namespace
    {
        // 与着色器里的 local_size_x / local_size_y / local_size_z = 16 1 1 对齐
        constexpr std::uint32_t kWorkgroupSize = 16;
        constexpr std::uint32_t kComputeBindingOutput = 0;
        constexpr std::uint32_t kComputeBindingInput = 1;
    }

    ComputeImageFilter::~ComputeImageFilter()
    {
        destroy();
    }

    bool ComputeImageFilter::create(GpuContext& gpu)
    {
        if (m_gpu != nullptr)
        {
            return true;
        }

        if (!gpu.device())
        {
            return false;
        }

        m_gpu = &gpu;
        const vk::Device device = m_gpu->device();

        try
        {
            std::array<vk::DescriptorSetLayoutBinding, 2> bindings{};

            // binding 0：输出 storage image，计算着色器里是 layout(rgba8) uniform image2D
            bindings[0].binding = kComputeBindingOutput;
            bindings[0].descriptorType = vk::DescriptorType::eStorageImage;
            bindings[0].descriptorCount = 1;
            bindings[0].stageFlags = vk::ShaderStageFlagBits::eCompute;

            // binding 1：输入 albedo，与图形侧共用同一张 vk::ImageView，不做拷贝
            bindings[1].binding = kComputeBindingInput;
            bindings[1].descriptorType = vk::DescriptorType::eCombinedImageSampler;
            bindings[1].descriptorCount = 1;
            bindings[1].stageFlags = vk::ShaderStageFlagBits::eCompute;

            vk::DescriptorSetLayoutCreateInfo layoutInfo{};
            layoutInfo.bindingCount = static_cast<std::uint32_t>(bindings.size());
            layoutInfo.pBindings = bindings.data();
            m_setLayout = device.createDescriptorSetLayout(layoutInfo);

            const std::array<vk::DescriptorPoolSize, 2> poolSizes = {
                vk::DescriptorPoolSize{ vk::DescriptorType::eStorageImage, 1 },
                vk::DescriptorPoolSize{ vk::DescriptorType::eCombinedImageSampler, 1 },
            };

            vk::DescriptorPoolCreateInfo poolInfo{};
            poolInfo.maxSets = 1;
            poolInfo.poolSizeCount = static_cast<std::uint32_t>(poolSizes.size());
            poolInfo.pPoolSizes = poolSizes.data();
            m_pool = device.createDescriptorPool(poolInfo);

            vk::DescriptorSetAllocateInfo allocateInfo{};
            allocateInfo.descriptorPool = m_pool;
            allocateInfo.descriptorSetCount = 1;
            allocateInfo.pSetLayouts = &m_setLayout;
            m_set = device.allocateDescriptorSets(allocateInfo).front();

            // push_constant 只服务 compute：与图形侧 128 字节约定互不影响
            const vk::PushConstantRange range{ vk::ShaderStageFlagBits::eCompute, 0,
                                              static_cast<std::uint32_t>(sizeof(PushConstants)) };

            vk::PipelineLayoutCreateInfo pipelineLayoutInfo{};
            pipelineLayoutInfo.setLayoutCount = 1;
            pipelineLayoutInfo.pSetLayouts = &m_setLayout;
            pipelineLayoutInfo.pushConstantRangeCount = 1;
            pipelineLayoutInfo.pPushConstantRanges = &range;
            m_pipelineLayout = device.createPipelineLayout(pipelineLayoutInfo);

            logInfo("Compute 图像处理：descriptor layout / pool / set 与 pipeline layout 就绪（push_constant %u 字节）",
                    static_cast<unsigned>(sizeof(PushConstants)));
            return true;
        }
        catch (const std::exception& error)
        {
            logError("Compute 图像处理基础设施创建异常：%s", error.what());
            destroy();
            return false;
        }
    }

    void ComputeImageFilter::destroy()
    {
        destroyOutput();

        if (m_gpu == nullptr)
        {
            return;
        }

        const vk::Device device = m_gpu->device();

        if (device)
        {
            if (m_pipeline)
            {
                device.destroyPipeline(m_pipeline);
                m_pipeline = nullptr;
            }
            if (m_pipelineLayout)
            {
                device.destroyPipelineLayout(m_pipelineLayout);
                m_pipelineLayout = nullptr;
            }
            if (m_pool)
            {
                // set 随 pool 一起释放，不单独 free
                device.destroyDescriptorPool(m_pool);
                m_pool = nullptr;
                m_set = nullptr;
            }
            if (m_setLayout)
            {
                device.destroyDescriptorSetLayout(m_setLayout);
                m_setLayout = nullptr;
            }
        }

        m_gpu = nullptr;
        m_shaderCode.clear();
        m_pipelineDirty = false;
        m_descriptorsDirty = true;
        m_boundSource = nullptr;
        m_boundSampler = nullptr;
        m_loggedWidth = 0;
        m_loggedHeight = 0;
    }

    void ComputeImageFilter::destroyOutput()
    {
        if (m_outputView && m_gpu != nullptr && m_gpu->device())
        {
            m_gpu->device().destroyImageView(m_outputView);
        }
        m_outputView = nullptr;

        if (m_outputImage && m_gpu != nullptr && m_gpu->device())
        {
            m_gpu->device().destroyImage(m_outputImage);
        }
        m_outputImage = nullptr;

        if (m_outputMemory && m_gpu != nullptr && m_gpu->device())
        {
            m_gpu->device().freeMemory(m_outputMemory);
        }
        m_outputMemory = nullptr;

        m_extent = vk::Extent2D{};
        m_outputLayout = vk::ImageLayout::eUndefined;
        m_descriptorsDirty = true;
    }

    bool ComputeImageFilter::setShader(std::vector<std::uint32_t> code)
    {
        if (code.empty())
        {
            logWarning("Compute 图像处理：SPIR-V 为空，保留现有管线");
            return false;
        }

        m_shaderCode = std::move(code);
        m_pipelineDirty = true;

        // 立刻重建一次：热更新保存后下一帧就能用上新管线
        if (m_gpu == nullptr || !m_gpu->device() || !m_pipelineLayout)
        {
            return false;
        }

        const vk::Device device = m_gpu->device();

        try
        {
            vk::ShaderModuleCreateInfo moduleInfo{};
            moduleInfo.codeSize = m_shaderCode.size() * sizeof(std::uint32_t);
            moduleInfo.pCode = m_shaderCode.data();
            const vk::ShaderModule module = device.createShaderModule(moduleInfo);

            vk::ComputePipelineCreateInfo createInfo{};
            createInfo.stage.stage = vk::ShaderStageFlagBits::eCompute;
            createInfo.stage.module = module;
            createInfo.stage.pName = "main";
            createInfo.layout = m_pipelineLayout;

            const vk::ResultValue<vk::Pipeline> created =
                device.createComputePipeline(vk::PipelineCache{}, createInfo);

            device.destroyShaderModule(module);

            if (created.result != vk::Result::eSuccess || !created.value)
            {
                logError("Compute 图像处理管线创建失败：%s（保留旧管线）",
                         vk::to_string(created.result).c_str());
                return false;
            }

            if (m_pipeline)
            {
                // 旧管线可能还挂在上一帧已提交的 dispatch 上，先等设备空闲再销毁，
                // 否则触发 VUID-vkDestroyPipeline-pipeline-00765
                device.waitIdle();
                device.destroyPipeline(m_pipeline);
            }

            m_pipeline = created.value;
            m_pipelineDirty = false;
            logInfo("Compute 图像处理管线创建完成（dispatch 前写入 GENERAL，dispatch 后转 SHADER_READ_ONLY）");
            return true;
        }
        catch (const std::exception& error)
        {
            logError("Compute 图像处理管线创建异常：%s（保留旧管线）", error.what());
            return false;
        }
    }

    bool ComputeImageFilter::ensureOutput(std::uint32_t width, std::uint32_t height)
    {
        if (m_gpu == nullptr || !m_gpu->device())
        {
            return false;
        }

        if (width == 0 || height == 0)
        {
            return false;
        }

        if (m_outputImage && m_extent.width == width && m_extent.height == height)
        {
            return true;
        }

        const vk::Device device = m_gpu->device();

        // 旧图可能正在 GPU 上被读，重建前先等空闲；这一步只在换贴图 / 换尺寸时发生
        device.waitIdle();
        destroyOutput();

        try
        {
            vk::ImageCreateInfo imageInfo{};
            imageInfo.imageType = vk::ImageType::e2D;
            imageInfo.format = vk::Format::eR8G8B8A8Unorm;
            imageInfo.extent = vk::Extent3D{ width, height, 1 };
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = vk::SampleCountFlagBits::e1;
            imageInfo.tiling = vk::ImageTiling::eOptimal;
            // STORAGE 供 compute 写，SAMPLED 供预览区全屏显示采样
            imageInfo.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
            imageInfo.sharingMode = vk::SharingMode::eExclusive;
            imageInfo.initialLayout = vk::ImageLayout::eUndefined;

            m_outputImage = device.createImage(imageInfo);

            const vk::MemoryRequirements requirements = device.getImageMemoryRequirements(m_outputImage);

            vk::MemoryAllocateInfo allocateInfo{};
            allocateInfo.allocationSize = requirements.size;
            allocateInfo.memoryTypeIndex = m_gpu->findMemoryType(requirements.memoryTypeBits,
                                                                vk::MemoryPropertyFlagBits::eDeviceLocal);
            m_outputMemory = device.allocateMemory(allocateInfo);
            device.bindImageMemory(m_outputImage, m_outputMemory, 0);

            vk::ImageViewCreateInfo viewInfo{};
            viewInfo.image = m_outputImage;
            viewInfo.viewType = vk::ImageViewType::e2D;
            viewInfo.format = vk::Format::eR8G8B8A8Unorm;
            viewInfo.subresourceRange = vk::ImageSubresourceRange{
                vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1
            };
            m_outputView = device.createImageView(viewInfo);

            m_extent = vk::Extent2D{ width, height };
            m_outputLayout = vk::ImageLayout::eUndefined;
            m_descriptorsDirty = true;

            logInfo("Compute 输出 storage image 重建：%ux%u（eR8G8B8A8Unorm，STORAGE | SAMPLED）",
                    width, height);
            return true;
        }
        catch (const std::exception& error)
        {
            logError("Compute 输出 storage image 创建异常：%s", error.what());
            destroyOutput();
            return false;
        }
    }

    bool ComputeImageFilter::ensureDescriptors(vk::ImageView source, vk::Sampler sampler)
    {
        if (!m_set || !m_outputView || !source || !sampler)
        {
            return false;
        }

        if (!m_descriptorsDirty && m_boundSource == source && m_boundSampler == sampler)
        {
            return true;
        }

        const vk::Device device = m_gpu->device();

        try
        {
            const vk::DescriptorImageInfo outputInfo{ nullptr, m_outputView,
                                                      vk::ImageLayout::eGeneral };
            const vk::DescriptorImageInfo inputInfo{ sampler, source,
                                                     vk::ImageLayout::eShaderReadOnlyOptimal };

            const std::array<vk::WriteDescriptorSet, 2> writes = {
                vk::WriteDescriptorSet{ m_set, kComputeBindingOutput, 0, 1,
                                        vk::DescriptorType::eStorageImage, &outputInfo },
                vk::WriteDescriptorSet{ m_set, kComputeBindingInput, 0, 1,
                                        vk::DescriptorType::eCombinedImageSampler, &inputInfo },
            };

            device.updateDescriptorSets(static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);

            m_boundSource = source;
            m_boundSampler = sampler;
            m_descriptorsDirty = false;
            return true;
        }
        catch (const std::exception& error)
        {
            logError("Compute 图像处理 descriptor 更新异常：%s", error.what());
            return false;
        }
    }

    void ComputeImageFilter::transitionOutput(vk::CommandBuffer commandBuffer,
                                              vk::ImageLayout newLayout,
                                              vk::AccessFlags sourceAccess,
                                              vk::AccessFlags destinationAccess,
                                              vk::PipelineStageFlags sourceStage,
                                              vk::PipelineStageFlags destinationStage)
    {
        if (!m_outputImage || m_outputLayout == newLayout)
        {
            return;
        }

        vk::ImageMemoryBarrier barrier{};
        barrier.oldLayout = m_outputLayout;
        barrier.newLayout = newLayout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = m_outputImage;
        barrier.subresourceRange = vk::ImageSubresourceRange{
            vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1
        };
        barrier.srcAccessMask = sourceAccess;
        barrier.dstAccessMask = destinationAccess;

        commandBuffer.pipelineBarrier(sourceStage, destinationStage,
                                      vk::DependencyFlags{},
                                      0, nullptr,
                                      0, nullptr,
                                      1, &barrier);

        m_outputLayout = newLayout;
    }

    void ComputeImageFilter::record(vk::CommandBuffer commandBuffer,
                                    vk::ImageView source,
                                    vk::Sampler sampler,
                                    vk::ImageLayout sourceLayout)
    {
        (void)sourceLayout;

        if (m_gpu == nullptr || !commandBuffer || !m_pipeline || !m_outputView)
        {
            return;
        }

        if (!ensureDescriptors(source, sampler))
        {
            return;
        }

        const std::uint32_t groupX = (m_extent.width + kWorkgroupSize - 1) / kWorkgroupSize;
        const std::uint32_t groupY = (m_extent.height + kWorkgroupSize - 1) / kWorkgroupSize;

        // 上一帧 fragment 采过这张图，这里必须先回 GENERAL 才能当 storage 写
        transitionOutput(commandBuffer,
                         vk::ImageLayout::eGeneral,
                         vk::AccessFlagBits::eShaderRead,
                         vk::AccessFlagBits::eShaderWrite,
                         vk::PipelineStageFlagBits::eFragmentShader | vk::PipelineStageFlagBits::eComputeShader,
                         vk::PipelineStageFlagBits::eComputeShader);

        PushConstants constants{};
        constants.mode = static_cast<std::int32_t>(m_mode);
        constants.width = static_cast<std::int32_t>(m_extent.width);
        constants.height = static_cast<std::int32_t>(m_extent.height);
        constants.sigma = m_sigma;
        constants.kernelScale = 1.0f;

        commandBuffer.bindPipeline(vk::PipelineBindPoint::eCompute, m_pipeline);
        commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_pipelineLayout, 0, 1, &m_set, 0, nullptr);
        commandBuffer.pushConstants(m_pipelineLayout,
                                    vk::ShaderStageFlagBits::eCompute,
                                    0, static_cast<std::uint32_t>(sizeof(PushConstants)), &constants);
        commandBuffer.dispatch(groupX, groupY, 1);

        // compute 写完立刻转成「可被片段着色器采样」，中间不留 SHADER_WRITE 隐患
        transitionOutput(commandBuffer,
                         vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::AccessFlagBits::eShaderWrite,
                         vk::AccessFlagBits::eShaderRead,
                         vk::PipelineStageFlagBits::eComputeShader,
                         vk::PipelineStageFlagBits::eFragmentShader);

        if (m_loggedWidth != m_extent.width || m_loggedHeight != m_extent.height)
        {
            m_loggedWidth = m_extent.width;
            m_loggedHeight = m_extent.height;
            logInfo("Compute 图像处理 dispatch：%ux%u 像素，local_size %ux%u → 工作组 %u×%u×1",
                    m_extent.width, m_extent.height, kWorkgroupSize, 1u, groupX, groupY);
        }
    }

    const char* ComputeImageFilter::modeName() const
    {
        switch (m_mode)
        {
        case Mode::Sobel:
            return "边缘检测（Sobel）";
        case Mode::Gaussian:
            return "高斯模糊";
        case Mode::Grayscale:
        default:
            return "灰度";
        }
    }
}