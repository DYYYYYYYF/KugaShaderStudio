#define VK_USE_PLATFORM_WIN32_KHR 1

#include "Compute/ComputeParticles.hpp"

#include "Core/Log.hpp"
#include "Gpu/GpuContext.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <exception>
#include <random>

namespace vk::engine
{
    namespace
    {
        // 一个工作组 256 个粒子：4 万粒子 = 160 个工作组，dispatch 只算一次
        constexpr std::uint32_t kParticleWorkgroup = 256;

        // 火焰根 / 尾的颜色，写进 FrameUniform 的两段渐变
        constexpr std::array<float, 4> kColorHot{ 1.00f, 0.66f, 0.18f, 1.0f };
        constexpr std::array<float, 4> kColorCool{ 0.72f, 0.08f, 0.02f, 1.0f };

        constexpr std::uint32_t kBindingFrame = 0;
        constexpr std::uint32_t kBindingParticles = 1;
    }

    ComputeParticles::~ComputeParticles()
    {
        destroy();
    }

    bool ComputeParticles::create(GpuContext& gpu, std::uint32_t count)
    {
        if (m_gpu != nullptr)
        {
            return true;
        }

        m_gpu = &gpu;
        m_count = (count == 0) ? 40960u : count;

        vk::Device device = gpu.device();
        if (!device)
        {
            logError("粒子示例：逻辑设备尚未创建");
            m_gpu = nullptr;
            return false;
        }

        try
        {
            vk::DescriptorSetLayoutBinding bindings[2]{};
            bindings[0].binding = kBindingFrame;
            bindings[0].descriptorType = vk::DescriptorType::eUniformBuffer;
            bindings[0].descriptorCount = 1;
            bindings[0].stageFlags = vk::ShaderStageFlagBits::eCompute | vk::ShaderStageFlagBits::eVertex;

            bindings[1].binding = kBindingParticles;
            bindings[1].descriptorType = vk::DescriptorType::eStorageBuffer;
            bindings[1].descriptorCount = 1;
            bindings[1].stageFlags = vk::ShaderStageFlagBits::eCompute | vk::ShaderStageFlagBits::eVertex;

            vk::DescriptorSetLayoutCreateInfo layoutInfo{};
            layoutInfo.bindingCount = 2;
            layoutInfo.pBindings = bindings;
            m_setLayout = device.createDescriptorSetLayout(layoutInfo);

            std::array<vk::DescriptorPoolSize, 2> poolSizes{};
            poolSizes[0].type = vk::DescriptorType::eUniformBuffer;
            poolSizes[0].descriptorCount = 1;
            poolSizes[1].type = vk::DescriptorType::eStorageBuffer;
            poolSizes[1].descriptorCount = 1;

            vk::DescriptorPoolCreateInfo poolInfo{};
            poolInfo.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
            poolInfo.maxSets = 1;
            poolInfo.poolSizeCount = static_cast<std::uint32_t>(poolSizes.size());
            poolInfo.pPoolSizes = poolSizes.data();
            m_pool = device.createDescriptorPool(poolInfo);

            vk::DescriptorSetAllocateInfo setInfo{};
            setInfo.descriptorPool = m_pool;
            setInfo.descriptorSetCount = 1;
            setInfo.pSetLayouts = &m_setLayout;
            m_set = device.allocateDescriptorSets(setInfo).front();

            // 两套 pipelineLayout 共用同一个 setLayout：compute 与 vertex 看到的是同一组 binding
            vk::PipelineLayoutCreateInfo computeLayoutInfo{};
            computeLayoutInfo.setLayoutCount = 1;
            computeLayoutInfo.pSetLayouts = &m_setLayout;
            m_computeLayout = device.createPipelineLayout(computeLayoutInfo);

            vk::PipelineLayoutCreateInfo graphicsLayoutInfo{};
            graphicsLayoutInfo.setLayoutCount = 1;
            graphicsLayoutInfo.pSetLayouts = &m_setLayout;
            m_graphicsLayout = device.createPipelineLayout(graphicsLayoutInfo);
        }
        catch (const std::exception& error)
        {
            logError("粒子示例基础设施创建失败：%s", error.what());
            destroy();
            return false;
        }

        if (!createBuffers())
        {
            destroy();
            return false;
        }

        if (!ensureDescriptorSet())
        {
            destroy();
            return false;
        }

        logInfo("Compute 粒子示例就绪：%u 个粒子（每粒子 48 字节，SSBO %.2f MiB），dispatch %u×1×1",
                m_count,
                static_cast<double>(m_particleBytes) / (1024.0 * 1024.0),
                (m_count + kParticleWorkgroup - 1) / kParticleWorkgroup);
        return true;
    }

