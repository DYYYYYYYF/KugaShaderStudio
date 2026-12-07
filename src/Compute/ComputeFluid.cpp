#include "Compute/ComputeFluid.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>

#include "Core/Log.hpp"
#include "Gpu/GpuContext.hpp"

namespace vk::engine
{
    namespace
    {
        // 必须与着色器里的 local_size_x / local_size_y 一致
        constexpr std::uint32_t kWorkgroupSize = 16;

        // 七张存储图的 binding 约定，和 .comp 里的 layout(binding=…) 一一对应
        constexpr std::uint32_t kBindingVelocity = 0;
        constexpr std::uint32_t kBindingDye = 1;
        constexpr std::uint32_t kBindingPressure = 2;
        constexpr std::uint32_t kBindingDivergence = 3;
        constexpr std::uint32_t kBindingVelocityTmp = 4;
        constexpr std::uint32_t kBindingDyeTmp = 5;
        constexpr std::uint32_t kBindingPressureTmp = 6;
        constexpr std::uint32_t kBindingCount = 7;

        const vk::Format kFluidFormat = vk::Format::eR32G32B32A32Sfloat;
    }

    ComputeFluid::~ComputeFluid()
    {
        destroy();
    }

    bool ComputeFluid::create(GpuContext& gpu, std::uint32_t size)
    {
        if (m_gpu != nullptr)
        {
            return true;
        }

        if (!gpu.device())
        {
            return false;
        }

        if (size < 64)
        {
            size = 64;
        }

        m_gpu = &gpu;

        if (!createImages(size))
        {
            destroy();
            return false;
        }

        if (!createPipelineLayout())
        {
            destroy();
            return false;
        }

        return true;
    }

