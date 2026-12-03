#include "Shell/PreviewPanel.hpp"

#include "Core/Log.hpp"
#include "Gpu/GpuContext.hpp"
#include "Render/TextureImage.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <exception>

namespace vk::engine
{
    namespace
    {
        // 深度格式不在这里指定：管线从 renderPass 继承，RenderTarget 建的是 D32_SFLOAT
        constexpr float kFieldOfView = 52.0f;

        // 轨道相机参数：模型面板的交互范围也按这套约束夹紧
        constexpr float kModelCameraDistance = 2.9f;
        constexpr float kModelPitchMin = -89.0f;
        constexpr float kModelPitchMax = 89.0f;
        constexpr float kModelZoomMin = 0.25f;
        constexpr float kModelZoomMax = 4.0f;
        constexpr float kModelScaleMin = 0.1f;
        constexpr float kModelScaleMax = 5.0f;
        constexpr float kAutoRotateDegreesPerSecond = 32.0f;

        // 与 record() 共用同一套球坐标，保证光照里的相机位置和实际视点一致
        glm::vec3 orbitEye(const ModelViewState& view, float extraYawDegrees)
        {
            const float yawRadians = glm::radians(view.yaw + extraYawDegrees);
            const float pitchRadians = glm::radians(view.pitch);
            const float distance = kModelCameraDistance * std::max(view.zoom, 0.05f);

            return { distance * std::cos(pitchRadians) * std::sin(yawRadians),
                     distance * std::sin(pitchRadians),
                     distance * std::cos(pitchRadians) * std::cos(yawRadians) };
        }

        // 每帧只写一次 push constant：mvp + model 正好 128 字节
        void fillPushConstants(const glm::mat4& model,
                               const glm::mat4& view,
                               const glm::mat4& projection,
                               PreviewPanel::PushConstants& out)
        {
            const glm::mat4 mvp = projection * view * model;
            std::memcpy(out.modelViewProjection, glm::value_ptr(mvp), sizeof(out.modelViewProjection));
            std::memcpy(out.model, glm::value_ptr(model), sizeof(out.model));
        }
    }

    PreviewPanel::~PreviewPanel()
    {
        destroy();
    }

    bool PreviewPanel::create(GpuContext& gpu)
    {
        m_gpu = &gpu;

        // 默认几何：程序化立方体。即便后面 OBJ 加载失败，也还能退回它
        m_mesh = makeCubeMesh();
        m_lighting = defaultLightingSettings();

        if (!createPipelineLayout())
        {
            logError("预览管线布局创建失败");
            return false;
        }

        if (!createMeshBuffers(m_mesh))
        {
            logError("预览网格缓冲创建失败");
            return false;
        }

        if (!createLightResources())
        {
            logError("预览光源资源创建失败");
            return false;
        }

        logInfo("预览渲染器就绪：%s（%zu 顶点 / %u 索引 / %d 个光源）",
                m_mesh.name.c_str(), m_mesh.vertices.size(), m_indexCount, m_lighting.lightCount);
        return true;
    }

    void PreviewPanel::destroy()
    {
        if (m_gpu != nullptr)
        {
            destroyGraphicsPipeline();
            destroyMeshBuffers();
            destroyLightResources();

            if (m_pipelineLayout)
            {
                m_gpu->device().destroyPipelineLayout(m_pipelineLayout);
                m_pipelineLayout = nullptr;
            }
        }

        m_vertexCode.clear();
        m_fragmentCode.clear();
        m_geometryCode.clear();
        m_boundRenderPass = nullptr;
        m_indexCount = 0;
        m_gpu = nullptr;
    }

    bool PreviewPanel::createPipelineLayout()
    {
        if (m_gpu == nullptr)
        {
            return false;
        }

        const vk::Device device = m_gpu->device();

        // set 0：binding 0 光源 UBO、binding 1 材质 UBO、
        //         binding 2/3/4 = 反照率 / 法线 / ORM 贴图（combined image sampler）。
        // 贴图一律有 1x1 默认值，所以这里可以固定 5 个 binding，不存在空句柄。
        constexpr std::uint32_t kBindingCount = 2 + static_cast<std::uint32_t>(kTextureSlotCount);
        vk::DescriptorSetLayoutBinding bindings[kBindingCount]{};

        bindings[0].binding = 0;
        bindings[0].descriptorType = vk::DescriptorType::eUniformBuffer;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = vk::ShaderStageFlagBits::eFragment;

        bindings[1].binding = 1;
        bindings[1].descriptorType = vk::DescriptorType::eUniformBuffer;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags = vk::ShaderStageFlagBits::eFragment;

        for (std::uint32_t slot = 0; slot < static_cast<std::uint32_t>(kTextureSlotCount); ++slot)
        {
            vk::DescriptorSetLayoutBinding& binding = bindings[2 + slot];
            binding.binding = 2 + slot;                       // 2=albedo 3=normal 4=orm
            binding.descriptorType = vk::DescriptorType::eCombinedImageSampler;
            binding.descriptorCount = 1;
            binding.stageFlags = vk::ShaderStageFlagBits::eFragment;
            binding.pImmutableSamplers = nullptr;
        }

        vk::DescriptorSetLayoutCreateInfo layoutInfo{};
        layoutInfo.bindingCount = kBindingCount;
        layoutInfo.pBindings = bindings;

        try
        {
            m_lightSetLayout = device.createDescriptorSetLayout(layoutInfo);
        }
        catch (const std::exception& error)
        {
            logError("光源描述符布局创建异常：%s", error.what());
            return false;
        }

        // 与 push constant 的区间严格一致，避免 VUID-VkGraphicsPipelineCreateInfo-layout-07987
        vk::PushConstantRange range{};
        range.stageFlags = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment;
        range.offset = 0;
        range.size = static_cast<std::uint32_t>(sizeof(PushConstants));

        vk::PipelineLayoutCreateInfo createInfo{};
        createInfo.setLayoutCount = 1;
        createInfo.pSetLayouts = &m_lightSetLayout;
        createInfo.pushConstantRangeCount = 1;
        createInfo.pPushConstantRanges = &range;

        try
        {
            m_pipelineLayout = device.createPipelineLayout(createInfo);
        }
        catch (const std::exception& error)
        {
            logError("预览管线布局创建异常：%s", error.what());
            return false;
        }

        return static_cast<bool>(m_pipelineLayout);
    }

