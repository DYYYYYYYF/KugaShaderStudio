#pragma once

#include <vulkan/vulkan.hpp>

#include <cstdint>
#include <string>
#include <vector>

#include "Compute/ComputeImageFilter.hpp"
#include "Compute/ComputeFluid.hpp"
#include "Compute/ComputeParticles.hpp"
#include "Gpu/GpuContext.hpp"
#include "Render/LightingConfig.hpp"
#include "Render/MaterialSettings.hpp"
#include "Render/ModelLoader.hpp"
#include "Shell/ViewLayout.hpp"

namespace vk::engine
{
    // 主窗口预览分区（左侧 / 上方）的 Vulkan 渲染器。
    //
    // 与旧版的差别：
    //   1. 几何从「三个顶点」换成带索引的 MeshData，默认是程序化立方体，可被 OBJ 替换；
    //   2. 顶点带法线，管线开启深度测试，立方体转动时不会出现面片互相穿透的错觉；
    //   3. 光源不再是硬编码常量，set 0 / binding 0 的 UBO 每帧从 LightingSettings 灌进去，
    //      因此外部改 config\lighting.xml 后只要重新加载就能立刻看到明暗变化。
    class PreviewPanel
    {
    public:
        using Vertex = ModelVertex;

        // 必须与 shaders/*/base.vert.* 的 push_constant 完全一致：128 字节
        //   offset 0  mat4 mvp
        //   offset 64 mat4 model
        struct PushConstants
        {
            float modelViewProjection[16];
            float model[16];
        };

        // 必须与 shader 里 layout(std140, set=0, binding=0) 的 LightBlock 完全一致。
        // 总长 304：288（6 个 vec4 组）+ 4（lightCount）+ 12（补齐到 16 的倍数）。
        struct LightUniform
        {
            float cameraPos[4];
            float ambient[4];
            float lightPosType[kMaxLightSources][4];
            float lightColorIntensity[kMaxLightSources][4];
            std::int32_t lightCount = 0;
            std::int32_t padding[3]{};
        };

        static_assert(sizeof(LightUniform) == 304, "光源 UBO 必须与 std140 布局逐字节一致");