    bool ComputeFluid::createPipelineLayout()
    {
        const vk::Device device = m_gpu->device();

        try
        {
            std::array<vk::DescriptorSetLayoutBinding, kBindingCount> bindings{};
            const std::array<std::uint32_t, kBindingCount> ordering = {
                kBindingVelocity, kBindingDye, kBindingPressure, kBindingDivergence,
                kBindingVelocityTmp, kBindingDyeTmp, kBindingPressureTmp
            };

            for (std::size_t index = 0; index < bindings.size(); ++index)
            {
                bindings[index].binding = ordering[index];
                bindings[index].descriptorType = vk::DescriptorType::eStorageImage;
                bindings[index].descriptorCount = 1;
                bindings[index].stageFlags = vk::ShaderStageFlagBits::eCompute;
            }

            vk::DescriptorSetLayoutCreateInfo layoutInfo{};
            layoutInfo.bindingCount = static_cast<std::uint32_t>(bindings.size());
            layoutInfo.pBindings = bindings.data();
            m_setLayout = device.createDescriptorSetLayout(layoutInfo);

            const std::array<vk::DescriptorPoolSize, 1> poolSizes = {
                vk::DescriptorPoolSize{ vk::DescriptorType::eStorageImage, kBindingCount },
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

            const vk::PushConstantRange range{ vk::ShaderStageFlagBits::eCompute, 0,
                                              static_cast<std::uint32_t>(sizeof(PushConstants)) };

            vk::PipelineLayoutCreateInfo pipelineLayoutInfo{};
            pipelineLayoutInfo.setLayoutCount = 1;
            pipelineLayoutInfo.pSetLayouts = &m_setLayout;
            pipelineLayoutInfo.pushConstantRangeCount = 1;
            pipelineLayoutInfo.pPushConstantRanges = &range;
            m_pipelineLayout = device.createPipelineLayout(pipelineLayoutInfo);

            logInfo("Compute 流体：descriptor layout / pool 就绪（%u 张存储图，push_constant %u 字节）",
                    static_cast<unsigned>(kBindingCount),
                    static_cast<unsigned>(sizeof(PushConstants)));
            return true;
        }
        catch (const std::exception& error)
        {
            logError("Compute 流体基础设施创建异常：%s", error.what());
            return false;
        }
    }

    bool ComputeFluid::createImages(std::uint32_t size)
    {
        m_extent = vk::Extent2D{ size, size };

        if (!createStoreImage(m_velocity, size, size) ||
            !createStoreImage(m_dye, size, size) ||
            !createStoreImage(m_pressure, size, size) ||
            !createStoreImage(m_divergence, size, size) ||
            !createStoreImage(m_velocityTmp, size, size) ||
            !createStoreImage(m_dyeTmp, size, size) ||
            !createStoreImage(m_pressureTmp, size, size))
        {
            return false;
        }

        logInfo("Compute 流体：%u×%u 网格就绪，七张 %s 存储图（速度 / 染料 / 压力 / 散度 + 三张 ping-pong）",
                size, size, "RGBA32F");
        return true;
    }

    bool ComputeFluid::createStoreImage(FluidImage& target, std::uint32_t width, std::uint32_t height)
    {
        const vk::Device device = m_gpu->device();

        try
        {
            vk::ImageCreateInfo imageInfo{};
            imageInfo.imageType = vk::ImageType::e2D;
            imageInfo.format = kFluidFormat;
            imageInfo.extent = vk::Extent3D{ width, height, 1 };
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = vk::SampleCountFlagBits::e1;
            imageInfo.tiling = vk::ImageTiling::eOptimal;
            // STORAGE 供 compute 写，SAMPLED 供预览区显示管线采样染料
            imageInfo.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
            imageInfo.sharingMode = vk::SharingMode::eExclusive;
            imageInfo.initialLayout = vk::ImageLayout::eUndefined;

            target.image = device.createImage(imageInfo);

            const vk::MemoryRequirements requirements = device.getImageMemoryRequirements(target.image);

            vk::MemoryAllocateInfo allocateInfo{};
            allocateInfo.allocationSize = requirements.size;
            allocateInfo.memoryTypeIndex = m_gpu->findMemoryType(requirements.memoryTypeBits,
                                                                vk::MemoryPropertyFlagBits::eDeviceLocal);
            target.memory = device.allocateMemory(allocateInfo);
            device.bindImageMemory(target.image, target.memory, 0);

            vk::ImageViewCreateInfo viewInfo{};
            viewInfo.image = target.image;
            viewInfo.viewType = vk::ImageViewType::e2D;
            viewInfo.format = kFluidFormat;
            viewInfo.subresourceRange = vk::ImageSubresourceRange{ vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };
            target.view = device.createImageView(viewInfo);
            return true;
        }
        catch (const std::exception& error)
        {
            logError("Compute 流体存储图创建异常：%s", error.what());
            return false;
        }
    }

    void ComputeFluid::destroyStoreImage(FluidImage& target)
    {
        if (m_gpu == nullptr || !m_gpu->device())
        {
            target = FluidImage{};
            return;
        }

        const vk::Device device = m_gpu->device();

        if (target.view)
        {
            device.destroyImageView(target.view);
        }
        if (target.image)
        {
            device.destroyImage(target.image);
        }
        if (target.memory)
        {
            device.freeMemory(target.memory);
        }

        target = FluidImage{};
    }

    void ComputeFluid::destroyImages()
    {
        destroyStoreImage(m_velocity);
        destroyStoreImage(m_dye);
        destroyStoreImage(m_pressure);
        destroyStoreImage(m_divergence);
        destroyStoreImage(m_velocityTmp);
        destroyStoreImage(m_dyeTmp);
        destroyStoreImage(m_pressureTmp);
        m_imagesUploaded = false;
        m_cleared = false;
    }

    void ComputeFluid::destroyPipeline()
    {
        if (m_gpu == nullptr || !m_gpu->device())
        {
            m_pipeline = nullptr;
            return;
        }

        if (m_pipeline)
        {
            // 管线可能仍在上一帧已提交的 dispatch 上，销毁前必须等设备空闲
            m_gpu->device().waitIdle();
            m_gpu->device().destroyPipeline(m_pipeline);
            m_pipeline = nullptr;
        }
    }

    void ComputeFluid::destroy()
    {
        destroyImages();

        if (m_gpu == nullptr)
        {
            return;
        }

        const vk::Device device = m_gpu->device();

        if (device)
        {
            destroyPipeline();

            if (m_pipelineLayout)
            {
                device.destroyPipelineLayout(m_pipelineLayout);
                m_pipelineLayout = nullptr;
            }
            if (m_pool)
            {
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

        m_shaderCode.clear();
        m_pipelineDirty = true;
        m_descriptorsDirty = true;
        m_extent = vk::Extent2D{};
        m_seconds = 0.0f;
        m_gpu = nullptr;
    }

    bool ComputeFluid::ensureDescriptorSet()
    {
        if (m_gpu == nullptr || !m_set)
        {
            return false;
        }

        if (!m_descriptorsDirty)
        {
            return true;
        }

        const std::array<vk::ImageView, kBindingCount> views = {
            m_velocity.view, m_dye.view, m_pressure.view, m_divergence.view,
            m_velocityTmp.view, m_dyeTmp.view, m_pressureTmp.view
        };

        std::array<vk::DescriptorImageInfo, kBindingCount> infos{};

        for (std::size_t index = 0; index < infos.size(); ++index)
        {
            if (!views[index])
            {
                return false;
            }

            infos[index].sampler = nullptr;
            infos[index].imageView = views[index];
            infos[index].imageLayout = vk::ImageLayout::eGeneral;
        }

        std::array<vk::WriteDescriptorSet, kBindingCount> writes{};

        for (std::size_t index = 0; index < writes.size(); ++index)
        {
            writes[index].dstSet = m_set;
            writes[index].dstBinding = static_cast<std::uint32_t>(index);
            writes[index].dstArrayElement = 0;
            writes[index].descriptorCount = 1;
            writes[index].descriptorType = vk::DescriptorType::eStorageImage;
            writes[index].pImageInfo = &infos[index];
        }

        m_gpu->device().updateDescriptorSets(static_cast<std::uint32_t>(writes.size()),
                                             writes.data(), 0, nullptr);
        m_descriptorsDirty = false;
        return true;
    }

    bool ComputeFluid::setShader(std::vector<std::uint32_t> code)
    {
        if (code.empty())
        {
            logWarning("Compute 流体：收到空 SPIR-V，继续沿用旧管线");
            return false;
        }

        m_shaderCode = std::move(code);
        m_pipelineDirty = true;

        // 首次拿到 SPIR-V 时 m_pipeline 还是空的，也必须走一次创建；
        // createPipeline 失败时不会销毁旧管线，所以热更新失败能继续用旧版本跑。
        return createPipeline();
    }

    bool ComputeFluid::createPipeline()
    {
        if (m_gpu == nullptr || !m_pipelineLayout)
        {
            return false;
        }

        if (m_shaderCode.empty())
        {
            return false;
        }

        if (!ensureDescriptorSet())
        {
            return false;
        }

        const vk::Device device = m_gpu->device();

        try
        {
            const vk::ShaderModule module = device.createShaderModule(
                vk::ShaderModuleCreateInfo{ {}, m_shaderCode.size() * sizeof(std::uint32_t), m_shaderCode.data() });

            const vk::PipelineShaderStageCreateInfo stage{ {}, vk::ShaderStageFlagBits::eCompute, module, "main" };

            vk::ComputePipelineCreateInfo pipelineInfo{};
            pipelineInfo.stage = stage;
            pipelineInfo.layout = m_pipelineLayout;

            const vk::ResultValue<vk::Pipeline> created = device.createComputePipeline(nullptr, pipelineInfo);

            if (created.result != vk::Result::eSuccess)
            {
                device.destroyShaderModule(module);
                logError("Compute 流体管线创建失败：%s", vk::to_string(created.result).c_str());
                return false;
            }

            destroyPipeline();
            m_pipeline = created.value;
            device.destroyShaderModule(module);

            m_pipelineDirty = false;
            logInfo("Compute 流体管线就绪：%u×%u 网格，local_size %u×%u，Jacobi %u 次压力迭代",
                    m_extent.width, m_extent.height, kWorkgroupSize, kWorkgroupSize, m_jacobiIterations);
            return true;
        }
        catch (const std::exception& error)
        {
            logError("Compute 流体管线创建异常：%s", error.what());
            return false;
        }
    }

    void ComputeFluid::transitionTo(vk::CommandBuffer commandBuffer, FluidImage& target,
                                    vk::ImageLayout oldLayout, vk::ImageLayout newLayout)
    {
        if (!target.image)
        {
            return;
        }

        vk::ImageMemoryBarrier barrier{};
        barrier.oldLayout = oldLayout;
        barrier.newLayout = newLayout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = target.image;
        barrier.subresourceRange = vk::ImageSubresourceRange{ vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };
        barrier.srcAccessMask = newLayout == vk::ImageLayout::eShaderReadOnlyOptimal
                                    ? vk::AccessFlagBits::eShaderWrite
                                    : vk::AccessFlagBits::eShaderWrite;
        barrier.dstAccessMask = newLayout == vk::ImageLayout::eShaderReadOnlyOptimal
                                    ? vk::AccessFlagBits::eShaderRead
                                    : (vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite);

        commandBuffer.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader,
                                      newLayout == vk::ImageLayout::eShaderReadOnlyOptimal
                                          ? vk::PipelineStageFlagBits::eFragmentShader
                                          : vk::PipelineStageFlagBits::eComputeShader,
                                      vk::DependencyFlags{}, 0, nullptr, 0, nullptr, 1, &barrier);
    }

    void ComputeFluid::record(vk::CommandBuffer commandBuffer, float deltaSeconds)
    {
        if (m_gpu == nullptr || !m_pipeline || !ensureDescriptorSet())
        {
            return;
        }

        m_seconds += deltaSeconds;

        const std::uint32_t groups = (m_extent.width + kWorkgroupSize - 1) / kWorkgroupSize;

        // 首帧：七张图一起从 UNDEFINED 迁到 GENERAL
        if (!m_imagesUploaded)
        {
            const std::array<FluidImage*, kBindingCount> images = {
                &m_velocity, &m_dye, &m_pressure, &m_divergence,
                &m_velocityTmp, &m_dyeTmp, &m_pressureTmp
            };
            for (FluidImage* image : images)
            {
                transitionTo(commandBuffer, *image, vk::ImageLayout::eUndefined,
                             vk::ImageLayout::eGeneral);
            }
            m_imagesUploaded = true;
        }
        else
        {
            // 染料每帧末被转成 SHADER_READ_ONLY 给显示管线采样，这里转回 GENERAL 才能写
            transitionTo(commandBuffer, m_dye, vk::ImageLayout::eShaderReadOnlyOptimal,
                         vk::ImageLayout::eGeneral);
        }

        const float dt = std::clamp(deltaSeconds, 0.001f, 0.05f);

        PushConstants base{};
        base.width = static_cast<std::int32_t>(m_extent.width);
        base.height = static_cast<std::int32_t>(m_extent.height);
        base.dt = dt;
        // 染料耗散必须按「每秒保留 55%」折算到这一帧：
        // 早期直接写 0.985（当作 60 帧/秒）在关掉垂直同步后是每帧 0.985，
        // 200+ fps 时一秒就掉到 0.05，拖动后两秒画面看起来染料凭空消失。
        base.dissipation = std::pow(0.72f, dt);
        base.viscosity = 0.0f;
        base.iterations = static_cast<std::int32_t>(m_jacobiIterations);

        const vk::MemoryBarrier memoryBarrier{ vk::AccessFlagBits::eShaderWrite,
                                               vk::AccessFlagBits::eShaderRead |
                                                   vk::AccessFlagBits::eShaderWrite };

        const auto dispatch = [&](PushConstants constants) {
            commandBuffer.pushConstants(m_pipelineLayout, vk::ShaderStageFlagBits::eCompute,
                                        0, static_cast<std::uint32_t>(sizeof(PushConstants)), &constants);
            commandBuffer.dispatch(groups, groups, 1);
            commandBuffer.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader,
                                          vk::PipelineStageFlagBits::eComputeShader,
                                          vk::DependencyFlags{}, 1, &memoryBarrier,
                                          0, nullptr, 0, nullptr);
        };

        commandBuffer.bindPipeline(vk::PipelineBindPoint::eCompute, m_pipeline);
        commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_pipelineLayout,
                                         0, 1, &m_set, 0, nullptr);

        // 首帧清空压力 / 散度：否则 UNDEFINED 内容会直接污染压力场
        if (!m_cleared)
        {
            PushConstants clear = base;
            clear.pass = static_cast<std::int32_t>(Pass::Clear);
            dispatch(clear);
            m_cleared = true;
        }

        // 1) 鼠标注入：速度加位移、染料加颜色
        if (m_splat.active)
        {
            PushConstants splat = base;
            splat.pass = static_cast<std::int32_t>(Pass::Splat);
            splat.splat[0] = m_splat.x;
            splat.splat[1] = m_splat.y;
            splat.splat[2] = m_splat.deltaX * m_splat.velocityScale;
            splat.splat[3] = m_splat.deltaY * m_splat.velocityScale;
            splat.splatColor[0] = m_splat.color[0];
            splat.splatColor[1] = m_splat.color[1];
            splat.splatColor[2] = m_splat.color[2];
            splat.splatColor[3] = m_splat.radius;
            dispatch(splat);
        }

        // 2) 速度自平流：velocity -> velocityTmp，再拷回 velocity
        {
            PushConstants advect = base;
            advect.pass = static_cast<std::int32_t>(Pass::AdvectVelocity);
            dispatch(advect);

            PushConstants copy = base;
            copy.pass = static_cast<std::int32_t>(Pass::CopyVelocity);
            dispatch(copy);
        }

        // 3) 散度：只算一次，Jacobi 阶段反复读
        {
            PushConstants divergence = base;
            divergence.pass = static_cast<std::int32_t>(Pass::Divergence);
            dispatch(divergence);
        }

        // 4) 压力泊松：Jacobi 迭代在两张压力图之间 ping-pong
        for (std::uint32_t iteration = 0; iteration < m_jacobiIterations; ++iteration)
        {
            PushConstants jacobi = base;
            jacobi.pass = static_cast<std::int32_t>(iteration % 2 == 0 ? Pass::JacobiPressure
                                                                       : Pass::CopyPressure);
            jacobi.iterations = static_cast<std::int32_t>(iteration);
            dispatch(jacobi);
        }

        // 5) 减梯度：velocity -= grad(pressure)
        {
            PushConstants gradient = base;
            gradient.pass = static_cast<std::int32_t>(Pass::GradientSubtract);
            dispatch(gradient);
        }

        // 6) 染料自平流：dye -> dyeTmp，再拷回 dye
        {
            PushConstants advect = base;
            advect.pass = static_cast<std::int32_t>(Pass::AdvectDye);
            dispatch(advect);

            PushConstants copy = base;
            copy.pass = static_cast<std::int32_t>(Pass::CopyDye);
            dispatch(copy);
        }

        // 交给显示管线采样，下一帧开头再转回 GENERAL
        transitionTo(commandBuffer, m_dye, vk::ImageLayout::eGeneral,
                     vk::ImageLayout::eShaderReadOnlyOptimal);

        if (!m_loggedFirstFrame)
        {
            m_loggedFirstFrame = true;
            logInfo("GPU 流体首帧完成：%u×%u，%u 次 Jacobi，dt %.3f，disp %ux%u",
                    m_extent.width, m_extent.height, m_jacobiIterations, dt, groups, groups);
        }
    }

    std::string ComputeFluid::description() const
    {
        return "GPU 流体（512×512，Stable Fluids：splat / advect / divergence / Jacobi ×24 / 减梯度）";
    }
}