    void PreviewPanel::destroyMeshBuffers()
    {
        if (m_gpu == nullptr)
        {
            m_vertexBuffer = GpuContext::BufferAllocation{};
            m_indexBuffer = GpuContext::BufferAllocation{};
            m_indexCount = 0;
            return;
        }

        if (m_vertexBuffer.buffer)
        {
            m_gpu->destroyBuffer(m_vertexBuffer);
        }
        m_vertexBuffer = GpuContext::BufferAllocation{};

        if (m_indexBuffer.buffer)
        {
            m_gpu->destroyBuffer(m_indexBuffer);
        }
        m_indexBuffer = GpuContext::BufferAllocation{};
        m_indexCount = 0;
    }

    bool PreviewPanel::createMeshBuffers(const MeshData& mesh)
    {
        if (m_gpu == nullptr || mesh.vertices.empty() || mesh.indices.empty())
        {
            return false;
        }

        const vk::DeviceSize vertexBytes =
            static_cast<vk::DeviceSize>(sizeof(Vertex)) * mesh.vertices.size();
        const vk::DeviceSize indexBytes =
            static_cast<vk::DeviceSize>(sizeof(std::uint32_t)) * mesh.indices.size();

        GpuContext::BufferAllocation vertexBuffer =
            m_gpu->createBuffer(vertexBytes, vk::BufferUsageFlagBits::eVertexBuffer, true);
        GpuContext::BufferAllocation indexBuffer =
            m_gpu->createBuffer(indexBytes, vk::BufferUsageFlagBits::eIndexBuffer, true);

        auto release = [this, &vertexBuffer, &indexBuffer]()
        {
            if (m_gpu == nullptr)
            {
                return;
            }
            if (vertexBuffer.buffer)
            {
                m_gpu->destroyBuffer(vertexBuffer);
            }
            if (indexBuffer.buffer)
            {
                m_gpu->destroyBuffer(indexBuffer);
            }
            vertexBuffer = GpuContext::BufferAllocation{};
            indexBuffer = GpuContext::BufferAllocation{};
        };

        if (!vertexBuffer.buffer || !indexBuffer.buffer)
        {
            logError("预览网格缓冲申请失败（顶点 %llu 字节 / 索引 %llu 字节）",
                     static_cast<unsigned long long>(vertexBytes),
                     static_cast<unsigned long long>(indexBytes));
            release();
            return false;
        }

        void* vertexTarget = m_gpu->mapBuffer(vertexBuffer);
        void* indexTarget = m_gpu->mapBuffer(indexBuffer);
        if (vertexTarget == nullptr || indexTarget == nullptr)
        {
            logError("预览网格缓冲映射失败");
            if (vertexTarget != nullptr)
            {
                m_gpu->unmapBuffer(vertexBuffer);
            }
            if (indexTarget != nullptr)
            {
                m_gpu->unmapBuffer(indexBuffer);
            }
            release();
            return false;
        }

        std::memcpy(vertexTarget, mesh.vertices.data(), static_cast<std::size_t>(vertexBytes));
        std::memcpy(indexTarget, mesh.indices.data(), static_cast<std::size_t>(indexBytes));

        m_gpu->unmapBuffer(vertexBuffer);
        m_gpu->unmapBuffer(indexBuffer);
        m_gpu->flushBuffer(vertexBuffer);
        m_gpu->flushBuffer(indexBuffer);

        // 新缓冲准备好之后再释放旧的，避免中途失败把画面弄成空白
        destroyMeshBuffers();

        m_vertexBuffer = vertexBuffer;
        m_indexBuffer = indexBuffer;
        m_indexCount = static_cast<std::uint32_t>(mesh.indices.size());
        return true;
    }

    bool PreviewPanel::setMesh(const MeshData& mesh)
    {
        if (!createMeshBuffers(mesh))
        {
            logWarning("网格替换失败，继续使用 %s", m_mesh.name.c_str());
            return false;
        }

        m_mesh = mesh;
        logInfo("预览模型已切换：%s（%zu 顶点 / %u 索引）",
                m_mesh.name.c_str(), m_mesh.vertices.size(), m_indexCount);
        return true;
    }

    bool PreviewPanel::createLightResources()
    {
        if (m_gpu == nullptr)
        {
            return false;
        }

        const vk::Device device = m_gpu->device();

        // binding 0 光源 + binding 1 材质 走 UBO；三张贴图各一个 combined image sampler
        vk::DescriptorPoolSize poolSizes[2]{};
        poolSizes[0].type = vk::DescriptorType::eUniformBuffer;
        poolSizes[0].descriptorCount = 2;
        poolSizes[1].type = vk::DescriptorType::eCombinedImageSampler;
        poolSizes[1].descriptorCount = static_cast<std::uint32_t>(kTextureSlotCount);

        vk::DescriptorPoolCreateInfo poolInfo{};
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 2;
        poolInfo.pPoolSizes = poolSizes;

        vk::DescriptorSetAllocateInfo allocateInfo{};
        allocateInfo.pSetLayouts = &m_lightSetLayout;

        try
        {
            m_lightPool = device.createDescriptorPool(poolInfo);

            allocateInfo.descriptorPool = m_lightPool;
            allocateInfo.descriptorSetCount = 1;

            std::vector<vk::DescriptorSet> sets = device.allocateDescriptorSets(allocateInfo);
            if (sets.empty())
            {
                return false;
            }
            m_lightSet = sets.front();

            m_lightBuffer = m_gpu->createBuffer(sizeof(LightUniform),
                                                vk::BufferUsageFlagBits::eUniformBuffer,
                                                true);
            if (!m_lightBuffer.buffer)
            {
                logError("光源 UBO 创建失败");
                return false;
            }

            m_materialBuffer = m_gpu->createBuffer(sizeof(MaterialUniform),
                                                    vk::BufferUsageFlagBits::eUniformBuffer,
                                                    true);
            if (!m_materialBuffer.buffer)
            {
                logError("材质 UBO 创建失败");
                return false;
            }

            vk::DescriptorBufferInfo lightInfo{};
            lightInfo.buffer = m_lightBuffer.buffer;
            lightInfo.offset = 0;
            lightInfo.range = sizeof(LightUniform);

            vk::DescriptorBufferInfo materialInfo{};
            materialInfo.buffer = m_materialBuffer.buffer;
            materialInfo.offset = 0;
            materialInfo.range = sizeof(MaterialUniform);

            vk::WriteDescriptorSet writes[2]{};

            writes[0].dstSet = m_lightSet;
            writes[0].dstBinding = 0;
            writes[0].descriptorCount = 1;
            writes[0].descriptorType = vk::DescriptorType::eUniformBuffer;
            writes[0].pBufferInfo = &lightInfo;

            writes[1].dstSet = m_lightSet;
            writes[1].dstBinding = 1;
            writes[1].descriptorCount = 1;
            writes[1].descriptorType = vk::DescriptorType::eUniformBuffer;
            writes[1].pBufferInfo = &materialInfo;

            device.updateDescriptorSets(2, writes, 0, nullptr);
        }
        catch (const std::exception& error)
        {
            logError("光源资源创建异常：%s", error.what());
            return false;
        }

        // 贴图资源：sampler + 三张默认纹理。必须在 pool / set 之后建，这里才能写 descriptor
        if (!createTextureResources())
        {
            logError("默认贴图创建失败");
            return false;
        }

        if (!writeTextureDescriptors())
        {
            logError("贴图描述符写入失败");
            return false;
        }

        // 按当前材质里的三条路径尝试加载（此时通常还是空的，加载的就是默认纹理）
        reloadTextures();

        m_lightDirty = true;
        return true;
    }