    bool ComputeParticles::createBuffers()
    {
        if (m_gpu == nullptr)
        {
            return false;
        }

        GpuContext& gpu = *m_gpu;

        m_particleBytes = static_cast<vk::DeviceSize>(m_count) * sizeof(Particle);
        m_particleBuffer = gpu.createBuffer(m_particleBytes,
                                            vk::BufferUsageFlagBits::eStorageBuffer |
                                                vk::BufferUsageFlagBits::eVertexBuffer,
                                            true);
        m_uniformBuffer = gpu.createBuffer(sizeof(FrameUniform),
                                           vk::BufferUsageFlagBits::eUniformBuffer,
                                           true);

        if (!m_particleBuffer.buffer || !m_uniformBuffer.buffer)
        {
            logError("粒子示例：粒子缓冲或帧参数缓冲创建失败（%u 个粒子）", m_count);
            return false;
        }

        // 初值由宿主端填：位置撒在发射器附近，寿命错开，否则第一帧全部同时重生会闪一下
        std::mt19937 rng(0x4bu);
        std::uniform_real_distribution<float> offset(-1.0f, 1.0f);
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);

        Particle* particles = static_cast<Particle*>(m_particleBuffer.mapped);
        if (particles != nullptr)
        {
            const float life = (m_settings.lifeSpan > 0.01f) ? m_settings.lifeSpan : 2.2f;
            for (std::uint32_t index = 0; index < m_count; ++index)
            {
                Particle& particle = particles[index];
                const float t = unit(rng);
                const float spread = m_settings.spread;

                particle.positionLife[0] = m_settings.emitterX + offset(rng) * spread * 0.35f;
                particle.positionLife[1] = m_settings.emitterY + t * life * m_settings.riseSpeed * 0.35f;
                particle.positionLife[2] = 0.0f;
                particle.positionLife[3] = life * (1.0f - t * 0.92f);

                particle.velocity[0] = offset(rng) * spread;
                particle.velocity[1] = m_settings.riseSpeed * (0.55f + unit(rng) * 0.65f);
                particle.velocity[2] = 0.0f;
                particle.velocity[3] = unit(rng);

                particle.color[0] = kColorHot[0];
                particle.color[1] = kColorHot[1];
                particle.color[2] = kColorHot[2];
                particle.color[3] = 1.0f;
            }

            std::memset(m_uniformBuffer.mapped, 0, sizeof(FrameUniform));
            gpu.flushBuffer(m_particleBuffer);
            gpu.flushBuffer(m_uniformBuffer);
        }
        else
        {
            logWarning("粒子缓冲未映射到宿主内存，初值将在首帧由 compute 自行生成");
        }