        // 必须与 shader 里 layout(std140, set=0, binding=1) 的 MaterialBlock 完全一致：64 字节
        //   albedo.rgb  基础色
        //   pbr          = metallic / roughness / ambientOcclusion / emissive
        //   textureFlags = xyz 三张贴图是否真的采样了磁盘文件（0 表示用 1x1 默认纹理，
        //                  shader 据此决定要不要乘贴图，避免默认白把面板参数吃掉）
        struct MaterialUniform
        {
            float albedo[4]{ 0.72f, 0.74f, 0.78f, 1.0f };
            float pbr[4]{ 0.15f, 0.55f, 1.0f, 0.0f };
            float textureFlags[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
            float reserved[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
        };

        static_assert(sizeof(MaterialUniform) == 64, "材质 UBO 必须与 std140 布局逐字节一致");

        // 三张贴图槽的顺序：0=albedo（binding 2）、1=normal（binding 3）、2=orm（binding 4）
        static constexpr std::size_t kTextureSlotCount = 3;

        // 一张贴图在 GPU 侧的全套资源 + 面板展示用的状态文本
        struct GpuTexture
        {
            vk::Image image;
            vk::DeviceMemory memory;
            vk::ImageView view;
            std::uint32_t width = 0;
            std::uint32_t height = 0;
            bool loaded = false;      // true 表示像素来自磁盘文件，false 表示 1x1 默认纹理
            std::string path;         // 最近一次尝试加载的源路径（UTF-8），空表示未指定
            std::string status;       // 面板显示：文件名 + 尺寸，或「未加载」
        };

        PreviewPanel() = default;
        ~PreviewPanel();

        PreviewPanel(const PreviewPanel&) = delete;
        PreviewPanel& operator=(const PreviewPanel&) = delete;

        bool create(GpuContext& gpu);
        void destroy();

        // 着色器热更新后调用：只换代码并置脏标记，真正重建留到下一帧，
        // 这样总能拿到当前有效的 renderPass（交换链可能刚刚重建过）。
        // geometryCode 为空表示这次不启用几何阶段。
        void setShaders(std::vector<std::uint32_t> vertexCode,
                        std::vector<std::uint32_t> fragmentCode,
                        std::vector<std::uint32_t> geometryCode,
                        const std::string& description);

        // 光源配置（重新加载 lighting.xml 后由 App 调进来）
        void setLighting(const LightingSettings& lighting);
        const LightingSettings& lighting() const { return m_lighting; }

        void setMaterial(const MaterialSettings& material);
        const MaterialSettings& material() const { return m_material; }

        // 贴图槽的加载状态文本（文件名 + 尺寸，或「未加载」），给材质面板直接显示。
        // 越界返回空串。
        const std::string& textureStatus(std::size_t slot) const;
        bool textureLoaded(std::size_t slot) const;

        // 立即按 m_material 的三条路径重建贴图并重写 descriptor。
        // 内部会先 device.waitIdle()，可以安全地在任意帧之间调用。
        bool reloadTextures();

        // 模型面板 / 预览区鼠标交互
        void setModelView(const ModelViewState& view);
        const ModelViewState& modelView() const { return m_view; }
        void orbit(float deltaYawDegrees, float deltaPitchDegrees);
        // WASD：只改 view 的方位角 / 俯仰角，模型与光源都不动
        void orbitWorld(float deltaYawDegrees, float deltaPitchDegrees);
        void resetViewOrbit();
        void zoomBy(float factor);
        void resetModelView();

        // 替换模型：立方体 / OBJ 最终都走这里。失败时保留旧模型。
        bool setMesh(const MeshData& mesh);
        const MeshData& mesh() const { return m_mesh; }

        bool hasGeometryStage() const { return !m_geometryCode.empty(); }

        // 在每帧渲染前调用：比对 renderPass 句柄，必要时重建 graphics pipeline。
        bool update(vk::RenderPass renderPass, vk::Extent2D surfaceExtent);

        // 必须在 renderPass 已 begin 之后调用，只写入 region 覆盖的像素。
        void record(vk::CommandBuffer commandBuffer, const PanelRect& region, float deltaSeconds);

        // 必须在 renderPass begin 之前调用：只跑 compute 的 dispatch 与 barrier。
        // Vulkan 不允许在 renderPass 内 dispatch（VUID-vkCmdDispatch-renderpass），
        // 绘制部分仍由 record() 在 renderPass 内完成。
        void recordCompute(vk::CommandBuffer commandBuffer, float deltaSeconds);

        bool pipelineReady() const { return static_cast<bool>(m_pipeline); }
        vk::Extent2D boundExtent() const { return m_boundExtent; }
        const std::string& description() const { return m_description; }

        // ---------------------------------------------------------------------
        // Compute 学习示例
        //
        // 显示侧永远是一条「全屏三角形 + 采样」的极简 graphics 管线：
        // compute 把结果写进 storage image，显示管线再把它采到预览区。
        // 这样 compute 的产物与 PBR 预览共用同一个 renderPass / 深度附件，
        // 不必再维护一套 framebuffer。
        // ---------------------------------------------------------------------
        enum class ComputeExample
        {
            None = 0,        // 回到原 PBR 预览
            ImageFilter = 1, // 阶段一：对 albedo 做灰度 / Sobel / 高斯
            Particles = 2,   // 阶段二：40960 个粒子，compute 更新 + 点精灵加法混合
            Fluid = 3,       // 阶段三：512x512 网格的 stable fluids（鼠标注入染料与速度）
        };

        void setParticleShaders(std::vector<std::uint32_t> computeCode,
                                std::vector<std::uint32_t> vertexCode,
                                std::vector<std::uint32_t> fragmentCode);

        ComputeParticles& particles() { return m_particles; }
        const ComputeParticles& particles() const { return m_particles; }

        // 流体：SPIR-V 重新灌入即视为热更新，旧管线保留到新管线创建成功
        void setFluidShader(std::vector<std::uint32_t> code);
        ComputeFluid& fluid() { return m_fluid; }
        const ComputeFluid& fluid() const { return m_fluid; }

        // 鼠标注入：坐标已归一化到预览区 [0,1]，pressed 为左键按下
        void setFluidPointer(float normalizedX, float normalizedY, bool pressed,
                             float deltaX, float deltaY);

        // 全屏显示的顶点 / 片段（由 App 用 ShaderCompiler 编译后灌进来）
        void setDisplayShaders(std::vector<std::uint32_t> vertexCode,
                               std::vector<std::uint32_t> fragmentCode,
                               const std::string& description);

        // 图像处理 compute 着色器（重新灌入即视为热更新，旧管线保留到新管线创建成功）
        void setImageFilterShader(std::vector<std::uint32_t> code);

        void setComputeExample(ComputeExample example);
        ComputeExample computeExample() const { return m_computeExample; }
        ComputeImageFilter& imageFilter() { return m_imageFilter; }
        const ComputeImageFilter& imageFilter() const { return m_imageFilter; }
        bool computeActive() const { return m_computeExample != ComputeExample::None; }

    private:
        bool createDisplayPipelineLayout();
        bool createDisplayPipeline();
        void destroyDisplayPipeline();
        bool writeDisplayDescriptor();
        bool writeDisplayDescriptorFor(vk::ImageView view);
        void drawFullscreen(vk::CommandBuffer commandBuffer, const PanelRect& region);
        void recordImageFilter(vk::CommandBuffer commandBuffer, const PanelRect& region, float deltaSeconds);
        void recordParticles(vk::CommandBuffer commandBuffer, const PanelRect& region, float deltaSeconds);
        void recordFluid(vk::CommandBuffer commandBuffer, const PanelRect& region, float deltaSeconds);

    private:
        bool createPipelineLayout();
        bool createGraphicsPipeline();
        void destroyGraphicsPipeline();

        bool createMeshBuffers(const MeshData& mesh);
        void destroyMeshBuffers();

        bool createLightResources();
        void destroyLightResources();
        void writeLightUniform();
        void writeMaterialUniform();

        // ---- 贴图 ----
        bool createTextureResources();     // sampler + 三张 1x1 默认纹理
        void destroyTextureResources();
        void destroyTexture(GpuTexture& texture);
        bool uploadTexture(GpuTexture& texture,
                           const std::uint8_t* pixels,
                           std::uint32_t width,
                           std::uint32_t height);
        // 单个槽位：path 为空或解码失败就填 defaultColor 的 1x1 纹理，永不失败
        bool loadTextureSlot(std::size_t slot, const std::string& path);
        bool writeTextureDescriptors();
        bool textureSlotOf(const MaterialSettings& material, std::size_t slot, std::string& path) const;

        GpuContext* m_gpu = nullptr;

        vk::PipelineLayout m_pipelineLayout;
        vk::Pipeline m_pipeline;
        vk::RenderPass m_boundRenderPass;
        vk::Extent2D m_boundExtent{};
        bool m_pipelineDirty = true;

        std::vector<std::uint32_t> m_vertexCode;
        std::vector<std::uint32_t> m_fragmentCode;
        std::vector<std::uint32_t> m_geometryCode;
        std::string m_description = "等待 shader";

        MeshData m_mesh;
        GpuContext::BufferAllocation m_vertexBuffer{};
        GpuContext::BufferAllocation m_indexBuffer{};
        std::uint32_t m_indexCount = 0;

        vk::DescriptorSetLayout m_lightSetLayout;
        vk::DescriptorPool m_lightPool;
        vk::DescriptorSet m_lightSet;
        GpuContext::BufferAllocation m_lightBuffer{};
        bool m_lightDirty = true;
        LightingSettings m_lighting;

        GpuContext::BufferAllocation m_materialBuffer{};
        bool m_materialDirty = true;
        MaterialSettings m_material;

        // 贴图：sampler 全局共用（线性过滤 + repeat），三张图各自有 image / view
        vk::Sampler m_textureSampler;
        GpuTexture m_textures[kTextureSlotCount];
        bool m_textureResourcesReady = false;

        ModelViewState m_view;          // 模型自身：yaw / pitch / scale / autoRotate
        ModelViewState m_worldView{ 1.0f, 25.0f, 12.0f, 1.0f, false };   // 世界视角：yaw 方位角 / pitch 俯仰角

        PushConstants m_pushConstants{};
        float m_elapsedSeconds = 0.0f;

        // ---- Compute 示例：显示侧（全屏三角形 + 采样 storage image）----
        std::vector<std::uint32_t> m_displayVertexCode;
        std::vector<std::uint32_t> m_displayFragmentCode;
        std::string m_displayDescription = "compute 显示";

        vk::DescriptorSetLayout m_displaySetLayout;
        vk::DescriptorPool m_displayPool;
        vk::DescriptorSet m_displaySet;
        vk::PipelineLayout m_displayLayout;
        vk::Pipeline m_displayPipeline;
        bool m_displayDirty = true;
        bool m_displayDescriptorsDirty = true;
        // 「显示着色器还没到」是切换示例的头一两帧的正常状态，
        // 每帧刷警告会把日志淹掉，这里只提示一次。
        bool m_loggedDisplayPending = false;
        vk::RenderPass m_displayRenderPass;
        vk::ImageView m_displayedView;              // 显示侧当前绑定的 storage image 视图
        bool m_loggedComputeFallback = false;
        bool m_loggedFluidFallback = false;

        ComputeExample m_computeExample = ComputeExample::None;
        ComputeImageFilter m_imageFilter;
        ComputeParticles m_particles;
        ComputeFluid m_fluid;
        ComputeFluid::SplatInput m_fluidSplat;   // 鼠标左键拖动积累的注入参数
        float m_fluidPointerX = 0.5f;
        float m_fluidPointerY = 0.5f;
        float m_computeSeconds = 0.0f;
    };

} // namespace vk::engine