    void PreviewPanel::destroyLightResources()
    {
        if (m_gpu == nullptr)
        {
            m_lightSet = nullptr;
            m_lightPool = nullptr;
            m_lightSetLayout = nullptr;
            m_lightBuffer = GpuContext::BufferAllocation{};
            m_materialBuffer = GpuContext::BufferAllocation{};
            return;
        }

        if (m_lightBuffer.buffer)
        {
            m_gpu->destroyBuffer(m_lightBuffer);
        }
        m_lightBuffer = GpuContext::BufferAllocation{};

        if (m_materialBuffer.buffer)
        {
            m_gpu->destroyBuffer(m_materialBuffer);
        }
        m_materialBuffer = GpuContext::BufferAllocation{};

        destroyTextureResources();

        m_lightSet = nullptr;

        if (m_lightPool)
        {
            m_gpu->device().destroyDescriptorPool(m_lightPool);
            m_lightPool = nullptr;
        }

        if (m_lightSetLayout)
        {
            m_gpu->device().destroyDescriptorSetLayout(m_lightSetLayout);
            m_lightSetLayout = nullptr;
        }
    }

    void PreviewPanel::setLighting(const LightingSettings& lighting)
    {
        m_lighting = lighting;
        m_lightDirty = true;
    }

    void PreviewPanel::writeLightUniform()
    {
        if (!m_lightDirty || m_gpu == nullptr || !m_lightBuffer.buffer)
        {
            return;
        }

        LightUniform uniform{};
        const glm::vec3 eye = orbitEye(m_view, m_view.autoRotate ? m_elapsedSeconds * kAutoRotateDegreesPerSecond : 0.0f);

        uniform.cameraPos[0] = eye.x;
        uniform.cameraPos[1] = eye.y;
        uniform.cameraPos[2] = eye.z;
        uniform.cameraPos[3] = 1.0f;

        uniform.ambient[0] = m_lighting.ambient[0];
        uniform.ambient[1] = m_lighting.ambient[1];
        uniform.ambient[2] = m_lighting.ambient[2];
        uniform.ambient[3] = 1.0f;

        const int count = std::max(0, std::min(m_lighting.lightCount, kMaxLightSources));
        for (int index = 0; index < count; ++index)
        {
            const LightSource& light = m_lighting.lights[static_cast<std::size_t>(index)];

            // w 分量就是类型开关：着色器不再区分两套分支，只按它算方向
            const bool isPoint = (light.type == LightSource::Type::Point);
            for (int axis = 0; axis < 3; ++axis)
            {
                uniform.lightPosType[index][axis] = isPoint ? light.position[axis] : light.direction[axis];
                uniform.lightColorIntensity[index][axis] = light.color[axis];
            }
            uniform.lightPosType[index][3] = isPoint ? 1.0f : 0.0f;
            uniform.lightColorIntensity[index][3] = light.intensity;
        }

        uniform.lightCount = count;

        void* target = m_gpu->mapBuffer(m_lightBuffer);
        if (target == nullptr)
        {
            logWarning("光源 UBO 映射失败，本帧沿用旧光照");
            return;
        }

        std::memcpy(target, &uniform, sizeof(uniform));
        m_gpu->unmapBuffer(m_lightBuffer);
        m_gpu->flushBuffer(m_lightBuffer);

        m_lightDirty = false;
        logInfo("光照数据已上传：%d 个光源，环境光 %.2f / %.2f / %.2f",
                count, m_lighting.ambient[0], m_lighting.ambient[1], m_lighting.ambient[2]);
    }

    // -----------------------------------------------------------------------
    // 贴图：WIC 解码 -> device local image -> combined image sampler
    // -----------------------------------------------------------------------
    namespace
    {
        // 「没有贴图」时应该被采样到的颜色，三张图都与数学恒等元一致：
        //   albedo 纯白       -> baseColor * 1 = baseColor
        //   normal (0.5,0.5,1) 编码成 RGB 就是 (128,128,255)，解码后正好 (0,0,1)
        //   orm 全 1          -> occlusion / roughness / metallic 都不被压低
        void defaultTexturePixel(std::size_t slot, std::uint8_t out[4])
        {
            if (slot == 1)
            {
                out[0] = 128;
                out[1] = 128;
                out[2] = 255;
                out[3] = 255;
                return;
            }

            out[0] = 255;
            out[1] = 255;
            out[2] = 255;
            out[3] = 255;
        }

        const char* textureSlotName(std::size_t slot)
        {
            switch (slot)
            {
            case 0: return "Albedo";
            case 1: return "Normal";
            case 2: return "ORM";
            default: return "Texture";
            }
        }

        std::string fileNameOf(const std::string& utf8Path)
        {
            const std::size_t slash = utf8Path.find_last_of("\\/");
            return slash == std::string::npos ? utf8Path : utf8Path.substr(slash + 1);
        }
    } // namespace