        logInfo("粒子缓冲：%u × %zu 字节 = %.2f MiB（host visible，一次性上传初值）",
                m_count, sizeof(Particle),
                static_cast<double>(m_particleBytes) / (1024.0 * 1024.0));
        return true;
    }

    bool ComputeParticles::ensureDescriptorSet()
    {
        if (m_gpu == nullptr || !m_set || !m_particleBuffer.buffer || !m_uniformBuffer.buffer)
        {
            return false;
        }

        if (!m_descriptorsDirty)
        {
            return true;
        }

        try
        {
            vk::DescriptorBufferInfo frameInfo{};
            frameInfo.buffer = m_uniformBuffer.buffer;
            frameInfo.offset = 0;
            frameInfo.range = sizeof(FrameUniform);

            vk::DescriptorBufferInfo particleInfo{};
            particleInfo.buffer = m_particleBuffer.buffer;
            particleInfo.offset = 0;
            particleInfo.range = m_particleBytes;

            std::array<vk::WriteDescriptorSet, 2> writes{};
            writes[0].dstSet = m_set;
            writes[0].dstBinding = kBindingFrame;
            writes[0].descriptorCount = 1;
            writes[0].descriptorType = vk::DescriptorType::eUniformBuffer;
            writes[0].pBufferInfo = &frameInfo;

            writes[1].dstSet = m_set;
            writes[1].dstBinding = kBindingParticles;
            writes[1].descriptorCount = 1;
            writes[1].descriptorType = vk::DescriptorType::eStorageBuffer;
            writes[1].pBufferInfo = &particleInfo;

            m_gpu->device().updateDescriptorSets(static_cast<std::uint32_t>(writes.size()),
                                                 writes.data(), 0, nullptr);
        }
        catch (const std::exception& error)
        {
            logError("粒子 descriptor 更新失败：%s", error.what());
            return false;
        }

        m_descriptorsDirty = false;
        return true;
    }

    bool ComputeParticles::setComputeShader(std::vector<std::uint32_t> code)
    {
        if (code.empty())
        {
            logWarning("粒子 compute 着色器为空，保留旧管线");
            return false;
        }

        if (m_computeCode == code && m_computePipeline)
        {
            return true;
        }

        m_computeCode = std::move(code);
        return createComputePipeline();
    }

    bool ComputeParticles::createComputePipeline()
    {
        if (m_gpu == nullptr || m_computeCode.empty() || !m_computeLayout)
        {
            return false;
        }

        vk::Device device = m_gpu->device();

        try
        {
            vk::ShaderModuleCreateInfo moduleInfo{};
            moduleInfo.codeSize = m_computeCode.size() * sizeof(std::uint32_t);
            moduleInfo.pCode = m_computeCode.data();
            vk::ShaderModule module = device.createShaderModule(moduleInfo);

            vk::PipelineShaderStageCreateInfo stage{};
            stage.stage = vk::ShaderStageFlagBits::eCompute;
            stage.module = module;
            stage.pName = "main";

            vk::ComputePipelineCreateInfo pipelineInfo{};
            pipelineInfo.stage = stage;
            pipelineInfo.layout = m_computeLayout;

            const vk::ResultValue<vk::Pipeline> created =
                device.createComputePipeline(vk::PipelineCache{}, pipelineInfo);

            device.destroyShaderModule(module);

            if (created.result != vk::Result::eSuccess || !created.value)
            {
                logError("粒子 compute 管线创建失败：%s（保留旧管线）",
                         vk::to_string(created.result).c_str());
                return false;
            }

            if (m_computePipeline)
            {
                // 旧管线可能还在 GPU 上跑上一帧的 dispatch，销毁前等设备空闲
                device.waitIdle();
                device.destroyPipeline(m_computePipeline);
            }

            m_computePipeline = created.value;
            logInfo("粒子 compute 管线就绪：%u 个粒子就地更新（无二次缓冲，靠 barrier 划清读写）",
                    m_count);
            return true;
        }
        catch (const std::exception& error)
        {
            logError("粒子 compute 管线创建异常：%s（保留旧管线）", error.what());
            return false;
        }
    }

    bool ComputeParticles::setGraphicsShaders(std::vector<std::uint32_t> vertexCode,
                                              std::vector<std::uint32_t> fragmentCode)
    {
        if (vertexCode.empty() || fragmentCode.empty())
        {
            logWarning("粒子绘制着色器为空，保留旧管线");
            return false;
        }

        m_vertexCode = std::move(vertexCode);
        m_fragmentCode = std::move(fragmentCode);

        // pipeline 需要 renderPass：由 PreviewPanel 在拿到 renderPass 后调用 createGraphicsPipeline
        destroyGraphicsPipeline();
        return true;
    }

    void ComputeParticles::destroyGraphicsPipeline()
    {
        if (m_gpu == nullptr)
        {
            return;
        }

        if (m_graphicsPipeline)
        {
            // 绘制管线可能还在上一帧已提交的 command buffer 里，销毁前等设备空闲
            m_gpu->device().waitIdle();
            m_gpu->device().destroyPipeline(m_graphicsPipeline);
            m_graphicsPipeline = nullptr;
        }

        m_boundRenderPass = nullptr;
    }

    bool ComputeParticles::createGraphicsPipeline(vk::RenderPass renderPass)
    {
        if (m_gpu == nullptr || !renderPass || !m_graphicsLayout)
        {
            return false;
        }

        if (!m_vertexCode.empty() && !m_fragmentCode.empty() && m_graphicsPipeline &&
            m_boundRenderPass == renderPass)
        {
            return true;
        }

        if (m_vertexCode.empty() || m_fragmentCode.empty())
        {
            return false;
        }

        vk::Device device = m_gpu->device();

        try
        {
            auto makeModule = [&](const std::vector<std::uint32_t>& code) -> vk::ShaderModule
            {
                vk::ShaderModuleCreateInfo info{};
                info.codeSize = code.size() * sizeof(std::uint32_t);
                info.pCode = code.data();
                return device.createShaderModule(info);
            };

            vk::ShaderModule vertexModule = makeModule(m_vertexCode);
            vk::ShaderModule fragmentModule = makeModule(m_fragmentCode);

            vk::PipelineShaderStageCreateInfo stages[2]{};
            stages[0].stage = vk::ShaderStageFlagBits::eVertex;
            stages[0].module = vertexModule;
            stages[0].pName = "main";
            stages[1].stage = vk::ShaderStageFlagBits::eFragment;
            stages[1].module = fragmentModule;
            stages[1].pName = "main";

            vk::PipelineVertexInputStateCreateInfo vertexInput{};

            vk::PipelineInputAssemblyStateCreateInfo inputAssembly{};
            inputAssembly.topology = vk::PrimitiveTopology::ePointList;
            inputAssembly.primitiveRestartEnable = VK_FALSE;

            vk::PipelineViewportStateCreateInfo viewportState{};
            viewportState.viewportCount = 1;
            viewportState.scissorCount = 1;

            vk::PipelineRasterizationStateCreateInfo rasterization{};
            rasterization.depthClampEnable = VK_FALSE;
            rasterization.rasterizerDiscardEnable = VK_FALSE;
            rasterization.polygonMode = vk::PolygonMode::eFill;
            rasterization.cullMode = vk::CullModeFlagBits::eNone;
            rasterization.frontFace = vk::FrontFace::eCounterClockwise;
            rasterization.depthBiasEnable = VK_FALSE;
            rasterization.lineWidth = 1.0f;

            vk::PipelineMultisampleStateCreateInfo multisample{};
            multisample.rasterizationSamples = vk::SampleCountFlagBits::e1;
            multisample.sampleShadingEnable = VK_FALSE;

            vk::PipelineDepthStencilStateCreateInfo depthState{};
            depthState.depthTestEnable = VK_FALSE;
            depthState.depthWriteEnable = VK_FALSE;
            depthState.depthCompareOp = vk::CompareOp::eAlways;

            // 加法混合：Src*1 + Dst*1，火焰叠加只会更亮，不会把后面的粒子盖掉
            vk::PipelineColorBlendAttachmentState blendAttachment{};
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = vk::BlendFactor::eOne;
            blendAttachment.dstColorBlendFactor = vk::BlendFactor::eOne;
            blendAttachment.colorBlendOp = vk::BlendOp::eAdd;
            blendAttachment.srcAlphaBlendFactor = vk::BlendFactor::eOne;
            blendAttachment.dstAlphaBlendFactor = vk::BlendFactor::eOne;
            blendAttachment.alphaBlendOp = vk::BlendOp::eAdd;
            blendAttachment.colorWriteMask = vk::ColorComponentFlagBits::eR |
                                             vk::ColorComponentFlagBits::eG |
                                             vk::ColorComponentFlagBits::eB |
                                             vk::ColorComponentFlagBits::eA;

            vk::PipelineColorBlendStateCreateInfo colorBlend{};
            colorBlend.logicOpEnable = VK_FALSE;
            colorBlend.attachmentCount = 1;
            colorBlend.pAttachments = &blendAttachment;

            vk::DynamicState dynamicStates[2]{ vk::DynamicState::eViewport, vk::DynamicState::eScissor };
            vk::PipelineDynamicStateCreateInfo dynamicState{};
            dynamicState.dynamicStateCount = 2;
            dynamicState.pDynamicStates = dynamicStates;

            vk::GraphicsPipelineCreateInfo pipelineInfo{};
            pipelineInfo.stageCount = 2;
            pipelineInfo.pStages = stages;
            pipelineInfo.pVertexInputState = &vertexInput;
            pipelineInfo.pInputAssemblyState = &inputAssembly;
            pipelineInfo.pViewportState = &viewportState;
            pipelineInfo.pRasterizationState = &rasterization;
            pipelineInfo.pMultisampleState = &multisample;
            pipelineInfo.pDepthStencilState = &depthState;
            pipelineInfo.pColorBlendState = &colorBlend;
            pipelineInfo.pDynamicState = &dynamicState;
            pipelineInfo.layout = m_graphicsLayout;
            pipelineInfo.renderPass = renderPass;
            pipelineInfo.subpass = 0;

            const vk::ResultValue<vk::Pipeline> created =
                device.createGraphicsPipeline(vk::PipelineCache{}, pipelineInfo);

            device.destroyShaderModule(vertexModule);
            device.destroyShaderModule(fragmentModule);

            if (created.result != vk::Result::eSuccess || !created.value)
            {
                logError("粒子绘制管线创建失败：%s", vk::to_string(created.result).c_str());
                return false;
            }

            if (m_graphicsPipeline)
            {
                // 旧管线可能还在上一帧的绘制里，销毁前等设备空闲
                device.waitIdle();
                device.destroyPipeline(m_graphicsPipeline);
            }

            m_graphicsPipeline = created.value;
            m_boundRenderPass = renderPass;
            logInfo("粒子绘制管线就绪：POINT_LIST + 加法混合（关深度写），%u 个点", m_count);
            return true;
        }
        catch (const std::exception& error)
        {
            logError("粒子绘制管线创建异常：%s", error.what());
            return false;
        }
    }

    void ComputeParticles::writeFrameUniform(float deltaSeconds, float elapsedSeconds)
    {
        if (m_gpu == nullptr || m_uniformBuffer.mapped == nullptr)
        {
            return;
        }

        FrameUniform uniforms{};
        uniforms.emitter[0] = m_settings.emitterX;
        uniforms.emitter[1] = m_settings.emitterY;
        uniforms.emitter[2] = 0.0f;
        uniforms.emitter[3] = m_settings.spread;

        std::copy(kColorHot.begin(), kColorHot.end(), uniforms.colorHot);
        std::copy(kColorCool.begin(), kColorCool.end(), uniforms.colorCool);

        uniforms.timing[0] = std::max(0.0f, std::min(deltaSeconds, 1.0f / 20.0f));
        uniforms.timing[1] = elapsedSeconds;
        uniforms.timing[2] = m_settings.riseSpeed;
        uniforms.timing[3] = m_settings.gravity;

        uniforms.shape[0] = m_settings.radius;
        uniforms.shape[1] = m_settings.intensity;
        uniforms.shape[2] = static_cast<float>(m_count);
        uniforms.shape[3] = m_settings.lifeSpan;

        std::memcpy(m_uniformBuffer.mapped, &uniforms, sizeof(FrameUniform));
        m_gpu->flushBuffer(m_uniformBuffer);
    }

    void ComputeParticles::barrier(vk::CommandBuffer commandBuffer,
                                   vk::AccessFlags sourceAccess, vk::AccessFlags destinationAccess,
                                   vk::PipelineStageFlags sourceStage, vk::PipelineStageFlags destinationStage)
    {
        vk::BufferMemoryBarrier barrierInfo{};
        barrierInfo.srcAccessMask = sourceAccess;
        barrierInfo.dstAccessMask = destinationAccess;
        barrierInfo.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrierInfo.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrierInfo.buffer = m_particleBuffer.buffer;
        barrierInfo.offset = 0;
        barrierInfo.size = m_particleBytes;

        commandBuffer.pipelineBarrier(sourceStage, destinationStage,
                                      vk::DependencyFlags{},
                                      0, nullptr,
                                      1, &barrierInfo,
                                      0, nullptr);
    }

    void ComputeParticles::recordCompute(vk::CommandBuffer commandBuffer,
                                         float deltaSeconds, float elapsedSeconds)
    {
        if (m_gpu == nullptr || !m_particleBuffer.buffer || !m_uniformBuffer.buffer)
        {
            return;
        }

        writeFrameUniform(deltaSeconds, elapsedSeconds);

        if (!m_computePipeline || !m_set)
        {
            return;
        }

        // 上一帧 vertex 读过这条 SSBO，本帧 compute 要写：先把读缓存打到可见
        barrier(commandBuffer,
                vk::AccessFlagBits::eShaderRead, vk::AccessFlagBits::eShaderWrite,
                vk::PipelineStageFlagBits::eVertexShader, vk::PipelineStageFlagBits::eComputeShader);

        const std::uint32_t groups = (m_count + kParticleWorkgroup - 1) / kParticleWorkgroup;

        commandBuffer.bindPipeline(vk::PipelineBindPoint::eCompute, m_computePipeline);
        commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eCompute, m_computeLayout, 0, 1, &m_set, 0, nullptr);
        commandBuffer.dispatch(groups, 1, 1);

        // compute 写完立刻交给 vertex 阶段读，中间不留 SHADER_WRITE 隐患
        barrier(commandBuffer,
                vk::AccessFlagBits::eShaderWrite, vk::AccessFlagBits::eShaderRead,
                vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eVertexShader);

        if (m_loggedGroupCount != groups)
        {
            m_loggedGroupCount = groups;
            logInfo("粒子 dispatch：%u 个粒子 / local_size %u → %u×1×1 个工作组，"
                    "dispatch 尺寸 = ceil(粒子数 / local_size)",
                    m_count, kParticleWorkgroup, groups);
        }
    }

    void ComputeParticles::recordDraw(vk::CommandBuffer commandBuffer,
                                      std::int32_t x, std::int32_t y,
                                      std::uint32_t width, std::uint32_t height)
    {
        if (!m_graphicsPipeline || !m_graphicsLayout || !m_set)
        {
            return;
        }

        const vk::Viewport viewport{ static_cast<float>(x), static_cast<float>(y),
                                     static_cast<float>(width), static_cast<float>(height),
                                     0.0f, 1.0f };
        const vk::Rect2D scissor{ { x, y }, { width, height } };

        commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, m_graphicsPipeline);
        commandBuffer.setViewport(0, viewport);
        commandBuffer.setScissor(0, scissor);
        commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_graphicsLayout, 0, 1, &m_set, 0, nullptr);
        commandBuffer.draw(m_count, 1, 0, 0);
    }

    void ComputeParticles::record(vk::CommandBuffer commandBuffer,
                                  std::int32_t x, std::int32_t y,
                                  std::uint32_t width, std::uint32_t height,
                                  float deltaSeconds, float elapsedSeconds)
    {
        // 兼容入口：compute 与绘制连着录（此时调用方负责保证 dispatch 不在 renderPass 内）
        recordCompute(commandBuffer, deltaSeconds, elapsedSeconds);
        recordDraw(commandBuffer, x, y, width, height);
    }

    void ComputeParticles::destroy()
    {
        if (m_gpu == nullptr)
        {
            return;
        }

        GpuContext& gpu = *m_gpu;
        vk::Device device = gpu.device();

        if (m_computePipeline)
        {
            device.destroyPipeline(m_computePipeline);
            m_computePipeline = nullptr;
        }

        destroyGraphicsPipeline();

        if (m_computeLayout)
        {
            device.destroyPipelineLayout(m_computeLayout);
            m_computeLayout = nullptr;
        }

        if (m_graphicsLayout)
        {
            device.destroyPipelineLayout(m_graphicsLayout);
            m_graphicsLayout = nullptr;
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

        gpu.destroyBuffer(m_particleBuffer);
        gpu.destroyBuffer(m_uniformBuffer);

        m_computeCode.clear();
        m_vertexCode.clear();
        m_fragmentCode.clear();
        m_particleBytes = 0;
        m_gpu = nullptr;
    }
}