    bool PreviewPanel::createTextureResources()
    {
        if (m_gpu == nullptr || !m_lightSet)
        {
            return false;
        }

        const vk::Device device = m_gpu->device();

        try
        {
            vk::SamplerCreateInfo samplerInfo{};
            samplerInfo.magFilter = vk::Filter::eLinear;
            samplerInfo.minFilter = vk::Filter::eLinear;
            samplerInfo.mipmapMode = vk::SamplerMipmapMode::eLinear;
            samplerInfo.addressModeU = vk::SamplerAddressMode::eRepeat;
            samplerInfo.addressModeV = vk::SamplerAddressMode::eRepeat;
            samplerInfo.addressModeW = vk::SamplerAddressMode::eRepeat;
            samplerInfo.mipLodBias = 0.0f;
            samplerInfo.anisotropyEnable = VK_FALSE;
            samplerInfo.maxAnisotropy = 1.0f;
            samplerInfo.compareEnable = VK_FALSE;
            samplerInfo.compareOp = vk::CompareOp::eAlways;
            samplerInfo.minLod = 0.0f;
            samplerInfo.maxLod = 0.0f;   // 目前只有 1 级 mip，不做 mipmap 生成
            samplerInfo.borderColor = vk::BorderColor::eIntOpaqueBlack;
            samplerInfo.unnormalizedCoordinates = VK_FALSE;

            m_textureSampler = device.createSampler(samplerInfo);
        }
        catch (const std::exception& error)
        {
            logError("贴图采样器创建异常：%s", error.what());
            return false;
        }

        // 三张 1x1 兜底：任何时刻 descriptor 里的句柄都合法，shader 不会采到空图
        for (std::size_t slot = 0; slot < kTextureSlotCount; ++slot)
        {
            std::uint8_t pixel[4]{};
            defaultTexturePixel(slot, pixel);

            if (!uploadTexture(m_textures[slot], pixel, 1, 1))
            {
                logError("%s 默认纹理创建失败", textureSlotName(slot));
                return false;
            }

            m_textures[slot].loaded = false;
            m_textures[slot].path.clear();
            m_textures[slot].status = "未加载（默认纹理）";
        }

        m_textureResourcesReady = true;
        return true;
    }

    void PreviewPanel::destroyTexture(GpuTexture& texture)
    {
        if (m_gpu != nullptr)
        {
            const vk::Device device = m_gpu->device();

            if (texture.view)
            {
                device.destroyImageView(texture.view);
            }
            if (texture.image)
            {
                device.destroyImage(texture.image);
            }
            if (texture.memory)
            {
                device.freeMemory(texture.memory);
            }
        }

        texture.view = nullptr;
        texture.image = nullptr;
        texture.memory = nullptr;
        texture.width = 0;
        texture.height = 0;
        texture.loaded = false;
    }

    void PreviewPanel::destroyTextureResources()
    {
        for (std::size_t slot = 0; slot < kTextureSlotCount; ++slot)
        {
            destroyTexture(m_textures[slot]);
            m_textures[slot].status.clear();
        }

        if (m_gpu != nullptr && m_textureSampler)
        {
            m_gpu->device().destroySampler(m_textureSampler);
        }
        m_textureSampler = nullptr;
        m_textureResourcesReady = false;
    }

    bool PreviewPanel::uploadTexture(GpuTexture& texture,
                                     const std::uint8_t* pixels,
                                     std::uint32_t width,
                                     std::uint32_t height)
    {
        if (m_gpu == nullptr || pixels == nullptr || width == 0 || height == 0)
        {
            return false;
        }

        const vk::Device device = m_gpu->device();
        const vk::DeviceSize size = static_cast<vk::DeviceSize>(width) * height * 4U;

        destroyTexture(texture);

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
            imageInfo.usage = vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled;
            imageInfo.sharingMode = vk::SharingMode::eExclusive;
            imageInfo.initialLayout = vk::ImageLayout::eUndefined;

            texture.image = device.createImage(imageInfo);
            const vk::MemoryRequirements requirements = device.getImageMemoryRequirements(texture.image);

            vk::MemoryAllocateInfo allocateInfo{};
            allocateInfo.allocationSize = requirements.size;
            allocateInfo.memoryTypeIndex = m_gpu->findMemoryType(requirements.memoryTypeBits,
                                                                vk::MemoryPropertyFlagBits::eDeviceLocal);
            texture.memory = device.allocateMemory(allocateInfo);
            device.bindImageMemory(texture.image, texture.memory, 0);

            GpuContext::BufferAllocation staging = m_gpu->createBuffer(size,
                                                                      vk::BufferUsageFlagBits::eTransferSrc,
                                                                      true);
            if (!staging.buffer)
            {
                logError("贴图暂存缓冲创建失败（%ux%u）", width, height);
                destroyTexture(texture);
                return false;
            }

            if (void* mapped = m_gpu->mapBuffer(staging))
            {
                std::memcpy(mapped, pixels, static_cast<std::size_t>(size));
            }
            m_gpu->unmapBuffer(staging);
            m_gpu->flushBuffer(staging);

            const vk::CommandPool pool = m_gpu->commandPool();
            vk::CommandBuffer commandBuffer =
                device.allocateCommandBuffers(vk::CommandBufferAllocateInfo{ pool,
                                                                             vk::CommandBufferLevel::ePrimary,
                                                                             1 }).front();
            commandBuffer.begin(vk::CommandBufferBeginInfo{ vk::CommandBufferUsageFlagBits::eOneTimeSubmit });

            vk::ImageMemoryBarrier toTransfer{};
            toTransfer.oldLayout = vk::ImageLayout::eUndefined;
            toTransfer.newLayout = vk::ImageLayout::eTransferDstOptimal;
            toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toTransfer.image = texture.image;
            toTransfer.subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };
            toTransfer.srcAccessMask = {};
            toTransfer.dstAccessMask = vk::AccessFlagBits::eTransferWrite;

            commandBuffer.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe,
                                          vk::PipelineStageFlagBits::eTransfer,
                                          {},
                                          {},
                                          {},
                                          toTransfer);

            vk::BufferImageCopy region{};
            region.bufferOffset = 0;
            region.bufferRowLength = 0;
            region.bufferImageHeight = 0;
            region.imageSubresource = { vk::ImageAspectFlagBits::eColor, 0, 0, 1 };
            region.imageOffset = vk::Offset3D{ 0, 0, 0 };
            region.imageExtent = vk::Extent3D{ width, height, 1 };

            commandBuffer.copyBufferToImage(staging.buffer,
                                            texture.image,
                                            vk::ImageLayout::eTransferDstOptimal,
                                            region);

            toTransfer.oldLayout = vk::ImageLayout::eTransferDstOptimal;
            toTransfer.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
            toTransfer.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
            toTransfer.dstAccessMask = vk::AccessFlagBits::eShaderRead;

            commandBuffer.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                                          vk::PipelineStageFlagBits::eFragmentShader,
                                          {},
                                          {},
                                          {},
                                          toTransfer);
            commandBuffer.end();

            vk::SubmitInfo submit{};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &commandBuffer;
            m_gpu->graphicsQueue().submit(submit, nullptr);
            m_gpu->graphicsQueue().waitIdle();

            device.freeCommandBuffers(pool, 1, &commandBuffer);
            m_gpu->destroyBuffer(staging);

            vk::ImageViewCreateInfo viewInfo{};
            viewInfo.image = texture.image;
            viewInfo.viewType = vk::ImageViewType::e2D;
            viewInfo.format = vk::Format::eR8G8B8A8Unorm;
            viewInfo.subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };

            texture.view = device.createImageView(viewInfo);
            texture.width = width;
            texture.height = height;
            return true;
        }
        catch (const std::exception& error)
        {
            logError("贴图上传异常（%ux%u）：%s", width, height, error.what());
            destroyTexture(texture);
            return false;
        }
    }

    bool PreviewPanel::loadTextureSlot(std::size_t slot, const std::string& path)
    {
        if (slot >= kTextureSlotCount)
        {
            return false;
        }

        GpuTexture& texture = m_textures[slot];
        texture.path = path;

        DecodedImage decoded;
        std::string error;
        const bool decodedIn = !path.empty() && decodeImageFile(path, decoded, error);

        if (!decodedIn)
        {
            // 未指定 / 文件不存在 / 解码失败：一律回落到 1x1 默认纹理，绝不让句柄悬空
            std::uint8_t pixel[4]{};
            defaultTexturePixel(slot, pixel);

            if (!uploadTexture(texture, pixel, 1, 1))
            {
                logError("%s 兜底纹理上传失败", textureSlotName(slot));
                return false;
            }

            texture.path = path;
            texture.loaded = false;

            if (path.empty())
            {
                texture.status = "未加载（默认纹理）";
            }
            else
            {
                const std::string reason = error.empty() ? "无法解码" : error;
                logWarning("%s 贴图回落默认纹理：%s（%s）", textureSlotName(slot), path.c_str(), reason.c_str());
                texture.status = "加载失败，已回落默认纹理：" + fileNameOf(path);
            }
            return false;
        }

        if (!uploadTexture(texture, decoded.pixels.data(), decoded.width, decoded.height))
        {
            std::uint8_t pixel[4]{};
            defaultTexturePixel(slot, pixel);
            uploadTexture(texture, pixel, 1, 1);

            texture.path = path;
            texture.loaded = false;
            texture.status = "上传失败，已回落默认纹理：" + fileNameOf(path);
            logWarning("%s 贴图上传失败，已回落默认纹理：%s", textureSlotName(slot), path.c_str());
            return false;
        }

        texture.loaded = true;
        texture.path = path;
        texture.status = fileNameOf(path) + "（" + std::to_string(texture.width) + "x" +
                         std::to_string(texture.height) + "，RGBA8）";

        logInfo("%s 贴图加载成功：%ux%u %s",
                textureSlotName(slot), texture.width, texture.height, path.c_str());
        return true;
    }

    bool PreviewPanel::textureSlotOf(const MaterialSettings& material,
                                     std::size_t slot,
                                     std::string& path) const
    {
        switch (slot)
        {
        case 0: path = material.albedoMap; return true;
        case 1: path = material.normalMap; return true;
        case 2: path = material.ormMap; return true;
        default: return false;
        }
    }

    bool PreviewPanel::writeTextureDescriptors()
    {
        if (m_gpu == nullptr || !m_lightSet || !m_textureSampler)
        {
            return false;
        }

        for (std::size_t slot = 0; slot < kTextureSlotCount; ++slot)
        {
            if (!m_textures[slot].view)
            {
                logWarning("%s 贴图句柄尚未就绪，跳过描述符写入", textureSlotName(slot));
                return false;
            }
        }

        vk::DescriptorImageInfo imageInfos[kTextureSlotCount]{};
        vk::WriteDescriptorSet writes[kTextureSlotCount]{};

        for (std::size_t slot = 0; slot < kTextureSlotCount; ++slot)
        {
            imageInfos[slot].sampler = m_textureSampler;
            imageInfos[slot].imageView = m_textures[slot].view;
            imageInfos[slot].imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal;

            writes[slot].dstSet = m_lightSet;
            writes[slot].dstBinding = static_cast<std::uint32_t>(2 + slot);   // 2=albedo 3=normal 4=orm
            writes[slot].dstArrayElement = 0;
            writes[slot].descriptorCount = 1;
            writes[slot].descriptorType = vk::DescriptorType::eCombinedImageSampler;
            writes[slot].pImageInfo = &imageInfos[slot];
        }

        try
        {
            m_gpu->device().updateDescriptorSets(kTextureSlotCount, writes, 0, nullptr);
        }
        catch (const std::exception& error)
        {
            logError("贴图描述符写入异常：%s", error.what());
            return false;
        }

        return true;
    }

    bool PreviewPanel::reloadTextures()
    {
        if (m_gpu == nullptr || !m_textureResourcesReady || !m_lightSet)
        {
            return false;
        }

        // 旧 image 可能正被上一帧的 draw 引用：必须等 GPU 完全空闲再销毁
        m_gpu->waitIdle();

        std::size_t loadedCount = 0;
        for (std::size_t slot = 0; slot < kTextureSlotCount; ++slot)
        {
            std::string path;
            if (!textureSlotOf(m_material, slot, path))
            {
                continue;
            }

            if (loadTextureSlot(slot, path))
            {
                ++loadedCount;
            }
        }

        const bool written = writeTextureDescriptors();
        m_materialDirty = true;   // textureFlags 变了，材质 UBO 需要重写

        logInfo("贴图重建完成：%zu 张来自磁盘，其余使用 1x1 默认纹理"
                "（albedo=\"%s\" normal=\"%s\" orm=\"%s\"）",
                loadedCount,
                m_material.albedoMap.c_str(),
                m_material.normalMap.c_str(),
                m_material.ormMap.c_str());
        return written;
    }

    const std::string& PreviewPanel::textureStatus(std::size_t slot) const
    {
        static const std::string empty;
        return slot < kTextureSlotCount ? m_textures[slot].status : empty;
    }

    bool PreviewPanel::textureLoaded(std::size_t slot) const
    {
        return slot < kTextureSlotCount && m_textures[slot].loaded;
    }

    void PreviewPanel::setMaterial(const MaterialSettings& material)
    {
        // 只有三条路径变了才重建 GPU 图像；纯参数拖动（每帧 EN_CHANGE）不碰贴图
        const bool textureChanged = (material.albedoMap != m_material.albedoMap) ||
                                    (material.normalMap != m_material.normalMap) ||
                                    (material.ormMap != m_material.ormMap);

        m_material = material;
        m_materialDirty = true;

        if (textureChanged && m_textureResourcesReady)
        {
            reloadTextures();
            m_materialDirty = true;
        }
    }

    void PreviewPanel::writeMaterialUniform()
    {
        if (!m_materialDirty || m_gpu == nullptr || !m_materialBuffer.buffer)
        {
            return;
        }

        MaterialUniform uniform{};
        for (int axis = 0; axis < 3; ++axis)
        {
            uniform.albedo[axis] = m_material.albedo[axis];
        }
        uniform.albedo[3] = 1.0f;
        uniform.pbr[0] = m_material.metallic;
        uniform.pbr[1] = m_material.roughness;
        uniform.pbr[2] = m_material.ambientOcclusion;
        uniform.pbr[3] = m_material.emissive;

        // 只有真的采到了磁盘文件才是 1；加载失败的槽位留着默认纹理，
        // 由 shader 忽略贴图并退回面板参数，这样"写了路径但没加载成功"不会污染画面
        uniform.textureFlags[0] = m_textures[0].loaded ? 1.0f : 0.0f;
        uniform.textureFlags[1] = m_textures[1].loaded ? 1.0f : 0.0f;
        uniform.textureFlags[2] = m_textures[2].loaded ? 1.0f : 0.0f;
        uniform.textureFlags[3] = 0.0f;

        void* target = m_gpu->mapBuffer(m_materialBuffer);
        if (target == nullptr)
        {
            logWarning("材质 UBO 映射失败，本帧沿用旧材质");
            return;
        }

        std::memcpy(target, &uniform, sizeof(uniform));
        m_gpu->unmapBuffer(m_materialBuffer);
        m_gpu->flushBuffer(m_materialBuffer);

        m_materialDirty = false;
        logInfo("材质数据已上传：albedo %.2f/%.2f/%.2f metallic %.2f roughness %.2f "
                "textureFlags %.0f/%.0f/%.0f（albedo %ux%u / normal %ux%u / orm %ux%u）",
                m_material.albedo[0], m_material.albedo[1], m_material.albedo[2],
                m_material.metallic, m_material.roughness,
                uniform.textureFlags[0], uniform.textureFlags[1], uniform.textureFlags[2],
                m_textures[0].width, m_textures[0].height,
                m_textures[1].width, m_textures[1].height,
                m_textures[2].width, m_textures[2].height);
    }

    void PreviewPanel::setModelView(const ModelViewState& view)
    {
        m_view = view;
        m_view.pitch = std::clamp(m_view.pitch, kModelPitchMin, kModelPitchMax);
        m_view.zoom = std::clamp(m_view.zoom, kModelZoomMin, kModelZoomMax);
        m_view.scale = std::clamp(m_view.scale, kModelScaleMin, kModelScaleMax);
    }

    void PreviewPanel::orbit(float deltaYawDegrees, float deltaPitchDegrees)
    {
        m_view.yaw += deltaYawDegrees;
        while (m_view.yaw > 360.0f)
        {
            m_view.yaw -= 360.0f;
        }
        while (m_view.yaw < -360.0f)
        {
            m_view.yaw += 360.0f;
        }

        m_view.pitch = std::clamp(m_view.pitch + deltaPitchDegrees, kModelPitchMin, kModelPitchMax);
    }

    void PreviewPanel::zoomBy(float factor)
    {
        if (factor <= 0.0f)
        {
            return;
        }

        m_view.zoom = std::clamp(m_view.zoom / factor, kModelZoomMin, kModelZoomMax);
    }

    void PreviewPanel::resetModelView()
    {
        m_view = ModelViewState{};
    }

    void PreviewPanel::orbitWorld(float deltaYawDegrees, float deltaPitchDegrees)
    {
        m_worldView.yaw += deltaYawDegrees;
        while (m_worldView.yaw > 360.0f)
        {
            m_worldView.yaw -= 360.0f;
        }
        while (m_worldView.yaw < -360.0f)
        {
            m_worldView.yaw += 360.0f;
        }

        m_worldView.pitch = std::clamp(m_worldView.pitch + deltaPitchDegrees, -85.0f, 85.0f);
    }

    void PreviewPanel::resetViewOrbit()
    {
        m_worldView = ModelViewState{ 1.0f, 25.0f, 12.0f, 1.0f, false };
    }

    void PreviewPanel::destroyGraphicsPipeline()
    {
        if (m_gpu == nullptr)
        {
            m_pipeline = nullptr;
            return;
        }

        if (m_pipeline)
        {
            m_gpu->waitIdle();
            m_gpu->device().destroyPipeline(m_pipeline);
            m_pipeline = nullptr;
        }
    }

    bool PreviewPanel::createGraphicsPipeline()
    {
        if (m_gpu == nullptr || !m_pipelineLayout || !m_boundRenderPass)
        {
            return false;
        }

        if (m_vertexCode.empty() || m_fragmentCode.empty())
        {
            return false;
        }

        const vk::Device device = m_gpu->device();

        // 几何阶段是否存在要先记下来：模块销毁之后 m_geometryCode 仍在，但模块句柄已经归零
        const bool hasGeometry = !m_geometryCode.empty() && !m_geometryCode.empty();

        vk::ShaderModule vertexModule;
        vk::ShaderModule fragmentModule;
        vk::ShaderModule geometryModule;

        auto destroyModules = [&]()
        {
            if (vertexModule)
            {
                device.destroyShaderModule(vertexModule);
                vertexModule = nullptr;
            }
            if (fragmentModule)
            {
                device.destroyShaderModule(fragmentModule);
                fragmentModule = nullptr;
            }
            if (geometryModule)
            {
                device.destroyShaderModule(geometryModule);
                geometryModule = nullptr;
            }
        };

        try
        {
            vk::ShaderModuleCreateInfo vertexInfo{};
            vertexInfo.codeSize = m_vertexCode.size() * sizeof(std::uint32_t);
            vertexInfo.pCode = m_vertexCode.data();
            vertexModule = device.createShaderModule(vertexInfo);

            vk::ShaderModuleCreateInfo fragmentInfo{};
            fragmentInfo.codeSize = m_fragmentCode.size() * sizeof(std::uint32_t);
            fragmentInfo.pCode = m_fragmentCode.data();
            fragmentModule = device.createShaderModule(fragmentInfo);

            if (hasGeometry)
            {
                vk::ShaderModuleCreateInfo geometryInfo{};
                geometryInfo.codeSize = m_geometryCode.size() * sizeof(std::uint32_t);
                geometryInfo.pCode = m_geometryCode.data();
                geometryModule = device.createShaderModule(geometryInfo);
            }

            std::array<vk::PipelineShaderStageCreateInfo, 3> stages{};
            std::uint32_t stageCount = 0;

            stages[stageCount].stage = vk::ShaderStageFlagBits::eVertex;
            stages[stageCount].module = vertexModule;
            stages[stageCount].pName = "main";
            ++stageCount;

            // 几何阶段是可选插槽：只有 base.geom.glsl / base.geom.hlsl 编译成功才进来
            if (geometryModule)
            {
                stages[stageCount].stage = vk::ShaderStageFlagBits::eGeometry;
                stages[stageCount].module = geometryModule;
                stages[stageCount].pName = "main";
                ++stageCount;
            }

            stages[stageCount].stage = vk::ShaderStageFlagBits::eFragment;
            stages[stageCount].module = fragmentModule;
            stages[stageCount].pName = "main";
            ++stageCount;

            vk::VertexInputBindingDescription binding{};
            binding.binding = 0;
            binding.stride = static_cast<std::uint32_t>(sizeof(Vertex));
            binding.inputRate = vk::VertexInputRate::eVertex;

            // location 0/1/2/3 = position / normal / color / texcoord，与 shader 完全对应
            std::array<vk::VertexInputAttributeDescription, 4> attributes{};
            attributes[0].location = 0;
            attributes[0].binding = 0;
            attributes[0].format = vk::Format::eR32G32B32Sfloat;
            attributes[0].offset = static_cast<std::uint32_t>(offsetof(Vertex, position));
            attributes[1].location = 1;
            attributes[1].binding = 0;
            attributes[1].format = vk::Format::eR32G32B32Sfloat;
            attributes[1].offset = static_cast<std::uint32_t>(offsetof(Vertex, normal));
            attributes[2].location = 2;
            attributes[2].binding = 0;
            attributes[2].format = vk::Format::eR32G32B32Sfloat;
            attributes[2].offset = static_cast<std::uint32_t>(offsetof(Vertex, color));
            attributes[3].location = 3;
            attributes[3].binding = 0;
            attributes[3].format = vk::Format::eR32G32Sfloat;
            attributes[3].offset = static_cast<std::uint32_t>(offsetof(Vertex, texcoord));

            vk::PipelineVertexInputStateCreateInfo vertexInput{};
            vertexInput.vertexBindingDescriptionCount = 1;
            vertexInput.pVertexBindingDescriptions = &binding;
            vertexInput.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attributes.size());
            vertexInput.pVertexAttributeDescriptions = attributes.data();

            vk::PipelineInputAssemblyStateCreateInfo inputAssembly{};
            inputAssembly.topology = vk::PrimitiveTopology::eTriangleList;
            inputAssembly.primitiveRestartEnable = false;

            // viewport / scissor 全部用动态状态：拖动分隔条、切换布局、缩放窗口都不必重建管线
            const std::array<vk::DynamicState, 2> dynamicStates = {
                vk::DynamicState::eViewport,
                vk::DynamicState::eScissor,
            };

            vk::PipelineViewportStateCreateInfo viewportState{};
            viewportState.viewportCount = 1;
            viewportState.scissorCount = 1;

            vk::PipelineRasterizationStateCreateInfo rasterization{};
            rasterization.depthClampEnable = false;
            rasterization.rasterizerDiscardEnable = false;
            rasterization.polygonMode = vk::PolygonMode::eFill;
            rasterization.cullMode = vk::CullModeFlagBits::eNone;
            rasterization.frontFace = vk::FrontFace::eCounterClockwise;
            rasterization.depthBiasEnable = false;
            rasterization.lineWidth = 1.0f;

            vk::PipelineMultisampleStateCreateInfo multisample{};
            multisample.rasterizationSamples = vk::SampleCountFlagBits::e1;
            multisample.sampleShadingEnable = false;

            // 立方体不做透明度混合，但必须写深度，否则背面会盖到前面
            vk::PipelineDepthStencilStateCreateInfo depthStencil{};
            depthStencil.depthTestEnable = true;
            depthStencil.depthWriteEnable = true;
            depthStencil.depthCompareOp = vk::CompareOp::eLessOrEqual;
            depthStencil.depthBoundsTestEnable = false;
            depthStencil.stencilTestEnable = false;

            vk::PipelineColorBlendAttachmentState blendAttachment{};
            blendAttachment.blendEnable = false;
            blendAttachment.colorWriteMask = vk::ColorComponentFlagBits::eR |
                                             vk::ColorComponentFlagBits::eG |
                                             vk::ColorComponentFlagBits::eB |
                                             vk::ColorComponentFlagBits::eA;

            vk::PipelineColorBlendStateCreateInfo colorBlend{};
            colorBlend.attachmentCount = 1;
            colorBlend.pAttachments = &blendAttachment;

            vk::PipelineDynamicStateCreateInfo dynamicState{};
            dynamicState.dynamicStateCount = static_cast<std::uint32_t>(dynamicStates.size());
            dynamicState.pDynamicStates = dynamicStates.data();

            vk::GraphicsPipelineCreateInfo createInfo{};
            createInfo.stageCount = stageCount;
            createInfo.pStages = stages.data();
            createInfo.pVertexInputState = &vertexInput;
            createInfo.pInputAssemblyState = &inputAssembly;
            createInfo.pViewportState = &viewportState;
            createInfo.pRasterizationState = &rasterization;
            createInfo.pMultisampleState = &multisample;
            createInfo.pDepthStencilState = &depthStencil;
            createInfo.pColorBlendState = &colorBlend;
            createInfo.pDynamicState = &dynamicState;
            createInfo.layout = m_pipelineLayout;
            createInfo.renderPass = m_boundRenderPass;
            createInfo.subpass = 0;

            const vk::ResultValue<vk::Pipeline> created =
                device.createGraphicsPipeline(vk::PipelineCache{}, createInfo);

            destroyModules();

            if (created.result != vk::Result::eSuccess || !created.value)
            {
                logError("预览图形管线创建失败：%s", vk::to_string(created.result).c_str());
                return false;
            }

            m_pipeline = created.value;
            logInfo("预览管线创建完成（%s）：%s",
                    hasGeometry ? "vertex + geometry + fragment" : "vertex + fragment",
                    m_description.c_str());
            return true;
        }
        catch (const std::exception& error)
        {
            destroyModules();
            logError("预览图形管线创建异常：%s", error.what());
            return false;
        }
    }

    void PreviewPanel::setShaders(std::vector<std::uint32_t> vertexCode,
                                  std::vector<std::uint32_t> fragmentCode,
                                  std::vector<std::uint32_t> geometryCode,
                                  const std::string& description)
    {
        m_vertexCode = std::move(vertexCode);
        m_fragmentCode = std::move(fragmentCode);
        m_geometryCode = std::move(geometryCode);
        m_description = description;
        m_pipelineDirty = true;
    }

    bool PreviewPanel::update(vk::RenderPass renderPass, vk::Extent2D surfaceExtent)
    {
        m_boundExtent = surfaceExtent;

        if (m_gpu == nullptr || !renderPass)
        {
            return false;
        }

        writeLightUniform();

        const bool renderPassChanged = (m_boundRenderPass != renderPass);
        const bool needsRebuild = !m_pipeline || m_pipelineDirty || renderPassChanged;

        if (!needsRebuild)
        {
            return true;
        }

        destroyGraphicsPipeline();

        m_boundRenderPass = renderPass;
        m_pipelineDirty = false;

        if (!createGraphicsPipeline())
        {
            m_pipelineDirty = true;
            return false;
        }

        return true;
    }

    void PreviewPanel::record(vk::CommandBuffer commandBuffer, const PanelRect& region, float deltaSeconds)
    {
        if (!m_pipeline || !m_pipelineLayout || region.empty() || m_indexCount == 0)
        {
            return;
        }

        m_elapsedSeconds += deltaSeconds;

        // 光源 / 材质 UBO：脏标记驱动，避免每帧重传
        writeLightUniform();
        writeMaterialUniform();

        const float width = static_cast<float>(region.width);
        const float height = static_cast<float>(region.height);
        const float aspect = (height > 0.0f) ? (width / height) : 1.0f;

        // 相机只看世界视角（WASD 旋转）与 zoom；绕模型转的旧逻辑已拆到 model 矩阵
        m_worldView.zoom = m_view.zoom;
        const glm::vec3 eye = orbitEye(m_worldView, 0.0f);
        const glm::vec3 target{ 0.0f, 0.0f, 0.0f };

        const glm::mat4 view = glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f));
        glm::mat4 projection = glm::perspective(glm::radians(kFieldOfView), aspect, 0.1f, 20.0f);
        projection[1][1] *= -1.0f;

        // 鼠标拖动 / 面板改的是模型自身 yaw+pitch：光源固定在世界空间，不跟着模型转
        const float spin = m_view.autoRotate ? m_elapsedSeconds * kAutoRotateDegreesPerSecond : 0.0f;
        glm::mat4 model = glm::rotate(glm::mat4(1.0f), glm::radians(m_view.yaw + spin), glm::vec3(0.0f, 1.0f, 0.0f));
        model = glm::rotate(model, glm::radians(m_view.pitch), glm::vec3(1.0f, 0.0f, 0.0f));
        model = glm::scale(model, glm::vec3(std::max(m_view.scale, 0.01f)));

        fillPushConstants(model, view, projection, m_pushConstants);

        const vk::Viewport viewport{ static_cast<float>(region.x),
                                     static_cast<float>(region.y),
                                     width,
                                     height,
                                     0.0f,
                                     1.0f };
        const vk::Rect2D scissor{ { region.x, region.y },
                                  { static_cast<std::uint32_t>(region.width),
                                    static_cast<std::uint32_t>(region.height) } };

        commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, m_pipeline);
        commandBuffer.setViewport(0, viewport);
        commandBuffer.setScissor(0, scissor);

        if (m_lightSet)
        {
            commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,
                                             m_pipelineLayout,
                                             0,
                                             1,
                                             &m_lightSet,
                                             0,
                                             nullptr);
        }

        const vk::ShaderStageFlags pushStages =
            vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment |
            (m_geometryCode.empty() ? vk::ShaderStageFlags{} : vk::ShaderStageFlagBits::eGeometry);

        commandBuffer.pushConstants(m_pipelineLayout,
                                    pushStages,
                                    0,
                                    static_cast<std::uint32_t>(sizeof(PushConstants)),
                                    &m_pushConstants);

        commandBuffer.bindVertexBuffers(0, m_vertexBuffer.buffer, vk::DeviceSize{ 0 });
        commandBuffer.bindIndexBuffer(m_indexBuffer.buffer, vk::DeviceSize{ 0 }, vk::IndexType::eUint32);
        commandBuffer.drawIndexed(m_indexCount, 1, 0, 0, 0);
    }

} // namespace vk::engine